"""HTTP 网关运行时：Libertas 门面、用户会话与统一认证的唯一持有者。

路由层只依赖本模块暴露的方法，不自己 new 管理器，避免同一进程里出现两份
users.db / auth.db 连接。
"""

from __future__ import annotations

import json
import os
import threading
import time
from pathlib import Path
from typing import Any, Dict, Optional

from libertas.application.settings import RuntimeSettings
from libertas.application.system import LibertasSystem
from libertas.foundation.terminal import terminal
from libertas.identity.auth_manager import AuthManager

SESSION_COOKIE = "libertas_session"


def find_repo_root() -> Path:
    """向上找到同时含 ``interface/web/mrhua`` 与 ``engine`` 的仓库根。

    页面用 ``/interface/...``、``/engine/...`` 这类绝对路径取资源，静态根必须
    是仓库根，不能是 ``interface/web``。
    """
    here = Path(__file__).resolve()
    for parent in (here, *here.parents):
        if (parent / "interface" / "web" / "mrhua").is_dir() and (parent / "engine").is_dir():
            return parent
    raise RuntimeError("找不到仓库根：interface/web/mrhua 与 engine 不在同一层")


class ServiceRuntime:
    """一次进程一份：门面 + 用户 + 认证 + 会话缓存。"""

    def __init__(self, settings: Optional[RuntimeSettings] = None):
        self.settings = settings or RuntimeSettings.load()
        self.repo_root = find_repo_root()
        self.system = LibertasSystem(self.settings)
        self.system.start()
        self.components = self.system.components
        self.users = self.components.users
        self.auth = AuthManager(os.path.join(self.settings.data_dir, "auth"))
        synced = self.auth.sync_to_user_manager(self.users)
        if synced:
            terminal.info(f"许可证账户已同步到用户库：{synced} 个", "http_service")
        self.chat_lock = threading.Lock()
        self.local_codes: Dict[str, Dict[str, Any]] = {}
        # 扫描取消标志：只影响输出推送，杀不掉已在跑的子进程（见 tools.py 注释）
        self.scan_cancel_flag = False
        self.started_at = time.time()
        self._apply_saved_secrets()
        # 身份认证窗口里激活的子用户要真的进 system prompt，否则那扇窗只是摆设。
        try:
            self.system.set_identity_provider(self._active_identity)
        except Exception as exc:
            terminal.warn(f"身份档案接入对话失败: {exc}", "http_service")
        # 人格设置里的开关同理：思考过程关掉了，对话那边就不能再要思考段。
        try:
            self.system.set_prompt_provider(lambda: self.load_state("prompt", {}))
        except Exception as exc:
            terminal.warn(f"人格设置接入对话失败: {exc}", "http_service")

    def _active_identity(self, user_id: str = ""):
        """当前登录人自己的活跃身份档案；没有登录人就不取（不拿别人的顶）。"""
        try:
            return self.auth.get_active_sub_user(owner_user_id=user_id or None)
        except TypeError:
            return self.auth.get_active_sub_user()
        except Exception:
            return None

    def _apply_saved_secrets(self) -> None:
        """把设置窗口存下的密钥发布到运行期配置。

        只进内存（persist=False），绝不回写 config.yaml：密钥落在
        ``<data-dir>/ui/secrets.json``（权限 600），删掉就回到 config.yaml 那份。
        发布之后云端引擎每次取提供商列表都会读到它，不必重启。
        """
        try:
            secret = str(self.load_state("secrets", {}).get("cloud_api_key") or "").strip()
            if not secret:
                return
            from libertas.foundation.config import config as global_config

            global_config.set("cloud_api_key", secret, source="runtime_only")
            terminal.info("已加载设置窗口保存的云端密钥（本次运行生效）", "http_service")
        except Exception as exc:  # 密钥坏了不能挡住启动
            terminal.warn(f"加载本地密钥失败: {exc}", "http_service")

    # ---------------- 会话 ----------------

    def user_by_token(self, token: str):
        if not token:
            return None
        try:
            return self.users.validate_session(token)
        except Exception as exc:  # 会话表损坏不能让整站 500
            terminal.warn(f"会话校验失败: {exc}", "http_service")
            return None

    def issue_session(self, user, ip: str = "", user_agent: str = ""):
        return self.users.issue_session(user, ip=ip, user_agent=user_agent)

    def session_token(self, session) -> str:
        return getattr(session, "token", "")

    # ---------------- 运行信息 ----------------

    def memory_count(self) -> int:
        memory = self.components.memory
        if memory is None:
            return 0
        try:
            stats = memory.get_stats() or {}
        except Exception:
            return 0
        # 记忆河流里的条数已包含长/短期记忆，不能相加，否则同一条被数两遍
        river = stats.get("total_river_memories")
        if isinstance(river, (int, float)):
            return int(river)
        total = 0
        for key in ("total_long_term", "total_short_term", "total_scan_memories"):
            value = stats.get(key)
            if isinstance(value, (int, float)):
                total += int(value)
        if total:
            return total
        for key in ("total", "count", "memory_count", "memories"):
            value = stats.get(key)
            if isinstance(value, (int, float)):
                return int(value)
        return 0

    def module_status(self) -> Dict[str, bool]:
        snapshot = self.system.status()
        components = snapshot.get("components", {})
        return {name: value == "ready" for name, value in components.items()}

    # ---------------- 本机验证码 ----------------

    def issue_local_code(self, username: str) -> str:
        code = f"{int(time.time() * 1000) % 1000000:06d}"
        with self.chat_lock:
            self.local_codes[username] = {"code": code, "expires_at": time.time() + 300}
        return code

    def check_local_code(self, username: str, code: str) -> bool:
        with self.chat_lock:
            record = self.local_codes.get(username)
            if not record:
                return False
            if time.time() > record["expires_at"]:
                self.local_codes.pop(username, None)
                return False
            if record["code"] != code:
                return False
            self.local_codes.pop(username, None)
            return True

    # ---------------- 对话 ----------------

    def reply(self, message: str, user_id: str) -> str:
        with self.chat_lock:
            return self.system.handle(message, user_id)

    # ---------------- 轻量持久化 ----------------

    def ui_state_path(self, name: str) -> Path:
        directory = Path(self.settings.data_dir) / "ui"
        directory.mkdir(parents=True, exist_ok=True)
        return directory / f"{name}.json"

    def load_state(self, name: str, defaults: Dict[str, Any]) -> Dict[str, Any]:
        data = dict(defaults)
        path = self.ui_state_path(name)
        if path.is_file():
            try:
                stored = json.loads(path.read_text(encoding="utf-8"))
                if isinstance(stored, dict):
                    data.update(stored)
            except Exception as exc:
                terminal.warn(f"读取 {path.name} 失败: {exc}", "http_service")
        return data

    def save_state(self, name: str, data: Dict[str, Any]) -> None:
        path = self.ui_state_path(name)
        tmp = path.with_suffix(".tmp")
        tmp.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
        os.replace(tmp, path)
