/*
 * 训练单元的 GPU 落点。
 *
 * 这里没有数学：pp_put/pp_run/pp_grad 直接从 bp.c 里编进来，主机上按
 * NT=1 跑是原来的串行，设备上按 blockDim 跑是每块一份的并行。
 * 概括起来只有三件事：把 .act 灌进显存、给每块分一份状态、把结果收回来。
 *
 *   train check <model.act> <corpus.u16> [off] [n]   对拍窗口损失
 *   train bench <model.act> <corpus.u16> [off] [n]   量吞吐
 */
/*
 * 系统头与 CUDA 头统一走 prelude.h；数学仍是同一个 bp.c，不复制。
 */
#include "prelude.h"
#include "flow.h"

#define BP_DEVICE 1
#include "../../src/kernel/common/skill/bp.c"
#include "../../src/kernel/common/memoria/mem_learn.h"


/* 把批版算好的某窗状态搬进本块的常驻那份，交给 pp_grad/pp_back 用。 */
static __device__ void st_move(struct bp_dev_st *d, const struct bp_dev_st *s)
{
    int *dp = (int *)d;
    const int *sp = (const int *)s;
    size_t cnt = sizeof(struct bp_dev_st) / sizeof(int);
    size_t i;

    for (i = threadIdx.x; i < cnt; i += blockDim.x)
        dp[i] = sp[i];
    __syncthreads();
}

/*
 * 一块一次吃 BP_TILE 个窗：批前向（权重驻留）→ 逐窗梯度与反向，账记在块内。
 * 全部样本跑完后，块尾把账本各自求一个和，原子加进 chk——用来和 CPU 对拍。
 * fwd_only 为真时只跑前向，那是量吞吐的路径。
 */
__global__ void __launch_bounds__(256, 4)
k_run(const unsigned short *ctxs, const unsigned int *tgts,
      int n, int *loss, mem_i64 *chk, int fwd_only, double *lps)
{
    int s;

    for (s = (int)blockIdx.x * BP_TILE; s < n; s += (int)gridDim.x * BP_TILE) {
        int nt = (n - s) < BP_TILE ? (n - s) : BP_TILE;
        int t;

        /* 一块 BP_TILE 窗共读一遍权重，搬运摊薄 BP_TILE 倍。 */
        pp_run_batch(ctxs + (size_t)s * BP_CTX, nt);
        if (fwd_only == 1)
            continue;
        if (nt == BP_TILE) {
            pp_grad_batch<BP_TILE>(tgts + s, loss != NULL ? loss + s : NULL,
                                   NULL, lps != NULL ? lps + s : NULL, 0);
            if (fwd_only != 2) {
                if (g_spk > 0)
                    pp_back_sp<BP_TILE>(0, tgts + s);
                else
                    pp_back_batch<BP_TILE>(0);
            }
        } else {
            for (t = 0; t < nt; t++) {
                pp_grad_batch<1>(tgts + s + t,
                                 loss != NULL ? loss + s + t : NULL, NULL,
                                 lps != NULL ? lps + s + t : NULL, t);
                if (fwd_only != 2) {
                    if (g_spk > 0)
                        pp_back_sp<1>(t, tgts + s + t);
                    else
                        pp_back_batch<1>(t);
                }
            }
        }
    }
    if (chk != NULL && threadIdx.x == 0u) {
        mem_i64 v[11];
        unsigned int i;
        int q;

        for (q = 0; q < 11; q++)
            v[q] = 0;
        for (i = 0; i < (unsigned int)(BP_OUT * BP_EMB); i++)
            v[0] += pbpge[i];
        for (i = 0; i < (unsigned int)(BP_HID * BP_IN); i++)
            v[1] += pbpg1[i];
        for (i = 0; i < (unsigned int)(BP_HID * BP_EMB); i++)
            v[2] += pbpgs[i];
        for (i = 0; i < (unsigned int)(BP_HID * BP_L2W); i++)
            v[3] += pbpg2w[i];
        for (i = 0; i < (unsigned int)BP_HID; i += 1) {
            v[4] += pbpga1[i];
            v[9] += pbcgcs[i];
        }
        for (i = 0; i < (unsigned int)BP_OUT; i++)
            v[5] += pbpga2[i];
        for (i = 0; i < (unsigned int)(BP_HID * BP_IN); i++)
            v[6] += pbcgcf[i];
        for (i = 0; i < (unsigned int)(BP_HID * BPCV_N * BPCV_W * BP_EMB); i++)
            v[7] += pbcgck[i];
        for (i = 0; i < (unsigned int)(BP_HID * BPCV_N); i++)
            v[8] += pbcgcn[i];
        for (i = 0; i < (unsigned int)(BP_CTX * BP_EMB); i++)
            v[10] += pbpgpos[i];
        for (q = 0; q < 11; q++)
            atomicAdd((unsigned long long *)&chk[q], (unsigned long long)v[q]);
    }
}

/*
 * 学习式一步：前向照旧（权重驻留），学习只落在被激活的行上。
 * 规则：只在猜错时动，只把该字那行往上推、把猜出来的那行往下压，
 * 步长固定（不随梯度大小炸），并按该字见闻次数习惯化衰减——越常见的字学得越轻。
 */
__device__ unsigned int g_cnt[BP_OUT];

__global__ void __launch_bounds__(256, 4)
k_hebb(const unsigned short *ctxs, const unsigned int *tgts, int n,
       int *loss, mem_i32 lr)
{
    int s, t, k;
    __shared__ int smn[BP_TILE];

    for (s = (int)blockIdx.x * BP_TILE; s < n; s += (int)gridDim.x * BP_TILE) {
        int nt = (n - s) < BP_TILE ? (n - s) : BP_TILE;

        pp_run_batch(ctxs + (size_t)s * BP_CTX, nt);
        pp_grad_batch<BP_TILE>(tgts + s, loss != NULL ? loss + s : NULL, NULL,
                               NULL, 0);
        if (threadIdx.x < (unsigned int)nt) {
            int bi = 0;
            int i;

            t = (int)threadIdx.x;
            for (i = 1; i < BP_OUT; i++)
                if (g_bst[(size_t)blockIdx.x * BP_TILE + t].l[i] >
                    g_bst[(size_t)blockIdx.x * BP_TILE + t].l[bi])
                    bi = i;
            smn[t] = bi;
        }
        __syncthreads();
        if (lr == 0)
            continue;
        /*
         * 只有输出层两行：本窗的字拉高，本窗概率最大的错字压低，方向取 zp 的符号。
         * 这版不爆、且是全部试验里效果最好的（见 docs/learn-step.md）。
         * 活通道版（改 wp 的 h>0 行）在定点尺度上一步就饱和，已回退。
         */
        for (t = 0; t < nt; t++) {
            struct bp_dev_st *bb = &g_bst[(size_t)blockIdx.x * BP_TILE + t];
            int pos = (int)tgts[s + t];
            int neg = smn[t];
            int k;

            if (neg == pos)
                continue;
            for (k = (int)threadIdx.x; k < BP_EMB; k += (int)blockDim.x) {
                mem_i64 g = ((mem_i64)bb->zp[k] * (mem_i64)lr) >> BSHIFT;

                atomicAdd(&bpe[(size_t)pos * BP_EMB + k], (int)g);
                atomicAdd(&bpe[(size_t)neg * BP_EMB + k], -(int)g);
            }
        }
        __syncthreads();
    }
}

/*
 * 学习落到表征层：输出层两行之外，再动 wp 的 nk 个活跃通道行。
 *
 * 为什么能便宜：dlog 只有两行非零（该字 +1、错字 -1），把它反推到嵌入空间
 * 只要 dz[k] = e[neg][k] - e[pos][k]，128 次减法，不是 16384×128。
 * 往下只走 |h| 最大的 nk 个通道，每行 128 次乘——这就是「激活稀疏化」，
 * 学的是 wp 这一层（隐藏层汇回嵌入空间的那张表），不是输出层那两行。
 *
 * 每窗一个 warp：lane 并行 128 维，top-k 由 lane 0 选一次。
 */
#define BP_SK 32

__global__ void __launch_bounds__(256, 4)
k_deep(const unsigned short *ctxs, const unsigned int *tgts, int n,
       int *loss, mem_i32 lr, mem_i32 lw, int nk)
{
    extern __shared__ int sh[];
    __shared__ int smn[BP_TILE];
    int s, t;
    int nk2 = nk > BP_SK ? BP_SK : nk;

    for (s = (int)blockIdx.x * BP_TILE; s < n; s += (int)gridDim.x * BP_TILE) {
        int nt = (n - s) < BP_TILE ? (n - s) : BP_TILE;
        int nw = (int)blockDim.x / BP_TILE;
        int tid = (int)threadIdx.x;
        int t2 = tid / nw;
        int lane = tid % nw;
        struct bp_dev_st *bb;

        pp_run_batch(ctxs + (size_t)s * BP_CTX, nt);
        pp_grad_batch<BP_TILE>(tgts + s, loss != NULL ? loss + s : NULL,
                               NULL, NULL, 0);
        if (threadIdx.x < (unsigned int)nt) {
            int bi = 0;
            int i;

            t = (int)threadIdx.x;
            for (i = 1; i < BP_OUT; i++)
                if (g_bst[(size_t)blockIdx.x * BP_TILE + t].l[i] >
                    g_bst[(size_t)blockIdx.x * BP_TILE + t].l[bi])
                    bi = i;
            smn[t] = bi;
        }
        __syncthreads();
        if ((lr != 0 || lw != 0) && nw > 0 && t2 < nt) {
            int pos, neg, k, j;

            bb = &g_bst[(size_t)blockIdx.x * BP_TILE + t2];
            pos = (int)tgts[s + t2];
            neg = smn[t2];
            if (neg != pos) {
                /* 1) dz = e[neg] - e[pos]：只有两行非零的 dlog 反推 */
                for (k = lane; k < BP_EMB; k += nw)
                    bb->dz[k] = bpe[(size_t)neg * BP_EMB + k] -
                                bpe[(size_t)pos * BP_EMB + k];
                __syncwarp();
                /* 2) 输出层两行，与 k_hebb 同一条规则 */
                if (lr != 0)
                    for (k = lane; k < BP_EMB; k += nw) {
                        mem_i64 g = ((mem_i64)bb->zp[k] * (mem_i64)lr) >> BSHIFT;

                        atomicAdd(&bpe[(size_t)pos * BP_EMB + k], (int)g);
                        atomicAdd(&bpe[(size_t)neg * BP_EMB + k], -(int)g);
                    }
                __syncwarp();
                /* 3) 选 |h| 最大的 nk 个通道，只学这几行 */
                if (nk2 > 0 && lw != 0) {
                    if (lane == 0) {
                        mem_i64 hv[BP_SK];
                        int ix[BP_SK];
                        int uu;

                        for (j = 0; j < nk2; j++) {
                            hv[j] = -1;
                            ix[j] = -1;
                        }
                        for (uu = 0; uu < BP_HID; uu++) {
                            mem_i64 a = bb->h[uu];

                            a = a < 0 ? -a : a;
                            if (a <= hv[nk2 - 1])
                                continue;
                            for (j = nk2 - 1; j > 0 && hv[j - 1] < a; j--) {
                                hv[j] = hv[j - 1];
                                ix[j] = ix[j - 1];
                            }
                            hv[j] = a;
                            ix[j] = uu;
                        }
                        for (j = 0; j < nk2; j++)
                            sh[t2 * BP_SK + j] = ix[j];
                        sh[BP_TILE * BP_SK + t2] = nk2;
                    }
                    __syncwarp();
                    /* 4) wp[u][k] += lw*dz[k]*h[u]，只走活跃行 */
                    for (j = 0; j < sh[BP_TILE * BP_SK + t2]; j++) {
                        int u = sh[t2 * BP_SK + j];

                        if (u < 0)
                            continue;
                        for (k = lane; k < BP_EMB; k += nw) {
                            mem_i64 g = ((mem_i64)bb->dz[k] * (mem_i64)bb->h[u]) >>
                                        BSHIFT;

                            g = ((mem_i64)lw * g) >> BSHIFT;
                            if (g != 0)
                                atomicAdd(&bpwp[(size_t)u * BP_EMB + k], -(int)g);
                        }
                    }
                    __syncwarp();
                }
            }
        }
    }
}

