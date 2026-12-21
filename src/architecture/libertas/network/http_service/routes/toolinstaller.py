"""安全工具安装：先如实报「装了什么」，再允许补装缺的。

只做三件小事，不猜也不假装：

1. 检测：按当前机器真实的包管理器后端跑一遍探测，把 20 个工具的真实路径
   报上来；查不到就是「未安装」，不写假版本号。
2. 安装：只认下面 _CATALOG 里的白名单，命令由代码拼（包名来自代码，不是
   请求），所以拼不出别的命令。
3. 留痕：每次检测/安装都往 records 写一条，通知中心与告警读同一条。

后端是按平台选出来的，不写死某一种：

- Windows + WSL（kali-linux）→ `wsl -d kali-linux -- apt-get install`
- macOS → `brew install`（没有 brew 时，ProjectDiscovery 那批可以走 `go install`）
- Linux → `apt-get install`（不是 root 就如实回「需要你手执行这条」）
- 什么都没有 → 不假装能装，回手动命令

工具本身不进分发包：包只带「怎么检测、怎么装」的说明，装不装由使用者决定。
"""


from __future__ import annotations

import os
import platform
import shutil
import subprocess
import time
from typing import Any, Dict, List, Optional, Tuple

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from ..runtime import SESSION_COOKIE
from . import records as record_store
from . import snapshots as snapshot_store

router = APIRouter(prefix="/api", tags=["toolinstaller"])

_WSL_DISTRO = "kali-linux"
_TIMEOUT_PROBE = 25
_TIMEOUT_INSTALL = 240

# name（可执行名）, 显示名, 分类, 一句话说明, apt 包名, 官网
_CATALOG: List[Dict[str, str]] = [
    {"name": "nmap", "display_name": "Nmap", "category": "信息收集",
     "desc": "端口扫描与服务/版本识别", "pkg": "nmap", "website": "https://nmap.org/"},
    {"name": "masscan", "display_name": "Masscan", "category": "信息收集",
     "desc": "互联网级高速端口扫描", "pkg": "masscan", "website": "https://github.com/robertdavidgraham/masscan"},
    {"name": "naabu", "display_name": "Naabu", "category": "信息收集",
     "desc": "ProjectDiscovery 的快速端口扫描", "pkg": "naabu", "website": "https://github.com/projectdiscovery/naabu"},
    {"name": "subfinder", "display_name": "Subfinder", "category": "信息收集",
     "desc": "被动子域名枚举", "pkg": "subfinder", "website": "https://github.com/projectdiscovery/subfinder"},
    {"name": "dnsx", "display_name": "dnsx", "category": "信息收集",
     "desc": "DNS 批量解析与探测", "pkg": "dnsx", "website": "https://github.com/projectdiscovery/dnsx"},
    {"name": "whois", "display_name": "Whois", "category": "信息收集",
     "desc": "域名注册信息查询", "pkg": "whois", "website": "https://www.kali.org/tools/whois/"},
    {"name": "dig", "display_name": "dig", "category": "信息收集",
     "desc": "DNS 查询与追踪", "pkg": "dnsutils", "website": "https://www.kali.org/tools/dnsutils/"},
    {"name": "whatweb", "display_name": "WhatWeb", "category": "信息收集",
     "desc": "Web 技术栈指纹识别", "pkg": "whatweb", "website": "https://github.com/urbanadventurer/WhatWeb"},
    {"name": "nikto", "display_name": "Nikto", "category": "Web 扫描",
     "desc": "Web 服务器配置与已知问题扫描", "pkg": "nikto", "website": "https://github.com/sullo/nikto"},
    {"name": "dirb", "display_name": "DIRB", "category": "Web 扫描",
     "desc": "目录与文件爆破", "pkg": "dirb", "website": "https://www.kali.org/tools/dirb/"},
    {"name": "gobuster", "display_name": "Gobuster", "category": "Web 扫描",
     "desc": "目录/DNS/虚拟主机爆破", "pkg": "gobuster", "website": "https://github.com/OJ/gobuster"},
    {"name": "ffuf", "display_name": "ffuf", "category": "Web 扫描",
     "desc": "高速模糊测试与目录发现", "pkg": "ffuf", "website": "https://github.com/ffuf/ffuf"},
    {"name": "wpscan", "display_name": "WPScan", "category": "Web 扫描",
     "desc": "WordPress 漏洞扫描", "pkg": "wpscan", "website": "https://wpscan.com/"},
    {"name": "sqlmap", "display_name": "sqlmap", "category": "漏洞验证",
     "desc": "SQL 注入检测与利用", "pkg": "sqlmap", "website": "https://sqlmap.org/"},
    {"name": "nuclei", "display_name": "Nuclei", "category": "漏洞验证",
     "desc": "基于模板的漏洞验证", "pkg": "nuclei", "website": "https://github.com/projectdiscovery/nuclei"},
    {"name": "searchsploit", "display_name": "SearchSploit", "category": "漏洞验证",
     "desc": "本地 Exploit-DB 检索", "pkg": "exploitdb", "website": "https://www.exploit-db.com/"},
    {"name": "hydra", "display_name": "Hydra", "category": "口令审计",
     "desc": "多协议在线口令爆破", "pkg": "hydra", "website": "https://github.com/vanhauser-thc/thc-hydra"},
    {"name": "medusa", "display_name": "Medusa", "category": "口令审计",
     "desc": "并行口令爆破", "pkg": "medusa", "website": "https://github.com/jmk-foofus/medusa"},
    {"name": "hashcat", "display_name": "Hashcat", "category": "口令审计",
     "desc": "离线哈希破解（GPU）", "pkg": "hashcat", "website": "https://hashcat.net/hashcat/"},
    {"name": "msfconsole", "display_name": "Metasploit", "category": "漏洞验证",
     "desc": "漏洞利用框架", "pkg": "metasploit-framework", "website": "https://www.metasploit.com/"},
]

