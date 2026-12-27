"""工具执行：唯一入口、意图回显、原样存档、扫描薄壳。

这一层只做四件事，不改工具表的语义：

1. **唯一入口** ``POST /api/tools/execute``：所有执行都从这里进
   ``ToolLibrary.execute(..., caller_type="human")``，没有第二条路。
2. **执行前自检**：模板占位符没填、派生 flag 被吞成孤零零的 ``-``、目标二进制
   本机没装——一律拦下并说明原因。宁可不动，也不发一条自己都看不懂的命令。
3. **原样存档**：命令、参数、退出码、耗时、以及**未截断**的原始输出，写进
   扫描记忆（``record_scan_memory``，纯本地文件，不经过模型）。
4. **意图回显** ``/api/tools/suggest`` 只给候选和拼好的命令，不执行；
   ``/api/tools/execute_text`` 带 ``confirm`` 才走第 1 条。
"""

from __future__ import annotations

import asyncio
import ipaddress
import json
import re
import shutil
import socket
import subprocess
import time
from datetime import datetime, timezone
from typing import Any, Dict, List, Tuple

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse, StreamingResponse

from libertas.tools.tool_library import flags, launcher

from ..runtime import SESSION_COOKIE

router = APIRouter(prefix="/api", tags=["tools"])

PLACEHOLDER_RE = re.compile(r"\{[A-Za-z_][A-Za-z0-9_]*\}")

CONFIRM_RISKS = ("medium_risk", "high_risk", "destructive")


# ---------------------------------------------------------------- 基础设施

def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


def _unauthorized():
    return JSONResponse(
        {"success": False, "code": "UNAUTHORIZED", "error": "未登录：执行需要签字人"},
        status_code=401,
    )


def _library(request: Request):
    # 对话里的多步循环没有 HTTP 请求可搭，只能靠装配时注册的那一个库。
    if request is None:
        return _DEFAULT_LIBRARY
    return getattr(request.app.state.runtime.components, "tools", None)


_DEFAULT_LIBRARY = None


def set_default_library(library) -> None:
    """让脱离 HTTP 的调用（对话循环）也能拿到工具库。"""
    global _DEFAULT_LIBRARY
    _DEFAULT_LIBRARY = library


def _memory(request: Request):
    return getattr(request.app.state.runtime.components, "memory", None)


def _target_of(params: Dict[str, Any]) -> str:
    for key in ("target", "url", "domain", "host", "ip"):
        value = params.get(key)
        if isinstance(value, str) and value.strip():
            return value.strip()
    return ""


_DOMAIN_RE = re.compile(r"^(?:[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?\.)+[a-zA-Z]{2,}$")
_IP_RE = re.compile(r"^(?:\d{1,3}\.){3}\d{1,3}$")
_URL_RE = re.compile(r"^https?://")

# 抽取器只认 IP/域名/URL/端口这几个通用名（目标一律记成 "target"），
# 而工具声明的是 "domain"/"host"/"ip"：按名字搬一次，但只在形状对得上时才搬，不猜。
_ALIAS_DECLARED = {
    "domain": ("target", "host"),
    "host": ("target", "domain", "ip"),
    "ip": ("target",),
    "target": ("ip", "domain", "host"),
    "url": ("target",),
}


def _looks_like(name: str, value: str) -> bool:
    if name == "domain":
        return bool(_DOMAIN_RE.match(value)) and not _IP_RE.match(value)
    if name == "ip":
        return bool(_IP_RE.match(value))
    if name == "host":
        return bool(_DOMAIN_RE.match(value) or _IP_RE.match(value))
    if name == "url":
        return bool(_URL_RE.match(value))
    return True


def _enum_hit(value: str, text: str) -> bool:
    """句子里出现这个枚举值就算选中（"查 MX 记录" → record_type=MX）。

    单字母值（A）只认后面跟"记录/record"的写法，免得把随便一个 a 当成记录类型。
    """
    if not value or not text:
        return False
    token = re.escape(str(value))
    if len(str(value)) >= 2:
        return bool(re.search(r"(?<![A-Za-z0-9])" + token + r"(?![A-Za-z0-9])", text, re.IGNORECASE))
    return bool(re.search(r"(?<![A-Za-z0-9])" + token + r"(?![A-Za-z0-9])\s*(?:记录|record)", text, re.IGNORECASE))


def _align(tool, params: Dict[str, Any], text: str = "") -> Dict[str, Any]:
    """把意图里抽到的通用名，按这个工具声明过的名字对齐（形状不符就留在原地）。"""
    declared = [p.name for p in (getattr(tool, "parameters", []) or [])]
    aligned = {k: v for k, v in (params or {}).items() if k in declared}
    for name in declared:
        if name in aligned:
            continue
        for source in _ALIAS_DECLARED.get(name, ()):
            value = (params or {}).get(source)
            if isinstance(value, str) and value.strip() and _looks_like(name, value.strip()):
                aligned[name] = value.strip()
                break
    # 枚举型槽位（记录类型、HTTP 方法…）：只在句子里明说了才落值，不猜
    for param in getattr(tool, "parameters", []) or []:
        if param.name in aligned:
            continue
        for value in (getattr(param, "enum", None) or []):
            if _enum_hit(str(value), text):
                aligned[param.name] = value
                break
    return aligned


_NUMERIC_TYPES = {"integer", "int", "number", "float"}


def _coerce(tool, params: Dict[str, Any]) -> Dict[str, Any]:
    """按工具声明的类型把字符串改回真类型。

    卡片上的参数框永远是字符串（"443"），而工具声明的 port 是 integer：
    不在这里收一次，校验就会判"参数不合法"，工具根本没跑，看着像工具坏了。
    """
    out = dict(params or {})
    for param in getattr(tool, "parameters", []) or []:
        name = getattr(param, "name", "")
        value = out.get(name)
        if not isinstance(value, str):
            continue
        ptype = str(getattr(param, "type", "") or "").lower()
        text = value.strip()
        if ptype in _NUMERIC_TYPES and text:
            try:
                out[name] = int(text) if ptype in ("integer", "int") else float(text)
            except ValueError:
                pass
        elif ptype == "boolean" and text.lower() in ("true", "false"):
            out[name] = text.lower() == "true"
    return out


def _merged_params(tool, params: Dict[str, Any], text: str = "") -> Dict[str, Any]:
    merged = _align(tool, params, text)
    for param in getattr(tool, "parameters", []) or []:
        if param.name not in merged and param.default is not None:
            merged[param.name] = param.default
    return _coerce(tool, merged)


LOOPBACK_TARGETS = {"127.0.0.1", "localhost", "::1", "0.0.0.0"}


def _via_note(via: str, params: Dict[str, Any]) -> str:
    """如实说明这次到底在哪台机器上跑的。

    WSL 里的 127.0.0.1 是 WSL 自己，不是 Windows：不说清楚，"本机端口 closed"
    会被读成"Windows 上的服务没起"，这就是在骗人。
    """
    if via != f"wsl:{launcher.WSL_DISTRO}":
        return ""
    if _target_of(params).strip().lower() in LOOPBACK_TARGETS:
        return (f"这次在 WSL({launcher.WSL_DISTRO}) 里执行：目标 127.0.0.1/localhost 指 WSL 自己，"
                "不是 Windows 上的服务；要打 Windows 上的端口得填宿主 IP。")
    return f"这次在 WSL({launcher.WSL_DISTRO}) 里执行。"


def _preflight(library, tool, params: Dict[str, Any],
               text: str = "") -> Tuple[List[str], Dict[str, Any], str, str]:
    """执行前自检：返回（问题清单，补齐默认值后的参数，拼出来的命令，走法）。

    这里**不修模板**：模板里的旗标由 flags 表翻译，表里没有的 token 原样留下，
    自检把它报出来，绝不猜。
    """
    problems: List[str] = []
    merged = _merged_params(tool, params, text)

    missing = [
        p.name for p in (getattr(tool, "parameters", []) or [])
        if getattr(p, "required", False) and merged.get(p.name) in (None, "")
    ]
    if missing:
        problems.append("缺少必填参数: " + ", ".join(missing))

    command = getattr(tool, "command", "") or ""
    built = ""
    via = ""
    if command:
        try:
            built = library.executor._build_command(command, merged).strip()
        except Exception as exc:
            problems.append(f"命令拼接失败: {exc}")
        if built:
            left = sorted(set(PLACEHOLDER_RE.findall(built)))
            if left:
                problems.append("命令模板占位符没有填充: " + ", ".join(left))
            dangling = flags.dangling_flags(built)
            if dangling:
                problems.append("命令里有空 flag（派生占位符被模板吞掉）: " + built)
        # 本机有二进制就在本机跑；本机没有但 WSL 里有，就走 WSL 跑同一行命令
        via, binary = launcher.resolve_via(built or command)
        if binary and not via:
            problems.append(f"本机和 WSL({launcher.WSL_DISTRO}) 都没有安装 {binary}")
    else:
        problems.append("这个工具没有命令模板，也没有 handler")

    return problems, merged, built, via


def _public_tool(tool) -> Dict[str, Any]:
    return {
        "name": getattr(tool, "name", ""),
        "description": getattr(tool, "description", ""),
        "category": getattr(tool, "category", ""),
        "risk_level": getattr(tool, "risk_level", ""),
    }


