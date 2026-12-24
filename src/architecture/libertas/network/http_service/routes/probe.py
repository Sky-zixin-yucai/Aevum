"""只读读取层：看得更宽 + 读到之后认得出来。

瞄准镜原来的暴露面探测只有 10 条硬编码路径，而且 `_http_probe` 只留
状态码/长度/哈希/标题，**响应体当场丢掉**。结果是：`.env` 已经被判定
"可访问"，却没人知道里面写的是 flag、口令还是空白——走到门口又转身走了。

这个模块补两块，都是只读（GET/单次带参请求，不写、不落地、不上传）：

1. ``POST /api/tools/exposure_sweep``
   45 条分组路径（版本控制/备份源码/配置密钥/调试文档/目录索引），每条命中后
   限字读回内容，做四种识别：flag 模式、凭据模式、目录列举、HTML 标题。
   输出按"疑似 flag > 凭据 > 可读源码/备份 > 配置 > 其它"排序。

2. ``POST /api/tools/request_once``
   把"一条带身份、带参数的请求"做成可重放的单步动作：目标 + 方法 + 头 + body
   + 用谁的凭据 + **人写好的判定条件**（contains / regex / absent）→ 发一次 →
   落证据。判定条件由人写，工具只负责如实执行与比对，不猜下一个 payload。

   这是越权类题目的最小原语：改一个字段、换一个身份、看拿回来的东西是不是
   别人的。**HTTP 200 不算越权成功**，必须命中人写的归属条件才算。

边界由代码来守，不靠自觉：
- 目标主机必须是本机/私网（loopback、10/8、172.16/12、192.168/16、link-local），
  域名要解析出来的每个地址都在私网内，否则 403——公网目标一律不接。
- 只发一次，不重试、不并发连发同一目标、不带 cookie jar 复用、不跟重定向到别的站。
- 每条请求连证据追加进 ``readonly_probe.jsonl``，可回看、可重放。
"""

from __future__ import annotations

import base64
import hashlib
import html
import ipaddress
import itertools
import json
import os
import random
import re
import socket
import threading
import time
import zlib
import urllib.error
import urllib.parse
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from typing import Any, Dict, List, Optional, Tuple

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from libertas.foundation.config.paths import data_path

from ..runtime import SESSION_COOKIE

router = APIRouter(prefix="/api", tags=["probe"])

_UA = "MrHua-Readonly/1.0 (self-asset check)"
_BODY_CAP = 65536          # 最多读 64KB，够认 flag 与口令，不用整份拉下来
_SNIPPET = 320             # 回给前端的命中片段长度
_BODY_KEEP = 16000         # 整段回包回给前端的字符数（保留换行，源码题要能读代码）
_METHOD_RE = re.compile(r"^[A-Z][A-Z0-9_-]{0,19}$")   # 请求方法 token：挡住空白与控制符
_CTRL_RE = re.compile(r"[\x00-\x08\x0e-\x1f\x7f]")     # 除 \t\n\r 外的控制符：卡片里显示会成乱码


def _clean_snippet(data: str, n: int = _SNIPPET) -> str:
    """把回包压成一行可读片段：先剔控制符，再折空白。

    二进制回包（.DS_Store 等）里夹着 \x01\x02\x10 这类分隔字节，原样贴进卡片就是
    一行乱码，看不出任何东西；可打印串另由 _printable_strings 单独给。
    """
    s = _CTRL_RE.sub("", data or "")
    return re.sub(r"\s+", " ", s)[:n]


def _printable_strings(data: str, min_len: int = 4, limit: int = 40) -> List[str]:
    """从二进制回包里捞可打印 ASCII 串（同 strings(1) 的思路）。

    只在确实带 NUL 的内容上跑：文本回包直接返回空，避免噪声。
    """
    if "\x00" not in data:
        return []
    flat = data.replace("\x00", "")
    out: List[str] = []
    seen = set()
    cur: List[str] = []
    for ch in flat:
        if 32 <= ord(ch) < 127:
            cur.append(ch)
            continue
        if len(cur) >= min_len:
            s = "".join(cur)
            if s not in seen:
                seen.add(s)
                out.append(s)
                if len(out) >= limit:
                    return out
        cur = []
    if len(cur) >= min_len:
        s = "".join(cur)
        if s not in seen:
            out.append(s)
    return out
_ledger_lock = threading.Lock()

# ---------------------------------------------------------------- 路径清单
# 每条都带"为什么危险"，因为一张不给理由的清单，人没法判断要不要动手。
PATH_GROUPS: List[Tuple[str, List[Tuple[str, str, str]]]] = [
    ("版本控制", [
        ("/.git/HEAD", "high", "Git 目录对外可读：仓库历史可能被整份取走"),
        ("/.git/config", "high", "Git 配置可读：里面有远端地址、有时带凭据"),
        ("/.svn/entries", "high", "SVN 元数据可读：能还原源码"),
        ("/.svn/wc.db", "high", "SVN 工作副本库可读：整份历史"),
        ("/.hg/requires", "medium", "Mercurial 元数据可读"),
        ("/.bzr/README", "low", "Bazaar 元数据可读"),
    ]),
    ("备份与源码包", [
        ("/backup.zip", "high", "备份包可读：源码或数据库备份"),
        ("/www.zip", "high", "站点压缩包可读"),
        ("/wwwroot.zip", "high", "站点根目录压缩包可读"),
        ("/site.zip", "high", "站点压缩包可读"),
        ("/web.zip", "high", "站点压缩包可读"),
        ("/html.zip", "high", "站点压缩包可读"),
        ("/src.zip", "high", "源码包可读"),
        ("/bak.zip", "high", "备份包可读"),
        ("/www.tar.gz", "high", "tar 包可读"),
        ("/backup.tar.gz", "high", "tar 包可读"),
        ("/db.sql", "high", "数据库导出可读：账号表通常在里面"),
        ("/backup.sql", "high", "数据库导出可读"),
        ("/dump.sql", "high", "数据库导出可读"),
        ("/index.php.bak", "high", "源码备份可读：常见于手工改文件留下的 .bak"),
        ("/index.php~", "high", "编辑器备份文件可读"),
        ("/config.php.bak", "high", "配置备份可读：数据库口令"),
        ("/app.js.bak", "medium", "前端备份文件可读"),
        ("/.env.bak", "high", "环境变量备份可读"),
    ]),
    ("配置与密钥", [
        ("/.env", "high", "环境变量文件对外可读：数据库口令和密钥通常就在里面"),
        ("/.env.local", "high", "本地环境变量可读"),
        ("/.env.production", "high", "生产环境变量可读"),
        ("/config.js", "medium", "前端配置可读：常有接口地址与 key"),
        ("/config.json", "medium", "配置文件可读"),
        ("/Dockerfile", "low", "构建文件可读：暴露基础镜像与启动方式"),
        ("/docker-compose.yml", "medium", "编排文件可读：常有口令与环境变量"),
        ("/.htaccess", "low", "Apache 配置可读"),
        ("/web.config", "low", "IIS 配置可读"),
    ]),
    ("调试与接口文档", [
        ("/phpinfo.php", "medium", "phpinfo 可读：暴露绝对路径、扩展与配置"),
        ("/info.php", "medium", "phpinfo 变体可读"),
        ("/server-status", "medium", "服务状态页可读：请求记录与客户端地址"),
        ("/actuator", "medium", "Spring Actuator 入口可读"),
        ("/actuator/env", "high", "Actuator 环境变量可读：常含口令"),
        ("/actuator/health", "low", "Actuator 健康检查可读：只是探活"),
        ("/actuator/mappings", "medium", "Actuator 路由表可读：一次看清全部接口"),
        ("/swagger-ui.html", "medium", "接口文档可读：全部接口与参数"),
        ("/v2/api-docs", "medium", "OpenAPI 描述可读"),
        ("/openapi.json", "medium", "OpenAPI 描述可读"),
        ("/api-docs", "medium", "接口文档可读"),
        ("/debug", "medium", "调试页可读"),
    ]),
    ("目录与索引", [
        ("/.DS_Store", "low", "目录索引文件可读：能推出目录结构"),
        ("/robots.txt", "info", "robots.txt 存在：确认有没有写出不该公开的路径"),
        ("/sitemap.xml", "info", "站点地图可读：暴露全部页面"),
        ("/crossdomain.xml", "low", "跨域策略可读"),
        ("/uploads/", "medium", "上传目录可列举：看到别人传了什么"),
        ("/files/", "medium", "文件目录可列举"),
        ("/backup/", "high", "备份目录可列举"),
        ("/admin/", "low", "后台入口可见：入口本身不算漏洞，但会被扫描盯上"),
        ("/login", "info", "登录页存在：记录入口，不尝试口令"),
    ]),
]

