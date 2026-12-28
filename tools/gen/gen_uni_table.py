"""生成 bpe_uni.h：Unicode 类别区间表（字母 / 数字 / 空白）。

GPT-2 的预分割正则要区分 \\p{L}、\\p{N}、\\s。C 里没有现成实现，
就按 unicodedata 把这三类压成区间表，二分查。

用法：python tools/gen/gen_uni_table.py > src/kernel/common/memoria/bpe_uni.h
"""
import sys
import unicodedata


def ranges(pred):
    out = []
    start = None
    for cp in range(0x110000):
        hit = pred(cp)
        if hit and start is None:
            start = cp
        elif not hit and start is not None:
            out.append((start, cp - 1))
            start = None
    if start is not None:
        out.append((start, 0x10FFFF))
    return out


def cat(cp):
    return unicodedata.category(chr(cp))


L = ranges(lambda c: cat(c)[0] == "L")
N = ranges(lambda c: cat(c)[0] == "N")
S = ranges(lambda c: cat(c) == "Zs" or c in (0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x85)
           or cat(c) in ("Zl", "Zp"))


def emit(name, tab):
    w = sys.stdout.write
    w(f"static const unsigned int {name}[][2] = {{\n")
    for i, (a, b) in enumerate(tab):
        w("    {0x%X, 0x%X}," % (a, b))
        w("\n" if i % 4 == 3 else " ")
    if len(tab) % 4:
        w("\n")
    w("};\n")
    w(f"#define {name.upper()}_N {len(tab)}\n\n")


w = sys.stdout.write
w("/* 由 tools/gen/gen_uni_table.py 生成，不要手改。 */\n")
w("/* Unicode %s，字母 %d 段、数字 %d 段、空白 %d 段。 */\n"
  % (unicodedata.unidata_version, len(L), len(N), len(S)))
w("#ifndef BPE_UNI_H\n#define BPE_UNI_H\n\n")
emit("BP_UNI_L", L)
emit("BP_UNI_N", N)
emit("BP_UNI_S", S)
w("#endif\n")