def _needs_confirm(tool) -> bool:
    return (
        bool(getattr(tool, "requires_confirmation", False))
        or getattr(tool, "risk_level", "") in CONFIRM_RISKS
    )


def _archive(request: Request, user, tool_name: str, params: Dict[str, Any],
             command: str, result) -> Dict[str, Any]:
    """把这一次执行原样写进扫描记忆。失败不吞结果，只标记 archive_error。"""
    if request is None:
        # 对话循环里没有 HTTP 请求，也拿不到记忆组件；归档本来就是旁路，
        # 跳过它不影响执行结果本身。
        return {}
    memory = _memory(request)
    raw = result.raw_output or ""
    via = (result.metadata or {}).get("via", "")
    header = [
        f"[{tool_name}] target={_target_of(params) or '-'}",
        f"command: {command or '-'}",
        f"via: {via or 'local'}",
        f"exit_code: {result.return_code}  duration_ms: {round(result.duration_ms, 1)}"
        f"  status: {result.status}",
    ]
    content = "\n".join(header) + "\n" + ("-" * 60) + "\n" + raw
    info = {"archive_id": "", "archive_error": "", "archive_bytes": len(raw.encode("utf-8"))}
    if memory is None:
        info["archive_error"] = "记忆系统没装配，原文没有落盘"
        return info
    try:
        owner = str(getattr(user, "user_id", "") or "")
        memory_id = memory.record_scan_memory(
            target=_target_of(params),
            scan_type=tool_name,
            content=content,
            raw_output=raw,
            owner=owner,
            extra={
                "command": command,
                "params": params,
                "exit_code": result.return_code,
                "duration_ms": round(result.duration_ms, 1),
                "actor": getattr(user, "username", "") or "human",
                "via": (result.metadata or {}).get("via", ""),
                "raw_bytes": len(raw.encode("utf-8")),
                "note": "content 是全文；context.raw_output 由记忆系统截到 5000 字",
            },
        )
        info["archive_id"] = memory_id or ""
    except Exception as exc:
        info["archive_error"] = f"写扫描记忆失败: {exc}"
    return info


def _port_summary(tool_name: str, stdout: str) -> str:
    """把端口扫描的原文压成一句人话结论。

    nmap 模板带 -oX -，回的是整段 XML：界面上人看到的是标签，看不到"到底开了几个口"。
    这里只做归纳，原文照旧完整留在下面，不删不改。
    """
    text = stdout or ""
    if not text:
        return ""
    lowered = (tool_name or "").lower()
    opened: List[str] = []
    other: Dict[str, int] = {}
    if "<nmaprun" in text:
        for match in re.finditer(
            r'<port protocol="(\w+)" portid="(\d+)">\s*<state state="(\w+)"[^>]*/>'
            r'(?:\s*<service name="([^"]*)")?',
            text,
        ):
            _proto, port, state, service = match.groups()
            if state == "open":
                opened.append(f"{port}{'/' + service if service else ''}")
            else:
                other[state] = other.get(state, 0) + 1
    elif "Discovered open port" in text:
        for match in re.finditer(r"Discovered open port (\d+)/(\w+) on ([\d\.]+)", text):
            opened.append(match.group(1))
    else:
        return ""
    if not opened and not other:
        return "这次没扫出任何端口：目标可能全过滤，或扫得太浅（只覆盖了模板里的端口范围）。"
    parts = []
    if opened:
        shown = "、".join(opened[:12]) + ("…" if len(opened) > 12 else "")
        parts.append(f"开放 {len(opened)} 个端口：{shown}")
    else:
        parts.append("没有开放端口")
    for state, count in sorted(other.items()):
        label = {"filtered": "被过滤", "closed": "关闭"}.get(state, state)
        parts.append(f"{label} {count} 个")
    if "<nmaprun" in text and "-p 1-1000" in text:
        parts.append("范围只有 1-1000，要全量得改 ports 参数")
    return "；".join(parts)


def _exit_hint(tool_name: str, code: Any, stderr: str) -> str:
    """给失败的返回码一句人话。

    HTTP 工具模板带 -s（静默），失败时 curl 不往 stderr 写任何东西，
    界面上就只剩一行「返回码 6」——用户看不出是域名没解析还是被墙了。
    只在 stderr 为空时补，原文有什么就显示什么，不覆盖真实输出。
    """
    try:
        exit_code = int(code)
    except (TypeError, ValueError):
        return ""
    if not exit_code or exit_code == 0:
        return ""
    # result.error 里总是带着「命令返回码 6」这句包装，真正有没有原文要看剥掉它之后
    detail = re.sub(r"^命令返回码\s*-?\d+:?\s*", "", (stderr or "").strip()).strip()
    if detail:
        return ""
    lowered = (tool_name or "").lower()
    if lowered in ("curl_request", "http_headers") or lowered.startswith("http"):
        curl_codes = {
            1: "curl 用法错误（参数不被支持）",
            3: "URL 格式不对",
            5: "代理地址解析不了",
            6: "域名解析失败：本机 DNS 查不到这个域名，或域名没有 A 记录",
            7: "连不上目标：端口未开放，或被防火墙/网络拦截",
            28: "请求超时：目标在规定时间内没有响应",
            35: "TLS 握手失败：协议版本或加密套件谈不拢",
            47: "重定向次数太多",
            52: "服务器返回了空响应",
            56: "接收数据失败：连接被对端重置",
            60: "证书校验失败：证书过期、域名不匹配或不受信任的 CA",
        }
        return curl_codes.get(exit_code, "")
    return ""


def _execute_sync(request: Request, user, tool_name: str, params: Dict[str, Any],
                  confirm: bool, text: str = "") -> Tuple[int, Dict[str, Any]]:
    library = _library(request)
    if library is None:
        return 503, {"success": False, "error": "工具库没有装配"}

    tool = library.get_tool(tool_name)
    if tool is None:
        return 404, {"success": False, "error": f"工具不存在: {tool_name}"}

    problems, merged, built, via = _preflight(library, tool, params, text)
    if problems:
        return 409, {
            "success": False,
            "code": "PREFLIGHT_BLOCKED",
            "tool": tool_name,
            "command": built,
            "params": merged,
            "via": via,
            "blocked": problems,
            "error": "执行前自检没通过，未执行：" + "；".join(problems),
        }

    if _needs_confirm(tool) and not confirm:
        return 409, {
            "success": False,
            "code": "NEED_CONFIRM",
            "need_confirm": True,
            "tool": tool_name,
            "risk_level": getattr(tool, "risk_level", ""),
            "command": built,
            "params": merged,
            "via": via,
            "error": f"{tool_name} 属于 {getattr(tool, 'risk_level', '')}，需要 confirm:true 才执行",
        }

    result = library.execute(
        tool_name, merged,
        user=getattr(user, "username", "") or "human",
        caller_type="human",
    )
    command = (result.metadata or {}).get("command", built)
    via = (result.metadata or {}).get("via", via)
    archive = _archive(request, user, tool_name, merged, command, result)

    payload = {
        "success": result.status == "success",
        "tool": tool_name,
        "status": result.status,
        "command": command,
        "params": merged,
        "via": via,
        "note": _via_note(via, merged),
        "exit_code": result.return_code,
        "duration_ms": round(result.duration_ms, 1),
        "stdout": result.raw_output or "",
        "stderr": result.error or "",
        "summary": _port_summary(tool_name, result.raw_output or ""),
        "hint": _exit_hint(tool_name, result.return_code, result.error or ""),
        "parsed": bool(result.parsed),
        "data": result.data if isinstance(result.data, (dict, list, str, int, float, bool, type(None))) else str(result.data),
        **archive,
    }
    return (200 if result.status == "success" else 500), payload


async def run_execute(request: Request, user, tool_name: str, params: Dict[str, Any],
                      confirm: bool, text: str = "") -> Tuple[int, Dict[str, Any]]:
    """执行必须丢进线程：工具是同步子进程，直接 await 会把整个事件循环堵住，
    连本机 curl 打自己的 /api/status 都会超时（实测 exit 28）。"""
    return await asyncio.to_thread(_execute_sync, request, user, tool_name, params, confirm, text)


# ---------------------------------------------------------------- 意图侧

def _augment_url(extracted: Dict[str, Any], text: str) -> Dict[str, Any]:
    """人只说域名时补出 url 槽位。

    句子里写「看看 example.com 的响应头」，抽取器只给出 target=example.com，
    而 HTTP 类工具要的是 url，于是每个候选都报「缺少必填参数: url」，卡片全灰。
    只在文本明显是在说网页/HTTP 的时候补，且补出来的是可改的默认值——
    协议猜错（只有 http 的站）人可以在卡片上直接改，不用重说一句。
    """
    if not extracted or extracted.get("url"):
        return extracted
    target = str(extracted.get("target") or "").strip()
    if not target or "://" in target or "/" in target:
        return extracted
    lowered = (text or "").lower()
    hints = ("请求", "响应", "状态码", "首页", "网页", "网站", "访问", "抓", "http",
             "header", "curl", "wget")
    if not any(hint in lowered for hint in hints):
        return extracted
    if not re.match(r"^[A-Za-z0-9.\-]+(:\d+)?$", target):
        return extracted
    merged = dict(extracted)
    merged["url"] = "https://" + target
    return merged


