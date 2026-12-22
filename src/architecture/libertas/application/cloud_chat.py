"""对话走云端模型的最小一层。

为什么单独开这一层：完整模型引擎（ModelEngine.generate_response）带着工具
调用、搜索预处理、服从控制、本地权重生命周期一大串依赖，把它塞进 HTTP
对话线程风险太大。这里只做一件事——拿当前生效的密钥，向 OpenAI 兼容接口
发一次 chat，把回复原样带回来；不成功就把原因说清楚，绝不假装成功。

密钥来源与优先级跟引擎保持一致：运行期配置（设置窗口存的 / 命令行传入）
优先，其次 config.yaml；sk-xxxx 这类占位符不算数。
"""

from __future__ import annotations

import json
import os
import re
import time
from typing import Any, Dict, List, Optional

DEFAULT_ENDPOINT = "https://api.deepseek.com/v1/chat/completions"
DEFAULT_MODEL = "deepseek-chat"

# 最近一次云端调用的记录，给设置窗口显示。用户不必信任何说法，
# 点开设置就能看到「上次调用：时间 / 端点 / 模型 / HTTP / 耗时 / 字数」。
_LAST_CALL: Dict[str, Any] = {}


def _log(message: str) -> None:
    try:
        from libertas.foundation.terminal import terminal

        terminal.info(message, "cloud_chat")
    except Exception:
        pass


def _record(ok: bool, status: str, endpoint: str, model: str, started: float, error: str = "") -> None:
    _LAST_CALL.clear()
    _LAST_CALL.update({
        "at": time.strftime("%Y-%m-%d %H:%M:%S"),
        "ok": bool(ok),
        "status": str(status),
        "endpoint": endpoint,
        "model": model,
        "elapsed_ms": int((time.time() - started) * 1000),
        "error": error[:200],
    })


def last_call() -> Dict[str, Any]:
    return dict(_LAST_CALL)

PERSONA_TEXT = {
    "hua": "花先生：温和、直接，先把话听完再答，不堆术语。",
    "engineer": "工程师：给方案、给步骤、少寒暄，能落地优先。",
    "critic": "审阅者：先找漏洞再给结论，指出风险时说明依据。",
    "quiet": "静默助手：只答所问，不加解释，不主动扩展。",
}

SCENARIO_TEXT = {
    "casual": "闲聊，自然一点，不用摆出工作腔",
    "security_scan": "安全扫描，先讲清风险点和依据，给可执行的处置步骤",
    "code_generation": "代码生成，直接给能跑的代码，关键处一行注释",
    "code_review": "代码审查，先列问题（按严重程度），再给改法",
    "analysis": "深度分析，分层拆解，标明哪些是事实、哪些是推断",
    "learning": "教学讲解，从基础讲起，必要时举例",
    "daily": "日常对话",
    "work": "工作协作",
    "study": "学习讲解",
}

OBEDIENCE_TEXT = {
    "balanced": "遇到不确定的地方先问一句，再动手",
    "obedient": "按用户的说法执行，少反问",
    "strict": "严格按用户要求，不擅自扩展范围",
    "absolute": "绝对按用户指令执行，不添加未要求的内容",
    1: "遇到不确定的地方先问一句",
    2: "按用户说法执行，少反问",
    3: "严格按用户要求，不擅自扩展范围",
    4: "绝对按用户指令执行",
}


def _is_placeholder(key: str) -> bool:
    """sk-xxxx / your-key / 空值都当没配。与 model_engine 的判据保持一致。"""
    text = str(key or "").strip()
    if not text:
        return True
    lowered = text.lower()
    if "xxxx" in lowered or "your" in lowered or lowered in ("none", "null", "changeme"):
        return True
    return len(text) < 10


def _providers() -> List[Dict[str, str]]:
    """可用的 (endpoint, model, key) 组合，按配置顺序。"""
    from libertas.foundation.config import config as global_config

    endpoint = str(global_config.get("cloud_endpoint", "") or "").strip() or DEFAULT_ENDPOINT
    model = str(global_config.get("cloud_model_name", "") or "").strip() or DEFAULT_MODEL
    key = str(global_config.get("cloud_api_key", "") or "").strip()
    return [{"endpoint": endpoint, "model": model, "key": key}]


