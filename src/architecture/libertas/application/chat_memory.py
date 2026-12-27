# -*- coding: utf-8 -*-
"""对话历史的唯一形态：role + content，按发生顺序，永不改写。

为什么要有这一层：云端前缀缓存按 token 前缀精确匹配，历史里任何一处字节
变化（时间戳、字段重排、重新摘要、检索片段插在中间）都会让该点之后的全部
按全价重算。所以历史只有一种合法形态——两个字段、原样顺序、只追加。

两条存储，读回逐字相同：
  1. 中继内存（control/relay-service，默认 127.0.0.1:8790），重启即清；
  2. jsonl 落盘，每行 ``{"role":..., "content":...}``，不写 ts、不写 id。

中继丢了就从 jsonl 读回并重新灌回中继，拼出的 messages 与当时逐字一致。
"""

from __future__ import annotations

import json
import os
import threading
import urllib.error
import urllib.request
from typing import Any, Dict, List, Optional

DEFAULT_RELAY = os.environ.get("LIBERTAS_RELAY", "http://127.0.0.1:8790")
RELAY_TIMEOUT = 2.0


def _data_root(data_dir: str = "") -> str:
    if data_dir:
        return data_dir
    try:
        from libertas.foundation.config import get_data_dir

        return str(get_data_dir())
    except Exception:
        return os.path.join(os.path.expanduser("~"), "LibertasData")


class ChatHistory:
    """按用户维护一段只追加的对话历史。"""

    def __init__(self, data_dir: str = "", relay_base: str = DEFAULT_RELAY):
        self.root = _data_root(data_dir)
        self.dir = os.path.join(self.root, "conversations")
        os.makedirs(self.dir, exist_ok=True)
        self.relay = str(relay_base or "").rstrip("/")
        self._lock = threading.RLock()
        self._sid_cache: Dict[str, str] = {}

    # ---------------- 路径 ----------------

    def _jsonl(self, user_id: str) -> str:
        safe = "".join(c for c in str(user_id or "anonymous") if c.isalnum() or c in ("-", "_")) or "anonymous"
        return os.path.join(self.dir, safe + ".jsonl")

    # ---------------- 中继 ----------------

    def _http(self, method: str, path: str, body: Optional[Dict[str, Any]] = None) -> Optional[Dict[str, Any]]:
        if not self.relay:
            return None
        data = None
        headers = {"Content-Type": "application/json"}
        if body is not None:
            data = json.dumps(body, ensure_ascii=False).encode("utf-8")
        req = urllib.request.Request(self.relay + path, data=data, headers=headers, method=method)
        try:
            with urllib.request.urlopen(req, timeout=RELAY_TIMEOUT) as resp:
                return json.loads(resp.read().decode("utf-8"))
        except Exception:
            return None

    def relay_alive(self) -> bool:
        state = self._http("GET", "/v1/health")
        return bool(state and state.get("ok"))

    def _create_sid(self) -> str:
        created = self._http("POST", "/v1/sessions", {})
        if not created or not created.get("ok"):
            return ""
        return str(created.get("id") or "")

    def _sid(self, user_id: str) -> str:
        sid = self._sid_cache.get(user_id)
        if sid:
            return sid
        # 进程重启后旧 sid 已随中继一起消失，直接重开一个；历史从 jsonl 补。
        sid = self._create_sid()
        if sid:
            self._sid_cache[user_id] = sid
        return sid

    # ---------------- 读写 ----------------

    def load(self, user_id: str = "anonymous", limit: int = 0) -> List[Dict[str, str]]:
        """返回 [{role, content}]，内容逐字；中继优先，落盘兜底。"""
        with self._lock:
            turns = self._load_relay(user_id)
            if not turns:
                turns = self._load_disk(user_id)
                if turns:
                    self._refill_relay(user_id, turns)
            if limit and limit > 0:
                turns = turns[-limit:]
            return turns

    def _load_relay(self, user_id: str) -> List[Dict[str, str]]:
        sid = self._sid_cache.get(user_id)
        if not sid:
            return []
        got = self._http("GET", "/v1/sessions/%s/context" % sid)
        if not got or not got.get("ok"):
            self._sid_cache.pop(user_id, None)
            return []
        out: List[Dict[str, str]] = []
        for item in got.get("messages") or []:
            if not isinstance(item, dict):
                continue
            role = str(item.get("role") or "")
            content = item.get("content")
            if role and isinstance(content, str) and content:
                # ts 一律剥掉：它不属于历史，混进去就是给缓存制造分叉点
                out.append({"role": role, "content": content})
        return out

    def _load_disk(self, user_id: str) -> List[Dict[str, str]]:
        path = self._jsonl(user_id)
        if not os.path.isfile(path):
            return []
        out: List[Dict[str, str]] = []
        try:
            with open(path, "r", encoding="utf-8") as handle:
                for line in handle:
                    line = line.strip()
                    if not line:
                        continue
                    try:
                        item = json.loads(line)
                    except Exception:
                        continue
                    role = str(item.get("role") or "")
                    content = item.get("content")
                    if role and isinstance(content, str) and content:
                        out.append({"role": role, "content": content})
        except Exception:
            return []
        return out

    def _refill_relay(self, user_id: str, turns: List[Dict[str, str]]) -> None:
        sid = self._sid(user_id)
        if not sid:
            return
        for turn in turns:
            self._http("POST", "/v1/sessions/%s/messages" % sid, turn)

    def append(self, user_id: str, role: str, content: str) -> None:
        """先落盘再进内存：落盘成功的那条一定读得回来。"""
        if not content:
            return
        with self._lock:
            record = {"role": str(role), "content": str(content)}
            try:
                with open(self._jsonl(user_id), "a", encoding="utf-8") as handle:
                    handle.write(json.dumps(record, ensure_ascii=False) + "\n")
            except Exception:
                pass
            sid = self._sid(user_id)
            if sid:
                ok = self._http("POST", "/v1/sessions/%s/messages" % sid, record)
                if not ok or not ok.get("ok"):
                    self._sid_cache.pop(user_id, None)

    def clear(self, user_id: str = "anonymous") -> None:
        with self._lock:
            sid = self._sid_cache.pop(user_id, None)
            if sid:
                self._http("DELETE", "/v1/sessions/%s" % sid)
            path = self._jsonl(user_id)
            if os.path.isfile(path):
                try:
                    os.remove(path)
                except Exception:
                    pass

    def stats(self, user_id: str = "") -> Dict[str, Any]:
        turns = self.load(user_id or "anonymous")
        chars = sum(len(t["content"]) for t in turns)
        return {
            "turns": len(turns),
            "chars": chars,
            "relay": self.relay_alive(),
            "file": self._jsonl(user_id or "anonymous"),
        }