# 按需 Python 依赖：既不进分发包、也不进 vendor/wheelhouse。
# 分发包里带 impacket 的后果实测过：wheel 会把 70 个 GetNPUsers.py 这类脚本
# 摊进 Scripts\，杀毒当场锁文件，pip 改 shebang 拿到 EINVAL；就算装上了，
# 整份应用也会被拖进可疑名单。所以包永远不带，谁要用谁在这里装。
# 装的位置是 <pack-data>/pydeps（见 tool_installer/pydeps.py），删目录即卸载。
_PY_ONDEMAND: List[Dict[str, str]] = [
    {"name": "impacket", "module": "impacket", "spec": "impacket==0.13.1",
     "display_name": "Impacket", "category": "按需依赖",
     "desc": "SMB / WMI / LDAP 协议工具包（Python 库）。包内默认不带，用到 SMB 枚举这类功能时按需安装。",
     "website": "https://github.com/fortra/impacket"},
]

_cache: Dict[str, Any] = {"at": 0.0, "rows": []}


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


def _wsl_available() -> bool:
    return shutil.which("wsl") is not None


# ---------------------------------------------------------------- 平台后端
#
# 这台机器用什么装软件，是「查出来的」不是「假设的」：Windows 看有没有 wsl，
# macOS 看有没有 brew，Linux 看有没有 apt-get，都不行就如实说没法装。

# 同一个包在不同包管理器里名字不一样，只列真的不一样的
_BREW_PKG = {"dnsutils": "bind", "metasploit-framework": "metasploit"}

# ProjectDiscovery 那批在 brew 里是 formula 也常常跟不上，go install 更稳
_GO_PKG = {
    "naabu": "github.com/projectdiscovery/naabu/v2/cmd/naabu@latest",
    "subfinder": "github.com/projectdiscovery/subfinder/v2/cmd/subfinder@latest",
    "dnsx": "github.com/projectdiscovery/dnsx/cmd/dnsx@latest",
    "nuclei": "github.com/projectdiscovery/nuclei/v3/cmd/nuclei@latest",
}


def _host_platform() -> str:
    system = platform.system().lower()
    if system.startswith("win"):
        return "windows"
    if system == "darwin":
        return "darwin"
    return "linux"


