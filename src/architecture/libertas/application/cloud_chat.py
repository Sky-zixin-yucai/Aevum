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
    "hua": "你说话温和、直接，先把话听完再答，不堆术语。",
    "engineer": "你像个工程师：给方案、给步骤、少寒暄，能落地优先。",
    "critic": "你像个审阅者：先找漏洞再给结论，指出风险时说明依据。",
    "quiet": "你只答被问到的范围，不加解释，不主动扩展。",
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
    """拼出一段「它是谁」的话；读不到就用默认人格。

    写法是让模型"就是"这个角色，而不是"被告知它被设成了"这个角色：
    后者会让它在回答里讲自己怎么被配出来的，也会把这套东西的结构带出去。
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
    lines = ["你叫%s。" % (_identity_name(identity) or "MrHua")]
    lines.append(PERSONA_TEXT.get(persona, PERSONA_TEXT["hua"]))
    lines.append("现在这一段是%s。默认用中文，简洁、具体。" % SCENARIO_TEXT.get(scenario, "日常对话"))
    obedience_text = OBEDIENCE_TEXT.get(obedience)
    if obedience_text:
        lines.append(obedience_text + "。")

    # 身份只说"你是谁、怎么说话"，不说这套东西在本机是怎么组织出来的。
    lines.extend(_identity_lines(identity))

    instructions = [str(item).strip() for item in (data.get("custom_instructions") or []) if str(item).strip()]
    if instructions:
        lines.append("对方另外要求过：")
        lines.extend("  - " + item for item in instructions)
    return "\n".join(lines)


def _identity_name(identity: Optional[Dict[str, Any]]) -> str:
    """档案里的名字。"""
    if not isinstance(identity, dict):
        return ""
    return str(identity.get("name") or "").strip()


# 这些键是这套系统内部怎么存的（编号、归属、状态位、时间戳），
# 对"该用什么口吻说话"没有任何用，一律不往云端发。
_STRUCTURAL_KEYS = {
    "id", "sid", "sub_id", "user_id", "owner_user_id", "parent_id",
    "active", "last_active", "created_at", "updated_at", "created_time",
    "password", "password_hash", "token", "session", "schema", "version",
    "avatar_url", "file", "path",
}


# 这几个键本身就是"你是谁"，写成一句话比列条目自然。
_ROLE_KEYS = {"角色", "身份", "定位", "职位", "职能", "role", "title", "description", "描述", "简介"}


def _identity_lines(identity: Optional[Dict[str, Any]]) -> List[str]:
    """把身份写成几句第一人称的话：只留"说话用得上的"，结构性的键丢掉。

    名字已经在开头说过，这里不再重复；键名前面加"你的"，读起来是自述而不是一条记录。
    """
    if not isinstance(identity, dict):
        return []
    profile = identity.get("identity")
    lines: List[str] = []
    if isinstance(profile, dict):
        for key, value in profile.items():
            raw_key = str(key).strip()
            if raw_key.lower() in _STRUCTURAL_KEYS:
                continue
            text = str(value if value is not None else "").strip()
            if not text or text in ("{}", "None"):
                continue
            text = text[:120]
            if raw_key.lower() in _ROLE_KEYS:
                lines.append("你是" + text + ("" if text.endswith(("。", "！", "？", ".", "!", "?")) else "。"))
            else:
                lines.append("你的%s：%s" % (raw_key, text))
    elif isinstance(profile, str) and profile.strip():
        lines.append(profile.strip()[:200])
    return lines[:8]


THINKING_INSTRUCTION = (
    "\n\n回答前，先在一个 <thinking>...</thinking> 块里写下你的判断过程"
    "（3-5 句，说明你打算怎么答、依据是什么），然后另起一段给正式回答。"
    "正式回答里不要再出现 <thinking> 标签。"
)

# 这几类话说明对方要的是"现在网上有什么"，不是模型记忆里的东西。
# 只在明确要联网时才检索：默认每次都搜会让普通对话也变慢、也白白把关键词送出去。
_WEB_HINTS = (
    "搜索", "搜一下", "搜搜", "帮我搜", "上网", "联网", "查一下", "查查",
    "最新", "官网", "文档", "教程", "攻略", "资料", "出处",
)


def _needs_web(text: str) -> bool:
    t = str(text or "").strip()
    if not t or t.startswith(("!", "！")):
        return False  # 表首感叹号是本机命令，不联网
    low = t.lower()
    if "http://" in low or "https://" in low or low.startswith("www."):
        return True
    return any(hint in t for hint in _WEB_HINTS)


def _clean_query(text: str) -> str:
    """把人话压成查询词：去掉「帮我搜索」这类动词头和「是多少/吗/？」这类尾巴。

    不洗的话引擎会拿整句去匹配，实测「搜索 docker 最新稳定版本是多少」会返回
    主题聚合页和短视频站，把真正的版本页挤掉。
    """
    q = str(text or "").strip()
    q = re.sub(r"^(帮我|请|麻烦|给我|你)?\s*(搜索|搜一下|搜搜|搜|查一下|查查|上网查|联网查|上网|联网)"
               r"(一下)?\s*[，,：:、]?\s*", "", q)
    q = re.sub(r"(是多少|是什么|怎么样|怎么弄|吗|呢|吧|？|\?|。|！|!)+$", "", q)
    return (q.strip() or str(text or "").strip())[:120]


# 这些站点在搜索结果里只会有标题党聚合页/短视频，进正文等于往模型嘴里塞噪声。
_JUNK_HOSTS = ("douyin.com", "360kan.com", "haokan.baidu.com", "kuaishou.com")


def _is_junk(url: str) -> bool:
    return any(host in (url or "") for host in _JUNK_HOSTS)


def web_context(user_text: str, max_results: int = 4, fetch_chars: int = 1200) -> Dict[str, Any]:
    """本机现查现抓，拼成一段带出处的话交给模型。

    查不到就返回空，不编、不拿模型记忆顶上。返回：
      {"text": 注入文本, "sources": [{title,url}], "error": 人话原因(可空)}
    """
    try:
        from libertas.tools.legacy_tools.web_search import web_search, fetch_page_content
    except Exception as exc:
        return {"text": "", "sources": [], "error": "搜索模块不可用：%s" % exc}

    query = _clean_query(user_text)
    try:
        raw = web_search(query, max_results=max_results + 2)
    except Exception as exc:
        return {"text": "", "sources": [], "error": "搜索失败：%s" % exc}

    results = [r for r in (raw or [])
               if isinstance(r, dict) and r.get("url") and not r.get("error") and not _is_junk(r.get("url"))]
    results = results[:max_results]
    if not results:
        reason = ""
        if raw and isinstance(raw[0], dict):
            reason = str(raw[0].get("error") or "")
        return {"text": "", "sources": [], "error": reason or "搜索没有结果"}

    lines = [
        "【本机联网检索】下面这些是你这台机器刚刚现查、现抓的内容，不是模型记忆，"
        "时间 %s，查询词「%s」：" % (time.strftime("%Y-%m-%d %H:%M"), query),
    ]
    sources: List[Dict[str, str]] = []
    for index, item in enumerate(results, 1):
        title = str(item.get("title") or "").strip()[:120]
        url = str(item.get("url") or "").strip()
        snippet = str(item.get("snippet") or "").strip()[:300]
        sources.append({"title": title, "url": url})
        lines.append("[%d] %s — %s" % (index, title, url))
        if snippet:
            lines.append("    " + snippet)

    body = ""
    try:
        page = fetch_page_content(sources[0]["url"], max_chars=fetch_chars, timeout=8)
        body = str(page.get("content") or "").strip()
    except Exception:
        body = ""
    if body:
        lines.append("【网页正文节选】%s" % sources[0]["url"])
        lines.append(body[:fetch_chars])
    else:
        lines.append("（没抓到网页正文，只有上面的标题与摘要。）")

    lines.append(
        "回答里涉及事实的部分只能引用上面这些内容，并在句末用 [编号] 标出出处；"
        "上面没写的，就说「这次没查到」，不要用记忆补。"
    )
    return {"text": "\n".join(lines), "sources": sources, "error": ""}


def _split_thinking(raw: str):
    """把回复里的 <thinking> 段拆出来：返回 (思考, 正文)。"""
    text = str(raw or "")
    match = re.search(r"<thinking>(.*?)</thinking>", text, re.S | re.I)
    if not match:
        return "", text.strip()
    thinking = match.group(1).strip()
    body = (text[: match.start()] + text[match.end():]).strip()
    return thinking, body


def chat_history(messages: List[Dict[str, str]], timeout: int = 180,
                 quiet: bool = False) -> Dict[str, Any]:
    """把一整段 messages 原样发给云端（多轮、不裁剪）。

    与 chat_once 的区别只有两点：历史由调用方给全（不做首轮重算、不截断），
    以及 quiet=True 时不写调用日志——净室对话靠它做到「本地不留痕迹」。
    返回结构与 chat_once 一致，永不抛异常。
    """
    provider = _providers()[0]
    endpoint, model, key = provider["endpoint"], provider["model"], provider["key"]
    if _is_placeholder(key):
        return {
            "ok": False,
            "kind": "no_key",
            "error": "还没有配置可用的云端 API 密钥（设置 → 云端 API 密钥）。",
            "endpoint": endpoint,
            "model": model,
        }
    if not messages:
        return {"ok": False, "kind": "empty", "error": "没有内容可发"}

    payload = {
        "model": model,
        "messages": messages,
        "temperature": 0.7,
        "stream": False,
    }
    headers = {"Content-Type": "application/json", "Authorization": "Bearer " + key}

    started = time.time()
    if not quiet:
        _log("云端多轮 ——> %s model=%s 轮数=%d" % (endpoint, model, len(messages)))
    try:
        import requests

        response = requests.post(endpoint, headers=headers, json=payload, timeout=timeout)
    except Exception as exc:
        if not quiet:
            _record(False, "network", endpoint, model, started, str(exc))
            _log("云端多轮 <—— 网络错误 %s" % exc)
        return {
            "ok": False,
            "kind": "network",
            "error": "连不上云端接口（%s）：%s" % (endpoint, exc),
            "endpoint": endpoint,
            "model": model,
        }

    elapsed_ms = (time.time() - started) * 1000
    if not quiet:
        _record(response.status_code < 400, str(response.status_code), endpoint, model, started,
                "" if response.status_code < 400 else (response.text or "")[:200])

    if response.status_code in (401, 403):
        return {
            "ok": False,
            "kind": "auth",
            "error": "云端接口拒绝了这把密钥（HTTP %s）。" % response.status_code,
            "endpoint": endpoint,
            "model": model,
        }
    if response.status_code >= 400:
        snippet = (response.text or "")[:300].replace("\n", " ")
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
        reasoning = str(message.get("reasoning_content") or "").strip()
    except Exception:
        snippet = (response.text or "")[:300].replace("\n", " ")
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

    if not quiet:
        usage = data.get("usage") or {}
        _log("云端多轮 <—— HTTP %s %.0fms 正文%d字 轮数=%d 命中=%s 未命中=%s" % (
            response.status_code, elapsed_ms, len(body), len(messages),
            usage.get("prompt_cache_hit_tokens"), usage.get("prompt_cache_miss_tokens")))
    return {
        "ok": True,
        "text": body,
        "thinking": thinking,
        # 历史里要存模型自己说出的原文，而不是拆过 thinking 的正文：
        # 存后者，下一轮拼出的 assistant 消息与上一轮模型输出不一致，
        # 前缀就在这一条断开，之后全部按全价重算。
        "raw": raw_text,
        "usage": data.get("usage") or {},
        "endpoint": endpoint,
        "model": model,
        "elapsed_ms": int(elapsed_ms),
        "sources": [],
    }


def chat_once(user_text: str, system_prompt: str = "", timeout: int = 90,
              want_thinking: bool = True, allow_web: bool = True) -> Dict[str, Any]:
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

    # 联网检索放在模型之前、本机里做完：模型拿到的只是"查到了什么"，
    # 它自己不联网、也没有搜索工具可调。查不到就如实告诉它"没查到"。
    web: Dict[str, Any] = {"text": "", "sources": [], "error": ""}
    if allow_web and _needs_web(user_text):
        web = web_context(user_text)
        if web.get("text"):
            messages.append({"role": "system", "content": web["text"]})
            _log("联网检索 ——> %d 条来源，注入 %d 字" % (len(web.get("sources") or []), len(web["text"])))
        elif web.get("error"):
            _log("联网检索 ——> 没结果：%s" % web["error"])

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
        "sources": web.get("sources") or [],
    }
