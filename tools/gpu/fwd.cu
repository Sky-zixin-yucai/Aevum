/*
 * GPU 可行性探针：只做前向，只做并行路径那一段（不含注意力）。
 *
 * 目的有三个，缺一个都不往下走：
 *   1. 定点 Q20 的网络放到 GPU 上，能不能和 CPU 逐位一致；
 *   2. 真实的样本吞吐是多少（不是理论峰值）；
 *   3. 一个样本内部的 4096 个细切片按"块内线程分片"铺开，核够不够喂。
 *
 * 权重直接从 .act 取，不经过 bp.c：GPU 侧要独立，CPU 侧那份仍然是真值。
 *
 *   fwd check <model.act> <corpus.u16> [off] [stride]   对拍 8 个窗
 *   fwd bench <model.act> <corpus.u16> [off] [n]        量吞吐
 */
/*
 * 系统头与 CUDA 头统一走 prelude.h，编辑器建预编译头时停止点落在
 * 那份头的末尾，不再落进 CUDA 头的 extern "C" 链接块。
 */
#include "prelude.h"

#define CTX 64
#define EMB 64
#define TAIL 8
#define IN (TAIL * EMB)
#define HID 256
#define L1 4096
#define L1W 16
#define L2W 16
#define CVN 6
#define CVW 1
#define OUT 2048
#define SH 20
#define BONE (1 << 20)
#define ACL (64 * BONE)

#define SZ_E ((size_t)OUT * EMB)
#define SZ_W1 ((size_t)HID * IN)
#define SZ_CF ((size_t)HID * IN)
#define SZ_CVK ((size_t)HID * CVN * CVW * EMB)
#define SZ_CN ((size_t)HID * CVN)
#define SZ_CS ((size_t)HID)
#define SZ_W2 ((size_t)HID * L2W)
#define SZ_B1 ((size_t)HID)
#define SZ_WP ((size_t)HID * EMB)
#define SZ_B2 ((size_t)OUT)
#define SZ_M ((size_t)OUT * EMB + (size_t)HID * IN + (size_t)HID * EMB)
#define SZ_POS ((size_t)CTX * EMB)

struct net {
    int *e;
    int *w1;
    int *cfw;
    int *cvk;
    int *cn;
    int *cs;
    int *w2;
    int *b1;
    int *wp;
    int *b2;
    int *pos;
};

__device__ __forceinline__ int aclamp_ll(long long v)
{
    if (v > (long long)ACL)
        return ACL;
    if (v < -(long long)ACL)
        return -ACL;
    return (int)v;
}

/*
 * 一个块一个样本，256 个线程。
 * 第一层 4096 个切片切成 16 份给每个线程，块内不重不漏；
 * 第二层的 256 个单元正好一线程一个；输出 2048 路每个线程 8 路。
 */