def _backend() -> Dict[str, Any]:
    """当前机器可用的安装后端：wsl / brew / apt / go / none。"""
    host = _host_platform()
    if host == "windows":
        if _wsl_available():
            return {"kind": "wsl", "host": host, "label": "WSL " + _WSL_DISTRO}
        return {"kind": "none", "host": host, "label": "本机没有 WSL"}
    if shutil.which("brew"):
        return {"kind": "brew", "host": host, "label": "Homebrew"}
    if shutil.which("apt-get"):
        return {"kind": "apt", "host": host, "label": "apt-get"}
    if shutil.which("go"):
        return {"kind": "go", "host": host, "label": "go install"}
    return {"kind": "none", "host": host, "label": "本机没找到 brew / apt-get"}


def _install_plan(item: Dict[str, str]) -> Tuple[Optional[List[str]], str, str]:
    """返回 (要执行的 argv, 给人看的命令, 备注)。argv 为 None 表示这台机器装不了。

    命令全部由代码拼出来：包名只来自 _CATALOG，请求里没有可乘之机。
    """
    backend = _backend()
    kind = backend["kind"]
    pkg = item["pkg"]
    go_pkg = _GO_PKG.get(item["name"], "")

    if kind == "wsl":
        command = "DEBIAN_FRONTEND=noninteractive apt-get install -y " + pkg
        return ["wsl", "-d", _WSL_DISTRO, "--", "/bin/sh", "-c", command], command, "在 WSL 里装"

    if kind == "brew":
        brew_pkg = _BREW_PKG.get(pkg, item["name"])
        return ["brew", "install", brew_pkg], "brew install " + brew_pkg, "Homebrew 装到 /opt/homebrew 或 /usr/local"

    if kind == "apt":
        argv = ["apt-get", "install", "-y", pkg]
        root = hasattr(os, "geteuid") and os.geteuid() == 0
        note = "" if root else "当前进程不是 root，安装大概率会失败；失败后照这条自己执行一次"
        return argv, "apt-get install -y " + pkg, note

    if go_pkg and shutil.which("go"):
        command = "go install " + go_pkg
        return ["go", "install", go_pkg], command, "用 go install 装到 GOPATH/bin"

    # 这台机器装不了，就给一条「照着敲就行」的命令，按平台写，别给错平台的
    host = _host_platform()
    if host == "windows":
        manual = "wsl -d <你的发行版> -- apt-get install -y " + pkg
    elif host == "darwin":
        manual = "brew install " + _BREW_PKG.get(pkg, item["name"]) if not go_pkg \
            else "go install " + go_pkg
    else:
        manual = "sudo apt-get install -y " + pkg
    return None, manual, "这台机器没有可用的包管理器，这条命令请你自己执行"


def _local_probe(names: List[str]) -> Dict[str, str]:
    """不走 WSL 的探测：按 PATH 找，找不到就是空串。"""
    return {name: (shutil.which(name) or "") for name in names}



def _probe() -> Dict[str, str]:
    """按当前后端探测 20 个可执行名的真实路径（查不到返回空串）。

    踩过的坑：`wsl.exe -- /bin/sh -c` 里带 `$变量` 会被外面那一层吃掉，
    输出只剩 `=`，于是一屏工具全报「未安装」。这里改成不依赖任何 shell 变量：
    每个工具一句 `command -v X || echo "X MISSING"`，按顺序对回去。
    """
    names = [item["name"] for item in _CATALOG]
    if _backend()["kind"] != "wsl":
        return _local_probe(names)
    script = "; ".join('command -v %s || echo "%s MISSING"' % (name, name) for name in names)
    try:
        done = subprocess.run(
            ["wsl", "-d", _WSL_DISTRO, "--", "/bin/sh", "-c", script],
            capture_output=True, timeout=_TIMEOUT_PROBE,
        )
    except Exception:
        return {}
    text = (done.stdout or b"").decode("utf-8", "replace").replace("\r", "")
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    found: Dict[str, str] = {}
    index = 0
    for line in lines:
        if index >= len(names):
            break
        if line.endswith("MISSING"):
            found[names[index]] = ""
        else:
            found[names[index]] = line
        index += 1
    return found


