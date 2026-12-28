"""把 HF 的 GPT-2 safetensors 转成 Aevum 容器（BPRT）。

布局（BP_CHEAD=96：20 个 u32 加 16 字节谱系名）：
  0..96      头
  96..108    BP_MAGIC6(4) + step(8)
  108..      权重段 wte | 12层(ln1w ln1b wqkv bqkv bo wo ln2w ln2b wf1 bf1 wf2 bf2)
             | lnfw lnfb | wpe
  末尾 4      crc32

层内次序与 lang_dev.h 的 bp_dev_tf_lbind 一致。GPT-2 的 Conv1D 权重是
[in, out]，正好等于容器的 [kw, ow]，不需要转置。
"""
import struct, zlib, os, sys
from safetensors import safe_open

SRC = r"D:\Aevum\models\gpt2\model.safetensors"
DST = r"D:\Aevum\models\gpt2\aevum-gpt2.state"

D, FF, L, H, V, CTX = 768, 3072, 12, 12, 50257, 64
LFLT = 4 * D * D + 2 * D * FF + 9 * D + FF
WBYTES = 8 + (V * D + L * LFLT + D * 2 + CTX * D) * 4
MAGIC7, MAGIC6, CVER = 0x42505254, 0x42505253, 1


def main():
    if not os.path.exists(SRC):
        print("no src:", SRC)
        return 1

    f = safe_open(SRC, framework="numpy")
    crc = 0
    n = 0

    with open(DST, "wb") as out:
        out.write(b"\0" * 96)
        head2 = struct.pack("<II", MAGIC6, 0)
        out.write(head2)
        crc = zlib.crc32(head2, crc)
        n += len(head2)

        def put(t):
            nonlocal crc, n
            b = t.astype("<f4").tobytes()
            out.write(b)
            crc = zlib.crc32(b, crc)
            n += len(b)

        put(f.get_tensor("wte.weight"))
        for i in range(L):
            p = "h.%d." % i
            put(f.get_tensor(p + "ln_1.weight"))
            put(f.get_tensor(p + "ln_1.bias"))
            put(f.get_tensor(p + "attn.c_attn.weight"))
            put(f.get_tensor(p + "attn.c_attn.bias"))
            put(f.get_tensor(p + "attn.c_proj.bias"))
            put(f.get_tensor(p + "attn.c_proj.weight"))
            put(f.get_tensor(p + "ln_2.weight"))
            put(f.get_tensor(p + "ln_2.bias"))
            put(f.get_tensor(p + "mlp.c_fc.weight"))
            put(f.get_tensor(p + "mlp.c_fc.bias"))
            put(f.get_tensor(p + "mlp.c_proj.weight"))
            put(f.get_tensor(p + "mlp.c_proj.bias"))
        put(f.get_tensor("ln_f.weight"))
        put(f.get_tensor("ln_f.bias"))
        put(f.get_tensor("wpe.weight")[:CTX])

        c = crc & 0xFFFFFFFF
        out.write(struct.pack("<I", c))
        total = out.tell()

        h = [0] * 20
        h[0] = MAGIC7
        h[1] = CVER
        h[2] = total
        h[3] = c
        h[4] = 0
        h[5] = 0
        h[6] = V
        h[7] = D
        h[8] = 1024
        h[9] = L
        h[10] = H
        h[11] = CTX
        h[12] = FF
        h[15] = WBYTES
        h[19] = 1
        out.seek(0)
        out.write(struct.pack("<20I", *h))
        out.write(b"aevum-gpt2".ljust(16, b"\0"))

    print("weights bytes:", n, "expect", WBYTES)
    print("file size    :", os.path.getsize(DST), "expect", 96 + WBYTES + 4)
    print("crc          : 0x%08X" % c)
    return 0


sys.exit(main())
