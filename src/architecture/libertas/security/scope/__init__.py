"""瞄准镜的接管层：指纹核查 + 信息流源接口。

为什么单独一个包：瞄准镜本身（api/tools/aim）是"只读地看一眼这个目标"，
它不该知道漏洞库长什么样；知识库也不该知道目标长什么样。
两边都不改，中间放这一层，把"这台机器是什么"和"这个东西有什么已知问题"
对上一次，产出排序层要的那一行。

边界（跟前面几层一致）：
- 不发任何探测，不读目标；输入只有 aim 已经拿到的证据 + 知识库本地记录。
- 认不出就不说，版本对不上就写 0.5 并说明为什么，不猜区间。
- 命中与否是确定性匹配的结果，可塑层只负责排先后。
"""

from __future__ import annotations

from . import corpus, feed, fingerprint, kb, rank, verify
from .verify import annotate_aim, exposure_from_aim, verify_aim, verify_one

__all__ = [
    "annotate_aim",
    "corpus",
    "exposure_from_aim",
    "feed",
    "fingerprint",
    "kb",
    "rank",
    "verify",
    "verify_aim",
    "verify_one",
]