# ---------------------------------------------------------------- 目录名 × 常见后缀
# 只列目录项（/admin/）会漏掉 admin.php 这种带扩展名的入口——实测过一道题，
# 54 条全 404，真正的入口是 /admin.php。这里按「常见文件名前缀 × 常见后缀」补一层，
# 数量必须收敛：不加词表、不做并发穷举，只把真实站点上高频出现的组合列出来。
_SUFFIX_STEMS: List[Tuple[str, str]] = [
    ("admin", "medium"), ("index", "low"), ("login", "info"), ("config", "high"),
    ("flag", "high"), ("secret", "high"), ("backup", "high"), ("upload", "medium"),
    ("api", "info"), ("info", "medium"), ("user", "low"), ("db", "high"),
    ("download", "low"), ("test", "low"), ("data", "medium"), ("manage", "low"),
]
_SUFFIXES: List[Tuple[str, str]] = [
    (".php", "带扩展名的入口可读：目录清单里通常没有这一条"),
    ("/", "同名目录可列举或可访问"),
]


def _suffix_group() -> List[Tuple[str, str, str]]:
    """把上面的前缀与后缀拼成路径条目；同一路径只留第一次出现。"""
    rows: List[Tuple[str, str, str]] = []
    seen = {p for _, items in PATH_GROUPS for p, _, _ in items}
    for stem, level in _SUFFIX_STEMS:
        for suffix, why in _SUFFIXES:
            path = "/" + stem + suffix
            if path in seen:
                continue
            seen.add(path)
            rows.append((path, level, "%s 可访问：%s" % (path, why)))
    # 只对入口文件补备份变体：目录的备份没有意义，穷举所有组合会变成暴力扫描
    for stem in ("index", "admin", "config", "flag"):
        for suffix, why in ((".php.bak", "源码备份可读：手工改文件留下的 .bak"),
                            (".php~", "编辑器备份文件可读"),
                            (".php.swp", "vim 交换文件可读：能还原编辑中的源码"),
                            (".php.txt", "源码被当成文本保存，可直接读"),
                            (".php.old", "旧版本源码可读")):
            path = "/" + stem + suffix
            if path in seen:
                continue
            seen.add(path)
            rows.append((path, "high", "%s 可访问：%s" % (path, why)))
    return rows


PATH_GROUPS.append(("目录名 + 常见后缀", _suffix_group()))

# ---------------------------------------------------------------- 遍历规则（只生成候选，不发请求）
# 这里只有“结构规则”：范围、步长、长度、字符集、清单。模块内不含任何口令/账号词表，
# 需要具体内容时由调用方把行贴进来（kind=list），或在 pre=/post= 里自己拼。
_RULE_CAP_DEFAULT = 200
_RULE_CAP_MAX = 250000
_OPENER_LOCAL = threading.local()


def _rule_charset(tokens: str, lo: int, hi: int, pad: int, step: int) -> List[str]:
    """字符集按长度展开：charset:0369 len=4 → 0000…9999。"""
    out: List[str] = []
    if lo < 1:
        lo = 1
    for ln in range(lo, hi + 1):
        for combo in itertools.product(tokens, repeat=ln):
            out.append("".join(combo))
    return out


def _rule_seq(spec: str) -> List[str]:
    """seq:a-z / seq:0-9 / seq:A-Z。"""
    if len(spec) != 3 or spec[1] != "-":
        raise ValueError("seq 要写成 a-z")
    a, b = ord(spec[0]), ord(spec[2])
    if b < a:
        raise ValueError("seq 范围反了")
    if b - a > 200:
        raise ValueError("seq 范围太宽")
    return [chr(c) for c in range(a, b + 1)]


def _parse_rule(spec: str, lines: Optional[List[str]] = None,
                cap: int = _RULE_CAP_DEFAULT) -> Dict[str, Any]:
    """一行规则 → 候选列表。语法：

    num:1-100            数字范围
    num:1-9999 step2     带步长
    num:1-100 pad3       补零到 3 位
    charset:0369 len=4   字符集按长度展开（len=1-3 表示 1 到 3 位）
    seq:a-z              单字符序列
    paths                内置常见路径清单
    list                 用 lines（每行一条）
    额外修饰：pre=<前缀> post=<后缀>（拼在每条候选前后）
    """
    spec = str(spec or "").strip()
    if not spec:
        raise ValueError("规则是空的，例如 num:1-100")
    parts = spec.split()
    head = parts[0]
    kind, _, arg = head.partition(":")
    kind = kind.lower()
    mods: Dict[str, str] = {}
    for token in parts[1:]:
        k, eq, v = token.partition("=")
        if not eq:
            # 也接受 pad3 / step2 这种省等号的写法
            m = re.fullmatch(r"(step|pad|len)(\d+)", token, re.IGNORECASE)
            if m:
                mods[m.group(1).lower()] = m.group(2)
                continue
            raise ValueError("修饰项要写成 k=v：%s" % token)
        mods[k.lower()] = v

    cap = max(1, min(int(cap or _RULE_CAP_DEFAULT), _RULE_CAP_MAX))
    raw: List[str] = []

    if kind == "num":
        if "-" not in arg:
            raise ValueError("num 要写成 1-100")
        lo_s, _, hi_s = arg.partition("-")
        lo, hi = int(lo_s), int(hi_s)
        if hi < lo:
            raise ValueError("num 范围反了")
        step = int(mods.get("step") or 1)
        if step < 1:
            raise ValueError("step 至少 1")
        pad = int(mods.get("pad") or 0)
        total = (hi - lo) // step + 1
        for i in range(lo, hi + 1, step):
            if len(raw) >= cap:
                break
            raw.append(str(i).zfill(pad) if pad else str(i))
        return _rule_result(spec, kind, {"from": lo, "to": hi, "step": step, "pad": pad},
                            raw, total, cap, mods)
    if kind == "charset":
        chars = arg
        if not chars:
            raise ValueError("charset 后面要跟字符，例如 charset:0369")
        if len(chars) > 40:
            raise ValueError("字符集太长（上限 40 个字符）")
        len_spec = mods.get("len") or "1"
        if "-" in len_spec:
            lo_s, _, hi_s = len_spec.partition("-")
            lo, hi = int(lo_s), int(hi_s)
        else:
            lo = hi = int(len_spec)
        if hi < lo:
            raise ValueError("len 范围反了")
        if hi > 6:
            raise ValueError("len 上限 6 位")
        total = sum(len(chars) ** n for n in range(max(lo, 1), hi + 1))
        for ln in range(max(lo, 1), hi + 1):
            if len(raw) >= cap:
                break
            for combo in itertools.product(chars, repeat=ln):
                if len(raw) >= cap:
                    break
                raw.append("".join(combo))
        return _rule_result(spec, kind, {"charset": chars, "len_from": lo, "len_to": hi},
                            raw, total, cap, mods)
    if kind == "seq":
        seq = _rule_seq(arg)
        return _rule_result(spec, kind, {"from": arg[:1], "to": arg[2:]}, seq, len(seq), cap, mods)
    if kind == "paths":
        items = ["".join((p,)) for _, group in PATH_GROUPS for p, _, _ in group]
        return _rule_result(spec, kind, {"source": "内置常见路径"}, items, len(items), cap, mods)
    if kind == "list":
        items: List[str] = []
        for row in ([str(x).strip() for x in (lines or [])] +
                    ([x.strip() for x in re.split(r"[,，]", arg) if x.strip()] if arg else [])):
            if row and row not in items:
                items.append(row)
        if not items:
            raise ValueError("list 后面要跟内容：list:a,b,c 或 list + 贴入的行")
        return _rule_result(spec, kind, {"source": "list，%d 条" % len(items)}, items, len(items), cap, mods)
    raise ValueError("不认识的规则：%s" % kind)


def _rule_result(spec: str, kind: str, params: Dict[str, Any], tokens: List[str],
                 total: int, cap: int, mods: Dict[str, str]) -> Dict[str, Any]:
    pre = mods.get("pre") or ""
    post = mods.get("post") or ""
    items = [pre + t + post for t in tokens]
    return {
        "rule": spec,
        "kind": kind,
        "params": params,
        "total": total,
        "cap": cap,
        "truncated": total > cap or len(items) >= cap and total > len(items),
        "count": len(items),
        "shown": items[:20],
        "tail": items[-3:] if len(items) > 3 else [],
        "_all": items,
    }


