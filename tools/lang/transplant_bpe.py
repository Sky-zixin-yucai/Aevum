"""把 12M 学到的嵌入表与输出偏置搬进 54M 的新权重。

词汇表相同（50257），所以 bpe（OUT × EMB）与 bpb2（OUT）是逐格同构的，
可以直接整块拷；hidden 那些表尺寸变了，不拷。
"""
import struct
import sys

EMB = 128
IN_ = 1024
OUT = 50257
CVN = 6
CVW = 1
L2W = 16
ATT = 262148


def layout(hid, ctx):
    return [
        ("bpe",   OUT * EMB, 4),
        ("bpw1",  hid * IN_, 4),
        ("bpcfw", hid * IN_, 4),
        ("bpcvk", hid * CVN * CVW * EMB, 4),
        ("bpcn",  hid * CVN, 4),
        ("bpcs",  hid, 4),
        ("bpw2",  hid * L2W, 4),
        ("bpb1",  hid, 4),
        ("bpwp",  hid * EMB, 4),
        ("bpb2",  OUT, 4),
        ("bpme",  OUT * EMB, 1),
        ("bpm1",  hid * IN_, 1),
        ("bpm2",  hid * EMB, 1),
        ("bppos", ctx * EMB, 4),
        ("att",   ATT, 1),
    ]


def offsets(hid, ctx):
    off = {}
    p = 8
    for name, n, b in layout(hid, ctx):
        off[name] = (p, n * b)
        p += n * b
    return off, p


def main():
    src, dst = sys.argv[1], sys.argv[2]
    s_raw = open(src, "rb").read()
    d_raw = bytearray(open(dst, "rb").read())
    s_off, s_end = offsets(3328, 128)
    d_off, d_end = offsets(14336, 128)
    if len(s_raw) - 40 != s_end:
        print(f"源段长 {len(s_raw) - 40} 与期望 {s_end} 不符", file=sys.stderr)
        return 2
    if len(d_raw) - 40 != d_end:
        print(f"目标段长 {len(d_raw) - 40} 与期望 {d_end} 不符", file=sys.stderr)
        return 2

    for name in ("bpe", "bpb2"):
        (so, sn) = s_off[name]
        (do, dn) = d_off[name]
        if sn != dn:
            print(f"{name} 尺寸不一致 {sn} vs {dn}", file=sys.stderr)
            return 2
        d_raw[40 + do:40 + do + dn] = s_raw[40 + so:40 + so + sn]
        print(f"拷入 {name}: {sn:,} 字节")

    open(dst, "wb").write(bytes(d_raw))
    print(f"写回 {dst}，{len(d_raw):,} B，steps 未动")
    return 0


if __name__ == "__main__":
    sys.exit(main())