def _rows(force: bool = False) -> List[Dict[str, Any]]:
    now = time.time()
    if not force and _cache["rows"] and now - _cache["at"] < 60:
        return _cache["rows"]
    found = _probe()
    rows = []
    for item in _CATALOG:
        path = found.get(item["name"], "")
        plan_argv, plan_text, plan_note = _install_plan(item)
        rows.append({
            "name": item["name"],
            "display_name": item["display_name"],
            "category": item["category"],
            "desc": item["desc"],
            "installed": bool(path),
            "path": path,
            "version": "",
            "install_cmd": plan_text,
            "installable": plan_argv is not None,
            "install_note": plan_note,
            "website": item["website"],
        })
    _cache["rows"] = rows
    _cache["at"] = now
    return rows


def _py_store():
    from libertas.tools.legacy_tools.tool_installer import pydeps as store

    return store


def _py_rows() -> List[Dict[str, Any]]:
    """按需依赖的真实状态：只有真的 import 得动才算「已安装」。"""
    store = _py_store()
    rows = []
    for item in _PY_ONDEMAND:
        state = store.status(item["module"])
        rows.append({
            "name": item["name"],
            "display_name": item["display_name"],
            "category": item["category"],
            "desc": item["desc"],
            "installed": bool(state.get("installed")),
            "version": state.get("version", ""),
            "path": state.get("path", ""),
            "error": state.get("error", ""),
            "install_cmd": "pip install --target <pack-data>/pydeps " + item["spec"],
            "website": item["website"],
        })
    return rows


@router.get("/toolinstaller/list")
async def toolinstaller_list(request: Request, refresh: int = 0):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    rows = _rows(force=bool(refresh))
    installed = len([row for row in rows if row["installed"]])
    backend = _backend()
    if backend["kind"] == "wsl":
        scope = f"检测范围：WSL {_WSL_DISTRO}（Windows 侧工具不在检测内）"
    elif backend["kind"] == "none":
        scope = "检测范围：本机 PATH（没找到 brew / apt-get，只能看已装的）"
    else:
        scope = "检测范围：本机 PATH（" + backend["label"] + " 装的都在里面）"
    return {
        "success": True,
        "tools": rows,
        "installed": installed,
        "scope": scope,
        "platform": _host_platform(),
        "backend": backend,
        "wsl": _wsl_available(),
        "py_tools": _py_rows(),
        "py_dir": str(_py_store().directory()),
    }


@router.post("/toolinstaller/pyinstall/{name}")
async def toolinstaller_pyinstall(request: Request, name: str):
    """把按需依赖装进包自己的 pydeps 目录，装完当场验证 import。"""
    user = _current_user(request)
    if not user:
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    item = next((row for row in _PY_ONDEMAND if row["name"] == name), None)
    if item is None:
        return JSONResponse({"success": False, "error": "不在按需安装清单里"}, status_code=400)

    store = _py_store()
    started = time.time()
    done = store.install(item["spec"])
    state = store.status(item["module"])
    ok = bool(done.get("ok")) and bool(state.get("installed"))
    output = str(done.get("output", ""))
    error = ""
    if not ok:
        raw = output or str(state.get("error", "")) or "未拿到输出"
        if store.looks_blocked(raw):
            error = ("本机安全软件把这个包的文件拦住了（它的 wheel 里就是 GetNPUsers.py、"
                     "secretsdump.py 这类文件名），pip 连读都读不了。\n"
                     "要在这台机器上用：自己把 pydeps 目录加进杀毒软件的排除项，"
                     "或者改用 WSL 里的同名工具。\n"
                     "包本身不受影响，用不到它的功能就照常跑。\n\n---- pip 原话 ----\n" + raw)
        else:
            error = raw
        cleaned = done.get("cleaned") or []
        if cleaned:
            error += "\n\n这次落下的半成品已经清掉了（%d 项），pydeps 里没有残渣。" % len(cleaned)
    record_store.append_record(
        source="工具安装", kind="py_install",
        title=("安装成功：" if ok else "安装失败：") + item["display_name"],
        status="ok" if ok else "error",
        command="pip install --target pydeps " + item["spec"], target=str(store.directory()),
        tags=["tool", "pydeps", item["category"]], raw=error or output,
    )
    return {
        "success": ok,
        "name": name,
        "version": state.get("version", ""),
        "output": output,
        "error": "" if ok else error,
        "elapsed_ms": int((time.time() - started) * 1000),
        "website": item["website"],
    }


