"""可选内容包：能力在包里，内容在用户手里。

包里不放「武器原著」——指纹表、payload 模板、字典这类**内容**，一份都不带。
带的是格式、来源要求、校验方式；内容由用户自己在窗口里导入，落在

    <pack-data>/content/<名字>.json

每份内容旁边可以放一份 `<名字>.manifest.json`，写清来源、许可、sha256：

    {"name": "waf-fingerprints", "source": "https://...", "license": "CC-BY-4.0",
     "sha256": "…", "imported_at": "…", "count": 12}

这样三件事同时成立：
1. 分发包里没有被杀软当成 hacktool 的原文；
2. 谁要用，自己导入，用不着我们替他背；
3. 内容能溯源、能校验，不是「某处神秘下载」。

包里既没有这份内容时，`load()` 返回 None——调用方要按「不知道」处理，
不能当成「没有」。
"""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
from typing import Any, Dict, Optional

_DIRNAME = "content"


def directory() -> Path:
    """返回 <pack-data>/content（不保证存在）。"""
    from libertas.workspace import pack

    return pack.data_dir() / _DIRNAME


def path_of(name: str) -> Path:
    return directory() / ("%s.json" % name)


def load(name: str) -> Optional[Any]:
    """读一份内容；没有或读坏了都返回 None（不是空列表，别混淆）。"""
    target = path_of(name)
    if not target.exists():
        return None
    try:
        return json.loads(target.read_text(encoding="utf-8"))
    except Exception:
        return None


def sha256_of(name: str) -> str:
    target = path_of(name)
    if not target.exists():
        return ""
    digest = hashlib.sha256()
    try:
        with target.open("rb") as handle:
            for chunk in iter(lambda: handle.read(65536), b""):
                digest.update(chunk)
    except Exception:
        return ""
    return digest.hexdigest()


def manifest_of(name: str) -> Dict[str, Any]:
    side = directory() / ("%s.manifest.json" % name)
    if not side.exists():
        return {}
    try:
        return json.loads(side.read_text(encoding="utf-8"))
    except Exception:
        return {}


def listing() -> list:
    """列出手上有哪些内容（名字、字节数、sha256、是否带来源说明）。"""
    base = directory()
    if not base.exists():
        return []
    rows = []
    for item in sorted(base.glob("*.json")):
        if item.name.endswith(".manifest.json"):
            continue
        name = item.name[: -len(".json")]
        rows.append({
            "name": name,
            "bytes": item.stat().st_size,
            "sha256": sha256_of(name),
            "manifest": manifest_of(name),
        })
    return rows
