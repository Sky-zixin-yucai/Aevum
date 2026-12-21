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
import json
import re
import shutil
import time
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
    return getattr(request.app.state.runtime.components, "tools", None)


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
        memory_id = memory.record_scan_memory(
            target=_target_of(params),
            scan_type=tool_name,
            content=content,
            raw_output=raw,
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
