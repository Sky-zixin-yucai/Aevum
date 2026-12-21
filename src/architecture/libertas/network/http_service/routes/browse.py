"""内置浏览器窗口的后端接线：页面代理、AI 取正文、浏览器偏好。

窗口里有两个视图：左边 iframe 显示网页，右边显示 AI 抓到的正文。iframe 必须
同源才能读跳转 URL、才能收页面发来的消息，所以网页走本机网关的 /api/proxy
代理一层，不是直连外部站点。

代理只做"把文档搬进来"：抓 HTML、补 <base>、把链接改写回代理地址、注入一个
很小的消息脚本（loaded / navigate）。站内脚本照样执行，但它们的 XHR 打到原站
会被同源策略挡住，所以重交互站点只能看不能点——这种页面请用 ↗ 交给系统浏览器。

/api/proxy 允许访问回环地址（本机靶场常跑在 127.0.0.1），但拒绝内网段与云
元数据地址：否则任何网页都能借这个代理去摸内网。
"""
from __future__ import annotations

import asyncio
import ipaddress
import re
import socket
import urllib.parse
from typing import Any, Dict, Optional, Tuple

import requests
from fastapi import APIRouter, Request
from fastapi.responses import HTMLResponse, JSONResponse, Response

router = APIRouter(prefix="/api", tags=["browse"])

MAX_PAGE_BYTES = 3 * 1024 * 1024

USER_AGENTS = {
    "chrome": ("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
               "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"),
    "firefox": ("Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:133.0) "
                "Gecko/20100101 Firefox/133.0"),
    "safari": ("Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 "
               "(KHTML, like Gecko) Version/18.1 Safari/605.1.15"),
    "edge": ("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
             "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36 Edg/131.0.0.0"),
    "mobile_chrome": ("Mozilla/5.0 (Linux; Android 14; Pixel 8) AppleWebKit/537.36 "
                      "(KHTML, like Gecko) Chrome/131.0.0.0 Mobile Safari/537.36"),
}

BROWSER_DEFAULTS: Dict[str, Any] = {"browser_engine": "chrome", "search_engine": "bing"}

# 注入脚本：告诉外面的窗口"我加载好了、用户在点什么"。
# 只发消息，不改页面逻辑，也不给外部站点任何能力。
_INJECT = """
<script data-mrhua-proxy="1">
(function () {
  function post(payload) {
    try { parent.postMessage(payload, '*'); } catch (e) {}
  }
  function realUrl(href) {
    try {
      var u = new URL(href, location.href);
      if (u.pathname === '/api/proxy') return u.searchParams.get('url') || location.href;
    } catch (e) {}
    return href;
  }
  document.addEventListener('DOMContentLoaded', function () {
    post({type: 'br_loaded', url: realUrl(location.href), title: document.title});
  });
  document.addEventListener('click', function (ev) {
    if (ev.defaultPrevented || ev.button !== 0 || ev.metaKey || ev.ctrlKey || ev.shiftKey || ev.altKey) return;
    var el = ev.target;
    while (el && el.tagName !== 'A') el = el.parentElement;
    if (!el) return;
    var href = el.getAttribute('href') || '';
    if (!href || href.charAt(0) === '#' || /^javascript:/i.test(href)) return;
    if (el.getAttribute('download') !== null) return;
    ev.preventDefault();
    post({type: 'br_navigate', url: realUrl(el.href)});
  }, true);
  window.addEventListener('load', function () {
    post({type: 'br_loaded', url: realUrl(location.href), title: document.title});
  });
})();
</script>
"""


def _runtime(request: Request):
    return request.app.state.runtime


def _guard(request: Request):
    runtime = _runtime(request)
    return runtime.user_by_token(request.cookies.get("libertas_session", ""))


def _fail(error: str, status: int = 200) -> JSONResponse:
    return JSONResponse({"success": False, "error": error}, status_code=status)


def _normalize(url: str) -> Tuple[Optional[str], Optional[str]]:
    """补全协议并挡掉不该走代理的目标。返回 (url, error)。"""
    raw = (url or "").strip()
    if not raw:
        return None, "缺少网址"
    if not re.match(r"^[a-zA-Z][a-zA-Z0-9+.\-]*://", raw):
        raw = "https://" + raw
    parsed = urllib.parse.urlparse(raw)
    if parsed.scheme not in ("http", "https"):
        return None, "只代理 http/https，其他协议交给系统程序"
    host = (parsed.hostname or "").strip().lower()
    if not host:
        return None, "网址里没有主机名"
    blocked = _blocked_host(host)
    if blocked:
        return None, blocked
    return raw, None