@router.post("/toolinstaller/pyuninstall")
async def toolinstaller_pyuninstall(request: Request):
    """清空 pydeps——那里只放按需依赖，清掉就是全卸。"""
    user = _current_user(request)
    if not user:
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    store = _py_store()
    done = store.uninstall_all()
    record_store.append_record(
        source="工具安装", kind="py_uninstall",
        title="清空按需依赖：%s" % ("成功" if done.get("ok") else "失败"),
        status="ok" if done.get("ok") else "error",
        command="rmtree pydeps", target=str(store.directory()),
        tags=["tool", "pydeps"], raw=str(done.get("output", "")),
    )
    return {"success": bool(done.get("ok")), "output": done.get("output", ""),
            "error": "" if done.get("ok") else done.get("output", "")}


@router.post("/toolinstaller/install/{name}")
async def toolinstaller_install(request: Request, name: str):
    user = _current_user(request)
    if not user:
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    item = next((row for row in _CATALOG if row["name"] == name), None)
    if item is None:
        return JSONResponse({"success": False, "error": "不在安装白名单里"}, status_code=400)
    # 装不装得动由后面的 _install_plan 按平台判断，这里不再假设一定是 WSL

    # 装了快照功能之后，「更新工具前自动拍一份」才真的有东西可拍；
    # 开关在快照窗口里，默认关，没开就什么都不做。
    snapshot_note = ""
    if snapshot_store._auto_enabled():
        snap = snapshot_store.create_snapshot(
            "自动：安装 %s 前" % item["display_name"],
            owner=getattr(user, "username", "") or "", kind="auto",
        )
        snapshot_note = snap["snapshot"]["id"] if snap.get("success") else \
            "自动快照失败：" + str(snap.get("error", ""))

    started = time.time()
    argv, command_text, plan_note = _install_plan(item)
    if argv is None:
        return JSONResponse(
            {"success": False,
             "error": "这台机器没有可用的包管理器，没法替你装。\n" + plan_note +
                      "\n\n请自己执行：\n" + command_text,
             "command": command_text},
            status_code=503,
        )
    try:
        done = subprocess.run(argv, capture_output=True, timeout=_TIMEOUT_INSTALL)
        ok = done.returncode == 0
        out = ((done.stdout or b"") + (done.stderr or b"")).decode("utf-8", "replace")
    except subprocess.TimeoutExpired:
        ok, out = False, f"安装超时（>{_TIMEOUT_INSTALL}s），可能仍在后台下载"
    except Exception as exc:  # pragma: no cover - 只是把异常原文带出去
        ok, out = False, f"安装异常: {exc}"

    tail = out.strip().splitlines()[-12:]
    record_store.append_record(
        source="工具安装", kind="tool_install",
        title=("安装成功：" if ok else "安装失败：") + item["display_name"],
        status="ok" if ok else "error",
        command=command_text, target=_backend()["label"],
        tags=["tool", item["category"]], raw="\n".join(tail),
    )
    _cache["at"] = 0.0  # 下次列表强制重新检测，别让界面停在旧状态
    return {
        "success": ok,
        "name": name,
        "error": "" if ok else "\n".join(tail) or "未拿到输出",
        "output": "\n".join(tail),
        "command": command_text,
        "elapsed_ms": int((time.time() - started) * 1000),
        "website": item["website"],
        "snapshot": snapshot_note,
    }


