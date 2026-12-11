"""把训练过的窄模型权重搬进更宽的骨架。

能搬的两处：词表一致时 bpe（OUT×EMB）与 bpb2（OUT）逐格同构，整块拷；
bppos 位置表按行循环铺满新的上下文长度（i % 旧 ctx），旧行原样落在前部。

hidden 那些表不搬：bpw2 的取址里嵌着 BP_HID 本身，H 一变配对关系全改，
搬过去也是错位的噪声，留给新骨架自己初始化。

用法: grow_state.py <src.state> <dst.state> <src_hid> <src_ctx> <dst_hid> <dst_ctx>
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
    if len(sys.argv) != 7:
        print(__doc__, file=sys.stderr)
        return 2
    src, dst = sys.argv[1], sys.argv[2]
    s_hid, s_ctx, d_hid, d_ctx = (int(x) for x in sys.argv[3:7])

    s_raw = open(src, "rb").read()
    d_raw = bytearray(open(dst, "rb").read())
    s_off, s_end = offsets(s_hid, s_ctx)
    d_off, d_end = offsets(d_hid, d_ctx)

    if len(s_raw) - 40 != s_end:
        print(f"源段长 {len(s_raw) - 40:,} 与期望 {s_end:,} 不符", file=sys.stderr)
        return 2
    if len(d_raw) - 40 != d_end:
        print(f"目标段长 {len(d_raw) - 40:,} 与期望 {d_end:,} 不符", file=sys.stderr)
        return 2

    for name in ("bpe", "bpb2"):
        so, sn = s_off[name]
        do, dn = d_off[name]
        if sn != dn:
            print(f"{name} 尺寸不一致 {sn:,} vs {dn:,}", file=sys.stderr)
            return 2
        d_raw[40 + do:40 + do + dn] = s_raw[40 + so:40 + so + sn]
        print(f"拷入 {name}: {sn:,} 字节")

    # 位置表：每行 EMB 个 int32。旧 ctx 行原样放前部，其余行按 i % 旧 ctx 循环。
    so, sn = s_off["bppos"]
    do, dn = d_off["bppos"]
    row = EMB * 4
    for i in range(d_ctx):
        r = (i % s_ctx) * row
        d_raw[40 + do + i * row:40 + do + i * row + row] = s_raw[40 + so + r:40 + so + r + row]
    print(f"位置表 {s_ctx} → {d_ctx} 行，{sn:,} → {dn:,} 字节")

    open(dst, "wb").write(bytes(d_raw))
    h = struct.unpack("<I", d_raw[16:20])[0]
    print(f"写回 {dst}，{len(d_raw):,} B，steps {h:,} 未动")
    return 0


if __name__ == "__main__":
    sys.exit(main())
