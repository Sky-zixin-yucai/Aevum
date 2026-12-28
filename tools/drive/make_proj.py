# 用整批 hidden 求投影矩阵并落盘（AEPRJ 格式），供训练/推理侧直接读。
#
# 布局（小端）：
#   4B magic "AEPR" | u32 ver=1 | u32 hdim | u32 vdim
#   float32 W[vdim*hdim]  (行优先，W[d*hdim+u])
#   float32 b[vdim]
#   float32 hm[hdim]      中心化用的 hidden 均值
#   float32 ym[vdim]      中心化用的向量均值
#
# 用法：python probe_vec_fit.py 之外单独跑本脚本
#   python make_proj.py <hdmp> <taec> <out.aePR>

import struct
import sys

import numpy as np


def read_hdmp(path):
    raw = open(path, "rb").read()
    if raw[:4] != b"HDMP":
        raise SystemExit("不是 HDMP: %s" % path)
    ng, dim = struct.unpack("<II", raw[4:12])
    return np.frombuffer(raw[12:12 + ng * dim * 4], dtype=np.float32).reshape(ng, dim)


def read_taec(path):
    raw = open(path, "rb").read()
    if raw[:4] != b"TEAC":
        raise SystemExit("不是 TAEC: %s" % path)
    ver, count, dim, flags = struct.unpack("<IIII", raw[4:20])
    return np.frombuffer(raw[20:20 + count * dim * 4], dtype=np.float32).reshape(count, dim)


def main():
    if len(sys.argv) < 4:
        raise SystemExit("用法: make_proj.py <hdmp> <taec> <out>")
    hp, tp, op = sys.argv[1], sys.argv[2], sys.argv[3]
    H = read_hdmp(hp)
    V = read_taec(tp)
    n = min(len(H), len(V))
    H, V = H[:n], V[:n]

    hm = H.mean(0)
    ym = V.mean(0)
    Hc = H - hm
    Vc = V - ym
    A = Hc.T @ Hc
    A[np.diag_indices_from(A)] += 1.0
    W = np.linalg.solve(A, Hc.T @ Vc)          # hdim × vdim
    b = ym - hm @ W

    pred = Hc @ W
    cos = np.sum(pred * Vc, 1) / (
        np.linalg.norm(pred, axis=1) * np.linalg.norm(Vc, axis=1) + 1e-12
    )
    print("拟合 %d 组：hdim=%d vdim=%d  训练 cosine %.4f" % (n, H.shape[1], V.shape[1], cos.mean()))

    hd, vd = H.shape[1], V.shape[1]
    with open(op, "wb") as f:
        f.write(b"AEPR")
        f.write(struct.pack("<III", 1, hd, vd))
        f.write(W.T.astype("<f4").tobytes())   # vdim × hdim，行优先 W[d*hdim+u]
        f.write(b.astype("<f4").tobytes())
        f.write(hm.astype("<f4").tobytes())
        f.write(ym.astype("<f4").tobytes())
    print("写出 %s  %d 字节" % (op, 4 + 12 + hd * vd * 4 + vd * 4 * 3))


if __name__ == "__main__":
    main()