# ------------------------------------------------------------------ 字典
#
# 不联网下载：这台机器连 raw.githubusercontent.com 会 TLS 失败（被拦/超时），
# 而 WSL 的 kali 里本来就有 1.9GB 的 SecLists 与 DIRB 字典。
# 所以这里做的是「从 WSL 取到本机」——先如实报有哪些，再复制过去。

_WORDLISTS = [
    {"id": "web-common", "name": "常见目录 common.txt", "category": "Web", "size": "约 46 KB",
     "desc": "SecLists 的 Web-Content/common.txt，目录发现起步用",
     "src": "/usr/share/seclists/Discovery/Web-Content/common.txt", "file": "web-common.txt"},
    {"id": "dir-medium", "name": "目录爆破 medium（2.3）", "category": "Web", "size": "约 20 MB",
     "desc": "directory-list-2.3-medium.txt，跑得久但命中多",
     "src": "/usr/share/seclists/Discovery/Web-Content/directory-list-2.3-medium.txt",
     "file": "directory-list-2.3-medium.txt"},
    {"id": "dirb-common", "name": "DIRB common.txt", "category": "Web", "size": "约 4 KB",
     "desc": "DIRB 自带的小字典，最快的一轮",
     "src": "/usr/share/dirb/wordlists/common.txt", "file": "dirb-common.txt"},
    {"id": "subdomains-5k", "name": "子域名字典 5k", "category": "DNS", "size": "约 250 KB",
     "desc": "subdomains-top1million-5000.txt",
     "src": "/usr/share/seclists/Discovery/DNS/subdomains-top1million-5000.txt",
     "file": "subdomains-5000.txt"},
    {"id": "passwords-1k", "name": "常见口令 1k", "category": "口令", "size": "约 8 KB",
     "desc": "最常用的 1000 个口令，自查弱口令用",
     "src": "/usr/share/seclists/Passwords/Common-Credentials/10-million-password-list-top-1000.txt",
     "file": "passwords-top1000.txt"},
    {"id": "rockyou", "name": "rockyou.txt", "category": "口令", "size": "约 133 MB",
     "desc": "Kali 自带的口令字典（解压后）",
     "src": "/usr/share/wordlists/rockyou.txt", "file": "rockyou.txt"},
]


# 本机后端下「源字典不在」时，告诉用户装哪个包才有这份文件
_WORDLIST_HINT = {
    "web-common": "装 seclists 才有：brew install seclists（Linux：apt-get install seclists）",
    "dir-medium": "装 seclists 才有：brew install seclists（Linux：apt-get install seclists）",
    "dirb-common": "装 dirb 才有：brew install dirb（Linux：apt-get install dirb）",
    "subdomains-5k": "装 seclists 才有：brew install seclists（Linux：apt-get install seclists）",
    "passwords-1k": "装 seclists 才有：brew install seclists（Linux：apt-get install seclists）",
    "rockyou": "Kali 自带；其它系统以 root 执行：gunzip /usr/share/wordlists/rockyou.txt.gz",
}


def _wordlist_dir():
    from pathlib import Path

    from libertas.foundation.config.paths import data_path

    folder = Path(data_path("Wordlists"))
    folder.mkdir(parents=True, exist_ok=True)
    return folder


def _to_wsl_path(win_path: str) -> str:
    """D:\\LibertasData\\AevumData\\Wordlists → /mnt/d/..."""
    text = str(win_path).replace("\\", "/")
    if len(text) > 1 and text[1] == ":":
        return "/mnt/" + text[0].lower() + text[2:]
    return text


def _wordlist_state() -> Dict[str, Dict[str, bool]]:
    """看哪些字典真的在盘上：WSL 后端进 WSL 看，其它后端直接看本机路径。"""
    sources = [item["src"] for item in _WORDLISTS]
    state: Dict[str, Dict[str, bool]] = {src: {"source": False} for src in sources}
    if _backend()["kind"] != "wsl":
        for src in sources:
            state[src]["source"] = os.path.isfile(src)
        return state
    script = "; ".join('test -f %s && echo "YES %s" || echo "NO %s"' % (src, src, src) for src in sources)
    try:
        done = subprocess.run(
            ["wsl", "-d", _WSL_DISTRO, "--", "/bin/sh", "-c", script],
            capture_output=True, timeout=_TIMEOUT_PROBE,
        )
    except Exception:
        return state
    text = (done.stdout or b"").decode("utf-8", "replace").replace("\r", "")
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("YES "):
            state.setdefault(line[4:], {})["source"] = True
    return state


