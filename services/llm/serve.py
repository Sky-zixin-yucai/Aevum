"""兼容入口。

以前的 `python services/llm/serve.py --state ...` 仍然可用：这里只把包目录放进
搜索路径，然后转发到 `aevum_llm.__main__`。新代码请直接 `import aevum_llm`。
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from aevum_llm.__main__ import main  # noqa: E402

if __name__ == "__main__":
    sys.exit(main())