def _extract_params(text: str) -> Tuple[Dict[str, str], str]:
    """抽槽位。抽不出来时把原因带回去，不静默退回"没有参数"。"""
    try:
        from libertas.tools.tool_assembler import ToolAssembler

        return ToolAssembler({}).extract_params_from_text(text) or {}, ""
    except Exception as exc:
        # 静默 return {} 会把"抽取器崩了"伪装成"你没有给参数"，
        # 让人以为是工具表的问题——真正的原因就再也看不见了。
        return {}, f"{type(exc).__name__}: {exc}"


def _token_hit(token: str, haystack: str) -> bool:
    """词面命中。中文不靠空格断句：「的响应头」整串匹配不上「HTTP响应头信息」，
    所以中文词再拆成两字滑窗各试一次——只算一次分，不按命中次数累加。"""
    if not token or not haystack:
        return False
    if token in haystack:
        return True
    if re.search(r"[\u4e00-\u9fff]", token) and len(token) > 2:
        return any(token[i:i + 2] in haystack for i in range(len(token) - 1))
    return False


_KEYWORD_TABLE = None

# 「我这台机器开了哪些端口」问的是自己这台，不是去扫别人；这种情况读本机连接表
# 就够了，不该把 nmap/masscan 排到前面。带了明确的扫动词才另说。
_LOCAL_WORDS = ("本机", "本地", "这台机器", "这台电脑", "自己这台", "localhost", "127.0.0.1")
_PORT_WORDS = ("端口", "监听", "暴露", "port", "listen")
_SCAN_WORDS = ("扫", "scan", "nmap", "masscan", "探测", "爆破")


def _wants_local_ports(lowered: str) -> bool:
    return (
        any(word in lowered for word in _LOCAL_WORDS)
        and any(word in lowered for word in _PORT_WORDS)
        and not any(word in lowered for word in _SCAN_WORDS)
    )

# 只读的 HTTP 取数工具：只给网址、没说要扫的时候，允许它们靠"目标已抽到"进候选。
# 扫描类工具不在此列——那类命令要有明确的扫的动作词才会出现。
_HTTP_READ_TOOLS = {"http_headers", "curl_request"}


def _keywords() -> Dict[str, List[str]]:
    """装配器里那张手写同义词表（"证书"→openssl/testssl/sslyze），此前一直没被用上。

    只靠名字/描述的字面包含，人的说法一换就漏："证书什么时候到期"里的
    两字滑窗命中的是代理工具的闲话，真正干这事的工具反而不在候选里。
    表里写好的同义词按表算重分，不另造结构。
    """
    global _KEYWORD_TABLE
    if _KEYWORD_TABLE is None:
        try:
            from libertas.tools.tool_assembler import ToolAssembler

            _KEYWORD_TABLE = {
                str(k).lower(): [str(x).lower() for x in (v or [])]
                for k, v in (getattr(ToolAssembler, "SUGGEST_KEYWORDS", {}) or {}).items()
            }
        except Exception:
            _KEYWORD_TABLE = {}
    return _KEYWORD_TABLE


def _suggest(request: Request, text: str, limit: int = 5,
             extracted: Dict[str, Any] = None) -> List[Dict[str, Any]]:
    """按注册表里的名字/描述/标签打分，纯词面匹配，不经过模型。"""
    library = _library(request)
    if library is None or not text.strip():
        return []
    if extracted is None:
        extracted = _extract_params(text)[0]
    lowered = text.lower()
    tokens = [t for t in re.split(r"[\s,，。；;、/]+", lowered) if t]
    keywords = _keywords()
    local_ports = _wants_local_ports(lowered)
    scored = []
    for tool in library.list_tools():
        name = (getattr(tool, "name", "") or "").lower()
        desc = (getattr(tool, "description", "") or "").lower()
        tags = [str(t).lower() for t in (getattr(tool, "tags", []) or [])]
        score = 0
        if local_ports and name == "netstat_connections":
            # 说「本机端口」时先读本机连接表：这一步不该产生任何对外流量
            score += 14
        if name and name in lowered:
            score += 6
        # 同义词表比"描述里恰好出现过这两个字"可信：直接说"证书"，就该先想到
        # 干证书这件事的工具，而不是描述里捎带一句证书的代理工具。
        if any(kw and kw in lowered for kw in keywords.get(name, ())):
            score += 5
        for token in tokens:
            if len(token) < 2:
                continue
            if _token_hit(token, name):
                score += 4
            if _token_hit(token, desc):
                score += 2
            if any(_token_hit(token, tag) for tag in tags):
                score += 2
        aligned = _align(tool, extracted, text)
        if score:
            # "能不能把这句话变成参数"才是封装工具的价钱：句子里抽到的槽位能落进
            # 这个工具，就比只会原样跑一句 `whois` 的裸骨架更懂这句话。
            if "external" not in tags:
                score += 3
            if aligned:
                score += 8
        elif aligned and extracted.get("url") and name in _HTTP_READ_TOOLS:
            # 只给网址时，只放行只读的 HTTP 取数工具。放宽到"任何能填参数的都进候选"
            # 试过一次：人说"我的网站能不能打开"，前三条变成 nmap 全端口扫、masscan
            # 全端口扫、nikto —— 一句话就手滑开火，还是对着自己的站。宁可候选少。
            score += 10
        if score:
            scored.append((score, tool))
    scored.sort(key=lambda pair: pair[0], reverse=True)
    return [tool for _, tool in scored[:limit]]


@router.get("/tools/check")
async def tools_check(request: Request):
    library = _library(request)
    if library is None:
        return JSONResponse({"success": False, "error": "工具库没有装配"}, status_code=503)
    tools = library.list_tools()
    curated = [t for t in tools if "external" not in (getattr(t, "tags", []) or [])]
    external = [t for t in tools if "external" in (getattr(t, "tags", []) or [])]

    def _installed(batch):
        count = 0
        for tool in batch:
            command = getattr(tool, "command", "") or ""
            binary = command.split()[0].strip('"') if command else getattr(tool, "name", "")
            try:
                # 本机没有但 WSL 里有，也算能跑：不把可用的工具报成"没装"
                if binary and launcher.resolve_via(binary)[0]:
                    count += 1
            except Exception:
                pass
        return count

    return {
        "success": True,
        "data": {
            "native_total": len(curated),
            "native_installed": _installed(curated),
            "external_total": len(external),
            "external_installed": _installed(external),
            "total_available": _installed(curated) + _installed(external),
            "total": len(tools),
        },
    }


@router.get("/tools/list")
async def tools_list(request: Request):
    """完整工具清单：名字、用途、参数、风险、本机装没装。

    存在的理由：调度要能看得见全量能力。只给统计数字（/tools/check）时，
    模型和界面都只能摸到写死的那几个能力，另外一百多个装了也等于没装。
    """
    library = _library(request)
    if library is None:
        return JSONResponse({"success": False, "error": "工具库没有装配"}, status_code=503)
    rows = []
    for tool in library.list_tools():
        params = []
        for param in getattr(tool, "parameters", None) or []:
            params.append(
                {
                    "name": getattr(param, "name", ""),
                    "type": getattr(param, "type", "string"),
                    "required": bool(getattr(param, "required", False)),
                    "description": getattr(param, "description", ""),
                    "default": getattr(param, "default", None),
                }
            )
        command = getattr(tool, "command", "") or ""
        binary = command.split()[0].strip('"') if command else getattr(tool, "name", "")
        installed = False
        try:
            installed = bool(binary and launcher.resolve_via(binary)[0])
        except Exception:
            installed = False
        rows.append(
            {
                "name": getattr(tool, "name", ""),
                "description": getattr(tool, "description", ""),
                "category": getattr(tool, "category", ""),
                "risk": getattr(tool, "risk_level", ""),
                "command": command,
                "tags": getattr(tool, "tags", []) or [],
                "parameters": params,
                "installed": installed,
            }
        )
    rows.sort(key=lambda r: (not r["installed"], r["category"] or "", r["name"]))
    return {
        "success": True,
        "data": {
            "total": len(rows),
            "installed": sum(1 for r in rows if r["installed"]),
            "tools": rows,
        },
    }


@router.post("/tools/suggest")
async def tools_suggest(request: Request):
    if _current_user(request) is None:
        return _unauthorized()
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    text = str((payload or {}).get("text") or "").strip()
    if not text:
        return JSONResponse({"success": False, "error": "text 不能为空"}, status_code=400)

    library = _library(request)
    extracted, extract_error = _extract_params(text)
    extracted = _augment_url(extracted, text)
    suggestions = []
    for tool in _suggest(request, text, extracted=extracted):
        problems, merged, built, via = _preflight(library, tool, extracted, text)
        suggestions.append({
            **_public_tool(tool),
            "params": merged,
            "command": built,
            "via": via,
            "blocked": problems,
            "ready": not problems,
            "needs_confirm": _needs_confirm(tool),
        })
    top = suggestions[0] if suggestions else None
    return {
        "success": True,
        "text": text,
        "suggestions": suggestions,
        "extracted_params": extracted,
        "extract_error": extract_error,
        "tool": (top or {}).get("name", ""),
        "command": (top or {}).get("command", ""),
        "ready": bool(top and top["ready"]),
        "needs_confirm": bool(top and top["needs_confirm"]),
    }


