"""把内核侧对话器接进来。

这个库不复制推理实现——推理在仓库的 `src/kernel/common/skill/lang/chat_talk.py`
里，那份文件负责拉起 `std_chat` 子进程、走它的 stdin/stdout 协议。这里只做两件事：
找到它、按模块名加载一次。
"""

from __future__ import annotations

import importlib.util
import sys
from pathlib import Path

_MODULE = None
_CORE = None


def find_core(start: Path | None = None) -> Path:
    """向上找 src/kernel/common/skill/lang，返回目录。"""
    here = (start or Path(__file__)).resolve()
    if here.is_file():
        here = here.parent
    for d in [here, *here.parents]:
        cand = d / "src" / "kernel" / "common" / "skill" / "lang"
        if (cand / "chat_talk.py").is_file():
            return cand
    raise RuntimeError(
        "找不到内核侧的 chat_talk.py。这个库要在 Aevum 仓库树里用"
        "（services/llm/aevum_llm/ 是它的家），或者把仓库根的 src/ 一起带上。"
    )


def load():
    """返回 chat_talk 模块（只加载一次）。"""
    global _MODULE, _CORE
    if _MODULE is not None:
        return _MODULE

    core = find_core()
    _CORE = core
    path = core / "chat_talk.py"

    spec = importlib.util.spec_from_file_location("aevum_llm._kernel_chat_talk", path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"加载不了内核对话器：{path}")

    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    # chat_talk 可能 import 同目录的模块，先把它自己的目录放进搜索路径。
    if str(core) not in sys.path:
        sys.path.insert(0, str(core))
    spec.loader.exec_module(mod)
    _MODULE = mod
    return mod


def core_dir() -> Path:
    return _CORE or find_core()