/*
 * 学习落到表征层（第二版）：梯度真的沿 dz → dh → dzu → da1 → w1 → din 走回输入，
 * 最后落到嵌入行 e[ctx]。这就是「改表征」，不是改输出偏置。
 *
 * 只走 |h| 最大的 nk 个通道：dlog 有两行非零，所以
 *   dz[k]  = e[neg][k] - e[pos][k]            128 次
 *   dh_u   = Σ_k wp[u][k]*dz[k]               128 次/通道
 *   da1    = w2[u][i]*dzu                     16 次/通道
 *   din    = Σ w1[k][j]*sat1                  16×16 次/通道
 *   e[ctx] -= le*din                          8×128 次
 * 每窗约 nk*400 + 1024 次，nk=8 时 4 千次，比全量反向的 145 万参数少三个量级。
 * 跳过 cf/cvk 支路（近似），实测轨迹见 docs/learn-step.md。
 */
__global__ void __launch_bounds__(256, 4)
k_emb(const unsigned short *ctxs, const unsigned int *tgts, int n,
      int *loss, mem_i32 lr, int nk, mem_i32 le)
{
    extern __shared__ int sh[];
    __shared__ int smn[BP_TILE];
    int s, t;
    int nk2 = nk > BP_SK ? BP_SK : (nk < 0 ? 0 : nk);

    for (s = (int)blockIdx.x * BP_TILE; s < n; s += (int)gridDim.x * BP_TILE) {
        int nt = (n - s) < BP_TILE ? (n - s) : BP_TILE;
        int nw = (int)blockDim.x / BP_TILE;
        int tid = (int)threadIdx.x;
        int t2 = tid / nw;
        int lane = tid % nw;
        struct bp_dev_st *bb;

        pp_run_batch(ctxs + (size_t)s * BP_CTX, nt);
        pp_grad_batch<BP_TILE>(tgts + s, loss != NULL ? loss + s : NULL,
                               NULL, NULL, 0);
        if (threadIdx.x < (unsigned int)nt) {
            int bi = 0;
            int i;

            t = (int)threadIdx.x;
            for (i = 1; i < BP_OUT; i++)
                if (g_bst[(size_t)blockIdx.x * BP_TILE + t].l[i] >
                    g_bst[(size_t)blockIdx.x * BP_TILE + t].l[bi])
                    bi = i;
            smn[t] = bi;
        }
        __syncthreads();
        if (nw > 0 && t2 < nt) {
            int pos = (int)tgts[s + t2];
            int neg = smn[t2];
            int k, j, i2, j2, uu;

            bb = &g_bst[(size_t)blockIdx.x * BP_TILE + t2];
            if (neg != pos) {
                /* din 清零，放在共享内存里（BP_TILE*BP_IN 恰好是它的全部） */
                for (k = lane; k < BP_IN; k += nw)
                    sh[t2 * BP_IN + k] = 0;
                /* dz = e[neg] - e[pos] */
                for (k = lane; k < BP_EMB; k += nw)
                    bb->dz[k] = bpe[(size_t)neg * BP_EMB + k] -
                                bpe[(size_t)pos * BP_EMB + k];
                __syncwarp();
                /* 输出层两行，照旧 */
                if (lr != 0)
                    for (k = lane; k < BP_EMB; k += nw) {
                        mem_i64 g = ((mem_i64)bb->zp[k] * (mem_i64)lr) >> BSHIFT;

                        atomicAdd(&bpe[(size_t)pos * BP_EMB + k], (int)g);
                        atomicAdd(&bpe[(size_t)neg * BP_EMB + k], -(int)g);
                    }
                __syncwarp();
                if (le != 0 && nk2 > 0) {
                    /* 选 |h| 最大的 nk2 个通道 */
                    int idx[BP_SK];
                    int nact = nk2;

                    if (lane == 0) {
                        mem_i64 hv[BP_SK];

                        for (j = 0; j < nk2; j++) {
                            hv[j] = -1;
                            idx[j] = -1;
                        }
                        for (uu = 0; uu < BP_HID; uu++) {
                            mem_i64 a = bb->h[uu];

                            a = a < 0 ? -a : a;
                            if (a <= hv[nk2 - 1])
                                continue;
                            for (j = nk2 - 1; j > 0 && hv[j - 1] < a; j--) {
                                hv[j] = hv[j - 1];
                                idx[j] = idx[j - 1];
                            }
                            hv[j] = a;
                            idx[j] = uu;
                        }
                        for (j = 0; j < nk2; j++)
                            sh[BP_TILE * BP_IN + j] = idx[j];
                        sh[BP_TILE * BP_IN + nk2] = nact;
                    }
                    __syncwarp();
                    nact = sh[BP_TILE * BP_IN + nk2];
                    for (j = 0; j < nact; j++) {
                        uu = sh[BP_TILE * BP_IN + j];
                        if (uu < 0)
                            continue;
                        /* dh_u = Σ_k wp[u][k]*dz[k]，warp 全和 */
                        {
                            mem_i64 part = 0;
                            mem_i64 dz2;
                            mem_i64 a;

                            for (k = lane; k < BP_EMB; k += nw)
                                part += (mem_i64)bpwp[(size_t)uu * BP_EMB + k] *
                                        (mem_i64)bb->dz[k];
                            for (i2 = nw >> 1; i2 > 0; i2 >>= 1)
                                part += __shfl_xor_sync(0xffffffffu, part, i2);
                            /* dzu = dh * satv(z) */
                            a = bb->z[uu];
                            a = a < 0 ? -a : a;
                            dz2 = (part * BONE) / (BONE + a);
                            dz2 = (dz2 * BONE) / (BONE + a);
                            /* 每个活跃通道占 16 个 a1 位置，一个 lane 一个 */
                            if (lane < (unsigned int)BP_L2W) {
                                int i3 = lane;
                                int ai = (i3 * BP_HID + uu) & (BP_L1 - 1);
                                mem_i64 da = ((mem_i64)bpw2[(size_t)uu * BP_L2W + i3] *
                                              dz2) >> BSHIFT;
                                mem_i64 a2 = bb->a1n[ai];
                                mem_i64 sa;

                                a2 = a2 < 0 ? -a2 : a2;
                                sa = (da * BONE) / (BONE + a2);
                                sa = (sa * BONE) / (BONE + a2);
                                for (j2 = 0; j2 < BP_L1W; j2++) {
                                    int ix = (ai * BP_L1W + j2) & (BP_IN - 1);
                                    mem_i64 g = ((mem_i64)bpw1[(size_t)ai * BP_L1W + j2] *
                                                 sa) >> BSHIFT;

                                    if (g != 0)
                                        atomicAdd(&sh[t2 * BP_IN + ix], (int)g);
                                }
                            }
                        }
                        __syncwarp();
                    }
                    __syncwarp();
                    /* din → 嵌入行：px 是 pxw 的最后 ATT_TAIL 帧 */
                    {
                        int t0 = BP_CTX - ATT_TAIL;

                        for (j = 0; j < ATT_TAIL; j++)
                            for (k = lane; k < BP_EMB; k += nw) {
                                unsigned short c = bb->ctx[t0 + j];
                                mem_fx g = (mem_fx)sh[t2 * BP_IN + j * BP_EMB + k];

                                if (g == 0)
                                    continue;
                                atomicAdd(&bpe[(size_t)c * BP_EMB + k],
                                          -(mem_fx)(((mem_i64)g * le) >> BSHIFT));
                            }
                    }
                    __syncwarp();
                }
            }
        }
    }
}

/*
 * 各块自己的账并成一本总账，顺手把各块清零——下一批不用再 memset。
 * 整数加法没有舍入，按什么次序并都是同一个数，所以这里怎么切块都不改结果。
 */
__global__ void k_tm(unsigned long long *o) { int i; for (i = 0; i < 16; i++) o[i] = g_tm[i]; }

/*
 * 位图展开：每块把自己碰过的通道理成一串，合并那一步照着搬。
 */
__global__ void k_spu(int nblk, int full)
{
    __shared__ int sc;
    int b = (int)blockIdx.x;
    unsigned u, j;

    if (b >= nblk)
        return;
    if (threadIdx.x == 0u)
        sc = 0;
    __syncthreads();
    for (u = threadIdx.x; u < (unsigned)BP_HID; u += blockDim.x)
        if (full || g_spub[(size_t)b * (BP_HID / 32 + 1) + (u >> 5)] & (1 << (u & 31))) {
            j = (unsigned)atomicAdd(&sc, 1);
            g_spul[(size_t)b * BP_HID + j] = (unsigned short)u;
        }
    __syncthreads();
    if (threadIdx.x == 0u)
        g_spn[b] = sc;
}

/*
 * 稀疏账本合并：每块只搬自己真碰过的行。
 * 碰过同一行的块不止一个，所以并到总账用原子加（整数加，次序无关）。
 */