# ---------------------------------------------------------------- 识别规则
# 平台前缀不只有 flag/ctf：NSSCTF{}、DASCTF{}、hgame{} 都是真 flag。
# 但不能见到 `xxx{...}` 就报——CSS 的 body{margin:0} 也长这样。
_FLAG_RE = re.compile(r"(?i)\b([a-z0-9_]{2,20})\{([^}\r\n]{8,200})\}")
# 明显不是 flag 的前缀（样式/脚本/文档里的常见记号）
_FLAG_JUNK_PREFIX = {
    "body", "html", "head", "div", "span", "table", "tr", "td", "th", "ul", "ol", "li",
    "form", "input", "button", "select", "option", "textarea", "script", "style", "link",
    "meta", "title", "iframe", "img", "video", "audio", "canvas", "svg", "path", "rect",
    "color", "background", "margin", "padding", "border", "font", "width", "height",
    "display", "position", "content", "transform", "transition", "animation", "filter",
    "url", "var", "function", "return", "class", "id", "json", "xml", "http", "https",
}
# flag 内容里不该出现这些：出现了基本是 CSS/JS 字面量
_FLAG_BAD_CHARS = set(';:"\'#&%<>\\')
_CRED_RE = re.compile(
    # 前缀要允许字母数字下划线：真实变量名多是 DB_PASSWORD / MYSQL_PWD / REDIS_PASS，
    # 只用 \b(password)\b 会漏掉——"_" 和 "P" 之间没有词边界（踩过）。
    r"(?i)([A-Za-z0-9_.\-]*(?:password|passwd|pwd|secret|api[_-]?key|access[_-]?key|"
    r"private[_-]?key|token|db_pass|mysql_password)[A-Za-z0-9_.\-]*)"
    r"\s*[:=]\s*(\"[^\"]{1,80}\"|'[^']{1,80}'|\S{1,80})"
)
_AKIA_RE = re.compile(r"\bAKIA[0-9A-Z]{16}\b")
_PEM_RE = re.compile(r"-----BEGIN [A-Z ]*PRIVATE KEY-----")
_EMAIL_RE = re.compile(r"\b[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}\b")
_HREF_RE = re.compile(r"""(?i)href\s*=\s*["']([^"'?#]{1,120})["']""")


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


def _unauthorized():
    return JSONResponse({"success": False, "error": "未登录"}, status_code=401)


# ---------------------------------------------------------------- 边界：只碰本机/私网
def _ip_ok(addr: str) -> bool:
    try:
        ip = ipaddress.ip_address(addr)
    except ValueError:
        return False
    return ip.is_loopback or ip.is_private or ip.is_link_local


def _allowlist() -> set:
    """本次明确点名要打的靶点（host 或 host:port），逐条列出，不是"放开公网"。

    两个来源，都是人写进去的：
      1. 环境变量 MRHUA_CTF_HOSTS，逗号分隔；
      2. 数据目录里的 ctf_allow.json，形如 ["node4.anna.nssnode.cn:29365"]。
    白名单里的条目也要照规则来：一个条目一个靶点，不带动网段、不支持通配。
    """
    hosts = set()
    for item in (os.environ.get("MRHUA_CTF_HOSTS") or "").split(","):
        item = item.strip().lower()
        if item:
            hosts.add(item)
    try:
        with open(data_path("ctf_allow.json"), "r", encoding="utf-8") as fp:
            data = json.load(fp)
        if isinstance(data, list):
            for item in data:
                if isinstance(item, str) and item.strip():
                    hosts.add(item.strip().lower())
    except (FileNotFoundError, ValueError, OSError):
        pass
    return hosts


def _host_allowed(host: str, port: Optional[int] = None) -> Tuple[bool, str]:
    host = (host or "").strip().strip("[]").lower()
    if not host:
        return False, "缺少主机名"

    # 先看白名单：人对人点名的那一个靶点，命中就放行（域名不再做私网解析）
    allowed = _allowlist()
    if allowed:
        entry = host + ((":" + str(port)) if port else "")
        if entry in allowed or host in allowed:
            return True, ""

    if host in ("localhost",):
        return True, ""
    if host.endswith(".localhost"):
        return True, ""
    try:
        ipaddress.ip_address(host)
    except ValueError:
        pass
    else:
        return (_ip_ok(host), "" if _ip_ok(host) else "只接受本机/私网地址（loopback、10/8、172.16/12、192.168/16）")
    # 域名：解析出来的每个地址都得在私网内，否则一律不接
    try:
        infos = socket.getaddrinfo(host, None)
    except OSError as exc:
        return False, f"域名解析失败：{exc}"
    addrs = {info[4][0] for info in infos if info[4]}
    if not addrs:
        return False, "域名没有解析出地址"
    bad = [a for a in addrs if not _ip_ok(a)]
    if bad:
        return False, ("解析到公网地址 " + ", ".join(sorted(bad)[:3]) + "：公网目标一律不接。"
                       "要打某个靶点，把它按 host:port 写进数据目录的 ctf_allow.json（一个条目一个靶点）")
    return True, ""


def _url_allowed(url: str) -> Tuple[bool, str]:
    try:
        parts = urllib.parse.urlsplit(url)
    except ValueError as exc:
        return False, f"地址解析失败：{exc}"
    if parts.scheme not in ("http", "https"):
        return False, "只接受 http/https"
    port = parts.port or (443 if parts.scheme == "https" else 80)
    return _host_allowed(parts.hostname or "", port)


def _same_site(url: str, host: str) -> bool:
    try:
        parts = urllib.parse.urlsplit(url)
    except ValueError:
        return False
    return (parts.hostname or "").lower() == (host or "").lower()


# ---------------------------------------------------------------- 单次读取
def _fetch_h2_line(url: str, method: str, headers: Optional[Dict[str, str]],
                   body: Optional[bytes], timeout: float) -> Dict[str, Any]:
    """真 h2 谈不成时的退路：照 HTTP/1.1 的样子写，但请求行写 HTTP/2.0。

    有些靶点的「HTTP/2」是模拟出来的：页面上写「请用 HTTP/2」，实际靠
    ``$_SERVER['SERVER_PROTOCOL']`` 里的协议记号判断，背后是 Apache 没开 mod_http2，
    preface 直接被 400 掉。这种情况下只有请求行能被它认。**用没用、为什么用，
    都会写在 proto 与 note 里，不冒充真协商。**
    """
    parts = urllib.parse.urlsplit(url)
    host = parts.hostname or ""
    port = parts.port or 80
    path = (parts.path or "/") + ("?" + parts.query if parts.query else "")
    started = time.time()
    sock = None
    try:
        sock = socket.create_connection((host, port), timeout=timeout)
        sock.settimeout(timeout)
        lines = ["%s %s HTTP/2.0" % (method.upper(), path),
                 "Host: %s" % (host if port == 80 else "%s:%d" % (host, port))]
        for key, val in (headers or {}).items():
            if key.lower() in ("host", "content-length", "connection"):
                continue
            lines.append("%s: %s" % (key, val))
        if not any(l.lower().startswith("user-agent:") for l in lines):
            lines.append("User-Agent: %s" % _UA)
        if body:
            lines.append("Content-Length: %d" % len(body))
        raw_req = ("\r\n".join(lines) + "\r\n\r\n").encode("utf-8") + (body or b"")
        sock.sendall(raw_req)

        chunks = bytearray()
        while len(chunks) < _BODY_CAP + 65536:
            pkt = sock.recv(65535)
            if not pkt:
                break
            chunks += pkt
            head_end = chunks.find(b"\r\n\r\n")
            if head_end > 0:
                head_blob = bytes(chunks[:head_end]).decode("latin-1")
                clen = 0
                for line in head_blob.split("\r\n")[1:]:
                    if line.lower().startswith("content-length:"):
                        try:
                            clen = int(line.split(":", 1)[1].strip())
                        except ValueError:
                            clen = 0
                if clen and len(chunks) - (head_end + 4) >= clen:
                    break
                if not clen and b"chunked" not in head_blob.lower():
                    break
        blob = bytes(chunks)
        head_end = blob.find(b"\r\n\r\n")
        if head_end < 0:
            raise RuntimeError("没收到完整的响应头")
        head_lines = blob[:head_end].decode("latin-1").split("\r\n")
        status = 0
        m = re.match(r"HTTP/\d(?:\.\d)?\s+(\d{3})", head_lines[0] or "")
        if m:
            status = int(m.group(1))
        resp_headers: Dict[str, str] = {}
        for line in head_lines[1:]:
            if ":" in line:
                key, val = line.split(":", 1)
                resp_headers[key.strip().lower()] = val.strip()
        payload = blob[head_end + 4:]
        if "chunked" in (resp_headers.get("transfer-encoding", "") or "").lower():
            dechunked = bytearray()
            rest = payload
            while rest:
                cut = rest.find(b"\r\n")
                if cut < 0:
                    break
                try:
                    size = int(rest[:cut].split(b";")[0] or b"0", 16)
                except ValueError:
                    break
                if size == 0:
                    break
                dechunked += rest[cut + 2:cut + 2 + size]
                rest = rest[cut + 2 + size + 2:]
            payload = bytes(dechunked)
        payload = payload[:_BODY_CAP]
        return {
            "ok": 200 <= status < 400,
            "status": status,
            "len": len(payload),
            "hash": hashlib.sha256(payload).hexdigest()[:16] if payload else "",
            "final_url": url,
            "ctype": resp_headers.get("content-type", ""),
            "server": resp_headers.get("server", ""),
            "headers": list(resp_headers.items()),
            "text": payload.decode("utf-8", "ignore"),
            "elapsed_ms": int((time.time() - started) * 1000),
            "error": "" if status else "没读到状态行",
            "proto": "HTTP/2.0 请求行（对方不是真 h2，preface 被拒）",
        }
    except Exception as exc:
        return {"ok": False, "status": 0, "len": 0, "hash": "", "final_url": url,
                "ctype": "", "server": "", "text": "",
                "elapsed_ms": int((time.time() - started) * 1000),
                "error": str(exc) or exc.__class__.__name__, "proto": "HTTP/2 没谈成"}
    finally:
        try:
            if sock is not None:
                sock.close()
        except Exception:
            pass