def key_state() -> Dict[str, Any]:
    """当前是否真的有一把能用的密钥（只看是否配置，不验证有效性）。"""
    provider = _providers()[0]
    configured = not _is_placeholder(provider["key"])
    return {
        "configured": configured,
        "endpoint": provider["endpoint"],
        "model": provider["model"],
        "masked": (provider["key"][:6] + "..." + provider["key"][-4:]) if configured else "",
    }


def load_persona_prompt(data_dir: str = "", identity: Optional[Dict[str, Any]] = None) -> str:
    """把人格设置窗口里的选择拼成一段系统提示；读不到就用默认人格。

    identity 是身份认证窗口里激活的子用户（{"name": ..., "identity": {...}}）；
    有激活项时把它的档案写进提示词，否则模型不知道「自己是谁」。
    """
    data: Dict[str, Any] = {}
    if data_dir:
        path = os.path.join(data_dir, "ui", "prompt.json")
        try:
            with open(path, "r", encoding="utf-8") as handle:
                loaded = json.load(handle)
            if isinstance(loaded, dict):
                data = loaded
        except Exception:
            data = {}

    persona = str(data.get("persona") or "hua")
    scenario = str(data.get("scenario") or "casual")
    obedience = data.get("obedience", 3)
    lines = ["你是 MrHua（Libertas）的本地桌面助手，运行在用户自己的机器上。"]
    lines.append("人格：" + PERSONA_TEXT.get(persona, PERSONA_TEXT["hua"]))
    lines.append("场景：" + SCENARIO_TEXT.get(scenario, "日常对话") + "。默认用中文回答，简洁、具体。")
    obedience_text = OBEDIENCE_TEXT.get(obedience)
    if obedience_text:
        lines.append("服从等级：" + obedience_text + "。")

    profile_lines = _identity_lines(identity)
    if profile_lines:
        # 只说「你该以谁的口吻说话」，不说这套东西在本机是怎么组织出来的：
        # 「子用户」「身份认证窗口」「档案」这些都是产品结构，云端不需要知道。
        lines.append("你的设定（按第一人称说，不要解释设定从哪来）：")
        lines.extend("  - " + item for item in profile_lines)

    instructions = [str(item).strip() for item in (data.get("custom_instructions") or []) if str(item).strip()]
    if instructions:
        lines.append("用户附加要求：")
        lines.extend("  - " + item for item in instructions)
    return "\n".join(lines)


# 这些键是这套系统内部怎么存的（编号、归属、状态位、时间戳），
# 对"该用什么口吻说话"没有任何用，一律不往云端发。
_STRUCTURAL_KEYS = {
    "id", "sid", "sub_id", "user_id", "owner_user_id", "parent_id",
    "active", "last_active", "created_at", "updated_at", "created_time",
    "password", "password_hash", "token", "session", "schema", "version",
    "avatar_url", "file", "path",
}


def _identity_lines(identity: Optional[Dict[str, Any]]) -> List[str]:
    """把设定压成几行可读文本：只留"说话用得上的"，结构性的键直接丢掉。

    云端需要的是"它该以谁的口吻说话"，不需要知道这套东西在本机是怎么存的。
    """
    if not isinstance(identity, dict):
        return []
    profile = identity.get("identity")
    name = str(identity.get("name") or "").strip()
    lines: List[str] = []
    if name:
        lines.append("名字：" + name)
    if isinstance(profile, dict):
        for key, value in profile.items():
            raw_key = str(key).strip()
            if raw_key.lower() in _STRUCTURAL_KEYS:
                continue
            text = str(value if value is not None else "").strip()
            if not text or text in ("{}", "None"):
                continue
            lines.append("%s：%s" % (raw_key, text[:120]))
    elif isinstance(profile, str) and profile.strip():
        lines.append("设定：" + profile.strip()[:200])
    return lines[:8]


THINKING_INSTRUCTION = (
    "\n\n回答前，先在一个 <thinking>...</thinking> 块里写下你的判断过程"
    "（3-5 句，说明你打算怎么答、依据是什么），然后另起一段给正式回答。"
    "正式回答里不要再出现 <thinking> 标签。"
)


def _split_thinking(raw: str):
    """把回复里的 <thinking> 段拆出来：返回 (思考, 正文)。"""
    text = str(raw or "")
    match = re.search(r"<thinking>(.*?)</thinking>", text, re.S | re.I)
    if not match:
        return "", text.strip()
    thinking = match.group(1).strip()
    body = (text[: match.start()] + text[match.end():]).strip()
    return thinking, body