#define LSUA(dst, src)                                                         \
    {                                                                          \
        mem_i64 v_ = (src);                                                    \
        if (v_ != 0)                                                           \
            atomicAdd((unsigned long long *)&(dst), (unsigned long long)v_);   \
        (src) = 0;                                                             \
    }

__global__ void k_led_sp(int nblk, int full)
{
    /* 一条 (通道, 项) 対一条线程：把 nblk 份活摊到 PARTS 倍块上，免得只有 32 块。 */
#define PARTS 8
    int b = (int)(blockIdx.x / PARTS);
    unsigned n, j, s, u;
    unsigned long long t2, total, stride;
    long long len;

    if (b >= nblk)
        return;
    n = (unsigned)g_spn[b];
    len = (long long)BP_EMB + BP_L2W + 1 + BP_IN +
          (long long)BPCV_N * BPCV_W * BP_EMB + BPCV_N + 1 +
          (long long)BP_L2W * BP_L1W;
    total = (unsigned long long)n * (unsigned long long)len;
    stride = (unsigned long long)blockDim.x * PARTS;
    {
        unsigned long long t0 = (unsigned long long)(blockIdx.x % PARTS) *
                                    blockDim.x +
                                threadIdx.x;

        for (t2 = t0; t2 < total; t2 += stride) {
            j = (unsigned)(t2 / (unsigned long long)len);
            s = (unsigned)(t2 % (unsigned long long)len);
            u = (unsigned)g_spul[(size_t)b * BP_HID + j];
            {
                size_t dst;

            if (s < (unsigned)BP_EMB) {
                dst = (size_t)u * BP_EMB + s;
                LSUA(g_led->gs[dst], g_gr[b].gs[dst]);
            } else if (s < (unsigned)(BP_EMB + BP_L2W)) {
                dst = (size_t)u * BP_L2W + (s - BP_EMB);
                LSUA(g_led->g2w[dst], g_gr[b].g2w[dst]);
            } else if (s == (unsigned)(BP_EMB + BP_L2W)) {
                LSUA(g_led->ga1[u], g_gr[b].ga1[u]);
            } else if (s < (unsigned)(BP_EMB + BP_L2W + 1 + BP_IN)) {
                dst = (size_t)u * BP_IN + (s - BP_EMB - BP_L2W - 1);
                LSUA(g_led->gcf[dst], g_gr[b].gcf[dst]);
            } else if (s < (unsigned)(BP_EMB + BP_L2W + 1 + BP_IN +
                                       (long long)BPCV_N * BPCV_W * BP_EMB)) {
                dst = (size_t)u * (BPCV_N * BPCV_W * BP_EMB) +
                      (s - BP_EMB - BP_L2W - 1 - BP_IN);
                LSUA(g_led->gck[dst], g_gr[b].gck[dst]);
            } else if (s < (unsigned)(BP_EMB + BP_L2W + 1 + BP_IN +
                                      (long long)BPCV_N * BPCV_W * BP_EMB +
                                      BPCV_N)) {
                dst = (size_t)u * BPCV_N +
                      (s - BP_EMB - BP_L2W - 1 - BP_IN -
                       BPCV_N * BPCV_W * BP_EMB);
                LSUA(g_led->gcn[dst], g_gr[b].gcn[dst]);
            } else if (s == (unsigned)(BP_EMB + BP_L2W + 1 + BP_IN +
                                       (long long)BPCV_N * BPCV_W * BP_EMB +
                                       BPCV_N)) {
                LSUA(g_led->gcs[u], g_gr[b].gcs[u]);
            } else {
                size_t off = s - (BP_EMB + BP_L2W + 1 + BP_IN +
                                  (long long)BPCV_N * BPCV_W * BP_EMB +
                                  BPCV_N + 1);
                size_t i3 = off / BP_L1W, j2 = off % BP_L1W;
                size_t ai = ((size_t)i3 * BP_HID + u) & (BP_L1 - 1);

                dst = ai * BP_L1W + j2;
                LSUA(g_led->g1[dst], g_gr[b].g1[dst]);
            }
            }
        }
    }
    if (full) {
        for (j = (unsigned)(threadIdx.x + (blockIdx.x % PARTS) * blockDim.x); j < (unsigned)(BP_OUT * BP_EMB); j += (unsigned)stride)
            LSUA(g_led->ge[j], g_gr[b].ge[j]);
    } else
    /* 输出层权重账：只看位图里置位的输出行。 */
    for (j = (unsigned)(threadIdx.x + (blockIdx.x % PARTS) * blockDim.x); j < (unsigned)(BP_OUT / 32); j += (unsigned)stride) {
        unsigned mask = (unsigned)g_spgb[(size_t)b * (BP_OUT / 32 + 1) + j];
        int bit;

        for (bit = 0; bit < 32; bit++)
            if (mask & (1u << bit)) {
                size_t o = (size_t)j * 32 + bit;
                unsigned n2;

                for (n2 = 0; n2 < (unsigned)BP_EMB; n2++)
                    LSUA(g_led->ge[o * BP_EMB + n2], g_gr[b].ge[o * BP_EMB + n2]);
            }
    }
    /* 剩下两个短的，全量搬也不值当再稀疏。 */
    for (s = (unsigned)(threadIdx.x + (blockIdx.x % PARTS) * blockDim.x); s < (unsigned)BP_OUT; s += (unsigned)stride)
        LSUA(g_led->ga2[s], g_gr[b].ga2[s]);
    for (s = (unsigned)(threadIdx.x + (blockIdx.x % PARTS) * blockDim.x); s < (unsigned)(BP_CTX * BP_EMB); s += (unsigned)stride)
        LSUA(g_led->gpos[s], g_gr[b].gpos[s]);
}
#undef LSUA

__global__ void k_led(int nblk)
{
    int tid = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int stride = (int)(blockDim.x * gridDim.x);
    unsigned int i;
    int b;
    mem_i64 s;

#define LED(FIELD, CNT)                                                        \
    for (i = (unsigned int)tid; i < (unsigned int)(CNT);                       \
         i += (unsigned int)stride) {                                          \
        s = 0;                                                                 \
        for (b = 0; b < nblk; b++) {                                           \
            s += g_gr[b].FIELD[i];                                             \
            g_gr[b].FIELD[i] = 0;                                              \
        }                                                                      \
        g_led->FIELD[i] = s;                                                   \
    }
    LED(ge, BP_OUT * BP_EMB)
    LED(g1, BP_HID * BP_IN)
    LED(g2w, BP_HID * BP_L2W)
    LED(gs, BP_HID * BP_EMB)
    LED(ga1, BP_HID)
    LED(ga2, BP_OUT)
    LED(gpos, BP_CTX * BP_EMB)
    LED(gcf, BP_HID * BP_IN)
    LED(gck, BP_HID * BPCV_N * BPCV_W * BP_EMB)
    LED(gcn, BP_HID * BPCV_N)
    LED(gcs, BP_HID)
#undef LED
}

/*
 * 结算：一条线程一格编号。和主机上那个循环是同一份 bp_settle_one。
 */
__global__ void k_settle(int n, mem_i32 lr, mem_i64 advq)
{
    unsigned int k;
    unsigned int tid = blockIdx.x * blockDim.x + threadIdx.x;
    unsigned int stride = blockDim.x * gridDim.x;

    for (k = tid; k < (unsigned int)BPSZ_TOT; k += stride)
        bp_settle_one(k, n, lr, advq);
}

/*
 * 设备全局没法从主机按名字拷（nvcc 把 extern 当成本 TU 的 static），
 * 就开一个 1 线程的核把它们填上，一次而已。
 */
__global__ void k_set(struct bp_dev_net n, struct bp_dev_st *s,
                      struct bp_dev_gr *g, struct bp_dev_gr *l,
                      struct bp_dev_st *gb)
{
    g_net = n;
    g_st = s;
    g_gr = g;
    g_led = l;
    g_bst = gb;
}

/* 稀疏度也得靠 kernel 设：extern __device__ 在单 TU 下是 static，按名字拷不到。 */
__global__ void k_setspk(int v, unsigned short *spi)
{
    g_spk = v;
    g_spi = spi;
}

/* 稀疏账本的四张表也这么设。 */
__global__ void k_setspb(int *sub, int *sgb, int *sn, unsigned short *sul)
{
    g_spub = sub;
    g_spgb = sgb;
    g_spn = sn;
    g_spul = sul;
}

#define SZ_E ((size_t)BP_OUT * BP_EMB)
#define SZ_W1 ((size_t)BP_HID * BP_IN)
#define SZ_CF ((size_t)BP_HID * BP_IN)
#define SZ_CVK ((size_t)BP_HID * BPCV_N * BPCV_W * BP_EMB)
#define SZ_CN ((size_t)BP_HID * BPCV_N)
#define SZ_CS ((size_t)BP_HID)
#define SZ_W2 ((size_t)BP_HID * BP_L2W)
#define SZ_B1 ((size_t)BP_HID)
#define SZ_WP ((size_t)BP_HID * BP_EMB)
#define SZ_B2 ((size_t)BP_OUT)
#define SZ_M ((size_t)BP_OUT * BP_EMB + (size_t)BP_HID * BP_IN + (size_t)BP_HID * BP_EMB)
#define SZ_POS ((size_t)BP_CTX * BP_EMB)

/* 与 memoria.c / m12mk 同一个多项式：CRC-32/ISO-HDLC。 */
static uint32_t mcpk_crc(const unsigned char *p, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFu, i;
    int b;

    for (i = 0; i < len; i++) {
        crc ^= (uint32_t)p[i];
        for (b = 0; b < 8; b++)
            crc = (crc & 1u) ? (crc >> 1) ^ 0xEDB88320u : (crc >> 1);
    }
    return ~crc;
}

/*
 * 段 4（语言专家）自己的步数。合并件头里的 steps 要跟它取大：两路都写那
 * 一格，谁后写谁就把对方的计数盖小，取最大才不会把进度抹回去。
 */
static uint32_t seg_lang_step(const unsigned char *p, uint32_t n)
{
    uint32_t bytes, secs, at = 32u, i;

    if (p == 0 || n < 40u)
        return 0u;
    memcpy(&bytes, p + 8, 4);
    memcpy(&secs, p + 24, 4);
    if (bytes > n - 32u)
        return 0u;
    for (i = 0; i < secs && at + 8u <= 32u + bytes; i++) {
        uint32_t id, len, st;

        memcpy(&id, p + at, 4);
        memcpy(&len, p + at + 4, 4);
        if (id == 4u && len >= 8u) {
            memcpy(&st, p + at + 8u + 4u, 4);
            return st;
        }
        at += 8u + len;
    }
    return 0u;
}

