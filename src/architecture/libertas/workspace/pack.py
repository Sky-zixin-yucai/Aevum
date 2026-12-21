"""包（pack）——应用目录本身就是那份源码，不再另存一份 ZIP 副本。

一个包 = 一个目录，目录里有 ``pack.json``、源码、``wheelhouse/``（依赖轮子）、
``data/``（这个包自己的运行数据）。被编辑的是它，被运行的是它，被快照的也是它；
上游仓库只提供血缘——"从哪来、差在哪"。

所以这里的三个判断都很窄：

1. **包根** = 含 ``pack.json`` 的那个目录；没有 manifest 时退回仓库根。
2. **包内** = resolve 之后仍在包根之下。代码编辑器只许改包内的文件。
3. **包的数据** = ``<包根>/data``，与开发实例用的 D:\\LibertasData 互不相干。

没做的、别假装有的：这里不算签名，也不校验别人给的包有没有被改过；
manifest 里的 sha256 只回答"这份文件和记录里那份是不是同一个"。
"""

from __future__ import annotations

import hashlib
import json
import os
import time
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional

PACK_FILE = "pack.json"
# 不用 "data"：仓库根已经有一个放训练文本的 data/ 了，同名会让"包的运行数据"
# 和"仓库里的素材"撞在一起。叫 pack-data，一眼能看出是这个包自己长的东西。
DATA_DIR = "pack-data"

# 不写进 manifest 的：版本库自身、包自己的运行数据、提交草稿、构建产物、缓存
_SKIP_DIRS = {".git", ".excluded", "node_modules", "__pycache__", ".venv", "dist", "pack-data", ".idea", ".vscode"}
_SKIP_SUFFIX = (".pyc", ".pyo", ".mrtmp")

_root_cache: Optional[Path] = None
_load_cache: Dict[str, Any] = {}


def root() -> Path:
    """包根：向上找到第一个含 pack.json 的目录；找不到就用仓库根。"""
    global _root_cache
    if _root_cache is not None:
        return _root_cache
    here = Path(__file__).resolve()
    for parent in here.parents:
        if (parent / PACK_FILE).is_file():
            _root_cache = parent
            return parent
    # 本文件在 src/architecture/libertas/workspace/pack.py → 上溯 4 层到仓库根
    _root_cache = here.parents[4]
    return _root_cache


def exists() -> bool:
    return (root() / PACK_FILE).is_file()


def load() -> Dict[str, Any]:
    """读 pack.json；没有就返回一个空壳（不抛异常，调用方自己判断 exists()）。

    按 mtime 缓存：记录每条都要带包指纹，不该每条都读一次盘；换包时 mtime 会变。
    """
    path = root() / PACK_FILE
    try:
        stamp = path.stat().st_mtime
    except OSError:
        return {}
    if _load_cache.get("stamp") == stamp:
        return _load_cache.get("data") or {}
    try:
        with open(path, "r", encoding="utf-8") as handle:
            data = json.load(handle)
        data = data if isinstance(data, dict) else {}
    except Exception:
        return {}
    _load_cache["stamp"] = stamp
    _load_cache["data"] = data
    return data


def pack_id() -> str:
    return str(load().get("id") or "")


def data_dir() -> Path:
    """这个包的数据目录。

    由 pack.json 的 ``data`` 段决定，默认在包内 ``pack-data/``：

    - ``{"mode": "inner"}`` 或不写 → ``<包根>/pack-data``（分发出去的包就这样：一个包一个世界）
    - ``{"mode": "external", "dir": "D:\\\\LibertasData"}`` → 显式指定的外部目录
      （本机开发这份用这个，数据继续留在 D:\\LibertasData，不搬进仓库）

    为什么不让系统环境变量说了算：子进程继承的是父进程启动那一刻的环境块，
    改注册表只对"以后新起的进程"有效，中间那层旧值会神不知鬼不觉地把数据又劈回旧路径
    （本机就踩过一次：服务继承到旧的 AevumData，重新长出一整套空目录）。
    包自己声明数据放哪，比机器上某个变量可靠。
    """
    declaration = load().get("data") or {}
    if isinstance(declaration, dict) and declaration.get("mode") == "external":
        folder = Path(str(declaration.get("dir") or "")).expanduser()
        if str(folder):
            folder.mkdir(parents=True, exist_ok=True)
            return folder
    folder = root() / DATA_DIR
    folder.mkdir(parents=True, exist_ok=True)
    return folder


def is_inside(target: Path) -> bool:
    """target 是否落在包根之下（含包根本身）。"""
    try:
        resolved = Path(target).resolve()
        base = root().resolve()
    except OSError:
        return False
    return resolved == base or base in resolved.parents


def inside(raw: str) -> Optional[Path]:
    """把用户给的路径解析成包内绝对路径；越界返回 None。"""
    try:
        target = Path(raw).expanduser().resolve()
    except OSError:
        return None
    return target if is_inside(target) else None


def relative(target: Path) -> str:
    try:
        return Path(target).resolve().relative_to(root().resolve()).as_posix()
    except Exception:
        return str(target)


def _sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def iter_files(base: Optional[Path] = None) -> Iterable[Path]:
    base = base or root()
    for folder, dirnames, filenames in os.walk(base):
        dirnames[:] = sorted(d for d in dirnames if d not in _SKIP_DIRS)
        for name in sorted(filenames):
            if name.endswith(_SKIP_SUFFIX):
                continue
            yield Path(folder) / name


def manifest(license_hint: str = "", with_hash: bool = True) -> Dict[str, Any]:
    """现算一份 manifest：包根、文件清单（相对路径 + 大小 + sha256）。"""
    base = root()
    files: List[Dict[str, Any]] = []
    for path in iter_files(base):
        entry: Dict[str, Any] = {"path": relative(path)}
        try:
            entry["size"] = path.stat().st_size
        except OSError:
            continue
        if with_hash:
            try:
                entry["sha256"] = _sha256(path)
            except OSError:
                continue
        if license_hint:
            entry["license"] = license_hint
        files.append(entry)
    files.sort(key=lambda item: item["path"])
    return {
        "id": pack_id(),
        "files": files,
        "count": len(files),
        "bytes": sum(int(item.get("size") or 0) for item in files),
        "root": str(base),
    }


def write(version: str = "", source_commit: str = "", license_hint: str = "",
          note: str = "") -> Dict[str, Any]:
    """生成/更新 pack.json。会覆盖同名文件——只该由构建或显式动作调用。"""
    base = root()
    current = load()
    payload = dict(current)
    payload.update({
        "id": current.get("id") or f"aevm-{version or time.strftime('%Y%m%d%H%M')}",
        "version": version or current.get("version") or "0.0.0-dev",
        "source_commit": source_commit or current.get("source_commit") or "",
        "generated": time.strftime("%Y-%m-%d %H:%M:%S"),
        "note": note or current.get("note") or "",
        "files": manifest(license_hint=license_hint).get("files", []),
    })
    path = base / PACK_FILE
    temp = path.with_name(path.name + ".mrtmp")
    with open(temp, "w", encoding="utf-8") as handle:
        json.dump(payload, handle, ensure_ascii=False, indent=2)
        handle.flush()
        os.fsync(handle.fileno())
    os.replace(temp, path)
    return payload
