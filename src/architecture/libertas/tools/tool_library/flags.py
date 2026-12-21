"""派生 flag：把工具参数翻译成命令行片段。

模板里出现的占位符分四类，只有第一类能靠字符串替换解决：

1. 直接值      {target} {ports}            → 原样填值
2. 布尔开关    {xml_flag} {ssl_flag}       → 为真给 flag，为假整段消失（不留孤零零的 -）
3. 带值开关    {headers_flag} {data_flag}  → 有值给 "flag 值"，无值整段消失
4. 枚举/平台   {scan_type_flag} {netstat_flag} → 由表翻译；平台 token 按 nt/posix 分叉

第 2、3、4 类的旗标写法是各工具自身的事实，全部写死在这张表里。
模板不猜、执行不猜：表里没有的 token 就原样留下，让预检把它报出来。
"""

from __future__ import annotations

import os
import re
from typing import Any, Dict, Optional

# 占位符: (源参数, 为真时的命令行片段)
BOOL_TOKENS = {
    "xml_flag": ("output_xml", "-oX -"),
    "ssl_flag": ("ssl", "-ssl"),
    "silent_flag": ("silent", "-silent"),
    "dbs_flag": ("dbs", "--dbs"),
    "dump_flag": ("dump", "--dump"),
    "redirect_flag": ("follow_redirects", "-L"),
}

# 占位符: (源参数, 片段模板，{v} 换成值)
VALUE_TOKENS = {
    "headers_flag": ("headers", '-H "{v}"'),
    "data_flag": ("data", '-d "{v}"'),
    "extensions_flag": ("extensions", "-X {v}"),
    "wordlist_flag": ("wordlist", "-P {v}"),
    "password_flag": ("password", "-p {v}"),
    "dns_server_flag": ("dns_server", "@{v}"),
}

# 占位符: (源参数, 值 → 片段)
ENUM_TOKENS = {
    "scan_type_flag": ("scan_type", {
        "syn": "-sS",
        "udp": "-sU",
        "connect": "-sT",
        "version": "-sV",
        "os": "-O",
        "vuln": "--script vuln",
        "intense": "-A",
        "ping": "-sn",
    }),
    "timing_flag": ("timing", {f"T{i}": f"-T{i}" for i in range(6)}),
}

# 平台相关 token: nt = Windows 本机二进制，posix = WSL / Linux
PLATFORM_TOKENS = {
    "ping_count_flag": {"nt": "-n {v}", "posix": "-c {v}"},
    # Windows 的 -w 等的是毫秒，Linux 的 -W 等的是秒
    "ping_wait_flag": {"nt": "-w {v_ms}", "posix": "-W {v}"},
}

PLACEHOLDER_RE = re.compile(r"\{([A-Za-z_][A-Za-z0-9_]*)\}")
SPACES_RE = re.compile(r"[ \t]{2,}")


def platform_key() -> str:
    return "nt" if os.name == "nt" else "posix"


def _truthy(value: Any) -> bool:
    if isinstance(value, bool):
        return value
    if value is None:
        return False
    if isinstance(value, (int, float)):
        return bool(value)
    return str(value).strip().lower() in ("1", "true", "yes", "on", "是")


def _netstat_flag(params: Dict[str, Any], platform: str) -> str:
    """netstat 的两套参数不能混：Windows 用 -a -n [-p TCP] [-o]，Linux 用 -a/-l -n -p -t/-u。"""
    proto = str(params.get("protocol") or "all").lower()
    listen = _truthy(params.get("show_listening", True))
    show_proc = _truthy(params.get("show_process", True))

    if platform == "nt":
        parts = ["-a", "-n"]
        if proto in ("tcp", "udp"):
            parts += ["-p", proto.upper()]
        if show_proc:
            parts.append("-o")
        return " ".join(parts)

    parts = ["-n"]
    parts.append("-l" if listen else "-a")
    parts.append({"tcp": "-t", "udp": "-u"}.get(proto, "-tu"))
    if show_proc:
        parts.append("-p")
    return " ".join(parts)


def render(template: str, parameters: Optional[Dict[str, Any]] = None,
           platform: Optional[str] = None) -> str:
    """把模板渲染成命令行。表里没有的 token 保持原样，交给预检报错。"""
    params = dict(parameters or {})
    plat = platform or platform_key()
    cmd = template

    # 1) 平台 token
    for token, by_plat in PLATFORM_TOKENS.items():
        placeholder = "{" + token + "}"
        if placeholder not in cmd:
            continue
        frag = by_plat.get(plat, "")
        source = {"ping_count_flag": "count", "ping_wait_flag": "timeout"}[token]
        value = params.get(source)
        if value in (None, ""):
            frag = ""
        else:
            try:
                num = float(value)
                shown = str(int(num)) if num == int(num) else str(num)
                frag = frag.replace("{v}", shown).replace("{v_ms}", str(int(num * 1000)))
            except (TypeError, ValueError):
                frag = frag.replace("{v}", str(value)).replace("{v_ms}", str(value))
        cmd = cmd.replace(placeholder, frag)

    # netstat 单独算，因为它要读三个参数
    if "{netstat_flag}" in cmd:
        cmd = cmd.replace("{netstat_flag}", _netstat_flag(params, plat))

    # 2) 枚举 token
    for token, (source, mapping) in ENUM_TOKENS.items():
        placeholder = "{" + token + "}"
        if placeholder not in cmd:
            continue
        raw = params.get(source)
        frag = mapping.get(str(raw)) if raw not in (None, "") else ""
        cmd = cmd.replace(placeholder, frag or "")

    # 3) 布尔开关
    for token, (source, frag) in BOOL_TOKENS.items():
        placeholder = "{" + token + "}"
        if placeholder not in cmd:
            continue
        cmd = cmd.replace(placeholder, frag if _truthy(params.get(source)) else "")

    # 4) 带值开关
    for token, (source, frag) in VALUE_TOKENS.items():
        placeholder = "{" + token + "}"
        if placeholder not in cmd:
            continue
        value = params.get(source)
        if value in (None, "") or (isinstance(value, (list, tuple)) and not value):
            cmd = cmd.replace(placeholder, "")
            continue
        if isinstance(value, (list, tuple)):
            value = " ".join(str(v) for v in value)
        cmd = cmd.replace(placeholder, frag.replace("{v}", str(value)))

    # 5) 直接值
    for key, value in params.items():
        placeholder = "{" + key + "}"
        if placeholder not in cmd:
            continue
        if isinstance(value, (list, tuple)):
            value = " ".join(str(v) for v in value)
        cmd = cmd.replace(placeholder, str(value))

    # 6) 表里没有的占位符：不填，留着让预检报出来
    cmd = SPACES_RE.sub(" ", cmd).strip()
    return cmd


def dangling_flags(cmd: str) -> list:
    """找出没有值的空旗标：只有 "-" 本身、且前一个 token 不是旗标的，才算空。

    `nmap -oX -` 里的那个 `-` 是"XML 输出到标准输出"，不是空旗标：
    删了它就等于把 `-oX` 的输出目标吞掉，nmap 会直接把 `127.0.0.1` 当成文件名。
    """
    tokens = (cmd or "").split()
    bad = []
    for index, token in enumerate(tokens):
        if token not in ("-", "--"):
            continue
        if index and tokens[index - 1].startswith("-"):
            continue
        bad.append(token)
    return bad


def leftover_placeholders(cmd: str):
    return sorted(set(PLACEHOLDER_RE.findall(cmd or "")))