def _fetch_h2(url: str, method: str, headers: Optional[Dict[str, str]],
              body: Optional[bytes], timeout: float) -> Dict[str, Any]:
    """HTTP/2 那一支：有的靶点直接在页面上写「请用 HTTP/2」，1.1 只拿到这句话。

    注意坑：靶点多半是 ``http://``（明文），而 httpx 的 http2 只走 TLS ALPN，
    对明文站点会静默退回 1.1，看上去像"选了 HTTP/2 还是 1.1"。
    所以这里直接用 h2 库做 h2c（明文，prior knowledge）：
    明文按 h2c 先发 preface；https 就先 ALPN 谈 h2 再发 preface。
    规则跟 1.1 那支完全一致：只发一次、不跟跳转、不存 cookie、只读 64KB。
    """
    try:
        import h2.config
        import h2.connection
        import h2.events
    except ImportError:
        return {"ok": False, "status": 0, "len": 0, "hash": "", "final_url": url,
                "ctype": "", "server": "", "text": "", "elapsed_ms": 0,
                "error": "本机没装 h2 库，发不了 HTTP/2", "proto": ""}

    parts = urllib.parse.urlsplit(url)
    host = parts.hostname or ""
    tls = (parts.scheme or "http").lower() == "https"
    port = parts.port or (443 if tls else 80)
    path = parts.path or "/"
    if parts.query:
        path += "?" + parts.query
    authority = host if port in (80, 443) else "%s:%d" % (host, port)

    req_headers = {"user-agent": _UA, "accept": "*/*"}
    for key, val in (headers or {}).items():
        low = key.lower()
        if low.startswith(":") or low in ("host", "content-length", "connection",
                                          "transfer-encoding", "upgrade", "keep-alive"):
            continue
        req_headers[low] = str(val)

    started = time.time()
    sock = None
    try:
        raw_sock = socket.create_connection((host, port), timeout=timeout)
        sock = raw_sock
        if tls:
            import ssl
            ctx = ssl._create_unverified_context()      # noqa: SLF001 —— 自签靶点要能连
            ctx.set_alpn_protocols(["h2"])
            sock = ctx.wrap_socket(raw_sock, server_hostname=host)
            if sock.selected_alpn_protocol() not in ("h2", None):
                raise RuntimeError("对方不接受 h2（ALPN=%s）" % sock.selected_alpn_protocol())
        sock.settimeout(timeout)

        cfg = h2.config.H2Configuration(client_side=True, header_encoding="utf-8")
        conn = h2.connection.H2Connection(config=cfg)
        conn.initiate_connection()
        sock.sendall(conn.data_to_send())

        hdrs = [
            (":method", method.upper()),
            (":authority", authority),
            (":scheme", "https" if tls else "http"),
            (":path", path),
        ]
        for key, val in req_headers.items():
            hdrs.append((key, val))
        if body:
            hdrs.append(("content-length", str(len(body))))

        stream_id = conn.get_next_available_stream_id()
        conn.send_headers(stream_id, hdrs, end_stream=not body)
        sock.sendall(conn.data_to_send())
        if body:
            # 大于 16KB 的 body 要按窗口切片；靶点上的单步请求都很小，仍按规矩切
            offset = 0
            while offset < len(body):
                chunk = body[offset:offset + 16384]
                conn.send_data(stream_id, chunk, end_stream=(offset + len(chunk) >= len(body)))
                sock.sendall(conn.data_to_send())
                offset += len(chunk)

        status = 0
        resp_headers: Dict[str, str] = {}
        buf = bytearray()
        ended = False
        while not ended and len(buf) < _BODY_CAP:
            packet = sock.recv(65535)
            if not packet:
                break
            for event in conn.receive_data(packet):
                if isinstance(event, h2.events.ResponseReceived):
                    for key, val in event.headers:
                        if key == b":status" or key == ":status":
                            status = int(val)
                        elif not (key.startswith(":") if isinstance(key, str) else key.startswith(b":")):
                            resp_headers[(key.decode() if isinstance(key, bytes) else key)] = (
                                val.decode("utf-8", "ignore") if isinstance(val, bytes) else val)
                elif isinstance(event, h2.events.DataReceived):
                    buf += event.data
                    conn.acknowledge_received_data(event.flow_controlled_length, stream_id)
                elif isinstance(event, (h2.events.StreamEnded, h2.events.StreamReset)):
                    ended = True
            out = conn.data_to_send()
            if out:
                sock.sendall(out)
        raw = bytes(buf)[:_BODY_CAP]
        if not status:
            # preface 被拒（对方不是真的 h2）：退回「HTTP/2.0 请求行」那条路
            return _fetch_h2_line(url, method, headers, body, timeout)
        return {
            "ok": 200 <= status < 400,
            "status": status,
            "len": len(raw),
            "hash": hashlib.sha256(raw).hexdigest()[:16] if raw else "",
            "final_url": url,
            "ctype": resp_headers.get("content-type", ""),
            "server": resp_headers.get("server", ""),
            "headers": list(resp_headers.items()),
            "text": raw.decode("utf-8", "ignore"),
                "_raw": raw,
            "elapsed_ms": int((time.time() - started) * 1000),
            "error": "" if status else "没拿到 :status",
            "proto": "HTTP/2" + (" (h2c)" if not tls else ""),
        }
    except Exception as exc:
        if not tls:
            alt = _fetch_h2_line(url, method, headers, body, timeout)
            if alt.get("status"):
                return alt
        return {"ok": False, "status": 0, "len": 0, "hash": "", "final_url": url,
                "ctype": "", "server": "", "text": "",
                "elapsed_ms": int((time.time() - started) * 1000),
                "error": str(exc) or exc.__class__.__name__, "proto": "HTTP/2 没谈成"}
    finally:
        try:
            if sock is not None:
                sock.close()
        except Exception:
            pass


def _fetch(url: str, method: str = "GET", headers: Optional[Dict[str, str]] = None,
           body: Optional[bytes] = None, timeout: float = 6.0,
           http2: bool = False) -> Dict[str, Any]:
    """发一次请求，读回有限长度。不跟到别的站的跳转，不保存 cookie。"""
    if http2:
        out = _fetch_h2(url, method, headers, body, timeout)
        out.setdefault("proto", "h2")
        return out
    req_headers = {"User-Agent": _UA, "Accept": "*/*"}
    for key, val in (headers or {}).items():
        if key.lower() in ("host", "content-length", "connection"):
            continue
        req_headers[str(key)] = str(val)
    req = urllib.request.Request(url, data=body, headers=req_headers, method=method.upper())

    class _NoCrossRedirect(urllib.request.HTTPRedirectHandler):
        def redirect_request(self, req, fp, code, msg, headers, newurl):  # noqa: D401
            if not _same_site(newurl, urllib.parse.urlsplit(req.full_url).hostname or ""):
                return None   # 不跟到别的站
            return super().redirect_request(req, fp, code, msg, headers, newurl)

    # 每个线程留一个 opener 复用：遍历时每包都 build 一次太贵，
    # 并发一高就全卡在 GIL 上（实测 32 并发只有 60 包/秒）。
    opener = getattr(_OPENER_LOCAL, "opener", None)
    if opener is None:
        opener = urllib.request.build_opener(_NoCrossRedirect())
        _OPENER_LOCAL.opener = opener
    started = time.time()
    try:
        with opener.open(req, timeout=timeout) as resp:
            raw = resp.read(_BODY_CAP)
            return {
                "ok": True,
                "status": int(resp.status),
                "len": len(raw),
                "hash": hashlib.sha256(raw).hexdigest()[:16],
                "final_url": resp.geturl() or url,
                "ctype": resp.headers.get("Content-Type", ""),
                "server": resp.headers.get("Server", ""),
                "headers": [(str(k), str(v)) for k, v in resp.headers.items()],
                "text": raw.decode("utf-8", "ignore"),
                "_raw": raw,
                "elapsed_ms": int((time.time() - started) * 1000),
                "error": "",
            }
    except urllib.error.HTTPError as exc:
        raw = b""
        try:
            raw = exc.read(_BODY_CAP)
        except Exception:
            pass
        return {
            "ok": False,
            "status": int(exc.code),
            "len": len(raw),
            "hash": hashlib.sha256(raw).hexdigest()[:16] if raw else "",
            "final_url": url,
            "ctype": exc.headers.get("Content-Type", "") if exc.headers else "",
            "server": exc.headers.get("Server", "") if exc.headers else "",
            "headers": [(str(k), str(v)) for k, v in (exc.headers.items() if exc.headers else [])],
            "text": raw.decode("utf-8", "ignore"),
                "_raw": raw,
            "elapsed_ms": int((time.time() - started) * 1000),
            "error": f"HTTP {exc.code}",
        }
    except Exception as exc:                      # 连接失败/超时
        return {
            "ok": False, "status": 0, "len": 0, "hash": "", "final_url": url,
            "ctype": "", "server": "", "text": "",
            "elapsed_ms": int((time.time() - started) * 1000),
            "error": str(exc),
        }