__global__ void fwd_kernel(const int *e, const int *w1, const int *cfw,
                           const int *cvk, const int *cn, const int *cs,
                           const int *w2, const int *b1, const int *wp,
                           const int *b2, const int *pos,
                           const unsigned short *ctx, const unsigned int *tgt,
                           int *loss_out, int *dbg)
{
    __shared__ int px[IN];
    __shared__ int cfd[IN];
    __shared__ int a1[L1];
    __shared__ int cvc[HID * CVN];
    __shared__ int hz[HID];
    __shared__ int zp[EMB];
    __shared__ int pl[OUT];
    __shared__ double red[256];

    const int tid = threadIdx.x;
    const int s = blockIdx.x;
    const unsigned short *w = ctx + (size_t)s * CTX;
    int u;
    int k;
    int i;
    int t;

    /* 最后一 TAIL 个字：字向量加位置，再钳一次，和 pp_put 同构。 */
    for (i = tid; i < IN; i += blockDim.x) {
        t = CTX - TAIL + (i >> 6);
        k = i & (EMB - 1);
        px[i] = aclamp_ll((long long)e[(size_t)w[t] * EMB + k] +
                          pos[(size_t)t * EMB + k]);
    }
    __syncthreads();
    if (s == 0 && tid == 0)
        for (int q = 0; q < 4; q++)
            dbg[q] = px[q];

    /* 帧间差分：第 0 帧没有前一帧，差为零。 */
    for (i = tid; i < IN; i += blockDim.x) {
        int f = i >> 6;
        int kk = i & (EMB - 1);
        long long v = f > 0 ? ((long long)px[i] - px[(size_t)(f - 1) * EMB + kk]) * 4
                            : 0;

        cfd[i] = (int)((v * (long long)BONE) / ((long long)BONE + (v < 0 ? -v : v)));
    }
    __syncthreads();
    if (s == 0 && tid == 0)
        for (int q = 0; q < 4; q++)
            dbg[4 + q] = cfd[q];

    /* 局部子核：每个单元 CVN 套，各自看一帧。 */
    if (tid < HID) {
        for (int n = 0; n < CVN; n++) {
            long long acc = 0;

            for (int j = 0; j < CVW; j++)
                for (int q = 0; q < EMB; q++)
                    acc += (long long)cvk[(((size_t)tid * CVN + n) * CVW + j) * EMB + q] *
                           px[(size_t)(TAIL - CVN * CVW + n * CVW + j) * EMB + q];
            {
                int vn = aclamp_ll(acc >> SH);
                long long a = vn < 0 ? -(long long)vn : (long long)vn;

                cvc[tid * CVN + n] = (int)(((long long)vn * BONE) / (BONE + a));
            }
        }
    }
    __syncthreads();

    /* 第一层细切片：每线程 16 条。 */
    for (k = tid * 16; k < tid * 16 + 16; k++) {
        long long acc = 0;

        for (int j = 0; j < L1W; j++)
            acc += ((long long)w1[(size_t)k * L1W + j] *
                    px[(size_t)((k * L1W + j) & (IN - 1))]) >> SH;
        {
            int vn = aclamp_ll(acc);
            long long a = vn < 0 ? -(long long)vn : (long long)vn;

            a1[k] = (int)(((long long)vn * BONE) / (BONE + a));
        }
    }
    __syncthreads();
    if (s == 0 && tid == 0)
        for (int q = 0; q < 4; q++)
            dbg[8 + q] = a1[q];

    /* 第二层组合 + 差分支路 + 局部子核，最后软饱和。 */
    if (tid < HID) {
        long long z = b1[tid];
        long long ds = 0;

        for (i = 0; i < L2W; i++)
            z += ((long long)w2[(size_t)tid * L2W + i] *
                  a1[(size_t)((i * HID + tid) & (L1 - 1))]) >> SH;
        for (i = 0; i < IN; i++)
            ds += ((long long)cfw[(size_t)tid * IN + i] * cfd[i]) >> SH;
        {
            long long csn = aclamp_ll(ds);

            z += ((long long)cs[tid] * csn) >> SH;
        }
        for (i = 0; i < CVN; i++)
            z += ((long long)cn[(size_t)tid * CVN + i] * cvc[tid * CVN + i]) >> SH;
        {
            int vz = aclamp_ll(z);
            long long a = vz < 0 ? -(long long)vz : (long long)vz;

            hz[tid] = (int)(((long long)vz * BONE) / (BONE + a));
        }
    }
    __syncthreads();
    if (s == 0 && tid == 0)
        for (int q = 0; q < 4; q++)
            dbg[12 + q] = hz[q];

    /* 压回嵌入空间，再和字表点积出 2048 路分数。 */
    if (tid < EMB) {
        long long acc = 0;

        for (u = 0; u < HID; u++)
            acc += (long long)wp[(size_t)u * EMB + tid] * hz[u];
        zp[tid] = aclamp_ll(acc >> SH);
    }
    __syncthreads();
    if (s == 0 && tid == 0)
        for (int q = 0; q < 4; q++)
            dbg[16 + q] = zp[q];

    for (k = tid; k < OUT; k += blockDim.x) {
        long long acc = b2[k];

        for (i = 0; i < EMB; i++)
            acc += ((long long)e[(size_t)k * EMB + i] * zp[i]) >> SH;
        pl[k] = aclamp_ll(acc);
    }
    __syncthreads();
    if (s == 0 && tid == 0) {
        for (int q = 0; q < 4; q++)
            dbg[20 + q] = pl[q];
        dbg[24] = pl[tgt[0]];
        dbg[25] = (int)tgt[0];
    }

    /* 损失：先减最大值，再求对数概率。bit = nats / ln2。 */
    {
        double mx = -1.0e30;
        double sum = 0.0;
        double v;

        for (k = tid; k < OUT; k += blockDim.x) {
            v = pl[k] / (double)BONE;
            if (v > mx)
                mx = v;
        }
        red[tid] = mx;
        __syncthreads();
        for (int step = 128; step > 0; step >>= 1) {
            if (tid < step && red[tid + step] > red[tid])
                red[tid] = red[tid + step];
            __syncthreads();
        }
        mx = red[0];
        __syncthreads();
        for (k = tid; k < OUT; k += blockDim.x)
            sum += exp(pl[k] / (double)BONE - mx);
        red[tid] = sum;
        __syncthreads();
        for (int step = 128; step > 0; step >>= 1) {
            if (tid < step)
                red[tid] += red[tid + step];
            __syncthreads();
        }
        if (tid == 0) {
            double p = pl[tgt[s]] / (double)BONE;
            /*
             * 单位跟 bp.c 对齐：它报的是自然对数 ×1000（千分位 nats），
             * 不是 bit。早先按 bit 报，同一窗差 1.4427 倍，正是这个单位差。
             */
            double bits = mx + log(red[0]) - p;

            loss_out[s] = (int)(bits * 1000.0 + 0.5);
            if (s == 0) {
                dbg[26] = (int)(mx * 1e6);
                dbg[27] = (int)(red[0] * 1e6);
                dbg[28] = loss_out[s];
                dbg[29] = pl[tgt[s]];
            }
        }
    }
}