def _blocked_host(host: str) -> Optional[str]:
    """回环放行（本机靶场），内网段与元数据地址挡掉。"""
    try:
        infos = socket.getaddrinfo(host, None)
    except Exception:
        return None  # 解析不了的交给请求阶段报错，别在这里假装能判断
    for info in infos:
        addr = info[4][0]
        try:
            ip = ipaddress.ip_address(addr)
        except ValueError:
            continue
        if ip.is_loopback:
            continue
        if ip.is_private or ip.is_link_local or ip.is_reserved or ip.is_multicast:
            return ("%s 指向内网/保留地址（%s），代理不代访问内网；"
                    "本机地址请直接用 127.0.0.1" % (host, addr))
    return None


def _headers(engine: str, referer: str = "") -> Dict[str, str]:
    ua = USER_AGENTS.get((engine or "chrome").lower(), USER_AGENTS["chrome"])
    out = {
        "User-Agent": ua,
        "Accept": "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8",
        "Accept-Language": "zh-CN,zh;q=0.9,en;q=0.8",
        "Accept-Encoding": "identity",
        "Cache-Control": "no-cache",
    }
    if referer:
        out["Referer"] = referer
    return out


def _decode_body(resp: requests.Response) -> str:
    raw = resp.content
    charset = ""
    ctype = resp.headers.get("content-type", "")
    match = re.search(r"charset=([\w\-]+)", ctype, re.I)
    if match:
        charset = match.group(1)
    if not charset:
        head = raw[:4096].decode("ascii", "ignore")
        meta = re.search(r'charset=["\']?([\w\-]+)', head, re.I)
        if meta:
            charset = meta.group(1)
    for enc in (charset, "utf-8", "gb18030"):
        if not enc:
            continue
        try:
            return raw.decode(enc, "strict")
        except Exception:
            continue
    return raw.decode("utf-8", "replace")


def _error_page(message: str) -> str:
    return ("<!doctype html><meta charset='utf-8'>"
            "<body style='font-family:system-ui;padding:40px;color:#444;'>"
            "<div style='font-size:2rem'>🧭</div><h2 style='color:#c62828'>打不开这个页面</h2>"
            "<p style='color:#666;line-height:1.8'>%s</p>"
            "<p style='color:#999;font-size:0.85rem'>可以点 ↗ 用系统浏览器打开；"
            "需要登录或强交互的站点，代理这边只能看文档。</p></body>" % message)


def _rewrite_links(html: str, base_url: str, engine: str) -> str:
    """把所有可点/可提交的目标改写成本机代理地址，资源仍走原站。"""

    def to_proxy(target: str) -> str:
        target = (target or "").strip()
        if not target or target.startswith(("#", "javascript:", "mailto:", "tel:", "data:")):
            return target
        absolute = urllib.parse.urljoin(base_url, target)
        if not absolute.lower().startswith(("http://", "https://")):
            return target
        return "/api/proxy?url=%s&engine=%s" % (
            urllib.parse.quote(absolute, safe=""), urllib.parse.quote(engine or "chrome"))

    def rewrite(tag: str, text: str) -> str:
        pattern = re.compile(r'(<%s\b[^>]*?\bhref\s*=\s*)(["\'])(.*?)\2' % tag, re.I | re.S)
        return pattern.sub(
            lambda m: m.group(1) + m.group(2) + to_proxy(m.group(3)) + m.group(2), text)

    html = rewrite("a", html)
    html = rewrite("area", html)
    html = re.sub(
        r'(<form\b[^>]*?\baction\s*=\s*)(["\'])(.*?)\2',
        lambda m: m.group(1) + m.group(2) + to_proxy(m.group(3)) + m.group(2),
        html, flags=re.I | re.S)
    return html


def _build_proxy_html(html: str, base_url: str, engine: str) -> str:
    parsed = urllib.parse.urlparse(base_url)
    origin = "%s://%s" % (parsed.scheme, parsed.netloc)
    # 目录形式的 base：让相对资源按原站解析，CSS/图片直连原站
    directory = base_url if base_url.endswith("/") else base_url.rsplit("/", 1)[0] + "/"
    html = re.sub(r'<meta[^>]+http-equiv=["\']?content-security-policy["\']?[^>]*>', "",
                  html, flags=re.I)
    html = re.sub(r'<base\b[^>]*>', "", html, flags=re.I)
    html = _rewrite_links(html, base_url, engine)
    inject_head = ('<base href="%s">'
                   '<meta name="referrer" content="no-referrer">' % directory)
    if re.search(r"<head[^>]*>", html, re.I):
        html = re.sub(r"(<head[^>]*>)", lambda m: m.group(1) + inject_head, html, count=1, flags=re.I)
    else:
        html = inject_head + html
    if re.search(r"</body>", html, re.I):
        html = re.sub(r"</body>", _INJECT + "</body>", html, count=1, flags=re.I)
    else:
        html = html + _INJECT
    return html