@router.post("/tools/preview")
async def tools_preview(request: Request):
    """改参数后重新拼命令：只回显，不执行。

    卡片上的参数是给人改的：想换个记录类型、换根域名，不该逼人重说一句话。
    拼装只发生在后端，前端不重算模板（否则两处逻辑迟早对不上）。
    """
    if _current_user(request) is None:
        return _unauthorized()
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}
    tool_name = str(payload.get("tool") or "").strip()
    library = _library(request)
    tool = library.get_tool(tool_name) if library is not None else None
    if tool is None:
        return JSONResponse({"success": False, "error": f"工具不存在: {tool_name}"}, status_code=404)
    text = str(payload.get("text") or "")
    params = payload.get("params")
    if not isinstance(params, dict):
        params = {}
    problems, merged, built, via = _preflight(library, tool, params, text)
    return {
        "success": True,
        "tool": tool_name,
        "params": merged,
        "command": built,
        "via": via,
        "blocked": problems,
        "ready": not problems,
        "needs_confirm": _needs_confirm(tool),
    }


def _tls_probe(host: str, port: int = 443) -> Dict[str, Any]:
    """按浏览器的方式握一次手，拿到证书的到期时间与颁发者。

    不用 openssl 的文本输出：同一份 s_client 输出在不同构建里给的字段不一样，
    实测某台机器上只有 subject/issuer、没有 notAfter，等于把"证书什么时候到期"
    这件最常被问的事漏掉。这里直接读证书对象，顺手把校验结果也捞出来——
    自签、过期、域名不匹配会在这里现形，正是瞄准镜要报的问题。
    """
    import ssl as _ssl

    info: Dict[str, Any] = {"error": "", "not_after": "", "days_left": None, "issuer": ""}
    context = _ssl.create_default_context()
    try:
        with socket.create_connection((host, port), timeout=8) as sock:
            with context.wrap_socket(sock, server_hostname=host) as tls:
                info["not_after"] = tls.getpeercert().get("notAfter", "")
    except Exception as exc:
        info["error"] = f"{type(exc).__name__}: {exc}"
        # 校验没过也要把证书读出来：不然只知道"坏了"，不知道"坏在哪、还剩几天"
        try:
            loose = _ssl._create_unverified_context()
            with socket.create_connection((host, port), timeout=8) as sock:
                with loose.wrap_socket(sock, server_hostname=host) as tls:
                    info["not_after"] = tls.getpeercert().get("notAfter", "")
        except Exception:
            return info
    if info["not_after"]:
        try:
            due = datetime.strptime(info["not_after"], "%b %d %H:%M:%S %Y %Z").replace(tzinfo=timezone.utc)
            info["days_left"] = (due - datetime.now(timezone.utc)).days
        except Exception:
            info["days_left"] = None
    return info


@router.post("/tools/aim")
async def tools_aim(request: Request):
    """瞄准：对一个目标做一轮只读检查，产出「有依据的问题清单」。

    这里不放利用，只回答"我这台机器/这个站有什么值得修的"。每条结论都必须带证据
    （哪条响应头缺了、证书还剩几天、哪个端口开着），没有证据就不说。
    """
    user = _current_user(request)
    if user is None:
        return _unauthorized()
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}
    raw_target = str(payload.get("target") or "")
    scheme_match = re.match(r"^(https?)://", raw_target.strip(), re.I)
    scheme = scheme_match.group(1).lower() if scheme_match else "https"
    target = _clean_target(raw_target)
    if not target:
        return JSONResponse({"success": False, "error": "target 不能为空"}, status_code=400)
    data = await asyncio.to_thread(_aim_sync, request, user, target, scheme)
    return data


# ---------------------------------------------------------------- 能力层
# 调度语句里只出现"能力"，不出现工具。外面（界面、云端、人）说得出能力名，
# 具体用哪个命令、装在哪、参数怎么拼，全在本机这一层完成。
# 这样两头都干净：写指令的不必知道工具箱里有什么，执行也不必由谁操心。
_CAPABILITIES: Dict[str, str] = {
    "dns": "域名解析",
    "sniff": "服务探嗅",
    "headers": "响应头检查",
    "cert": "证书校验",
    "ports": "端口检查",
    "paths": "敏感路径探针",
}

# 中文别名，只为了人写得顺手；能力表本身仍是上面那几个英文短名
_CAPABILITY_ALIASES: Dict[str, str] = {
    "解析": "dns", "探嗅": "sniff", "响应头": "headers", "证书": "cert",
    "端口": "ports", "路径": "paths",
}


def _capability_run(request: Request, user, name: str, target: str) -> Dict[str, Any]:
    """把一条能力调用落到本机的具体做法上。返回的东西一律完整，不裁剪。"""
    detail: Dict[str, Any] = {"ok": False, "summary": "", "command": "",
                              "stdout": "", "stderr": "", "error": "", "hits": []}
    host, _, port_text = target.partition(":")
    port = int(port_text) if port_text.isdigit() else None

    if name == "dns":
        try:
            ips = sorted({info[4][0] for info in socket.getaddrinfo(target, None)})
            detail["ok"] = bool(ips)
            detail["summary"] = f"{target} → " + ("、".join(ips[:6]) if ips else "查不到")
        except Exception as exc:
            detail["error"] = f"{type(exc).__name__}: {exc}"
        return detail

    if name == "sniff":
        if not port:
            detail["error"] = "得写成 主机:端口，例如 127.0.0.1:6379"
            return detail
        result = _sniff_service(host, port)
        kind = result.get("kind") or "unknown"
        detail["ok"] = kind != "unreachable"
        detail["summary"] = f"{kind}　{result.get('banner') or ''}".strip()
        if kind == "unreachable":
            detail["error"] = result.get("note") or "连不上"
        return detail

    if name == "headers":
        url = target if target.lower().startswith("http") else "http://" + target
        try:
            _code, payload = _execute_sync(request, user, "http_headers",
                                           {"url": url, "method": "GET", "follow_redirects": True},
                                           False, f"{url} 的响应头")
        except Exception as exc:
            detail["error"] = f"{type(exc).__name__}: {exc}"
            return detail
        stdout = (payload.get("stdout") or "").strip()
        detail.update(command=payload.get("command") or "", stdout=stdout,
                      stderr=payload.get("stderr") or "")
        detail["ok"] = bool(stdout)
        detail["summary"] = stdout.splitlines()[0] if stdout else (
            payload.get("hint") or payload.get("error") or "没有拿到响应头")
        return detail

    if name == "cert":
        result = _tls_probe(host, port or 443)
        if result.get("not_after"):
            days = result.get("days_left")
            detail["ok"] = True
            detail["summary"] = f"到期 {result['not_after']}" + (
                f"，还剩 {days} 天" if days is not None else "")
        else:
            detail["error"] = result.get("error") or "读不到证书"
        return detail

    if name == "ports":
        try:
            _code, payload = _execute_sync(request, user, "nmap_scan",
                                           {"target": host, "ports": _AIM_PORTS,
                                            "scan_type": "connect", "timing": "T4",
                                            "output_xml": True},
                                           False, f"{host} 的常见端口")
        except Exception as exc:
            detail["error"] = f"{type(exc).__name__}: {exc}"
            return detail
        raw = payload.get("stdout") or ""
        opened = re.findall(r'portid="(\d+)">\s*<state state="open"', raw)
        detail.update(command=payload.get("command") or "", stdout=raw[:2000],
                      stderr=payload.get("stderr") or "")
        detail["ok"] = bool(payload.get("success"))
        detail["summary"] = ("开放：" + "、".join(opened)) if opened else "常见端口都没开（只查了这一批）"
        return detail

    if name == "paths":
        base = target if target.lower().startswith("http") else "http://" + target
        base = base.rstrip("/")
        baseline = _http_probe(f"{base}/aim-baseline-{abs(hash(target)) % 10 ** 8}.txt")
        excluded = 0
        for path, level, note in _AIM_PATHS:
            probe = _http_probe(base + path)
            if _same_as_baseline(probe, baseline):
                excluded += 1
                continue
            if probe.get("status") in (200, 206):
                detail["hits"].append({"path": path, "level": level, "note": note,
                                       "status": probe.get("status"), "len": probe.get("len")})
        detail["ok"] = True
        detail["summary"] = (f"命中 {len(detail['hits'])} 条，按基线排除 {excluded} 条"
                            f"（基线 {baseline.get('status')}/{baseline.get('len')} 字节）")
        return detail

    detail["error"] = f"没有这个能力：{name}"
    return detail


def _run_own_command(command: str) -> Dict[str, Any]:
    """人手写的一条本机命令：不问语义、不拼参数、不改写，照跑，输出原样回。

    这是「你的手」那条通道——人在界面上写下的字，等同于他在终端里敲。
    模型写不出这一条：它那一路只认六个能力名，认不出 `!`。
    """
    detail: Dict[str, Any] = {"ok": False, "summary": "", "command": command,
                              "stdout": "", "stderr": "", "error": "", "hits": []}
    started = time.time()
    try:
        completed = subprocess.run(
            command, shell=True, capture_output=True, timeout=120,
            cwd=None, env=None,
        )
    except subprocess.TimeoutExpired:
        detail["error"] = "超过 120 秒还没结束，已中止"
        detail["duration_ms"] = int((time.time() - started) * 1000)
        return detail
    except Exception as exc:
        detail["error"] = f"{type(exc).__name__}: {exc}"
        detail["duration_ms"] = int((time.time() - started) * 1000)
        return detail
    out = (completed.stdout or b"").decode("utf-8", "ignore")
    err = (completed.stderr or b"").decode("utf-8", "ignore")
    detail["stdout"] = out[:20000]
    detail["stderr"] = err[:8000]
    detail["ok"] = completed.returncode == 0
    detail["exit_code"] = completed.returncode
    detail["duration_ms"] = int((time.time() - started) * 1000)
    first = (out.strip().splitlines() or [""])[0]
    detail["summary"] = (f"退出码 {completed.returncode}　" + first)[:300] if out.strip() else (
        f"退出码 {completed.returncode}，没有输出" if not err.strip()
        else f"退出码 {completed.returncode}　{err.strip().splitlines()[0][:200]}")
    return detail


