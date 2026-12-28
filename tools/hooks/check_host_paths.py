#!/usr/bin/env python3
"""拦下文档与配置里的本机盘符路径。

被 pre-commit 调用时会拿到暂存的文件名列表。发现"字母 + 冒号 + 反斜杠"形状的
路径就报错。两条白名单：第三方软件的固定安装位置、以及文档里故意写的反例。
"""
import re
import sys

PAT = re.compile(r"[A-Za-z]:\\")
ALLOW = ("Program Files", "不要把")

bad = 0
for path in sys.argv[1:]:
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            for i, line in enumerate(f, 1):
                if not PAT.search(line):
                    continue
                if any(a in line for a in ALLOW):
                    continue
                print(f"{path}:{i}: 本机盘符路径，改成占位符 -> {line.strip()[:90]}")
                bad += 1
    except OSError as e:
        print(f"{path}: 读不了 {e}")
        bad += 1

sys.exit(1 if bad else 0)