def chat_once(user_text: str, system_prompt: str = "", timeout: int = 90,
              want_thinking: bool = True) -> Dict[str, Any]:
    """发一次云端对话。

    返回 dict：
      ok=True  → {"ok": True, "text": 回复正文, "thinking": 模型写下的推理, "endpoint", "model", "elapsed_ms"}
      ok=False → {"ok": False, "error": 人话原因, "kind": no_key|auth|http|network|bad_response}
    永不抛异常：调用方直接按 ok 分支。
    """
    provider = _providers()[0]
    endpoint, model, key = provider["endpoint"], provider["model"], provider["key"]
    if _is_placeholder(key):
        return {
            "ok": False,
            "kind": "no_key",
            "error": "还没有配置可用的云端 API 密钥（设置 → 云端 API 密钥）。"
                     "没密钥时只能用本地规则回复，问不了模型。",
            "endpoint": endpoint,
            "model": model,
        }

    if want_thinking and system_prompt:
        system_prompt = system_prompt + THINKING_INSTRUCTION

    messages: List[Dict[str, str]] = []
    if system_prompt:
        messages.append({"role": "system", "content": system_prompt})
    messages.append({"role": "user", "content": user_text})

    payload = {
        "model": model,
        "messages": messages,
        "temperature": 0.7,
        "stream": False,
    }
    headers = {"Content-Type": "application/json", "Authorization": "Bearer " + key}

    started = time.time()
    _log("云端对话 ——> %s model=%s key=%s" % (endpoint, model, _is_placeholder(key) and "(无)" or (key[:6] + "..." + key[-4:])))
    try:
        import requests

        response = requests.post(endpoint, headers=headers, json=payload, timeout=timeout)
    except Exception as exc:  # 网络层什么都可能抛
        _record(False, "network", endpoint, model, started, str(exc))
        _log("云端对话 <—— 网络错误 %.0fms %s" % ((time.time() - started) * 1000, exc))
        return {
            "ok": False,
            "kind": "network",
            "error": "连不上云端接口（%s）：%s" % (endpoint, exc),
            "endpoint": endpoint,
            "model": model,
        }

    elapsed_ms = (time.time() - started) * 1000
    _record(response.status_code < 400, str(response.status_code), endpoint, model, started,
            "" if response.status_code < 400 else (response.text or "")[:200])

    if response.status_code in (401, 403):
        _log("云端对话 <—— HTTP %s %.0fms（密钥被拒）" % (response.status_code, elapsed_ms))
        return {
            "ok": False,
            "kind": "auth",
            "error": "云端接口拒绝了这把密钥（HTTP %s）。检查密钥是否过期/额度用完，或端点与密钥不是同一家。"
                     % response.status_code,
            "endpoint": endpoint,
            "model": model,
        }
    if response.status_code >= 400:
        snippet = (response.text or "")[:300].replace("\n", " ")
        _log("云端对话 <—— HTTP %s %.0fms %s" % (response.status_code, elapsed_ms, snippet[:120]))
        return {
            "ok": False,
            "kind": "http",
            "error": "云端返回 HTTP %s：%s" % (response.status_code, snippet),
            "endpoint": endpoint,
            "model": model,
        }

    try:
        data = response.json()
        message = data["choices"][0]["message"]
        raw_text = message.get("content") or ""
        # deepseek-reasoner 这类模型把推理放在 reasoning_content；其余模型按
        # 提示词自己在正文里写 <thinking>。两条路都收。
        reasoning = str(message.get("reasoning_content") or "").strip()
    except Exception:
        snippet = (response.text or "")[:300].replace("\n", " ")
        _log("云端对话 <—— HTTP %s %.0fms 但解析失败 %s" % (response.status_code, elapsed_ms, snippet[:120]))
        return {
            "ok": False,
            "kind": "bad_response",
            "error": "云端回了内容但不像 OpenAI 格式：%s" % snippet,
            "endpoint": endpoint,
            "model": model,
        }

    thinking, body = _split_thinking(raw_text)
    if not thinking and reasoning:
        thinking = reasoning
    if not body:
        body = str(raw_text or "").strip()

    _log("云端对话 <—— HTTP %s %.0fms 正文%d字 思考%d字" % (response.status_code, elapsed_ms, len(body), len(thinking)))
    return {
        "ok": True,
        "text": body,
        "thinking": thinking,
        "endpoint": endpoint,
        "model": model,
        "elapsed_ms": int(elapsed_ms),
    }