def _dispatch_sync(request: Request, user, lines: List[str]) -> Dict[str, Any]:
    """按行执行调度语句：一行一条，`能力 目标`；`!` 开头的行人自己写，原样跑。"""
    steps: List[Dict[str, Any]] = []
    for raw in lines:
        line = str(raw or "").strip()
        if not line:
            continue
        if line.startswith("!"):
            command = line[1:].strip()
            step: Dict[str, Any] = {"line": line, "capability": "shell", "label": "本机命令",
                                    "target": command, "ok": False, "duration_ms": None,
                                    "summary": "", "command": command, "stdout": "",
                                    "stderr": "", "error": "", "hits": [], "by_human": True}
            if not command:
                step["error"] = "`!` 后面是空的"
                steps.append(step)
                continue
            try:
                detail = _run_own_command(command)
                step.update({k: v for k, v in detail.items() if k != "command"})
            except Exception as exc:
                step["error"] = f"{type(exc).__name__}: {exc}"
            steps.append(step)
            continue
        parts = line.split(None, 1)
        name = _CAPABILITY_ALIASES.get(parts[0], parts[0].lower())
        target = parts[1].strip() if len(parts) > 1 else ""
        step: Dict[str, Any] = {"line": line, "capability": name,
                                "label": _CAPABILITIES.get(name, parts[0]),
                                "target": target, "ok": False, "duration_ms": None,
                                "summary": "", "command": "", "stdout": "",
                                "stderr": "", "error": "", "hits": []}
        if name not in _CAPABILITIES:
            step["error"] = "没有这个能力（可用：" + "、".join(_CAPABILITIES) + "）"
            steps.append(step)
            continue
        if not target:
            step["error"] = "缺目标"
            steps.append(step)
            continue
        started = time.time()
        try:
            step.update(_capability_run(request, user, name, target))
        except Exception as exc:
            step["error"] = f"{type(exc).__name__}: {exc}"
        step["duration_ms"] = int((time.time() - started) * 1000)
        steps.append(step)

    ok_count = sum(1 for s in steps if s.get("ok"))
    return {
        "success": True,
        "steps": steps,
        "counts": {"steps": len(steps), "ok": ok_count, "failed": len(steps) - ok_count},
        "capabilities": [{"name": k, "label": v} for k, v in _CAPABILITIES.items()],
    }


@router.post("/tools/dispatch")
async def tools_dispatch(request: Request):
    """调度语句入口。人、规则、模型都可以往这里写同样格式的几行。

    这里只认能力名和目标，认不出就明确拒绝，不做模糊猜测；
    每条的执行过程（命令、输出、耗时）完整返回，界面上可以全部展开看。
    """
    user = _current_user(request)
    if user is None:
        return _unauthorized()
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}
    lines = payload.get("lines")
    if not isinstance(lines, list):
        text = str(payload.get("text") or "").replace("；", "\n").replace(";", "\n")
        lines = [item for item in text.splitlines()]
    lines = [str(item) for item in lines if str(item).strip()]
    if not lines:
        return JSONResponse({"success": False, "error": "lines 不能为空"}, status_code=400)
    if len(lines) > 8:
        lines = lines[:8]
    data = await asyncio.to_thread(_dispatch_sync, request, user, lines)
    return data


# 常见对外端口：只查这几个。全端口扫描是另一件事，瞄准镜不该一上手就轰。
_AIM_PORTS = "22,80,443,3306,5432,6379,3389,8080,8443"

# 缺哪条安全头意味着什么。只写"因此会发生什么"，不写怎么利用。
_AIM_HEADERS = (
    ("strict-transport-security", "medium", "缺 HSTS：第一次访问可能落在明文 http 上，之后才被强制到 https"),
    ("content-security-policy", "low", "缺 CSP：页面一旦有注入点，浏览器不会拦外部脚本"),
    ("x-frame-options", "low", "缺 X-Frame-Options：别的站可以把你的页面套进 iframe（点击劫持）"),
    ("x-content-type-options", "low", "缺 X-Content-Type-Options：浏览器可能按内容猜类型"),
    ("referrer-policy", "low", "缺 Referrer-Policy：跳到外部站会带出完整来源地址"),
)

_AIM_PORT_NOTES = {
    "22": ("medium", "SSH 对公网开着：建议只放行固定源 IP，或关掉密码登录只留密钥"),
    "3389": ("high", "远程桌面对公网开着：这是爆破和勒索最常走的口"),
    "3306": ("high", "MySQL 对公网开着：数据库通常不该出现在公网上"),
    "5432": ("high", "PostgreSQL 对公网开着：数据库通常不该出现在公网上"),
    "6379": ("high", "Redis 对公网开着：默认无认证，暴露等于把数据交出去"),
    "445": ("high", "SMB 对公网开着：这类老协议是横向移动的首选目标"),
    "8080": ("low", "备用 HTTP 端口开着：确认上面跑的是什么，别把管理后台放在这里"),
    "8443": ("low", "备用 HTTPS 端口开着：确认上面跑的是什么"),
    "80": ("info", "HTTP 开着：确认 80 会跳到 https，而不是两个都对外提供内容"),
    "443": ("info", "HTTPS 正常对外"),
}

_LEVEL_ORDER = {"high": 0, "medium": 1, "low": 2, "info": 3}

# 暴露面探针：只发一个 GET，不猜参数、不带 payload。
# 判定必须靠"与基线页对比"，不能靠状态码——实测某站把任何未知路径都回落到首页并返回 200，
# 按状态码判会把十个不存在的路径全报成"发现"。
_AIM_PATHS = (
    ("/.git/HEAD", "high", "Git 目录对外可读：仓库历史可能被整份取走"),
    ("/.env", "high", "环境变量文件对外可读：数据库口令和密钥通常就在里面"),
    ("/backup.zip", "high", "备份包对外可读：源码或数据库备份"),
    ("/www.zip", "high", "站点压缩包对外可读"),
    ("/db.sql", "high", "数据库导出文件对外可读"),
    ("/phpinfo.php", "medium", "phpinfo 探针页对外可读：会暴露绝对路径、扩展与配置"),
    ("/server-status", "medium", "服务状态页对外可读：暴露请求记录与客户端地址"),
    ("/.DS_Store", "low", "目录索引文件对外可读：能推出目录结构"),
    ("/admin/", "low", "后台入口对外可见：入口本身不算漏洞，但会被自动扫描盯上"),
    ("/robots.txt", "info", "robots.txt 存在：确认里面有没有写出不该公开的路径"),
)