@router.get("/toolinstaller/wordlists")
async def wordlists(request: Request):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    folder = _wordlist_dir()
    state = _wordlist_state()
    rows = []
    for item in _WORDLISTS:
        path = folder / item["file"]
        rows.append({
            "id": item["id"], "name": item["name"], "category": item["category"],
            "size": item["size"], "desc": item["desc"],
            "target_dir": str(path),
            "installed": path.is_file() and path.stat().st_size > 0,
            "source_ready": bool(state.get(item["src"], {}).get("source")),
            "source_path": item["src"],
        })
    if _backend()["kind"] == "wsl":
        scope = f"来源：WSL {_WSL_DISTRO} 本机字典，不联网下载"
    else:
        scope = "来源：本机 /usr/share 下的字典（装了 seclists / dirb 才有），不联网下载"
    return {"success": True, "wordlists": rows, "scope": scope}


@router.post("/toolinstaller/wordlists/{wordlist_id}/download")
async def wordlist_download(request: Request, wordlist_id: str):
    user = _current_user(request)
    if not user:
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    item = next((row for row in _WORDLISTS if row["id"] == wordlist_id), None)
    if item is None:
        return JSONResponse({"success": False, "error": "没有这个字典"}, status_code=404)
    if _backend()["kind"] != "wsl":
        # 本机后端：直接从源路径复制，源不在就如实说清装哪个包才有
        src = item["src"]
        href = _WORDLIST_HINT.get(item["id"], "")
        if not os.path.isfile(src):
            return JSONResponse(
                {"success": False,
                 "error": "本机没有这份字典：%s\n%s" % (src, href)},
                status_code=503,
            )
        target = _wordlist_dir() / item["file"]
        started = time.time()
        try:
            shutil.copyfile(src, target)
        except Exception as exc:
            return JSONResponse({"success": False, "error": "复制失败：%s" % exc}, status_code=502)
        size = target.stat().st_size if target.is_file() else 0
        if not size:
            return JSONResponse({"success": False, "error": "复制出来是空文件"}, status_code=502)
        record_store.append_record(
            source="工具安装", kind="wordlist", title="取字典：" + item["name"], status="ok",
            command="cp " + src, target=str(target), tags=["wordlist", item["category"]],
            raw=f"{size} bytes，耗时 {int((time.time() - started) * 1000)}ms",
        )
        return {"success": True, "path": str(target), "bytes": size}

    target = _wordlist_dir() / item["file"]
    wsl_target = _to_wsl_path(target)
    script = 'cp -f %s %s && echo COPIED' % (item["src"], wsl_target)
    started = time.time()
    try:
        done = subprocess.run(
            ["wsl", "-d", _WSL_DISTRO, "--", "/bin/sh", "-c", script],
            capture_output=True, timeout=180,
        )
    except subprocess.TimeoutExpired:
        return JSONResponse({"success": False, "error": "复制超时（字典可能很大）"}, status_code=504)

    ok = done.returncode == 0 and target.is_file() and target.stat().st_size > 0
    size = target.stat().st_size if target.is_file() else 0
    tail = ((done.stdout or b"") + (done.stderr or b"")).decode("utf-8", "replace").strip()
    if not ok:
        return JSONResponse({"success": False, "error": tail[-300:] or "复制失败（源文件可能不存在）"}, status_code=502)

    record_store.append_record(
        source="工具安装", kind="wordlist", title="取字典：" + item["name"], status="ok",
        command="cp " + item["src"], target=str(target), tags=["wordlist", item["category"]],
        raw=f"{size} bytes，耗时 {int((time.time() - started) * 1000)}ms",
    )
    return {"success": True, "path": str(target), "bytes": size}
