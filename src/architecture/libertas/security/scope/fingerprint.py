"""指纹提取与归一：把瞄准镜的原始素材变成「产品 + 版本 + 证据」。

这里的每一条都必须能倒推回一条原始证据（哪条 banner、哪个响应头、首页哪句话）。
认不出就返回空，不猜——猜测会让后面的知识库核对变成凭空对号入座。

确定性优先：只用正则认这些明确写着自己名字的服务端，不做模糊相似度。
"""

from __future__ import annotations

import re
from typing import Any, Dict, Iterable, List, Optional

# ---------------------------------------------------------------- 服务端 banner
# 端口探嗅拿到的一行问候，本身就写着产品与版本。只认这几种最硬的写法。
_BANNER_SIGNS = (
    (re.compile(r"SSH-\d+\.\d+-OpenSSH[_-]([\w.\-]+)", re.I), "openssh"),
    (re.compile(r"SSH-\d+\.\d+-(\S+?)(?:[_\s]|$)", re.I), "ssh"),
    (re.compile(r"\bvsFTPd\s+([\d.]+)", re.I), "vsftpd"),
    (re.compile(r"\bProFTPD\s+([\d.]+)", re.I), "proftpd"),
    (re.compile(r"\bPure-FTPd\b", re.I), "pure-ftpd"),
    (re.compile(r"redis_version:([\d.]+)", re.I), "redis"),
    (re.compile(r"^\$?[\d.]*\s*\r?\n?redis_version", re.I), "redis"),
    (re.compile(r"\bMySQL\b.*?(\d+\.\d+\.\d+)", re.I), "mysql"),
    (re.compile(r"\bmariadb\b.*?(\d+\.\d+\.\d+)", re.I), "mariadb"),
    (re.compile(r"RFB\s+(\d{3}\.\d{3})", re.I), "vnc"),
    (re.compile(r"^220[ -].*?\b(?:Microsoft FTP Service|FileZilla|Serv-U)\b", re.I), "ftp"),
    # HTTP 服务的 banner / Server 头里最常见的那几个。Tomcat 尤其重要：
    # 首页没有指纹命中时，只有 Server 头还带着版本，不认就整块丢了。
    (re.compile(r"\bApache[- ]Tomcat/([\d.]+)", re.I), "tomcat"),
    (re.compile(r"\bJetty\(?\s*v?([\d.]+)", re.I), "jetty"),
    (re.compile(r"\bnginx/([\d.]+)", re.I), "nginx"),
)

# ---------------------------------------------------------------- 响应头
_SERVER_HEADER_RE = re.compile(r"^server:\s*([^\r\n]+)", re.M | re.I)
# nginx/1.18.0、Apache/2.4.49、Microsoft-IIS/10.0、Jetty(9.4.43)
_SERVER_TOKEN_RE = re.compile(r"([A-Za-z][A-Za-z0-9_.\-]*)\s*[/ ]\s*(\d+(?:\.\d+)+[\w.\-]*)")

# ---------------------------------------------------------------- 首页指纹 stdout
# aim 里 fingerprint 检查的 stdout 形状：`Apache Tomcat 9.0.31　命中「…」`
_FP_LINE_RE = re.compile(r"^(?P<product>[^\s　]+(?:\s+[^\s　]+)*?)(?:\s+(?P<version>\d+(?:\.\d+)+[\w.\-]*))?\s*　?命中")


def _clean_version(text: str) -> str:
    return str(text or "").strip().strip(".,;)】]").rstrip("-")


# 连接器/引擎别名：Server 头写的是它们，但漏洞库里的条目挂在宿主产品名下。
# 只换名字，不搬版本——`Apache-Coyote/1.1` 的 1.1 是连接器版本，当成 Tomcat
# 版本去对区间会凭空判"不含"，那比认不出更糟。
_PRODUCT_ALIAS = {
    "coyote": "tomcat",
    "tomcat-coyote": "tomcat",
    "coyote-connector": "tomcat",
}
# 这些产品的版本只在自家 banner 里可信，Server 头里的数字不算它的版本。
_VERSION_LOST = {"tomcat"}


def normalize_product(name: str) -> str:
    """产品名归一成知识库好搜的词：去掉厂商前缀，全小写。

    NVD 的 affected_products 是 `f5 nginx`、`apache tomcat` 这种带厂商的写法，
    直接拿 "Apache Tomcat" 当关键词也能命中，但 "Oracle WebLogic" 这种会被空格切碎，
    所以统一取「去厂商后的主词」。
    """
    text = str(name or "").strip().lower()
    if not text:
        return ""
    text = re.sub(r"\b(apache|oracle|microsoft|f5|nginx inc|red hat|canonical|cisco|vmware)\b", " ", text)
    text = re.sub(r"[\s_]+", " ", text).strip()
    # 取最后一个词：`apache tomcat` → tomcat，`web logic` → logic（少见，可接受）
    parts = [p for p in text.split(" ") if p]
    if not parts:
        return ""
    tail = parts[-1]
    # 去掉厂商词之后可能剩下 "-coyote" 这种带分隔符的残渣（"Apache-Coyote/1.1"）。
    # 不修的话知识库里会多出一个叫 "-coyote" 的产品，一查 0 条。
    tail = re.sub(r"^[^a-z0-9]+|[^a-z0-9]+$", "", tail)
    return _PRODUCT_ALIAS.get(tail, tail)


