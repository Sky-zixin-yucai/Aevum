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


/*
 * 一个块一条一条地吃掉自己的样本：前向 → 输出层梯度 → 反向，账记在块内。
 * 全部样本跑完后，块尾把账本各自求一个和，原子加进 chk——用来和 CPU 对拍。
 * fwd_only 为真时只跑前向，那是量吞吐的路径。
 */
__global__ void __launch_bounds__(256, 4)
k_run(const unsigned short *ctxs, const unsigned int *tgts,
      int n, int *loss, mem_i64 *chk, int fwd_only)
{
    int s;

    for (s = blockIdx.x; s < n; s += gridDim.x) {
        double lp;
        int l;
        unsigned int z;

        for (z = threadIdx.x; z < (unsigned int)(BP_CTX * BP_EMB);
             z += blockDim.x)
            pbpdax[z] = 0;
        __syncthreads();

        pp_put(ctxs + (size_t)s * BP_CTX);
        pp_run();
        if (fwd_only)
            continue;
        l = pp_grad(tgts[s], pbpdl, &lp);
        if (chk != NULL)
            pp_back(pbpdl);
        if (loss != NULL && threadIdx.x == 0u)
            loss[s] = l;
        __syncthreads();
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
 * 设备全局没法从主机按名字拷（nvcc 把 extern 当成本 TU 的 static），
 * 就开一个 1 线程的核把它们填上，一次而已。
 */
__global__ void k_set(struct bp_dev_net n, struct bp_dev_st *s,
                      struct bp_dev_gr *g)
{
    g_net = n;
    g_st = s;
    g_gr = g;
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
    unsigned short *hctx = NULL;
    unsigned int *htgt = NULL;
    int *hloss = NULL;
    mem_fx *de = NULL, *dw1 = NULL, *dcf = NULL, *dcvk = NULL, *dcn = NULL;
    mem_fx *dcs = NULL, *dw2 = NULL, *db1 = NULL, *dwp = NULL, *db2 = NULL;
    mem_fx *dpos = NULL;
    unsigned short *dctx;
    unsigned int *dtgt;
    int *dloss;
    mem_i64 *dchk = NULL;
    mem_i64 hchk[11];
    struct bp_dev_st *dst = NULL;
    struct bp_dev_gr *dgr = NULL;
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
    batch = is_flow ? 1024 : nwin;
    if (argc > 10)
        batch = atoi(argv[10]);
    if (batch > nwin || batch < 1)
        batch = nwin;
    if (nblk > batch)
        nblk = batch;
    if (is_flow && argc <= 7 && nblk > 64)
        nblk = 64;

    if (!load_act(mp, &blob, &sz)) {
        fprintf(stderr, "no model %s\n", mp);
        return 1;
    }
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
            unsigned char *q = p + i * 4 + SZ_M;

            cudaMemcpy(dpos, q, (size_t)SZ_POS * 4, cudaMemcpyHostToDevice);
        }
    }

    cudaMalloc((void **)&dst, (size_t)nblk * sizeof(struct bp_dev_st));
    cudaMalloc((void **)&dgr, (size_t)nblk * sizeof(struct bp_dev_gr));
    k_set<<<1, 1>>>(net, dst, dgr);

    cudaMalloc((void **)&dctx, (size_t)batch * BP_CTX * 2);
    cudaMalloc((void **)&dtgt, (size_t)batch * 4);
    cudaMalloc((void **)&dloss, (size_t)batch * 4);
    if (!is_flow) {
        cudaMemcpy(dctx, hctx, (size_t)batch * BP_CTX * 2, cudaMemcpyHostToDevice);
        cudaMemcpy(dtgt, htgt, (size_t)batch * 4, cudaMemcpyHostToDevice);
    }

    dim3 grid(nblk);
    dim3 block(bsz);

    cudaMemset(dgr, 0, (size_t)nblk * sizeof(struct bp_dev_gr));
    cudaMalloc((void **)&dchk, 11 * sizeof(mem_i64));
    cudaMemset(dchk, 0, 11 * sizeof(mem_i64));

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
                    k_run<<<grid, block>>>(dctx, dtgt, cnt, dloss, dchk, 0);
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
                k_run<<<grid, block>>>(dctx, dtgt, cnt, dloss, dchk, 0);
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

            cudaEventCreate(&e0);
            cudaEventCreate(&e1);
            cudaEventRecord(e0);
            for (int r = 0; r < reps; r++)
                k_run<<<grid, block>>>(dctx, dtgt, nwin, NULL, NULL, 1);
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
        k_run<<<grid, block>>>(dctx, dtgt, nwin, dloss,
                               want_grad ? dchk : NULL, 0);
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







