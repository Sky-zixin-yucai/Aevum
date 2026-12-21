"""命令落地：本机 Windows 二进制优先，本机没有就走 kali-linux WSL。

模板是 POSIX 写法（`-c`、`-tulnp`），Windows 上能对上的那几个（nmap/curl）参数恰好同形；
对不上的（ping/netstat）由 flags.py 的平台 token 分叉，不在这里补。
"""

from __future__ import annotations

import os
import shutil
import subprocess
from typing import Optional, Tuple

# 与 tools/binary_executor/constants.py 的 WSL_DISTRO 保持同一个发行版
WSL_DISTRO = "kali-linux"


def first_token(command: str) -> str:
    parts = (command or "").strip().split()
    return parts[0].strip('"') if parts else ""


def which_local(binary: str) -> Optional[str]:
    if not binary:
        return None
    return shutil.which(binary)


def wsl_has(binary: str) -> bool:
    """WSL 里有没有这个工具。直接复用 binary_executor.wsl（它自己带缓存）。"""
    if not binary or os.name != "nt":
        return False
    try:
        from libertas.tools.binary_executor.wsl import check_wsl_tool

        return bool(check_wsl_tool(binary))
    except Exception:
        return False


def resolve_via(command: str) -> Tuple[str, str]:
    """返回（走法, 二进制名）。走法：local / wsl:kali-linux / 空字符串（两边都没有）。"""
    binary = first_token(command)
    if not binary:
        return "", ""
    if which_local(binary):
        return "local", binary
    if wsl_has(binary):
        return f"wsl:{WSL_DISTRO}", binary
    return "", binary


def argv_for(command: str) -> Tuple[Optional[list], str]:
    """给 subprocess 用的参数表。返回 (argv, via)；argv 为 None 表示照旧走本机 shell。"""
    via, _binary = resolve_via(command)
    if via.startswith("wsl:"):
        distro = via.split(":", 1)[1]
        # 用 `-- /bin/sh -c` 而不是 `bash -lc`：模板里确实需要 shell（引号、`-oX -`、
        # 通配），但 `-l` 要读登录 profile，实测一条 dig 从 2026 ms 掉到 90 ms。
        # PATH 照旧能找到 /usr/sbin/traceroute、/usr/local/bin/subfinder。
        return ["wsl", "-d", distro, "--", "/bin/sh", "-c", command], via
    return None, via