def _fetch_proxy(url: str, engine: str) -> Tuple[Optional[str], Optional[str], int]:
    parsed = urllib.parse.urlparse(url)
    referer = "%s://%s/" % (parsed.scheme, parsed.netloc)
    try:
        resp = requests.get(url, headers=_headers(engine, referer), timeout=(8, 25),
                            allow_redirects=True, stream=True)
    except requests.exceptions.SSLError:
        try:
            resp = requests.get(url, headers=_headers(engine, referer), timeout=(8, 25),
                                allow_redirects=True, stream=True, verify=False)
        except Exception as exc:
            return None, "SSL 握手失败：%s" % exc, 0
    except requests.exceptions.RequestException as exc:
        return None, "网络请求失败：%s" % exc, 0
    with resp:
        body = resp.raw.read(MAX_PAGE_BYTES + 1, decode_content=True) or b""
        ctype = resp.headers.get("content-type", "")
        if not any(t in ctype.lower() for t in ("html", "xml", "text/plain", "")):
            return None, "这个地址返回的是 %s，不是网页" % (ctype or "未知类型"), resp.status_code
        if len(body) > MAX_PAGE_BYTES:
            body = body[:MAX_PAGE_BYTES]
        temp = requests.models.Response()
        temp._content = body
        temp.headers["content-type"] = ctype
        html = _decode_body(temp)
        return _build_proxy_html(html, resp.url, engine), None, resp.status_code


@router.get("/proxy")
async def proxy(request: Request, url: str = "", engine: str = ""):
    if _guard(request) is None:
        return HTMLResponse(_error_page("请先登录再浏览网页"), status_code=401)
    target, error = _normalize(url)
    if error:
        return HTMLResponse(_error_page(error), status_code=400)
    engine = engine or _browser_state(request).get("browser_engine", "chrome")
    html, error, status = await asyncio.to_thread(_fetch_proxy, target, engine)
    if error:
        return HTMLResponse(_error_page("%s（HTTP %s）" % (error, status or "无响应")),
                            status_code=502)
    return HTMLResponse(html, headers={"Cache-Control": "no-store",
                                       "X-MrHua-Proxy": "1"})


def _text_from_html(html: str) -> Tuple[str, str]:
    """抽正文：标题 + 段落文本。bs4 在就用它，不在就退回粗糙正则。"""
    try:
        from bs4 import BeautifulSoup
        soup = BeautifulSoup(html, "html.parser")
        title = (soup.title.get_text(strip=True) if soup.title else "")
        for tag in soup(["script", "style", "noscript", "nav", "footer", "header",
                         "form", "svg", "iframe", "template"]):
            tag.decompose()
        root = soup.find("article") or soup.find("main") or soup.body or soup
        lines = [line.strip() for line in root.get_text("\n").splitlines()]
    except Exception:
        title_match = re.search(r"<title[^>]*>(.*?)</title>", html, re.I | re.S)
        title = re.sub(r"\s+", " ", title_match.group(1)).strip() if title_match else ""
        text = re.sub(r"(?is)<(script|style|noscript)[^>]*>.*?</\1>", " ", html)
        text = re.sub(r"(?s)<[^>]+>", "\n", text)
        lines = [line.strip() for line in text.splitlines()]
    return title, "\n".join(_clean_lines(lines))


def _clean_lines(lines) -> list:
    """把混进正文的模板字符串/CSS/标签碎屑滤掉。

    有的站点把整段 HTML 塞在 JS 字符串里，抽取时会漏成正文，看起来像乱码。
    """
    kept = []
    seen = set()
    for raw in lines:
        line = re.sub(r"\s+", " ", raw or "").strip()
        if len(line) < 2:
            continue
        if line in seen:
            continue
        lowered = line.lower()
        if re.search(r"</?[a-z][a-z0-9]*[\s>]", lowered):
            continue
        if len(line) > 80 and "{" in line and "}" in line:
            continue
        if "{" in line and "}" in line and (":" in line or ";" in line):
            continue
        if "{" in line and "}" in line and len(line) < 200:
            continue
        if re.match(r"^[#.@][\w\-]+\s*\{", line) or line.endswith("}"):
            continue
        if len(line) > 120 and ("{" in line or ";" in line) and ":" in line:
            continue
        if lowered.startswith(("function(", "function (", "var ", "let ", "const ",
                               "window.", "document.", "$(", "=>")):
            continue
        seen.add(line)
        kept.append(line)
    return kept