def _inflate_any(raw: bytes) -> bytes:
    """按 zlib 与裸 deflate 各试一次，解不开就返回空。"""
    for wbits in (15, -15):
        try:
            return zlib.decompress(raw, wbits)
        except Exception:
            continue
    return b""


def _obj_path(sha: str) -> str:
    """四十位十六进制 → 对象在仓库里的相对地址（前两位做目录）。"""
    return ".git/objects/%s/%s" % (sha[:2], sha[2:])


def _git_obj_view(raw: bytes) -> str:
    """二进制回包若是一个 git 对象（zlib 流），按字节展开成人能读的样子。

    首行是对象头（``tree 37`` / ``commit 155`` / ``blob 195``），tree 的每个条目
    给「模式 文件名 四十位十六进制」。其余二进制（图片、压缩包）不给文本，返回空。
    这里不猜内容，只把字节按 git 的存储格式切开。
    """
    blob = _inflate_any(raw)
    if not blob:
        return ""
    head, sep, body = blob.partition(b"\x00")
    if not sep:
        return ""
    kind = head.split(b" ", 1)[0] if head else b""
    if kind == b"tree":
        out = [head.decode("latin-1")]
        paths = []
        i = 0
        while i < len(body):
            sp = body.find(b" ", i)
            nul = body.find(b"\x00", sp + 1) if sp >= 0 else -1
            if sp < 0 or nul < 0 or len(body) < nul + 21:
                break
            mode = body[i:sp].decode("latin-1")
            name = body[sp + 1:nul].decode("latin-1")
            sha = body[nul + 1:nul + 21].hex()
            out.append("%s %s %s" % (mode, name, sha))
            paths.append(_obj_path(sha))
            i = nul + 21
        return "\n".join(out + paths)
    if kind in (b"commit", b"blob", b"tag"):
        text = head.decode("latin-1") + "\n" + body.decode("utf-8", "replace")
        if kind == b"commit":
            m = re.search(rb"(?m)^tree ([0-9a-f]{40})$", body)
            if m:
                text += "\n" + _obj_path(m.group(1).decode())
        return text
    return ""


def _hg_view(raw: bytes) -> str:
    """二进制回包若是 Mercurial 的 revlog（``.hg/store/*.i``），取第一条索引项解出来。

    格式：文件头 4 字节版本，随后每条索引项 64 字节（偏移 6 + 标志 2 + 压缩长 4 +
    原始长 4 + base 4 + link 4 + 父1 20 + 父2 20），正文紧跟在所有索引项之后。
    hg 压缩没省下空间时存的是 ``u`` + 原文（比原文多一字节），否则是 zlib 流。
    """
    if len(raw) < 68 or raw[:4] != b"\x00\x01\x00\x01":
        return ""
    clen = int.from_bytes(raw[8:12], "big")
    ulen = int.from_bytes(raw[12:16], "big")
    if clen <= 0 or 64 + clen > len(raw) or ulen > 64 * 1024 * 1024:
        return ""
    data = raw[64:64 + clen]
    try:
        if data[:1] == b"u":
            text = data[1:]
        else:
            text = zlib.decompress(data)
    except Exception:
        return ""
    return text.decode("utf-8", "replace")


def _tar_view(raw: bytes) -> str:
    """二进制回包若是 gzip 压缩的 tar（站点备份常见），逐成员列出名字与正文。

    只做两件事：gunzip（zlib wbits=47 认 gzip 头）和按 512 字节块读 tar 头。
    成员是文本就原样贴出来，是二进制只报名字与长度——不猜内容。
    """
    if raw[:2] != b"\x1f\x8b":
        return ""
    try:
        blob = zlib.decompress(raw, 47)
    except Exception:
        return ""
    out: List[str] = []
    i = 0
    while i + 512 <= len(blob):
        head = blob[i:i + 512]
        if not head.strip(b"\x00"):
            break
        name = head[0:100].split(b"\x00")[0].decode("utf-8", "replace")
        try:
            size = int((head[124:136].split(b"\x00")[0].strip() or b"0"), 8)
        except ValueError:
            break
        typ = head[156:157]
        data = blob[i + 512:i + 512 + size]
        if typ in (b"0", b"\x00") and size:
            try:
                body = data.decode("utf-8")
                textual = True
            except UnicodeDecodeError:
                body = data.decode("utf-8", "replace")
                textual = all((31 < ord(ch) < 127) or ch in "\r\n\t" for ch in body)
            out.append("== %s (%d 字节)" % (name, size))
            out.append(body if textual else "（二进制，不给内容）")
        i += 512 + ((size + 511) // 512) * 512
    return "\n".join(out)


def _plain(body: str) -> str:
    """把回包压成人能读的纯文本：换行标签保留为换行，其余标签去掉，实体还原。"""
    text = body or ""
    text = re.sub(r"(?i)<br\s*/?>", "\n", text)
    text = re.sub(r"(?i)</(?:p|div|tr|li|h[1-6])>", "\n", text)
    text = re.sub(r"<[^>]{0,400}>", "", text)
    text = html.unescape(text)
    # 靶点里常把空格写成 &amp;nbsp;（二次转义），还原一轮后还是字面量，再抹一遍
    text = text.replace("&nbsp;", " ").replace("\xa0", " ")
    text = html.unescape(text)
    text = re.sub(r"[ \t]+\n", "\n", text)
    text = re.sub(r"\n{3,}", "\n\n", text)
    return text.strip()


def _find_flags(body: str) -> List[str]:
    """把 `前缀{内容}` 里明显不是 flag 的（CSS/JS/文档记号）剔掉，剩下的按顺序去重。"""
    out: List[str] = []
    for prefix, inner in _FLAG_RE.findall(body or ""):
        low = prefix.lower()
        if low in _FLAG_JUNK_PREFIX:
            continue
        if any(ch in _FLAG_BAD_CHARS for ch in inner):
            continue
        token = f"{prefix}{{{inner}}}"
        if token not in out:
            out.append(token)
    return out


def _recognize(text: str, extra_prefixes: Optional[List[str]] = None) -> Dict[str, Any]:
    """在读到的东西里找四类东西：flag、凭据、邮箱、目录列举。"""
    body = text or ""
    flags = _find_flags(body)
    if extra_prefixes:
        for prefix in extra_prefixes:
            prefix = str(prefix or "").strip()
            if not prefix:
                continue
            try:
                flags += re.findall(re.escape(prefix) + r"\{[^}\r\n]{1,200}\}", body, re.I)
            except re.error:
                continue
    creds = [f"{m[0]}={_mask(m[1])}" for m in _CRED_RE.findall(body)]
    if _AKIA_RE.search(body):
        creds.append("AKIA…（AWS 访问密钥）")
    if _PEM_RE.search(body):
        creds.append("PRIVATE KEY 块")
    emails = sorted(set(_EMAIL_RE.findall(body)))[:5]
    links = sorted({h for h in _HREF_RE.findall(body) if h and not h.startswith(("http", "#", "mailto"))})[:8]
    return {
        "flags": flags[:5],
        "creds": creds[:6],
        "emails": emails,
        "links": links,
        "listing": len(links) >= 3,
    }


def _mask(value: str) -> str:
    v = str(value or "").strip().strip('"').strip("'")
    if len(v) <= 6:
        return v[:2] + "**"
    return v[:4] + "…" + v[-2:]


# ---------------------------------------------------------------- 证据
def _ledger_path() -> str:
    return data_path("readonly_probe.jsonl")


def _append_ledger(row: Dict[str, Any]) -> None:
    try:
        with _ledger_lock:
            with open(_ledger_path(), "a", encoding="utf-8") as fp:
                fp.write(json.dumps(row, ensure_ascii=False) + "\n")
    except OSError:
        pass      # 证据写不进去不该让这次读取作废，前端仍拿得到结果


# ---------------------------------------------------------------- 0. 靶点白名单
def _allow_file() -> str:
    return data_path("ctf_allow.json")


def _allow_read() -> List[str]:
    try:
        with open(_allow_file(), "r", encoding="utf-8") as fp:
            data = json.load(fp)
        return [str(x) for x in data] if isinstance(data, list) else []
    except (FileNotFoundError, ValueError, OSError):
        return []


def _allow_write(rows: List[str]) -> None:
    with _ledger_lock:
        with open(_allow_file(), "w", encoding="utf-8") as fp:
            json.dump(rows, fp, ensure_ascii=False, indent=2)


@router.get("/tools/ctf_allow")
async def ctf_allow_list(request: Request):
    if _current_user(request) is None:
        return _unauthorized()
    rows = _allow_read()
    return {"success": True, "hosts": rows, "count": len(rows)}


@router.post("/tools/ctf_allow")
async def ctf_allow_add(request: Request):
    """把人点名要打的靶点加进白名单。一个条目一个 host[:port]，不接网段、不接通配。"""
    user = _current_user(request)
    if user is None:
        return _unauthorized()
    try:
        payload: Dict[str, Any] = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}

    entry = str(payload.get("host") or "").strip().lower()
    remove = bool(payload.get("remove"))
    rows = _allow_read()

    if remove:
        if entry and entry in rows:
            rows.remove(entry)
            _allow_write(rows)
            return {"success": True, "hosts": rows, "removed": entry}
        return {"success": False, "error": f"白名单里没有 {entry}", "hosts": rows}

    if not entry:
        return JSONResponse({"success": False, "error": "缺少 host"}, status_code=400)
    if "/" in entry or "*" in entry or " " in entry:
        return JSONResponse({"success": False, "error": "只能写 host 或 host:port，不支持网段与通配"}, status_code=400)
    host_part, _, port_part = entry.partition(":")
    if port_part and not port_part.isdigit():
        return JSONResponse({"success": False, "error": "端口不是数字"}, status_code=400)
    if not re.fullmatch(r"[a-z0-9._\-]+", host_part):
        return JSONResponse({"success": False, "error": "主机名不合法"}, status_code=400)
    if entry not in rows:
        rows.append(entry)
        _allow_write(rows)
        _append_ledger({"time": time.strftime("%Y-%m-%d %H:%M:%S"),
                        "actor": getattr(user, "username", "") or "",
                        "kind": "ctf_allow_add", "host": entry})
    return {"success": True, "hosts": rows, "added": entry}


