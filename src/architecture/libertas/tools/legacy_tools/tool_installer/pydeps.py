"""按需 Python 依赖：不进包，也不进 venv，落在 <pack-data>/pydeps。

为什么单独放一层目录，而不是直接 `pip install` 进应用自己的 venv：

1. 分发包要保持干净。impacket 这类安全工具的 wheel 里带 70 个
   `.data/scripts/*`（GetNPUsers.py、secretsdump.py…），一旦摊进
   `Scripts` 目录，杀毒软件会当场把文件锁住，pip 读回来改 shebang 时拿到
   `OSError: [Errno 22] Invalid argument`，安装必然失败；就算装成功，
   整份应用也会被拖进可疑名单。
2. 用完要能真的卸干净。`--target` 装进来的东西全在一个目录里，
   删目录就是卸载，不污染 venv、不留残留。
3. 装不装是用户自己的事。包本身永远不带这些东西。

这里只用三个动作：`directory()` 报位置，`ensure_on_path()` 挂进 sys.path，
`status()` 用一个子进程真去 import 一次——只有真的 import 得动才算装上了。
"""
from __future__ import annotations

import importlib
import shutil
import subprocess
import sys
from pathlib import Path
from typing import Dict

_SUBDIR = "pydeps"


def directory() -> Path:
    """返回 <pack-data>/pydeps（不保证存在）。"""
    from libertas.workspace import pack

    return pack.data_dir() / _SUBDIR


def ensure_on_path() -> str:
    """把 pydeps 挂到 sys.path 前面，返回该路径（不存在也返回）。

    应用启动时并没有这些包，所以调用点要能接受「路径不存在」。
    """
    path = directory()
    text = str(path)
    if text not in sys.path:
        sys.path.insert(0, text)
    importlib.invalidate_caches()
    return text


def _run(code: str) -> subprocess.CompletedProcess:
    return subprocess.run([sys.executable, "-I", "-S", "-c", code],
                          capture_output=True, timeout=120)


def _dist_version(target: Path, module: str) -> str:
    """从 pydeps 里的 dist-info 目录名取版本，取不到就留空。"""
    for pattern in (module.replace("_", "-") + "-*.dist-info", module + "-*.dist-info"):
        for item in target.glob(pattern):
            rest = item.name[: -len(".dist-info")]
            if "-" in rest:
                return rest.rsplit("-", 1)[1]
    return ""


def status(module: str) -> Dict[str, object]:
    """真去 import 一次，报「装没装上、版本多少、装不上为什么」。

    关键是**只看 pydeps**：子进程带 `-I -S`，site-packages 不参与，
    所以开发机 venv 里恰好装着 impacket 也不会被误报成「已装」。
    另外子进程跑，免得把半残的模块留在服务进程里。
    """
    target = directory()
    if not target.exists():
        return {"installed": False, "version": "", "error": "", "path": str(target)}
    code = (
        "import sys\n"
        "sys.path.insert(0, %r)\n"
        "import importlib\n"
        "importlib.import_module(%r)\n"
        "print('OK')\n" % (str(target), module)
    )
    try:
        done = subprocess.run([sys.executable, "-I", "-S", "-c", code],
                              capture_output=True, timeout=120)
    except Exception as exc:  # pragma: no cover - 只是把原因带出去
        return {"installed": False, "version": "", "error": "检测异常: %s" % exc, "path": str(target)}
    if done.returncode == 0:
        return {"installed": True, "version": _dist_version(target, module), "error": "", "path": str(target)}
    tail = ((done.stdout or b"") + (done.stderr or b"")).decode("utf-8", "replace").strip()
    last = tail.splitlines()[-1] if tail else ""
    # 「就是没装」不算异常，别在界面上一行红字吓人；真出问题（被锁、权限）才报。
    if last.startswith(("ModuleNotFoundError", "ImportError")) or "No module named" in last:
        last = ""
    return {"installed": False, "version": "", "error": last, "path": str(target)}


def install(spec: str) -> Dict[str, object]:
    """`pip install --target <pydeps> <spec>`，原样把 pip 的输出尾行带回去。

    失败时把这次新落下的东西清掉——pydeps 里得一直是「装好了的」或者
    「什么都没有」，不留半成品（半成品会让下次检测看着像装过）。
    只删这次新增的条目，之前装成功的按需依赖不动。
    """
    target = directory()
    target.mkdir(parents=True, exist_ok=True)
    before = {item.name for item in target.iterdir()}
    try:
        done = subprocess.run(
            [sys.executable, "-m", "pip", "install", "--target", str(target),
             "--no-warn-script-location", spec],
            capture_output=True, timeout=900,
        )
    except subprocess.TimeoutExpired:
        return {"ok": False, "output": "安装超时（>900s），可能仍在后台下载", "cleaned": []}
    except Exception as exc:  # pragma: no cover
        return {"ok": False, "output": "安装异常: %s" % exc, "cleaned": []}
    text = ((done.stdout or b"") + (done.stderr or b"")).decode("utf-8", "replace")
    tail = "\n".join([line for line in text.strip().splitlines() if line.strip()][-6:])
    ok = done.returncode == 0
    cleaned = []
    if not ok:
        for item in target.iterdir():
            if item.name in before:
                continue
            try:
                if item.is_dir():
                    shutil.rmtree(item, ignore_errors=True)
                else:
                    item.unlink(missing_ok=True)
                cleaned.append(item.name)
            except Exception:
                pass
        # pip 是先在临时目录铺好、最后才落到 --target 的，失败时 target 常是空的；
        # 空目录留着会让下次检测多跑一次子进程，顺手收掉。
        try:
            if target.exists() and not any(target.iterdir()):
                target.rmdir()
        except Exception:
            pass
    ensure_on_path()
    return {"ok": ok, "output": tail, "cleaned": cleaned}


def uninstall_all() -> Dict[str, object]:
    """pydeps 只放按需依赖，清空它就是全部卸载。"""
    target = directory()
    if not target.exists():
        return {"ok": True, "output": "没有装任何按需依赖"}
    try:
        shutil.rmtree(target)
    except Exception as exc:  # pragma: no cover
        return {"ok": False, "output": "删除失败: %s" % exc}
    return {"ok": True, "output": "已清空 %s" % target}


def looks_blocked(text: str) -> bool:
    """识别「不是我们写错、是本机安全软件不让落地」的失败。"""
    lowered = (text or "").lower()
    return ("病毒" in (text or "")) or ("invalid argument" in lowered) or \
           ("virus" in lowered) or ("errno 22" in lowered) or ("操作系统的策略" in (text or ""))
