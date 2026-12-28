#!/usr/bin/env python3
"""流水线文件与 shell 脚本必须是 LF。

GitHub / AtomGit 的 runner 读到 CRLF 的 workflow 会直接解析失败，
而 Windows 上编辑一次就可能被编辑器改成 CRLF。
"""
import sys

bad = 0
for path in sys.argv[1:]:
    try:
        with open(path, "rb") as f:
            for i, line in enumerate(f, 1):
                if line.endswith(b"\r\n"):
                    print(f"{path}:{i}: 是 CRLF，改成 LF")
                    bad += 1
                    break
    except OSError as e:
        print(f"{path}: 读不了 {e}")
        bad += 1

sys.exit(1 if bad else 0)