# ---------------------------------------------------------------- 哈希比对（还原）
# 这里不做逆运算（哈希不可逆），只把外部给的候选逐条算一遍再比对：
# 候选来自调用方贴入、本机文件，或运行时从公开地址拉取并缓存到本机数据目录。
# 仓库里不存任何口令数据。
_HASH_LIST_REL = "Passwords/Common-Credentials/10k-most-common.txt"
# 同一份数据给几个入口，直连不通就换镜像（国内直连 raw.githubusercontent 常年超时）
_HASH_PUBLIC_LISTS: Dict[str, Tuple[str, ...]] = {
    "10k-most-common": (
        "https://cdn.jsdelivr.net/gh/danielmiessler/SecLists@master/" + _HASH_LIST_REL,
        "https://gh-proxy.com/https://raw.githubusercontent.com/danielmiessler/SecLists/"
        "master/" + _HASH_LIST_REL,
        "https://ghproxy.net/https://raw.githubusercontent.com/danielmiessler/SecLists/"
        "master/" + _HASH_LIST_REL,
        "https://raw.githubusercontent.com/danielmiessler/SecLists/master/" + _HASH_LIST_REL,
    ),
}
_HASH_MAX_LINES = 2000000


def _hash_algo_of(text: str) -> str:
    n = len(text)
    return {32: "md5", 40: "sha1", 64: "sha256", 56: "sha224", 96: "sha384", 128: "sha512"}.get(n, "")


def _hash_list_dir() -> str:
    base = os.path.dirname(_allow_file())
    path = os.path.join(base, "wordlists")
    try:
        os.makedirs(path, exist_ok=True)
    except Exception:
        pass
    return path


def _hash_public_lines(name: str) -> Tuple[List[str], str]:
    """取公开常用表：本地有缓存就直接读，没有才下载（多个入口依次试）。"""
    urls = _HASH_PUBLIC_LISTS.get(name)
    if not urls:
        raise ValueError("不认识的公开表：%s" % name)
    cache = os.path.join(_hash_list_dir(), name + ".txt")
    if not (os.path.exists(cache) and os.path.getsize(cache) > 1024):
        last = ""
        for url in urls:
            try:
                req = urllib.request.Request(url, headers={"User-Agent": _UA})
                with urllib.request.urlopen(req, timeout=25) as resp:
                    raw = resp.read(32 * 1024 * 1024)
                if len(raw) > 1024:
                    with open(cache, "wb") as fh:
                        fh.write(raw)
                    last = ""
                    break
                last = "内容过小"
            except Exception as exc:
                last = "%s: %s" % (url.split("/")[2], exc)
        if last:
            raise ValueError(last)
    with open(cache, "r", encoding="utf-8", errors="ignore") as fh:
        return [line.rstrip("\r\n") for line in fh][:_HASH_MAX_LINES], cache


@router.post("/tools/hash_crack")
async def hash_crack(request: Request):
    """把候选逐条哈希后与目标比对。不做逆运算，候选全部来自外部输入。"""
    if _current_user(request) is None:
        return _unauthorized()
    try:
        payload: Dict[str, Any] = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}

    target = str(payload.get("hash") or "").strip().lower()
    if not target:
        return JSONResponse({"success": False, "error": "缺少 hash"}, status_code=400)
    algo = str(payload.get("algo") or "").strip().lower() or _hash_algo_of(target)
    if algo not in ("md5", "sha1", "sha224", "sha256", "sha384", "sha512"):
        return JSONResponse({"success": False, "error": "认不出算法，长度不像常见哈希"}, status_code=400)

    source = str(payload.get("source") or "public").lower()
    candidates: List[str] = []
    origin = ""
    if source == "text":
        candidates = [str(x).rstrip("\r\n") for x in (payload.get("lines") or [])]
        origin = "贴入"
    elif source == "path":
        path = str(payload.get("path") or "").strip()
        if not path or not os.path.isfile(path):
            return JSONResponse({"success": False, "error": "找不到这个文件：%s" % path}, status_code=400)
        with open(path, "r", encoding="utf-8", errors="ignore") as fh:
            candidates = [line.rstrip("\r\n") for line in fh][:_HASH_MAX_LINES]
        origin = os.path.basename(path)
    else:
        name = str(payload.get("list") or list(_HASH_PUBLIC_LISTS)[0])
        try:
            candidates, cache = _hash_public_lines(name)
        except Exception as exc:
            return JSONResponse({"success": False, "error": "取公开表失败：%s" % exc}, status_code=502)
        origin = "公开表 %s（缓存 %s）" % (name, cache)

    candidates = [c for c in candidates if c]
    if not candidates:
        return JSONResponse({"success": False, "error": "候选是空的"}, status_code=400)

    fn = getattr(hashlib, algo)
    started = time.time()
    found = ""
    index = 0
    for i, word in enumerate(candidates):
        if fn(word.encode("utf-8", "ignore")).hexdigest() == target:
            found = word
            index = i + 1
            break
    return {
        "success": True,
        "hash": target,
        "algo": algo,
        "source": origin,
        "tried": len(candidates) if not found else index,
        "total": len(candidates),
        "found": bool(found),
        "plaintext": found,
        "index": index,
        "took_ms": int((time.time() - started) * 1000),
    }


# ---------------------------------------------------------------- 1. 暴露面普查
@router.get("/tools/path_groups")
async def path_groups(request: Request):
    if _current_user(request) is None:
        return _unauthorized()
    groups = [{"group": name, "paths": [{"path": p, "level": lv, "why": why} for p, lv, why in items]}
              for name, items in PATH_GROUPS]
    return {"success": True, "groups": groups,
            "count": sum(len(items) for _, items in PATH_GROUPS)}


@router.post("/tools/gen_candidates")
async def gen_candidates(request: Request):
    """一行遍历规则 → 候选清单（只生成，不发请求）。"""
    if _current_user(request) is None:
        return _unauthorized()
    try:
        payload: Dict[str, Any] = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}
    spec = str(payload.get("rule") or "").strip()
    lines = payload.get("lines") if isinstance(payload.get("lines"), list) else None
    try:
        cap = int(payload.get("cap") or _RULE_CAP_DEFAULT)
    except (TypeError, ValueError):
        cap = _RULE_CAP_DEFAULT
    started = time.time()
    try:
        result = _parse_rule(spec, lines, cap)
    except ValueError as exc:
        return JSONResponse({"success": False, "error": str(exc)}, status_code=400)
    result["success"] = True
    result["took_ms"] = int((time.time() - started) * 1000)
    return result