/*
 * 读模型。两种形状都收：
 *   .state（MCPK）：语言参数在段 4（合并件）或段 1（单段语言件）；
 *   .act（裸档）：整份就是权重，当作段 1。
 *
 * 段 4 是语言专家：合并主件里它和段 1 的行为核各占一段、互不覆盖，段号在
 * 全族唯一。所以合并件上训语言要落在段 4，不能再去段 1 上改——那是行为核。
 *
 * 训练不再需要“先切成裸档、训完再拼回去”：那等于同一个文件养出两种写法，
 * 而且装回去那一步谁都可能少写一段。
 */
static unsigned char *g_state;      /* 整份 .state 原件；裸档时为空 */
static long g_state_sz;
static unsigned int g_seg;          /* 本次训练落在哪个段：1 或 4 */

static int load_act(const char *path, unsigned char **blob, long *sz)
{
    FILE *f = fopen(path, "rb");
    long n;
    unsigned char *raw;

    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    raw = (unsigned char *)malloc((size_t)n);
    if (!raw || fread(raw, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(raw);
        return 0;
    }
    fclose(f);

    g_state = 0;
    g_state_sz = 0;
    g_seg = 1u;
    if (n >= 40) {
        uint32_t magic, bytes, secs, off = 32u, i;
        uint32_t p1 = 0, l1 = 0, p4 = 0, l4 = 0;

        memcpy(&magic, raw, 4);
        memcpy(&bytes, raw + 8, 4);
        memcpy(&secs, raw + 24, 4);
        if (magic == 0x4B50434Du) {
            for (i = 0; i < secs && off + 8u <= 32u + bytes &&
                        off + 8u <= (uint32_t)n; i++) {
                uint32_t id, len;

                memcpy(&id, raw + off, 4);
                memcpy(&len, raw + off + 4, 4);
                if (id == 1u) {
                    p1 = off + 8u;
                    l1 = len;
                } else if (id == 4u) {
                    p4 = off + 8u;
                    l4 = len;
                }
                off += 8u + len;
            }
            /* 有段 4 就是语言专家，训它；单段语言件退回段 1。 */
            if (p4 != 0u) {
                g_state = raw;
                g_state_sz = n;
                g_seg = 4u;
                *blob = raw + p4;
                *sz = (long)l4;
                return 1;
            }
            if (p1 != 0u) {
                g_state = raw;
                g_state_sz = n;
                g_seg = 1u;
                *blob = raw + p1;
                *sz = (long)l1;
                return 1;
            }
            fprintf(stderr, "%s 是 .state 但没有段 1 也没有段 4\n", path);
            free(raw);
            return 0;
        }
    }
    *blob = raw;
    *sz = n;
    return 1;
}

/* .act 布局与 bp_get 一致：magic/step 之后是十张权重表，跳过成熟度，再是位置表。 */
static void split(unsigned char *blob, struct bp_dev_net *n)
{
    unsigned char *p = blob + 8;
    size_t i = 0;

#define TAKE(field, cnt)                            \
    do {                                            \
        n->field = (mem_fx *)(p + i * 4);     \
        i += (cnt);                                 \
    } while (0)
    TAKE(e, SZ_E);
    TAKE(w1, SZ_W1);
    TAKE(cfw, SZ_CF);
    TAKE(cvk, SZ_CVK);
    TAKE(cn, SZ_CN);
    TAKE(cs, SZ_CS);
    TAKE(w2, SZ_W2);
    TAKE(b1, SZ_B1);
    TAKE(wp, SZ_WP);
    TAKE(b2, SZ_B2);
#undef TAKE
    p += i * 4;
    p += SZ_M;
    n->pos = (mem_fx *)p;
    n->cf_off = 0;
}

/* 落盘：权重、成熟度、位置表照原位写回，att 那段原样保留。 */
static int save_act(const char *path, unsigned char *blob, long sz,
                    struct bp_dev_net *n, mem_u32 step)
{
    unsigned char *p = blob + 8;
    size_t i = 0;
    FILE *f;

    memcpy(blob + 4, &step, 4);
#define DOWN(field, cnt)                                                      \
    do {                                                                      \
        cudaMemcpy(p + i * 4, n->field, (size_t)(cnt) * 4,                    \
                   cudaMemcpyDeviceToHost);                                   \
        i += (cnt);                                                           \
    } while (0)
    DOWN(e, SZ_E);
    DOWN(w1, SZ_W1);
    DOWN(cfw, SZ_CF);
    DOWN(cvk, SZ_CVK);
    DOWN(cn, SZ_CN);
    DOWN(cs, SZ_CS);
    DOWN(w2, SZ_W2);
    DOWN(b1, SZ_B1);
    DOWN(wp, SZ_WP);
    DOWN(b2, SZ_B2);
#undef DOWN
    {
        unsigned char *q = p + i * 4;
        unsigned char *qpos = q + SZ_M;

        cudaMemcpy(q, n->me, (size_t)SZ_E, cudaMemcpyDeviceToHost);
        cudaMemcpy(q + SZ_E, n->m1, (size_t)SZ_W1, cudaMemcpyDeviceToHost);
        cudaMemcpy(q + SZ_E + SZ_W1, n->m2, (size_t)SZ_WP,
                   cudaMemcpyDeviceToHost);
        cudaMemcpy(qpos, n->pos, (size_t)SZ_POS * 4, cudaMemcpyDeviceToHost);
    }
    /*
     * 输入是 .state：本次训练的那个段已经在原件里改完，这里只补头（累计步数
     * 与 CRC）。合并件里另一个专家的段、段 5 学习参数都原样带过去，写出去的
     * 还是完整的一个文件。
     */
    if (g_state) {
        uint32_t bytes, crc, head, lstep, out_step;

        memcpy(&head, g_state + 16, 4);
        lstep = seg_lang_step(g_state, (uint32_t)g_state_sz);
        out_step = step;
        if (head > out_step)
            out_step = head;
        if (lstep > out_step)
            out_step = lstep;
        memcpy(g_state + 16, &out_step, 4);
        memcpy(&bytes, g_state + 8, 4);
        crc = mcpk_crc(g_state + 32, bytes);
        memcpy(g_state + 20, &crc, 4);
        f = fopen(path, "wb");
        if (!f || fwrite(g_state, 1, (size_t)g_state_sz, f) != (size_t)g_state_sz) {
            fprintf(stderr, "写不进 %s\n", path);
            if (f)
                fclose(f);
            return 0;
        }
        fclose(f);
        return 1;
    }

    f = fopen(path, "wb");
    if (!f || fwrite(blob, 1, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "写不进 %s\n", path);
        return 0;
    }
    fclose(f);
    return 1;
}

/*
 * 从主件里读段 5（学习参数）。读不到就当没有，返回 -1，调用方保持命令行
 * 的取值。段号与 memoria.h 的 MEM_CKPT_SECTION_LEARN 对齐：段 4 一直是
 * 语言头，学习参数排在它后面。
 *
 * 这不是第二个模型在借参数，是同一个模型的参数跟着权重一起走：主件里
 * 写着什么学习率，语言训练就按什么节奏学，不再由步数一个人说了算。
 */
static uint32_t learn_u32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int learn_from(const char *p, struct mem_learn *ml)
{
    FILE *f;
    unsigned char h[32], b[160];
    uint32_t bytes, secs, off, end;
    int i;

    if (p == 0 || *p == 0)
        return -1;
    f = fopen(p, "rb");
    if (!f)
        return -1;
    if (fread(h, 1, 32, f) != 32) { fclose(f); return -1; }
    if (learn_u32(h) != 0x4B50434Du) { fclose(f); return -1; }
    bytes = learn_u32(h + 8);
    secs = learn_u32(h + 24);
    off = 32u;
    end = 32u + bytes;
    for (i = 0; i < (int)secs && off + 8u <= end; i++) {
        uint32_t id, len;

        if (fseek(f, (long)off, SEEK_SET) != 0)
            break;
        if (fread(b, 1, 8, f) != 8)
            break;
        id = learn_u32(b);
        len = learn_u32(b + 4);
        off += 8u;
        if (id == 5u && len >= 8u + (uint32_t)sizeof(struct mem_learn) && len <= 160u) {
            if (fread(b, 1, len, f) != len)
                break;
            if (learn_u32(b) == 0x4D52504Cu) {
                memcpy(ml, b + 8, sizeof(struct mem_learn));
                fclose(f);
                return 0;
            }
            break;
        }
        off += len;
    }
    fclose(f);
    return -1;
}

int main(int argc, char **argv)
{
    const char *mode;
    const char *mp;
    const char *ip;
    long off = 0;
    long third = 0;
    unsigned char *blob = NULL;
    long sz = 0;
    struct bp_dev_net net;
    int nwin;
    int nblk;
    int bsz;
    int batch;
    int is_flow;
    int is_train;
    int is_learn;
    int shb = (BP_TILE * BP_IN + 112 + BP_TILE * BP_SK) * (int)sizeof(int);   /* 每窗 BP_IN 份 px/din + 位图与并集表 */
    int is_eval;

    if (shb > 48 * 1024) {
        /* BP_TILE 16 时每块要 64 KB 动态共享，超过静态 48 KB 上限，得显式放开。 */
        cudaFuncSetAttribute(k_run, cudaFuncAttributeMaxDynamicSharedMemorySize, shb);
        cudaFuncSetAttribute(k_hebb, cudaFuncAttributeMaxDynamicSharedMemorySize, shb);
        cudaFuncSetAttribute(k_deep, cudaFuncAttributeMaxDynamicSharedMemorySize, shb);
        cudaFuncSetAttribute(k_emb, cudaFuncAttributeMaxDynamicSharedMemorySize, shb);
    }
    long total = 0;
    long long base_step = 0;   /* 续训起点步数：只用于学习率与落盘 step */
    unsigned short *hctx = NULL;
    unsigned int *htgt = NULL;
    int *hloss = NULL;
    mem_fx *de = NULL, *dw1 = NULL, *dcf = NULL, *dcvk = NULL, *dcn = NULL;
    mem_fx *dcs = NULL, *dw2 = NULL, *db1 = NULL, *dwp = NULL, *db2 = NULL;
    mem_fx *dpos = NULL;
    unsigned char *dme = NULL, *dm1 = NULL, *dm2 = NULL;
    double *dame = NULL, *dave = NULL, *dam1 = NULL, *dav1 = NULL;
    double *dam2 = NULL, *dav2 = NULL, *dam6 = NULL, *dav6 = NULL;
    double *dcfm = NULL, *dcfv = NULL, *dcsm = NULL, *dcsv = NULL;
    double *dcnm = NULL, *dcnv = NULL, *dckm = NULL, *dckv = NULL;
    double *dlp = NULL, *hlp = NULL;
    struct bp_dev_gr *dled = NULL;
    unsigned short *dctx;
    unsigned int *dtgt;
    int *dloss;
    mem_i64 *dchk = NULL;
    mem_i64 hchk[11];
    struct bp_dev_st *dst = NULL;
    struct bp_dev_gr *dgr = NULL;
    struct bp_dev_st *dbst = NULL;
    FILE *g;

    if (argc < 4) {
        fprintf(stderr, "usage: train check|bench <model.act> <corpus.u16> [off] [n]\n");
        return 1;
    }
    mode = argv[1];
    mp = argv[2];
    ip = argv[3];
    if (argc > 4)
        off = atol(argv[4]);
    if (argc > 5)
        third = atol(argv[5]);
    nwin = (int)(strcmp(mode, "check") == 0 ? (third > 0 ? third : 8)
                                            : (third > 0 ? third : 4096));
    nblk = nwin < 1024 ? nwin : 1024;
    bsz = 256;
    if (argc > 6)
        bsz = atoi(argv[6]);
    if (argc > 7)
        nblk = atoi(argv[7]);
    is_flow = strcmp(mode, "flow") == 0 || strcmp(mode, "flow1") == 0 ||
              strcmp(mode, "rd") == 0;
    is_train = strcmp(mode, "train") == 0;
    is_eval = strcmp(mode, "eval") == 0;
    is_learn = strcmp(mode, "learn") == 0;
    batch = is_flow ? 1024 : nwin;
    if (argc > 10)
        batch = atoi(argv[10]);
    if (batch > nwin || batch < 1)
        batch = nwin;
    if (nblk > batch)
        nblk = batch;
    if (is_flow && argc <= 7 && nblk > 64)
        nblk = 64;
    /* 整步训练：argv[4]=起点，argv[5]=共吃几个样本，argv[10]=一批几个，argv[11]=落盘。 */
    if (is_train || is_eval || is_learn) {
        total = third > 0 ? third : 4096;
        nwin = 1;
        batch = argc > 10 ? atoi(argv[10]) : 256;
        if (batch < 1)
            batch = 256;
        if (argc <= 7)
            nblk = 64;
        base_step = argc > 15 ? atoll(argv[15]) : 0;
    }

    if (!load_act(mp, &blob, &sz)) {
        fprintf(stderr, "no model %s\n", mp);
        return 1;
    }
    if (g_state)
        fprintf(stderr, "model: %s 训练落在段 %u\n", mp, g_seg);
    split(blob, &net);
    fprintf(stderr, "st=%zu B, gr=%zu B, per block %zu B\n",
            sizeof(struct bp_dev_st), sizeof(struct bp_dev_gr),
            sizeof(struct bp_dev_st) + sizeof(struct bp_dev_gr));

    hctx = (unsigned short *)calloc((size_t)batch * BP_CTX, sizeof(unsigned short));
    htgt = (unsigned int *)calloc((size_t)batch, sizeof(unsigned int));
    hloss = (int *)calloc((size_t)batch, sizeof(int));
    if (!is_flow) {
        g = fopen(ip, "rb");
        if (!g) {
            fprintf(stderr, "no ids %s\n", ip);
            return 1;
        }
        for (int w = 0; w < nwin; w++) {
            unsigned short buf[BP_CTX + 1];

            if (fseek(g, (off + (long)w * 8) * 2, SEEK_SET) != 0 ||
                fread(buf, 2, BP_CTX + 1, g) != BP_CTX + 1) {
                fprintf(stderr, "short read at window %d\n", w);
                return 1;
            }
            memcpy(hctx + (size_t)w * BP_CTX, buf, BP_CTX * 2);
            htgt[w] = buf[BP_CTX];
        }
        fclose(g);
        {
            long long s = 0;
            int q, j;

            for (q = 0; q < nwin; q++) {
                for (j = 0; j < BP_CTX; j++)
                    s += hctx[(size_t)q * BP_CTX + j];
                s += (long long)htgt[q];
            }
            printf("io sum %lld\n", s);
        }
    }

    cudaDeviceProp prop;
    cudaGetDeviceProperties(&prop, 0);

#define ALLOC(dstp, cnt) cudaMalloc((void **)&dstp, (size_t)(cnt) * sizeof(mem_fx))
    ALLOC(de, SZ_E);
    ALLOC(dw1, SZ_W1);
    ALLOC(dcf, SZ_CF);
    ALLOC(dcvk, SZ_CVK);
    ALLOC(dcn, SZ_CN);
    ALLOC(dcs, SZ_CS);
    ALLOC(dw2, SZ_W2);
    ALLOC(db1, SZ_B1);
    ALLOC(dwp, SZ_WP);
    ALLOC(db2, SZ_B2);
    ALLOC(dpos, SZ_POS);
    net.e = de;
    net.w1 = dw1;
    net.cfw = dcf;
    net.cvk = dcvk;
    net.cn = dcn;
    net.cs = dcs;
    net.w2 = dw2;
    net.b1 = db1;
    net.wp = dwp;
    net.b2 = db2;
    net.pos = dpos;

#undef ALLOC
    /* 成熟度和 Adam 的两份矩：成熟度从 .act 里跟着来，矩从零起步。 */
#define ALLOCB(dstp, cnt) cudaMalloc((void **)&dstp, (size_t)(cnt))
#define ALLOCD(dstp, cnt) cudaMalloc((void **)&dstp, (size_t)(cnt) * sizeof(double))
    ALLOCB(dme, SZ_E);
    ALLOCB(dm1, SZ_W1);
    ALLOCB(dm2, SZ_WP);
    ALLOCD(dame, SZ_E);
    ALLOCD(dave, SZ_E);
    ALLOCD(dam1, SZ_W1);
    ALLOCD(dav1, SZ_W1);
    ALLOCD(dam2, SZ_WP);
    ALLOCD(dav2, SZ_WP);
    ALLOCD(dam6, SZ_W2);
    ALLOCD(dav6, SZ_W2);
    ALLOCD(dcfm, SZ_CF);
    ALLOCD(dcfv, SZ_CF);
    ALLOCD(dcsm, SZ_CS);
    ALLOCD(dcsv, SZ_CS);
    ALLOCD(dcnm, SZ_CN);
    ALLOCD(dcnv, SZ_CN);
    ALLOCD(dckm, SZ_CVK);
    ALLOCD(dckv, SZ_CVK);
#undef ALLOCB
#undef ALLOCD
    cudaMemset(dame, 0, (size_t)SZ_E * sizeof(double));
    cudaMemset(dave, 0, (size_t)SZ_E * sizeof(double));
    cudaMemset(dam1, 0, (size_t)SZ_W1 * sizeof(double));
    cudaMemset(dav1, 0, (size_t)SZ_W1 * sizeof(double));
    cudaMemset(dam2, 0, (size_t)SZ_WP * sizeof(double));
    cudaMemset(dav2, 0, (size_t)SZ_WP * sizeof(double));
    cudaMemset(dam6, 0, (size_t)SZ_W2 * sizeof(double));
    cudaMemset(dav6, 0, (size_t)SZ_W2 * sizeof(double));
    cudaMemset(dcfm, 0, (size_t)SZ_CF * sizeof(double));
    cudaMemset(dcfv, 0, (size_t)SZ_CF * sizeof(double));
    cudaMemset(dcsm, 0, (size_t)SZ_CS * sizeof(double));
    cudaMemset(dcsv, 0, (size_t)SZ_CS * sizeof(double));
    cudaMemset(dcnm, 0, (size_t)SZ_CN * sizeof(double));
    cudaMemset(dcnv, 0, (size_t)SZ_CN * sizeof(double));
    cudaMemset(dckm, 0, (size_t)SZ_CVK * sizeof(double));
    cudaMemset(dckv, 0, (size_t)SZ_CVK * sizeof(double));
    net.me = dme;
    net.m1 = dm1;
    net.m2 = dm2;
    net.ame = dame;
    net.ave = dave;
    net.am1 = dam1;
    net.av1 = dav1;
    net.am2 = dam2;
    net.av2 = dav2;
    net.am6 = dam6;
    net.av6 = dav6;
    net.cfmw = dcfm;
    net.cfvw = dcfv;
    net.cvms = dcsm;
    net.cvvs = dcsv;
    net.cvmn = dcnm;
    net.cvvn = dcnv;
    net.cvmk = dckm;
    net.cvvk = dckv;
    /* 权重按 .act 里的顺序上传，偏移与 split() 一致。 */
    {
        unsigned char *p = blob + 8;
        size_t i = 0;

#define UPX(dstp, cnt)                                                     \
    do {                                                                   \
        cudaMemcpy(dstp, p + i * 4, (size_t)(cnt) * 4, cudaMemcpyHostToDevice); \
        i += (cnt);                                                        \
    } while (0)
        UPX(de, SZ_E);
        UPX(dw1, SZ_W1);
        UPX(dcf, SZ_CF);
        UPX(dcvk, SZ_CVK);
        UPX(dcn, SZ_CN);
        UPX(dcs, SZ_CS);
        UPX(dw2, SZ_W2);
        UPX(db1, SZ_B1);
        UPX(dwp, SZ_WP);
        UPX(db2, SZ_B2);
#undef UPX
        {
            unsigned char *q = p + i * 4;
            unsigned char *qpos = q + SZ_M;

            cudaMemcpy(dme, q, (size_t)SZ_E, cudaMemcpyHostToDevice);
            cudaMemcpy(dm1, q + SZ_E, (size_t)SZ_W1, cudaMemcpyHostToDevice);
            cudaMemcpy(dm2, q + SZ_E + SZ_W1, (size_t)SZ_WP,
                       cudaMemcpyHostToDevice);
            cudaMemcpy(dpos, qpos, (size_t)SZ_POS * 4, cudaMemcpyHostToDevice);
        }
    }

    cudaMalloc((void **)&dst, (size_t)nblk * sizeof(struct bp_dev_st));
    cudaMalloc((void **)&dgr, (size_t)nblk * sizeof(struct bp_dev_gr));
    cudaMalloc((void **)&dled, sizeof(struct bp_dev_gr));
    cudaMemset(dled, 0, sizeof(struct bp_dev_gr));
    cudaMalloc((void **)&dbst,
               (size_t)nblk * BP_TILE * sizeof(struct bp_dev_st));
    if (dbst == NULL) {
        fprintf(stderr, "批前向状态分配失败：%d 块 × %d 窗 × %zu B\n",
                nblk, BP_TILE, sizeof(struct bp_dev_st));
        return 1;
    }
    k_set<<<1, 1>>>(net, dst, dgr, dled, dbst);

    cudaMalloc((void **)&dctx, (size_t)batch * BP_CTX * 2);
    cudaMalloc((void **)&dtgt, (size_t)batch * 4);
    cudaMalloc((void **)&dloss, (size_t)batch * 4);
    cudaMalloc((void **)&dlp, (size_t)batch * sizeof(double));
    hlp = (double *)calloc((size_t)batch, sizeof(double));
    if (!is_flow && !is_train) {
        cudaMemcpy(dctx, hctx, (size_t)batch * BP_CTX * 2, cudaMemcpyHostToDevice);
        cudaMemcpy(dtgt, htgt, (size_t)batch * 4, cudaMemcpyHostToDevice);
    }

    dim3 grid(nblk);
    dim3 block(bsz);

    cudaMemset(dgr, 0, (size_t)nblk * sizeof(struct bp_dev_gr));
    cudaMalloc((void **)&dchk, 11 * sizeof(mem_i64));
    cudaMemset(dchk, 0, 11 * sizeof(mem_i64));

    if (is_learn) {
        long long done = 0;
        int lr = argc > 12 ? atoi(argv[12]) : 2048;
        int nk = argc > 13 ? atoi(argv[13]) : 0;
        int lw = argc > 14 ? atoi(argv[14]) : 0;
        int le = argc > 15 ? atoi(argv[15]) : 0;
        FILE *lf = fopen(ip, "rb");
        unsigned short *lbuf;
        double mloss = 0.0;
        double wbase = 0.0;
        long long cnt = 0;
        long long wcnt = 0;
        int nb = 0;

        if (!lf) {
            fprintf(stderr, "no ids %s\n", ip);
            return 1;
        }
        lbuf = (unsigned short *)malloc((size_t)batch * (BP_CTX + 1) * 2);
        while (done < total) {
            int bt = (int)(total - done) < batch ? (int)(total - done) : batch;
            int q;

            if (fseek(lf, (off + done) * 2, SEEK_SET) != 0) {
                fprintf(stderr, "seek 失败\n");
                break;
            }
            for (q = 0; q < bt; q++)
                if (fread(lbuf + (size_t)q * (BP_CTX + 1), 2, BP_CTX + 1, lf) !=
                    BP_CTX + 1) {
                    fprintf(stderr, "short read\n");
                    break;
                }
            for (q = 0; q < bt; q++) {
                memcpy(hctx + (size_t)q * BP_CTX,
                       lbuf + (size_t)q * (BP_CTX + 1), BP_CTX * 2);
                htgt[q] = lbuf[(size_t)q * (BP_CTX + 1) + BP_CTX];
            }
            cudaMemcpy(dctx, hctx, (size_t)bt * BP_CTX * 2,
                       cudaMemcpyHostToDevice);
            cudaMemcpy(dtgt, htgt, (size_t)bt * 4, cudaMemcpyHostToDevice);
            if (le > 0)
                k_emb<<<grid, block, shb>>>(dctx, dtgt, bt, dloss, (mem_i32)lr,
                                            nk, (mem_i32)le);
            else if (nk > 0 || lw > 0)
                k_deep<<<grid, block, shb>>>(dctx, dtgt, bt, dloss, (mem_i32)lr,
                                             (mem_i32)lw, nk);
            else
                k_hebb<<<grid, block, shb>>>(dctx, dtgt, bt, dloss, (mem_i32)lr);
            cudaMemcpy(hloss, dloss, (size_t)bt * 4, cudaMemcpyDeviceToHost);
            for (q = 0; q < bt; q++) {
                mloss += hloss[q];
                cnt++;
            }
            done += bt;
            nb++;
            if (nb % 10 == 0 || done >= total) {
                fprintf(stderr, "learn %lld/%lld 本段十批均损 %.4f 全程 %.4f (lr=%d)\n",
                        done, total, (mloss - wbase) / (double)(cnt - wcnt),
                        mloss / (double)cnt, lr);
                wbase = mloss;
                wcnt = cnt;
            }
        }
        fclose(lf);
        free(lbuf);
        return 0;
    }

    if (is_train) {
        const char *op = argc > 11 ? argv[11] : "build/out_gpu.act";
        long long done = 0;
        mem_i64 avgq = -5815125LL;  /* -5.545 的 Q20，与 bp.c 的 BP_AVQ0 同值 */
        FILE *cf = fopen(ip, "rb");
        unsigned short buf[BP_CTX + 1];
        cudaEvent_t e0, e1;
        cudaEvent_t ev2, ev3, ev2b;
        float t_led = 0.0f, t_set = 0.0f;
        float ms = 0.0f;
        int k;
        mem_i32 lr_last = 0;
        int dbg = argc > 12 ? atoi(argv[12]) : 0;
        int shuf = argc > 13 ? atoi(argv[13]) : 0;
        int spk = argc > 14 ? atoi(argv[14]) : 0;
        /* argv[15] 是续训起点步数（base_step），学习率基准得单独占一位，
         * 否则传 lrbase 会顺手把 base_step 也改掉。 */
        int lrbase = argc > 17 ? atoi(argv[17]) : 2048;
        /* argv[18] 可选：主件路径。段 5 里写着学习率与退火除数，读到就用
         * 它。不传这个参数，行为跟以前逐字一样。 */
        int lrhor = 40000;
        {
            struct mem_learn ml;

            if (learn_from(argc > 18 ? argv[18] : NULL, &ml) == 0) {
                lrbase = (int)ml.lang_lr;
                lrhor = (int)ml.lang_lr_horizon;
                if (lrhor < 1)
                    lrhor = 1;
            } else if (argc > 18) {
                printf("LEARN 段 5 没读到，用命令行参数\n");
            }
        }
        int lst = argc > 16 ? atoi(argv[16]) : 1;
        int *dsub = NULL, *dsgb = NULL, *dsn = NULL;
        unsigned short *dsul = NULL;

        if (spk > 0) {
            unsigned short *dspi = NULL;

            cudaMalloc((void **)&dspi,
                       (size_t)nblk * BP_TILE * BP_SK * sizeof(unsigned short));
            cudaMemset(dspi, 0,
                       (size_t)nblk * BP_TILE * BP_SK * sizeof(unsigned short));
            cudaMalloc((void **)&dsub, (size_t)nblk * (BP_HID / 32 + 1) * sizeof(int));
            cudaMalloc((void **)&dsgb, (size_t)nblk * (BP_OUT / 32 + 1) * sizeof(int));
            cudaMalloc((void **)&dsn, (size_t)nblk * sizeof(int));
            cudaMalloc((void **)&dsul,
                       (size_t)nblk * BP_HID * sizeof(unsigned short));
            k_setspk<<<1, 1>>>(spk, dspi);
            k_setspb<<<1, 1>>>(dsub, dsgb, dsn, dsul);
        }
        long long lsum = 0;
        long long lseg = 0;
        int nbatch = 0;
        long long lsegcnt = 0;

        if (!cf) {
            fprintf(stderr, "no ids %s\n", ip);
            return 1;
        }
        cudaEventCreate(&e0);
        cudaEventCreate(&e1);
        cudaEventCreate(&ev2);
        cudaEventCreate(&ev3);
        cudaEventCreate(&ev2b);
        cudaEventRecord(e0);
        while (done < total) {
            int bt = (int)(total - done) < batch ? (int)(total - done) : batch;
            mem_i64 advq = 0;
            long long last;
            mem_i32 lr;
            mem_i32 lrb;
            int sg;
            float dml = 0.0f;

            for (k = 0; k < bt; k++) {
                /* 打乱：同一段 total 个窗口取个排列（4051 与样本数互质），样本集不变、顺序变。 */
                long long ix = shuf ? ((done + k) * 4051) % total : (done + k);

                if (fseek(cf, (off + ix * 8) * 2, SEEK_SET) != 0 ||
                    fread(buf, 2, BP_CTX + 1, cf) != BP_CTX + 1) {
                    fprintf(stderr, "short read at %lld\n", done + k);
                    return 1;
                }
                memcpy(hctx + (size_t)k * BP_CTX, buf, BP_CTX * 2);
                htgt[k] = buf[BP_CTX];
            }
            cudaMemcpy(dctx, hctx, (size_t)bt * BP_CTX * 2,
                       cudaMemcpyHostToDevice);
            cudaMemcpy(dtgt, htgt, (size_t)bt * 4, cudaMemcpyHostToDevice);
            if (spk > 0 && lst) {
                cudaMemsetAsync(dsub, 0,
                                (size_t)nblk * (BP_HID / 32 + 1) * sizeof(int));
                cudaMemsetAsync(dsgb, 0,
                                (size_t)nblk * (BP_OUT / 32 + 1) * sizeof(int));
            }
            k_run<<<grid, block, shb>>>( dctx, dtgt, bt, dloss, NULL, 0, dlp);
            cudaMemcpy(hloss, dloss, (size_t)bt * 4, cudaMemcpyDeviceToHost);
            for (k = 0; k < bt; k++)
                lsum += hloss[k];
            nbatch++;
            lsegcnt += bt;
            if (nbatch % 10 == 0) {
                fprintf(stderr, "批 %d 样本 %lld 本段均损 %.4f\n", nbatch, done + bt,
                        (double)(lsum - lseg) / (double)lsegcnt);
                lseg = lsum;
                lsegcnt = 0;
            }
            /* 各块的账并成一本，并的过程把各块清零。 */
            cudaEventRecord(ev2);
            if (spk > 0 && lst) {
                cudaMemsetAsync(dled, 0, sizeof(struct bp_dev_gr));
                k_spu<<<nblk, 256>>>(nblk, lst >= 2 ? 1 : 0);
                k_led_sp<<<nblk * 8, 256>>>(nblk, lst >= 3 ? 1 : 0);
            } else {
                k_led<<<4096, block>>>(nblk);
            }
            cudaMemcpy(hlp, dlp, (size_t)bt * sizeof(double),
                       cudaMemcpyDeviceToHost);
            if (getenv("BP_LD")) {
                struct bp_dev_gr *hg2 = (struct bp_dev_gr *)malloc(sizeof(struct bp_dev_gr));
                unsigned int q;
                int w;
                mem_i64 s2[11];

                cudaMemcpy(hg2, dled, sizeof(struct bp_dev_gr),
                           cudaMemcpyDeviceToHost);
                for (w = 0; w < 11; w++)
                    s2[w] = 0;
                for (q = 0; q < (unsigned int)(BP_OUT * BP_EMB); q++)
                    s2[0] += hg2->ge[q];
                for (q = 0; q < (unsigned int)(BP_HID * BP_IN); q++)
                    s2[1] += hg2->g1[q];
                for (q = 0; q < (unsigned int)(BP_HID * BP_L2W); q++)
                    s2[2] += hg2->g2w[q];
                for (q = 0; q < (unsigned int)(BP_HID * BP_EMB); q++)
                    s2[3] += hg2->gs[q];
                for (q = 0; q < (unsigned int)BP_HID; q++)
                    s2[4] += hg2->ga1[q];
                for (q = 0; q < (unsigned int)BP_OUT; q++)
                    s2[5] += hg2->ga2[q];
                for (q = 0; q < (unsigned int)(BP_CTX * BP_EMB); q++)
                    s2[6] += hg2->gpos[q];
                for (q = 0; q < (unsigned int)(BP_HID * BP_IN); q++)
                    s2[7] += hg2->gcf[q];
                for (q = 0; q < (unsigned int)(BP_HID * BPCV_N * BPCV_W * BP_EMB); q++)
                    s2[8] += hg2->gck[q];
                for (q = 0; q < (unsigned int)(BP_HID * BPCV_N); q++)
                    s2[9] += hg2->gcn[q];
                for (q = 0; q < (unsigned int)BP_HID; q++)
                    s2[10] += hg2->gcs[q];
                for (w = 0; w < 11; w++)
                    fprintf(stderr, "LD %d %lld\n", w, (long long)s2[w]);
                if (dsn != NULL) {
                    int hs[64], tot = 0, q2;

                    cudaMemcpy(hs, dsn, (size_t)nblk * sizeof(int), cudaMemcpyDeviceToHost);
                    for (q2 = 0; q2 < nblk; q2++)
                        tot += hs[q2];
                    fprintf(stderr, "SPN nblk=%d tot=%d b0=%d\n", nblk, tot, hs[0]);
                }
                free(hg2);
            }
            cudaEventRecord(ev3);
            cudaEventSynchronize(ev3);
            cudaEventElapsedTime(&dml, ev2, ev3);
            t_led += dml;
            /* 基线一步一样地跟：这一批的最后一步给的 adv 才是结算用的那个。 */
            for (k = 0; k < bt; k++) {
                mem_i64 lpq = (mem_i64)(hlp[k] * (double)BONE);

                advq = lpq - avgq;
                avgq += (advq * 2) / 1000;
            }
            /* 学习率按批开始时的步数算，和 bp_train_par 同一口径。
             * 下限不能写死：那会让长训练后的衰减全部失效，lr 一直停在
             * 下限上推到过冲。下限跟着 lrbase 走十六分之一，既能一直
             * 衰减，也不至于掉到 0 停学。退火除数 lrhor 来自主件段 5。 */
            last = base_step + done;
            lr = (mem_i32)(lrbase / (1 + last / lrhor));
            if (lr < lrbase / 16)
                lr = lrbase / 16;
            lr_last = lr;
            if (dbg && done == 0) {
                struct bp_dev_gr *hg = (struct bp_dev_gr *)malloc(sizeof(struct bp_dev_gr));
                mem_i64 s[11];
                unsigned int q;
                int w;

                cudaMemcpy(hg, dled, sizeof(struct bp_dev_gr),
                           cudaMemcpyDeviceToHost);
                for (w = 0; w < 11; w++)
                    s[w] = 0;
                for (q = 0; q < (unsigned int)(BP_OUT * BP_EMB); q++)
                    s[0] += hg->ge[q];
                for (q = 0; q < (unsigned int)(BP_HID * BP_IN); q++)
                    s[1] += hg->g1[q];
                for (q = 0; q < (unsigned int)(BP_HID * BP_EMB); q++)
                    s[2] += hg->gs[q];
                for (q = 0; q < (unsigned int)(BP_HID * BP_L2W); q++)
                    s[3] += hg->g2w[q];
                for (q = 0; q < (unsigned int)BP_HID; q++) {
                    s[4] += hg->ga1[q];
                    s[9] += hg->gcs[q];
                }
                for (q = 0; q < (unsigned int)BP_OUT; q++)
                    s[5] += hg->ga2[q];
                for (q = 0; q < (unsigned int)(BP_HID * BP_IN); q++)
                    s[6] += hg->gcf[q];
                for (q = 0; q < (unsigned int)(BP_HID * BPCV_N * BPCV_W * BP_EMB); q++)
                    s[7] += hg->gck[q];
                for (q = 0; q < (unsigned int)(BP_HID * BPCV_N); q++)
                    s[8] += hg->gcn[q];
                for (q = 0; q < (unsigned int)(BP_CTX * BP_EMB); q++)
                    s[10] += hg->gpos[q];
                for (w = 0; w < 11; w++)
                    fprintf(stderr, "led %d %lld\n", w, (long long)s[w]);
                if (argc > 13) {
                    FILE *dg = fopen(argv[13], "wb");
                    fwrite(hg->ge, sizeof(mem_i64), (size_t)(BP_OUT * BP_EMB), dg);
                    fclose(dg);
                }
                free(hg);
                if (argc > 14) {
                    FILE *dl = fopen(argv[14], "wb");

                    if (dl) {
                        fwrite(hlp, sizeof(double), (size_t)bt, dl);
                        fclose(dl);
                    }
                }
            }
            sg = (int)(((unsigned int)BPSZ_TOT + 255u) / 256u);
            if (sg > 1024)
                sg = 1024;
            /* 账本是整批累加，批越大单步越长；按 512 样本一步的口径缩回去。 */
            lrb = lr;
            if (bt > 512)
                lrb = (mem_i32)((mem_i64)lr * 512 / bt);
            cudaEventRecord(ev2b);
            k_settle<<<sg, 256>>>(bt, lrb, advq);
            cudaEventRecord(ev3);
            cudaEventSynchronize(ev3);
            cudaEventElapsedTime(&dml, ev2b, ev3);
            t_set += dml;
            if (cudaDeviceSynchronize() != cudaSuccess) {
                fprintf(stderr, "kernel: %s\n",
                        cudaGetErrorString(cudaGetLastError()));
                return 1;
            }
            /*
             * 夹子自适应：本批有多少次被夹住就决定天花板怎么动。
             * 贴得勤说明能力顶到边了，抬一档；连续很多批一次不贴，
             * 说明表安静下来，慢慢收回，别把动态范围白扔。
             */
            {
                static mem_i64 cap_w = BP_WCAP0, cap_e = BP_ECAP0;
                static int calm = 0;
                unsigned int hw = 0, he = 0, hit;
                void *pw = NULL, *pe = NULL;
                mem_i64 nw = cap_w, ne = cap_e;

                cudaMemcpyFromSymbol(&hw, bp_hit_w, sizeof hw);
                cudaMemcpyFromSymbol(&he, bp_hit_e, sizeof he);
                cudaGetSymbolAddress(&pw, bp_hit_w);
                cudaGetSymbolAddress(&pe, bp_hit_e);
                cudaMemset(pw, 0, sizeof hw);
                cudaMemset(pe, 0, sizeof he);
                hit = hw + he;
                if (getenv("BP_CD"))
                    fprintf(stderr, "CD hit %u (w %u e %u) cap %.2f/%.2f\n",
                            hit, hw, he, (double)cap_w / (double)BONE,
                            (double)cap_e / (double)BONE);
                if (hit > 200u) {
                    nw = nw * 6 / 5;
                    ne = ne * 6 / 5;
                    if (nw > BP_CAP_MAX)
                        nw = BP_CAP_MAX;
                    if (ne > BP_CAP_MAX)
                        ne = BP_CAP_MAX;
                    calm = 0;
                } else if (hit == 0 && ++calm > 40) {
                    nw = nw * 19 / 20;
                    ne = ne * 19 / 20;                    if (nw < BP_WCAP0)
                        nw = BP_WCAP0;
                    if (ne < BP_ECAP0)
                        ne = BP_ECAP0;
                    calm = 0;
                } else if (hit != 0) {
                    calm = 0;
                }
                if (nw != cap_w) {
                    cap_w = nw;
                    cap_e = ne;
                    cudaMemcpyToSymbol(bp_wcap, &cap_w, sizeof cap_w);
                    cudaMemcpyToSymbol(bp_ecap, &cap_e, sizeof cap_e);
                    fprintf(stderr, "cap: 命中 %u -> 权重 %.2f 嵌入 %.2f\n",
                            hit, (double)cap_w / (double)BONE,
                            (double)cap_e / (double)BONE);
                }
            }
            done += bt;
        }
        cudaEventRecord(e1);
        cudaEventSynchronize(e1);
        cudaEventElapsedTime(&ms, e0, e1);
        fclose(cf);
        fprintf(stderr, "整步 %lld 样本，%.1f ms，%.0f 样本/秒\n", done, ms,
                (double)done / (ms / 1000.0));
        fprintf(stderr, "批间：账本合并 %.1f ms，结算 %.1f ms，共 %.1f ms\n",
                t_led, t_set, t_led + t_set);
        if (getenv("BP_TM")) {
            unsigned long long ht[16];
            unsigned long long *dtt = NULL;
            double ghz = 0.0;
            int i;

            for (i = 0; i < 16; i++)
                ht[i] = 0;
            cudaMalloc((void **)&dtt, 16 * sizeof(unsigned long long));
            cudaMemset(dtt, 0, 16 * sizeof(unsigned long long));
            k_tm<<<1, 1>>>(dtt);
            cudaMemcpy(ht, dtt, 16 * sizeof(unsigned long long),
                       cudaMemcpyDeviceToHost);
            cudaFree(dtt);
            {
                cudaDeviceProp pr;

                cudaGetDeviceProperties(&pr, 0);
                ghz = (double)pr.clockRate / 1.0e6;
            }
            fprintf(stderr, "TM 每块每批毫秒 (ghz=%.2f, nblk=%d):\n", ghz, nblk);
            for (i = 0; i < 16; i++) {
                double per = (double)ht[i] / 1.0e6 / ghz / (double)nblk /
                             (double)(nbatch > 0 ? nbatch : 1);
                if (per < 0)
                    per = 0;
                fprintf(stderr, "  [%2d] %.2f ms\n", i, per);
            }
        }
        if (!save_act(op, blob, sz, &net, (mem_u32)(base_step + done)))
            return 1;
        {
            unsigned long long fp = 0;

            for (k = 0; k < (int)sz; k++)
                fp = fp * 131 + blob[k];
            printf("gpu fp %llu step %u lock %d\n", fp,
                   (mem_u32)(base_step + done), (int)lr_last);
            printf("SEG done=%lld total=%lld ms=%.1f loss=%.4f fp=%llu lock=%d\n",
                   done, base_step + done, ms,
                   (double)lsum / (double)done / 1000.0, fp, (int)lr_last);
        }
        return 0;
    }

    if (is_eval) {
        /* 留出集必须和训练报的 loss 走同一条前向：训练用 spk 稀疏前向，
         * 这里不设 g_spk 就会退回稠密全通道，两个数不可比。 */
        int espk = argc > 14 ? atoi(argv[14]) : 0;

        if (espk > 0) {
            unsigned short *dspi = NULL;
            int *esub = NULL, *esgb = NULL, *esn = NULL;
            unsigned short *esul = NULL;

            cudaMalloc((void **)&dspi,
                       (size_t)nblk * BP_TILE * BP_SK * sizeof(unsigned short));
            cudaMemset(dspi, 0,
                       (size_t)nblk * BP_TILE * BP_SK * sizeof(unsigned short));
            cudaMalloc((void **)&esub, (size_t)nblk * (BP_HID / 32 + 1) * sizeof(int));
            cudaMalloc((void **)&esgb, (size_t)nblk * (BP_OUT / 32 + 1) * sizeof(int));
            cudaMalloc((void **)&esn, (size_t)nblk * sizeof(int));
            cudaMalloc((void **)&esul,
                       (size_t)nblk * BP_HID * sizeof(unsigned short));
            k_setspk<<<1, 1>>>(espk, dspi);
            k_setspb<<<1, 1>>>(esub, esgb, esn, esul);
            fprintf(stderr, "eval: spk=%d 稀疏前向\n", espk);
        }
        long long done = 0;
        long long lsum = 0;
        FILE *cf = fopen(ip, "rb");
        unsigned short buf[BP_CTX + 1];
        cudaEvent_t e0;
        cudaEvent_t e1;
        float ms = 0.0f;
        int k;

        if (!cf) {
            fprintf(stderr, "no ids %s\n", ip);
            return 1;
        }
        cudaEventCreate(&e0);
        cudaEventCreate(&e1);
        cudaEventRecord(e0);
        while (done < total) {
            int bt = (int)(total - done) < batch ? (int)(total - done) : batch;

            for (k = 0; k < bt; k++) {
                if (fseek(cf, (off + (done + k) * 8) * 2, SEEK_SET) != 0 ||
                    fread(buf, 2, BP_CTX + 1, cf) != BP_CTX + 1) {
                    fprintf(stderr, "short read at %lld\n", done + k);
                    return 1;
                }
                memcpy(hctx + (size_t)k * BP_CTX, buf, BP_CTX * 2);
                htgt[k] = buf[BP_CTX];
            }
            cudaMemcpy(dctx, hctx, (size_t)bt * BP_CTX * 2, cudaMemcpyHostToDevice);
            cudaMemcpy(dtgt, htgt, (size_t)bt * 4, cudaMemcpyHostToDevice);
            k_run<<<grid, block, shb>>>( dctx, dtgt, bt, dloss, NULL, 2, NULL);
            if (cudaDeviceSynchronize() != cudaSuccess) {
                fprintf(stderr, "kernel: %s\n",
                        cudaGetErrorString(cudaGetLastError()));
                return 1;
            }
            cudaMemcpy(hloss, dloss, (size_t)bt * 4, cudaMemcpyDeviceToHost);
            for (k = 0; k < bt; k++)
                lsum += hloss[k];
            done += bt;
        }
        cudaEventRecord(e1);
        cudaEventSynchronize(e1);
        cudaEventElapsedTime(&ms, e0, e1);
        fclose(cf);
        fprintf(stderr, "留出 %lld 窗，%.1f ms，%.0f 窗/秒，平均 %.4f nats\n", done,
                ms, (double)done / (ms / 1000.0),
                (double)lsum / (double)done / 1000.0);
        printf("EVAL done=%lld nats=%.4f\n", done,
               (double)lsum / (double)done / 1000.0);
        return 0;
    }

    if (is_flow) {
        double capv = argc > 8 ? atof(argv[8]) : 17300.0;
        int nsh = argc > 9 ? atoi(argv[9]) : 8;
        int rd_only = strcmp(mode, "rd") == 0;
        long long done = 0;
        long long flow_sum = 0;
        int live = (strcmp(mode, "flow1") == 0) ? 0 : 1;

        if (live) {
            ae_flow_mt mt;

            if (!ae_flow_mt_open(&mt, ip, off, 8, nwin, capv, nsh, batch * 2,
                                 BP_CTX + 1)) {
                fprintf(stderr, "flow open failed\n");
                return 1;
            }
            while (1) {
                int cnt = ae_flow_mt_take(&mt, hctx, htgt, batch);

                if (cnt == 0)
                    break;
                /* 读端自证：落进核之前，把这一批的字总和记下来，和一次性喂法对。 */
                {
                    int q;

                    for (q = 0; q < cnt; q++) {
                        int j;

                        for (j = 0; j < BP_CTX; j++)
                            flow_sum += hctx[(size_t)q * BP_CTX + j];
                        flow_sum += (long long)htgt[q];
                    }
                }
                if (!rd_only) {
                    cudaMemcpy(dctx, hctx, (size_t)cnt * BP_CTX * 2,
                               cudaMemcpyHostToDevice);
                    cudaMemcpy(dtgt, htgt, (size_t)cnt * 4,
                               cudaMemcpyHostToDevice);
                    cudaMemset(dgr, 0, (size_t)nblk * sizeof(struct bp_dev_gr));
                    k_run<<<grid, block, shb>>>( dctx, dtgt, cnt, dloss, dchk, 0, NULL);
                    if (cudaDeviceSynchronize() != cudaSuccess) {
                        fprintf(stderr, "kernel: %s\n",
                                cudaGetErrorString(cudaGetLastError()));
                        return 1;
                    }
                }
                done += cnt;
            }
            ae_flow_mt_report(&mt, rd_only ? "read" : "flow");
            ae_flow_mt_close(&mt);
        } else {
            ae_flow fl;
            int got = 1;

            if (!ae_flow_open(&fl, ip, off, 8, nwin, capv, nsh, batch,
                              BP_CTX + 1)) {
                fprintf(stderr, "flow open failed\n");
                return 1;
            }
            while (got == 1) {
                int cnt = 0;

                while (cnt < batch &&
                       (got = ae_flow_take(&fl, hctx + (size_t)cnt * BP_CTX,
                                           &htgt[cnt], BP_CTX + 1)) == 1)
                    cnt++;
                if (got < 0) {
                    fprintf(stderr, "flow take failed at %lld\n", done);
                    return 1;
                }
                if (cnt == 0)
                    break;
                cudaMemcpy(dctx, hctx, (size_t)cnt * BP_CTX * 2,
                           cudaMemcpyHostToDevice);
                cudaMemcpy(dtgt, htgt, (size_t)cnt * 4,
                           cudaMemcpyHostToDevice);
                ae_flow_ack(&fl, cnt);
                cudaMemset(dgr, 0, (size_t)nblk * sizeof(struct bp_dev_gr));
                k_run<<<grid, block, shb>>>( dctx, dtgt, cnt, dloss, dchk, 0, NULL);
                if (cudaDeviceSynchronize() != cudaSuccess) {
                    fprintf(stderr, "kernel: %s\n",
                            cudaGetErrorString(cudaGetLastError()));
                    return 1;
                }
                done += cnt;
            }
            ae_flow_report(&fl, "flow1");
            ae_flow_close(&fl);
        }
        cudaMemcpy(hchk, dchk, 11 * sizeof(mem_i64), cudaMemcpyDeviceToHost);
        if (!rd_only) {
            for (int q = 0; q < 11; q++)
                printf("chk %d %lld\n", q, (long long)hchk[q]);
        }
        printf("flow windows %lld\n", done);
        printf("flow io sum %lld\n", flow_sum);
        return 0;
    }

    {
        int want_grad = strcmp(mode, "grad") == 0;
        int fwd_only = strcmp(mode, "bench") == 0;

        if (fwd_only) {
            int reps = 5;
            cudaEvent_t e0, e1;
            float ms = 0.0f;
            int sp = argc > 8 ? atoi(argv[8]) : 0;

            if (sp > 0) {
                unsigned short *ds = NULL;

                cudaMalloc((void **)&ds, (size_t)nblk * BP_TILE * BP_SK * 2);
                cudaMemset(ds, 0, (size_t)nblk * BP_TILE * BP_SK * 2);
                k_setspk<<<1, 1>>>(sp, ds);
            }

            cudaEventCreate(&e0);
            cudaEventCreate(&e1);
            cudaEventRecord(e0);
            for (int r = 0; r < reps; r++)
                k_run<<<grid, block, shb>>>( dctx, dtgt, nwin, NULL, NULL, 1, NULL);
            cudaEventRecord(e1);
            cudaEventSynchronize(e1);
            cudaEventElapsedTime(&ms, e0, e1);
            {
                cudaError_t be = cudaGetLastError();

                if (be != cudaSuccess)
                    fprintf(stderr, "bench kernel: %s\n", cudaGetErrorString(be));
            }
            fprintf(stderr, "%s / %d SM: %.3f ms, %d 窗 x%d = %.0f 样本/秒\n",
                    prop.name, prop.multiProcessorCount, ms, nwin, reps,
                    (double)nwin * reps / (ms / 1000.0));
            return 0;
        }

        cudaEvent_t e0, e1;
        float ms = 0.0f;

        cudaEventCreate(&e0);
        cudaEventCreate(&e1);
        cudaEventRecord(e0);
        k_run<<<grid, block, shb>>>( dctx, dtgt, nwin, dloss,
                               want_grad ? dchk : NULL, 0, NULL);
        cudaEventRecord(e1);
        cudaEventSynchronize(e1);
        cudaEventElapsedTime(&ms, e0, e1);
        fprintf(stderr, "kernel %.3f ms = %.0f 样本/秒 (block %d, %d 块)\n",
                ms, (double)nwin / (ms / 1000.0), bsz, nblk);
    }
    cudaError_t err = cudaDeviceSynchronize();

    if (err != cudaSuccess) {
        fprintf(stderr, "kernel: %s\n", cudaGetErrorString(err));
        return 1;
    }
    cudaMemcpy(hloss, dloss, (size_t)nwin * 4, cudaMemcpyDeviceToHost);

    if (strcmp(mode, "grad") == 0) {
        cudaMemcpy(hchk, dchk, 11 * sizeof(mem_i64), cudaMemcpyDeviceToHost);
        for (int q = 0; q < 11; q++)
            printf("chk %d %lld\n", q, (long long)hchk[q]);
        printf("loss first=%d\n", hloss[0]);
        return 0;
    }

    for (int w = 0; w < nwin; w++)
        printf("gpu %d %d\n", w, hloss[w]);
    return 0;
}