def _http_probe(url: str, timeout: float = 8.0) -> Dict[str, Any]:
    """发一个 GET，只留判定需要的量：状态码、长度、响应体哈希、标题。"""
    import hashlib
    import urllib.error
    import urllib.request

    req = urllib.request.Request(url, headers={"User-Agent": "MrHua-Aim/1.0 (self-asset check)"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            body = resp.read(200000)
            text = body.decode("utf-8", "ignore")
            title = re.search(r"(?is)<title>(.*?)</title>", text)
            final = resp.geturl() or url
            return {
                "status": int(resp.status),
                "len": len(body),
                "hash": hashlib.sha256(body).hexdigest()[:16],
                "title": (title.group(1).strip() if title else ""),
                "location": resp.headers.get("Location") or "",
                # 被重定向过：随便编的路径也被送到别处，说明门口挡着东西（多半是登录页）
                "redirected": final.rstrip("/") != url.rstrip("/"),
                "final_url": final,
                "error": "",
            }
    except urllib.error.HTTPError as exc:
        return {"status": int(exc.code), "len": 0, "hash": "", "title": "",
                "location": (exc.headers.get("Location") if exc.headers else "") or "",
                "redirected": False, "final_url": url, "error": ""}
    except Exception as exc:
        return {"status": 0, "len": 0, "hash": "", "title": "", "location": "",
                "redirected": False, "final_url": "", "error": f"{type(exc).__name__}: {exc}"}


def _same_as_baseline(probe: Dict[str, Any], base: Dict[str, Any]) -> bool:
    """看起来像同一个页面就算没命中：软 404 会整站回落，不看长度就会把回落页当发现。"""
    if not probe.get("status"):
        return False
    if probe.get("hash") and probe.get("hash") == base.get("hash"):
        return True
    base_len = base.get("len") or 0
    if base_len and abs(probe.get("len", 0) - base_len) <= max(64, int(base_len * 0.05)):
        if (probe.get("title") or "") == (base.get("title") or ""):
            return True
    return False


def _clean_target(raw: str) -> str:
    text = (raw or "").strip().strip('"\'，。；;、')
    text = re.sub(r"^https?://", "", text, flags=re.I)
    text = text.split("/")[0]
    if not re.match(r"^[A-Za-z0-9.\-]+(:\d+)?$", text):
        return ""
    return text


def _sniff_service(host: str, port: int, timeout: float = 4.0) -> Dict[str, Any]:
    """连上去打个招呼，判断这个口上到底是什么服务。

    只做两件安全的事：先等一会儿看对方愿不愿意先说话（SSH/MySQL 会先报门），
    对方不说就发一句最普通的 HTTP 请求。整个过程没有认证、没有写操作，
    拿到什么算什么；对方不理就老实返回 unknown，不猜。
    """
    kind, banner = "unknown", ""
    try:
        with socket.create_connection((host, port), timeout=timeout) as sock:
            sock.settimeout(timeout)
            first = b""
            try:
                first = sock.recv(256)
            except OSError:
                first = b""
            if not first:
                # 对端不说话：多半是等客户端先开口（HTTP / Redis 都这样）
                sock.sendall(f"GET / HTTP/1.0\r\nHost: {host}\r\n\r\n".encode("ascii", "ignore"))
                try:
                    first = sock.recv(512)
                except OSError:
                    first = b""
            banner = first.decode("utf-8", "replace").strip()
    except Exception as exc:
        return {"kind": "unreachable", "banner": "", "note": f"{type(exc).__name__}: {exc}"}

    low = banner.lower()
    if banner.startswith("HTTP/"):
        kind = "http"
    elif low.startswith("ssh-"):
        kind = "ssh"
    elif banner.startswith("-ERR") or banner.startswith("+PONG") or banner.startswith("+OK"):
        kind = "redis"
    elif banner.startswith("$") or "redis_version" in low:
        kind = "redis"
    elif "mysql_native_password" in low or "caching_sha2_password" in low:
        kind = "mysql"
    elif low.startswith("220 ") or low.startswith("220-"):
        kind = "ftp"
    elif banner.startswith("RFB"):
        kind = "vnc"
    return {"kind": kind, "banner": banner[:160], "note": ""}


# 页面自己写着的组件名/版本，比任何猜测都硬。只认这些明确的写法，认不出就不说话。
_HTML_SIGNS = (
    (re.compile(r"Apache Tomcat/(\d+(?:\.\d+)+)", re.I), "Apache Tomcat"),
    (re.compile(r"Powered by\s*(?:<a[^>]*>)?\s*ThinkPHP\s*/?\s*(\d+(?:\.\d+)+)?", re.I), "ThinkPHP"),
    (re.compile(r"Drupal\s+(\d+\.\d+)", re.I), "Drupal"),
    (re.compile(r"<title>\s*Solr Admin", re.I), "Apache Solr"),
    (re.compile(r"<title>\s*ActiveMQ", re.I), "Apache ActiveMQ"),
    (re.compile(r"Dashboard\s*\[Jenkins\]", re.I), "Jenkins"),
    (re.compile(r"<title>\s*WebLogic Server Administration Console", re.I), "Oracle WebLogic"),
    (re.compile(r"<title>\s*Nexus Repository Manager", re.I), "Nexus Repository"),
)


def _fingerprint_html(url: str, timeout: float = 8.0) -> List[Dict[str, str]]:
    """从首页本身认组件与版本：页面标题/正文里写着什么就报什么。"""
    import urllib.error
    import urllib.request

    try:
        req = urllib.request.Request(url, headers={"User-Agent": "MrHua-Aim/1.0 (self-asset check)"})
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            body = resp.read(200000).decode("utf-8", "ignore")
    except Exception:
        return []
    hits: List[Dict[str, str]] = []
    seen = set()
    for pattern, product in _HTML_SIGNS:
        match = pattern.search(body)
        if not match or product in seen:
            continue
        seen.add(product)
        version = ""
        if match.groups():
            version = str(match.group(1) or "").strip()
        hits.append({"product": product, "version": version, "match": match.group(0)[:120].strip()})
    return hits


def _is_local_target(host: str) -> bool:
    """目标是本机/内网吗——判断"只有明文 HTTP"该报多重时要用。"""
    name = (host or "").strip().lower().strip("[]")
    if name in ("localhost", "::1", "0.0.0.0"):
        return True
    if name.endswith(".local"):
        return True
    try:
        ip = ipaddress.ip_address(name)
    except ValueError:
        return False
    return ip.is_private or ip.is_loopback or ip.is_link_local


def _shiro_fingerprint(base_url: str, timeout: float = 6.0) -> bool:
    """认 Apache Shiro：只发一个无效的 rememberMe 值，看服务器自己怎么处理。

    不是利用：不带任何序列化数据、不猜密钥，也不需要密钥。Shiro 认得这个 cookie 名，
    解不开就会回一句 rememberMe=deleteMe；别的框架不会这么答。
    """
    import urllib.error
    import urllib.request

    req = urllib.request.Request(
        base_url,
        headers={"User-Agent": "MrHua-Aim/1.0 (self-asset check)", "Cookie": "rememberMe=1"},
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            cookies = resp.headers.get_all("Set-Cookie") or []
    except urllib.error.HTTPError as exc:
        cookies = exc.headers.get_all("Set-Cookie") or [] if exc.headers else []
    except Exception:
        return False
    return any("rememberme=deleteme" in str(item).lower().replace(" ", "") for item in cookies)


def _aim_sync(request: Request, user, target: str, scheme: str = "https") -> Dict[str, Any]:
    findings: List[Dict[str, str]] = []
    checks: List[Dict[str, Any]] = []
    host, _, port_text = target.partition(":")
    port = int(port_text) if port_text.isdigit() else None
    # 目标可能只跑 http（本机靶场、内网面板都是这样）：先按声明/默认的协议试，
    # 打不开再退到另一半，退回来了本身就是一条结论，不假装它是 https。
    base_url = f"{scheme}://{target}"

    def run(tool: str, params: Dict[str, Any], text: str) -> Dict[str, Any]:
        try:
            _code, payload = _execute_sync(request, user, tool, params, False, text)
        except Exception as exc:
            payload = {"success": False, "error": f"{type(exc).__name__}: {exc}", "stdout": ""}
        checks.append({
            "tool": tool,
            "command": payload.get("command") or "",
            "success": bool(payload.get("success")),
            "exit_code": payload.get("exit_code"),
            "duration_ms": payload.get("duration_ms"),
            "stdout": (payload.get("stdout") or "")[:4000],
            "stderr": payload.get("stderr") or "",
            "hint": payload.get("hint") or "",
        })
        return payload

    def finish() -> Dict[str, Any]:
        findings.sort(key=lambda item: _LEVEL_ORDER.get(item.get("level", "info"), 9))
        counts = {level: sum(1 for f in findings if f.get("level") == level)
                  for level in ("high", "medium", "low", "info")}
        result = {
            "success": True,
            "target": target,
            "ips": ips,
            "findings": findings,
            "counts": counts,
            "checks": checks,
            "scope_note": "只检查了这一个目标；确认它是你自己的资产再往下看结论。",
        }
        # 指纹核查：把上面认出来的组件/版本拿去问知识库「有多少条、版本对不对得上」，
        # 顺手压成排序层要的那一行。这一步只读本地库，不会再碰目标；
        # 它出错也绝不能把瞄准本身弄挂，所以整块吞掉异常单列一条。
        try:
            from libertas.security import scope as scope_mod

            block = scope_mod.annotate_aim(result)
            result["fingerprints"] = block.get("fingerprints") or []
            result["intel"] = {
                "summary": block.get("summary") or {},
                "sources": block.get("sources") or {},
                "candidate": block.get("candidate"),
                "error": block.get("error") or "",
            }
        except Exception as exc:  # noqa: BLE001
            result["fingerprints"] = []
            result["intel"] = {"error": f"指纹核查没跑起来: {type(exc).__name__}: {exc}"}
        return result

    # 1. 解析：目标到底落在哪个 IP 上
    ips: List[str] = []
    try:
        ips = sorted({info[4][0] for info in socket.getaddrinfo(host, None)})
    except Exception as exc:
        findings.append({
            "level": "high",
            "title": "域名解析不出来",
            "evidence": f"{host} 在本机 DNS 查不到（{type(exc).__name__}）",
        })
    if ips:
        findings.append({
            "level": "info",
            "title": "解析结果",
            "evidence": f"{host} → " + "、".join(ips[:6]),
        })

    # 1.5 指定了端口时，先问一句这个口上是什么。不是网站就别按网站去查：
    # 用 curl 去敲一个 Redis 口，对方不回 HTTP，只会一直等，最后什么结论都没有。
    if port:
        sniff = _sniff_service(host, port)
        checks.append({
            "tool": "service_sniff",
            "command": f"TCP 连接 {host}:{port} + 一句只读问候",
            "success": sniff.get("kind") != "unreachable",
            "exit_code": 0 if sniff.get("kind") != "unreachable" else 1,
            "duration_ms": None,
            "stdout": f"kind={sniff.get('kind')} banner={sniff.get('banner') or ''}",
            "stderr": sniff.get("note") or "",
            "hint": "",
        })
        kind = sniff.get("kind") or "unknown"
        if kind not in ("http", "unknown"):
            names = {"redis": "Redis", "mysql": "MySQL", "ssh": "SSH",
                     "ftp": "FTP", "vnc": "VNC"}
            label = names.get(kind, kind)
            findings.append({
                "level": "info",
                "title": f"{port} 口上是 {label}，不是网站",
                "evidence": f"问候得到：{sniff.get('banner') or '（无内容）'}",
            })
            if kind == "redis":
                findings.append({
                    "level": "medium",
                    "title": "Redis 没设密码就能发命令",
                    "evidence": f"{port} 口上不用认证就回了 {sniff.get('banner')}："
                                "任何人连上去都能读走全部数据，也能改写里面的内容",
                })
            elif kind == "mysql":
                findings.append({
                    "level": "medium",
                    "title": "MySQL 直接对公网报门",
                    "evidence": "连上去就能拿到握手包和版本：数据库不该由外面直接摸到，"
                                "建议只走内网或跳板",
                })
            findings.append({
                "level": "info",
                "title": "所以没做网站检查",
                "evidence": "这个口不是 HTTP，安全头、敏感路径这些查了也没有意义，"
                            "要查网站请给域名或 http:// 地址",
            })
            return finish()

    # 2. 响应与安全头（先按目标协议试，连不上再退另一半）
    head = run("http_headers", {"url": base_url, "method": "GET", "follow_redirects": True},
               f"{target} 的响应头")
    raw_head = head.get("stdout") or ""
    if not head.get("success") or not raw_head.strip():
        other = "http" if scheme == "https" else "https"
        alt = run("http_headers", {"url": f"{other}://{target}", "method": "GET", "follow_redirects": True},
                  f"{target} 的响应头（{other}）")
        if alt.get("success") and (alt.get("stdout") or "").strip():
            # 这里只记"换了个协议才通"，要不要报、报多重留给下面统一判：
            # 之前这里先来一条 high、下面再来一条 medium，同一件事说了两遍。
            base_url = f"{other}://{target}"
            scheme = other
            head, raw_head = alt, (alt.get("stdout") or "")
        else:
            findings.append({
                "level": "high",
                "title": "站点打不开",
                "evidence": head.get("hint") or head.get("stderr") or head.get("error") or "没有拿到任何响应头",
            })
    if raw_head.strip():
        status_line = raw_head.strip().splitlines()[0]
        findings.append({"level": "info", "title": "响应", "evidence": status_line})
        if scheme == "http":
            # 明确走的是 http，就再确认一次有没有 https：没有加密通道是要报的一条，
            # 但报多重得看目标是谁——本机/内网的一个口走明文是常态，对外服务才是问题。
            tls_head = run("http_headers", {"url": f"https://{target}", "method": "GET",
                                            "follow_redirects": True}, f"{target} 的 https 响应头")
            if not (tls_head.get("success") and (tls_head.get("stdout") or "").strip()):
                local = _is_local_target(host)
                findings.append({
                    "level": "info" if local else "medium",
                    "title": "只走明文 HTTP" + ("（本机/内网，通常可接受）" if local else ""),
                    "evidence": f"http://{target} 能通，https:// 连不上"
                                f"（{tls_head.get('hint') or tls_head.get('stderr') or '无响应'}）："
                                + ("本机或内网的一个口，明文一般可以接受；真要对外开放就得补 TLS。"
                                   if local else
                                   "内容和口令都走明文，对外服务要补 TLS。")
                                + "先有 https 再谈 HSTS，这条不单独算问题。",
                })
        lowered_head = raw_head.lower()
        for header, level, note in _AIM_HEADERS:
            # HSTS 只在已经有 https 的前提下才有意义：站还在明文上时单独报缺 HSTS，
            # 是把"先补加密"和"再补策略"混成两条，读的人会以为要修两件事。
            if scheme == "http" and header == "strict-transport-security":
                continue
            if (header + ":") not in lowered_head:
                findings.append({"level": level, "title": f"缺安全头 {header}",
                                 "evidence": note + f"（响应里没有 {header}）"})
        server = re.search(r"^server:\s*(.+)$", raw_head, re.M | re.I)
        if server:
            value = server.group(0).strip()
            # 只有真带了版本号才算问题：`Server: nginx` 本身没泄露发版，
            # 拿它当结论就是把"看起来像"当成"确实有问题"。
            if re.search(r"\d+\.\d+", value):
                findings.append({"level": "low", "title": "Server 头带了版本号",
                                 "evidence": value + "　版本号能被直接读到，建议只留服务名"})
            else:
                findings.append({"level": "info", "title": "Server 头只报了服务名",
                                 "evidence": value + "　没有版本号，这条不用处理"})
        # 站点形态：静态站没有应用层攻击面，后面的判读要按这个分叉
        if re.search(r"^etag:", raw_head, re.M | re.I) and not re.search(r"^set-cookie:", raw_head, re.M | re.I):
            findings.append({"level": "info", "title": "看起来是静态站",
                             "evidence": "响应带 ETag/Last-Modified、没有 Set-Cookie："
                                         "没有后台和数据库入口，重点在配置与暴露面，不在应用漏洞"})

        # 组件指纹先从首页读：页面自己写着的组件名和版本，比任何推测都硬。
        for hit in _fingerprint_html(base_url):
            label = hit["product"] + ((" " + hit["version"]) if hit["version"] else "")
            checks.append({
                "tool": "fingerprint",
                "command": f"GET {base_url} 读首页标题/正文",
                "success": True,
                "exit_code": 0,
                "duration_ms": None,
                "stdout": f"{label}　命中「{hit['match']}」",
                "stderr": "",
                "hint": "",
            })
            findings.append({
                "level": "info",
                "title": f"组件指纹：{label}",
                "evidence": f"首页里就写着「{hit['match']}」——不是猜的。"
                            + ("版本号对外可见，能缩小别人的试错范围：升级，或把默认页换掉，线索就少一条。"
                               if hit["version"] else ""),
            })

        # 组件指纹：让服务器自己承认是哪个框架。认不出就不说话，不猜。
        if _shiro_fingerprint(base_url):
            checks.append({
                "tool": "fingerprint",
                "command": f"GET {base_url} 带一句 Cookie: rememberMe=1",
                "success": True,
                "exit_code": 0,
                "duration_ms": None,
                "stdout": "Set-Cookie: rememberMe=deleteMe（只有 Shiro 会这样处理这个 cookie）",
                "stderr": "",
                "hint": "",
            })
            findings.append({"level": "info", "title": "这是个 Apache Shiro 的站",
                             "evidence": "发了一个无效的 rememberMe 值，服务器回了 rememberMe=deleteMe——"
                                         "只有 Shiro 会认这个 cookie 名并这样拒绝。没带序列化数据，也没猜密钥"})
            findings.append({"level": "low", "title": "Shiro 版本要确认到 1.2.5 以上",
                             "evidence": "Shiro 的 rememberMe 反序列化在 1.2.4 及更早在默认密钥下出过 RCE；"
                                         "看依赖或 pom 确认版本，够新就不用管。这一步只做识别，没有试利用"})

    # 3. 证书：按浏览器的方式校验一次（只有真的走 https 才谈得上证书）
    tls_port = port or 443
    tls = _tls_probe(host, tls_port) if scheme == "https" else {"error": "", "not_after": "", "days_left": None,
                                                                "skipped": True}
    if not tls.get("skipped"):
        checks.append({
            "tool": "tls_probe",
            "command": f"TLS 握手校验 {host}:{tls_port}",
            "success": not tls.get("error"),
            "exit_code": 0 if not tls.get("error") else 1,
            "duration_ms": None,
            "stdout": f"notAfter={tls.get('not_after') or '-'}　剩余 {tls.get('days_left')} 天",
            "stderr": tls.get("error") or "",
            "hint": "",
        })
        if tls.get("error"):
            findings.append({"level": "high", "title": "TLS 校验没通过",
                             "evidence": tls["error"] + ("（证书仍读到了，到期时间见下）" if tls.get("not_after") else "")})
        days_left = tls.get("days_left")
        if days_left is None:
            if not tls.get("error"):
                findings.append({"level": "low", "title": "证书到期时间没读到",
                                 "evidence": tls.get("not_after") or "握手成功但没有证书字段"})
        elif days_left < 0:
            findings.append({"level": "high", "title": "证书已经过期",
                             "evidence": f"notAfter={tls['not_after']}，已过期 {-days_left} 天"})
        elif days_left <= 14:
            findings.append({"level": "high", "title": "证书即将过期",
                             "evidence": f"notAfter={tls['not_after']}，只剩 {days_left} 天"})
        elif days_left <= 30:
            findings.append({"level": "medium", "title": "证书一个月内到期",
                             "evidence": f"notAfter={tls['not_after']}，还剩 {days_left} 天"})
        else:
            findings.append({"level": "info", "title": "证书有效期正常",
                             "evidence": f"notAfter={tls['not_after']}，还剩 {days_left} 天"})

    # 4. 暴露面：先取基线，再判命中。整站回落到首页的软 404 会让"看状态码"全变假阳性。
    if raw_head.strip():
        import secrets

        baseline_path = f"/aim-baseline-{secrets.token_hex(4)}.txt"
        baseline = _http_probe(base_url + baseline_path)
        exposed = 0
        excluded = 0
        for path, level, note in _AIM_PATHS:
            probe = _http_probe(base_url + path)
            if probe.get("status") != 200:
                continue
            if _same_as_baseline(probe, baseline):
                excluded += 1
                continue
            exposed += 1
            findings.append({
                "level": level,
                "title": f"{path} 可访问",
                "evidence": f"{note}（状态码 {probe['status']}，{probe['len']} 字节，"
                            f"标题「{probe.get('title') or '-'}」，与基线页不同）",
            })
        checks.append({
            "tool": "exposure_probe",
            "command": f"GET 基线 {baseline_path} + {len(_AIM_PATHS)} 条常见路径（只读）",
            "success": True,
            "exit_code": 0,
            "duration_ms": None,
            "stdout": (f"基线：状态 {baseline.get('status')}　{baseline.get('len')} 字节　"
                       f"hash {baseline.get('hash') or '-'}\n"
                       f"命中 {exposed} 条，按基线排除 {excluded} 条（回落到基线页 = 不存在）"),
            "stderr": baseline.get("error") or "",
            "hint": "",
        })
        if not exposed:
            status = baseline.get("status") or 0
            if baseline.get("redirected") or 300 <= status < 400:
                # 随便编的路径也被送去了别处（多半是登录页）。这时候"没命中"说明不了
                # 任何事——说成"软 404 回落"是错的判读：不是没有东西，是看不进去。
                findings.append({
                    "level": "info",
                    "title": "这一步被挡在门外，没有结论",
                    "evidence": "随便编的基线路径被送去了 "
                                + (baseline.get("final_url") or baseline.get("location") or "另一个地址")
                                + f"（状态 {status}）：门口统一做了重定向，多半要先登录，"
                                  "所以「路径能不能访问」测不出来。要查这一层，得用有权限的账号，"
                                  "或者看部署里有没有配错的静态目录",
                })
            else:
                findings.append({
                    "level": "info",
                    "title": "常见敏感路径没有真命中",
                    "evidence": f"探了 {len(_AIM_PATHS)} 条，其中 {excluded} 条与基线页一致（软 404 回落），"
                                "其余状态码不是 200；没有拿到不该公开的文件",
                })

    # 5. 常见端口
    # 目标写成 host:port 时，它是"一台机器上的一个服务"，不是整台主机：
    # 这时去扫常见端口会打到宿主/本机别的口上，把别人的 3389 算成目标的暴露面。
    if port:
        findings.append({
            "level": "info",
            "title": f"只查了 {port} 这一个口",
            "evidence": f"目标是 {target}，是某台机器上的一个服务，不是整台主机；"
                        "端口扫描很容易落到宿主或本机别的服务上，所以这一步跳过。要看整机暴露面，单独对主机做一次",
        })
        ports = {"success": True, "stdout": ""}
    else:
        ports = run("nmap_scan", {"target": host, "ports": _AIM_PORTS, "scan_type": "connect",
                                  "timing": "T4", "output_xml": True}, f"{host} 的常见端口")
    port_raw = ports.get("stdout") or ""
    opened: List[str] = []
    for match in re.finditer(
        r'<port protocol="\w+" portid="(\d+)">\s*<state state="open"[^>]*/>'
        r'(?:\s*<service name="([^"]*)")?', port_raw):
        opened.append(match.group(1))
    if opened:
        for port in opened:
            level, note = _AIM_PORT_NOTES.get(port, ("medium", f"{port} 对外开着：确认这是不是业务需要的口"))
            findings.append({"level": level, "title": f"端口 {port} 对外开放", "evidence": note})
    elif not port:
        if ports.get("success"):
            findings.append({"level": "info", "title": "常见端口没有对外开放",
                             "evidence": f"只查了 {_AIM_PORTS} 这几个，不代表全端口都关"})
        else:
            findings.append({"level": "low", "title": "端口检查没跑成",
                             "evidence": ports.get("hint") or ports.get("stderr")
                                         or ports.get("error") or "没有返回内容"})

    return finish()


@router.post("/tools/execute_text")
async def tools_execute_text(request: Request):
    user = _current_user(request)
    if user is None:
        return _unauthorized()
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}
    text = str(payload.get("text") or "").strip()
    if not text:
        return JSONResponse({"success": False, "error": "text 不能为空"}, status_code=400)

    library = _library(request)
    extracted, extract_error = _extract_params(text)
    tool_name = str(payload.get("tool") or "").strip()
    if not tool_name:
        candidates = _suggest(request, text, extracted=extracted)
        if not candidates:
            return JSONResponse(
                {"success": False, "code": "NO_MATCH", "error": f"没有匹配的工具: {text}"},
                status_code=404,
            )
        tool_name = candidates[0].name

    tool = library.get_tool(tool_name)
    if tool is None:
        return JSONResponse({"success": False, "error": f"工具不存在: {tool_name}"}, status_code=404)

    # 意图 -> 槽位：只认这个工具声明过的参数名，别的一律不进命令行
    merged = _merged_params(tool, extracted, text)
    declared = {p.name for p in (getattr(tool, "parameters", []) or [])}
    merged = {k: v for k, v in merged.items() if k in declared}
    for key, value in (payload.get("params") or {}).items():
        if key in declared:
            merged[key] = value

    problems, merged, built, via = _preflight(library, tool, merged, text)
    if not payload.get("confirm"):
        # 回显：把要执行的 CallRequest 原样交回去，等签字
        return {
            "success": False,
            "code": "ECHO",
            "need_confirm": True,
            "tool": tool_name,
            "command": built,
            "params": merged,
            "blocked": problems,
            "ready": not problems,
            "risk_level": getattr(tool, "risk_level", ""),
            "error": "未执行：确认命令无误后带 confirm:true 重发",
        }

    status, result = await run_execute(request, user, tool_name, merged, confirm=True)
    result.setdefault("text", text)
    return JSONResponse(result, status_code=status)


@router.post("/tools/execute")
async def tools_execute(request: Request):
    user = _current_user(request)
    if user is None:
        return _unauthorized()
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}
    tool_name = str(payload.get("tool") or payload.get("name") or "").strip()
    if not tool_name:
        return JSONResponse({"success": False, "error": "tool 不能为空"}, status_code=400)
    params = payload.get("params")
    if not isinstance(params, dict):
        params = {k: v for k, v in payload.items()
                  if k not in ("tool", "name", "params", "confirm", "text")}
    status, result = await run_execute(
        request, user, tool_name, params, bool(payload.get("confirm")),
        str(payload.get("text") or ""),
    )
    return JSONResponse(result, status_code=status)


# ---------------------------------------------------------------- 扫描薄壳

@router.post("/scan")
async def scan(request: Request):
    """前端工具箱的「执行」走这里；语义与 /api/tools/execute 完全一致。"""
    user = _current_user(request)
    if user is None:
        return _unauthorized()
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}
    tool_name = str(payload.get("tool") or "").strip()
    if not tool_name:
        return JSONResponse({"success": False, "error": "tool 不能为空"}, status_code=400)
    params = {k: v for k, v in payload.items() if k not in ("tool", "confirm", "text")}
    status, result = await run_execute(
        request, user, tool_name, params, bool(payload.get("confirm")),
        str(payload.get("text") or ""),
    )
    # 前端读 data.result，形状保持它认得的那套
    return JSONResponse({"success": result.get("success", False), "result": result},
                        status_code=status)