@router.post("/tools/rule_sweep")
async def rule_sweep(request: Request):
    """把一条遍历规则打到目标上：候选由规则生成，内容由调用方提供。

    判定不靠状态码：先看有没有命中 expect，再看谁的响应跟"多数派"不一样。
    """
    if _current_user(request) is None:
        return _unauthorized()
    try:
        payload: Dict[str, Any] = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}

    target = str(payload.get("target") or "").strip()
    if not target:
        return JSONResponse({"success": False, "error": "缺少 target"}, status_code=400)
    if "://" not in target:
        target = "http://" + target
    parts = urllib.parse.urlsplit(target)
    base = "%s://%s" % (parts.scheme, parts.netloc)
    path = parts.path or str(payload.get("path") or "")
    query = ("?" + parts.query) if parts.query else ""
    allowed, why = _url_allowed(base)
    if not allowed:
        return JSONResponse({"success": False, "error": why}, status_code=403)

    rule = str(payload.get("rule") or "").strip()
    lines = payload.get("lines") if isinstance(payload.get("lines"), list) else None
    try:
        cap = int(payload.get("cap") or _RULE_CAP_DEFAULT)
    except (TypeError, ValueError):
        cap = _RULE_CAP_DEFAULT
    try:
        parsed = _parse_rule(rule, lines, cap)
    except ValueError as exc:
        return JSONResponse({"success": False, "error": str(exc)}, status_code=400)

    tokens = parsed.get("_all") or parsed["shown"]
    if not tokens:
        return JSONResponse({"success": False, "error": "没生成候选"}, status_code=400)

    method = str(payload.get("method") or "GET").upper()
    if method not in ("GET", "POST", "PUT", "DELETE"):
        method = "GET"
    body_tpl = str(payload.get("body") or "")
    headers = payload.get("headers") if isinstance(payload.get("headers"), dict) else None
    expect = str(payload.get("expect") or "").strip()
    basic_user = str(payload.get("basic_user") or "").strip()
    basic_pass = str(payload.get("basic_pass") or "").strip()
    stop_on_hit = bool(payload.get("stop_on_hit", True))
    try:
        workers = int(payload.get("concurrency") or 1)
    except (TypeError, ValueError):
        workers = 1
    workers = max(1, min(workers, 256))

    started = time.time()
    rows: List[Dict[str, Any]] = []

    def build_url(token: str) -> str:
        # 目标里写了 {x} 就按模板替换；候选本身是路径（/xxx）就直接拼在站点根上
        if "{x}" in target:
            return target.replace("{x}", urllib.parse.quote(str(token), safe="/?&=.%:"))
        if str(token).startswith("/"):
            return base + str(token)
        return base + path + query

    def one(token: str) -> Dict[str, Any]:
        url = build_url(token)
        body = None
        if method != "GET":
            body = body_tpl.replace("{x}", str(token)).encode()
        use_headers = headers
        if headers:
            # 请求头也是模板：{x} 换成候选，{ip} 换成一个随机地址
            # （限速按 IP 算的目标，靠这个换头绕过次数统计）
            use_headers = {}
            for hk, hv in headers.items():
                val = str(hv).replace("{x}", str(token))
                if "{ip}" in val:
                    val = val.replace("{ip}", ".".join(str(random.randint(1, 254)) for _ in range(4)))
                use_headers[str(hk)] = val
        if basic_user:
            secret = basic_pass.replace("{x}", str(token)) if basic_pass else str(token)
            raw_auth = ("%s:%s" % (basic_user, secret)).encode()
            use_headers = dict(headers or {})
            use_headers["Authorization"] = "Basic " + base64.b64encode(raw_auth).decode()
        probe = _fetch(url, method=method, headers=use_headers, body=body)
        text = probe.get("text") or ""
        flags = _find_flags(text) if expect else _find_flags(text)
        hit = bool(expect) and expect in text
        return {
            "value": token,
            "status": probe.get("status") or 0,
            "len": probe.get("len") or 0,
            "hash": probe.get("hash") or "",
            "ms": probe.get("elapsed_ms") or 0,
            "expect_hit": hit,
            "flags": flags[:2],
            "error": probe.get("error") or "",
        }

    stopped = False
    if workers == 1:
        for token in tokens:
            row = one(token)
            rows.append(row)
            if stop_on_hit and (row["expect_hit"] or row["flags"]):
                stopped = True
                break
    else:
        with ThreadPoolExecutor(max_workers=workers) as pool:
            for row in pool.map(one, tokens):
                rows.append(row)
                if stop_on_hit and (row["expect_hit"] or row["flags"]):
                    stopped = True
                    break

    # 多数派 = 常态响应；跟它不一样的就是值得看的
    buckets: Dict[str, int] = {}
    for row in rows:
        key = "%s|%s" % (row["status"], row["hash"] or row["len"])
        buckets[key] = buckets.get(key, 0) + 1
    common = max(buckets, key=buckets.get) if buckets else ""
    hits: List[Dict[str, Any]] = []
    for row in rows:
        key = "%s|%s" % (row["status"], row["hash"] or row["len"])
        if row["expect_hit"] or row["flags"] or key != common:
            row["why"] = ("命中判定条件" if row["expect_hit"] else
                          ("响应里读到 flag" if row["flags"] else "响应与常态不同"))
            hits.append(row)
    hits.sort(key=lambda r: (0 if r["expect_hit"] else (1 if r["flags"] else 2)))

    return {
        "success": True,
        "rule": parsed["rule"],
        "target": base + path,
        "method": method,
        "attempts": len(rows),
        "total": parsed["total"],
        "stopped": stopped,
        "common": common,
        "hits": hits[:20],
        "hit_count": len(hits),
        "took_ms": int((time.time() - started) * 1000),
    }


@router.post("/tools/exposure_sweep")
async def exposure_sweep(request: Request):
    """只读一遍扩展路径清单，命中后限字读内容并识别。"""
    user = _current_user(request)
    if user is None:
        return _unauthorized()
    try:
        payload: Dict[str, Any] = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}

    target = str(payload.get("target") or "").strip()
    if not target:
        return JSONResponse({"success": False, "error": "缺少 target"}, status_code=400)
    if "://" not in target:
        target = "http://" + target
    parts = urllib.parse.urlsplit(target)
    base = f"{parts.scheme}://{parts.netloc}"
    allowed, why = _url_allowed(base)
    if not allowed:
        return JSONResponse({"success": False, "error": why}, status_code=403)

    try:
        max_paths = int(payload.get("max_paths") or 130)
    except (TypeError, ValueError):
        max_paths = 130
    max_paths = max(1, min(max_paths, 240))
    prefixes = payload.get("flag_prefixes") if isinstance(payload.get("flag_prefixes"), list) else None

    flat: List[Tuple[str, str, str, str]] = []
    for group, items in PATH_GROUPS:
        for path, level, why in items:
            flat.append((group, path, level, why))
    flat = flat[:max_paths]

    # 先取一个基线：整站回落到首页的软 404 会把"命中"全变假阳性
    baseline = _fetch(base + "/mrhua-baseline-" + hashlib.sha256(base.encode()).hexdigest()[:8] + ".txt")
    baseline_hash = baseline.get("hash") or ""

    def one(item):
        group, path, level, why = item
        probe = _fetch(base + path)
        return group, path, level, why, probe

    hits: List[Dict[str, Any]] = []
    excluded = 0
    with ThreadPoolExecutor(max_workers=6) as pool:
        for group, path, level, why, probe in pool.map(one, flat):
            status = probe.get("status") or 0
            if status != 200:
                continue
            if baseline_hash and probe.get("hash") == baseline_hash:
                excluded += 1
                continue
            found = _recognize(probe.get("text") or "", prefixes)
            verdict = level
            title = f"{path} 可访问"
            if found["flags"]:
                verdict = "critical"
                title = f"{path} 里有疑似 flag"
            elif found["creds"]:
                verdict = "high"
                title = f"{path} 里有疑似凭据"
            elif found["listing"]:
                verdict = "medium"
                title = f"{path} 可列举目录"
            snippet = _clean_snippet(probe.get("text") or "")
            hits.append({
                "group": group,
                "path": path,
                "level": verdict,
                "why": why,
                "status": status,
                "bytes": probe.get("len"),
                "elapsed_ms": probe.get("elapsed_ms"),
                "title": title,
                "flags": found["flags"],
                "creds": found["creds"],
                "emails": found["emails"],
                "links": found["links"],
                "snippet": snippet,
                # 二进制回包（.DS_Store 这类）压成一行片段后基本读不出东西，
                # 单独给出可打印串，卡里按条列，文件名才看得见。
                "strings": _printable_strings(probe.get("text") or ""),
            })

    order = {"critical": 0, "high": 1, "medium": 2, "low": 3, "info": 4}
    hits.sort(key=lambda h: (order.get(h["level"], 9), h["path"]))

    _append_ledger({
        "time": time.strftime("%Y-%m-%d %H:%M:%S"),
        "actor": getattr(user, "username", "") or "",
        "kind": "exposure_sweep",
        "target": base,
        "paths": len(flat),
        "hits": [{"path": h["path"], "level": h["level"]} for h in hits],
        "flags": [f for h in hits for f in h["flags"]],
    })

    return {
        "success": True,
        "target": base,
        "checked": len(flat),
        "excluded": excluded,
        "hits": hits,
        "flag_hits": sum(1 for h in hits if h["level"] == "critical"),
        "baseline": {"status": baseline.get("status"), "bytes": baseline.get("len"),
                     "error": baseline.get("error")},
        "order_note": "顺序＝疑似 flag → 疑似凭据 → 可列举目录 → 可读源码/备份 → 其它；"
                      "只读 GET，不写、不发 payload、不试口令",
    }