class Fingerprint:
    """一条指纹：产品、版本（可能为空）、以及它凭什么被认出来。"""

    __slots__ = ("product", "version", "source", "evidence")

    def __init__(self, product: str, version: str = "", source: str = "", evidence: str = ""):
        self.product = product
        self.version = _clean_version(version)
        self.source = source          # html / banner / header / cookie / manual
        self.evidence = evidence[:400]

    def to_dict(self) -> Dict[str, str]:
        return {
            "product": self.product,
            "version": self.version,
            "source": self.source,
            "evidence": self.evidence,
        }

    def __repr__(self) -> str:  # pragma: no cover - 调试用
        return f"<Fingerprint {self.product} {self.version} via {self.source}>"


def _from_banner(banner: str) -> Optional[Fingerprint]:
    text = str(banner or "").strip()
    if not text:
        return None
    for pattern, product in _BANNER_SIGNS:
        match = pattern.search(text)
        if not match:
            continue
        version = match.group(1) if match.groups() else ""
        if product == "ssh" and not version:
            continue
        if product == "ssh" and version.lower().startswith("openssh"):
            product = "openssh"
            version = version.split("_", 1)[-1].split("-", 1)[-1]
        return Fingerprint(product, version, "banner", text.splitlines()[0][:200])
    return None


def _from_server_header(raw_head: str) -> List[Fingerprint]:
    out: List[Fingerprint] = []
    for line in _SERVER_HEADER_RE.findall(str(raw_head or "")):
        for product, version in _SERVER_TOKEN_RE.findall(line):
            raw_name = normalize_product(product)
            if not raw_name or raw_name in ("http", "https"):
                continue
            name = raw_name
            if name in _VERSION_LOST:
                # 只证明"是它"，版本留给 banner / 首页去说。
                version = ""
            out.append(Fingerprint(name, version, "header", f"server: {line.strip()[:160]}"))
    return out


def _from_fingerprint_checks(checks: Iterable[Dict[str, Any]]) -> List[Fingerprint]:
    out: List[Fingerprint] = []
    for check in checks or []:
        if str(check.get("tool")) != "fingerprint":
            continue
        stdout = str(check.get("stdout") or "").strip()
        if not stdout:
            continue
        if stdout.lower().startswith("set-cookie"):
            # Shiro 那条：cookie 只证明"是 Shiro"，版本得另外确认
            out.append(Fingerprint("shiro", "", "cookie", stdout[:200]))
            continue
        match = _FP_LINE_RE.match(stdout)
        if match:
            product = match.group("product").strip()
            version = match.group("version") or ""
            out.append(Fingerprint(normalize_product(product) or product.lower(),
                                   version, "html", stdout[:200]))
            continue
        # 兜底：整行就是 "产品 版本"
        head = stdout.split("　")[0].strip()
        bits = head.rsplit(" ", 1)
        if len(bits) == 2 and re.match(r"^\d+(?:\.\d+)+", bits[1]):
            out.append(Fingerprint(normalize_product(bits[0]) or bits[0].lower(),
                                   bits[1], "html", stdout[:200]))
    return out


def _from_sniff_checks(checks: Iterable[Dict[str, Any]]) -> List[Fingerprint]:
    out: List[Fingerprint] = []
    for check in checks or []:
        if str(check.get("tool")) != "service_sniff":
            continue
        stdout = str(check.get("stdout") or "")
        match = re.search(r"banner=(.*)$", stdout)
        banner = match.group(1) if match else stdout
        fp = _from_banner(banner)
        if fp:
            out.append(fp)
        else:
            kind = re.search(r"kind=(\w+)", stdout)
            if kind and kind.group(1) not in ("unknown", "unreachable", "http"):
                out.append(Fingerprint(kind.group(1).lower(), "", "banner", banner[:200]))
    return out


def extract(aim_result: Dict[str, Any]) -> List[Fingerprint]:
    """从一份 aim 结果里把所有指纹捞出来，按「产品+版本」去重。

    顺序有意义：证据越硬的越靠前（banner > header > html > cookie），
    后面核知识库时同一个产品只核一次，用最硬的那条证据。
    """
    checks = (aim_result or {}).get("checks") or []
    pool: List[Fingerprint] = []
    pool.extend(_from_sniff_checks(checks))
    pool.extend(_from_server_header(_server_raw(aim_result)))
    pool.extend(_from_fingerprint_checks(checks))

    seen = set()
    out: List[Fingerprint] = []
    for fp in pool:
        if not fp.product:
            continue
        key = (fp.product, fp.version)
        if key in seen:
            continue
        seen.add(key)
        out.append(fp)

    # 同一个产品既有"带版本"又有"只认得出身份"的两条时，只留带版本的。
    # 否则页面上会并排出现 tomcat 8.5.19 和 tomcat（空），人要自己判断哪条算数。
    with_ver = {fp.product for fp in out if fp.version}
    return [fp for fp in out if fp.version or fp.product not in with_ver]


def _server_raw(aim_result: Dict[str, Any]) -> str:
    """把 checks 里 http_headers 的 stdout 拼起来——Server 头就在里面。"""
    text = []
    for check in (aim_result or {}).get("checks") or []:
        if str(check.get("tool")) == "http_headers" and check.get("stdout"):
            text.append(str(check["stdout"]))
    return "\n".join(text)


def manual(product: str, version: str = "", evidence: str = "") -> Optional[Fingerprint]:
    """人手动给的一条指纹（页面上手填产品/版本时走这里）。"""
    name = normalize_product(product)
    if not name:
        return None
    return Fingerprint(name, version, "manual", evidence or f"人工填写：{product} {version}".strip())