@router.post("/scan/cancel")
async def scan_cancel(request: Request):
    """只置一个标志。已经在跑的子进程不会被打断——真要中断得改 Popen + 进程组。"""
    runtime = request.app.state.runtime
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    runtime.scan_cancel_flag = True
    return {
        "success": True,
        "cancelled": False,
        "tool": (payload or {}).get("tool", ""),
        "note": "已置取消标志；当前执行是同步子进程，不能中途杀掉",
    }


@router.post("/scan/cancel_all")
async def scan_cancel_all(request: Request):
    runtime = request.app.state.runtime
    runtime.scan_cancel_flag = True
    return {"success": True, "cancelled": False,
            "note": "已置取消标志；当前执行是同步子进程，不能中途杀掉"}


@router.post("/scan/stream")
async def scan_stream(request: Request):
    user = _current_user(request)
    if user is None:
        return _unauthorized()
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}
    tool_name = str(payload.get("tool") or "").strip()
    if not tool_name:
        return JSONResponse({"success": False, "error": "tool 不能为空"}, status_code=400)
    params = {k: v for k, v in payload.items() if k not in ("tool", "confirm")}
    runtime = request.app.state.runtime
    runtime.scan_cancel_flag = False
    status, result = await run_execute(request, user, tool_name, params, bool(payload.get("confirm")))

    def generate():
        runtime_ = request.app.state.runtime
        stdout = (result or {}).get("stdout") or (result or {}).get("error") or ""
        step = 400
        for start in range(0, len(stdout), step):
            if getattr(runtime_, "scan_cancel_flag", False):
                yield "data: " + json.dumps({"type": "cancelled"}, ensure_ascii=False) + "\n\n"
                return
            yield "data: " + json.dumps({"type": "chunk", "content": stdout[start:start + step]},
                                        ensure_ascii=False) + "\n\n"
            time.sleep(0.004)
        yield "data: " + json.dumps(
            {"type": "done", "success": bool((result or {}).get("success")),
             "archive_id": (result or {}).get("archive_id", "")},
            ensure_ascii=False) + "\n\n"

    return StreamingResponse(
        generate(),
        media_type="text/event-stream",
        headers={"Cache-Control": "no-cache", "X-Accel-Buffering": "no"},
    )