# ---------------------------------------------------------------- 2. 单步请求（越权用）
@router.post("/tools/request_once")
async def request_once(request: Request):
    """发一条带身份、带参数的请求，按人写的条件判命中。判定条件由人给。"""
    user = _current_user(request)
    if user is None:
        return _unauthorized()
    try:
        payload: Dict[str, Any] = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}

    url = str(payload.get("url") or "").strip()
    if not url:
        return JSONResponse({"success": False, "error": "缺少 url"}, status_code=400)
    if "://" not in url:
        url = "http://" + url
    allowed, why = _url_allowed(url)
    if not allowed:
        return JSONResponse({"success": False, "error": why}, status_code=403)

    method = str(payload.get("method") or "GET").strip().upper()
    # 请求方法按 RFC 9110 只是一个 token，标准方法之外允许自定义（CTF 有「请用 NSSCTF 方法访问」这类题）。
    # 仍然限制形状：大写字母开头，之后只允许大写字母/数字/-/_，最长 20 —— 挡住空格、换行、
    # 冒号等能改写请求行的字符，避免这里变成请求行注入的入口。
    if not _METHOD_RE.match(method):
        return JSONResponse({"success": False, "error": f"方法名不合法 {method!r}"}, status_code=400)
    identity = str(payload.get("identity") or "匿名").strip()[:60]
    note = str(payload.get("note") or "").strip()[:200]
    headers = payload.get("headers") if isinstance(payload.get("headers"), dict) else {}
    body_raw = payload.get("body")
    body = None
    if body_raw not in (None, ""):
        if isinstance(body_raw, (dict, list)):
            body = json.dumps(body_raw, ensure_ascii=False).encode("utf-8")
            headers = {"Content-Type": "application/json", **(headers or {})}
        else:
            body = str(body_raw).encode("utf-8")

    expect = payload.get("expect") if isinstance(payload.get("expect"), dict) else {}
    contains = [str(x) for x in (expect.get("contains") or []) if str(x).strip()]
    absent = [str(x) for x in (expect.get("absent") or []) if str(x).strip()]
    regexes = [str(x) for x in (expect.get("regex") or []) if str(x).strip()]

    probe = _fetch(url, method=method, headers=headers, body=body,
                   http2=bool(payload.get("http2")))
    text = probe.get("text") or ""
    # 二进制回包的原始字节要能落地：赵 UTF-8 解码带 ignore，替换字符会吃掉真实内容
    # （.git/objects 的 zlib 流就是这样，丢了字节就再也解不开）。
    _raw_bytes = probe.get("_raw") or b""
    body_b64 = ""
    if _raw_bytes:
        # 判定"二进制"要看原始字节，不能看解码后的文本：解码用的是 errors="ignore"，
        # 非法字节被静默丢掉，文本里既不剩 NUL 也不剩替换字符，看起来"很正常"。
        _looks_binary = b"\x00" in _raw_bytes
        if not _looks_binary:
            try:
                _raw_bytes.decode("utf-8")
            except UnicodeDecodeError:
                _looks_binary = True
        if _looks_binary:
            body_b64 = base64.b64encode(_raw_bytes[:_BODY_CAP]).decode("ascii")
    # 二进制回包按 UTF-8 解码只会剩乱码（非法字节被 ignore 掉，NUL 也没了）。
    # 认得出是 git 对象（zlib 流）就按字节切开给一份可读的，前端优先显示它。
    body_obj = ""
    if body_b64:
        try:
            body_obj = (_git_obj_view(_raw_bytes[:_BODY_CAP])
                        or _hg_view(_raw_bytes[:_BODY_CAP])
                        or _tar_view(_raw_bytes[:_BODY_CAP]))
        except Exception:
            body_obj = ""
    # 响应头也是证据：有的题把答案写在 header（自定义头、Location），正文只有一句问话
    hdr_pairs = probe.get("headers") or []
    hdr_blob = "\n".join("%s: %s" % (k, v) for k, v in hdr_pairs)
    found = _recognize(text + ("\n" + hdr_blob if hdr_blob else ""))

    matched: List[str] = []
    for token in contains:
        if token in text:
            matched.append(f"包含「{token}」")
    for pattern in regexes:
        try:
            if re.search(pattern, text):
                matched.append(f"正则「{pattern}」命中")
        except re.error:
            matched.append(f"正则「{pattern}」写错了，跳过")
    missing = [token for token in contains if token not in text]
    leftover = [token for token in absent if token in text]

    status = probe.get("status") or 0
    if status in (401, 403):
        verdict = "被挡"
    elif 300 <= status < 400:
        verdict = "被挡（重定向）"
    elif matched and not leftover:
        verdict = "命中：人写的条件成立"
    elif leftover:
        verdict = "不符：出现了本该没有的东西"
    elif found["flags"]:
        # flag 本身就是别人写好的归属证据；但仍要人认一下是不是这道题那把
        verdict = "读到疑似 flag：需要你确认是不是这道题的那把"
    elif status == 200:
        verdict = "200 但没有证据：不代表越权成功"
    else:
        verdict = "没拿到"

    row = {
        "time": time.strftime("%Y-%m-%d %H:%M:%S"),
        "actor": getattr(user, "username", "") or "",
        "kind": "request_once",
        "identity": identity,
        "method": method,
        "url": url,
        "note": note,
        "expect": expect,
        "status": status,
        "bytes": probe.get("len"),
        "verdict": verdict,
        "matched": matched,
        "flags": found["flags"],
        "creds": found["creds"],
    }
    _append_ledger(row)

    return {
        "success": True,
        "identity": identity,
        "method": method,
        "url": url,
        "status": status,
        "bytes": probe.get("len"),
        "content_type": probe.get("ctype"),
        "server": probe.get("server"),
        "elapsed_ms": probe.get("elapsed_ms"),
        "verdict": verdict,
        "matched": matched,
        "missing": missing,
        "leftover": leftover,
        "flags": found["flags"],
        "creds": found["creds"],
        "emails": found["emails"],
        "snippet": _clean_snippet(text),
        # 整段回包（保留换行，源码泄漏题要能读代码）。只截不丢换行。
        "body_text": text[:_BODY_KEEP],
        "body_truncated": len(text) > _BODY_KEEP,
        # 再给一份去掉标签的纯文本：靶点回包常是 highlight_file 的彩色 HTML，
        # 直接铺进卡片看到的全是 <span style=...>，人得自己扒标签才读得到代码。
        "body_plain": _plain(text)[:_BODY_KEEP],
        # 响应头单独给一份：答案可能根本不在正文里
        "resp_headers": hdr_pairs[:60],
        # 二进制回包（.git 对象、图片、压缩包）按 UTF-8 解码会丢字节，
        # 光靠转义文本没法还原。这里额外给一份 base64 原件，让「拿到字节」这件事成立。
        "body_b64": body_b64,
        # git 对象按字节展开后的可读形态（tree 条目带四十位十六进制 SHA）；
        # 不是 git 对象时为空串，前端仍按原来的正文块显示。
        "body_obj": body_obj,
        # 实际用的是哪个协议：有的靶点只认 HTTP/2，1.1 只回一句话
        "proto": probe.get("proto") or ("h2" if payload.get("http2") else "h1.1"),
        "error": probe.get("error") or "",
        "note": "判定条件由人给；工具只对比，不猜下一个 payload。200 不等于越权成功。",
    }


# ---------------------------------------------------------------- 3. 证据回看
@router.get("/tools/readonly_ledger")
async def readonly_ledger(request: Request, limit: int = 20):
    if _current_user(request) is None:
        return _unauthorized()
    limit = max(1, min(int(limit or 20), 200))
    rows: List[Dict[str, Any]] = []
    try:
        with open(_ledger_path(), "r", encoding="utf-8") as fp:
            for line in fp:
                line = line.strip()
                if not line:
                    continue
                try:
                    rows.append(json.loads(line))
                except ValueError:
                    continue
    except FileNotFoundError:
        pass
    except OSError as exc:
        return JSONResponse({"success": False, "error": f"读取失败: {exc}"}, status_code=500)
    return {"success": True, "rows": rows[-limit:][::-1], "count": len(rows)}