static int load_act(const char *path, unsigned char **blob, long *sz)
{
    FILE *f = fopen(path, "rb");
    long n;

    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    *blob = (unsigned char *)malloc((size_t)n);
    if (!*blob || fread(*blob, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        return 0;
    }
    fclose(f);
    *sz = n;
    return 1;
}

static struct net split(unsigned char *blob)
{
    struct net n;
    unsigned char *p = blob + 8;
    size_t i = 0;

#define TAKE(field, cnt)                    \
    do {                                    \
        n.field = (int *)(p + i * 4);       \
        i += (cnt);                         \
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
    n.pos = (int *)p;
    return n;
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
    struct net net;
    int nwin;
    unsigned short *hctx = NULL;
    unsigned int *htgt = NULL;
    int *hloss = NULL;
    int *de, *dw1, *dcf, *dcvk, *dcn, *dcs, *dw2, *db1, *dwp, *db2, *dpos;
    unsigned short *dctx;
    unsigned int *dtgt;
    int *dloss;
    int dev = 0;
    FILE *g;

    if (argc < 4) {
        fprintf(stderr, "usage: fwd check|bench <model.act> <corpus.u16> [off] [n]\n");
        return 1;
    }
    mode = argv[1];
    mp = argv[2];
    ip = argv[3];
    if (argc > 4)
        off = atol(argv[4]);
    if (argc > 5)
        third = atol(argv[5]);
    nwin = (int)(strcmp(mode, "check") == 0 ? (third > 0 ? third : 8) : (third > 0 ? third : 4096));

    if (!load_act(mp, &blob, &sz)) {
        fprintf(stderr, "no model %s\n", mp);
        return 1;
    }
    net = split(blob);
    {
        double s1 = 0.0, se = 0.0;
        size_t q;

        for (q = 0; q < SZ_W1; q++)
            s1 += net.w1[q] < 0 ? -(double)net.w1[q] : (double)net.w1[q];
        for (q = 0; q < SZ_E; q++)
            se += net.e[q] < 0 ? -(double)net.e[q] : (double)net.e[q];
        fprintf(stderr, "parse: |w1|=%.1f |e|=%.1f |b2[0]=%d |pos[0]=%d\n",
                s1 / (double)SZ_W1, se / (double)SZ_E, net.b2[0], net.pos[0]);
    }

    hctx = (unsigned short *)calloc((size_t)nwin * CTX, sizeof(unsigned short));
    htgt = (unsigned int *)calloc((size_t)nwin, sizeof(unsigned int));
    hloss = (int *)calloc((size_t)nwin, sizeof(int));
    g = fopen(ip, "rb");
    if (!g) {
        fprintf(stderr, "no ids %s\n", ip);
        return 1;
    }
    for (int w = 0; w < nwin; w++) {
        unsigned short buf[CTX + 1];

        if (fseek(g, (off + (long)w * 8) * 2, SEEK_SET) != 0 ||
            fread(buf, 2, CTX + 1, g) != CTX + 1) {
            fprintf(stderr, "short read at window %d\n", w);
            return 1;
        }
        memcpy(hctx + (size_t)w * CTX, buf, CTX * 2);
        htgt[w] = buf[CTX];
    }
    fclose(g);

    cudaSetDevice(dev);
    cudaDeviceProp prop;
    cudaGetDeviceProperties(&prop, dev);
    fprintf(stderr, "gpu: %s, %d SM, %d threads/SM\n", prop.name,
            prop.multiProcessorCount, prop.maxThreadsPerMultiProcessor);

#define UP(dst, src, cnt) cudaMemcpy(dst, src, (size_t)(cnt) * 4, cudaMemcpyHostToDevice)
#define ALLOC(dst, cnt) cudaMalloc((void **)&dst, (size_t)(cnt) * 4)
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
    UP(de, net.e, SZ_E);
    UP(dw1, net.w1, SZ_W1);
    UP(dcf, net.cfw, SZ_CF);
    UP(dcvk, net.cvk, SZ_CVK);
    UP(dcn, net.cn, SZ_CN);
    UP(dcs, net.cs, SZ_CS);
    UP(dw2, net.w2, SZ_W2);
    UP(db1, net.b1, SZ_B1);
    UP(dwp, net.wp, SZ_WP);
    UP(db2, net.b2, SZ_B2);
    UP(dpos, net.pos, SZ_POS);
    cudaMalloc((void **)&dctx, (size_t)nwin * CTX * 2);
    cudaMalloc((void **)&dtgt, (size_t)nwin * 4);
    cudaMalloc((void **)&dloss, (size_t)nwin * 4);
    int *ddbg = NULL;
    cudaMalloc((void **)&ddbg, 32 * 4);
    cudaMemcpy(dctx, hctx, (size_t)nwin * CTX * 2, cudaMemcpyHostToDevice);
    UP(dtgt, htgt, nwin);

    dim3 grid(nwin);
    dim3 block(256);
    cudaEvent_t e0, e1;
    cudaEventCreate(&e0);
    cudaEventCreate(&e1);

    fwd_kernel<<<grid, block>>>(de, dw1, dcf, dcvk, dcn, dcs, dw2, db1, dwp,
                                db2, dpos, dctx, dtgt, dloss, ddbg);
    cudaDeviceSynchronize();
    {
        cudaError_t err = cudaGetLastError();

        if (err != cudaSuccess) {
            fprintf(stderr, "kernel: %s\n", cudaGetErrorString(err));
            return 1;
        }
    }
    cudaMemcpy(hloss, dloss, (size_t)nwin * 4, cudaMemcpyDeviceToHost);

    if (strcmp(mode, "check") == 0) {
        int hd[32];

        cudaMemcpy(hd, ddbg, 32 * 4, cudaMemcpyDeviceToHost);
        printf("px   %d %d %d %d\n", hd[0], hd[1], hd[2], hd[3]);
        printf("cfd  %d %d %d %d\n", hd[4], hd[5], hd[6], hd[7]);
        printf("a1   %d %d %d %d\n", hd[8], hd[9], hd[10], hd[11]);
        printf("hz   %d %d %d %d\n", hd[12], hd[13], hd[14], hd[15]);
        printf("zp   %d %d %d %d\n", hd[16], hd[17], hd[18], hd[19]);
        printf("pl   %d %d %d %d tgt=%d pl[tgt]=%d\n", hd[20], hd[21], hd[22],
               hd[23], hd[25], hd[24]);
        printf("loss: mx=%d sum=%d bits=%d pl_t=%d\n", hd[26], hd[27], hd[28],
               hd[29]);
        for (int w = 0; w < nwin; w++)
            printf("gpu %d %d\n", w, hloss[w]);
        return 0;
    }

    /* 吞吐：跑 5 遍取平均，样本/秒。 */
    {
        int reps = 5;
        float ms = 0.0f;

        cudaEventRecord(e0);
        for (int r = 0; r < reps; r++)
            fwd_kernel<<<grid, block>>>(de, dw1, dcf, dcvk, dcn, dcs, dw2, db1,
                                        dwp, db2, dpos, dctx, dtgt, dloss, ddbg);
        cudaEventRecord(e1);
        cudaEventSynchronize(e1);
        cudaEventElapsedTime(&ms, e0, e1);
        fprintf(stderr, "fwd only: %.1f ms for %d windows x%d = %.0f samples/s\n",
                ms, nwin, reps, (double)nwin * reps / (ms / 1000.0));
        printf("loss mean-ish: first=%d mid=%d\n", hloss[0], hloss[nwin / 2]);
    }
    return 0;
}
