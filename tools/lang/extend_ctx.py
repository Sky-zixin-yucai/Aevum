"""把 MCPK v5 权重按新宏重排：目前只做 BP_CTX（位置表）加宽。

用法：
  python extend_ctx.py <in.state> <out.state> [--new-ctx 128]

位置表从 CTX 行扩到 NEW_CTX 行，多出来的行按 CTX 循环填充——
这样新窗口的末尾 CTX 个位置用的仍是旧位置编码，输出逐位不变；
更早的历史只是复用同一份编码。
"""
import struct
import sys

EMB = 128
IN_ = 1024
OUT = 50257
CVN = 6
CVW = 1
L2W = 16
ATT = 262148          # 4 + 4*(4*AW)，AW = EMB*EMB，与 CTX 无关


def blocks(hid, ctx):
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


def seg_size(hid, ctx):
    return 8 + sum(n * b for _, n, b in blocks(hid, ctx))


def main():
    src, dst = sys.argv[1], sys.argv[2]
    new_ctx = 128
    hid = 3328
    for i, a in enumerate(sys.argv):
        if a == "--new-ctx":
            new_ctx = int(sys.argv[i + 1])

    raw = open(src, "rb").read()
    total, segno, seglen = struct.unpack_from("<III", raw, 0)[0], None, None
    total = struct.unpack_from("<I", raw, 8)[0]
    segno = struct.unpack_from("<I", raw, 32)[0]
    seglen = struct.unpack_from("<I", raw, 36)[0]
    body = raw[40:]
    old_ctx = 64
    want = seg_size(hid, old_ctx)
    if len(body) != want:
        print(f"段1 长度 {len(body)} 与旧宏期望 {want} 不符，停下", file=sys.stderr)
        return 2
    if seglen != want:
        print(f"段头长度 {seglen} 与期望 {want} 不符", file=sys.stderr)
        return 2

    off = 8
    out_body = bytearray(body[:8])   # 段内子头：magic + steps
    for name, n, b in blocks(hid, old_ctx):
        chunk = body[off:off + n * b]
        off += n * b
        if name == "bppos":
            row = EMB * b
            rows = [chunk[i * row:(i + 1) * row] for i in range(old_ctx)]
            for i in range(new_ctx):
                out_body += rows[i % old_ctx]
        else:
            out_body += chunk

    hdr = bytearray(raw[:40])
    new_len = seg_size(hid, new_ctx)
    struct.pack_into("<I", hdr, 8, new_len)
    struct.pack_into("<I", hdr, 12, 128)
    struct.pack_into("<I", hdr, 36, new_len)
    open(dst, "wb").write(bytes(hdr) + bytes(out_body))
    print(f"写出 {dst}  {len(hdr) + len(out_body):,} B  (段1 {new_len:,}，ctx {old_ctx}->{new_ctx})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