def _direct_fetch(url: str, max_chars: int, engine: str) -> Optional[Dict[str, Any]]:
    parsed = urllib.parse.urlparse(url)
    referer = "%s://%s/" % (parsed.scheme, parsed.netloc)
    try:
        resp = requests.get(url, headers=_headers(engine, referer), timeout=(8, 20),
                            allow_redirects=True)
    except Exception as exc:
        return {"error": "网络请求失败：%s" % exc}
    ctype = (resp.headers.get("content-type") or "").lower()
    if "html" in ctype or not ctype:
        title, text = _text_from_html(_decode_body(resp))
        truncated = len(text) > max_chars
        return {
            "title": title or url,
            "url": resp.url,
            "content": text[:max_chars] + ("..." if truncated else ""),
            "chars": len(text),
            "truncated": truncated,
            "engine": engine,
            "source": "直连抓取（%s UA）" % engine,
            "status": resp.status_code,
        }
    if ctype.startswith("text/") or "json" in ctype or "xml" in ctype:
        text = _decode_body(resp)[:max_chars]
        return {"title": url.rsplit("/", 1)[-1] or url, "url": resp.url,
                "content": text, "chars": len(text), "truncated": False,
                "engine": engine, "source": "纯文本（%s）" % ctype.split(";")[0],
                "status": resp.status_code}
    return {"error": "这个地址返回的是 %s，不是可读文本" % (ctype or "未知类型")}


def _playwright_fetch(url: str, max_chars: int, engine: str) -> Optional[Dict[str, Any]]:
    """正文太少时用真实浏览器渲染一次（本机装了 playwright 才有）。"""
    try:
        from playwright.sync_api import sync_playwright
    except Exception:
        return None
    ua = USER_AGENTS.get((engine or "chrome").lower(), USER_AGENTS["chrome"])
    try:
        with sync_playwright() as pw:
            browser = pw.chromium.launch(headless=True)
            page = browser.new_page(user_agent=ua, locale="zh-CN")
            page.goto(url, wait_until="domcontentloaded", timeout=25000)
            try:
                page.wait_for_load_state("networkidle", timeout=8000)
            except Exception:
                pass
            title = page.title()
            text = page.inner_text("body")
            browser.close()
    except Exception:
        return None
    lines = [line.strip() for line in (text or "").splitlines()]
    cleaned = "\n".join(_clean_lines(lines))
    if not cleaned:
        return None
    truncated = len(cleaned) > max_chars
    return {
        "title": title or url,
        "url": url,
        "content": cleaned[:max_chars] + ("..." if truncated else ""),
        "chars": len(cleaned),
        "truncated": truncated,
        "engine": engine,
        "source": "Playwright 真实浏览器（JS 渲染后取值）",
    }


def _fetch_text(url: str, max_chars: int, engine: str) -> Dict[str, Any]:
    direct = _direct_fetch(url, max_chars, engine)
    if direct and not direct.get("error") and direct.get("chars", 0) >= 80:
        return direct
    rendered = _playwright_fetch(url, max_chars, engine)
    if rendered:
        return rendered
    if direct and not direct.get("error"):
        direct["note"] = "这个页面正文偏少，多半是 JS 渲染的；左边网页视图还能看，这边只拿到这些。"
        return direct
    return {"error": (direct or {}).get("error") or "没抓到内容"}


@router.post("/web_fetch")
async def web_fetch(request: Request):
    if _guard(request) is None:
        return _fail("未登录", 401)
    payload = await request.json()
    target, error = _normalize(str(payload.get("url") or ""))
    if error:
        return {"error": error}
    try:
        max_chars = max(1000, min(int(payload.get("max_chars") or 50000), 200000))
    except Exception:
        max_chars = 50000
    engine = str(payload.get("engine") or "") or _browser_state(request).get("browser_engine", "chrome")
    return await asyncio.to_thread(_fetch_text, target, max_chars, engine)


def _browser_state(request: Request) -> Dict[str, Any]:
    runtime = _runtime(request)
    state = runtime.load_state("browser", BROWSER_DEFAULTS)
    merged = dict(BROWSER_DEFAULTS)
    merged.update({k: v for k, v in (state or {}).items() if k in BROWSER_DEFAULTS})
    return merged


@router.get("/browser/settings")
async def get_browser_settings(request: Request):
    if _guard(request) is None:
        return _fail("未登录", 401)
    return {"success": True, "settings": _browser_state(request),
            "engines": list(USER_AGENTS.keys())}


@router.post("/browser/settings")
async def post_browser_settings(request: Request):
    if _guard(request) is None:
        return _fail("未登录", 401)
    payload = await request.json()
    state = _browser_state(request)
    for key in ("browser_engine", "search_engine"):
        if key in payload and payload[key]:
            state[key] = str(payload[key])
    _runtime(request).save_state("browser", state)
    return {"success": True, "settings": state}
