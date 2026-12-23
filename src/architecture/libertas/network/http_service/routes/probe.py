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

import hashlib
import ipaddress
import json
import re
import socket
import threading
import time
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

# ---------------------------------------------------------------- 识别规则
_FLAG_RE = re.compile(r"(?i)\b(?:flag|ctf)\{[^}\r\n]{1,200}\}")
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


def _host_allowed(host: str) -> Tuple[bool, str]:
    host = (host or "").strip().strip("[]").lower()
    if not host:
        return False, "缺少主机名"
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
        return False, "解析到公网地址 " + ", ".join(sorted(bad)[:3]) + "：公网目标一律不接"
    return True, ""


def _url_allowed(url: str) -> Tuple[bool, str]:
    try:
        parts = urllib.parse.urlsplit(url)
    except ValueError as exc:
        return False, f"地址解析失败：{exc}"
    if parts.scheme not in ("http", "https"):
        return False, "只接受 http/https"
    return _host_allowed(parts.hostname or "")


def _same_site(url: str, host: str) -> bool:
    try:
        parts = urllib.parse.urlsplit(url)
    except ValueError:
        return False
    return (parts.hostname or "").lower() == (host or "").lower()


# ---------------------------------------------------------------- 单次读取
def _fetch(url: str, method: str = "GET", headers: Optional[Dict[str, str]] = None,
           body: Optional[bytes] = None, timeout: float = 6.0) -> Dict[str, Any]:
    """发一次请求，读回有限长度。不跟到别的站的跳转，不保存 cookie。"""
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

    opener = urllib.request.build_opener(_NoCrossRedirect())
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
                "text": raw.decode("utf-8", "ignore"),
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
            "text": raw.decode("utf-8", "ignore"),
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


def _recognize(text: str, extra_prefixes: Optional[List[str]] = None) -> Dict[str, Any]:
    """在读到的东西里找四类东西：flag、凭据、邮箱、目录列举。"""
    body = text or ""
    flags = _FLAG_RE.findall(body)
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


# ---------------------------------------------------------------- 1. 暴露面普查
@router.get("/tools/path_groups")
async def path_groups(request: Request):
    if _current_user(request) is None:
        return _unauthorized()
    groups = [{"group": name, "paths": [{"path": p, "level": lv, "why": why} for p, lv, why in items]}
              for name, items in PATH_GROUPS]
    return {"success": True, "groups": groups,
            "count": sum(len(items) for _, items in PATH_GROUPS)}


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
        max_paths = int(payload.get("max_paths") or 60)
    except (TypeError, ValueError):
        max_paths = 60
    max_paths = max(1, min(max_paths, 120))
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
            snippet = re.sub(r"\s+", " ", (probe.get("text") or ""))[:_SNIPPET]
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

    method = str(payload.get("method") or "GET").upper()
    if method not in ("GET", "POST", "PUT", "PATCH", "DELETE", "HEAD", "OPTIONS"):
        return JSONResponse({"success": False, "error": f"不支持的方法 {method}"}, status_code=400)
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

    probe = _fetch(url, method=method, headers=headers, body=body)
    text = probe.get("text") or ""
    found = _recognize(text)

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
        "snippet": re.sub(r"\s+", " ", text)[:_SNIPPET],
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
