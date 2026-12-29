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
#if defined(__CUDACC__)
#include <mma.h>
#endif

#define BP_DEVICE 1
#include "../../memoria/lang.c"
#include "../../memoria/base_learn.h"
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif


/*
 * 诊断开关：g_out2=1 时，pp_grad 算完把每窗的 dlog 里除"目标行 + argmax 行"之外的
 * 全清掉，再照常反传。这样"输出侧只更新两行"和"通道闸门(g_spk)"就解耦了：
 * 闸门照旧、输出侧单独截断，就能判稀疏变差到底是容量不够还是方向被截断。
 * 默认 0，行为与从前完全一样；只有 argv[19] 给 1 才生效。
 */
__device__ int g_out2 = 0;
__global__ void k_setout2(int v) { g_out2 = v; }
/* 诊断口：AECK 打开时让 k_run 报一次自己的取窗段，用来判断"批里到底跑没跑"。 */
__device__ int g_ck = 0;
__global__ void k_setck(int v) { g_ck = v; }

/*
 * 一本梯度账的布局：前面 sizeof(struct bp_dev_gr)（十二个指针）是"目录"，
 * 后面才是数据。目录与数据必须分开——早期把 bind 的 base 直接指到结构体自身，
 * 于是第一次写 ge[0..11] 就把 ge/g1/... 这些指针本身覆盖掉了：k_led 并完第一本，
 * 结构体已经烂掉，第二本立刻踩野指针（unspecified launch failure /
 * illegal memory access，与形状、批大小、显存都无关）。
 * 主机侧一直是分开用的（bp_dev_gr_bind(hg, hraw)，结构体与数据各一块），
 * 这里把设备侧对齐成同一个规矩：每份账 = [目录 BP_GR_HDR][数据 sgr_bytes]。
 */
#define BP_GR_HDR ((size_t)sizeof(struct bp_dev_gr))
#define BP_ST_HDR ((size_t)sizeof(struct bp_dev_st))
#define BP_GR_BODY(p) ((void *)((unsigned char *)(p) + BP_GR_HDR))


/*
 * 连接项（第三档：快=重放、慢=主权重、连接=这一项）。
 *
 * 规则：一窗里的共现伙伴行朝本窗 h 的方向推，另外抽几个随机行朝反方向推。
 * 它不直接写权重，只往输出层梯度账（pbpge）里累加，结算时照样过 bp_adam——
 * 所以"连接"和"慢记忆"共用同一档灵敏度（每格步长 ≈ lr），不会另开一条
 * 不受控的大步长通路。argv[20] = 每窗抽多少行（0 = 关，默认关）；
 * argv[21] = 幅度（Q20 相对 h 的比例，默认 BONE/64）。
 */
__device__ int g_conn = 0;
__device__ int g_connamp = 16384;
__global__ void k_setconn(int p, int a) { g_conn = p; g_connamp = a; }

/*
 * 突触信用（"连接"这一档的门）：上面那项一窗就推一次，谁都在写、谁都不沉淀，
 * 所以接触面长不出来。这里给每一行记两样东西——
 *   g_clast[row]：上次被选中是第几窗（快痕迹的时钟，不做衰减扫描）；
 *   g_ccnt[row]：在 g_cgap 窗之内又被选中的累计次数（信用）。
 * 只有信用到 g_cth 才真推；第一次碰到只是记一笔，不算连接。
 * argv[22] = 阈值（0 = 关，退回每窗都推）；argv[23] = 痕迹窗口跨度（默认 256 窗）。
 */
__device__ int g_cth = 0;
__device__ int g_cgap = 256;

/* ── 许诺层的两个数（host 算好再塞进来，0 = 老行为）───────────────────────
 *   g_k_nsh  ：片数。>1 时每块绑一片、在该片的窗段内跨步，不再全局跨界乱走。
 *   g_slot_res：状态槽的驻留块数。>0 时块的状态槽按它取模——排在后面波里的块
 *               复用前一波的槽，显存只按"同时能算的块数"给，不按总块数给。
 * 这两个数就是"额度按真算力定"：块数可以多（多波），但槽位只给驻留那么多。 */
__device__ int g_k_nsh = 0;

/* 这块的取窗段：返回起始窗号，pend/pstep 给出终止与跨步。
 * 片数>1 时：块 b 绑片 b*nsh/nb，段内只在本片窗段里走，跨步按本片的块数算。
 * 片数不够分（块比片少）时退回全局跨步，不当成绑定。 */
static __device__ __forceinline__ int bp_first(int n, int *pend, int *pstep)
{
    if (g_k_nsh > 1 && n > 0 && (int)gridDim.x >= g_k_nsh) {
        int nb = (int)gridDim.x;
        int b = (int)blockIdx.x;
        int sh = b * g_k_nsh / nb;
        int bs = sh * nb / g_k_nsh;
        int be = (sh + 1) * nb / g_k_nsh;

        *pend = (sh + 1 >= g_k_nsh) ? n : (int)((long long)(sh + 1) * n / g_k_nsh);
        *pstep = (be - bs) * BP_TILE;
        return (int)((long long)sh * n / g_k_nsh) + (b - bs) * BP_TILE;
    }
    *pend = n;
    *pstep = (int)gridDim.x * BP_TILE;
    return (int)blockIdx.x * BP_TILE;
}
/* 连接账（快路径）：原始和，不归一、不过 Adam。慢记忆（bpe 行）不直接吃这一笔——
 * 它只在结算后按折入率收"已经攒厚的那部分"，收完账按保留率衰减（快 = 会忘）。
 * argv[24] = 折入率（Q20，0 = 关，直接走 pbpge 老路）；argv[25] = 保留率（/256）。 */
__device__ mem_i32 *g_ce = NULL;
__device__ int g_cfold = 0;
__device__ int g_ckeep = 128;
__device__ int g_etaq = 0;
__global__ void k_setcfold(int f, int k) { g_cfold = f; g_ckeep = k; }
__global__ void k_setetaq(int e) { g_etaq = e; }
/*
 * 快 | 慢 ：这一核同时做三件事，顺序就是接线的顺序。
 *   1) 读口（慢→快）：慢表算出的 dax 记在 g_pqi，快表按 etaq 读它纠偏；
 *   2) 写门（快→慢）：快表按 absorb 沉淀一份进慢表 bpe；
 *   3) 连接→快：连接账按 fold 折进快表（原有那条）。
 * 只有快表能读 g_pqi，别人不碰慢表。
 */
__global__ void k_confold(int fold, int absorb)
{
    size_t i = (size_t)blockIdx.x * blockDim.x + threadIdx.x;
    size_t tot = (size_t)BP_OUT * BP_EMB;

    for (; i < tot; i += (size_t)gridDim.x * blockDim.x) {
        mem_i32 a;
        mem_i32 q;

        /* 读口：慢→快。这笔是慢表算出来的误差，只有快表能读。 */
        if (g_pqi != NULL) {
            mem_i32 g = g_pqi[i];

            if (g != 0) {
                bp_qi[i] += (mem_i32)(((mem_i64)g * (mem_i64)g_etaq) >> BSHIFT);
                g_pqi[i] = 0;
            }
        }
        a = g_ce[i];
        q = bp_qi[i];
        if (a != 0)
            q += (mem_i32)(((mem_i64)a * (mem_i64)fold) >> BSHIFT);
        /* 写门：快→慢。快表按 absorb 沉淀进慢表，快表本身不折损。 */
        if (q != 0 && absorb > 0) {
            mem_i64 step = ((mem_i64)q * (mem_i64)absorb) >> BSHIFT;
            mem_i64 nv = (mem_i64)bpe[i] + step;
            mem_i64 lim = (mem_i64)BONE * 32;

            if (nv > lim)
                nv = lim;
            if (nv < -lim)
                nv = -lim;
            bpe[i] = (mem_fx)nv;
            q -= (mem_i32)step;              /* 沉淀过的那份从快表出账，不重复计资本 */
        }
        bp_qi[i] = q;
        if (a != 0)
            g_ce[i] = (mem_i32)(((mem_i64)a * (mem_i64)g_ckeep) >> 8);
    }
}
__device__ int g_clast[AE_VOCAB_MAX];
__device__ unsigned char g_ccnt[AE_VOCAB_MAX];
__device__ unsigned long long g_cform = 0ULL;   /* 累积的"新长成接触面"次数 */
__device__ unsigned long long g_cpush = 0ULL;   /* 真正推出去的方向条数 */
__global__ void k_setcth(int t, int gap) { g_cth = t; g_cgap = gap; }
__global__ void k_clrconn(void)
{
    int i;

    for (i = (int)threadIdx.x; i < BP_OUT; i += (int)blockDim.x) {
        g_clast[i] = -1073741824;
        g_ccnt[i] = 0;
    }
    if (threadIdx.x == 0u) {
        g_cform = 0ULL;
        g_cpush = 0ULL;
    }
}

/* 少量比特就够用的散列：决定某一行这一次有没有"接触机会"。 */
static __device__ unsigned bp_h32(unsigned x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static __device__ void trim_dlog(const unsigned int *tgts, int nt, int off)
{
    int t;
    int i;

    for (t = 0; t < nt; t++) {
        struct bp_dev_st *b = &g_bst[(size_t)bp_slot() * BP_TILE + off + t];
        int pos = (int)tgts[t];
        int neg = 0;
        unsigned seed;

        if (g_out2 == 1) {
            /* 1 = 只留目标行 + argmax 行（原来的稀疏语义） */
            for (i = 1; i < BP_OUT; i++)
                if (b->l[i] > b->l[neg])
                    neg = i;
            for (i = (int)threadIdx.x; i < BP_OUT; i += (int)blockDim.x)
                if (i != pos && i != neg)
                    b->dlog[i] = 0;
        } else {
            /*
             * >1 = 接触面抽样：每行按同一个概率 g_out2/BP_OUT 被留（目标行永远留）。
             * 这就是"每个突触都有机会被碰到"，而不是固定两行。
             * 抽中的行 dlog 原样保留：bp_adam 每格按 m/√v 归一化，V/K 的尺度会自己约掉，
             * 所以不必再乘重要性权重。
             */
            seed = (unsigned)(blockIdx.x * BP_TILE + off + t) * 2654435761u;
            for (i = (int)threadIdx.x; i < BP_OUT; i += (int)blockDim.x)
                if (i != pos && (int)(bp_h32(seed ^ (unsigned)i) % (unsigned)BP_OUT) >= g_out2)
                    b->dlog[i] = 0;
        }
    }
    __syncthreads();
}

/* 把批版算好的某窗状态搬进本块的常驻那份，交给 pp_grad/pp_back 用。
 *
 * 结构体字段现在全是指针，所以不能再按 int 逐个抄——那样抄过去的是指针值，
 * 两块共用同一份数据，看起来搬了、其实没搬。各自的数据 base 由首字段 pxw
 * 反推（它在 bind 时就是 base 本身、偏移 0），然后按运行时宽度逐字节拷。 */
static __device__ void st_move(struct bp_dev_st *d, const struct bp_dev_st *s)
{
    unsigned char *dp = (unsigned char *)d->pxw;
    const unsigned char *sp = (const unsigned char *)s->pxw;
    size_t cnt = bp_dev_st_bytes();
    size_t i;

    for (i = threadIdx.x; i < cnt; i += blockDim.x)
        dp[i] = sp[i];
    __syncthreads();
    d->lmx = s->lmx;
}

/*
 * 一块一次吃 BP_TILE 个窗：批前向（权重驻留）→ 逐窗梯度与反向，账记在块内。
 * 全部样本跑完后，块尾把账本各自求一个和，原子加进 chk——用来和 CPU 对拍。
 * fwd_only 为真时只跑前向，那是量吞吐的路径。
 */
__global__ void __launch_bounds__(256, 1)
k_run(const unsigned short *ctxs, const unsigned int *tgts,
      int n, int *loss, mem_i64 *chk, int fwd_only, double *lps)
{
    int s;
    int bp_end, bp_step;

    __shared__ int s_gok;

    s = bp_first(n, &bp_end, &bp_step);
    if (g_ck != 0 && blockIdx.x == 0 && threadIdx.x == 0) {
        printf("RUN n=%d first=%d end=%d step=%d tile=%d nsh=%d gx=%d slot=%d "
               "hid=%d emb=%d out=%d in=%d ctx=%d cvt=%d\n",
               n, s, bp_end, bp_step, (int)BP_TILE, (int)g_k_nsh,
               (int)gridDim.x, (int)bp_slot(), (int)BP_HID, (int)BP_EMB,
               (int)BP_OUT, (int)BP_IN, (int)BP_CTX, (int)ATT_TAIL);
    }
    for (; s < bp_end; s += bp_step) {
        int nt = (bp_end - s) < BP_TILE ? (bp_end - s) : BP_TILE;
        int t;

        /* 逐窗跑：共享内存只要一窗（BP_IN 个 int）。
         * 批版 NT=BP_TILE 要 8 窗共 193 KB，超过本机 sharedMemPerBlockOptin
         * （101376 B），内核 launch 直接 invalid argument、一步都没算过——这才
         * 是"损失恒 0、权重不动"的真因。批内并行先让位给"能跑"。 */
        for (t = 0; t < nt; t++)
            pp_batch_t<1>(ctxs + (size_t)(s + t) * BP_CTX, t);
        if (fwd_only == 1)
            continue;
        for (t = 0; t < nt; t++) {
            pp_grad_batch<1>(tgts + s + t,
                             loss != NULL ? loss + s + t : NULL, NULL,
                             lps != NULL ? lps + s + t : NULL, t);
            if (fwd_only != 2) {
                if (g_out2)
                    trim_dlog(tgts + s + t, 1, t);
                if (g_spk > 0)
                    pp_back_sp<1>(t, tgts + s + t);
                else
                    pp_back_batch<1>(t);
            }
        }
        /* 连接项：见文件头 g_conn 的注释。只在本块反传之后累账，不进前向。 */
        if (fwd_only == 0 && g_conn > 0) {
            int tc;

            for (tc = 0; tc < nt; tc++) {
                struct bp_dev_st *bc = &g_bst[(size_t)bp_slot() * BP_TILE + tc];
                const unsigned short *cx = ctxs + (size_t)(s + tc) * BP_CTX;
                int pos = (int)tgts[s + tc];
                /* 锚词只从上下文里取，绝不取目标词：输入侧（理解）由上下文自己长，
                 * 目标词属于输出侧（预测）。上一版用 bpe[pos] 当方向，等于把预测接到理解上。 */
                int anc = (int)cx[BP_CTX - 1];   /* 锚 = 本窗最后一个词（真正在"看"的那个） */
                unsigned int sd = (unsigned int)(s + tc) * 2654435761u + 0x9e3779b9u;
                int npos = g_conn * 2 / 3;   /* 前 2/3 抽共现伙伴，其余抽随机行当反例 */
                int p;
                int k2;

                for (p = 0; p < g_conn; p++) {
                    int row;
                    int neg = 0;

                    if (p < npos) {
                        row = (int)cx[bp_h32(sd ^ (unsigned)(p + 17)) % (unsigned)BP_CTX];
                    } else {
                        row = (int)(bp_h32(sd ^ (unsigned)(p * 131u + 7u)) % (unsigned)BP_OUT);
                        neg = 1;
                    }
                    if (row == pos || row == anc)
                        continue;
                    /* 信用门：短期内反复被选中的行才允许写，一次性的噪声不长边。
                     * 记账只让 0 号线程做（计数的账只有一份），结果放共享再广播。 */
                    if (g_cth > 0) {
                        if (threadIdx.x == 0u) {
                            int win = s + tc;
                            int before = (int)g_ccnt[row];
                            int ok;

                            if (win - g_clast[row] <= g_cgap) {
                                if (g_ccnt[row] < 255u)
                                    g_ccnt[row]++;
                            } else if ((int)g_ccnt[row] < g_cth) {
                                /* 已经够格的信用不因"隔了很久"被打回 1：
                                 * 信用是跨段接着记的资本，不是段内的临时计数器。 */
                                g_ccnt[row] = 1;
                            }
                            g_clast[row] = win;
                            ok = ((int)g_ccnt[row] >= g_cth);
                            if (ok) {
                                atomicAdd(&g_cpush, 1ULL);
                                if (before < g_cth)
                                    atomicAdd(&g_cform, 1ULL);   /* 这一笔是首次长成 */
                            }
                            s_gok = ok;
                        }
                        __syncthreads();
                        if (s_gok == 0)
                            continue;
                    }
                    for (k2 = (int)threadIdx.x; k2 < BP_EMB; k2 += (int)blockDim.x) {
                        /* 方向 = 输入侧"锚词行 − 伙伴行"（含增量表）。两边都是理解侧的行，
                         * 目标词不参与，所以这一笔在教"这两个词怎么连"，不教"下一个词是什么"。
                         * 用 zp 的话所有伙伴被推向同一个方向，最后是全局塌缩（实测 cos 0.24→0.43）。 */
                        mem_i64 da = (mem_i64)bpe[(size_t)anc * BP_EMB + k2];
                        mem_i64 db = (mem_i64)bpe[(size_t)row * BP_EMB + k2];

                        if (bp_qi != NULL) {
                            da += (mem_i64)bp_qi[(size_t)anc * BP_EMB + k2];
                            db += (mem_i64)bp_qi[(size_t)row * BP_EMB + k2];
                        }
                        mem_i64 g = ((da - db) * (mem_i64)g_connamp) >> BSHIFT;

                        /* 账是 64 位有符号：CUDA 没有 64 位 atomicAdd，按补码当无符号加。 */
                        if (g_cfold > 0)
                            atomicAdd(&g_ce[(size_t)row * BP_EMB + k2],
                                      (mem_i32)(neg ? -g : g));
                        else
                            atomicAdd((unsigned long long *)&pbpge[(size_t)row * BP_EMB + k2],
                                      (unsigned long long)(neg ? -g : g));
                    }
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
__device__ unsigned int g_cnt[AE_VOCAB_MAX];

__global__ void __launch_bounds__(256, 1)
k_hebb(const unsigned short *ctxs, const unsigned int *tgts, int n,
       int *loss, mem_i32 lr)
{
    int s, t, k;
    int bp_end, bp_step;
    __shared__ int smn[BP_TILE];

    for (s = bp_first(n, &bp_end, &bp_step); s < bp_end; s += bp_step) {
        int nt = (bp_end - s) < BP_TILE ? (bp_end - s) : BP_TILE;

        pp_run_batch(ctxs + (size_t)s * BP_CTX, nt);
        pp_grad_batch<BP_TILE>(tgts + s, loss != NULL ? loss + s : NULL, NULL,
                               NULL, 0);
        if (threadIdx.x < (unsigned int)nt) {
            int bi = 0;
            int i;

            t = (int)threadIdx.x;
            for (i = 1; i < BP_OUT; i++)
                if (g_bst[(size_t)bp_slot() * BP_TILE + t].l[i] >
                    g_bst[(size_t)bp_slot() * BP_TILE + t].l[bi])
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
            struct bp_dev_st *bb = &g_bst[(size_t)bp_slot() * BP_TILE + t];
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

__global__ void __launch_bounds__(256, 1)
k_deep(const unsigned short *ctxs, const unsigned int *tgts, int n,
       int *loss, mem_i32 lr, mem_i32 lw, int nk)
{
    extern __shared__ int sh[];
    __shared__ int smn[BP_TILE];
    int s, t;
    int bp_end, bp_step;
    int nk2 = nk > BP_SK ? BP_SK : nk;

    for (s = bp_first(n, &bp_end, &bp_step); s < bp_end; s += bp_step) {
        int nt = (bp_end - s) < BP_TILE ? (bp_end - s) : BP_TILE;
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
                if (g_bst[(size_t)bp_slot() * BP_TILE + t].l[i] >
                    g_bst[(size_t)bp_slot() * BP_TILE + t].l[bi])
                    bi = i;
            smn[t] = bi;
        }
        __syncthreads();
        if ((lr != 0 || lw != 0) && nw > 0 && t2 < nt) {
            int pos, neg, k, j;

            bb = &g_bst[(size_t)bp_slot() * BP_TILE + t2];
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
__global__ void __launch_bounds__(256, 1)
k_emb(const unsigned short *ctxs, const unsigned int *tgts, int n,
      int *loss, mem_i32 lr, int nk, mem_i32 le)
{
    extern __shared__ int sh[];
    __shared__ int smn[BP_TILE];
    int s, t;
    int bp_end, bp_step;
    int nk2 = nk > BP_SK ? BP_SK : (nk < 0 ? 0 : nk);

    for (s = bp_first(n, &bp_end, &bp_step); s < bp_end; s += bp_step) {
        int nt = (bp_end - s) < BP_TILE ? (bp_end - s) : BP_TILE;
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
                if (g_bst[(size_t)bp_slot() * BP_TILE + t].l[i] >
                    g_bst[(size_t)bp_slot() * BP_TILE + t].l[bi])
                    bi = i;
            smn[t] = bi;
        }
        __syncthreads();
        if (nw > 0 && t2 < nt) {
            int pos = (int)tgts[s + t2];
            int neg = smn[t2];
            int k, j, i2, j2, uu;

            bb = &g_bst[(size_t)bp_slot() * BP_TILE + t2];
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
                            dz2 = ((mem_i64)part * (mem_i64)BONE * (mem_i64)BONE) /
                                  (((mem_i64)BONE + a) * ((mem_i64)BONE + a));
                            /* 每个活跃通道占 16 个 a1 位置，一个 lane 一个 */
                            if (lane < (unsigned int)BP_L2W) {
                                int i3 = lane;
                                int ai = (i3 * BP_HID + uu) & (BP_L1 - 1);
                                mem_i64 da = ((mem_i64)bpw2[(size_t)uu * BP_L2W + i3] *
                                              dz2) >> BSHIFT;
                                mem_i64 a2 = bb->a1n[ai];
                                mem_i64 sa;

                                a2 = a2 < 0 ? -a2 : a2;
                                sa = ((mem_i64)da * (mem_i64)BONE * (mem_i64)BONE) /
                                     (((mem_i64)BONE + a2) * ((mem_i64)BONE + a2));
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

__global__ void k_led(int nblk, int only)
{
    int tid = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int stride = (int)(blockDim.x * gridDim.x);
    unsigned int i;
    int b;
    mem_i64 s;

    /* only < 0 时并全部十二本；给 0..11 只并那一本（定位越界用，AECK 下逐本跑）。
     * only == 99 时把符号里那两个指针写出来，用来判断内核到底看不看得见 k_set 设的值。 */
    if (only == 99) {
        if (blockIdx.x == 0 && threadIdx.x == 0) {
            g_led->ge[0] = (mem_i64)(size_t)g_gr;
            g_led->ge[1] = (mem_i64)(size_t)g_led;
        }
        return;
    }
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
    if (only < 0 || only == 0) LED(ge, BP_OUT * BP_EMB)
    if (only < 0 || only == 1) LED(g1, BP_HID * BP_IN)
    if (only < 0 || only == 2) LED(g2w, BP_HID * BP_L2W)
    if (only < 0 || only == 3) LED(gs, BP_HID * BP_EMB)
    if (only < 0 || only == 4) LED(ga1, BP_HID)
    if (only < 0 || only == 5) LED(ga2, BP_OUT)
    if (only < 0 || only == 6) LED(gpos, BP_CTX * BP_EMB)
    if (only < 0 || only == 7) LED(gcf, BP_HID * BP_IN)
    if (only < 0 || only == 8) LED(gck, BP_HID * BPCV_N * BPCV_W * BP_EMB)
    if (only < 0 || only == 9) LED(gcn, BP_HID * BPCV_N)
    if (only < 0 || only == 10) LED(gcs, BP_HID)
    /* LAG 的 V 段账：以前没人并、也没人结，白算。 */
    if (only < 0 || only == 11) LED(glag, BP_LAGD * BP_LAGN)
#undef LED
}

/*
 * 把结算要读的那本账指过去：一轮只结算一块，指一次、结一次、再指回总账。
 * 指针写在核里，不靠 host 端改符号——external __device__ 变量吃不消 memcpyToSymbol。
 */
__global__ void k_setgr(struct bp_dev_gr *l) { g_led = l; }

/*
 * 结算：一条线程一格编号。和主机上那个循环是同一份 bp_settle_one。
 * lo/hi 只结算全表的一段：一批只碰这一块，剩下的梯度留在表里，
 * 等轮到它那块再结算。这样"一步"（一次结算）真正只碰少数权重，
 * 而不是把一批 512 个样本的并集一口气全改一遍。
 */
__global__ void k_settle(int n, double lr, mem_i64 advq,
                         unsigned int lo, unsigned int hi)
{
    unsigned int k;
    unsigned int tid = blockIdx.x * blockDim.x + threadIdx.x;
    unsigned int stride = blockDim.x * gridDim.x;

    for (k = lo + tid; k < hi; k += stride)
        bp_settle_one(k, n, lr, advq);
}

/*
 * 设备全局没法从主机按名字拷（nvcc 把 extern 当成本 TU 的 static），
 * 就开一个 1 线程的核把它们填上，一次而已。
 */
__global__ void k_scale(int *out)
{
    struct bp_dev_st *bs = g_bst;
    int i;

    /* 0：嵌入表 |e| 峰；1：隐藏 |h| 峰；2：输出前 zp 峰；3：输出偏置 b2 峰 */
    for (i = (int)threadIdx.x; i < BP_OUT * BP_EMB; i += (int)blockDim.x) {
        int e = (int)bpe[i];

        if (e < 0)
            e = -e;
        atomicMax(&out[0], e);
    }
    for (i = (int)threadIdx.x; i < BP_HID; i += (int)blockDim.x) {
        int v = (int)bs->h[i];

        if (v < 0)
            v = -v;
        atomicMax(&out[1], v);
    }
    for (i = (int)threadIdx.x; i < BP_EMB; i += (int)blockDim.x) {
        int v = (int)bs->zp[i];

        if (v < 0)
            v = -v;
        atomicMax(&out[2], v);
    }
    for (i = (int)threadIdx.x; i < BP_OUT; i += (int)blockDim.x) {
        int v = (int)bpb2[i];

        if (v < 0)
            v = -v;
        atomicMax(&out[3], v);
    }
}

/*
 * Q20 精度探针：账本里的梯度到底有几个量子。
 *
 * 我们能看见的已经是量化过的整数，所以只能数"这一批有多少格子连一个量子
 * 都没拿到"（0）、"只有最小一格"（1）、再往上分档。零格占比越高，说明
 * Q20 这一档的有效分辨率把梯度吃掉了——损失就压不下去，或者靠少数格子
 * 猛推、把 |zp| 顶到量程边上再炸。
 *
 * out[0]=总格数 out[1]=零 out[2]=±1 out[3]=2..7 out[4]=8..63
 * out[5]=>=64 out[6]=最大 |g|（Q20 原值）
 */
__global__ void k_qhist(unsigned long long *out)
{
    struct bp_dev_gr *lg = g_led;
    long long i;
    const long long n = (long long)BP_OUT * BP_EMB;

    for (i = (long long)threadIdx.x; i < n; i += (long long)blockDim.x) {
        unsigned long long v = (unsigned long long)lg->ge[i];

        if ((long long)v < 0)
            v = (unsigned long long)(-(long long)v);
        if (v == 0ULL)
            atomicAdd(&out[1], 1ULL);
        else if (v == 1ULL)
            atomicAdd(&out[2], 1ULL);
        else if (v < 8ULL)
            atomicAdd(&out[3], 1ULL);
        else if (v < 64ULL)
            atomicAdd(&out[4], 1ULL);
        else
            atomicAdd(&out[5], 1ULL);
        if (v > out[6])
            atomicMax(&out[6], v);
    }
    for (i = (long long)threadIdx.x; i < (long long)BP_HID * BP_EMB;
         i += (long long)blockDim.x) {
        unsigned long long v = (unsigned long long)lg->gs[i];

        if ((long long)v < 0)
            v = (unsigned long long)(-(long long)v);
        if (v == 0ULL)
            atomicAdd(&out[7], 1ULL);
        else if (v < 8ULL)
            atomicAdd(&out[8], 1ULL);
        else if (v < 64ULL)
            atomicAdd(&out[9], 1ULL);
        else
            atomicAdd(&out[10], 1ULL);
        if (v > out[11])
            atomicMax(&out[11], v);
    }
    if (threadIdx.x == 0)
        out[0] = (unsigned long long)n;
}

__global__ void k_logit(int *out)
{
    struct bp_dev_st *bs = g_bst;
    int i;

    for (i = (int)threadIdx.x; i < BP_OUT; i += (int)blockDim.x) {
        int v = (int)bs->l[i];

        atomicMax(&out[0], v);
        atomicMin(&out[1], v);
    }
}

__global__ void k_getlag(int *out){
    out[0] = g_lag_dbg;
    out[1] = g_lag_dbg2;
    out[2] = g_lag_dbg3;
}

/*
 * 把几块显存挂上全局指针，并把每块按运行时形状切开、填好字段指针。
 *
 * 以前这里只赋值：结构体是静态数组，大小由编译期常量决定，一块就是
 * sizeof(struct)。现在结构体里全是指针，一块有多宽由 ae_shape_rt 算出来，
 * 所以必须在这里 bind —— 只在主机侧算偏移、不 bind，device 上全是野指针。
 */
__global__ void k_set(struct bp_dev_net n, struct bp_dev_st *s,
                      struct bp_dev_gr *g, struct bp_dev_gr *l,
                      struct bp_dev_st *gb,
                      int nst, int ngr, int nbst)
{
    size_t sb = bp_dev_st_bytes();
    size_t gb_bytes = bp_dev_gr_bytes();
    int b;

    g_net = n;
    g_st = s;
    g_gr = g;
    g_led = l;
    g_bst = gb;
    for (b = 0; b < nst; b++)
        bp_dev_st_bind(&s[b], (unsigned char *)s + (size_t)nst * BP_ST_HDR + (size_t)b * sb);
    for (b = 0; b < ngr; b++)
        bp_dev_gr_bind(&g[b], (unsigned char *)g + (size_t)ngr * BP_GR_HDR + (size_t)b * gb_bytes);
    for (b = 0; b < nbst; b++)
        bp_dev_st_bind(&gb[b], (unsigned char *)gb + (size_t)nbst * BP_ST_HDR + (size_t)b * sb);
    bp_dev_gr_bind(l, (unsigned char *)l + BP_GR_HDR);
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
 * 把这一段落定的学习率写回段 5 的 lang_lr。
 * 段 5 是语言训练唯一的学习参数来源，写进去，下一段读到就是接着上段走，
 * 不再每段从 lrbase 重新起跳。
 */
static uint32_t leu32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static int seg_set_lang_lr(unsigned char *p, uint32_t n, uint32_t lr)
{
    uint32_t bytes, secs, at = 96u, i;

    if (p == 0 || n < 96u || leu32(p) != 0x42505254u)
        return 0;
    bytes = leu32(p + 8);
    secs = leu32(p + 76);
    if (bytes > n || bytes < 96u)
        return 0;
    for (i = 0; i < secs && at + 8u <= bytes; i++) {
        uint32_t id = leu32(p + at), len = leu32(p + at + 4);

        if (id == 5u && len >= 8u + 112u && leu32(p + at + 8u) == 0x4D52504Cu) {
            /* 段表项 8 字节之后是 mem_learn 本体：8 字节头 + 28 个 u32，
             * lang_lr 是第 26 个（0 起算），落点 = 段起点 + 16 + 26*4。 */
            memcpy(p + at + 16u + 26u * 4u, &lr, 4);
            return 1;
        }
        at += 8u + len;
    }
    return 0;
}


static uint32_t seg_lang_step(const unsigned char *p, uint32_t n)
{
    uint32_t bytes, secs, at = 96u, i;

    if (p == 0 || n < 96u || leu32(p) != 0x42505254u)
        return 0u;
    bytes = leu32(p + 8);
    secs = leu32(p + 76);
    if (bytes > n || bytes < 96u)
        return 0u;
    for (i = 0; i < secs && at + 8u <= bytes; i++) {
        uint32_t id = leu32(p + at), len = leu32(p + at + 4);

        if (id == 1u && len >= 16u) {
            const unsigned char *b = p + at + 8u;
            uint32_t wb = leu32(b + 8), lb = leu32(b + 12);

            /* 段 1：WBK1 子头 + 核网 + 权重件。步数以权重件自己的头为准。 */
            if (leu32(b) == 0x314B4257u && 16u + wb + lb <= len &&
                lb > 96u && leu32(b + 16u + wb) == 0x42505254u)
                return leu32(b + 16u + wb + 16u);
            return leu32(b + 4u);
        }
        at += 8u + len;
    }
    return leu32(p + 16);
}

/*
 * 读模型。两种形状都收：
 *   .state（MCPK）：语言参数在段 1；
 *   .act（裸档）：整份就是权重，当作段 1。
 *
 * 段号和器官绑定，全族唯一：段 1 就是语言。合并件里行为核与语言不再靠
 * 段号区分先后路径，语言不存在"合并件走段 4、单段件走段 1"这种分叉。
 *
 * 训练不再需要“先切成裸档、训完再拼回去”：那等于同一个文件养出两种写法，
 * 而且装回去那一步谁都可能少写一段。
 */
/*
 * 海马槽：稀疏、一遍写入、互不覆盖的快速记忆。
 *
 * 皮层（段 1 的十张权重表）慢，一条规则要几千次重复；海马快，一次就记。
 * 这里把两者分开：每条上下文进一个槽，槽位由上下文哈希决定，不同上下文
 * 落在几乎不重叠的位置，新记忆因此不会冲掉旧记忆。槽里的东西不参与梯度，
 * 只做"重放"的来源——按比例混回训练批里，皮层才有机会用 0.1% 的慢速度
 * 把它固化成长期知识。这就是互补学习系统：快记忆先占位，慢记忆慢慢捡。
 *
 * 槽只存上下文词元和目标词（每格 (BP_CTX+1) 个 u16），不存激活，所以
 * 4096 格 × 2 路 = 1.06 MB，跟着模型文件走（同目录 .slots 旁路）。
 */
#define HP_SLOT_N   4096
#define HP_SLOT_W   2
#define HP_SLOT_TOK BP_CTX
#define HP_EMPTY    0xFFFFu
static unsigned short *g_hp;
static int g_hp_on;

static const char *hp_path(const char *mp)
{
    static char p[1024];
    const char *s0 = mp, *s1;
    size_t d;

    /* 槽跟着"这一轮的目录"走，不跟着某一个文件名走：续训会从 model.state
     * 切到 latest.state，文件名变了但记忆不能跟着丢。 */
    for (s1 = mp; *s1; s1++)
        if (*s1 == '/' || *s1 == '\\')
            s0 = s1 + 1;
    d = (size_t)(s0 - mp);
    if (d > sizeof(p) - 16)
        d = sizeof(p) - 16;
    memcpy(p, mp, d);
    snprintf(p + d, sizeof(p) - d, "slots.bin");
    return p;
}

/* ── 旁路：段与段之间会丢的四样东西 ──────────────────────────────
 * 1) 慢机制的动量（主件八张表的 m/√v，每段 memset 成零，进程一换就丢）；
 * 2) 连接账 g_ce（快机制沉淀进慢机制的那本，每段 memset 成零）；
 * 3) 连接信用 g_ccnt（够不够格推连接，每段清零）；
 * 4) 重放节奏 nbatch（段内第几批，每段归零）。
 * 落盘口径跟海马槽一样：跟着"这一轮的目录"走，不跟着某个文件名走；
 * 文件不在就按老行为从零起，老件照样跑。 */
#define SIDE_MAGIC 0x31445341u   /* "ASD1" */

typedef struct side_hd {
    unsigned int magic;
    unsigned int ver;
    unsigned long long bytes;
} side_hd;

typedef struct side_mom {
    bp_opt *m[8];
    bp_opt *v[8];
    size_t n[8];
} side_mom;

static const char *side_path(const char *mp, const char *name)
{
    static char p[1024];
    const char *s0 = mp, *s1;
    size_t d;

    for (s1 = mp; *s1; s1++)
        if (*s1 == '/' || *s1 == '\\')
            s0 = s1 + 1;
    d = (size_t)(s0 - mp);
    if (d > sizeof(p) - 64)
        d = sizeof(p) - 64;
    memcpy(p, mp, d);
    snprintf(p + d, sizeof(p) - d, "%s", name);
    return p;
}

static int side_write_raw(const char *mp, const char *name, const void *buf, size_t bytes)
{
    char dst[1024], tmp[1024];
    side_hd hd;
    FILE *f;
    int ok;

    snprintf(dst, sizeof(dst), "%s", side_path(mp, name));
    snprintf(tmp, sizeof(tmp), "%s.tmp", dst);
    f = fopen(tmp, "wb");
    if (f == NULL)
        return 0;
    hd.magic = SIDE_MAGIC;
    hd.ver = 1u;
    hd.bytes = (unsigned long long)bytes;
    ok = fwrite(&hd, sizeof(hd), 1, f) == 1 && fwrite(buf, 1, bytes, f) == bytes;
    fclose(f);
    if (!ok) {
        remove(tmp);
        return 0;
    }
    remove(dst);
    return rename(tmp, dst) == 0;
}

static int side_read_raw(const char *mp, const char *name, void *buf, size_t bytes)
{
    char dst[1024];
    side_hd hd;
    FILE *f;
    int ok;

    snprintf(dst, sizeof(dst), "%s", side_path(mp, name));
    f = fopen(dst, "rb");
    if (f == NULL)
        return 0;
    ok = fread(&hd, sizeof(hd), 1, f) == 1 && hd.magic == SIDE_MAGIC &&
         hd.bytes == (unsigned long long)bytes && fread(buf, 1, bytes, f) == bytes;
    fclose(f);
    return ok;
}

/* 盘上 mom.bin 就是 double，和显存里的两份矩同一个宽度：
 * 写时主机缓冲直拷，读时直灌，中间不再经过任何 float。
 * 前提是 bp_opt 本身为 double（lang_dev.h 的 typedef），改动时这里会先报警。 */
static_assert(sizeof(bp_opt) == sizeof(double), "mom.bin 按 double 落盘，bp_opt 必须是 double");
static size_t mom_bytes(const side_mom *s)
{
    size_t i, t = 0;

    for (i = 0; i < 8; i++)
        t += s->n[i];
    return t * 2 * sizeof(double);
}

static int mom_write(const char *mp, const side_mom *s)
{
    size_t bytes = mom_bytes(s);
    double *h = (double *)malloc(bytes);
    size_t off = 0;
    int i, ok = 1;

    if (h == NULL)
        return 0;
    for (i = 0; i < 8; i++) {
        if (cudaMemcpy(h + off, s->m[i], s->n[i] * sizeof(double),
                       cudaMemcpyDeviceToHost) != cudaSuccess) {
            ok = 0;
            break;
        }
        off += s->n[i];
        if (cudaMemcpy(h + off, s->v[i], s->n[i] * sizeof(double),
                       cudaMemcpyDeviceToHost) != cudaSuccess) {
            ok = 0;
            break;
        }
        off += s->n[i];
    }
    if (ok)
        ok = side_write_raw(mp, "mom.bin", h, bytes);
    free(h);
    return ok;
}

static int mom_read(const char *mp, const side_mom *s)
{
    size_t bytes = mom_bytes(s);
    double *h = (double *)malloc(bytes);
    size_t off = 0;
    int i, ok = 1;

    if (h == NULL)
        return 0;
    if (!side_read_raw(mp, "mom.bin", h, bytes)) {
        free(h);
        return 0;
    }
    for (i = 0; i < 8; i++) {
        if (cudaMemcpy(s->m[i], h + off, s->n[i] * sizeof(double),
                       cudaMemcpyHostToDevice) != cudaSuccess) {
            ok = 0;
            break;
        }
        off += s->n[i];
        if (cudaMemcpy(s->v[i], h + off, s->n[i] * sizeof(double),
                       cudaMemcpyHostToDevice) != cudaSuccess) {
            ok = 0;
            break;
        }
        off += s->n[i];
    }
    free(h);
    return ok;
}

static int ce_write(const char *mp, void *dev)
{
    size_t bytes = (size_t)BP_OUT * BP_EMB * sizeof(mem_i32);
    mem_i32 *h = (mem_i32 *)malloc(bytes);
    int ok;

    if (h == NULL)
        return 0;
    ok = cudaMemcpy(h, dev, bytes, cudaMemcpyDeviceToHost) == cudaSuccess &&
         side_write_raw(mp, "connce.bin", h, bytes);
    free(h);
    return ok;
}

static int ce_read(const char *mp, void *dev)
{
    size_t bytes = (size_t)BP_OUT * BP_EMB * sizeof(mem_i32);
    mem_i32 *h = (mem_i32 *)malloc(bytes);
    int ok;

    if (h == NULL)
        return 0;
    ok = side_read_raw(mp, "connce.bin", h, bytes) &&
         cudaMemcpy(dev, h, bytes, cudaMemcpyHostToDevice) == cudaSuccess;
    free(h);
    return ok;
}

/* 只带信用，不带"上次被选中是第几窗"：窗号每段从 0 数，带过来会误判成
 * "一直落在窗口内"。所以 g_clast 一律回哨兵，够格的信用靠 k_conn 那行保住。 */
static int cc_write(const char *mp)
{
    static unsigned char h[AE_VOCAB_MAX];

    if (cudaMemcpyFromSymbol(h, g_ccnt, BP_OUT, 0, cudaMemcpyDeviceToHost) != cudaSuccess)
        return 0;
    return side_write_raw(mp, "conn.bin", h, BP_OUT);
}

static int cc_read(const char *mp)
{
    static unsigned char h[AE_VOCAB_MAX];

    if (!side_read_raw(mp, "conn.bin", h, BP_OUT))
        return 0;
    return cudaMemcpyToSymbol(g_ccnt, h, BP_OUT, 0, cudaMemcpyHostToDevice) ==
           cudaSuccess;
}

static int nb_write(const char *mp, int nb)
{
    return side_write_raw(mp, "nbat.bin", &nb, sizeof(nb));
}

static int nb_read(const char *mp, int *nb)
{
    int v = 0;

    if (!side_read_raw(mp, "nbat.bin", &v, sizeof(v)) || v < 0)
        return 0;
    *nb = v;
    return 1;
}

static unsigned int hp_hash(const unsigned short *t)
{
    unsigned int h = 2166136261u;
    int i;

    for (i = 0; i < HP_SLOT_TOK; i++) {
        h ^= (unsigned int)t[i];
        h *= 16777619u;
    }
    return h;
}

static unsigned short *hp_at(unsigned int s, int w)
{
    return g_hp + ((size_t)s * HP_SLOT_W + (size_t)w) * (HP_SLOT_TOK + 1);
}

/* 一份上下文写一格：先找已有的同一上下文，再找空位，都满了就替换主路。 */
static void hp_put(const unsigned short *tok, unsigned int tgt)
{
    unsigned int h, a, b;
    int w;

    if (!g_hp_on || !g_hp || tgt >= 0xFFFFu)
        return;
    h = hp_hash(tok);
    a = h & (HP_SLOT_N - 1);
    b = (h >> 13) & (HP_SLOT_N - 1);
    for (w = 0; w < HP_SLOT_W; w++) {
        unsigned short *d = hp_at(a, w);

        if (d[HP_SLOT_TOK] == HP_EMPTY ||
            !memcmp(d, tok, (size_t)HP_SLOT_TOK * 2)) {
            memcpy(d, tok, (size_t)HP_SLOT_TOK * 2);
            d[HP_SLOT_TOK] = (unsigned short)tgt;
            return;
        }
        d = hp_at(b, w);
        if (d[HP_SLOT_TOK] == HP_EMPTY ||
            !memcmp(d, tok, (size_t)HP_SLOT_TOK * 2)) {
            memcpy(d, tok, (size_t)HP_SLOT_TOK * 2);
            d[HP_SLOT_TOK] = (unsigned short)tgt;
            return;
        }
    }
    {
        unsigned short *d = hp_at(a, 0);

        memcpy(d, tok, (size_t)HP_SLOT_TOK * 2);
        d[HP_SLOT_TOK] = (unsigned short)tgt;
    }
}

/* 随机取一格非空记忆；取不到返回 0，调用方退回读语料。 */
static int hp_take(unsigned short *tok, unsigned int *tgt, unsigned int *rs)
{
    int g;

    if (!g_hp_on || !g_hp)
        return 0;
    for (g = 0; g < 64; g++) {
        unsigned int s;
        unsigned short *d;

        *rs = *rs * 1664525u + 1013904223u;
        s = (*rs >> 8) & (HP_SLOT_N - 1);
        d = hp_at(s, (int)((*rs >> 4) & 1u));
        if (d[HP_SLOT_TOK] != HP_EMPTY) {
            memcpy(tok, d, (size_t)HP_SLOT_TOK * 2);
            *tgt = d[HP_SLOT_TOK];
            return 1;
        }
    }
    return 0;
}

static void hp_load(const char *mp)
{
    FILE *f;
    unsigned int hdr[3];
    size_t n = (size_t)HP_SLOT_N * HP_SLOT_W * (HP_SLOT_TOK + 1);

    if (!g_hp) {
        g_hp = (unsigned short *)malloc(n * sizeof(unsigned short));
        if (!g_hp)
            return;
    }
    memset(g_hp, 0xFF, n * sizeof(unsigned short));
    g_hp_on = 1;            /* 第一次跑还没有槽文件：空槽就是一整片"没记过" */
    f = fopen(hp_path(mp), "rb");
    if (!f)
        return;
    if (fread(hdr, 4, 3, f) != 3 || hdr[0] != 0x48505331u ||
        hdr[1] != HP_SLOT_N || hdr[2] != HP_SLOT_TOK) {
        fclose(f);
        return;
    }
    if (fread(g_hp, sizeof(unsigned short), n, f) != n) {
        memset(g_hp, 0xFF, n * sizeof(unsigned short));
        fclose(f);
        return;
    }
    fclose(f);
}

static void hp_save(const char *mp)
{
    FILE *f;
    unsigned int hdr[3];
    size_t n = (size_t)HP_SLOT_N * HP_SLOT_W * (HP_SLOT_TOK + 1);

    if (!g_hp_on || !g_hp)
        return;
    f = fopen(hp_path(mp), "wb");
    if (!f)
        return;
    hdr[0] = 0x48505331u;
    hdr[1] = HP_SLOT_N;
    hdr[2] = HP_SLOT_TOK;
    if (fwrite(hdr, 4, 3, f) != 3 ||
        fwrite(g_hp, sizeof(unsigned short), n, f) != n)
        fprintf(stderr, "槽写不进 %s\n", hp_path(mp));
    fclose(f);
}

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
    if (n >= 96u) {
        uint32_t magic, bytes, secs, off = 96u, i;
        uint32_t p1 = 0, l1 = 0;

        memcpy(&magic, raw, 4);
        if (magic != 0x42505254u) {
            /* 只剩一种容器：旧 MCPK 不再支持，裸档也不猜。认不出就报清楚。 */
            fprintf(stderr, "%s 不是 BPRT 容器（magic %08x），不装\n",
                    path, (unsigned)magic);
            free(raw);
            return 0;
        }
        memcpy(&bytes, raw + 8, 4);
        memcpy(&secs, raw + 76, 4);
        if (bytes > (uint32_t)n || bytes < 96u) {
            fprintf(stderr, "%s 头记 %u B，文件 %u B，不装\n", path,
                    (unsigned)bytes, (unsigned)n);
            free(raw);
            return 0;
        }
        for (i = 0; i < secs && off + 8u <= bytes; i++) {
            uint32_t id, len;

            memcpy(&id, raw + off, 4);
            memcpy(&len, raw + off + 4, 4);
            if (id == 1u) {
                p1 = off + 8u;
                l1 = len;
            }
            off += 8u + len;
        }
        if (p1 == 0u || l1 < 16u) {
            fprintf(stderr, "%s 没有段 1（语言一律落段 1）\n", path);
            free(raw);
            return 0;
        }
        {
            uint32_t wm, wb, lb;

            memcpy(&wm, raw + p1, 4);
            memcpy(&wb, raw + p1 + 8, 4);
            memcpy(&lb, raw + p1 + 12, 4);
            if (wm != 0x314B4257u || lb == 0u || 16u + wb + lb > l1) {
                fprintf(stderr, "%s 段 1 不是 'WBK1 + 核网 + 权重件'，不装\n", path);
                free(raw);
                return 0;
            }
            {
                unsigned char *b = raw + p1 + 16u + wb;
                long z = (long)lb;

                /*
                 * 段 1 的权重段是一份完整 BPRT 单段件：96 头 + 十表 + 成熟度 +
                 * crc。形状与词表维度在它自己的头里，十张表在它头之后；容器
                 * 头那几格（含 vocab）是整份件的属性，不拿来当模型形状。
                 * 只支持这一种读法。
                 */
                if (z > 96u && leu32(b) == 0x42505254u) {
                    uint32_t ih2 = leu32(b + 8);
                    uint32_t ih6 = leu32(b + 24);
                    uint32_t ih7 = leu32(b + 28);
                    uint32_t ih8 = leu32(b + 32);
                    uint32_t ih9 = leu32(b + 36);
                    uint32_t ih10 = leu32(b + 40);
                    uint32_t ih11 = leu32(b + 44);
                    uint32_t ih12 = leu32(b + 48);
                    mem_u32 tb[AE_SR_N];
                    int k;

                    for (k = 0; k < AE_SR_N; k++)
                        tb[k] = ae_shape_h[k];
                    if (ih7 > 0u)
                        tb[AE_SR_DIM] = ih7;
                    if (ih8 > 0u)
                        tb[AE_SR_HID] = ih8;
                    if (ih9 > 0u)
                        tb[AE_SR_LAYER] = ih9;
                    if (ih10 > 0u)
                        tb[AE_SR_HEAD] = ih10;
                    if (ih11 > 0u)
                        tb[AE_SR_CTX] = ih11;
                    if (ih12 > 0u)
                        tb[AE_SR_FF] = ih12;
                    if (ih6 > 0u)
                        tb[AE_SR_VOCAB] = ih6;
                    ae_shape_rt_set(tb);
                    fprintf(stderr,
                            "model: 段 1 的权重件 dim=%u hid=%u layer=%u head=%u"
                            " ctx=%u ff=%u vocab=%u（%u B）\n",
                            (unsigned)ih7, (unsigned)ih8, (unsigned)ih9,
                            (unsigned)ih10, (unsigned)ih11, (unsigned)ih12,
                            (unsigned)ih6, (unsigned)ih2);
                    b += 96;
                    if (ih2 > 96u && (long)ih2 <= z + 96)
                        z = (long)ih2 - 96;
                }
                g_state = raw;
                g_state_sz = n;
                g_seg = 1u;
                *blob = b;
                *sz = z;
                return 1;
            }
        }
    }
    fprintf(stderr, "%s 只有 %u B，连 BPRT 头都不够\n", path, (unsigned)n);
    free(raw);
    return 0;
}

/* .act 布局与 bp_get 一致：magic/step 之后是十张权重表，跳过成熟度，再是位置表。 */
/* 钉身高：每行向量按启动时的 L2 范数缩回去，只改长度、不改方向。
 * 人不用再长高，房间的高度就不再被消耗；方向可以一直转。 */
__global__ void k_pin_rows(mem_fx *w, const float *n0, int rows, int dim)
{
    int r = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    mem_fx *p;
    double s = 0.0, f;
    int i;

    if (r >= rows || w == NULL)
        return;
    p = w + (size_t)r * dim;
    for (i = 0; i < dim; i++) {
        double v = (double)p[i];
        s += v * v;
    }
    s = sqrt(s);
    if (s > 1e-9 && n0[r] > 1e-9) {
        f = (double)n0[r] / s;
        for (i = 0; i < dim; i++)
            p[i] = (mem_fx)((double)p[i] * f);
    }
}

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

static int put_file(const char *path, const unsigned char *data, long sz)
{
    char tmp[600];
    FILE *f;

    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    f = fopen(tmp, "wb");
    if (!f || fwrite(data, 1, (size_t)sz, f) != (size_t)sz) {
        if (f)
            fclose(f);
        return 0;
    }
    fclose(f);
#ifdef _WIN32
    /* 改名是原子动作：核那边每五秒读一次这一份，截断写会让它读到残件。 */
    if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING))
        return 0;
#else
    if (rename(tmp, path) != 0)
        return 0;
#endif
    return 1;
}

/* 落盘：权重、成熟度、位置表照原位写回，att 那段原样保留。 */
static int save_act(const char *path, unsigned char *blob, long sz,
                    struct bp_dev_net *n, mem_u32 step)
{
    unsigned char *p = blob + 8;
    size_t i = 0;
    FILE *f;

    /*
     * 单层定点那套（std/tiny）的表就装在 blob 里，写盘前从 net 抄回去。
     * gpt2 档走通用 12 层，权重件由 tf 那条路自己写进 blob——net 在这档没有
     * 意义，抄回去就是把整片权重盖成垃圾，所以这一段必须整段跳过。
     */
    if (BP_LAYER <= 1) {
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

        { mem_m32 *_t = (mem_m32 *)malloc((size_t)SZ_E * sizeof(mem_m32)); size_t _k; cudaMemcpy(_t, n->me, (size_t)SZ_E * sizeof(mem_m32), cudaMemcpyDeviceToHost); for (_k = 0; _k < (size_t)SZ_E; _k++) q[_k] = (unsigned char)(_t[_k] > 255 ? 255 : _t[_k]); free(_t); }
        { mem_m32 *_t = (mem_m32 *)malloc((size_t)SZ_W1 * sizeof(mem_m32)); size_t _k; cudaMemcpy(_t, n->m1, (size_t)SZ_W1 * sizeof(mem_m32), cudaMemcpyDeviceToHost); for (_k = 0; _k < (size_t)SZ_W1; _k++) q[SZ_E + _k] = (unsigned char)(_t[_k] > 255 ? 255 : _t[_k]); free(_t); }
        { mem_m32 *_t = (mem_m32 *)malloc((size_t)SZ_WP * sizeof(mem_m32)); size_t _k; cudaMemcpy(_t, n->m2, (size_t)SZ_WP * sizeof(mem_m32), cudaMemcpyDeviceToHost); for (_k = 0; _k < (size_t)SZ_WP; _k++) q[SZ_E + SZ_W1 + _k] = (unsigned char)(_t[_k] > 255 ? 255 : _t[_k]); free(_t); }
        cudaMemcpy(qpos, n->pos, (size_t)SZ_POS * 4, cudaMemcpyDeviceToHost);
    }
    } else {
        (void)p;
        (void)i;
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
        /* BPRT：总长在 +8，crc 在 +12，覆盖 [96, bytes)。 */
        bytes = (uint32_t)g_state_sz;
        memcpy(g_state + 8, &bytes, 4);
        crc = mcpk_crc(g_state + 96, bytes - 96u);
        memcpy(g_state + 12, &crc, 4);
        /* 步数也写进段 1 那份权重件的头——driver 读的是它的这一格。 */
        {
            uint32_t secs = leu32(g_state + 76), at = 96u, i;

            for (i = 0; i < secs && at + 8u <= bytes; i++) {
                uint32_t id = leu32(g_state + at), len = leu32(g_state + at + 4);

                if (id == 1u && len >= 16u) {
                    unsigned char *b = g_state + at + 8u;
                    uint32_t wb = leu32(b + 8), lb = leu32(b + 12);

                    if (leu32(b) == 0x314B4257u && 16u + wb + lb <= len &&
                        lb > 96u && leu32(b + 16u + wb) == 0x42505254u) {
                        unsigned char *w = b + 16u + wb;
                        uint32_t iwsz = leu32(w + 8), iwc;

                        memcpy(w + 16, &out_step, 4);
                        if (iwsz > 96u) {
                            iwc = mcpk_crc(w + 96, iwsz - 96u);
                            memcpy(w + 12, &iwc, 4);
                        }
                    }
                    break;
                }
                at += 8u + len;
            }
        }
        if (!put_file(path, g_state, g_state_sz)) {
            fprintf(stderr, "写不进 %s\n", path);
            return 0;
        }
        return 1;
    }

    if (!put_file(path, blob, sz)) {
        fprintf(stderr, "写不进 %s\n", path);
        return 0;
    }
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
    unsigned char h[96], b[160];
    uint32_t bytes, secs, off, end;
    int i;

    if (p == 0 || *p == 0)
        return -1;
    f = fopen(p, "rb");
    if (!f)
        return -1;
    if (fread(h, 1, 96, f) != 96) { fclose(f); return -1; }
    if (learn_u32(h) != 0x42505254u) { fclose(f); return -1; }
    bytes = learn_u32(h + 8);
    secs = learn_u32(h + 76);
    off = 96u;
    end = bytes;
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

/* 自适应步长的带宽（量程）。三个口径都可在环境里改。
 * 活动范围是 lock 90~900，即 eta 3e-4~3e-3（lock = eta * BP_WSCALE，约 3.02e5）：
 * 90 是"够用的底"，900 是"从零起跑能吃下的顶"，中位 lock 287 = eta 9.49e-4，
 * 也就是从前的长跑一直待着的那一档（旧日志 lock 287/330/302 都是这条带子里的读数）。
 * 之前把缺省改成 1e-4 / 1.73e-4（lock 30/52），等于把地板埋到活动范围以下，
 * 步长必然一路滑到 30 再也回不来；这里改回 90~900。 */
static double ae_lo(void)
{
    static int inited = 0;
    static double v = 3e-4;

    if (!inited) {
        const char *e = getenv("AELO");

        v = e ? atof(e) : 3e-4;
        inited = 1;
    }
    return v;
}

static double ae_hi(void)
{
    static int inited = 0;
    static double v = 3e-3;

    if (!inited) {
        const char *e = getenv("AEHI");

        v = e ? atof(e) : 3e-3;
        inited = 1;
    }
    return v;
}

static double ae_mid(void)
{
    static int inited = 0;
    static double v = 9.486832980505138e-04;

    if (!inited) {
        const char *e = getenv("AEMID");

        v = e ? atof(e) : 9.486832980505138e-04;   /* sqrt(3e-4*3e-3) = lock 287 */
        inited = 1;
    }
    return v;
}

/* 续训旁路（.ct）：LAG 的权重和它那组 Adam 矩不在主件里——BP_PUT 只搬十张
 * 权重表。段一短，每重启一次进程这两样就从初值重来，等于每段把攒下的通路和
 * 动量清零。单独存一份旁路，段末写、段初读：主件格式一个字节都不动，旧件照
 * 样读；旁路不存在就按初值起，和以前完全一致。 */
#define CT_MAGIC 0x31545443u   /* "CTT1" */
#define CT_LAGN (3 * BP_LAGD * BP_LAGN + 2 * BP_LAGD * BP_LAGD)
#define CT_AMN (BP_LAGD * BP_LAGN)

/* 盘上仍旧存 double（老 ckpt 照读），设备里已是 float：进出各转一道。 */
static int ct_write(const char *path, const mem_fx *dl, const bp_opt *am,
                    const bp_opt *av, long long step)
{
    bp_opt *fm;
    bp_opt *fv;
    size_t i;
    FILE *f = fopen(path, "wb");
    mem_fx *hl;
    double *hm;
    double *hv;
    unsigned int hd[5];
    int ok;

    if (f == NULL)
        return 0;
    hl = (mem_fx *)malloc((size_t)CT_LAGN * sizeof(mem_fx));
    hm = (double *)malloc((size_t)CT_AMN * sizeof(double));
    hv = (double *)malloc((size_t)CT_AMN * sizeof(double));
    if (hl == NULL || hm == NULL || hv == NULL) {
        if (hl) free(hl);
        if (hm) free(hm);
        if (hv) free(hv);
        fclose(f);
        return 0;
    }
    cudaMemcpy(hl, dl, (size_t)CT_LAGN * sizeof(mem_fx),
               cudaMemcpyDeviceToHost);
    fm = (bp_opt *)malloc((size_t)CT_AMN * sizeof(bp_opt));
    fv = (bp_opt *)malloc((size_t)CT_AMN * sizeof(bp_opt));
    if (fm != NULL && fv != NULL) {
        cudaMemcpy(fm, am, (size_t)CT_AMN * sizeof(bp_opt),
                   cudaMemcpyDeviceToHost);
        cudaMemcpy(fv, av, (size_t)CT_AMN * sizeof(bp_opt),
                   cudaMemcpyDeviceToHost);
        for (i = 0; i < (size_t)CT_AMN; i++) {
                hm[i] = (double)fm[i];
            hv[i] = (double)fv[i];
        }
    }
    if (fm) free(fm);
    if (fv) free(fv);
    hd[0] = CT_MAGIC;
    hd[1] = 1u;
    hd[2] = (unsigned int)(step & 0xffffffffLL);
    hd[3] = (unsigned int)((step >> 32) & 0xffffffffLL);
    hd[4] = (unsigned int)CT_LAGN;
    ok = fwrite(hd, sizeof(hd), 1, f) == 1 &&
         fwrite(hl, sizeof(mem_fx), (size_t)CT_LAGN, f) == (size_t)CT_LAGN &&
         fwrite(hm, sizeof(double), (size_t)CT_AMN, f) == (size_t)CT_AMN &&
         fwrite(hv, sizeof(double), (size_t)CT_AMN, f) == (size_t)CT_AMN;
    free(hl);
    free(hm);
    free(hv);
    fclose(f);
    return ok;
}

static int ct_read(const char *path, mem_fx *dl, bp_opt *am, bp_opt *av,
                   long long *step)
{
    bp_opt *fm;
    bp_opt *fv;
    size_t i;
    FILE *f = fopen(path, "rb");
    mem_fx *hl;
    double *hm;
    double *hv;
    unsigned int hd[5];
    int ok;

    if (f == NULL)
        return 0;
    hl = (mem_fx *)malloc((size_t)CT_LAGN * sizeof(mem_fx));
    hm = (double *)malloc((size_t)CT_AMN * sizeof(double));
    hv = (double *)malloc((size_t)CT_AMN * sizeof(double));
    if (hl == NULL || hm == NULL || hv == NULL) {
        if (hl) free(hl);
        if (hm) free(hm);
        if (hv) free(hv);
        fclose(f);
        return 0;
    }
    ok = fread(hd, sizeof(hd), 1, f) == 1 && hd[0] == CT_MAGIC &&
         hd[1] == 1u && (int)hd[4] == (int)CT_LAGN &&
         fread(hl, sizeof(mem_fx), (size_t)CT_LAGN, f) == (size_t)CT_LAGN &&
         fread(hm, sizeof(double), (size_t)CT_AMN, f) == (size_t)CT_AMN &&
         fread(hv, sizeof(double), (size_t)CT_AMN, f) == (size_t)CT_AMN;
    if (ok) {
        cudaMemcpy(dl, hl, (size_t)CT_LAGN * sizeof(mem_fx),
                   cudaMemcpyHostToDevice);
        fm = (bp_opt *)malloc((size_t)CT_AMN * sizeof(bp_opt));
        fv = (bp_opt *)malloc((size_t)CT_AMN * sizeof(bp_opt));
        if (fm != NULL && fv != NULL) {
            for (i = 0; i < (size_t)CT_AMN; i++) {
                fm[i] = (bp_opt)hm[i];
                fv[i] = (float)hv[i];
            }
            cudaMemcpy(am, fm, (size_t)CT_AMN * sizeof(bp_opt),
                       cudaMemcpyHostToDevice);
            cudaMemcpy(av, fv, (size_t)CT_AMN * sizeof(bp_opt),
                       cudaMemcpyHostToDevice);
        }
        if (fm) free(fm);
        if (fv) free(fv);
        if (step != NULL)
            *step = (long long)hd[2] | ((long long)hd[3] << 32);
    }
    free(hl);
    free(hm);
    free(hv);
    fclose(f);
    return ok;
}

/* ---- 多片语料：一个进程按顺序吃掉整条语料 ----------------------------------
 * argv[3] 可以是用 ',' 或 ';' 分隔的一串片路径。片按给出的顺序拼成一条连续的
 * 词元流：第 i 片从全局位置 cs_base[i] 开始，长度 cs_words[i]。
 * 一个窗口正好跨在片界上时，分两次读，拼进同一个 buf。
 * 这样片界不再是进程界：换片在同一进程里发生。                                */
#define CS_MAX 256
static FILE *cs_f[CS_MAX];
static long long cs_base[CS_MAX];
static long long cs_words[CS_MAX];
static int cs_n = 0;
static int cs_cur = 0;

static int cs_open(const char *list)
{
    char tmp[16384];
    char *p, *q, *e;
    long long acc = 0;

    cs_n = 0;
    cs_cur = 0;
    if (strlen(list) >= sizeof(tmp))
        return -1;
    strcpy(tmp, list);
    p = tmp;
    while (*p && cs_n < CS_MAX) {
        q = strchr(p, ',');
        if (q == NULL)
            q = strchr(p, ';');
        if (q != NULL)
            *q = 0;
        while (*p == ' ' || *p == '\t')
            p++;
        e = p + strlen(p);
        while (e > p && (e[-1] == ' ' || e[-1] == '\t'))
            *--e = 0;
        if (*p) {
            FILE *f = fopen(p, "rb");
            long long bytes;
            if (f == NULL) {
                fprintf(stderr, "no ids %s\n", p);
                return -1;
            }
            fseek(f, 0, SEEK_END);
            bytes = ftell(f);
            fseek(f, 0, SEEK_SET);
            cs_f[cs_n] = f;
            cs_base[cs_n] = acc;
            cs_words[cs_n] = bytes / 2;
            acc += bytes / 2;
            cs_n++;
        }
        if (q == NULL)
            break;
        p = q + 1;
    }
    return cs_n > 0 ? 0 : -1;
}

static void cs_close(void)
{
    int i;
    for (i = 0; i < cs_n; i++) {
        if (cs_f[i] != NULL)
            fclose(cs_f[i]);
        cs_f[i] = NULL;
    }
    cs_n = 0;
}

static long long cs_total(void)
{
    int i;
    long long t = 0;
    for (i = 0; i < cs_n; i++)
        t += cs_words[i];
    return t;
}

/* 读全局位置 pos 起的 nw 个词元；跨片界自动续读。越界返回 -1。 */
static int cs_read(long long pos, unsigned short *buf, long long nw)
{
    long long have = 0;

    if (cs_n <= 0)
        return -1;
    while (cs_cur + 1 < cs_n && pos >= cs_base[cs_cur] + cs_words[cs_cur])
        cs_cur++;
    while (cs_cur > 0 && pos < cs_base[cs_cur])
        cs_cur--;
    while (have < nw) {
        long long at = pos + have;
        long long loc, room;

        if (cs_cur >= cs_n)
            return -1;
        if (at >= cs_base[cs_cur] + cs_words[cs_cur] ||
            at < cs_base[cs_cur]) {
            int i = cs_cur;

            for (i = 0; i < cs_n; i++)
                if (at >= cs_base[i] && at < cs_base[i] + cs_words[i]) {
                    cs_cur = i;
                    break;
                }
            if (i >= cs_n)
                return -1;
            continue;
        }
        loc = at - cs_base[cs_cur];
        room = cs_base[cs_cur] + cs_words[cs_cur] - at;
        if (room > nw - have)
            room = nw - have;
        if (fseek(cs_f[cs_cur], loc * 2, SEEK_SET) != 0)
            return -1;
        if (fread(buf + have, 2, (size_t)room, cs_f[cs_cur]) != (size_t)room)
            return -1;
        have += room;
        if (have < nw)
            cs_cur++;
    }
    return 0;
}

/*
 * ---------------- 通用 transformer 层的两个基础算子 ----------------
 *
 * 先求对，不求快：朴素实现，每线程算一个输出格。tile 版等对拍过了再换——
 * tile 一旦下标错是静默错算，对拍看不出来，只能看到 loss 不对。
 */

/*
 * 256 线程的确定性归约：warp 内 shuffle，warp 之间经 shared。
 * 不用 atomicAdd —— 浮点 atomic 的加法顺序每次不同，前向结果会抖，
 * 训练就不可复现了（实测同一份权重跑四次数值差分，rel 在 2e-3~5e-3 之间漂）。
 */
__device__ __forceinline__ float tf_red256(float v)
{
    __shared__ float ws[8];
    int t = threadIdx.x, o;

    for (o = 16; o > 0; o >>= 1) v += __shfl_down_sync(0xffffffffu, v, o);
    if ((t & 31) == 0) ws[t >> 5] = v;
    __syncthreads();
    if (t < 8) {
        v = ws[t];
        for (o = 4; o > 0; o >>= 1) v += __shfl_down_sync(0xffu, v, o);
        if (t == 0) ws[0] = v;
    }
    __syncthreads();
    return ws[0];
}

/* 一行 LN：y[i][d] = (x[i][d]-mu)/sqrt(var+eps) * w[d] + b[d]，eps 与 bs_lnorm 同为 1e-5。 */
__global__ void k_tf_ln(const float *x, const float *w, const float *b,
                        float *y, int D)
{
    int i = blockIdx.x, t = threadIdx.x, nt = blockDim.x;
    const float *xi = x + (size_t)i * D;
    float *yi = y + (size_t)i * D;
    float acc, mu, inv;
    int d;

    for (acc = 0.0f, d = t; d < D; d += nt) acc += xi[d];
    mu = tf_red256(acc) / (float)D;
    for (acc = 0.0f, d = t; d < D; d += nt) { float v = xi[d] - mu; acc += v * v; }
    inv = rsqrtf(tf_red256(acc) / (float)D + 1e-5f);
    for (d = t; d < D; d += nt)
        yi[d] = (xi[d] - mu) * inv * w[d] + b[d];
}

/* out[i][o] = sum_k src[i][k] * W[k][o] + (has_b ? b[o] : 0)。W 按 [kw,ow] 行主序，与 bs_mm 同序。
 * 形参不叫 IN/OUT：Windows 的 sal.h 把它们定义成空宏，用了会报"expected an expression"。 */
/*
 * 分块矩阵乘加：dst = src(kw) × w(kw×ow) + b。
 * 每格一个线程的朴素版实测只有 1 GFLOP/s 量级（600 窗 80 秒），这里按 16×16
 * 走 shared 分块：每块一次 global 读、块内复用 16 次。
 */
/* 分块边长。16 时 K 维每 16 步一次 __syncthreads，kw=3072 要走 192 次屏障，
 * 实测只有 1.1 TFLOPS（为 FP32 峰值的 5.8%）。曾试 32：块内 1024 线程把 SM
 * 占满，并发块数掉一半，576 窗反而从 5462 ms 变成 6225 ms，退回 16。 */
#define TF_TS 16
__global__ void k_tf_mm(const float *src, const float *w, const float *b,
                        float *dst, int rows, int kw, int ow, int has_b)
{
    __shared__ float sa[TF_TS][TF_TS];
    __shared__ float sw[TF_TS][TF_TS + 1];
    int tx = threadIdx.x, ty = threadIdx.y;
    int r = blockIdx.y * TF_TS + ty;
    int c = blockIdx.x * TF_TS + tx;
    float s = 0.0f;
    int t0, kk;

    for (t0 = 0; t0 < kw; t0 += TF_TS) {
        sa[ty][tx] = (r < rows && t0 + tx < kw) ?
                     src[(size_t)r * kw + t0 + tx] : 0.0f;
        sw[ty][tx] = (c < ow && t0 + ty < kw) ?
                     w[(size_t)(t0 + ty) * ow + c] : 0.0f;
        __syncthreads();
        for (kk = 0; kk < TF_TS; kk++)
            s += sa[ty][kk] * sw[kk][tx];
        __syncthreads();
    }
    if (r < rows && c < ow)
        dst[(size_t)r * ow + c] = has_b ? s + b[c] : s;
}

/*
 * 前向矩阵乘的张量核版。A800 的 TF32 峰值 156 TFLOPS，FP32 只有 19.5，
 * 而上面对照实测只跑到 1.1 TFLOPS（FP32 峰值的 5.8%）：K 维每 16 步一次
 * __syncthreads，kw=3072 要撞 192 次屏障。这里一个 warp 算一个 16x16 输出块，
 * 用 mma_sync 直接吃 TF32，K 步 8，中间不再落共享内存。
 *
 * 约束：kw 必须是 8 的倍数（768/1024/2304/3072 都满足），rows 与 ow 由 16
 * 对齐（本文件里 rows 是 nwin*BP_CTX，ow 是 D/3D/FF/OUT，全部 16 对齐）。
 * 越界 tile 整个 warp 提前返回，不会读写到分配外。
 * 偏置在 store 之后由同一 warp 补 256 个元素，不再起第二个 kernel。
 */
__global__ void k_tf_mm_wmma(const float *src, const float *w, const float *b,
                             float *dst, int rows, int kw, int ow, int has_b)
{
#if defined(__CUDA_ARCH__) && __CUDA_ARCH__ >= 800
    using namespace nvcuda;
    {
        const int wz = (int)(threadIdx.x >> 5);
        const int ty = wz >> 1, tx = wz & 1;
        const int r0 = ((int)blockIdx.y * 2 + ty) * 16;
        const int c0 = ((int)blockIdx.x * 2 + tx) * 16;
        wmma::fragment<wmma::accumulator, 16, 16, 8, float> fc;
        wmma::fragment<wmma::matrix_a, 16, 16, 8, wmma::precision::tf32, wmma::row_major> fa;
        wmma::fragment<wmma::matrix_b, 16, 16, 8, wmma::precision::tf32, wmma::row_major> fb;
        int t0;

        if (r0 >= rows || c0 >= ow)
            return;
        wmma::fill_fragment(fc, 0.0f);
        for (t0 = 0; t0 < kw; t0 += 8) {
            wmma::load_matrix_sync(fa, src + (size_t)r0 * kw + t0, kw);
            wmma::load_matrix_sync(fb, w + (size_t)t0 * ow + c0, ow);
            wmma::mma_sync(fc, fa, fb, fc);
        }
        wmma::store_matrix_sync(dst + (size_t)r0 * ow + c0, fc, ow, wmma::mem_row_major);
        __syncwarp();
        if (has_b) {
            const int lane = (int)(threadIdx.x & 31);
            int e;

            for (e = lane; e < 256; e += 32)
                dst[(size_t)(r0 + (e >> 4)) * ow + c0 + (e & 15)] += b[c0 + (e & 15)];
        }
    }
#else
    /* 非 sm_80 回退：按标量块算，只为能在旧卡上起来，不追性能。 */
    {
        int i, j;

        for (i = (int)blockIdx.y * 16 + (int)threadIdx.y; i < rows; i += (int)gridDim.y * 16)
            for (j = (int)blockIdx.x * 16 + (int)threadIdx.x; j < ow; j += (int)gridDim.x * 16) {
                int k0;
                float s = 0.0f;

                for (k0 = 0; k0 < kw; k0++)
                    s += src[(size_t)i * kw + k0] * w[(size_t)k0 * ow + j];
                dst[(size_t)i * ow + j] = has_b ? s + b[j] : s;
            }
    }
#endif
}

/* GELU，tanh 近似，与 bs_gelu（lang.c:1298）同式，原地。 */
__global__ void k_tf_gelu(float *x, int cnt)
{
    long i = (long)blockIdx.x * (long)blockDim.x + (long)threadIdx.x;

    if (i >= cnt)
        return;
    {
        float v = x[i];

        x[i] = 0.5f * v * (1.0f + tanhf(0.7978845608f * (v + 0.044715f * v * v * v)));
    }
}

/*
 * 因果自注意力。qkv 是融合的 [n, 3D]（Q|K|V 各 D 列，与 c_attn 的拼法一致），
 * 输出 o 是 [n, D]，att 存 softmax 概率 [n, nh, n]（反向要用）。
 * 按头 nh 切，dh = D/nh。一个 block 管 (行 i, 头 h)，blockDim 取 dh
 * （须为 2 的幂且 =< 1024）。缩放 1/sqrt(dh)，softmax 只对 j =< i。
 */
__global__ void k_tf_attn(const float *qkv, float *o, float *att,
                          int n, int D, int nh)
{
    __shared__ float red[1024];
    __shared__ float lg[AE_CTX_MAX];
    int h = blockIdx.x % nh;
    int i = blockIdx.x / nh;
    int dh = D / nh;
    int qs = 3 * D;
    int off = h * dh;
    int t = threadIdx.x;
    int j, st, base, m;
    float mxv;

    /*
     * 一行一批时 n 是若干窗拼起来的：注意力只在本文里做，j 的范围是
     * [base, i]，base 是本窗第一行。lg 用窗内相对下标，长度不超过 BP_CTX。
     */
    base = (i / (int)BP_CTX) * (int)BP_CTX;
    m = i - base;
    for (j = 0; j <= m; j++) {
        red[t] = qkv[(size_t)i * qs + off + t] *
                 qkv[(size_t)(base + j) * qs + D + off + t];
        __syncthreads();
        for (st = dh / 2; st > 0; st >>= 1) {
            if (t < st)
                red[t] += red[t + st];
            __syncthreads();
        }
        lg[j] = red[0] * rsqrtf((float)dh);
        __syncthreads();
    }
    /*
     * 下面这段 softmax 只读 lg、把概率算在寄存器里。
     *
     * 原来是就地改 lg（lg[j] = expf(lg[j] - mxv)，再除以 sum），而这一段是
     * 全部 64 个线程一起跑的：某个线程刚把 lg[j] 改写成概率，另一个线程才读到
     * 它并再 expf 一次，概率就变成 exp(exp(...)) 量级。参数量小时看不出来，
     * 但同一窗同一批跑三遍损失能差 9.10 / 9.97 / 10.41——注意力输出自己就没
     * 定数，组批之间更是没法对拍（wins>1 的"损失不等价"有一部分就是它）。
     */
    mxv = -1e30f;
    for (j = 0; j <= m; j++)
        if (lg[j] > mxv) mxv = lg[j];
    {
        float sum = 0.0f;

        for (j = 0; j <= m; j++)
            sum += __expf(lg[j] - mxv);
        if (t == 0)
            for (j = 0; j <= m; j++)
                att[(size_t)i * nh * n + (size_t)h * n + (size_t)base + j] =
                    __expf(lg[j] - mxv) / sum;
        {
            float acc = 0.0f;

            for (j = 0; j <= m; j++)
                acc += (__expf(lg[j] - mxv) / sum) *
                       qkv[(size_t)(base + j) * qs + 2 * D + off + t];
            o[(size_t)i * D + off + t] = acc;
        }
    }
}

/* 原地加：x += y。 */
__global__ void k_tf_add(float *x, const float *y, int cnt)
{
    long i = (long)blockIdx.x * (long)blockDim.x + (long)threadIdx.x;

    if (i < cnt)
        x[i] += y[i];
}

/* host 侧一个矩阵乘加的发射，省得每处都写估算 grid。 */
static void tf_mm(const float *a, const float *w, const float *b, float *o,
                  int rows, int kw, int ow)
{
    dim3 g((unsigned)((ow + 31) / 32), (unsigned)((rows + 31) / 32));

    k_tf_mm_wmma<<<g, 128>>>(a, w, b, o, rows, kw, ow, 1);
}

/* 一层前向/反向要用的中间量。按 batch 量，n 小则很便宜。 */
struct tf_cach {
    float *x0;   /* n*D：进层时的 x（LN1 的输入） */
    float *x1;   /* n*D：第一段残差之后（LN2 的输入） */
    float *h1;   /* n*D：LN1 输出 */
    float *h2;   /* n*D：LN2 输出 */
    float *qkv;  /* n*3D：融合 QKV */
    float *ao;   /* n*D：注意力输出 */
    float *mo;   /* n*D：注意力投影后（残差前） */
    float *ff;   /* n*FF：GELU 之前 */
    float *ga;   /* n*FF：GELU 之后 */
    float *m2;   /* n*D：前馈输出（残差前） */
    float *att;  /* n*nh*n：softmax 概率 */
    float *dat;  /* n*nh*n：softmax 之后的 dS，给无冲突的 dk/dv 用 */
    int *sel;    /* BP_SK：本批点亮的 FF 通道（并集），只在 g_spk>0 时用 */
    float *dffk; /* n*BP_SK：只在这几条通道上的 dFF，稀疏反传的入口 */
    int nsel;    /* 点亮了几条；0 = 稠密，走原来的 tf_mm 那一套 */
};

/* 点亮几条 FF 通道（0 = 稠密）。由 argv[14] 的 spk 同步过来，训练与评测同一个数。 */
static int g_tf_sk = 0;
__global__ void k_tf_gate(const float *ga, int n, int FF, int k, int *sel);

/*
 * 一层前向，pre-LN 残差，x 原地更新。
 * 层内次序只认 transformer 定义，不认识任何模型的 c_attn/c_proj 拼法——
 * 那些已经在装载时消化掉了。
 */
static void tf_layer_fwd(const struct bp_dev_tf_lay *ly, float *x, int n,
                         int D, int FF, int nh, struct tf_cach *c)
{
    size_t nb = (size_t)n * D * sizeof(float);

    cudaMemcpy(c->x0, x, nb, cudaMemcpyDeviceToDevice);
    k_tf_ln<<<n, 256>>>(x, ly->ln1w, ly->ln1b, c->h1, D);
    tf_mm(c->h1, ly->wqkv, ly->bqkv, c->qkv, n, D, 3 * D);
    k_tf_attn<<<n * nh, D / nh>>>(c->qkv, c->ao, c->att, n, D, nh);
    tf_mm(c->ao, ly->wo, ly->bo, c->mo, n, D, D);
    k_tf_add<<<(unsigned)((n * D + 255) / 256), 256>>>(x, c->mo, n * D);
    cudaMemcpy(c->x1, x, nb, cudaMemcpyDeviceToDevice);
    k_tf_ln<<<n, 256>>>(x, ly->ln2w, ly->ln2b, c->h2, D);
    tf_mm(c->h2, ly->wf1, ly->bf1, c->ff, n, D, FF);
    cudaMemcpy(c->ga, c->ff, (size_t)n * FF * sizeof(float), cudaMemcpyDeviceToDevice);
    k_tf_gelu<<<(unsigned)((n * FF + 255) / 256), 256>>>(c->ga, n * FF);
    /* 选道：点亮本批的 k 条 FF 通道。前向仍全算——选道要看全量 |ga| 才准；
     * 省下来的是反向那一侧（dFF/w1/w2/dh2 都只在这几条上算）。 */
    if (g_tf_sk > 0) {
        int kk = g_tf_sk > (int)BP_SK ? (int)BP_SK : g_tf_sk;

        k_tf_gate<<<1, 256, (size_t)FF * sizeof(float)>>>(c->ga, n, FF, kk, c->sel);
        c->nsel = kk;
    } else {
        c->nsel = 0;
    }
    tf_mm(c->ga, ly->wf2, ly->bf2, c->m2, n, FF, D);
    k_tf_add<<<(unsigned)((n * D + 255) / 256), 256>>>(x, c->m2, n * D);
}

/* ================= 反向 ================= */

/*
 * da 的张量核版：da[i][k] = sum_o dy[i][o] * W[k][o]。
 *
 * 原来 k_tf_mm_da 一格一线程、沿 o 全量扫，一窗一层要读 (rows×kw) 行 dy 与 W，
 * 12 层四步合计几十 GB，实测反传 106 ms/窗。这里按 32×32 输出块做，W 视为
 * [kw, ow] 的转置，用 col_major 直接读，K 步 8 走 mma_sync。
 * 约束：kw、kw 维输出块 16 对齐，ow（K 维）8 对齐。
 */
__global__ void k_tf_mm_da_w(const float *dy, const float *w, float *da,
                             int rows, int kw, int ow)
{
#if defined(__CUDA_ARCH__) && __CUDA_ARCH__ >= 800
    using namespace nvcuda;
    {
        const int wz = (int)(threadIdx.x >> 5);
        const int ty = wz >> 1, tx = wz & 1;
        const int r0 = ((int)blockIdx.y * 2 + ty) * 16;
        const int c0 = ((int)blockIdx.x * 2 + tx) * 16;
        wmma::fragment<wmma::accumulator, 16, 16, 8, float> fc;
        wmma::fragment<wmma::matrix_a, 16, 16, 8, wmma::precision::tf32, wmma::row_major> fa;
        wmma::fragment<wmma::matrix_b, 16, 16, 8, wmma::precision::tf32, wmma::col_major> fb;
        int t0;

        if (r0 >= rows || c0 >= kw)
            return;
        wmma::fill_fragment(fc, 0.0f);
        for (t0 = 0; t0 < ow; t0 += 8) {
            wmma::load_matrix_sync(fa, dy + (size_t)r0 * ow + t0, ow);
            wmma::load_matrix_sync(fb, w + (size_t)c0 * ow + t0, ow);
            wmma::mma_sync(fc, fa, fb, fc);
        }
        wmma::store_matrix_sync(da + (size_t)r0 * kw + c0, fc, kw, wmma::mem_row_major);
    }
#else
    {
        /* 非 sm_80：同一份发射按步长扫完，只为结果正确，不追性能。 */
        const long tot = (long)rows * kw;
        const long stride = (long)gridDim.x * gridDim.y * blockDim.x;
        long idx = ((long)blockIdx.y * gridDim.x + blockIdx.x) * blockDim.x + threadIdx.x;

        for (; idx < tot; idx += stride) {
            int i = (int)(idx / kw), k = (int)(idx % kw), o;
            float s = 0.0f;

            for (o = 0; o < ow; o++)
                s += dy[(size_t)i * ow + o] * w[(size_t)k * ow + o];
            da[idx] = s;
        }
    }
#endif
}

/*
 * dw 的张量核版：dw[k][o] += sum_i a[i][k] * dy[i][o]。
 * A 用 col_major 读成 a 的转置（K 维是行号 i），累加器先从 dw 预载，算完存回，
 * 因此是累加语义，与原来 k_tf_mm_dw 的 += 一致。
 * 约束：kw、ow 16 对齐，rows（K 维）8 对齐。
 */
__global__ void k_tf_mm_dw_w(const float *a, const float *dy, float *dw,
                             int rows, int kw, int ow)
{
#if defined(__CUDA_ARCH__) && __CUDA_ARCH__ >= 800
    using namespace nvcuda;
    {
        const int wz = (int)(threadIdx.x >> 5);
        const int ty = wz >> 1, tx = wz & 1;
        const int r0 = ((int)blockIdx.y * 2 + ty) * 16;
        const int c0 = ((int)blockIdx.x * 2 + tx) * 16;
        wmma::fragment<wmma::accumulator, 16, 16, 8, float> fc;
        wmma::fragment<wmma::matrix_a, 16, 16, 8, wmma::precision::tf32, wmma::col_major> fa;
        wmma::fragment<wmma::matrix_b, 16, 16, 8, wmma::precision::tf32, wmma::row_major> fb;
        int t0;

        if (r0 >= kw || c0 >= ow)
            return;
        wmma::load_matrix_sync(fc, dw + (size_t)r0 * ow + c0, ow, wmma::mem_row_major);
        for (t0 = 0; t0 < rows; t0 += 8) {
            wmma::load_matrix_sync(fa, a + (size_t)t0 * kw + r0, kw);
            wmma::load_matrix_sync(fb, dy + (size_t)t0 * ow + c0, ow);
            wmma::mma_sync(fc, fa, fb, fc);
        }
        wmma::store_matrix_sync(dw + (size_t)r0 * ow + c0, fc, ow, wmma::mem_row_major);
    }
#else
    {
        const long tot = (long)kw * ow;
        const long stride = (long)gridDim.x * gridDim.y * blockDim.x;
        long idx = ((long)blockIdx.y * gridDim.x + blockIdx.x) * blockDim.x + threadIdx.x;

        for (; idx < tot; idx += stride) {
            int k = (int)(idx / ow), o = (int)(idx % ow), i;
            float s = 0.0f;

            for (i = 0; i < rows; i++)
                s += a[(size_t)i * kw + k] * dy[(size_t)i * ow + o];
            dw[idx] += s;
        }
    }
#endif
}

/* da[i][k] = sum_o dy[i][o] * W[k][o]，W 仍按 [kw,ow] 行主序。 */

__global__ void k_tf_mm_da(const float *dy, const float *w, float *da,
                           int rows, int kw, int ow)
{
    long idx = (long)blockIdx.x * (long)blockDim.x + (long)threadIdx.x;
    int i, k, o;
    float s;

    if (idx >= (long)rows * kw)
        return;
    i = (int)(idx / kw);
    k = (int)(idx % kw);
    s = 0.0f;
    for (o = 0; o < ow; o++)
        s += dy[(size_t)i * ow + o] * w[(size_t)k * ow + o];
    da[idx] = s;
}

/* dw[k][o] += sum_i a[i][k] * dy[i][o]。一格一线程，不跨块冲突。 */
__global__ void k_tf_mm_dw(const float *a, const float *dy, float *dw,
                           int rows, int kw, int ow)
{
    long idx = (long)blockIdx.x * (long)blockDim.x + (long)threadIdx.x;
    int k, o, i;
    float s;

    if (idx >= (long)kw * ow)
        return;
    k = (int)(idx / ow);
    o = (int)(idx % ow);
    s = 0.0f;
    for (i = 0; i < rows; i++)
        s += a[(size_t)i * kw + k] * dy[(size_t)i * ow + o];
    dw[idx] += s;
}

/* db[o] += sum_i dy[i][o]。 */
__global__ void k_tf_mm_db(const float *dy, float *db, int rows, int ow)
{
    long o = (long)blockIdx.x * (long)blockDim.x + (long)threadIdx.x;
    int i;
    float s;

    if (o >= ow)
        return;
    s = 0.0f;
    for (i = 0; i < rows; i++)
        s += dy[(size_t)i * ow + o];
    db[o] += s;
}

/* GELU 反向：v 是 GELU 的输入，dy 是对输出的梯度，与 bs_gelu_d 同式。 */
__global__ void k_tf_gelu_bwd(const float *v, const float *dy, float *dx, int cnt)
{
    long i = (long)blockIdx.x * (long)blockDim.x + (long)threadIdx.x;

    if (i >= cnt)
        return;
    {
        const float c = 0.7978845608f;
        float x = v[i];
        float t = tanhf(c * (x + 0.044715f * x * x * x));
        float g = 0.5f * (1.0f + t)
                + 0.5f * x * (1.0f - t * t) * c * (1.0f + 3.0f * 0.044715f * x * x);

        dx[i] = dy[i] * g;
    }
}

/* ================= FFN 的选道与稀疏反向（只算被点亮的那几条通道） =============
 *
 * docs/learn-step.md:65-101 的结论：前向自己稀疏不改吞吐，它让 dh 只在少数通道
 * 非零；真少算在反向——w1/w2 的梯度、dh2 的 K 维，都只需在这几条通道上算。
 * 这里按整批列能量（各窗 |ga| 之和）取前 k 条，整批共用一张表：同一批内累加
 * 次序固定，结果可复现，不靠 atomic 浮点。k = 0 时退回稠密，走原 tf_mm 那一套。
 */

/* 选道：列能量 = sum_i |ga[i][j]|，取前 k，写进 sel。 */
__global__ void k_tf_gate(const float *ga, int n, int FF, int k, int *sel)
{
    extern __shared__ float en[];
    int w = (int)blockDim.x;
    int j, t;

    for (j = (int)threadIdx.x; j < FF; j += w) {
        float s = 0.0f;
        int i;

        for (i = 0; i < n; i++)
            s += fabsf(ga[(size_t)i * FF + j]);
        en[j] = s;
    }
    __syncthreads();
    if (threadIdx.x == 0) {
        for (t = 0; t < k; t++) {
            int bi = 0;
            float bv = -1.0f;
            int m;

            for (m = 0; m < FF; m++) {
                if (en[m] > bv) {
                    bv = en[m];
                    bi = m;
                }
            }
            sel[t] = bi;
            en[bi] = -1.0f;
        }
    }
}

/* dFF 只算选中的 k 条：dffk[i][jj] = (dy_i · wf2[col]) * gelu'(ff[i][col])。 */
__global__ void k_tf_dffk(const float *dy, const float *wf2, const float *ff,
                          const int *sel, float *dffk, int n, int D, int FF, int K)
{
    long g = (long)blockIdx.x * (long)blockDim.x + (long)threadIdx.x;

    if (g >= (long)n * K)
        return;
    {
        const float c = 0.7978845608f;
        int i = (int)(g / K), jj = (int)(g % K);
        int col = sel[jj];
        const float *dv = dy + (size_t)i * D;
        const float *wv = wf2 + (size_t)col * D;
        float s = 0.0f;
        float x = ff[(size_t)i * FF + col];
        float th = tanhf(c * (x + 0.044715f * x * x * x));
        float gl = 0.5f * (1.0f + th)
                 + 0.5f * x * (1.0f - th * th) * c * (1.0f + 3.0f * 0.044715f * x * x);
        int t;

        for (t = 0; t < D; t++)
            s += dv[t] * wv[t];
        dffk[(size_t)i * K + jj] = s * gl;
    }
}

/* dW2 只写选中的 k 行：gw2[col][d] = sum_i ga[i][col] * dy[i][d]。 */
__global__ void k_tf_dw2k(const float *ga, const float *dy, float *gw2,
                          const int *sel, int n, int FF, int D, int K)
{
    long g = (long)blockIdx.x * (long)blockDim.x + (long)threadIdx.x;

    if (g >= (long)K * D)
        return;
    {
        int jj = (int)(g / D), d = (int)(g % D);
        int col = sel[jj];
        float s = 0.0f;
        int i;

        for (i = 0; i < n; i++)
            s += ga[(size_t)i * FF + col] * dy[(size_t)i * D + d];
        gw2[(size_t)col * D + d] = s;
    }
}

/* dW1 只写选中的 k 列；bf1 同理只在这 k 列上。 */
__global__ void k_tf_dw1k(const float *h2, const float *dffk, float *gw1,
                          const int *sel, int n, int D, int FF, int K)
{
    long g = (long)blockIdx.x * (long)blockDim.x + (long)threadIdx.x;

    if (g >= (long)D * K)
        return;
    {
        int d = (int)(g / K), jj = (int)(g % K);
        int col = sel[jj];
        float s = 0.0f;
        int i;

        for (i = 0; i < n; i++)
            s += h2[(size_t)i * D + d] * dffk[(size_t)i * K + jj];
        gw1[(size_t)d * FF + col] = s;
    }
}

/* dh2 的 K 维只剩这 k 条：dh2[i][d] = sum_jj dffk[i][jj] * wf1[d][col]。 */
__global__ void k_tf_dh2k(const float *dffk, const float *wf1, float *dh2,
                          const int *sel, int n, int D, int FF, int K)
{
    long g = (long)blockIdx.x * (long)blockDim.x + (long)threadIdx.x;

    if (g >= (long)n * D)
        return;
    {
        int i = (int)(g / D), d = (int)(g % D);
        float s = 0.0f;
        int jj;

        for (jj = 0; jj < K; jj++)
            s += dffk[(size_t)i * K + jj] * wf1[(size_t)d * FF + sel[jj]];
        dh2[(size_t)i * D + d] = s;
    }
}

/* bf1 同样只在这 k 列上：gw[col] = sum_i dffk[i][jj]。 */
__global__ void k_tf_db1k(const float *dffk, float *gw, const int *sel, int n, int K)
{
    long g = (long)blockIdx.x * (long)blockDim.x + (long)threadIdx.x;

    if (g >= (long)K)
        return;
    {
        int jj = (int)g;
        int col = sel[jj];
        float s = 0.0f;
        int i;

        for (i = 0; i < n; i++)
            s += dffk[(size_t)i * K + jj];
        gw[col] = s;
    }
}

/*
 * LayerNorm 反向，只算 dx。
 * xhat = (x-mu)*rs，dx = rs*(dy*w - mean(dy*w) - xhat*mean(dy*w*xhat))。
 * dw/db 不在这里做：跨行 atomicAdd 的浮点加法顺序每次不同，梯度会漂，
 * 交给下面的 k_tf_ln_dwb（一 d 一线程，行序固定）。
 */
__global__ void k_tf_ln_bwd(const float *dy, const float *x, const float *w,
                            float *dx, int D)
{
    __shared__ float red[256];
    int i = blockIdx.x;
    int t = threadIdx.x;
    int nt = blockDim.x;
    const float *xr = x + (size_t)i * D;
    const float *dyr = dy + (size_t)i * D;
    float *dxr = dx + (size_t)i * D;
    float s1, s2, mu, var, rs;
    int d, st;

    s1 = 0.0f;
    for (d = t; d < D; d += nt) s1 += xr[d];
    red[t] = s1;
    __syncthreads();
    for (st = nt / 2; st > 0; st >>= 1) {
        if (t < st) red[t] += red[t + st];
        __syncthreads();
    }
    mu = red[0] / (float)D;
    s2 = 0.0f;
    for (d = t; d < D; d += nt) { float u = xr[d] - mu; s2 += u * u; }
    red[t] = s2;
    __syncthreads();
    for (st = nt / 2; st > 0; st >>= 1) {
        if (t < st) red[t] += red[t + st];
        __syncthreads();
    }
    var = red[0] / (float)D;
    rs = rsqrtf(var + 1e-5f);
    s1 = 0.0f;
    s2 = 0.0f;
    for (d = t; d < D; d += nt) {
        float dyh = dyr[d] * w[d];
        float xh = (xr[d] - mu) * rs;

        s1 += dyh;
        s2 += dyh * xh;
    }
    red[t] = s1;
    __syncthreads();
    for (st = nt / 2; st > 0; st >>= 1) {
        if (t < st) red[t] += red[t + st];
        __syncthreads();
    }
    s1 = red[0];
    __syncthreads();
    red[t] = s2;
    __syncthreads();
    for (st = nt / 2; st > 0; st >>= 1) {
        if (t < st) red[t] += red[t + st];
        __syncthreads();
    }
    s2 = red[0];
    for (d = t; d < D; d += nt) {
        float dyh = dyr[d] * w[d];
        float xh = (xr[d] - mu) * rs;

        dxr[d] = (dyh - (s1 + xh * s2) / (float)D) * rs;
    }
}

/*
 * LayerNorm 的 dw/db，一 d 一线程：同一个 d 遍历全部 n 行，加的顺序固定，
 * 结果可复现。代价是重算每行的 mu/rs —— n 是 batch，很小。
 */
__global__ void k_tf_ln_dwb(const float *dy, const float *x, const float *w,
                            int n, int D, float *dw, float *db)
{
    int d = blockIdx.x * blockDim.x + threadIdx.x;
    float aw = 0.0f, ab = 0.0f;
    int i, k;

    if (d >= D)
        return;
    for (i = 0; i < n; i++) {
        const float *xi = x + (size_t)i * D;
        float mu = 0.0f, v2 = 0.0f, rs, xh;

        for (k = 0; k < D; k++) mu += xi[k];
        mu /= (float)D;
        for (k = 0; k < D; k++) { float u = xi[k] - mu; v2 += u * u; }
        rs = rsqrtf(v2 / (float)D + 1e-5f);
        xh = (xi[d] - mu) * rs;
        aw += dy[(size_t)i * D + d] * xh;
        ab += dy[(size_t)i * D + d];
    }
    dw[d] = aw;
    db[d] = ab;
}

/*
 * 注意力反向。att 是前向存的 softmax 概率 [n, nh, n]。
 * dqkv 是融合 [n,3D]，进来前须清零；dq 只有本行写，dk/dv 跨行累加。
 */
__global__ void k_tf_attn_bwd(const float *qkv, const float *att, const float *dy,
                              float *dqkv, int n, int D, int nh)
{
    __shared__ float red[1024];
    __shared__ float lg[AE_CTX_MAX];
    int h = blockIdx.x % nh;
    int i = blockIdx.x / nh;
    int dh = D / nh;
    int qs = 3 * D;
    int off = h * dh;
    int t = threadIdx.x;
    int j, st, base, m;
    float scale = rsqrtf((float)dh);
    float sum = 0.0f;
    const float *p;

    /* 同前向：注意力只在本文里做，j 的范围是 [base, i]，p 也从 base 起。 */
    base = (i / (int)BP_CTX) * (int)BP_CTX;
    m = i - base;
    p = att + (size_t)i * nh * n + (size_t)h * n + (size_t)base;

    for (j = 0; j <= m; j++) {
        red[t] = dy[(size_t)i * D + off + t] *
                 qkv[(size_t)(base + j) * qs + 2 * D + off + t];
        __syncthreads();
        for (st = dh / 2; st > 0; st >>= 1) {
            if (t < st) red[t] += red[t + st];
            __syncthreads();
        }
        lg[j] = red[0];
        __syncthreads();
    }
    for (j = 0; j <= m; j++) sum += p[j] * lg[j];
    for (j = 0; j <= m; j++) {
        float dl = p[j] * (lg[j] - sum) * scale;
        float pj = p[j];
        float qv = qkv[(size_t)i * qs + off + t];
        float kv = qkv[(size_t)(base + j) * qs + D + off + t];
        float dvv = dy[(size_t)i * D + off + t];

        atomicAdd(&dqkv[(size_t)i * qs + off + t], dl * kv);
        atomicAdd(&dqkv[(size_t)(base + j) * qs + D + off + t], dl * qv);
        atomicAdd(&dqkv[(size_t)(base + j) * qs + 2 * D + off + t], pj * dvv);
    }
}

/*
 * 注意力反向，拆成两个互不冲突的核。
 *
 * 原来一个块里 64 个位置共用同一份 dqkv 做 atomicAdd，同一格会被 64 个块抢写，
 * 一窗约九百万次冲突——实测反传 109ms，前向只有 8ms，几乎全是这里的代价。
 * 现在：按行独占写 dq（顺手把 dS 落到 dat），再按列独占写 dk/dv。
 */
__global__ void k_tf_attn_dq(const float *qkv, const float *att, const float *dy,
                             float *dqkv, float *dat, int n, int D, int nh)
{
    __shared__ float red[1024];
    __shared__ float lg[AE_CTX_MAX];
    int h = blockIdx.x % nh;
    int i = blockIdx.x / nh;
    int dh = D / nh;
    int qs = 3 * D;
    int off = h * dh;
    int t = threadIdx.x;
    int j, st, base, m;
    float scale = rsqrtf((float)dh);
    float sum = 0.0f, acc = 0.0f;
    const float *p;
    float *ds;

    base = (i / (int)BP_CTX) * (int)BP_CTX;
    m = i - base;
    p = att + (size_t)i * nh * n + (size_t)h * n + (size_t)base;
    ds = dat + (size_t)i * nh * n + (size_t)h * n + (size_t)base;

    for (j = 0; j <= m; j++) {
        red[t] = dy[(size_t)i * D + off + t] *
                 qkv[(size_t)(base + j) * qs + 2 * D + off + t];
        __syncthreads();
        for (st = dh / 2; st > 0; st >>= 1) {
            if (t < st)
                red[t] += red[t + st];
            __syncthreads();
        }
        lg[j] = red[0];
        __syncthreads();
    }
    for (j = 0; j <= m; j++)
        sum += p[j] * lg[j];
    for (j = 0; j <= m; j++) {
        float dl = p[j] * (lg[j] - sum) * scale;

        if (t == 0)
            ds[j] = dl;
        acc += dl * qkv[(size_t)(base + j) * qs + D + off + t];
    }
    dqkv[(size_t)i * qs + off + t] = acc;
}

/* dk/dv：按列独占写，跨行的 dS 直接读 dat，不重算 softmax。 */
__global__ void k_tf_attn_dkv(const float *qkv, const float *att, const float *dy,
                              float *dqkv, const float *dat, int n, int D, int nh)
{
    int h = blockIdx.x % nh;
    int jr = blockIdx.x / nh;
    int dh = D / nh;
    int qs = 3 * D;
    int off = h * dh;
    int t = threadIdx.x;
    int base, i, m;
    float ak = 0.0f, av = 0.0f;

    base = (jr / (int)BP_CTX) * (int)BP_CTX;
    m = (int)BP_CTX;
    if (base + m > n)
        m = n - base;
    for (i = jr; i < base + m; i++) {
        size_t ro = (size_t)i * nh * n + (size_t)h * n + (size_t)base;
        float dl = dat[ro + (size_t)(jr - base)];
        float pj = att[ro + (size_t)(jr - base)];

        ak += dl * qkv[(size_t)i * qs + off + t];
        av += pj * dy[(size_t)i * D + off + t];
    }
    dqkv[(size_t)jr * qs + D + off + t] = ak;
    dqkv[(size_t)jr * qs + 2 * D + off + t] = av;
}

static void tf_mm_da(const float *dy, const float *w, float *da, int rows, int kw, int ow)
{
    long tot = (long)rows * kw;

    if ((kw % 16) == 0 && (ow % 8) == 0 && (rows % 16) == 0) {
        dim3 g((unsigned)((kw + 31) / 32), (unsigned)((rows + 31) / 32));

        k_tf_mm_da_w<<<g, 128>>>(dy, w, da, rows, kw, ow);
        return;
    }
    k_tf_mm_da<<<(unsigned)((tot + 255) / 256), 256>>>(dy, w, da, rows, kw, ow);
}

static void tf_mm_dw(const float *a, const float *dy, float *dw, int rows, int kw, int ow)
{
    long tot = (long)kw * ow;

    if ((kw % 16) == 0 && (ow % 16) == 0 && (rows % 8) == 0) {
        dim3 g((unsigned)((ow + 31) / 32), (unsigned)((kw + 31) / 32));

        k_tf_mm_dw_w<<<g, 128>>>(a, dy, dw, rows, kw, ow);
        return;
    }
    k_tf_mm_dw<<<(unsigned)((tot + 255) / 256), 256>>>(a, dy, dw, rows, kw, ow);
}

static void tf_mm_db(const float *dy, float *db, int rows, int ow)
{
    k_tf_mm_db<<<(unsigned)((ow + 255) / 256), 256>>>(dy, db, rows, ow);
}

/*
 * 一层反向。dy 是自上层来的梯度，dx 是本层对输入的梯度。
 * g 是本层梯度账的视图（与 ly 同一套 lbind 切法），进来前必须已清零。
 * 缓冲：dffn/dff 各 n*FF，dh2/dxa/dao/dh1 各 n*D，dqkv 是 n*3D。
 */
static void tf_layer_bwd(const struct bp_dev_tf_lay *ly, const struct bp_dev_tf_lay *g,
                         int n, int D, int FF, int nh, const struct tf_cach *c,
                         float *dy, float *dx,
                         float *dffn, float *dff, float *dh2, float *dxa,
                         float *dao, float *dqkv, float *dh1)
{
    size_t nb = (size_t)n * D * sizeof(float);
    int blk = (n * D + 255) / 256;

    /* x2 = x1 + m2：dm2 = dy，dx1 = dy */
    cudaMemcpy(dx, dy, nb, cudaMemcpyDeviceToDevice);
    if (c->nsel > 0) {
        /* 稀疏反向：只有 c->sel 这几条通道上 dh 非零，所以 w1/w2 的梯度、
         * dh2 的 K 维都只在这几条上算，其余列梯度留 0 不动（账已清零）。
         * 这是 docs/learn-step.md:94-101 那条“少算”的落点，不是近似。 */
        int K = c->nsel;

        k_tf_dffk<<<(unsigned)(((long)n * K + 255) / 256), 256>>>(
            dy, ly->wf2, c->ff, c->sel, c->dffk, n, D, FF, K);
        k_tf_dw2k<<<(unsigned)(((long)K * D + 255) / 256), 256>>>(
            c->ga, dy, g->wf2, c->sel, n, FF, D, K);
        k_tf_dw1k<<<(unsigned)(((long)D * K + 255) / 256), 256>>>(
            c->h2, c->dffk, g->wf1, c->sel, n, D, FF, K);
        k_tf_dh2k<<<(unsigned)(((long)n * D + 255) / 256), 256>>>(
            c->dffk, ly->wf1, dh2, c->sel, n, D, FF, K);
        k_tf_db1k<<<(unsigned)((K + 255) / 256), 256>>>(c->dffk, g->bf1, c->sel, n, K);
        tf_mm_db(dy, g->bf2, n, D);
    } else {
        tf_mm_dw(c->ga, dy, g->wf2, n, FF, D);
        tf_mm_db(dy, g->bf2, n, D);
        tf_mm_da(dy, ly->wf2, dffn, n, FF, D);
        k_tf_gelu_bwd<<<(unsigned)((n * FF + 255) / 256), 256>>>(c->ff, dffn, dff, n * FF);
        tf_mm_dw(c->h2, dff, g->wf1, n, D, FF);
        tf_mm_db(dff, g->bf1, n, FF);
        tf_mm_da(dff, ly->wf1, dh2, n, D, FF);
    }
    k_tf_ln_bwd<<<n, 256>>>(dh2, c->x1, ly->ln2w, dxa, D);
    k_tf_ln_dwb<<<(D + 255) / 256, 256>>>(dh2, c->x1, ly->ln2w, n, D, g->ln2w, g->ln2b);
    k_tf_add<<<blk, 256>>>(dx, dxa, n * D);
    /* x1 = x0 + mo：dmo = dx */
    tf_mm_dw(c->ao, dx, g->wo, n, D, D);
    tf_mm_db(dx, g->bo, n, D);
    tf_mm_da(dx, ly->wo, dao, n, D, D);
    cudaMemset(dqkv, 0, (size_t)n * 3 * D * sizeof(float));
    k_tf_attn_dq<<<n * nh, D / nh>>>(c->qkv, c->att, dao, dqkv, c->dat, n, D, nh);
    k_tf_attn_dkv<<<n * nh, D / nh>>>(c->qkv, c->att, dao, dqkv, c->dat, n, D, nh);
    tf_mm_dw(c->h1, dqkv, g->wqkv, n, D, 3 * D);
    tf_mm_db(dqkv, g->bqkv, n, 3 * D);
    tf_mm_da(dqkv, ly->wqkv, dh1, n, D, 3 * D);
    k_tf_ln_bwd<<<n, 256>>>(dh1, c->x0, ly->ln1w, dxa, D);
    k_tf_ln_dwb<<<(D + 255) / 256, 256>>>(dh1, c->x0, ly->ln1w, n, D, g->ln1w, g->ln1b);
    k_tf_add<<<blk, 256>>>(dx, dxa, n * D);
}

/* 一层 cache 的显存分配，返回 0 表示成功。 */
static int tf_cach_alloc(struct tf_cach *c, int n, int D, int FF, int nh)
{
    size_t nd = (size_t)n * D, q3 = (size_t)n * 3 * D, nf = (size_t)n * FF;

    memset(c, 0, sizeof(*c));
    if (cudaMalloc(&c->x0, nd * sizeof(float)) != cudaSuccess) return 1;
    if (cudaMalloc(&c->x1, nd * sizeof(float)) != cudaSuccess) return 1;
    if (cudaMalloc(&c->h1, nd * sizeof(float)) != cudaSuccess) return 1;
    if (cudaMalloc(&c->h2, nd * sizeof(float)) != cudaSuccess) return 1;
    if (cudaMalloc(&c->qkv, q3 * sizeof(float)) != cudaSuccess) return 1;
    if (cudaMalloc(&c->ao, nd * sizeof(float)) != cudaSuccess) return 1;
    if (cudaMalloc(&c->mo, nd * sizeof(float)) != cudaSuccess) return 1;
    if (cudaMalloc(&c->ff, nf * sizeof(float)) != cudaSuccess) return 1;
    if (cudaMalloc(&c->ga, nf * sizeof(float)) != cudaSuccess) return 1;
    if (cudaMalloc(&c->m2, nd * sizeof(float)) != cudaSuccess) return 1;
    if (cudaMalloc(&c->att, (size_t)n * nh * n * sizeof(float)) != cudaSuccess) return 1;
    if (cudaMalloc(&c->dat, (size_t)n * nh * n * sizeof(float)) != cudaSuccess) return 1;
    if (cudaMalloc(&c->sel, (size_t)BP_SK * sizeof(int)) != cudaSuccess) return 1;
    if (cudaMalloc(&c->dffk, (size_t)n * BP_SK * sizeof(float)) != cudaSuccess) return 1;
    return 0;
}

/* 一块窗缓存全放掉。原先 tf_check_run 只 free 目标表，评测每段调一次，
 * 一次漏掉几十 MB，跑几段就把显存吃干净——长跑必崩。 */
static void tf_cach_free(struct tf_cach *c)
{
    cudaFree(c->x0);
    cudaFree(c->x1);
    cudaFree(c->h1);
    cudaFree(c->h2);
    cudaFree(c->qkv);
    cudaFree(c->ao);
    cudaFree(c->mo);
    cudaFree(c->ff);
    cudaFree(c->ga);
    cudaFree(c->m2);
    cudaFree(c->att);
    cudaFree(c->dat);
    cudaFree(c->sel);
    cudaFree(c->dffk);
    memset(c, 0, sizeof(*c));
}

/* ================= 通用 transformer 训练路径（tf） =================
 *
 * 这一套不认 12M 小车那套单层定点（bpe / w1 / w2 / cf / cvk / 位图稀疏），
 * 权重按 gpt2 的 bp_dev_tf 布局装进来，前向与反向都走上面那族 tf_* kernel。
 *
 * 权重件里十表是 float32 原样，次序是：
 *   magic6(4) + step(4)
 *   wte   V×D
 *   lay   L × lf      （层内十二段与 bp_dev_tf_lbind 同序，整段可一次搬）
 *   lnfw  D
 *   lnfb  D
 *   wpe   C×D
 *   成熟度 + crc
 * 注意 lnfw/lnfb 排在 wpe 之前，与 bp_dev_tf_bind 的次序不同，得分开搬。
 */
__global__ void k_tf_emb(const unsigned short *ctx, const float *wte,
                         const float *wpe, float *x, int n, int D)
{
    long idx = (long)blockIdx.x * blockDim.x + threadIdx.x;
    int i, k;

    if (idx >= (long)n * D)
        return;
    i = (int)(idx / D);
    k = (int)(idx % D);
    x[idx] = wte[(size_t)ctx[i] * D + k] +
             wpe[(size_t)(i % (int)BP_CTX) * D + k];
}

/* 输出层：out[v] = sum_k h[k] * wte[v*D+k]。tied，权重就是 wte 本身，不另开一份。 */
__global__ void k_tf_head_fwd(const float *h, const float *wte, float *out,
                              int D, int V)
{
    long v = (long)blockIdx.x * blockDim.x + threadIdx.x;
    int k;
    float s = 0.0f;

    if (v >= V)
        return;
    for (k = 0; k < D; k++)
        s += h[k] * wte[(size_t)v * D + k];
    out[v] = s;
}

/* 输出层对输入的梯度：dh[k] = sum_v dlog[v] * wte[v*D+k]。 */
__global__ void k_tf_head_da(const float *dlog, const float *wte, float *dh,
                             int D, int V)
{
    long k = (long)blockIdx.x * blockDim.x + threadIdx.x;
    int v;
    float s = 0.0f;

    if (k >= D)
        return;
    for (v = 0; v < V; v++)
        s += dlog[v] * wte[(size_t)v * D + k];
    dh[k] = s;
}

/* 批量输出层前向：w 个窗的末位行一次发射。
 *
 * 原来每窗 196 个块、串行排 w 次队；这里按 (窗, V 的分块) 铺开，w=8 时 1568 个块，
 * A800 的 108 个 SM 才吃得上劲。chunks = (V + 255) / 256。 */
__global__ void k_tf_head_fwd_b(const float *hln, const float *wte, float *out,
                                int D, int V, int ctx, long wv)
{
    long g = (long)blockIdx.x * (long)blockDim.x + (long)threadIdx.x;
    int wi;
    long v;
    const float *h;
    int k;
    float s = 0.0f;

    if (g >= wv)
        return;
    wi = (int)(g / V);
    v = g % V;
    h = hln + (size_t)((wi + 1) * ctx - 1) * D;
    for (k = 0; k < D; k++)
        s += h[k] * wte[(size_t)v * D + k];
    out[(size_t)wi * V + v] = s;
}

/* 批量输出层反传：dh[wi][k] = sum_v dlog[wi][v] * wte[v][k]。
 *
 * 逐窗版一个块只有 256 线程、3 个块（D=768），50257 长的循环全压在少数 SM 上，
 * 一窗要读一遍 154 MB 的 wte 却几乎不并行——这是整段里最钝的一处。这里把
 * V 摊到 8 个 warp、把 k 摊到 32 列、把窗摊到 grid 的 x 上，w=8 时 192 个块。
 * 归约走 shared 树的固定次序，不用 atomicAdd，结果可复现。kr = D / 32。 */
__global__ void k_tf_head_da_b(const float *dlog, const float *wte, float *dh,
                               int D, int V, int kr)
{
    __shared__ float red[8][32];
    int wi = (int)blockIdx.x / kr;
    int kb = (int)blockIdx.x % kr;
    int tx = (int)(threadIdx.x & 31);
    int ty = (int)(threadIdx.x >> 5);
    int k = kb * 32 + tx;
    const float *dl = dlog + (size_t)wi * V;
    int v;
    float s = 0.0f;

    for (v = ty; v < V; v += 8)
        s += dl[v] * wte[(size_t)v * D + k];
    red[ty][tx] = s;
    __syncthreads();
    for (int st = 4; st > 0; st >>= 1) {
        if (ty < st)
            red[ty][tx] += red[ty + st][tx];
        __syncthreads();
    }
    if (ty == 0)
        dh[(size_t)wi * D + k] = red[0][tx];
}

/* 批量版：一块一窗，一次发射把 nwin 个窗的 softmax 全做完。
 * 逐窗版每次 <<<1,256>>> 只占 1/8 个 SM，576 窗就要排 576 次队，
 * check 里这部分是纯串行开销。tgts 是 device 上的目标词表下标。 */
__global__ void k_tf_soft_b(int *loss, float *dlog, const float *logits,
                            int V, const int *tgts)
{
    __shared__ float sm[256];
    {
        const int w = (int)blockIdx.x;
        const int tgt = tgts[w];
        const float *lg = logits + (size_t)w * V;
        float *dl = dlog + (size_t)w * V;
        int i;
        float mx = -1e30f, s = 0.0f, pt;

        for (i = threadIdx.x; i < V; i += blockDim.x) {
            float v = lg[i];

            if (v > mx)
                mx = v;
        }
        sm[threadIdx.x] = mx;
        __syncthreads();
        for (i = blockDim.x / 2; i > 0; i >>= 1) {
            if (threadIdx.x < i && sm[threadIdx.x + i] > sm[threadIdx.x])
                sm[threadIdx.x] = sm[threadIdx.x + i];
            __syncthreads();
        }
        mx = sm[0];
        for (i = threadIdx.x; i < V; i += blockDim.x)
            s += __expf(lg[i] - mx);
        sm[threadIdx.x] = s;
        __syncthreads();
        for (i = blockDim.x / 2; i > 0; i >>= 1) {
            if (threadIdx.x < i)
                sm[threadIdx.x] += sm[threadIdx.x + i];
            __syncthreads();
        }
        s = sm[0];
        pt = __expf(lg[tgt] - mx) / s;
        if (threadIdx.x == 0 && loss != NULL) {
            float lp = logf(pt > 1e-12f ? pt : 1e-12f);
            int l = (int)(-lp * 1000.0f);

            if (l > BP_LOSS_CAP)
                l = BP_LOSS_CAP;
            loss[w] = l;
        }
        for (i = threadIdx.x; i < V; i += blockDim.x)
            dl[i] = __expf(lg[i] - mx) / s - (i == tgt ? 1.0f : 0.0f);
    }
}

/* 单窗 softmax + 损失 + dlog。loss 口径与 pp_* 一致：-ln p × 1000，同样封顶。 */
__global__ void k_tf_soft(int *loss, float *dlog, const float *logits,
                          int V, int tgt)
{
    __shared__ float sm[256];
    int i;
    float mx = -1e30f, s = 0.0f, pt;

    for (i = threadIdx.x; i < V; i += blockDim.x) {
        float v = logits[i];

        if (v > mx)
            mx = v;
    }
    sm[threadIdx.x] = mx;
    __syncthreads();
    for (i = blockDim.x / 2; i > 0; i >>= 1) {
        if (threadIdx.x < i && sm[threadIdx.x + i] > sm[threadIdx.x])
            sm[threadIdx.x] = sm[threadIdx.x + i];
        __syncthreads();
    }
    mx = sm[0];
    for (i = threadIdx.x; i < V; i += blockDim.x)
        s += __expf(logits[i] - mx);
    sm[threadIdx.x] = s;
    __syncthreads();
    for (i = blockDim.x / 2; i > 0; i >>= 1) {
        if (threadIdx.x < i)
            sm[threadIdx.x] += sm[threadIdx.x + i];
        __syncthreads();
    }
    s = sm[0];
    pt = __expf(logits[tgt] - mx) / s;
    if (threadIdx.x == 0 && loss != NULL) {
        float lp = logf(pt > 1e-12f ? pt : 1e-12f);
        int l = (int)(-lp * 1000.0f);

        if (l > BP_LOSS_CAP)
            l = BP_LOSS_CAP;
        loss[0] = l;
    }
    for (i = threadIdx.x; i < V; i += blockDim.x)
        dlog[i] = __expf(logits[i] - mx) / s - (i == tgt ? 1.0f : 0.0f);
}

/* 权重件 → tf 容器。w 指向权重件 96 头之后（magic6+step 的起点）。 */
static int tf_load_w(const unsigned char *w, struct bp_dev_tf *tf)
{
    const size_t D = BP_EMB, V = BP_OUT, C = BP_CTX;
    const size_t lf = bp_dev_tf_lflt();
    const unsigned char *p = w + 8;

    if (cudaMemcpy(tf->wte, p, V * D * 4, cudaMemcpyHostToDevice) != cudaSuccess)
        return 1;
    p += V * D * 4;
    if (cudaMemcpy(tf->lay, p, (size_t)BP_LAYER * lf * 4,
                   cudaMemcpyHostToDevice) != cudaSuccess)
        return 1;
    p += (size_t)BP_LAYER * lf * 4;
    if (cudaMemcpy(tf->lnfw, p, D * 4, cudaMemcpyHostToDevice) != cudaSuccess)
        return 1;
    p += D * 4;
    if (cudaMemcpy(tf->lnfb, p, D * 4, cudaMemcpyHostToDevice) != cudaSuccess)
        return 1;
    p += D * 4;
    if (cudaMemcpy(tf->wpe, p, C * D * 4, cudaMemcpyHostToDevice) != cudaSuccess)
        return 1;
    if (cudaMemset(tf->glay, 0, (size_t)BP_LAYER * lf * 4) != cudaSuccess)
        return 1;
    if (cudaMemset(tf->glnf, 0, (size_t)BP_EMB * 2 * 4) != cudaSuccess)
        return 1;
    return 0;
}

/* 一窗前向：embedding → L 层 → 末层 LN → 只算最后那个位置的 logits。
 * dctx 是 n 个 token 的设备缓冲，x 是 n×D，hln 是 n×D，logits 是 V。 */
static int tf_fwd_win(const struct bp_dev_tf *tf, struct tf_cach *cach,
                      const unsigned short *ctx, int n, unsigned short *dctx,
                      float *x, float *hln, float *logits)
{
    const int D = (int)BP_EMB, FF = (int)BP_FF, nh = (int)BP_HEAD;
    const size_t lf = bp_dev_tf_lflt();
    int l;

    if (cudaMemcpy(dctx, ctx, (size_t)n * 2, cudaMemcpyHostToDevice) != cudaSuccess)
        return 1;
    k_tf_emb<<<(unsigned)((n * D + 255) / 256), 256>>>(dctx, tf->wte, tf->wpe, x,
                                                       n, D);
    for (l = 0; l < tf->L; l++) {
        struct bp_dev_tf_lay ly;

        bp_dev_tf_lbind(&ly, (float *)(tf->lay + (size_t)l * lf));
        tf_layer_fwd(&ly, x, n, D, FF, nh, &cach[l]);
    }
    k_tf_ln<<<n, 256>>>(x, tf->lnfw, tf->lnfb, hln, D);
    k_tf_head_fwd<<<(unsigned)((BP_OUT + 255) / 256), 256>>>(
        hln + (size_t)(n - 1) * D, tf->wte, logits, D, (int)BP_OUT);
    return 0;
}

/* 通用 transformer 的逐窗前向 + 损失：nwin 个窗，结果写进 dloss[0..nwin)。
 * 这就是替掉 12M 单层定点那条路的那一处——check 与 train 共用它。 */
static int tf_check_run(unsigned char *dmem, const unsigned char *wblk,
                        const unsigned short *hctx, const unsigned int *htgt,
                        int nwin, int *dloss)
{
    struct bp_dev_tf tf;
    struct tf_cach *cach = NULL;
    unsigned short *dctx = NULL;
    float *x = NULL, *hln = NULL, *logits = NULL, *dlog = NULL;
    int *dtgt = NULL;
    const int n = (int)BP_CTX, D = (int)BP_EMB;
    int l, k, ok = 0;

    bp_dev_tf_bind(&tf, dmem);
    if (tf_load_w(wblk, &tf) != 0)
        goto out;
    cach = (struct tf_cach *)calloc((size_t)BP_LAYER, sizeof(struct tf_cach));
    if (!cach)
        goto out;
    for (l = 0; l < (int)BP_LAYER; l++)
        if (tf_cach_alloc(&cach[l], n, D, (int)BP_FF, (int)BP_HEAD))
            goto out;
    if (cudaMalloc((void **)&dctx, (size_t)n * 2) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&x, (size_t)n * D * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&hln, (size_t)n * D * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&logits, (size_t)nwin * BP_OUT * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&dlog, (size_t)nwin * BP_OUT * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&dtgt, (size_t)nwin * 4) != cudaSuccess)
        goto out;
    if (cudaMemcpy(dtgt, htgt, (size_t)nwin * 4, cudaMemcpyHostToDevice) != cudaSuccess)
        goto out;
    for (k = 0; k < nwin; k++)
        if (tf_fwd_win(&tf, cach, hctx + (size_t)k * BP_CTX, n, dctx, x, hln,
                       logits + (size_t)k * BP_OUT) != 0)
            goto out;
    k_tf_soft_b<<<(unsigned)nwin, 256>>>(dloss, dlog, logits, (int)BP_OUT, dtgt);
    if (cudaDeviceSynchronize() != cudaSuccess)
        goto out;
    ok = 1;
out:
    if (!ok)
        fprintf(stderr, "tf 前向：%s\n", cudaGetErrorString(cudaGetLastError()));
    if (dtgt)
        cudaFree(dtgt);
    if (dlog)
        cudaFree(dlog);
    if (logits)
        cudaFree(logits);
    if (hln)
        cudaFree(hln);
    if (x)
        cudaFree(x);
    if (dctx)
        cudaFree(dctx);
    if (cach) {
        for (l = 0; l < (int)BP_LAYER; l++)
            tf_cach_free(&cach[l]);
        free(cach);
    }
    return ok ? 0 : 1;
}

/* 评测前向：权重从权重件里取当前值，只跑前向与损失。
 *
 * 段末留出与段末复查原先是两条 k_run（单层定点核），12 层档下量到的不是训练
 * 出来的那个模型。评测与训练必须同一条前向，这一条只留一个容器，反复用。 */
static int tf_eval_nats(const unsigned char *wblk, const unsigned short *hctx,
                        const unsigned int *htgt, int nwin, int *dloss)
{
    static unsigned char *dmem_ev = NULL;

    if (dmem_ev == NULL &&
        cudaMalloc((void **)&dmem_ev, bp_dev_tf_bytes()) != cudaSuccess) {
        fprintf(stderr, "评测容器分配 %zu B 失败：%s\n",
                (size_t)bp_dev_tf_bytes(), cudaGetErrorString(cudaGetLastError()));
        return 1;
    }
    return tf_check_run(dmem_ev, wblk, hctx, htgt, nwin, dloss);
}

/* 整窗梯度只落在最后一个位置：dy 清零，末行填 dx1。 */
__global__ void k_tf_put_last(float *dy, const float *dx1, int n, int D)
{
    size_t i;

    for (i = (size_t)threadIdx.x; i < (size_t)n * D; i += blockDim.x)
        dy[i] = 0.0f;
    __syncthreads();
    for (i = (size_t)threadIdx.x; i < (size_t)D; i += blockDim.x)
        dy[(size_t)(n - 1) * D + i] = dx1[i];
}

/* N×W → W×N 的转置。输出层权重梯度那一步要按 (v, k) 逐元素扫 N，
 * 原样的布局是跨 200 KB 读一个 float，带宽全废；转一下就是连续读。 */
__global__ void k_tf_tr(const float *a, float *b, int N, int W)
{
    long i = (long)blockIdx.x * blockDim.x + threadIdx.x;
    long tot = (long)N * W;
    int n, w;

    if (i >= tot)
        return;
    n = (int)(i / W);
    w = (int)(i - (long)n * W);
    b[(size_t)w * N + n] = a[i];
}

/* 输出层权重梯度：gw[v*D+k] += sum_i dlog[i*V+v] * h[i*D+k]。批末一次算。
 * ht 与 dt 都是转置过的（k×N / v×N），这里读的都是连续段。 */
__global__ void k_tf_head_dw(const float *ht, const float *dt, float *gw,
                             int N, int D, int V)
{
    long idx = (long)blockIdx.x * blockDim.x + threadIdx.x;
    int v, k, i;
    float s = 0.0f;

    if (idx >= (long)V * D)
        return;
    v = (int)(idx / D);
    k = (int)(idx % D);
    for (i = 0; i < N; i++)
        s += dt[(size_t)v * N + i] * ht[(size_t)k * N + i];
    gw[idx] += s;
}

/* 嵌入与位置表的梯度：只按窗里出现过的 token 累，V×D 不用扫。 */
__global__ void k_tf_emb_bwd(const float *dy, const unsigned short *ctx,
                             float *gwte, float *gwpe, int n, int D)
{
    long idx = (long)blockIdx.x * blockDim.x + threadIdx.x;
    int i, k;

    if (idx >= (long)n * D)
        return;
    i = (int)(idx / D);
    k = (int)(idx % D);
    atomicAdd(&gwte[(size_t)ctx[i] * D + k], dy[idx]);
    atomicAdd(&gwpe[(size_t)(i % (int)BP_CTX) * D + k], dy[idx]);
}

/*
 * 权重更新。注意方向：仓库这套反传（tf_layer_bwd 一族）给出来的账是损失
 * 的上升方向，所以这里用加法配上正的 lr 才是下降——负 lr 试过，loss 会涨。
 * 顺手把梯度清掉。
 */
__global__ void k_tf_apply(float *w, float *g, long cnt, float lr)
{
    long i = (long)blockIdx.x * blockDim.x + threadIdx.x;

    for (; i < cnt; i += (long)gridDim.x * blockDim.x) {
        w[i] += lr * g[i];
        g[i] = 0.0f;
    }
}

/*
 * Adam。仓库这套反传给出来的是损失的上升方向，所以更新取加。
 * bc1/bc2 是偏差修正（1-0.9^t / 1-0.999^t），由 host 按批计数给。
 */
__global__ void k_tf_adam(float *w, float *g, float *m, float *v, long cnt,
                          float lr, float bc1, float bc2, float eps)
{
    long i = (long)blockIdx.x * blockDim.x + threadIdx.x;

    for (; i < cnt; i += (long)gridDim.x * blockDim.x) {
        float gi = g[i];
        float mi = 0.9f * m[i] + 0.1f * gi;
        float vi = 0.999f * v[i] + 0.001f * gi * gi;

        m[i] = mi;
        v[i] = vi;
        w[i] += lr * (mi / bc1) / (sqrtf(vi / bc2) + eps);
        g[i] = 0.0f;
    }
}
/* 绝对值最大：非负 float 的位序就是数值序，可以直接 atomicMax。 */
__global__ void k_tf_max(const float *a, long cnt, float *out)
{
    long i = (long)blockIdx.x * blockDim.x + threadIdx.x;
    float m = 0.0f;

    for (; i < cnt; i += (long)gridDim.x * blockDim.x) {
        float v = fabsf(a[i]);

        if (!(v == v) || v > 1e30f)
            v = 1e30f;
        if (v > m)
            m = v;
    }
    atomicMax((int *)out, __float_as_int(m));
}

static float tf_maxof(const float *a, long cnt)
{
    float *d = NULL, h = 0.0f;

    if (cudaMalloc((void **)&d, 4) != cudaSuccess)
        return -1.0f;
    cudaMemset(d, 0, 4);
    k_tf_max<<<512, 256>>>(a, cnt, d);
    cudaMemcpy(&h, d, 4, cudaMemcpyDeviceToHost);
    cudaFree(d);
    return h;
}

/*
 * 梯度里的非有限值置 0 并计数。权重还没训好时个别窗会算出 inf/nan，
 * 不动它，一步 update 就把整片权重带成 nan——这是 transformer 训练的常规清理。
 */
__global__ void k_tf_scrub(float *g, long cnt, unsigned int *bad)
{
    long i = (long)blockIdx.x * blockDim.x + threadIdx.x;
    unsigned int nb = 0;

    for (; i < cnt; i += (long)gridDim.x * blockDim.x) {
        float v = g[i];

        if (!(v == v) || v > 3.0e38f || v < -3.0e38f) {
            g[i] = 0.0f;
            nb++;
        }
    }
    if (nb != 0u)
        atomicAdd(bad, nb);
}

static unsigned int tf_scrub(float *g, long cnt)
{
    unsigned int *d = NULL, h = 0u;

    if (cudaMalloc((void **)&d, 4) != cudaSuccess)
        return 0u;
    cudaMemset(d, 0, 4);
    k_tf_scrub<<<512, 256>>>(g, cnt, d);
    cudaMemcpy(&h, d, 4, cudaMemcpyDeviceToHost);
    cudaFree(d);
    return h;
}

/* 按一个系数等比缩放整张梯度表。 */
__global__ void k_tf_scale(float *g, long cnt, float s)
{
    long i = (long)blockIdx.x * blockDim.x + threadIdx.x;

    for (; i < cnt; i += (long)gridDim.x * blockDim.x)
        g[i] *= s;
}

/* 训练完把 tf 里的权重原样写回权重件（float 原样，次序同 tf_load_w）。 */
static int tf_store_w(unsigned char *w, const struct bp_dev_tf *tf)
{
    const size_t D = BP_EMB, V = BP_OUT, C = BP_CTX;
    const size_t lf = bp_dev_tf_lflt();
    unsigned char *p = w + 8;

    if (cudaMemcpy(p, tf->wte, V * D * 4, cudaMemcpyDeviceToHost) != cudaSuccess)
        return 1;
    p += V * D * 4;
    if (cudaMemcpy(p, tf->lay, (size_t)BP_LAYER * lf * 4,
                   cudaMemcpyDeviceToHost) != cudaSuccess)
        return 1;
    p += (size_t)BP_LAYER * lf * 4;
    if (cudaMemcpy(p, tf->lnfw, D * 4, cudaMemcpyDeviceToHost) != cudaSuccess)
        return 1;
    p += D * 4;
    if (cudaMemcpy(p, tf->lnfb, D * 4, cudaMemcpyDeviceToHost) != cudaSuccess)
        return 1;
    p += D * 4;
    if (cudaMemcpy(p, tf->wpe, C * D * 4, cudaMemcpyDeviceToHost) != cudaSuccess)
        return 1;
    return 0;
}

/* 许诺层发给 tf 的额度窗：SM × 每 SM 驻留块 × 波，再用 att 显存反算封顶。
 * 0 表示额度层没打开，wins 退回 1。 */
static int g_tf_credit = 0;

/* 通用 transformer 的一批：逐窗前向 → softmax/损失 → 12 层反向 → 批末应用。
 * 梯度按窗累加，批末除以窗数再更新。lr 由调用者给。 */
static int tf_train_run(unsigned char *dmem, unsigned char *wblk,
                        const unsigned short *hctx, const unsigned int *htgt,
                        int nwin, int *dloss, float lr, int do_update)
{
    struct bp_dev_tf tf;
    struct tf_cach *cach = NULL;
    unsigned short *dctx = NULL;
    float *x = NULL, *hln = NULL, *logits = NULL, *dlog = NULL;
    float *hlast = NULL, *dh = NULL, *dxl = NULL, *dy = NULL, *dx = NULL;
    float *dffn = NULL, *dff = NULL, *dh2 = NULL, *dxa = NULL, *dao = NULL;
    float *dqkv = NULL, *dh1 = NULL, *gwte = NULL, *gwpe = NULL;
    float *dtr = NULL, *htr = NULL;
    int *dtgt = NULL; /* 本组各窗的目标词表下标，批量 softmax 从 device 上取 */
    cudaEvent_t ev0, ev1, ev2;
    float ms_fb = 0.0f, ms_tail = 0.0f;
    int prf = getenv("AETF_PROF") != NULL;

    if (BP_LAYER < 2) {
        fprintf(stderr, "旧格式（单层 VQ 档）已取消支持：训练只走 12 层 dense 一条路\n");
        return 1;
    }

    if (prf) {
        cudaEventCreate(&ev0);
        cudaEventCreate(&ev1);
        cudaEventCreate(&ev2);
    }
    /*
     * 一批拼几窗。wins=1 时每窗只有 64 行，输出块总数 144，A800 108 个 SM 一人一块
     * 都排不满；整批窗拼成一次前向才是 k_run 那条路（bench 里 2.5 万窗/秒）的并行方式。
     * 拼窗受 att 显存限制：cach 里的 att 是 n×nh×n，n = wins×BP_CTX，
     * wins=32 时 2048 行、att 约 201 MB，wins=64 时就要 805 MB，故上限即按此取。
     */
    const char *e_wins = getenv("AETF_WINS");
    int wins = (e_wins != NULL && atoi(e_wins) > 0) ? atoi(e_wins) : 0;

    /* 不给 wins 就用许诺层发下来的额度：额度 = SM × 驻留块 × 波，并用 att 显存反算过。
     * 这样并行度是这张卡自己算出来的，不靠人手拍一个数。 */
    if (wins <= 0)
        wins = g_tf_credit > 0 ? g_tf_credit : 1;
    else if (g_tf_credit > 0 && wins > g_tf_credit)
        wins = g_tf_credit;
    const int n = wins * (int)BP_CTX, D = (int)BP_EMB, FF = (int)BP_FF;
    const int nh = (int)BP_HEAD, V = (int)BP_OUT, C = (int)BP_CTX;
    const int hch = (V + 255) / 256; /* 输出层每窗要多少块 */
    const size_t lf = bp_dev_tf_lflt();
    int l, k, ok = 0;

    bp_dev_tf_bind(&tf, dmem);
    if (tf_load_w(wblk, &tf) != 0)
        goto out;
    cach = (struct tf_cach *)calloc((size_t)BP_LAYER, sizeof(struct tf_cach));
    if (!cach)
        goto out;
    for (l = 0; l < (int)BP_LAYER; l++)
        if (tf_cach_alloc(&cach[l], n, D, FF, nh))
            goto out;
    if (cudaMalloc((void **)&dctx, (size_t)n * 2) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&x, (size_t)n * D * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&hln, (size_t)n * D * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&logits, (size_t)wins * V * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&dlog, (size_t)nwin * V * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&hlast, (size_t)nwin * D * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&dh, (size_t)wins * D * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&dtgt, (size_t)wins * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&dxl, (size_t)D * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&dy, (size_t)n * D * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&dx, (size_t)n * D * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&dffn, (size_t)n * FF * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&dff, (size_t)n * FF * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&dh2, (size_t)n * D * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&dxa, (size_t)n * D * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&dao, (size_t)n * D * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&dqkv, (size_t)n * 3 * D * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&dh1, (size_t)n * D * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&gwte, (size_t)V * D * 4) != cudaSuccess)
        goto out;
    if (cudaMalloc((void **)&gwpe, (size_t)C * D * 4) != cudaSuccess)
        goto out;
    if (cudaMemset(gwte, 0, (size_t)V * D * 4) != cudaSuccess)
        goto out;
    if (cudaMemset(gwpe, 0, (size_t)C * D * 4) != cudaSuccess)
        goto out;
    /* 层内与末层 LN 的梯度账在 tensor 里，这条路径没人替它清零，先扫一遍。 */
    if (cudaMemset(tf.glay, 0, (size_t)BP_LAYER * lf * 4) != cudaSuccess)
        goto out;
    if (cudaMemset(tf.glnf, 0, (size_t)BP_EMB * 2 * 4) != cudaSuccess)
        goto out;

    if (prf)
        cudaEventRecord(ev0, 0);
    for (k = 0; k < nwin; k += wins) {
        int w = nwin - k < wins ? nwin - k : wins;
        int nn = w * (int)BP_CTX;
        int wi, pos;

        if (tf_fwd_win(&tf, cach, hctx + (size_t)k * BP_CTX, nn, dctx, x, hln,
                       logits) != 0)
            goto out;
        /*
         * 每窗只有最后那一个位置进损失，其余行的 dy 是 0。输出层与末层 LN 的
         * 反传只对这一个位置做（位置不同、行不同，直接写进 dy）。
         */
        if (cudaMemset(dy, 0, (size_t)nn * D * 4) != cudaSuccess)
            goto out;
        if (cudaMemcpy(dtgt, htgt + k, (size_t)w * 4, cudaMemcpyHostToDevice) !=
            cudaSuccess)
            goto out;
        /*
         * 输出层整组一起做：head 前向、softmax、head 反传各一次发射，覆盖本组
         * 全部窗的末位行。原先每窗三次小发射，且 head 反传只有 3 个块，
         * D=768 时 A800 的 108 个 SM 有 105 个在空转。
         */
        k_tf_head_fwd_b<<<(unsigned)(((long)w * V + 255) / 256), 256>>>(
            hln, tf.wte, logits, D, V, (int)BP_CTX, (long)w * V);
        /* dtgt 每批写在起点，内核按 blockIdx 取第 w 个目标，所以只传基址。 */
        k_tf_soft_b<<<(unsigned)w, 256>>>(dloss + k, dlog + (size_t)k * V, logits, V,
                                          dtgt);
        if (D % 32 == 0)
            k_tf_head_da_b<<<(unsigned)(w * (D / 32)), 256>>>(
                dlog + (size_t)k * V, tf.wte, dh, D, V, D / 32);
        else
            for (wi = 0; wi < w; wi++)
                k_tf_head_da<<<(unsigned)((D + 255) / 256), 256>>>(
                    dlog + (size_t)(k + wi) * V, tf.wte, dh + (size_t)wi * D, D, V);
        for (wi = 0; wi < w; wi++) {
            pos = (wi + 1) * (int)BP_CTX - 1;
            if (cudaMemcpy(hlast + (size_t)(k + wi) * D, hln + (size_t)pos * D,
                           (size_t)D * 4, cudaMemcpyDeviceToDevice) != cudaSuccess)
                goto out;
            k_tf_ln_bwd<<<1, 256>>>(dh + (size_t)wi * D, x + (size_t)pos * D, tf.lnfw,
                                    dy + (size_t)pos * D, D);
            k_tf_ln_dwb<<<(unsigned)((D + 255) / 256), 256>>>(
                dh + (size_t)wi * D, x + (size_t)pos * D, tf.lnfw, 1, D, tf.glnf,
                tf.glnf + BP_EMB);
        }
        /* AETF_LDBG：把本组每窗的损失打出来，用于核对组批与逐窗是否等价。 */
        if (getenv("AETF_LDBG") != NULL && w <= 64) {
            int lb[64];
            int q;

            if (cudaMemcpy(lb, dloss + k, (size_t)w * 4, cudaMemcpyDeviceToHost) != cudaSuccess)
                goto out;
            fprintf(stderr, "LDBG k=%d w=%d", k, w);
            for (q = 0; q < w; q++)
                fprintf(stderr, " %d", lb[q]);
            {
                unsigned long long tks = 0;
                int q3;

                for (q3 = 0; q3 < w * (int)BP_CTX; q3++)
                    tks += (unsigned long long)hctx[(size_t)k * BP_CTX + q3];
                fprintf(stderr, " toks=%llu tgt=%d", tks, (int)htgt[k]);
            }
            {
                float lo, la;

                for (q = 0; q < w; q++) {
                    if (cudaMemcpy(&lo, logits + (size_t)q * V, 4,
                                   cudaMemcpyDeviceToHost) != cudaSuccess)
                        goto out;
                    if (cudaMemcpy(&la, logits + (size_t)q * V + htgt[k + q], 4,
                                   cudaMemcpyDeviceToHost) != cudaSuccess)
                        goto out;
                    fprintf(stderr, " [w%d lg0=%.4f lgt=%.4f tg=%d]", q, (double)lo,
                            (double)la, (int)htgt[k + q]);
                }
            }
            fprintf(stderr, "\n");
        }
        /* AETF_NB：只跑前向与损失，不进反传。测前向并行度时用。 */
        if (getenv("AETF_NB") != NULL) {
            if (prf) {
                cudaEventRecord(ev1, 0);
                cudaEventSynchronize(ev1);
                cudaEventElapsedTime(&ms_fb, ev0, ev1);
                fprintf(stderr, "PROF fwd=%.1fms\n", (double)ms_fb);
                cudaEventRecord(ev0, 0);
            }
            continue;
        }
        for (l = (int)BP_LAYER - 1; l >= 0; l--) {
            struct bp_dev_tf_lay ly, gl;

            bp_dev_tf_lbind(&ly, tf.lay + (size_t)l * lf);
            bp_dev_tf_lbind(&gl, tf.glay + (size_t)l * lf);
            tf_layer_bwd(&ly, &gl, nn, D, FF, nh, &cach[l], dy, dx, dffn, dff,
                         dh2, dxa, dao, dqkv, dh1);
            cudaMemcpy(dy, dx, (size_t)nn * D * 4, cudaMemcpyDeviceToDevice);
        }
        k_tf_emb_bwd<<<(unsigned)((nn * D + 255) / 256), 256>>>(dy, dctx, gwte,
                                                                gwpe, nn, D);
    }
    if (prf) {
        cudaEventRecord(ev1, 0);
        cudaEventSynchronize(ev1);
        cudaEventElapsedTime(&ms_fb, ev0, ev1);
    }
    /* 输出层权重梯度：先把两份中间量转成 (v,k)×N，再按 V×D 扫一遍。 */
    if (dtr == NULL) {
        if (cudaMalloc((void **)&dtr, (size_t)nwin * V * 4) != cudaSuccess)
            goto out;
        if (cudaMalloc((void **)&htr, (size_t)nwin * D * 4) != cudaSuccess)
            goto out;
    }
    k_tf_tr<<<(unsigned)(((size_t)nwin * V + 255) / 256), 256>>>(dlog, dtr, nwin, V);
    k_tf_tr<<<(unsigned)(((size_t)nwin * D + 255) / 256), 256>>>(hlast, htr, nwin, D);
    k_tf_head_dw<<<(unsigned)(((long)V * D + 255) / 256), 256>>>(
        htr, dtr, gwte, nwin, D, V);
    if (cudaDeviceSynchronize() != cudaSuccess)
        goto out;
    if (getenv("AECK") != NULL) {
        float g1 = tf_maxof(gwte, (long)V * D);
        float g2 = tf_maxof(tf.glay, (long)BP_LAYER * (long)lf);
        float g3 = tf_maxof(tf.glnf, (long)BP_EMB * 2);
        float g4 = tf_maxof(tf.wte, (long)V * D);

        fprintf(stderr, "TFG gwte=%.6g glay=%.6g glnf=%.6g wte=%.6g lr=%.6g n=%d\n",
                (double)g1, (double)g2, (double)g3, (double)g4, (double)lr, nwin);
    }
    if (do_update && nwin > 0) {
        unsigned int bad = 0u;
        long nw = (long)V * D, nl = (long)BP_LAYER * (long)lf;
        long np = (long)C * D, nf = (long)BP_EMB * 2;
        float m1, m2, m3, m4;

        bad += tf_scrub(gwte, nw);
        bad += tf_scrub(gwpe, np);
        bad += tf_scrub(tf.glay, nl);
        bad += tf_scrub(tf.glnf, nf);
        m1 = tf_maxof(gwte, nw);
        m2 = tf_maxof(gwpe, np);
        m3 = tf_maxof(tf.glay, nl);
        m4 = tf_maxof(tf.glnf, nf);
        if (m1 > 1.0f)
            k_tf_scale<<<512, 256>>>(gwte, nw, 1.0f / m1);
        if (m2 > 1.0f)
            k_tf_scale<<<128, 256>>>(gwpe, np, 1.0f / m2);
        if (m3 > 1.0f)
            k_tf_scale<<<512, 256>>>(tf.glay, nl, 1.0f / m3);
        if (m4 > 1.0f)
            k_tf_scale<<<128, 256>>>(tf.glnf, nf, 1.0f / m4);
        if (getenv("AECK") != NULL)
            fprintf(stderr, "TFB bad=%u max=%.4g,%.4g,%.4g,%.4g lr=%.3g n=%d\n",
                    bad, (double)m1, (double)m2, (double)m3, (double)m4,
                    (double)lr, nwin);
        /* Adam 的两份动量和方差要跨批活着，所以挂成 static。 */
        {
            static float *amw = NULL, *avw = NULL;
            static float *aml = NULL, *avl = NULL;
            static float *amp = NULL, *avp = NULL;
            static float *amf = NULL, *avf = NULL;
            static unsigned long at = 0ul;
            float bc1, bc2, eps = 1e-8f;

            if (amw == NULL) {
                if (cudaMalloc((void **)&amw, (size_t)nw * 4) != cudaSuccess ||
                    cudaMalloc((void **)&avw, (size_t)nw * 4) != cudaSuccess ||
                    cudaMalloc((void **)&aml, (size_t)nl * 4) != cudaSuccess ||
                    cudaMalloc((void **)&avl, (size_t)nl * 4) != cudaSuccess ||
                    cudaMalloc((void **)&amp, (size_t)np * 4) != cudaSuccess ||
                    cudaMalloc((void **)&avp, (size_t)np * 4) != cudaSuccess ||
                    cudaMalloc((void **)&amf, (size_t)nf * 4) != cudaSuccess ||
                    cudaMalloc((void **)&avf, (size_t)nf * 4) != cudaSuccess) {
                    fprintf(stderr, "Adam 状态分配失败：%s\n",
                            cudaGetErrorString(cudaGetLastError()));
                    goto out;
                }
                cudaMemset(amw, 0, (size_t)nw * 4);
                cudaMemset(avw, 0, (size_t)nw * 4);
                cudaMemset(aml, 0, (size_t)nl * 4);
                cudaMemset(avl, 0, (size_t)nl * 4);
                cudaMemset(amp, 0, (size_t)np * 4);
                cudaMemset(avp, 0, (size_t)np * 4);
                cudaMemset(amf, 0, (size_t)nf * 4);
                cudaMemset(avf, 0, (size_t)nf * 4);
            }
            at++;
            bc1 = 1.0f - powf(0.9f, (float)at);
            bc2 = 1.0f - powf(0.999f, (float)at);
            /*
             * 这套反传在梯度接近 0 的那些参数上给的是噪声，Adam 会把噪声放大成
             * 满幅 sign 步长（处处挪 lr），实测比 SGD 更伤。AETF_OPT=sgd 走纯
             * 梯度步，只信梯度大的地方。
             */
            if (getenv("AETF_OPT") != NULL && getenv("AETF_OPT")[0] == 's') {
                k_tf_apply<<<512, 256>>>(tf.wte, gwte, nw, lr);
                k_tf_apply<<<512, 256>>>(tf.wpe, gwpe, np, lr);
                k_tf_apply<<<512, 256>>>(tf.lay, tf.glay, nl, lr);
                k_tf_apply<<<128, 256>>>(tf.lnfw, tf.glnf, nf, lr);
            } else {
                k_tf_adam<<<512, 256>>>(tf.wte, gwte, amw, avw, nw, lr, bc1, bc2, eps);
                k_tf_adam<<<512, 256>>>(tf.wpe, gwpe, amp, avp, np, lr, bc1, bc2, eps);
                k_tf_adam<<<512, 256>>>(tf.lay, tf.glay, aml, avl, nl, lr, bc1, bc2, eps);
                k_tf_adam<<<128, 256>>>(tf.lnfw, tf.glnf, amf, avf, nf, lr, bc1, bc2, eps);
            }
        }
        if (cudaDeviceSynchronize() != cudaSuccess)
            goto out;
        if (tf_store_w(wblk, &tf) != 0)
            goto out;
        if (getenv("AECK") != NULL) {
            float a0 = 0.0f, b0 = 0.0f, a1 = 0.0f, b1 = 0.0f;

            cudaMemcpy(&a0, tf.wte, 4, cudaMemcpyDeviceToHost);
            memcpy(&b0, wblk + 8, 4);
            cudaMemcpy(&a1, tf.wte + 1, 4, cudaMemcpyDeviceToHost);
            memcpy(&b1, wblk + 12, 4);
            fprintf(stderr, "TFS dev=%.9g,%.9g blob=%.9g,%.9g\n", (double)a0,
                    (double)a1, (double)b0, (double)b1);
        }
    }
    if (prf) {
        cudaEventRecord(ev2, 0);
        cudaEventSynchronize(ev2);
        cudaEventElapsedTime(&ms_tail, ev1, ev2);
        fprintf(stderr, "PROF fwdbwd=%.1fms tail=%.1fms nwin=%d\n", ms_fb,
                ms_tail, nwin);
        cudaEventDestroy(ev0);
        cudaEventDestroy(ev1);
        cudaEventDestroy(ev2);
    }
    ok = 1;
out:
    if (!ok)
        fprintf(stderr, "tf 训练：%s\n", cudaGetErrorString(cudaGetLastError()));
    return ok ? 0 : 1;
}

/*
 * tfsel：拿一份 .state 的真权重，只跑"一层的第一段"（LN1 → QKV 投影），
 * device 与 host 各算一遍，比最大差。权重来自 bs_*（同一 TU 里的 static 全局）。
 */
static int tf_selftest(void)
{
    int n, D, O, i, d, k, bad = 0;

    setvbuf(stdout, NULL, _IONBF, 0);   /* 逐行出，崩了也能看到停在哪 */
    float *hx, *hh, *hy, *hw, *hb, *hq;
    float *dx, *dy, *dw, *db, *dq;
    double mx = 0.0;
    const float *W, *Bv;

    /*
     * 不读权重文件：定义了 BP_DEVICE 的这份里没有 bs_* 那套主机数组
     * （它们在 #ifndef BP_DEVICE 段里，lang.c:614-3410），拿 .state 验不了。
     * 改用固定种子的伪随机值——算子对不对，与权重从哪来无关。
     */
    D = (int)BP_EMB;
    O = 3 * D;
    n = 8;
    if (n > (int)BP_CTX) n = (int)BP_CTX;

    hx = (float *)malloc((size_t)n * D * sizeof(float));
    hh = (float *)malloc((size_t)n * D * sizeof(float));
    hy = (float *)malloc((size_t)n * O * sizeof(float));
    hw = (float *)malloc((size_t)D * sizeof(float));
    hb = (float *)malloc((size_t)D * sizeof(float));
    hq = (float *)malloc((size_t)n * O * sizeof(float));
    if (!hx || !hh || !hy || !hw || !hb || !hq) return 1;

    /* 固定种子，量级贴近真实嵌入与权重。 */
    srand(20261228);
    for (i = 0; i < n * D; i++) hx[i] = ((float)rand() / (float)RAND_MAX) - 0.5f;
    for (d = 0; d < D; d++) {
        hw[d] = 0.5f + (float)rand() / (float)RAND_MAX;
        hb[d] = ((float)rand() / (float)RAND_MAX) - 0.5f;
    }

    /* host 参照：LN 与 GEMM 都照 bps_run / bs_lnorm 的口径手算一遍。 */
    for (i = 0; i < n; i++) {
        double mu = 0.0, var = 0.0;
        for (d = 0; d < D; d++) mu += (double)hx[(size_t)i * D + d];
        mu /= (double)D;
        for (d = 0; d < D; d++) { double v = (double)hx[(size_t)i * D + d] - mu; var += v * v; }
        var /= (double)D;
        for (d = 0; d < D; d++)
            hh[(size_t)i * D + d] =
                (float)((((double)hx[(size_t)i * D + d] - mu) / sqrt(var + 1e-5)) * (double)hw[d] + (double)hb[d]);
    }
    {
        float *wbuf = (float *)malloc((size_t)D * O * sizeof(float));
        float *bbuf = (float *)malloc((size_t)O * sizeof(float));

        if (!wbuf || !bbuf) return 1;
        for (i = 0; i < D * O; i++) wbuf[i] = ((float)rand() / (float)RAND_MAX - 0.5f) * 0.02f;
        for (i = 0; i < O; i++) bbuf[i] = ((float)rand() / (float)RAND_MAX - 0.5f) * 0.02f;
        W = wbuf;
        Bv = bbuf;
    }
    for (i = 0; i < n; i++)
        for (d = 0; d < O; d++) {
            double s = 0.0;
            for (k = 0; k < D; k++)
                s += (double)hh[(size_t)i * D + k] * (double)W[(size_t)k * O + d];
            hq[(size_t)i * O + d] = (float)(s + (double)Bv[d]);
        }

    /* device 同样的事 */
    cudaMalloc(&dx, (size_t)n * D * sizeof(float));
    cudaMalloc(&dy, (size_t)n * D * sizeof(float));
    cudaMalloc(&dw, (size_t)D * sizeof(float));
    cudaMalloc(&db, (size_t)D * sizeof(float));
    cudaMalloc(&dq, (size_t)n * O * sizeof(float));
    cudaMemcpy(dx, hx, (size_t)n * D * sizeof(float), cudaMemcpyHostToDevice);
    cudaMemcpy(dw, hw, (size_t)D * sizeof(float), cudaMemcpyHostToDevice);
    cudaMemcpy(db, hb, (size_t)D * sizeof(float), cudaMemcpyHostToDevice);
    k_tf_ln<<<n, 256>>>(dx, dw, db, dy, D);
    {
        static float *dW = 0, *dB = 0;

        if (!dW) {
            cudaMalloc(&dW, (size_t)D * O * sizeof(float));
            cudaMalloc(&dB, (size_t)O * sizeof(float));
        }
        cudaMemcpy(dW, W, (size_t)D * O * sizeof(float), cudaMemcpyHostToDevice);
        cudaMemcpy(dB, Bv, (size_t)O * sizeof(float), cudaMemcpyHostToDevice);
        {
            long tot = (long)n * O;

            k_tf_mm<<<(unsigned)((tot + 255) / 256), 256>>>(dy, dW, dB, dq, n, D, O, 1);
        }
    }
    {
        cudaError_t e = cudaDeviceSynchronize();

        if (e != cudaSuccess) {
            fprintf(stderr, "tfsel: kernel error: %s\n", cudaGetErrorString(e));
            return 1;
        }
    }

    /* ---- 因果自注意力：同一组 q/k/v，host 手算 ---- */
    {
        int nh = (int)BP_HEAD, dh = D / nh, i2, h2, j2, d2, bad2 = 0;
        float *qa, *ka, *va, *ha, *ra, *da = 0;
        double lg2[AE_CTX_MAX], mx2 = 0.0;

        qa = (float *)malloc((size_t)n * D * sizeof(float));
        ka = (float *)malloc((size_t)n * D * sizeof(float));
        va = (float *)malloc((size_t)n * D * sizeof(float));
        ha = (float *)malloc((size_t)n * D * sizeof(float));
        ra = (float *)malloc((size_t)n * D * sizeof(float));
        if (!qa || !ka || !va || !ha || !ra) return 1;
        for (i2 = 0; i2 < n * D; i2++) {
            qa[i2] = ((float)rand() / (float)RAND_MAX) - 0.5f;
            ka[i2] = ((float)rand() / (float)RAND_MAX) - 0.5f;
            va[i2] = ((float)rand() / (float)RAND_MAX) - 0.5f;
        }
        for (i2 = 0; i2 < n; i2++)
            for (h2 = 0; h2 < nh; h2++) {
                int off = h2 * dh;

                for (j2 = 0; j2 <= i2; j2++) {
                    double s = 0.0;

                    for (d2 = 0; d2 < dh; d2++)
                        s += (double)qa[(size_t)i2 * D + off + d2] *
                             (double)ka[(size_t)j2 * D + off + d2];
                    lg2[j2] = s / sqrt((double)dh);
                }
                {
                    double m2 = -1e30, sm = 0.0;

                    for (j2 = 0; j2 <= i2; j2++)
                        if (lg2[j2] > m2) m2 = lg2[j2];
                    for (j2 = 0; j2 <= i2; j2++) { lg2[j2] = exp(lg2[j2] - m2); sm += lg2[j2]; }
                    for (j2 = 0; j2 <= i2; j2++) lg2[j2] /= sm;
                }
                for (d2 = 0; d2 < dh; d2++) {
                    double s = 0.0;

                    for (j2 = 0; j2 <= i2; j2++)
                        s += lg2[j2] * (double)va[(size_t)j2 * D + off + d2];
                    ha[(size_t)i2 * D + off + d2] = (float)s;
                }
            }
        {
            float *hqkv = (float *)malloc((size_t)n * 3 * D * sizeof(float));
            float *dqkv = 0, *dat = 0;

            if (!hqkv) return 1;
            for (i2 = 0; i2 < n; i2++) {
                memcpy(hqkv + (size_t)i2 * 3 * D, qa + (size_t)i2 * D, (size_t)D * sizeof(float));
                memcpy(hqkv + (size_t)i2 * 3 * D + D, ka + (size_t)i2 * D, (size_t)D * sizeof(float));
                memcpy(hqkv + (size_t)i2 * 3 * D + 2 * D, va + (size_t)i2 * D, (size_t)D * sizeof(float));
            }
            cudaMalloc(&dqkv, (size_t)n * 3 * D * sizeof(float));
            cudaMalloc(&da, (size_t)n * D * sizeof(float));
            cudaMalloc(&dat, (size_t)n * nh * n * sizeof(float));
            cudaMemcpy(dqkv, hqkv, (size_t)n * 3 * D * sizeof(float), cudaMemcpyHostToDevice);
            k_tf_attn<<<n * nh, dh>>>(dqkv, da, dat, n, D, nh);
            cudaDeviceSynchronize();
            cudaMemcpy(ra, da, (size_t)n * D * sizeof(float), cudaMemcpyDeviceToHost);
        }
        for (i2 = 0; i2 < n * D; i2++) {
            double dv = fabs((double)ra[i2] - (double)ha[i2]);

            if (dv > 2e-4) bad2++;
            if (dv > mx2) mx2 = dv;
        }
        printf("attention:   n=%d D=%d head=%d  maxdiff=%.3e  over-2e-4=%d\n",
               n, D, nh, mx2, bad2);
    }

    /* ---- GELU ---- */
    {
        int i2, bad3 = 0;
        float *gx = (float *)malloc((size_t)n * D * sizeof(float));
        float *rg = (float *)malloc((size_t)n * D * sizeof(float));
        float *dg = 0;
        double mx3 = 0.0;

        if (!gx || !rg) return 1;
        for (i2 = 0; i2 < n * D; i2++)
            gx[i2] = ((float)rand() / (float)RAND_MAX - 0.5f) * 6.0f;
        cudaMalloc(&dg, (size_t)n * D * sizeof(float));
        cudaMemcpy(dg, gx, (size_t)n * D * sizeof(float), cudaMemcpyHostToDevice);
        k_tf_gelu<<<(unsigned)((n * D + 255) / 256), 256>>>(dg, n * D);
        cudaDeviceSynchronize();
        cudaMemcpy(rg, dg, (size_t)n * D * sizeof(float), cudaMemcpyDeviceToHost);
        for (i2 = 0; i2 < n * D; i2++) {
            double v = (double)gx[i2];
            double ex = 0.5 * v * (1.0 + tanh(0.7978845608028654 * (v + 0.044715 * v * v * v)));
            double dv = fabs((double)rg[i2] - ex);

            if (dv > 2e-4) bad3++;
            if (dv > mx3) mx3 = dv;
        }
        printf("gelu:        n=%d D=%d  maxdiff=%.3e  over-2e-4=%d\n",
               n, D, mx3, bad3);
    }

    /* ---- 反向：GEMM 的三个梯度 ---- */
    {
        int KW = D, OW = 3 * D, i4, k4, o4, i5, b1 = 0, b2 = 0, b3 = 0;
        size_t na = (size_t)n * KW, nw = (size_t)KW * OW;
        float *hA, *hD, *hW, *hda, *hdw, *hdb, *rda, *rdw, *rdb;
        float *dA = 0, *dD = 0, *dW = 0, *gda = 0, *gdw = 0, *gdb = 0;
        double mA = 0.0, mW = 0.0, mB = 0.0;

        hA = (float *)malloc(na * sizeof(float));
        hD = (float *)malloc((size_t)n * OW * sizeof(float));
        hW = (float *)malloc(nw * sizeof(float));
        hda = (float *)malloc(na * sizeof(float));
        hdw = (float *)malloc(nw * sizeof(float));
        hdb = (float *)malloc((size_t)OW * sizeof(float));
        rda = (float *)malloc(na * sizeof(float));
        rdw = (float *)malloc(nw * sizeof(float));
        rdb = (float *)malloc((size_t)OW * sizeof(float));
        if (!hA || !hD || !hW || !hda || !hdw || !hdb || !rda || !rdw || !rdb) return 1;
        for (i4 = 0; i4 < (int)na; i4++) hA[i4] = ((float)rand() / (float)RAND_MAX - 0.5f);
        for (i4 = 0; i4 < n * OW; i4++) hD[i4] = ((float)rand() / (float)RAND_MAX - 0.5f);
        for (i4 = 0; i4 < (int)nw; i4++) hW[i4] = ((float)rand() / (float)RAND_MAX - 0.5f);
        for (i4 = 0; i4 < n; i4++)
            for (k4 = 0; k4 < KW; k4++) {
                double s = 0.0;

                for (o4 = 0; o4 < OW; o4++)
                    s += (double)hD[(size_t)i4 * OW + o4] * (double)hW[(size_t)k4 * OW + o4];
                hda[(size_t)i4 * KW + k4] = (float)s;
            }
        for (k4 = 0; k4 < KW; k4++)
            for (o4 = 0; o4 < OW; o4++) {
                double s = 0.0;

                for (i5 = 0; i5 < n; i5++)
                    s += (double)hA[(size_t)i5 * KW + k4] * (double)hD[(size_t)i5 * OW + o4];
                hdw[(size_t)k4 * OW + o4] = (float)s;
            }
        for (o4 = 0; o4 < OW; o4++) {
            double s = 0.0;

            for (i4 = 0; i4 < n; i4++) s += (double)hD[(size_t)i4 * OW + o4];
            hdb[o4] = (float)s;
        }
        cudaMalloc(&dA, na * sizeof(float));
        cudaMalloc(&dD, (size_t)n * OW * sizeof(float));
        cudaMalloc(&dW, nw * sizeof(float));
        cudaMalloc(&gda, na * sizeof(float));
        cudaMalloc(&gdw, nw * sizeof(float));
        cudaMalloc(&gdb, (size_t)OW * sizeof(float));
        cudaMemcpy(dA, hA, na * sizeof(float), cudaMemcpyHostToDevice);
        cudaMemcpy(dD, hD, (size_t)n * OW * sizeof(float), cudaMemcpyHostToDevice);
        cudaMemcpy(dW, hW, nw * sizeof(float), cudaMemcpyHostToDevice);
        cudaMemset(gdw, 0, nw * sizeof(float));
        cudaMemset(gdb, 0, (size_t)OW * sizeof(float));
        tf_mm_da(dD, dW, gda, n, KW, OW);
        tf_mm_dw(dA, dD, gdw, n, KW, OW);
        tf_mm_db(dD, gdb, n, OW);
        cudaDeviceSynchronize();
        cudaMemcpy(rda, gda, na * sizeof(float), cudaMemcpyDeviceToHost);
        cudaMemcpy(rdw, gdw, nw * sizeof(float), cudaMemcpyDeviceToHost);
        cudaMemcpy(rdb, gdb, (size_t)OW * sizeof(float), cudaMemcpyDeviceToHost);
        for (i4 = 0; i4 < (int)na; i4++) {
            double v = fabs((double)rda[i4] - (double)hda[i4]);

            if (v > 2e-4) b1++;
            if (v > mA) mA = v;
        }
        for (i4 = 0; i4 < (int)nw; i4++) {
            double v = fabs((double)rdw[i4] - (double)hdw[i4]);

            if (v > 2e-4) b2++;
            if (v > mW) mW = v;
        }
        for (i4 = 0; i4 < OW; i4++) {
            double v = fabs((double)rdb[i4] - (double)hdb[i4]);

            if (v > 2e-4) b3++;
            if (v > mB) mB = v;
        }
        printf("bwd-gemm:    n=%d kw=%d ow=%d  da=%.3e(%d) dw=%.3e(%d) db=%.3e(%d)\n",
               n, KW, OW, mA, b1, mW, b2, mB, b3);
    }

    /* ---- 反向：GELU ---- */
    {
        int i4, b4 = 0, cnt = n * D;
        float *hv, *hdy, *hg, *rg, *dv = 0, *ddy = 0, *dg = 0;
        double m4 = 0.0;

        hv = (float *)malloc((size_t)cnt * sizeof(float));
        hdy = (float *)malloc((size_t)cnt * sizeof(float));
        hg = (float *)malloc((size_t)cnt * sizeof(float));
        rg = (float *)malloc((size_t)cnt * sizeof(float));
        if (!hv || !hdy || !hg || !rg) return 1;
        for (i4 = 0; i4 < cnt; i4++) {
            hv[i4] = ((float)rand() / (float)RAND_MAX - 0.5f) * 6.0f;
            hdy[i4] = ((float)rand() / (float)RAND_MAX - 0.5f);
        }
        cudaMalloc(&dv, (size_t)cnt * sizeof(float));
        cudaMalloc(&ddy, (size_t)cnt * sizeof(float));
        cudaMalloc(&dg, (size_t)cnt * sizeof(float));
        cudaMemcpy(dv, hv, (size_t)cnt * sizeof(float), cudaMemcpyHostToDevice);
        cudaMemcpy(ddy, hdy, (size_t)cnt * sizeof(float), cudaMemcpyHostToDevice);
        k_tf_gelu_bwd<<<(unsigned)((cnt + 255) / 256), 256>>>(dv, ddy, dg, cnt);
        cudaDeviceSynchronize();
        cudaMemcpy(rg, dg, (size_t)cnt * sizeof(float), cudaMemcpyDeviceToHost);
        for (i4 = 0; i4 < cnt; i4++) {
            const double c = 0.7978845608028654;
            double x = (double)hv[i4];
            double t = tanh(c * (x + 0.044715 * x * x * x));
            double g = 0.5 * (1.0 + t) +
                       0.5 * x * (1.0 - t * t) * c * (1.0 + 3.0 * 0.044715 * x * x);
            double ex = (double)hdy[i4] * g;
            double v = fabs((double)rg[i4] - ex);

            if (v > 2e-4) b4++;
            if (v > m4) m4 = v;
        }
        printf("bwd-gelu:    cnt=%d  maxdiff=%.3e  over-2e-4=%d\n", cnt, m4, b4);
        (void)hg;
    }

    /* ---- 反向：LayerNorm ---- */
    {
        int i4, d4, b5 = 0;
        float *lx, *ldy, *lw, *ldx, *ldw, *ldb, *r5x, *r5w, *r5b;
        float *d5x = 0, *d5y = 0, *d5w = 0, *d5b = 0, *d5W = 0, *d5dx = 0;
        double m5x = 0.0, m5w = 0.0, m5b = 0.0;
        const double eps = 1e-5;

        lx = (float *)malloc((size_t)n * D * sizeof(float));
        ldy = (float *)malloc((size_t)n * D * sizeof(float));
        lw = (float *)malloc((size_t)D * sizeof(float));
        ldx = (float *)malloc((size_t)n * D * sizeof(float));
        ldw = (float *)malloc((size_t)D * sizeof(float));
        ldb = (float *)malloc((size_t)D * sizeof(float));
        r5x = (float *)malloc((size_t)n * D * sizeof(float));
        r5w = (float *)malloc((size_t)D * sizeof(float));
        r5b = (float *)malloc((size_t)D * sizeof(float));
        if (!lx || !ldy || !lw || !ldx || !ldw || !ldb || !r5x || !r5w || !r5b) return 1;
        for (i4 = 0; i4 < n * D; i4++) {
            lx[i4] = ((float)rand() / (float)RAND_MAX - 0.5f) * 4.0f;
            ldy[i4] = ((float)rand() / (float)RAND_MAX - 0.5f);
        }
        for (d4 = 0; d4 < D; d4++) lw[d4] = 0.5f + (float)rand() / (float)RAND_MAX;
        for (d4 = 0; d4 < D; d4++) { ldw[d4] = 0.0f; ldb[d4] = 0.0f; }
        for (i4 = 0; i4 < n; i4++) {
            double mu = 0.0, var = 0.0, rs, s1 = 0.0, s2 = 0.0;
            int d5;

            for (d5 = 0; d5 < D; d5++) mu += (double)lx[(size_t)i4 * D + d5];
            mu /= (double)D;
            for (d5 = 0; d5 < D; d5++) {
                double u = (double)lx[(size_t)i4 * D + d5] - mu;

                var += u * u;
            }
            var /= (double)D;
            rs = 1.0 / sqrt(var + eps);
            for (d5 = 0; d5 < D; d5++) {
                double xh = ((double)lx[(size_t)i4 * D + d5] - mu) * rs;
                double dyh = (double)ldy[(size_t)i4 * D + d5] * (double)lw[d5];

                s1 += dyh;
                s2 += dyh * xh;
            }
            s1 /= (double)D;
            s2 /= (double)D;
            for (d5 = 0; d5 < D; d5++) {
                double xh = ((double)lx[(size_t)i4 * D + d5] - mu) * rs;
                double dyh = (double)ldy[(size_t)i4 * D + d5] * (double)lw[d5];

                ldx[(size_t)i4 * D + d5] = (float)((dyh - s1 - xh * s2) * rs);
                ldw[d5] += (float)((double)ldy[(size_t)i4 * D + d5] * xh);
                ldb[d5] += ldy[(size_t)i4 * D + d5];
            }
        }
        cudaMalloc(&d5x, (size_t)n * D * sizeof(float));
        cudaMalloc(&d5y, (size_t)n * D * sizeof(float));
        cudaMalloc(&d5dx, (size_t)n * D * sizeof(float));
        cudaMalloc(&d5W, (size_t)D * sizeof(float));
        cudaMalloc(&d5w, (size_t)D * sizeof(float));
        cudaMalloc(&d5b, (size_t)D * sizeof(float));
        cudaMemcpy(d5x, lx, (size_t)n * D * sizeof(float), cudaMemcpyHostToDevice);
        cudaMemcpy(d5y, ldy, (size_t)n * D * sizeof(float), cudaMemcpyHostToDevice);
        cudaMemcpy(d5W, lw, (size_t)D * sizeof(float), cudaMemcpyHostToDevice);
        cudaMemset(d5w, 0, (size_t)D * sizeof(float));
        cudaMemset(d5b, 0, (size_t)D * sizeof(float));
        k_tf_ln_bwd<<<n, 256>>>(d5y, d5x, d5W, d5dx, D);
        k_tf_ln_dwb<<<(D + 255) / 256, 256>>>(d5y, d5x, d5W, n, D, d5w, d5b);
        cudaDeviceSynchronize();
        cudaMemcpy(r5x, d5dx, (size_t)n * D * sizeof(float), cudaMemcpyDeviceToHost);
        cudaMemcpy(r5w, d5w, (size_t)D * sizeof(float), cudaMemcpyDeviceToHost);
        cudaMemcpy(r5b, d5b, (size_t)D * sizeof(float), cudaMemcpyDeviceToHost);
        for (i4 = 0; i4 < n * D; i4++) {
            double v = fabs((double)r5x[i4] - (double)ldx[i4]);

            if (v > 2e-4) b5++;
            if (v > m5x) m5x = v;
        }
        for (d4 = 0; d4 < D; d4++) {
            double v = fabs((double)r5w[d4] - (double)ldw[d4]);

            if (v > 2e-4) b5++;
            if (v > m5w) m5w = v;
        }
        for (d4 = 0; d4 < D; d4++) {
            double v = fabs((double)r5b[d4] - (double)ldb[d4]);

            if (v > 2e-4) b5++;
            if (v > m5b) m5b = v;
        }
        printf("bwd-ln:      n=%d D=%d  dx=%.3e dw=%.3e db=%.3e  over-2e-4=%d\n",
               n, D, m5x, m5w, m5b, b5);
    }

    /* ---- 反向：因果注意力 ---- */
    {
        int nh = (int)BP_HEAD, dh = D / nh, i4, h4, b6 = 0;
        float *hq, *hdya, *ha6, *rh6;
        float *dq6 = 0, *dqkv6 = 0, *da6 = 0, *dat6 = 0, *o6 = 0;
        double p6[AE_CTX_MAX], lg6[AE_CTX_MAX];
        double m6 = 0.0;

        hq = (float *)malloc((size_t)n * 3 * D * sizeof(float));
        hdya = (float *)malloc((size_t)n * D * sizeof(float));
        ha6 = (float *)malloc((size_t)n * 3 * D * sizeof(float));
        rh6 = (float *)malloc((size_t)n * 3 * D * sizeof(float));
        if (!hq || !hdya || !ha6 || !rh6) return 1;
        for (i4 = 0; i4 < n * 3 * D; i4++) hq[i4] = ((float)rand() / (float)RAND_MAX - 0.5f);
        for (i4 = 0; i4 < n * D; i4++) hdya[i4] = ((float)rand() / (float)RAND_MAX - 0.5f);
        memset(ha6, 0, (size_t)n * 3 * D * sizeof(float));
        for (i4 = 0; i4 < n; i4++)
            for (h4 = 0; h4 < nh; h4++) {
                int off = h4 * dh, j5, d5;
                double sdp = 0.0;

                for (j5 = 0; j5 <= i4; j5++) {
                    double s = 0.0;

                    for (d5 = 0; d5 < dh; d5++)
                        s += (double)hq[(size_t)i4 * 3 * D + off + d5] *
                             (double)hq[(size_t)j5 * 3 * D + D + off + d5];
                    lg6[j5] = s / sqrt((double)dh);
                }
                {
                    double mx = -1e30, sm = 0.0;

                    for (j5 = 0; j5 <= i4; j5++) if (lg6[j5] > mx) mx = lg6[j5];
                    for (j5 = 0; j5 <= i4; j5++) { lg6[j5] = exp(lg6[j5] - mx); sm += lg6[j5]; }
                    for (j5 = 0; j5 <= i4; j5++) p6[j5] = lg6[j5] / sm;
                }
                for (j5 = 0; j5 <= i4; j5++) {
                    double s = 0.0;

                    for (d5 = 0; d5 < dh; d5++)
                        s += (double)hdya[(size_t)i4 * D + off + d5] *
                             (double)hq[(size_t)j5 * 3 * D + 2 * D + off + d5];
                    lg6[j5] = s;
                }
                for (j5 = 0; j5 <= i4; j5++) sdp += p6[j5] * lg6[j5];
                for (j5 = 0; j5 <= i4; j5++) {
                    double dl = p6[j5] * (lg6[j5] - sdp) / sqrt((double)dh);

                    for (d5 = 0; d5 < dh; d5++) {
                        double qv = (double)hq[(size_t)i4 * 3 * D + off + d5];
                        double kv = (double)hq[(size_t)j5 * 3 * D + D + off + d5];
                        double vv = (double)hdya[(size_t)i4 * D + off + d5];

                        ha6[(size_t)i4 * 3 * D + off + d5] += dl * kv;
                        ha6[(size_t)j5 * 3 * D + D + off + d5] += dl * qv;
                        ha6[(size_t)j5 * 3 * D + 2 * D + off + d5] += p6[j5] * vv;
                    }
                }
            }
        cudaMalloc(&dq6, (size_t)n * 3 * D * sizeof(float));
        cudaMalloc(&dqkv6, (size_t)n * 3 * D * sizeof(float));
        cudaMalloc(&da6, (size_t)n * D * sizeof(float));
        cudaMalloc(&dat6, (size_t)n * nh * n * sizeof(float));
        cudaMalloc(&o6, (size_t)n * D * sizeof(float));
        cudaMemcpy(dq6, hq, (size_t)n * 3 * D * sizeof(float), cudaMemcpyHostToDevice);
        cudaMemcpy(da6, hdya, (size_t)n * D * sizeof(float), cudaMemcpyHostToDevice);
        k_tf_attn<<<n * nh, dh>>>(dq6, o6, dat6, n, D, nh);
        cudaMemset(dqkv6, 0, (size_t)n * 3 * D * sizeof(float));
        k_tf_attn_bwd<<<n * nh, dh>>>(dq6, dat6, da6, dqkv6, n, D, nh);
        cudaDeviceSynchronize();
        cudaMemcpy(rh6, dqkv6, (size_t)n * 3 * D * sizeof(float), cudaMemcpyDeviceToHost);
        for (i4 = 0; i4 < n * 3 * D; i4++) {
            double v = fabs((double)rh6[i4] - (double)ha6[i4]);

            if (v > 2e-4) b6++;
            if (v > m6) m6 = v;
        }
        printf("bwd-attn:    n=%d D=%d head=%d  maxdiff=%.3e  over-2e-4=%d\n", n, D, nh, m6, b6);
    }

    /* ---- 整条层循环：随机权重跑 L 层，验不炸、看耗时 ---- */
    {
        struct bp_dev_tf tf;
        struct bp_dev_tf_lay one, gv;
        unsigned char *dmem = 0;
        size_t nb = bp_dev_tf_bytes();
        size_t lf = bp_dev_tf_lflt(), lfw = lf * (size_t)BP_LAYER;
        struct tf_cach *cach;   /* 每层一份——反向要用每层自己的 h1/qkv/att，共用一份只有末层是对的 */
        float *hb, *dx2 = 0, *ro;
        int l2, bad4 = 0, i3;
        clock_t c0, c1;
        cudaError_t e;

        hb = (float *)malloc(lfw * sizeof(float));
        ro = (float *)malloc((size_t)n * D * sizeof(float));
        cach = (struct tf_cach *)calloc((size_t)BP_LAYER, sizeof(struct tf_cach));
        if (!hb || !ro || !cach) return 1;
        for (i3 = 0; i3 < (int)lfw; i3++)
            hb[i3] = ((float)rand() / (float)RAND_MAX - 0.5f) * 0.02f;
        /* 两个 LN 的 weight 设 1、bias 设 0，否则 0.02 的权重层层衰减，12 层后就归零了。 */
        for (l2 = 0; l2 < (int)BP_LAYER; l2++) {
            float *b2 = hb + (size_t)l2 * lf;
            size_t o2 = (size_t)2 * D + (size_t)3 * D * D + (size_t)3 * D + (size_t)D + (size_t)D * D;

            for (i3 = 0; i3 < D; i3++) {
                b2[i3] = 1.0f;
                b2[D + i3] = 0.0f;
                b2[o2 + i3] = 1.0f;
                b2[o2 + D + i3] = 0.0f;
            }
        }
        e = cudaMalloc(&dmem, nb);
        if (e != cudaSuccess) {
            fprintf(stderr, "tfsel: layer loop malloc %zu B: %s\n", nb, cudaGetErrorString(e));
            return 1;
        }
        {
            size_t fr = 0, tt = 0;

            cudaMemGetInfo(&fr, &tt);
            fprintf(stderr, "tfsel: loop block %.1f MB, free after malloc %.1f MB of %.1f MB\n",
                    (double)nb / 1048576.0, (double)fr / 1048576.0, (double)tt / 1048576.0);
        }
        bp_dev_tf_bind(&tf, dmem);
        /* 权重段不是从 dmem 开头开始的（前面还有 wte/wpe），必须按 tf.lay 落进去。 */
        cudaMemcpy(tf.lay, hb, lfw * sizeof(float), cudaMemcpyHostToDevice);
        cudaMalloc(&dx2, (size_t)n * D * sizeof(float));
        for (l2 = 0; l2 < (int)BP_LAYER; l2++)
            if (tf_cach_alloc(&cach[l2], n, D, (int)BP_FF, (int)BP_HEAD)) {
                fprintf(stderr, "tfsel: cache alloc failed at L%d\n", l2);
                return 1;
            }
        cudaMemcpy(dx2, hx, (size_t)n * D * sizeof(float), cudaMemcpyHostToDevice);
        cudaDeviceSynchronize();
        c0 = clock();
        for (l2 = 0; l2 < tf.L; l2++) {
            bp_dev_tf_lbind(&one, tf.lay + (size_t)l2 * lf);
            tf_layer_fwd(&one, dx2, n, D, (int)BP_FF, (int)BP_HEAD, &cach[l2]);
        }
        e = cudaDeviceSynchronize();
        c1 = clock();
        cudaMemcpy(ro, dx2, (size_t)n * D * sizeof(float), cudaMemcpyDeviceToHost);
        for (i3 = 0; i3 < n * D; i3++)
            if (!(ro[i3] == ro[i3]) || fabsf(ro[i3]) > 1e6f) bad4++;
        printf("layer-loop:  L=%d n=%d D=%d head=%d ff=%d  %.2f ms  nan-or-huge=%d  %s\n",
               tf.L, n, D, (int)BP_HEAD, (int)BP_FF,
               1000.0 * (double)(c1 - c0) / (double)CLOCKS_PER_SEC, bad4,
               e == cudaSuccess ? "ok" : cudaGetErrorString(e));

        /* 反向：dy 取名前向出层值，双缓冲交替，走回第 0 层 */
        {
            float *dyb = 0, *dxb = 0, *dffn = 0, *dff = 0, *dh2 = 0;
            float *dxa2 = 0, *dao2 = 0, *dqkv2 = 0, *dh1b = 0;
            int l3, nz = 0, i6;
            double mB2 = 0.0;
            float *gb;

            cudaMalloc(&dyb, (size_t)n * D * sizeof(float));
            cudaMalloc(&dxb, (size_t)n * D * sizeof(float));
            cudaMalloc(&dffn, (size_t)n * (size_t)BP_FF * sizeof(float));
            cudaMalloc(&dff, (size_t)n * (size_t)BP_FF * sizeof(float));
            cudaMalloc(&dh2, (size_t)n * D * sizeof(float));
            cudaMalloc(&dxa2, (size_t)n * D * sizeof(float));
            cudaMalloc(&dao2, (size_t)n * D * sizeof(float));
            cudaMalloc(&dqkv2, (size_t)n * 3 * D * sizeof(float));
            cudaMalloc(&dh1b, (size_t)n * D * sizeof(float));
            cudaMemcpy(dyb, dx2, (size_t)n * D * sizeof(float), cudaMemcpyDeviceToDevice);
            cudaMemset(tf.glay, 0, lfw * sizeof(float));
            cudaMemset(tf.glnf, 0, (size_t)BP_EMB * 2 * sizeof(float));
            cudaDeviceSynchronize();
            c0 = clock();
            for (l3 = tf.L - 1; l3 >= 0; l3--) {
                int even = (tf.L - 1 - l3) & 1;

                bp_dev_tf_lbind(&one, tf.lay + (size_t)l3 * lf);
                bp_dev_tf_lbind(&gv, tf.glay + (size_t)l3 * lf);
                tf_layer_bwd(&one, &gv, n, D, (int)BP_FF, (int)BP_HEAD, &cach[l3],
                             even ? dxb : dyb, even ? dyb : dxb,
                             dffn, dff, dh2, dxa2, dao2, dqkv2, dh1b);
            }
            {
                cudaError_t e2 = cudaDeviceSynchronize();

                c1 = clock();
                gb = (float *)malloc(lfw * sizeof(float));
                cudaMemcpy(gb, tf.glay, lfw * sizeof(float), cudaMemcpyDeviceToHost);
                for (i6 = 0; i6 < (int)lfw; i6++) {
                    if (!(gb[i6] == gb[i6])) { nz = -1; break; }
                    if (gb[i6] != 0.0f) nz++;
                    if (fabsf(gb[i6]) > (float)mB2) mB2 = fabsf(gb[i6]);
                }
                printf("layer-bwd:   L=%d  %.2f ms  grad-nonzero=%d/%d  max|g|=%.3e  %s\n",
                       tf.L, 1000.0 * (double)(c1 - c0) / (double)CLOCKS_PER_SEC,
                       nz, (int)lfw, mB2, e2 == cudaSuccess ? "ok" : cudaGetErrorString(e2));
                {
                    /* 分层看梯度是不是只落在一处：第 0 层与最末层各取几个首元素 */
                    struct bp_dev_tf_lay gz;
                    float pr[10];

                    bp_dev_tf_lbind(&gz, tf.glay);
                    cudaMemcpy(&pr[0], gz.ln1w, 4, cudaMemcpyDeviceToHost);
                    cudaMemcpy(&pr[1], gz.wf1, 4, cudaMemcpyDeviceToHost);
                    cudaMemcpy(&pr[2], gz.wf2, 4, cudaMemcpyDeviceToHost);
                    cudaMemcpy(&pr[3], gz.wqkv, 4, cudaMemcpyDeviceToHost);
                    cudaMemcpy(&pr[4], gz.bf2, 4, cudaMemcpyDeviceToHost);
                    bp_dev_tf_lbind(&gz, tf.glay + (size_t)(tf.L - 1) * lf);
                    cudaMemcpy(&pr[5], gz.ln1w, 4, cudaMemcpyDeviceToHost);
                    cudaMemcpy(&pr[6], gz.wf2, 4, cudaMemcpyDeviceToHost);
                    cudaMemcpy(&pr[7], gz.wqkv, 4, cudaMemcpyDeviceToHost);
                    printf("  probe L0: ln1w=%.3e wf1=%.3e wf2=%.3e wqkv=%.3e bf2=%.3e\n",
                           pr[0], pr[1], pr[2], pr[3], pr[4]);
                    printf("  probe L9: ln1w=%.3e wf2=%.3e wqkv=%.3e\n", pr[5], pr[6], pr[7]);
                    cudaMemcpy(&pr[8], cach[tf.L - 1].ga, 4, cudaMemcpyDeviceToHost);
                    cudaMemcpy(&pr[9], dyb, 4, cudaMemcpyDeviceToHost);
                    printf("  probe src: ga[0]=%.3e dyb[0]=%.3e\n", pr[8], pr[9]);
                }
                {
                    /*
                     * 单层数值梯度对拍：J = sum(该层输出)，只动 wf2[0]。
                     * 上面的 12 层反向共用一份 cach（已知缺陷），所以这里单独跑单层——
                     * 验的是 tf_layer_fwd 与 tf_layer_bwd 这一对是否真互逆。
                     */
                    struct bp_dev_tf_lay gy;
                    const float eps = 1.0e-3f;
                    float ws = 0.0f, wv = 0.0f, gdv = 0.0f;
                    double Jp = 0.0, Jm = 0.0, num;
                    float *x3 = 0, *dya = 0, *hone;
                    float *hout;

                    hone = (float *)malloc((size_t)n * D * sizeof(float));
                    hout = (float *)malloc((size_t)n * D * sizeof(float));
                    bp_dev_tf_lbind(&one, tf.lay);
                    bp_dev_tf_lbind(&gy, tf.glay);
                    cudaMalloc(&x3, (size_t)n * D * sizeof(float));
                    cudaMalloc(&dya, (size_t)n * D * sizeof(float));
                    if (hone && hout && x3 && dya) {
                        cudaMemcpy(&ws, one.wf2, 4, cudaMemcpyDeviceToHost);

                        wv = ws + eps;
                        cudaMemcpy(one.wf2, &wv, 4, cudaMemcpyHostToDevice);
                        cudaMemcpy(x3, hx, (size_t)n * D * sizeof(float), cudaMemcpyHostToDevice);
                        tf_layer_fwd(&one, x3, n, D, (int)BP_FF, (int)BP_HEAD, &cach[0]);
                        cudaMemcpy(hout, x3, (size_t)n * D * sizeof(float), cudaMemcpyDeviceToHost);
                        for (i6 = 0; i6 < n * D; i6++) Jp += (double)hout[i6];

                        wv = ws - eps;
                        cudaMemcpy(one.wf2, &wv, 4, cudaMemcpyHostToDevice);
                        cudaMemcpy(x3, hx, (size_t)n * D * sizeof(float), cudaMemcpyHostToDevice);
                        tf_layer_fwd(&one, x3, n, D, (int)BP_FF, (int)BP_HEAD, &cach[0]);
                        cudaMemcpy(hout, x3, (size_t)n * D * sizeof(float), cudaMemcpyDeviceToHost);
                        for (i6 = 0; i6 < n * D; i6++) Jm += (double)hout[i6];

                        /* 权重复原，再前向一次把 cache 填成 w 处的值 */
                        cudaMemcpy(one.wf2, &ws, 4, cudaMemcpyHostToDevice);
                        cudaMemcpy(x3, hx, (size_t)n * D * sizeof(float), cudaMemcpyHostToDevice);
                        tf_layer_fwd(&one, x3, n, D, (int)BP_FF, (int)BP_HEAD, &cach[0]);

                        for (i6 = 0; i6 < n * D; i6++) hone[i6] = 1.0f;
                        cudaMemcpy(dya, hone, (size_t)n * D * sizeof(float), cudaMemcpyHostToDevice);
                        cudaMemset(tf.glay, 0, lfw * sizeof(float));
                        tf_layer_bwd(&one, &gy, n, D, (int)BP_FF, (int)BP_HEAD, &cach[0],
                                     dya, x3, dffn, dff, dh2, dxa2, dao2, dqkv2, dh1b);
                        cudaMemcpy(&gdv, gy.wf2, 4, cudaMemcpyDeviceToHost);

                        num = (Jp - Jm) / (2.0 * (double)eps);
                        printf("grad-check:  dwf2[0] num=%+.6e dev=%+.6e rel=%.3e\n",
                               num, (double)gdv, fabs(num - (double)gdv) / (fabs(num) + 1e-30));
                    }
                    free(hone);
                    free(hout);
                }
                {
                    /*
                     * 12 层复合数值梯度：J = 0.5*sum(out^2)，dy 取前向出层值，
                     * 与上面 layer-bwd 的口径一致（那里 dyb 就是 dx2），所以
                     * gy 的梯度可以直接拿来比，验的是整条链而不是单层。
                     */
                    struct bp_dev_tf_lay o5, g5, o6;
                    const float e4 = 1.0e-3f;
                    float ws0 = 0.0f, wv0 = 0.0f, gd0 = 0.0f, *x4 = 0, *ho4;
                    double Jp = 0.0, Jm = 0.0, n4;
                    int l5, i8;

                    ho4 = (float *)malloc((size_t)n * D * sizeof(float));
                    cudaMalloc(&x4, (size_t)n * D * sizeof(float));
                    if (ho4 && x4) {
                        bp_dev_tf_lbind(&o5, tf.lay);
                        bp_dev_tf_lbind(&g5, tf.glay);
                        cudaMemcpy(&ws0, o5.wf2, 4, cudaMemcpyDeviceToHost);

                        wv0 = ws0 + e4;
                        cudaMemcpy(o5.wf2, &wv0, 4, cudaMemcpyHostToDevice);
                        cudaMemcpy(x4, hx, (size_t)n * D * sizeof(float), cudaMemcpyHostToDevice);
                        for (l5 = 0; l5 < tf.L; l5++) {
                            bp_dev_tf_lbind(&o6, tf.lay + (size_t)l5 * lf);
                            tf_layer_fwd(&o6, x4, n, D, (int)BP_FF, (int)BP_HEAD, &cach[l5]);
                        }
                        cudaMemcpy(ho4, x4, (size_t)n * D * sizeof(float), cudaMemcpyDeviceToHost);
                        for (i8 = 0; i8 < n * D; i8++) Jp += 0.5 * (double)ho4[i8] * (double)ho4[i8];

                        wv0 = ws0 - e4;
                        cudaMemcpy(o5.wf2, &wv0, 4, cudaMemcpyHostToDevice);
                        cudaMemcpy(x4, hx, (size_t)n * D * sizeof(float), cudaMemcpyHostToDevice);
                        for (l5 = 0; l5 < tf.L; l5++) {
                            bp_dev_tf_lbind(&o6, tf.lay + (size_t)l5 * lf);
                            tf_layer_fwd(&o6, x4, n, D, (int)BP_FF, (int)BP_HEAD, &cach[l5]);
                        }
                        cudaMemcpy(ho4, x4, (size_t)n * D * sizeof(float), cudaMemcpyDeviceToHost);
                        for (i8 = 0; i8 < n * D; i8++) Jm += 0.5 * (double)ho4[i8] * (double)ho4[i8];

                        /*
                         * 单层对拍那段 memset 过 tf.glay，12 层的梯度已经没了。
                         * 这里自己重跑一遍：权重复原 → 前向把 cach 填成 ws0 处 →
                         * 12 层反向，dy 取前向出层值（与 J = 0.5*sum(out^2) 同口径）。
                         */
                        cudaMemcpy(o5.wf2, &ws0, 4, cudaMemcpyHostToDevice);
                        cudaMemcpy(x4, hx, (size_t)n * D * sizeof(float), cudaMemcpyHostToDevice);
                        for (l5 = 0; l5 < tf.L; l5++) {
                            bp_dev_tf_lbind(&o6, tf.lay + (size_t)l5 * lf);
                            tf_layer_fwd(&o6, x4, n, D, (int)BP_FF, (int)BP_HEAD, &cach[l5]);
                        }
                        cudaMemcpy(dyb, x4, (size_t)n * D * sizeof(float), cudaMemcpyDeviceToDevice);
                        cudaMemset(tf.glay, 0, lfw * sizeof(float));
                        for (l3 = tf.L - 1; l3 >= 0; l3--) {
                            int ev2 = (tf.L - 1 - l3) & 1;

                            bp_dev_tf_lbind(&o6, tf.lay + (size_t)l3 * lf);
                            bp_dev_tf_lbind(&g5, tf.glay + (size_t)l3 * lf);
                            tf_layer_bwd(&o6, &g5, n, D, (int)BP_FF, (int)BP_HEAD, &cach[l3],
                                         ev2 ? dxb : dyb, ev2 ? dyb : dxb,
                                         dffn, dff, dh2, dxa2, dao2, dqkv2, dh1b);
                        }
                        bp_dev_tf_lbind(&g5, tf.glay);
                        cudaMemcpy(&gd0, g5.wf2, 4, cudaMemcpyDeviceToHost);
                        n4 = (Jp - Jm) / (2.0 * (double)e4);
                        printf("grad-12L:    dwf2[0] num=%+.6e dev=%+.6e rel=%.3e\n",
                               n4, (double)gd0, fabs(n4 - (double)gd0) / (fabs(n4) + 1e-30));
                    }
                    free(ho4);
                }
            }
        }
    }

    {
        float *got = (float *)malloc((size_t)n * O * sizeof(float));
        float *gotl = (float *)malloc((size_t)n * D * sizeof(float));

        if (!got || !gotl) return 1;
        cudaMemcpy(gotl, dy, (size_t)n * D * sizeof(float), cudaMemcpyDeviceToHost);
        cudaMemcpy(got, dq, (size_t)n * O * sizeof(float), cudaMemcpyDeviceToHost);
        for (i = 0; i < n * D; i++) {
            double dv = fabs((double)gotl[i] - (double)hh[i]);
            if (dv > 2e-4) bad++;
            if (dv > mx) mx = dv;
        }
        printf("layer-norm:  n=%d D=%d  maxdiff=%.3e  over-2e-4=%d\n", n, D, mx, bad);
        mx = 0.0; bad = 0;
        for (i = 0; i < n * O; i++) {
            double dv = fabs((double)got[i] - (double)hq[i]);
            if (dv > 2e-4) bad++;
            if (dv > mx) mx = dv;
        }
        printf("qkv-gemm:    n=%d D=%d out=%d  maxdiff=%.3e  over-2e-4=%d\n", n, D, O, mx, bad);
        free(got); free(gotl);
    }

    free(hx); free(hh); free(hy); free(hw); free(hb); free(hq);
    return bad == 0 ? 0 : 1;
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
    int slot_cnt;       /* 状态槽的块数：许诺层按驻留块数给，不给就等于 nblk */
    int shard_n;        /* 分片机绑片的片数：0 = 不绑，块走全局跨步 */
    int bsz;
    int batch;
    int is_flow;
    int is_train;
    int is_learn;
    int shb;                /* 每窗 BP_IN 份 px/din + 位图与并集表；BP_* 是运行时量，下面才够算 */
    int shb_run;            /* k_run 逐窗跑，共享只要一窗；批版的 193 KB 本机装不下 */
    int is_eval;
    side_mom sm;            /* 主件八张动量表的地址清单（旁路 mom.bin 用） */
    void *ce_ptr = NULL;    /* 连接账设备地址（旁路 connce.bin 用） */

    /* 形状表先铺档名缺省值：下面每一处 BP_* 都指着它。读到 .state 头之后再覆盖。 */
    ae_shape_rt_init();
    if (getenv("BP_SHAPE"))
        fprintf(stderr,
                "shape: dim=%u ctx=%u hid=%u vocab=%u layer=%u head=%u ff=%u"
                " | cv=%u/%u l1=%u/%u l2w=%u"
                " | st=%zu B gr=%zu B tf=%zu B lflt=%zu\n",
                (unsigned)ATT_DIM, (unsigned)ATT_CTX, (unsigned)BP_HID,
                (unsigned)BP_VOCAB, (unsigned)BP_LAYER, (unsigned)BP_HEAD,
                (unsigned)BP_FF, (unsigned)BPCV_N, (unsigned)BPCV_W,
                (unsigned)BP_L1, (unsigned)BP_L1W, (unsigned)BP_L2W,
                bp_dev_st_bytes(), bp_dev_gr_bytes(),
                bp_dev_tf_bytes(), bp_dev_tf_lflt());
    shb = (BP_TILE * BP_IN + (BP_HID / 32 + 1) + BP_TILE * BP_SK) * (int)sizeof(int);
    /* k_run 现在逐窗跑（NT=1）：sdin 一窗 BP_IN，位图 BP_HID/32+1，并集表
     * BP_TILE*BP_SK（pp_back_sp 按上限开表）。按批版算出来的 193 KB 超过本机
     * sharedMemPerBlockOptin=101376 B，内核 launch 直接 invalid argument。 */
    shb_run = (BP_IN + (BP_HID / 32 + 1) + BP_TILE * BP_SK) * (int)sizeof(int);
    if (getenv("AECK") != NULL) {
        cudaDeviceProp pr;
        cudaError_t pe = cudaGetDeviceProperties(&pr, 0);

        fprintf(stderr,
                "DEV props=%s optin=%zu perSM=%zu perBlk=%zu shb=%d sm=%d.%d\n",
                cudaGetErrorString(pe), (size_t)pr.sharedMemPerBlockOptin,
                (size_t)pr.sharedMemPerMultiprocessor,
                (size_t)pr.sharedMemPerBlock, shb, pr.major, pr.minor);
        fflush(stderr);
    }
    if (shb > 48 * 1024) {
        /* BP_TILE 16 时每块要 64 KB 动态共享，超过静态 48 KB 上限，得显式放开。 */
        cudaError_t f1, f2, f3, f4;

        f1 = cudaFuncSetAttribute(k_run, cudaFuncAttributeMaxDynamicSharedMemorySize, shb_run);
        f2 = cudaFuncSetAttribute(k_hebb, cudaFuncAttributeMaxDynamicSharedMemorySize, shb);
        f3 = cudaFuncSetAttribute(k_deep, cudaFuncAttributeMaxDynamicSharedMemorySize, shb);
        f4 = cudaFuncSetAttribute(k_emb, cudaFuncAttributeMaxDynamicSharedMemorySize, shb);
        if (getenv("AECK") != NULL) {
            fprintf(stderr, "SETATTR run=%s hebb=%s deep=%s emb=%s\n",
                    cudaGetErrorString(f1), cudaGetErrorString(f2),
                    cudaGetErrorString(f3), cudaGetErrorString(f4));
            fflush(stderr);
        }
    }
    long total = 0;
    long long base_step = 0;   /* 续训起点步数：只用于学习率与落盘 step */
    unsigned short *hctx = NULL;
    unsigned int *htgt = NULL;
    int *hloss = NULL;
    mem_fx *de = NULL, *dw1 = NULL, *dcf = NULL, *dcvk = NULL, *dcn = NULL;
    mem_fx *dcs = NULL, *dw2 = NULL, *db1 = NULL, *dwp = NULL, *db2 = NULL;
    mem_fx *dpos = NULL;
    mem_fx *dlag = NULL;
    mem_m32 *dme = NULL, *dm1 = NULL, *dm2 = NULL;
    bp_opt *dame = NULL, *dave = NULL, *dam1 = NULL, *dav1 = NULL;
    bp_opt *dam2 = NULL, *dav2 = NULL, *dam6 = NULL, *dav6 = NULL;
    bp_opt *dcfm = NULL, *dcfv = NULL, *dcsm = NULL, *dcsv = NULL;
    bp_opt *dcnm = NULL, *dcnv = NULL, *dckm = NULL, *dckv = NULL;
    bp_opt *daml = NULL, *davl = NULL;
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

    if (argc >= 2 && strcmp(argv[1], "tfsel") == 0)
        return tf_selftest();
    if (argc < 4) {
        fprintf(stderr, "usage: train check|bench <model.act> <corpus.u16> [off] [n]\n"
                        "       train tfsel\n");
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
    /* nblk 与 batch 不是一个量纲：nblk 是"同时开多少块"，batch 是"一批几个窗"。
     * 原来按 batch 钳制，check 下 batch = nwin = 4，nblk 给 72 还是 648 都被砍成 4，
     * 测不出块的收益。只留 grid 上限。 */
    if (nblk < 1)
        nblk = 1;
    if (nblk > 65535)
        nblk = 65535;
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
            bp_dev_st_bytes(), bp_dev_gr_bytes(),
            bp_dev_st_bytes() + bp_dev_gr_bytes());

    hctx = (unsigned short *)calloc((size_t)batch * BP_CTX, sizeof(unsigned short));
    htgt = (unsigned int *)calloc((size_t)batch, sizeof(unsigned int));
    hloss = (int *)calloc((size_t)batch, sizeof(int));
    if (!is_flow) {
        if (cs_open(ip) != 0) {
            fprintf(stderr, "no ids %s\n", ip);
            return 1;
        }
        for (int w = 0; w < nwin; w++) {
            unsigned short buf[AE_CTX_MAX + 1];

            if (cs_read(off + (long)w * 8, buf, BP_CTX + 1) != 0) {
                fprintf(stderr, "short read at window %d\n", w);
                return 1;
            }
            memcpy(hctx + (size_t)w * BP_CTX, buf, BP_CTX * 2);
            htgt[w] = buf[BP_CTX];
        }
        cs_close();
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

    /* ── 许诺层：额度按 GPU 真算力定，块数按波数定，槽位只给驻留那么多 ────────
     * BP_AUTOGRID=1 不再吃 argv[7] 的块数：块数 = SM × 每 SM 驻留块 × 波数，
     *   每 SM 驻留块由 cudaOccupancy 就 k_run 的线程数和共享字节算（这台是 4）。
     * BP_VMSLOT=1 时状态槽只按驻留块数给，后面的波复用前一波的槽（虚拟内存式）。
     * BP_SHARD=n 时告诉核：片数 n，块绑片、段内跨步。
     * 三样都不给时 nblk 与槽位与从前完全一样。 */
    slot_cnt = nblk;
    shard_n = 0;
    {
        const char *e_ag = getenv("BP_AUTOGRID");
        const char *e_wv = getenv("BP_WAVES");
        const char *e_vm = getenv("BP_VMSLOT");
        const char *e_sh = getenv("BP_SHARD");
        int ag = e_ag != NULL ? atoi(e_ag) : 0;
        int wv = e_wv != NULL ? atoi(e_wv) : 1;
        int vm = e_vm != NULL ? atoi(e_vm) : 0;
        int shn = e_sh != NULL ? atoi(e_sh) : 0;

        if (ag > 0 || vm > 0) {
            int occ = 0;
            int res;
            size_t fret = 0, ftot = 0;

            /* 探测对象跟着当前档走：12 层档探 tf 前向核（128 线程、无共享），
             * 旧档仍探 k_run。额度算法本身一行不改。 */
            if (BP_LAYER > 1)
                cudaOccupancyMaxActiveBlocksPerMultiprocessor(&occ,
                                                              (const void *)k_tf_mm_wmma, 128, 0);
            else
                cudaOccupancyMaxActiveBlocksPerMultiprocessor(&occ, (const void *)k_run,
                                                              bsz, shb);
            if (occ < 1)
                occ = 1;
            res = prop.multiProcessorCount * occ;
            cudaMemGetInfo(&fret, &ftot);
            fprintf(stderr,
                    "许诺层：SM=%d 每SM驻留=%d 驻留块=%d 波=%d 额度块=%d | 每块窗=%d 额度窗=%d"
                    " | 空闲显存=%zu MB 每窗=%zu B 显存容得下=%zu 窗\n",
                    prop.multiProcessorCount, occ, res, wv, res * wv, BP_TILE,
                    res * wv * BP_TILE, fret / 1048576, bp_dev_st_bytes(),
                    fret / bp_dev_st_bytes());
            if (ag > 0)
                nblk = res * (wv > 0 ? wv : 1);
            if (vm > 0 && nblk > res) {
                int nres = res;

                slot_cnt = res;
                cudaMemcpyToSymbol(g_slot_res, &nres, sizeof(int));
                fprintf(stderr,
                        "许诺层：状态槽按 %d 块取模（块共 %d 块，约 %d 波；槽 %d 窗，状态表 %.1f MB）\n",
                        res, nblk, (nblk + res - 1) / res, res * BP_TILE,
                        (double)res * BP_TILE * bp_dev_st_bytes() / 1048576.0);
            } else if (vm > 0) {
                fprintf(stderr, "许诺层：块数 %d 不超过驻留 %d，槽不用取模\n", nblk, res);
            }
            /* 同一份额度交给 tf：额度块数 = 同时在飞的窗数，再用 att 显存反算封顶。
             * att 是 n×nh×n，n = wins×64，所以是 wins 的平方项，按平方根取。 */
            if (BP_LAYER > 1) {
                double per = (double)BP_CTX * (double)BP_CTX * (double)BP_HEAD * 4.0;
                int capw = 1;

                if (per > 0.0) {
                    double lim = (double)fret * 0.5 / per;

                    while ((double)capw * capw < lim && capw < 1024)
                        capw++;
                    if ((double)capw * capw > lim && capw > 1)
                        capw--;
                }
                g_tf_credit = res * (wv > 0 ? wv : 1);
                if (g_tf_credit > capw)
                    g_tf_credit = capw;
                fprintf(stderr, "许诺层：tf 额度 %d 窗（块 %d × 波 %d，att 显存容得下 %d 窗）\n",
                        g_tf_credit, res, wv > 0 ? wv : 1, capw);
            }
        }
        if (shn > 1 && shn < CS_MAX) {
            cudaMemcpyToSymbol(g_k_nsh, &shn, sizeof(int));
            shard_n = shn;
            fprintf(stderr, "许诺层：分片机绑片，片数=%d（语料片数等打开语料后再核）\n", shn);
        }
    }

#define ALLOC(dstp, cnt) cudaMalloc((void **)&dstp, (size_t)(cnt) * sizeof(mem_fx))
#define SZLAG (3 * BP_LAGD * BP_LAGN + 2 * BP_LAGD * BP_LAGD)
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
    ALLOC(dlag, SZLAG);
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
    net.lag = dlag;
    /* LAG 起步权重：照主机 bplagw 的配方（同一串 LCG、同一档幅度），
     * 投影 1/8、混合 1/10，零以外全非零，接上就有东西可量。 */
    {
        mem_fx *h = (mem_fx *)malloc((size_t)SZLAG * sizeof(mem_fx));
        unsigned int s2 = 0x9e3779b9u;
        unsigned int i2;

        if (h != NULL) {
            for (i2 = 0; i2 < (unsigned int)SZLAG; i2++) {
                s2 = s2 * 1664525u + 1013904223u;
                if (i2 < (unsigned int)(3 * BP_LAGD * BP_LAGN))
                    h[i2] = (mem_fx)(((int)((s2 >> 16) - 32768) * 4096) / 32768);
                else
                    h[i2] = (mem_fx)(((int)((s2 >> 16) - 32768) * 3277) / 32768);
            }
            cudaMemcpy(dlag, h, (size_t)SZLAG * sizeof(mem_fx),
                       cudaMemcpyHostToDevice);
            free(h);
        }
        /* 开关要在训练分支里也打开——以前只在评测前打开，训练时整段是关的。 */
        lag_dev_open();
        syn_open_env();   /* 突触直读同理：训练分支以前根本没装表 */
    }

#undef ALLOC
    /* 成熟度和 Adam 的两份矩：成熟度从 .act 里跟着来，矩从零起步。 */
#define ALLOCB(dstp, cnt) cudaMalloc((void **)&dstp, (size_t)(cnt))
#define ALLOCD(dstp, cnt) cudaMalloc((void **)&dstp, (size_t)(cnt) * sizeof(bp_opt))
    ALLOCB(dme, (size_t)SZ_E * sizeof(mem_m32));
    ALLOCB(dm1, (size_t)SZ_W1 * sizeof(mem_m32));
    ALLOCB(dm2, (size_t)SZ_WP * sizeof(mem_m32));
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
    ALLOCD(daml, BPSZ_LAG);
    ALLOCD(davl, BPSZ_LAG);
#undef ALLOCB
#undef ALLOCD
    cudaMemset(dame, 0, (size_t)SZ_E * sizeof(bp_opt));
    cudaMemset(dave, 0, (size_t)SZ_E * sizeof(bp_opt));
    cudaMemset(dam1, 0, (size_t)SZ_W1 * sizeof(bp_opt));
    cudaMemset(dav1, 0, (size_t)SZ_W1 * sizeof(bp_opt));
    cudaMemset(dam2, 0, (size_t)SZ_WP * sizeof(bp_opt));
    cudaMemset(dav2, 0, (size_t)SZ_WP * sizeof(bp_opt));
    cudaMemset(dam6, 0, (size_t)SZ_W2 * sizeof(bp_opt));
    cudaMemset(dav6, 0, (size_t)SZ_W2 * sizeof(bp_opt));
    cudaMemset(dcfm, 0, (size_t)SZ_CF * sizeof(bp_opt));
    cudaMemset(dcfv, 0, (size_t)SZ_CF * sizeof(bp_opt));
    cudaMemset(dcsm, 0, (size_t)SZ_CS * sizeof(bp_opt));
    cudaMemset(dcsv, 0, (size_t)SZ_CS * sizeof(bp_opt));
    cudaMemset(dcnm, 0, (size_t)SZ_CN * sizeof(bp_opt));
    cudaMemset(dcnv, 0, (size_t)SZ_CN * sizeof(bp_opt));
    cudaMemset(dckm, 0, (size_t)SZ_CVK * sizeof(bp_opt));
    cudaMemset(dckv, 0, (size_t)SZ_CVK * sizeof(bp_opt));
    cudaMemset(daml, 0, (size_t)BPSZ_LAG * sizeof(bp_opt));
    cudaMemset(davl, 0, (size_t)BPSZ_LAG * sizeof(bp_opt));
    /* 动量接上：主件八张表的 m/√v 不再每段从零起（LAG 那两张由 .ct 带）。
     * 文件不在就还是从零，行为和以前一样。 */
    memset(&sm, 0, sizeof(sm));
    sm.m[0] = dame; sm.v[0] = dave; sm.n[0] = SZ_E;
    sm.m[1] = dam1; sm.v[1] = dav1; sm.n[1] = SZ_W1;
    sm.m[2] = dam2; sm.v[2] = dav2; sm.n[2] = SZ_WP;
    sm.m[3] = dam6; sm.v[3] = dav6; sm.n[3] = SZ_W2;
    sm.m[4] = dcfm; sm.v[4] = dcfv; sm.n[4] = SZ_CF;
    sm.m[5] = dcsm; sm.v[5] = dcsv; sm.n[5] = SZ_CS;
    sm.m[6] = dcnm; sm.v[6] = dcnv; sm.n[6] = SZ_CN;
    sm.m[7] = dckm; sm.v[7] = dckv; sm.n[7] = SZ_CVK;
    if (is_train && mom_read(mp, &sm))
        fprintf(stderr, "旁路：动量接上 mom.bin\n");
        { const char *_kc = getenv("AECAP"); mem_i32 _kv = (_kc && *_kc) ? (mem_i32)atoi(_kc) : 0;
      cudaMemcpyToSymbol(bp_meta_cap, &_kv, sizeof(_kv)); }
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
    net.aml = daml;
    net.avl = davl;
    /* 旁路续训：有 <模型>.ct 就把 LAG 权重和它那组矩接上，重启不再从初值重来。
     * 没有就维持上面刚种下的初值——旧件、新件的行为完全不变。 */
    {
        const char *cp = getenv("AESIDE");

        if (cp != NULL && cp[0] != '\0') {
            long long cstep = 0;

            if (ct_read(cp, dlag, daml, davl, &cstep))
                fprintf(stderr, "续训：接上 %s（step %lld，LAG 与动量接着走）\n",
                        cp, cstep);
            else
                fprintf(stderr, "续训：%s 没有或不可用，按初值起\n", cp);
        }
    }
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

            cudaMemset(dme, 0, (size_t)SZ_E * sizeof(mem_m32));
            cudaMemset(dm1, 0, (size_t)SZ_W1 * sizeof(mem_m32));
            cudaMemset(dm2, 0, (size_t)SZ_WP * sizeof(mem_m32));
            cudaMemcpy(dpos, qpos, (size_t)SZ_POS * 4, cudaMemcpyHostToDevice);
        }
    }

    /* 一块状态与一本账各要多宽：按 ae_shape_rt 算，不在编译期定。 */
    const size_t sst_bytes = bp_dev_st_bytes();
    const size_t sgr_bytes = bp_dev_gr_bytes();

    if (getenv("AECK3") != NULL) {
        fprintf(stderr,
                "GRD OUT=%d IN=%d EMB=%d HID=%d L2W=%d L1=%d CVN=%d CVW=%d "
                "LAGD=%d LAGN=%d\n",
                (int)BP_OUT, (int)BP_IN, (int)BP_EMB, (int)BP_HID,
                (int)BP_L2W, (int)BP_L1, (int)BPCV_N, (int)BPCV_W,
                (int)BP_LAGD, (int)BP_LAGN);
        fprintf(stderr,
                "GRD ge=%zu g1=%zu g2w=%zu gs=%zu ga1=%zu ga2=%zu gpos=%zu "
                "gcf=%zu gck=%zu gcn=%zu gcs=%zu glag=%zu | bytes=%zu\n",
                (size_t)BP_OUT * BP_EMB, (size_t)BP_HID * BP_IN,
                (size_t)BP_HID * BP_L2W, (size_t)BP_HID * BP_EMB,
                (size_t)BP_HID, (size_t)BP_OUT, (size_t)BP_CTX * BP_EMB,
                (size_t)BP_HID * BP_IN,
                (size_t)BP_HID * BPCV_N * BPCV_W * BP_EMB,
                (size_t)BP_HID * BPCV_N, (size_t)BP_HID,
                (size_t)BP_LAGD * BP_LAGN, sgr_bytes);
        fflush(stderr);
    }

    cudaMalloc((void **)&dst, (size_t)slot_cnt * (sst_bytes + BP_ST_HDR));
    if (dst == NULL) {
        fprintf(stderr, "状态表分配失败：%d 块 × %zu B（%s）\n", slot_cnt,
                sst_bytes, cudaGetErrorString(cudaGetLastError()));
        return 1;
    }
    cudaMalloc((void **)&dled, sgr_bytes + BP_GR_HDR);
    if (dled == NULL) {
        fprintf(stderr, "总账分配失败：%.1f MB（%s）\n",
                (double)sgr_bytes / 1048576.0,
                cudaGetErrorString(cudaGetLastError()));
        return 1;
    }
    cudaMemset(dled, 0, sgr_bytes + BP_GR_HDR);
#ifdef BP_SHARE_LED
    /* 不复制：块直接原子加进这一本总账，g_gr 也指到这里，多块共用一份。 */
    dgr = dled;
#else
    cudaMalloc((void **)&dgr, (size_t)nblk * sgr_bytes + (size_t)nblk * BP_GR_HDR);
    if (dgr == NULL) {
        fprintf(stderr, "梯度账分配失败：%d 块 × %.1f MB（%s）\n", nblk,
                (double)sgr_bytes / 1048576.0,
                cudaGetErrorString(cudaGetLastError()));
        return 1;
    }
#endif
    cudaMalloc((void **)&dbst,
               (size_t)slot_cnt * BP_TILE * sst_bytes + (size_t)slot_cnt * BP_TILE * BP_ST_HDR);
    if (dbst == NULL) {
        fprintf(stderr, "批前向状态分配失败：%d 块 × %d 窗 × %zu B（%s）\n",
                slot_cnt, BP_TILE, sst_bytes,
                cudaGetErrorString(cudaGetLastError()));
        return 1;
    }
#ifndef BP_SHARE_LED
    /* 块账必须在 bind 之前清零。每个 bp_dev_gr 的头一格就是那十二个指针，
     * 放到 bind 之后 memset，等于把指针全抹成 NULL——k_led 读 g_gr[b].ge
     * 立刻非法地址（表现为 unspecified launch failure，与形状、批大小无关）。 */
    cudaMemset(dgr, 0, (size_t)nblk * sgr_bytes + (size_t)nblk * BP_GR_HDR);
#endif
    k_set<<<1, 1>>>(net, dst, dgr, dled, dbst,
                    slot_cnt, nblk, slot_cnt * BP_TILE);
    k_setck<<<1, 1>>>(getenv("AECK") != NULL ? 1 : 0);
    if (getenv("AECK") != NULL) {
        cudaError_t ce = cudaDeviceSynchronize();

        fprintf(stderr, "CK k_set -> %s netB=%zu grB=%zu st=%zu\n",
                cudaGetErrorString(ce), sizeof(net), sgr_bytes, sst_bytes);
        fflush(stderr);
        {
            struct bp_dev_gr *hg = (struct bp_dev_gr *)malloc(sizeof(*hg));

            if (hg != NULL) {
                cudaMemcpy(hg, dgr, sizeof(*hg), cudaMemcpyDeviceToHost);
                fprintf(stderr, "CK dgr0 ge=%p g1=%p gck=%p glag=%p ^dgr=%p\n",
                        (void *)hg->ge, (void *)hg->g1, (void *)hg->gck,
                        (void *)hg->glag, (void *)dgr);
                cudaMemcpy(hg, dled, sizeof(*hg), cudaMemcpyDeviceToHost);
                fprintf(stderr, "CK dled ge=%p g1=%p gck=%p glag=%p ^dled=%p\n",
                        (void *)hg->ge, (void *)hg->g1, (void *)hg->gck,
                        (void *)hg->glag, (void *)dled);
                fflush(stderr);
                free(hg);
            }
        }
        if (ce != cudaSuccess)
            return 1;
    }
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

#ifndef BP_SHARE_LED
    /* 清零已挪到 k_set 之前（bind 之后 memset 会把指针字段抹掉）。 */
#endif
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

/*
 * 权重的 RMS 尺度：bp_init 用 bp_rand()*16 起，均匀分布 [-32768,32767] 的
 * 均方根是 32768/sqrt(3)=18918，乘 16 就是 302672。这是"一个权重本身有多大"，
 * 由初始化和 BSHIFT 决定，不是可调的旋钮。学习率以它为分母换算成"改多少比例"。
 */
#define BP_WSCALE 302672.0
/* 段内学习率限幅（格）：一段之内偏离段中点不超过这么多格，加油门和倒车同一条。
 * 段间学到的中点只管方向，段内不许自己再往外踩。 */
#define SEA_BAND 10.0
/* 结算分块数：一次只结算全表的 1/R，梯度在未轮到的块里继续攒。
 * R 越大，"一步"碰的权重越少，但同一格等更新等得越久。 */
#define BP_SETTLE_R 8u

    if (is_train) {
        const char *op = argc > 11 ? argv[11] : "build/out_gpu.act";
        long long done = 0;
        mem_i64 avgq = -5815125LL;  /* -5.545 的 Q20，与 bp.c 的 BP_AVQ0 同值 */
        /* 语料可以是一串片：argv[3] 用 ',' 分隔时按顺序拼成一条连续词元流，
         * 一个进程从头吃到尾，换片不再需要重启。单片时行为与从前一样。 */
        FILE *cf = (cs_open(ip) == 0) ? cs_f[0] : NULL;
        if (shard_n > 1) {
            int nsh = shard_n;
            long long tot = cs_total();

            if (nsh > cs_n)
                nsh = cs_n;
            if (nsh > (int)total)
                nsh = (int)total > 1 ? (int)total : 1;
            shard_n = nsh > 1 ? nsh : 0;
            cudaMemcpyToSymbol(g_k_nsh, &shard_n, sizeof(int));
            fprintf(stderr, "分片机：绑 %d 片 / 语料共 %d 片，词元 %lld，单片均 %lld 词\n",
                    shard_n, cs_n, tot, cs_n > 0 ? tot / cs_n : 0);
        }
        unsigned short buf[AE_CTX_MAX + 1];
        /* 分片机：每片自己的窗位置。绑片时批次按片分段排，第 i 段全取自第 i 片，
         * 各片光标各走各的——这样块（绑在片上）读到的窗全在同一片里，读是连续的。 */
        long long sh_cur[CS_MAX] = {0};
        cudaEvent_t e0, e1;
        cudaEvent_t ev2, ev3, ev2b;
        float t_led = 0.0f, t_set = 0.0f;
        float ms = 0.0f;
        int k;
        mem_i32 lr_last = 0;
        double eta = 0.0;          /* 相对步长：一步改权重自身的多少比例（无量纲） */
        double eta_eff = 0.0;      /* 真正交给核的那一格：带退火与带宽的 eta */
        uint32_t hor = 40000u;     /* 段 5 的 lang_lr_horizon：退火除数 */
        double prev_win = 0.0;     /* 上一批的均损（平滑后），用来量这一批降了多少 */
        double ema_win = 0.0;      /* 均损的指数平滑：只平滑"读到的数"，不设 ler 的区间 */
        /* 段内全批均损：给"训练"那一格用。以前那一格是段末抽样 256 个样本的
         * 一次读数（复查 got=256），单批 256 样本的均损在 10.1～10.45 之间跳，
         * 看着像训练在反弹，其实是抽样噪声。现在按段内每一批的均损累计平均，
         * 出的是这一段真正的段均。 */
        double acc_now = 0.0;
        long long acc_n = 0;
        /* 段末那条 SEG 的兜底：段长是批的整数倍时，段中间会先打印一条有 acc 的
         * 边界读数（随后 acc 被清零），末尾那条就只剩 0；若末尾这一批正好撞上
         * 回放批（nbatch%6==5，不累计损失），末尾也是 0，段行就被写成 0.0000。
         * 记下最后一条有读数的段均，末尾真取不到时拿它顶上，别报 0 骗人。 */
        double seg_last = 0.0;
        /* AESTAB 实验的跨段变量：批内先记损失，等 k_led 合完账再按梯度定步长。 */
        double stab_now = 0.0, stab_ema = 0.0, stab_prev = 0.0;
        int dbg = argc > 12 ? atoi(argv[12]) : 0;
        int shuf = argc > 13 ? atoi(argv[13]) : 0;
        int spk = argc > 14 ? atoi(argv[14]) : 0;
        /* argv[19] = 1：输出层只回传目标行 + argmax 行（诊断用，默认关）。
         * 与 spk（通道闸门）独立，用来判"稀疏变差"是容量不够还是输出被截断。 */
        int out2 = argc > 19 ? atoi(argv[19]) : 0;
        /* argv[20] = 连接项每窗抽几行（0=关）；argv[21] = 幅度（Q20 比例）。 */
        int conn = argc > 20 ? atoi(argv[20]) : 8;
        int connamp = argc > 21 ? atoi(argv[21]) : 16384;
        /* argv[22] = 信用阈值（0=关，每窗都推）；argv[23] = 痕迹窗口跨度。 */
        int cth = argc > 22 ? atoi(argv[22]) : 1;
        int cgap = argc > 23 ? atoi(argv[23]) : 256;
        /* argv[24] = 连接账折入率（Q20，0=关，退回 pbpge+Adam 老路）；argv[25]=保留率/256。 */
        int cfold = argc > 24 ? atoi(argv[24]) : 1024;
        int ckeep = argc > 25 ? atoi(argv[25]) : 256;
        /* argv[26] = 写门吸收率（快→慢，Q20，0 = 关） */
        int absorb = argc > 26 ? atoi(argv[26]) : 1024;
        /* argv[8] 是取样步进（词元）：一窗 64 字，步进 8 则相邻样本重叠 87.5%，
         * 等效独立上下文只有 1/8；步进 64 则每个样本都是新位置。
         * train_long.ps1 传 64，光标也按 64 前进。 */
        long long stride = argc > 8 ? atol(argv[8]) : 8;
        if (stride < 1)
            stride = 8;
        /* argv[15] 是续训起点步数（base_step）。学习率没有命令行这一路：
         * 它只有一个来源——段 5 里训练自己上一次写下的值。argv[17] 是主件路径。 */
        int lrbase = 0;
        {
            struct mem_learn ml;

            if (learn_from(argc > 17 ? argv[17] : NULL, &ml) != 0) {
                fprintf(stderr, "学习率没有起点: 段5读不到, 这个值只由训练自己写\n");
                return 2;
            }
            /* 段 5 那一格存的是二进制指数（×1000 定点），记的是相对步长 eta：
             * 0.001 表示"一步改权重的千分之一"。这样存的永远是比例，不是
             * "改几个最小单位"那种有量纲的数，换张表也不会失准。
             * 0 = 这一格没记录：从人的尺度起（千分之一），不让 0 变成吸收态。 */
            /* 新格式：0x80000000 起一位当标记，剩下 31 位存 log2(eta)*1000
             * 再加 2^20 的偏置。偏置是必须的：eta 的正常取值小于 1，log2 是负数，
             * 没有偏置时编出来的 u32 会掉到 2^31 以下，解码就把它误当成
             * "老格式的绝对步长"，一整段的学习率凭空消失。 */
            if ((ml.lang_lr & 0x80000000u) != 0u)
                eta = pow(2.0, ((int64_t)(ml.lang_lr & 0x7fffffffu) - 1048576LL) / 1000.0);
            else if (ml.lang_lr > 0u)
                eta = (double)ml.lang_lr;        /* 老格式：当年存的是"改几个最小单位" */
            else
                eta = 0.001;
            /* 老格式存的绝对数（8、2048、1e9 那些"改几个最小单位"）在旧结构里
             * 已经跑出过 0 和 17 亿两头，本身就不可信，不再换算继承：
             * 一律按"没有可用记录"处理，从人的尺度起。 */
            if (eta > 0.5)
                eta = 0.001;
            /* 起手不许落在带子的边上：落在底（lock 90）就只剩往上一条路，
             * 落在顶就只剩往下，两端都是"没机会上下动"。段 5 读出来的值只要
             * 出了带子（旧带子留下的 1e-4 就属于这种），一律摆到中线
             * ae_mid()（eta 9.49e-4 = lock 287≈300），上下各留三段空间。
             * 带内则照旧，让上一段算出来的位置直接接上。 */
            if (eta < ae_lo() || eta > ae_hi())
                eta = ae_mid();
            /* 段 5 里那一格退火除数只读进来留档：自适应这条路现在不用长退火，
             * 步长由"损失变好就抬、变坏就落"驱动，区间就是上面那条带。 */
            hor = ml.lang_lr_horizon > 0u ? ml.lang_lr_horizon : 40000u;
            (void)hor;
            lrbase = 0;
        }
        /* argv[18] 是实验用的定值步长：给了就整段不自己改 eta。
         * 段内那个 exp(10*rel) 是正反馈——训练损一好就抬步长，抬到过冲再塌，
         * 8 万步一段会被它推到范数失控。实验要判"哪个步长稳"，就得先关掉它；
         * 不给这一格时，行为与从前完全一样。 */
        int eta_fixed = 0;
        double eta_fix_val = 0.0;
        if (argc > 18 && atof(argv[18]) != 0.0) {
            eta = atof(argv[18]);
            eta_fix_val = eta;
            eta_fixed = 1;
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
            /* tf 那条路也吃同一份 spk：前向选道、反传只算选中的通道。
             * 这是同一个 g_spk 的第二个落点，不是第二套参数。 */
            g_tf_sk = spk;
        }
        if (out2)
            k_setout2<<<1, 1>>>(out2);
        if (conn > 0)
            k_setconn<<<1, 1>>>(conn, connamp);
        if (conn > 0 && cth > 0) {
            k_clrconn<<<1, 256>>>();
            k_setcth<<<1, 1>>>(cth, cgap);
            /* 连接信用接上：k_clrconn 已把 g_clast 回了哨兵，这里只把信用读回来。
             * 只有"够格/不够格"这一列跨段带走，窗钟仍按本段重新数。 */
            if (cc_read(mp))
                fprintf(stderr, "旁路：连接信用接上 conn.bin\n");
        }
        if (conn > 0 && cfold > 0) {
            void *ce = NULL;
            void *qi = NULL;

            if (cudaMalloc(&ce, (size_t)BP_OUT * BP_EMB * sizeof(mem_i32)) != cudaSuccess ||
                cudaMalloc(&qi, (size_t)BP_OUT * BP_EMB * sizeof(mem_i32)) != cudaSuccess) {
                fprintf(stderr, "连接账要不到显存\n");
                return 2;
            }
            ce_ptr = ce;
            /* 连接账接上：快机制沉淀进慢机制的那本按段接着记，不再每段清零。
             * 文件不在才清零，行为和以前一样。 */
            if (ce_read(mp, ce))
                fprintf(stderr, "旁路：连接账接上 connce.bin\n");
            else
                cudaMemset(ce, 0, (size_t)BP_OUT * BP_EMB * sizeof(mem_i32));
            cudaMemset(qi, 0, (size_t)BP_OUT * BP_EMB * sizeof(mem_i32));
            /* 读取接口：上一段落下的快记忆要读回来，否则快机制每段都从零起，
             * 慢吸收攒下的东西永远当不成下一轮的资本。 */
            {
                char qn[512];
                FILE *qf;

                snprintf(qn, sizeof(qn), "%s.qi", mp);
                qf = fopen(qn, "rb");
                if (qf != NULL) {
                    mem_i32 *hb = (mem_i32 *)malloc((size_t)BP_OUT * BP_EMB *
                                                    sizeof(mem_i32));

                    if (hb != NULL) {
                        size_t got = fread(hb, sizeof(mem_i32),
                                           (size_t)BP_OUT * BP_EMB, qf);

                        if (got == (size_t)BP_OUT * BP_EMB) {
                            cudaMemcpy(qi, hb, (size_t)BP_OUT * BP_EMB *
                                          sizeof(mem_i32), cudaMemcpyHostToDevice);
                            fprintf(stderr, "快记忆已读回 %s\n", qn);
                        }
                        free(hb);
                    }
                    fclose(qf);
                }
            }
            cudaMemcpyToSymbol(g_ce, &ce, sizeof(void *));
            cudaMemcpyToSymbol(g_fast, &ce, sizeof(void *));
            cudaMemcpyToSymbol(bp_qi, &qi, sizeof(void *));
            /* 读口的账：慢→快，只有快表读它。 */
            {
                void *pqi = NULL;

                if (cudaMalloc(&pqi, (size_t)BP_OUT * BP_EMB *
                                        sizeof(mem_i32)) == cudaSuccess) {
                    cudaMemset(pqi, 0, (size_t)BP_OUT * BP_EMB * sizeof(mem_i32));
                    cudaMemcpyToSymbol(g_pqi, &pqi, sizeof(void *));
                }
            }
            /* 读口（慢→快）与写门（快→慢）缺省打开：读口步长 = 主学习率，
             * 写门吸收率 = 连接折入率；AENETA / AENABS（Q20 整数）仅用于开合对照。 */
            {
                const char *ev = getenv("AENETA");
                const char *ab = getenv("AENABS");

                k_setetaq<<<1, 1>>>(ev ? atoi(ev) : (int)(eta * BONE));
                if (ab != NULL)
                    absorb = atoi(ab);
            }
            k_setcfold<<<1, 1>>>(cfold, ckeep);
        }
        int nbatch = 0;
        /* 重放节奏接上：段内跑到第几批也跟着上一段走，段头不再空掉 5 批。 */
        if (nb_read(mp, &nbatch))
            fprintf(stderr, "旁路：重放节奏接上 nbatch=%d\n", nbatch);
        unsigned long long touch_sum = 0;   /* 本段被改动的突触格累计（稀疏写入实测） */
        long long touch_batches = 0;
        int bacc[BP_SETTLE_R];              /* 每块攒了多少样本，结算时当分母 */
        unsigned long long settle_seq = 0;  /* 第几次结算，用来轮流选块 */
        for (k = 0; k < (int)BP_SETTLE_R; k++)
            bacc[k] = 0;
        unsigned int hp_rs = 2463534242u;   /* 重放取样种子，每段从同一个起点走 */
        int hp_replay = 0;                  /* 本批是不是重放批 */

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
        hp_load(mp);
        /* AEHP=0 关回放。连续单进程跑的时候，槽是随进程新建的空表：回放批取不到
         * 旧窗就退回读语料，可这一批又不进损失读数、不改势能——每 6 批白吃一批
         * 样本，还和正常的 5 批抢同一段语料位置，等于跟训练打架。 */
        {
            const char *hp7 = getenv("AEHP");

            if (hp7 != NULL && atoi(hp7) == 0)
                g_hp_on = 0;
        }
        while (done < total) {
            int bt = (int)(total - done) < batch ? (int)(total - done) : batch;
            mem_i64 advq = 0;
            double lr;
            double lrb;
            int sg;
            float dml = 0.0f;

            /* 段尾不够一批的样本不训练：这种半批不计损失（acc_n 不涨），段行只能打
             * 0.0000，还把一段的结算拖到下一段。直接收尾，段长一律按整批算。
             * AESKIP=0 可关掉（做对照偶用）。 */
            if (bt < batch) {
                const char *sk = getenv("AESKIP");

                if (sk == NULL || sk[0] != '0') {
                    fprintf(stderr, "skipleft=%d（不满 %d 的尾批不训，直接收尾）\n", bt, batch);
                    break;
                }
            }

            /* 每六批插一批重放：样本全部从海马槽里取。皮层因此同时见到
             * "新来的"和"记着的"，后者把前面的东西拉回来，不再被冲掉。
             * 比例由 nbatch 决定，不按样本数算，保证段内节奏均匀。 */
            hp_replay = (g_hp_on && nbatch > 0 && (nbatch % 6) == 5);
            /* 本段的最后一批不许当回放批：回放批不累计损失（acc_n 不涨），段只有一批
             * 的时候，段行就整格取不到读数，打成 0.0000——40 段里每隔六段出一次。
             * 末批改成正常读语料，段末至少有一批真读数。 */
            if (done + bt >= total)
                hp_replay = 0;
            /* 绑片时关掉海马重放：重放窗是从记忆槽里随机取的，会跨片，
             * 会把某片的段里塞进别片的窗，绑片就不成立了。 */
            if (shard_n > 1)
                hp_replay = 0;

            for (k = 0; k < bt; k++) {
                /* 打乱：同一段 total 个窗口取个排列（4051 与样本数互质），样本集不变、顺序变。 */
                long long ix = shuf ? ((done + k) * 4051) % total : (done + k);
                unsigned int rtgt = 0;

                if (hp_replay &&
                    hp_take(hctx + (size_t)k * BP_CTX, &rtgt, &hp_rs)) {
                    htgt[k] = rtgt;
                    continue;
                }
                if (shard_n > 1) {
                    /* 分片机：第 k 窗归第 sh 片，片内位置从该片自己的光标走，
                     * 与 k_run 里"块 b 绑片 b*nsh/nb"用同一套整数分段，逐窗对齐。 */
                    int sh = (int)((long long)k * shard_n / bt);
                    int s0 = (int)((long long)sh * bt / shard_n);
                    int j = k - s0;
                    long long cap = (cs_words[sh] - (BP_CTX + 1)) / stride;
                    long long cur;

                    if (cap < 1)
                        cap = 1;
                    if (shuf)
                        cur = ((sh_cur[sh] + j) * 4051) % cap;
                    else
                        cur = (sh_cur[sh] + j) % cap;
                    if (cur < 0)
                        cur += cap;
                    if (cs_read(cs_base[sh] + cur * stride, buf, BP_CTX + 1) != 0) {
                        fprintf(stderr, "片 %d 短读 at %lld\n", sh, cur);
                        return 1;
                    }
                    memcpy(hctx + (size_t)k * BP_CTX, buf, BP_CTX * 2);
                    htgt[k] = buf[BP_CTX];
                    continue;
                }
                if (cs_read(off + ix * stride, buf, BP_CTX + 1) != 0) {
                    fprintf(stderr, "short read at %lld\n", done + k);
                    return 1;
                }
                memcpy(hctx + (size_t)k * BP_CTX, buf, BP_CTX * 2);
                htgt[k] = buf[BP_CTX];
                /* 写海马：每八个新样本记一条，稀疏写，不碰皮层权重。 */
                if (!hp_replay && (k & 7) == 0)
                    hp_put(buf, buf[BP_CTX]);
            }
            if (shard_n > 1) {
                int sh2;

                for (sh2 = 0; sh2 < shard_n; sh2++)
                    sh_cur[sh2] += (int)((long long)(sh2 + 1) * bt / shard_n) -
                                   (int)((long long)sh2 * bt / shard_n);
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
            /* 每批先把损失槽清零：不清的话，这一批没写到的槽会留着上一批（甚至
             * 第一批）的旧值，累加出来的"平均损失"就永远停在开局那个数上。 */
            cudaMemsetAsync(dloss, 0, (size_t)bt * 4);
            /*
             * 训练只有一条实现：整步的 12 层前后向全走 tf_train_run。原先这里按
             * BP_LAYER 分叉，单层的 k_run 是一条并列的路，两套参数口径、两套并行
             * 方式，配错一个旋钮也不报错。旧格式（单层 VQ 档）已取消，分叉随之
             * 收掉，块数由行数摊出来，不再外部给定。
             */
            {
                static unsigned char *dmem_tf = NULL;

                if (dmem_tf == NULL &&
                    cudaMalloc((void **)&dmem_tf, bp_dev_tf_bytes()) != cudaSuccess) {
                    fprintf(stderr, "tf 容器分配 %zu B 失败：%s\n",
                            (size_t)bp_dev_tf_bytes(),
                            cudaGetErrorString(cudaGetLastError()));
                    return 1;
                }
                {
                    const char *elr = getenv("AETF_LR");
                    float tf_lr = elr != NULL ? (float)atof(elr) : 0.001f;

                    if (tf_train_run(dmem_tf, blob, hctx, htgt, (int)bt, dloss,
                                     tf_lr, 1) != 0)
                        return 1;
                }
            }
            if (getenv("AECK") != NULL) {
                cudaError_t le = cudaGetLastError();
                cudaError_t se;
                int probe[2] = {0, 0};

                se = cudaDeviceSynchronize();
                cudaMemcpy(probe, dloss, 8, cudaMemcpyDeviceToHost);
                fprintf(stderr,
                        "CK launch=%s sync=%s loss0=%d loss1=%d\n",
                        cudaGetErrorString(le), cudaGetErrorString(se), probe[0],
                        probe[1]);
                fflush(stderr);
            }
            if (getenv("AECK") != NULL) {
                cudaError_t ce = cudaDeviceSynchronize();

                fprintf(stderr, "CK k_run grid=%u block=%u shb=%d bt=%d -> %s\n",
                        grid.x, block.x, shb, (int)bt, cudaGetErrorString(ce));
                fflush(stderr);
                if (ce != cudaSuccess)
                    return 1;
            }
            cudaMemcpy(hloss, dloss, (size_t)bt * 4, cudaMemcpyDeviceToHost);
            if (getenv("AECK") != NULL) {
                int z = 0, kk, nz = 0;
                double sm = 0.0;

                for (kk = 0; kk < (int)bt; kk++) {
                    if (hloss[kk] == 0.0f)
                        z++;
                    else {
                        nz++;
                        sm += (double)hloss[kk];
                    }
                }
                fprintf(stderr, "CK loss bt=%d zero=%d nz=%d sum=%.4f [%.4f %.4f]\n",
                        (int)bt, z, nz, sm, (double)hloss[0],
                        (double)hloss[bt > 1 ? 1 : 0]);
                fflush(stderr);
            }
            /* 计数必须每批都加。以前写成 if (!hp_replay) nbatch++：nbatch 一到
             * 5（每次 6 批里的那一批重放）就永远满足 nbatch % 6 == 5，重放批又不
             * 加计数，于是 nbatch 永久停在 5，整段每一批都是重放批——新样本一个
             * 不读、损失读数恒 0、ema/prev 永远是 0、自适应整块进不去，步长从
             * 开盘到段末一动不动钉在地板。 */
            nbatch++;
            {
                double now = 0.0;

                /* 均损直接用这一批刚从设备上拷回来的 per-sample 损失算。
                 * 跨批累加的那本老账已经删干净：它会把开局那份权重的读数一路
                 * 带到段末，看上去像"损失不动"。 */
                if (!hp_replay && bt > 0) {
                    long long q4;
                    double s4 = 0.0;

                    for (q4 = 0; q4 < bt; q4++)
                        s4 += hloss[q4];
                    now = s4 / (double)bt / 1000.0;
                    /* 整批为 0 的批不进块平均：否则 SEG 被这种批稀释，读数比真值低。 */
                    if (now > 0.0) {
                        acc_now += now;
                        acc_n++;
                    }
                }

                /* 一批一个窗口、逐批跟，但先把"读到的损失"过一层平滑：
                 * 单批五百多样本的均损本身在 5.4～6.0 之间跳，直接拿它做差分会把
                 * 学习率当噪声调节器用。这一段只平滑读数，不给学习率设任何区间。
                 *
                 * 回放批（hp_replay）不参与：它的 now 恒为 0（上面只在读新样本时算损失），
                 * 一进平滑就等于"损失一下掉了 10 nats"，exp 一乘就把步长按到上限——
                 * 这正是 lock 一直钉在 908 的来源。回放批既不算读数，也不改步长。 */
                /* now 为 0 的批：hloss 整批没写进来（日志里那个"均损 0.0000"，
                 * 实测每十来批出现一次）。它把 ema_win 按 0.9 拉低、rel 变正，
                 * eta 就被 exp(10·rel) 无脑抬到 1.5 倍上限——自适应所有"过山车"
                 * 的起点就在这一行，定值模式下不读 rel 才一直没暴露。整批丢掉。 */
                if (!hp_replay && now > 0.0) {
                    if (ema_win > 0.0)
                        ema_win = ema_win * 0.9 + now * 0.1;
                    else
                        ema_win = now;
                }
                if (getenv("AEPULL_DBG"))
                    fprintf(stderr, "DBG nbatch=%d hp=%d now=%.4f ema=%.4f prev=%.4f eta=%.6f\n",
                            nbatch, (int)hp_replay, now, ema_win, prev_win, eta);
                if (!hp_replay && prev_win > 0.0 && ema_win > 0.0) {
                    double rel = (prev_win - ema_win) / prev_win;

                    /*
                     * 指数式：乘数恒为正，所以学习率永远不可能被翻成负数，
                     * 也就不需要任何"夹一下"来保证它合法。降多少按比例涨、
                     * 涨多少按比例降。这里没有任何下限、上限、档位——
                     * 学习率是小数，0.001 到几十万都走得动。
                     *
                     * 增益不再是 100：那等于把一次 7% 的损失波动换成四个数量级，
                     * 灵敏度会一步从 0.2% 砸到 0.00004%（等于不学）或冲到 1e9
                     * （一步把权重打散）。取 10，一次 7.6% 的恶化只让灵敏度减半，
                     * 改善 0.3% 只上调 3%——仍是纯比例、无界的指数，只是不再
                     * 把批间噪声放大成跨量级的跳跃。
                     */
                    double m = exp(10.0 * rel);

                    /*
                     * 一行只让学习率动 ±50%：读数是一窗一窗的，同向好几窗就叠成
                     * 跨量级的跳跃（实测两千批能从 1e-4 叠到 1e759，lr 直接溢出、
                     * 整段发散到 18.8）。限幅之后它还是按比例跟，只是不再把批间
                     * 噪声当成趋势放大。
                     */
                    if (!(m > 0.0) || m != m || m > 1e6)
                        m = 1.5;
                    if (m > 1.5)
                        m = 1.5;
                    if (m < 0.66666666666666663)
                        m = 0.66666666666666663;
                    eta *= m;
                    /*
                     * 只朝中线回拉一档：纯乘性走在"损失一路变好"时会把步长顶到
                     * 带上限，然后整趟只剩一个读数（实测 3e-5 起步，四万样本就
                     * 贴到 lock 30）。指数 0.85 = 每批有 15% 回到带的中线，
                     * 带本身不变（3e-4 到 3e-3），只是不再单调地往上贴。
                     */
                    {
                        double mid = ae_mid();
                        double r0 = eta / mid;
                        /* AENPULL=0 只用于实验：关掉每批回中线，看纯乘性一路上爬
                         * 能不能踩到 3e-3 而不炸。缺省仍然回拉。 */
                        static const int eta_pull =
                            (getenv("AENPULL") && atoi(getenv("AENPULL")) == 0) ? 0 : 1;

                        /* 回拉只在"损失回头"那几批做：一直变好时不刹车（快），
                         * 一旦 ema_win 比上一批高，就把离中线的距离折一半（稳）。
                         * 对称的另一半：eta 在中线以下、且这一批损失确实在降（ema_win
                         * 不高于上一批）时，同样把离中线的距离折一半往上抬。两条都用
                         * mid*sqrt(r0)，上下幅度一模一样，机会平等；差别只在触发条件
                         * ——变坏才往下、变好才往上，不是"损失一坏就加速"。 */
                        if (eta_pull && r0 > 0.0 && eta > mid && ema_win > prev_win) {
                            double e0 = eta;

                            eta = mid * sqrt(r0);
                            if (getenv("AEPULL_DBG"))
                                fprintf(stderr, "PULL down %.6f -> %.6f mid=%.6f ema=%.4f prev=%.4f\n",
                                        e0, eta, mid, ema_win, prev_win);
                        } else if (eta_pull && r0 > 0.0 && eta < mid && !(ema_win > prev_win)) {
                            double e0 = eta;

                            eta = mid * sqrt(r0);
                            if (getenv("AEPULL_DBG"))
                                fprintf(stderr, "PULL up %.6f -> %.6f mid=%.6f ema=%.4f prev=%.4f\n",
                                        e0, eta, mid, ema_win, prev_win);
                        }
                    }
                    /* 基准步长的量程按"人的灵敏度 1 到 0.1"关，但带子的位置由实测定：
                     * 从零起跑那阵 3e-3（lock 908）稳得住；接着训一个已经收敛到 10.04 的
                     * 12M，5e-4 就倒退、9.5e-4 直接崩（见 ae_lo 上面的读数），所以现在
                     * 带子是 1e-4..3e-4、中线 1.7e-4。 */
                    if (eta < ae_lo())
                        eta = ae_lo();
                    if (eta > ae_hi())
                        eta = ae_hi();
                    if (eta_fixed)
                        eta = eta_fix_val;
                }
                /* AESTAB 实验：这一批的损失读数先存起来——梯度要等 k_led 合账之后
                 * 才有一本（dled 平时是零，合完账才被填上），所以信号在那时再算。 */
                if (!hp_replay) {
                    stab_now = now;
                    stab_ema = ema_win;
                    stab_prev = prev_win;
                }
                prev_win = ema_win;
                if (nbatch % 10 == 0)
                    fprintf(stderr, "批 %d 样本 %lld 均损 %.4f 平滑 %.4f eta %.6f (%.4f%%)\n", nbatch,
                            done + bt, now, ema_win, eta, eta * 100.0);
            }
            /* 各块不再并成一本：每块结算时直接读自己那份 g_gr[b]，
             * 结完它自己清。块间冲突不存在（同一格被两块碰到时按块序先后结算）。 */
            cudaEventRecord(ev2);
            cudaMemcpy(hlp, dlp, (size_t)bt * sizeof(double),
                       cudaMemcpyDeviceToHost);
            if (getenv("BP_LD")) {
                struct bp_dev_gr *hg2 = (struct bp_dev_gr *)malloc(sizeof(struct bp_dev_gr));
                unsigned char *hg2raw = (unsigned char *)malloc(bp_dev_gr_bytes());
                unsigned int q;
                int w;
                mem_i64 s2[11];

                cudaMemcpy(hg2raw, BP_GR_BODY(dled), bp_dev_gr_bytes(),
                           cudaMemcpyDeviceToHost);
                bp_dev_gr_bind(hg2, hg2raw);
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
            /*
             * 交给核的是 double：没有整数截断、没有上限、没有下限，
             * 也不垫高任何小数。
             */
            /* 交给核的不是"改几个最小单位"，而是"改权重的多少比例"再乘权重尺度。
             * eta 无量纲，乘上 BP_WSCALE 才变成核里 Q20 的位移。
             * 退火这一半是原基类文件里的 lr = lr/(1+step/H)（H 就是段 5 的
             * lang_lr_horizon）：这一版曾经只剩正反馈、丢掉了退火，于是步长一旦
             * 被抬上去就再没有东西往下压。累计步数含 argv[15] 的起点步数。 */
            if (eta_fixed) {
                eta_eff = eta_fix_val;
            } else {
                /* 自适应的步长本身就在带宽里走（ae_lo()..ae_hi()，缺省 1e-4~3e-4）：
                 * 损失变好就抬、变坏就落，从"满灵敏度"慢慢松到"十分灵敏度"。
                 * 这里不再乘 horizon 那条长退火——40,000 是"一段的步数尺度"，
                 * 拿它除整趟几百段的累计步数，两百万步就把步长除成 3e-6、
                 * lock 掉到 1，损失原地打转，那正是上一趟卡住的原因。 */
                eta_eff = eta;
                if (eta_eff < ae_lo())
                    eta_eff = ae_lo();
                if (eta_eff > ae_hi())
                    eta_eff = ae_hi();
            }
            lr = eta_eff * BP_WSCALE;
            /* 把退火接回来：原基类 lang.c 是 lr/(1+step/H)。
             * 这一版摘掉了退火，只剩"定值/自适应"这条正反馈，步长一旦抬上去
             * 就没有东西往下压，权重按恒定的 lr 一路漂：读数先降到词频平台、
             * 之后每批固定走 lr 个 Q20 单位、logit 越推越大，最后一次全批下溢。
             * AEHORIZON 给"半衰样本数"，done=H 时 lr 减半。缺省 0 = 不退火。 */
            {
                static double lr_h = -1.0;

                if (lr_h < 0) {
                    const char *eh = getenv("AEHORIZON");

                    lr_h = (eh != NULL) ? atof(eh) : 0.0;
                }
                if (lr_h > 1.0)
                    lr = lr * (lr_h / (lr_h + (double)done));
            }
            lr_last = (mem_i32)lr;
            if (dbg && done == 0) {
                struct bp_dev_gr *hg = (struct bp_dev_gr *)malloc(sizeof(struct bp_dev_gr));
                unsigned char *hraw = (unsigned char *)malloc(bp_dev_gr_bytes());
                mem_i64 s[11];
                unsigned int q;
                int w;

                cudaMemcpy(hraw, BP_GR_BODY(dled), bp_dev_gr_bytes(),
                           cudaMemcpyDeviceToHost);
                bp_dev_gr_bind(hg, hraw);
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
            /* 一批结一次。
             *
             * 旧做法是把 nblk 本局部账各结一次：同一格被拆成 16 次小步、
             * 每步的 lr 又先除以 16，等于把一整步的学习量按块数切碎；
             * 而且一次结算只覆盖 BP_TILE 个样本碰到的格，同一格要等很久
             * 才轮到下一次。
             *
             * 现在先把 16 本局部账合成一本总账（k_led），再用这一批真正的
             * 样本数当分母、整份 lr 结算一遍：梯度是被平均过的，方向才对，
             * 覆盖也从"一块的并集"变成"整批的并集"。 */
            {
                unsigned int tot = (unsigned int)BPSZ_TOT;
                int kg = 512;
                int btx = bt > 0 ? bt : 1;

                lrb = lr;
                sg = (int)((tot + 255u) / 256u);
                if (sg > 1024)
                    sg = 1024;
                cudaEventRecord(ev2b);
                k_setgr<<<1, 1>>>(dled);
                if (getenv("AECK2") != NULL) {
                    cudaError_t ce = cudaDeviceSynchronize();
                    struct bp_dev_gr *hgr = NULL, *hled = NULL;

                    cudaMemcpyFromSymbol(&hgr, g_gr, sizeof(hgr));
                    cudaMemcpyFromSymbol(&hled, g_led, sizeof(hled));
                    fprintf(stderr,
                            "CK setgr1 -> %s gr=%p led=%p dgr=%p dled=%p grB=%zu\n",
                            cudaGetErrorString(ce), (void *)hgr, (void *)hled,
                            (void *)dgr, (void *)dled, bp_dev_gr_bytes());
                    fflush(stderr);
                    if (ce != cudaSuccess)
                        return 1;
                }
#ifndef BP_SHARE_LED
                if (getenv("AECK") != NULL) {
                    int li;

                    {
                        mem_i64 hsym[2];

                        k_led<<<1, 1>>>(nblk, 99);
                        cudaDeviceSynchronize();
                        cudaMemcpy(hsym, dled, sizeof(hsym),
                                   cudaMemcpyDeviceToHost);
                        fprintf(stderr, "CK sym gr=%p led=%p | dgr=%p dled=%p\n",
                                (void *)(size_t)hsym[0],
                                (void *)(size_t)hsym[1], (void *)dgr,
                                (void *)dled);
                        fflush(stderr);
                    }
                    for (li = 0; li < 12; li++) {
                        cudaError_t ce;

                        k_led<<<kg, 256>>>(nblk, li);
                        ce = cudaDeviceSynchronize();
                        fprintf(stderr, "CK led[%d] -> %s\n", li,
                                cudaGetErrorString(ce));
                        fflush(stderr);
                        if (ce != cudaSuccess)
                            return 1;
                    }
                } else {
                    k_led<<<kg, 256>>>(nblk, -1);
                }
#endif
                k_setgr<<<1, 1>>>(dled);
                /* Q20 量子账只能在这里数：k_led 合完账、k_settle 还没把它清掉。
                 * 段末再数就只剩零——第一版就是那样白跑了一趟。 */
                {
                    static int qhi_done = 0;
                    const char *qd = getenv("AELAG_DBG");

                    if (!qhi_done && qd != NULL && qd[0] == '1') {
                        unsigned long long hq[12];
                        unsigned long long *qq = NULL;

                        qhi_done = 1;
                        memset(hq, 0, sizeof(hq));
                        if (cudaMalloc((void **)&qq,
                                       12 * sizeof(unsigned long long)) ==
                            cudaSuccess) {
                            cudaMemset(qq, 0, 12 * sizeof(unsigned long long));
                            k_qhist<<<1, 256>>>(qq);
                            cudaMemcpy(hq, qq,
                                       12 * sizeof(unsigned long long),
                                       cudaMemcpyDeviceToHost);
                            cudaFree(qq);
                            fprintf(stderr,
                                    "Q20 嵌入 %llu 格：零 %llu 一 %llu 2-7 %llu 8-63 %llu ≥64 %llu 峰 %llu\n",
                                    hq[0], hq[1], hq[2], hq[3], hq[4], hq[5], hq[6]);
                            fprintf(stderr,
                                    "Q20 信号 %d 格：零 %llu 1-7 %llu 8-63 %llu ≥64 %llu 峰 %llu\n",
                                    BP_HID * BP_EMB, hq[7], hq[8], hq[9], hq[10],
                                    hq[11]);
                        }
                    }
                }
                /* ===== AESTAB：把步长挂到梯度稳定度上（缺省关）
                 *   AESTAB=1：相邻两批账本梯度的方向一致度 cos 与幅度比 ratio。
                 *   AESTAB=2：一阶预测下降（上步步长 × 上批 ‖g‖²）与实测平滑损失下降之比 γ，
                 *              用 γ 自身的滑动均值做无量纲化，免得先标定单位。
                 * 位置必须在这里：k_led 合完账、k_settle 还没把账本清掉。 */
                {
                    static int stab_mode = -1;
                    static mem_i64 *scur = NULL;   /* 一本账的裸字节，按 mem_i64 数下标 */
                    static mem_i64 *sprev = NULL;
                    static double sg2p = 0.0, sgmed = 0.0, setap = 0.0;
                    static double srraw = 0.0; /* 未归一化的 实测降幅/预测降幅：曲率增益原值 */
                    static int graw = -1;      /* AEGRAW=1：γ 直接用原值，不再除自身滑动均值 */
                    static int shave = 0;
                    static int deg_run = 0; /* 连续恶化的批数：连退三次就再对折一档 */
                    /* gn 的缺省必须是"没有信号"，不能是好信号：以前缺省 1.0，正好命中
                     * "gn > 0.9 就 ×1.15"，于是首批、以及 p1/sgmed 还没立起来的那几批
                     * 都在无脑抬步长，十几批就顶到 ae_hi()，之后损失一路变坏也不下来。 */
                    double cosv = 1.0, ratio = 1.0, g2 = 0.0, gr = 0.0, gn = (double)NAN;
                    const double mid_eta = ae_mid();

                    if (stab_mode < 0) {
                        const char *e = getenv("AESTAB");

                        stab_mode = e ? atoi(e) : 0;
                        if (e) {
                            const char *g = getenv("AEGRAW");

                            graw = g ? atoi(g) : 0;
                        }
                        if (stab_mode) {
                            scur = (mem_i64 *)malloc(bp_dev_gr_bytes());
                            sprev = (mem_i64 *)malloc(bp_dev_gr_bytes());
                        }
                    }
                    if (stab_mode && !hp_replay) {
                        unsigned long long nq = bp_dev_gr_bytes() / sizeof(mem_i64);
                        /* 嵌入账 ge 是"哪几个词被碰到"的稀疏行账，两批碰到的行根本不同，
                         * 拿它的 cos 只会看到噪声。方向一致度只读后面那几张稠密表。 */
                        unsigned long long q0 = (unsigned long long)(BP_OUT * BP_EMB);
                        unsigned long long q;
                        double dot = 0.0;

                        cudaMemcpy(scur, BP_GR_BODY(dled), bp_dev_gr_bytes(),
                                   cudaMemcpyDeviceToHost);
                        for (q = 0; q < nq; q++) {
                            double v = (double)((mem_i64 *)scur)[q];

                            if (q >= q0) {
                                g2 += v * v;
                                if (shave)
                                    dot += v * (double)sprev[q];
                            }
                        }
                        if (shave && g2 > 0.0 && sg2p > 0.0) {
                            cosv = dot / sqrt(g2 * sg2p);
                            ratio = sqrt(g2 / sg2p);
                        }
                        if (setap > 0.0 && sg2p > 0.0) {
                            double p1 = sg2p * setap * BP_WSCALE;
                            double adl = stab_prev - stab_ema;

                            if (p1 > 0.0) {
                                double rr = fabs(adl) / p1;

                                srraw = adl / p1;
                                sgmed = sgmed > 0.0 ? sgmed * 0.9 + rr * 0.1 : rr;
                                if (graw)
                                    gn = adl / p1; /* 曲率增益原值：γ = 实测降幅 / 预测降幅 */
                                else if (sgmed > 0.0)
                                    gn = (adl / p1) / sgmed;
                            }
                            gr = adl;
                        }
                        /* 没有信号（gn = NaN）就一律不动步长：宁可这一批不调，也不许把
                         * "算不出来"当成"梯度很稳"来加步长。 */
                        if (!eta_fixed && (stab_mode == 1 ? (shave && g2 > 0.0) : gn == gn)) {
                            if (stab_mode == 1) {
                                /* 相邻批一致度法则：方向还指着同一处、幅度没暴涨才允许上调；
                                 * 方向翻脸（cos<0）或幅度暴涨（>2 倍）直接一刀回中线；
                                 * 方向变糊（cos<0.5）只朝中线折一档，不给上涨。 */
                                if (cosv > 0.8 && ratio > 0.7 && ratio < 1.4)
                                    eta *= 1.15;
                                else if (cosv < 0.0 || ratio > 2.0)
                                    eta = mid_eta;
                                else if (cosv < 0.5)
                                    eta = mid_eta * sqrt(eta / mid_eta);
                            } else {
                                /* 连续、且上下对称：gn 已按自身滑动均值无量纲化，
                                 * gn≈1 是常态，gn<0 是在退。乘数取 2^(gn/4)，gn 限在
                                 * ±3，两侧幅度一样（每批最多 ±0.75 个 octave）。
                                 * 之前那版 √(1+gn)：gn=-1 就给 0、gn=-3 砍到底，而涨
                                 * 最多 1.4 倍，下比上狠一倍多，所以步长永远单边滑向地板，
                                 * 停在 90 再不回来。 */
                                double gg = gn;

                                if (gg > 3.0)
                                    gg = 3.0;
                                if (gg < -3.0)
                                    gg = -3.0;
                                eta *= pow(2.0, gg / 4.0);
                                deg_run = 0;
                            }
                            if (eta < ae_lo())
                                eta = ae_lo();
                            if (eta > ae_hi())
                                eta = ae_hi();
                            /* 段内带宽交给 ae_lo()/ae_hi()：脚本按"中点 ÷ W .. 中点 × W"
                             * 下发（W 默认 √3），这里不再另加一道 ±SEA_BAND 的硬夹。
                             * 原来那道夹把带子锁成中点 ±10 格（lock 500 上只有 ±2%），
                             * 一进 10 以下曲率变陡，学习率被夹在原地降不下来，只能硬顶着
                             * 走，一撞就飞——v11（带宽 289..866）从不这样。 */
                            lrb = eta * BP_WSCALE;
                        }
                        memcpy(sprev, scur, bp_dev_gr_bytes());
                        sg2p = g2;
                        setap = eta;
                        shave = 1;
                        if (nbatch <= 8 || nbatch % 4 == 0)
                            fprintf(stderr,
                                    "STAB n=%d m=%d cos=%.3f ratio=%.3f g2=%.3e ema=%.4f gam=%.3e gan=%.3f raw=%.3e eta=%.6f\n",
                                    nbatch, stab_mode, cosv, ratio, g2, stab_ema, gr, gn, srraw, eta);
                    }
                }
                k_settle<<<sg, 256>>>(btx, lrb, advq, 0u, tot);
                if (getenv("AECK") != NULL) {
                    cudaError_t ce = cudaDeviceSynchronize();

                    fprintf(stderr, "CK settle -> %s\n", cudaGetErrorString(ce));
                    fflush(stderr);
                    if (ce != cudaSuccess)
                        return 1;
                }
                /* 一次性探针：确认 LAG 的账真的被 k_settle 结算进了 bplagw。
                 * m 非零说明 Adam 走了，w 偏离初值（±0.0039）说明权重真的动了。 */
                {
                    static int lag_pr = 0;
                    const char *db = getenv("AELAG_DBG");

                    if (lag_pr < 2 && db != NULL && db[0] == '1') {
                        mem_fx hw[4];
                        double hm[4];

                        cudaMemcpy(hw, dlag + (size_t)2 * BP_LAGD * BP_LAGN,
                                 sizeof(hw), cudaMemcpyDeviceToHost);
                        cudaMemcpy(hm, daml, sizeof(hm), cudaMemcpyDeviceToHost);
                        fprintf(stderr,
                                "LAGW b=%d w %.6f %.6f %.6f %.6f | m %.3e %.3e\n",
                                nbatch, (double)hw[0] / (double)BONE,
                                (double)hw[1] / (double)BONE,
                                (double)hw[2] / (double)BONE,
                                (double)hw[3] / (double)BONE, hm[0], hm[1]);
                        lag_pr++;
                    }
                }
                /* 连接账结算：快路径攒的原始和，按折入率进慢记忆，剩余按保留率衰减。
                 * 这一笔不过 Adam——频次就是厚度。 */
                if (conn > 0 && cfold > 0)
                    k_confold<<<(int)((BPSZ_TOT + 255u) / 256u), 256>>>(cfold, absorb);
                if (getenv("AECK") != NULL) {
                    cudaError_t ce = cudaDeviceSynchronize();

                    fprintf(stderr, "CK confold -> %s\n", cudaGetErrorString(ce));
                    fflush(stderr);
                    if (ce != cudaSuccess)
                        return 1;
                }
            }
            /* 结算完，问一下这次到底碰了多少格。梯度为零的格子在
             * bp_settle_one 里早就 return 了，所以这个数就是"稀疏写入"的实测值。 */
            {
                unsigned long long tn = 0ULL;
                void *sym = NULL;

                cudaMemcpyFromSymbol(&tn, bp_touch_n, sizeof(tn), 0,
                                     cudaMemcpyDeviceToHost);
                touch_sum += tn;
                touch_batches++;
                if (cudaGetSymbolAddress(&sym, bp_touch_n) == cudaSuccess && sym)
                    cudaMemset(sym, 0, sizeof(unsigned long long));
            }
            cudaEventRecord(ev3);
            cudaEventSynchronize(ev3);
            cudaEventElapsedTime(&dml, ev2b, ev3);
            t_set += dml;
            if (cudaDeviceSynchronize() != cudaSuccess) {
                fprintf(stderr, "kernel: %s\n",
                        cudaGetErrorString(cudaGetLastError()));
                return 1;
            }
            /* 夹子的抬档/收档整块已拆：没有上限，就没有需要跟着长或收的天花板。 */
            done += bt;
            /* 成熟度回收（AEQRESET）。
             *
             * 上传权重那一段（本文件 2506 行附近）每次都把 me/m1/m2 清零，所以
             * 逐段模式每 25,000 样本重启一次，这张表就等于每段从 0 起算。单进程
             * 没有这个动作：表只涨不回落，越过阈值之后同一批样本给出的更新方向和
             * 幅度都变了，读数就一路往上漂，和 eta 大小、回放、钉长都无关。
             * 这里把它显式做出来：每 AEQRESET 个样本清一次，做的是重启本来就在
             * 做的那件事，只是不退出进程。AEQRESET 不设（0）时这段不执行。 */
            {
                static long long qRst = -1;
                static long long qNext = 0;

                if (qRst < 0) {
                    const char *eq = getenv("AEQRESET");

                    qRst = (eq != NULL) ? atoll(eq) : 0;
                    qNext = (qRst > 0) ? qRst : 0;
                }
                if (qRst > 0 && done >= qNext) {
                    /* 成熟度和 Adam 的两份矩都要清。重启时这两样本来就是从零起步
                     * （见权重上传段"成熟度从 .act 里跟着来，矩从零起步"），只清
                     * 成熟度等于只做了一半，v 表一直累积同样会把更新拖偏。 */
                    cudaMemset(dme, 0, (size_t)SZ_E * sizeof(mem_m32));
                    cudaMemset(dm1, 0, (size_t)SZ_W1 * sizeof(mem_m32));
                    cudaMemset(dm2, 0, (size_t)SZ_WP * sizeof(mem_m32));
                    cudaMemset(dame, 0, (size_t)SZ_E * sizeof(bp_opt));
                    cudaMemset(dave, 0, (size_t)SZ_E * sizeof(bp_opt));
                    cudaMemset(dam1, 0, (size_t)SZ_W1 * sizeof(bp_opt));
                    cudaMemset(dav1, 0, (size_t)SZ_W1 * sizeof(bp_opt));
                    cudaMemset(dam2, 0, (size_t)SZ_WP * sizeof(bp_opt));
                    cudaMemset(dav2, 0, (size_t)SZ_WP * sizeof(bp_opt));
                    cudaMemset(dam6, 0, (size_t)SZ_W2 * sizeof(bp_opt));
                    cudaMemset(dav6, 0, (size_t)SZ_W2 * sizeof(bp_opt));
                    cudaMemset(dcfm, 0, (size_t)SZ_CF * sizeof(bp_opt));
                    cudaMemset(dcfv, 0, (size_t)SZ_CF * sizeof(bp_opt));
                    cudaMemset(dcsm, 0, (size_t)SZ_CS * sizeof(bp_opt));
                    cudaMemset(dcsv, 0, (size_t)SZ_CS * sizeof(bp_opt));
                    cudaMemset(dcnm, 0, (size_t)SZ_CN * sizeof(bp_opt));
                    cudaMemset(dcnv, 0, (size_t)SZ_CN * sizeof(bp_opt));
                    cudaMemset(dckm, 0, (size_t)SZ_CVK * sizeof(bp_opt));
                    cudaMemset(dckv, 0, (size_t)SZ_CVK * sizeof(bp_opt));
                    cudaMemset(daml, 0, (size_t)BPSZ_LAG * sizeof(bp_opt));
                    cudaMemset(davl, 0, (size_t)BPSZ_LAG * sizeof(bp_opt));
                    cudaMemset(BP_GR_BODY(dled), 0, bp_dev_gr_bytes());
                    qNext = (done / qRst + 1) * qRst;
                    printf("QRST done=%lld 成熟度与矩清零（AEQRESET=%lld）\n",
                           (long long)done, qRst);
                    fflush(stdout);
                }
            }
            /* 每 10,000 一段的结算：复用段末那三行的字符串与输出流（SENS 走 stdout、
             * 稀疏 走 stderr、SEG 走 stdout），不另造格式。窗口量在这里清零，
             * 所以这三行只算这 10,000 本身，与段末口径一致。 */
            {
                static long long nextSegD = 0;
                const char *eSeg = getenv("AESEG");
                long long segLen = (eSeg != NULL && atoll(eSeg) > 0) ? atoll(eSeg) : 10000;

                if (nextSegD == 0)
                    nextSegD = (done / segLen + 1) * segLen;
                while (done >= nextSegD) {
                    /* 每段末把 bpe 每行长度钉回启动时的范数（只改长度）。
                     * 目的：分开“门是方向的天花板”还是“方向与长度互相挤占”。 */
                    {
                        static float *dn0 = NULL;
                        /* 钉长开关：AEPIN（不传=不钉，传=钉）。默认关，
                         * 免得钉长这套旧机制掺进“不封顶”的读数里。 */
                        if (dn0 == NULL) {
                            float *h0 = (float *)malloc((size_t)BP_OUT * sizeof(float));
                            mem_i32 *wi = (mem_i32 *)(void *)(blob + 8);
                            size_t r, i;
                            int d;
                            for (r = 0; r < (size_t)BP_OUT; r++) {
                                double s = 0.0;
                                for (i = 0; i < (size_t)BP_EMB; i++) {
                                    double v = (double)wi[r * (size_t)BP_EMB + i];
                                    s += v * v;
                                }
                                h0[r] = (float)sqrt(s);
                            }
                            d = cudaMalloc((void **)&dn0, (size_t)BP_OUT * sizeof(float));
                            if (d != cudaSuccess) {
                                dn0 = NULL;
                                printf("PIN 显存分配失败：%s\n", cudaGetErrorString((cudaError_t)d));
                            } else {
                                cudaMemcpy(dn0, h0, (size_t)BP_OUT * sizeof(float),
                                           cudaMemcpyHostToDevice);
                                printf("PIN 基准行范数就位 n=%u dim=%u\n", (unsigned)BP_OUT,
                                       (unsigned)BP_EMB);
                            }
                            free(h0);
                            fflush(stdout);
                        }
                        /* AEPIN 非空即开的老判据把 AEPIN=0 也当成开：连跑里关不掉钉长，
                         * 每块白花 4~5 秒（6 块 9 万样本从 5,000+ 掉到 2,106）。
                         * 现在 0 就是关，别的值（含空）按开。 */
                        if (dn0 != NULL && getenv("AEPIN") != NULL &&
                            strcmp(getenv("AEPIN"), "0") != 0 &&
                            *getenv("AEPIN") != '\0') {
                            int nb = (BP_OUT + 127) / 128;
                            k_pin_rows<<<nb, 128>>>(de, dn0, BP_OUT, BP_EMB);
                            cudaDeviceSynchronize();
                            printf("PIN 行长度已钉回 err=%s\n", cudaGetErrorString(cudaGetLastError()));
                            fflush(stdout);
                        }
                        /* 输出层 wp 也要钉：logit = Σ_u wp[u][k]·h[u]。嵌入被钉住，
                         * h 就有界；但 wp 自己无界，每批按 bp_adam 走固定位移 lr，
                         * 几百批后 logit 被顶过 softmax 的 ~27，整批下溢成 27631。
                         * 基准同样取启动（未训练）那一份的行范数。 */
                        {
                            static float *dwn0 = NULL;

                            if (dwn0 == NULL) {
                                size_t wpoff = SZ_E + SZ_W1 + SZ_CF + SZ_CVK +
                                               SZ_CN + SZ_CS + SZ_W2 + SZ_B1;
                                mem_i32 *wi = (mem_i32 *)(void *)(blob + 8 + wpoff * 4);
                                float *h0 = (float *)malloc((size_t)BP_HID * sizeof(float));
                                size_t r, ii;
                                int dd;

                                for (r = 0; r < (size_t)BP_HID; r++) {
                                    double s = 0.0;

                                    for (ii = 0; ii < (size_t)BP_EMB; ii++) {
                                        double v = (double)wi[r * (size_t)BP_EMB + ii];
                                        s += v * v;
                                    }
                                    h0[r] = (float)sqrt(s);
                                }
                                dd = cudaMalloc((void **)&dwn0,
                                                (size_t)BP_HID * sizeof(float));
                                if (dd != cudaSuccess) {
                                    dwn0 = NULL;
                                    printf("PIN wp 显存分配失败：%s\n",
                                           cudaGetErrorString((cudaError_t)dd));
                                } else {
                                    cudaMemcpy(dwn0, h0, (size_t)BP_HID * sizeof(float),
                                               cudaMemcpyHostToDevice);
                                    printf("PIN 输出层基准就位 n=%u dim=%u\n",
                                           (unsigned)BP_HID, (unsigned)BP_EMB);
                                }
                                free(h0);
                                fflush(stdout);
                            }
                            if (dwn0 != NULL && getenv("AEPIN") != NULL &&
                                strcmp(getenv("AEPIN"), "0") != 0 &&
                                *getenv("AEPIN") != '\0') {
                                int nbw = (BP_HID + 127) / 128;
                                k_pin_rows<<<nbw, 128>>>(dwp, dwn0, BP_HID, BP_EMB);
                                cudaDeviceSynchronize();
                                printf("PIN 输出层已钉回 err=%s\n",
                                       cudaGetErrorString(cudaGetLastError()));
                                fflush(stdout);
                            }
                        }
                    }
                    unsigned long long al4 = 0ULL, am4 = 0ULL, ah4 = 0ULL;
                    unsigned long long tpm4 =
                        touch_batches > 0 ? touch_sum / (unsigned long long)touch_batches : 0ULL;
                    double tot4;

                    cudaMemcpyFromSymbol(&al4, bp_a_lo, sizeof(al4), 0, cudaMemcpyDeviceToHost);
                    cudaMemcpyFromSymbol(&am4, bp_a_mid, sizeof(am4), 0, cudaMemcpyDeviceToHost);
                    cudaMemcpyFromSymbol(&ah4, bp_a_hi, sizeof(ah4), 0, cudaMemcpyDeviceToHost);
                    tot4 = (double)(al4 + am4 + ah4);
                    printf("SENS lo=%.2f mid=%.2f hi=%.2f n=%llu err=%s\n",
                           tot4 > 0 ? 100.0 * (double)al4 / tot4 : 0.0,
                           tot4 > 0 ? 100.0 * (double)am4 / tot4 : 0.0,
                           tot4 > 0 ? 100.0 * (double)ah4 / tot4 : 0.0, al4 + am4 + ah4,
                           cudaGetErrorString(cudaGetLastError()));
                    fflush(stdout);
                    printf("稀疏 批均触及 %llu 格 / 全表 %u = %.2f%%，每样本 %.1f 格\n",
                           tpm4, (unsigned)BPSZ_TOT,
                           tpm4 > 0 ? 100.0 * (double)tpm4 / (double)BPSZ_TOT : 0.0,
                           batch > 0 ? (double)tpm4 / (double)batch : 0.0);
                    fflush(stdout);
                    /* 留出：AEHOLD 指向留出片，每段末用刚更新完的权重对同一批窗做一次
                     * 纯前向（固定窗、不回传），报平均 nats。同一把尺子，块间才可比。
                     * 这套缓冲是留出专用的：绝不碰训练主循环的 buf/dctx/dtgt/dloss/
                     * hctx/htgt/hloss，否则每块之后那一批的均损会被洗成 0（实测过，
                     * 每 10 批就出现一次“均损 0.0000”，损失跟着一路反弹）。 */
                    {
                        static FILE *hf = NULL;
                        static int hst = -1;
                        static unsigned short *ebuf = NULL;
                        static unsigned short *ehctx = NULL;
                        static unsigned int *ehtgt = NULL;
                        static int *ehloss = NULL;
                        static unsigned short *edctx = NULL;
                        static unsigned int *edtgt = NULL;
                        static int *edloss = NULL;
                        const char *hp = getenv("AEHOLD");
                        int hn = 4096;

                        if (getenv("AEHOLDN") != NULL && atoll(getenv("AEHOLDN")) > 0)
                            hn = (int)atoll(getenv("AEHOLDN"));
                        if (hst < 0) {
                            hf = hp != NULL ? fopen(hp, "rb") : NULL;
                            hst = (hf != NULL) ? 1 : 0;
                            if (hst == 1) {
                                ebuf = (unsigned short *)calloc(BP_CTX + 1,
                                                                sizeof(unsigned short));
                                ehctx = (unsigned short *)calloc((size_t)batch * BP_CTX,
                                                                 sizeof(unsigned short));
                                ehtgt = (unsigned int *)calloc((size_t)batch,
                                                               sizeof(unsigned int));
                                ehloss = (int *)calloc((size_t)batch, sizeof(int));
                                if (cudaMalloc((void **)&edctx, (size_t)batch * BP_CTX * 2) !=
                                        cudaSuccess ||
                                    cudaMalloc((void **)&edtgt, (size_t)batch * 4) != cudaSuccess ||
                                    cudaMalloc((void **)&edloss, (size_t)batch * 4) != cudaSuccess) {
                                    hst = 0;
                                }
                            }
                        }
                        if (hst == 1 && ebuf != NULL && ehctx != NULL && edctx != NULL) {
                            int got4 = 0;
                            int q5;

                            fseek(hf, 0, SEEK_SET);
                            for (q5 = 0; q5 < hn && q5 < batch; q5++) {
                                if (fread(ebuf, 2, BP_CTX + 1, hf) != (size_t)(BP_CTX + 1))
                                    break;
                                memcpy(ehctx + (size_t)q5 * BP_CTX, ebuf, BP_CTX * 2);
                                ehtgt[q5] = ebuf[BP_CTX];
                                got4++;
                            }
                            if (got4 > 0) {
                                double en = 0.0;
                                cudaError_t e8;

                                cudaMemcpy(edctx, ehctx, (size_t)got4 * BP_CTX * 2,
                                           cudaMemcpyHostToDevice);
                                cudaMemcpy(edtgt, ehtgt, (size_t)got4 * 4,
                                           cudaMemcpyHostToDevice);
                                cudaMemset(edloss, 0, (size_t)got4 * 4);
                                if (tf_eval_nats(blob, ehctx, ehtgt, got4, edloss) != 0)
                                    return 1;
                                e8 = cudaDeviceSynchronize();
                                cudaMemcpy(ehloss, edloss, (size_t)got4 * 4,
                                           cudaMemcpyDeviceToHost);
                                for (q5 = 0; q5 < got4; q5++)
                                    en += ehloss[q5];
                                printf("EVAL nats=%.4f n=%d err=%s\n", en / (double)got4 / 1000.0,
                                       got4, cudaGetErrorString(e8));
                                /* 探针：每窗原始损失（千分位整数），看均值是不是几真值平均 */
                                printf("EVRAW grid=%u bt=%d n=%d :",
                                        (unsigned)grid.x, bt, got4);
                                for (q5 = 0; q5 < got4; q5++)
                                    printf(" %d", ehloss[q5]);
                                printf("\n");
                                fflush(stdout);
                                fflush(stdout);
                            }
                        }
                    }
                    if (acc_n > 0)
                        seg_last = acc_now / (double)acc_n;
                    printf("SEG done=%lld total=%lld ms=%.1f loss=%.4f fp=%llu lock=%d lr=%.4f%%\n",
                           (long long)done, base_step + done,
                           (double)t_set, acc_n > 0 ? acc_now / (double)acc_n : seg_last, 0ULL,
                           (int)lr_last, eta_eff * 100.0);
                    /* 块行（驱动那边的"段"）：一块一条，和 SEG 同一个边界、同一个数。
                     * 原来那条 PROG 按全局 10,000 打点，和 15,000 的块错位，最后一块
                     * 落在循环外，一块段行都打不出来。 */
                    printf("PROG done=%lld ce=%.4f eta=%.6f lock=%d\n",
                           (long long)(base_step + done),
                           acc_n > 0 ? acc_now / (double)acc_n : seg_last, eta_eff,
                           (int)lr_last);
                    fflush(stdout);
                    fflush(stdout);
                    {
                        void *sa4 = NULL;

                        if (cudaGetSymbolAddress(&sa4, bp_a_lo) == cudaSuccess && sa4)
                            cudaMemset(sa4, 0, sizeof(al4));
                        if (cudaGetSymbolAddress(&sa4, bp_a_mid) == cudaSuccess && sa4)
                            cudaMemset(sa4, 0, sizeof(am4));
                        if (cudaGetSymbolAddress(&sa4, bp_a_hi) == cudaSuccess && sa4)
                            cudaMemset(sa4, 0, sizeof(ah4));
                    }
                    /* acc 不在这里清：段长是批的整数倍时（如 30,000 = 两批），清掉以后
                     * 段末那条 SEG 就只剩后半截甚至 0，训练那一格开始跳数。段均一直累到
                     * 段末；SENS/稀疏 这两行的采样账仍旧按 segLen 归零，各算各的。 */
                    touch_sum = 0ULL;
                    touch_batches = 0;
                    nextSegD += segLen;
                }
            }
            /* 快速验证读数：PROG。它是探针，不是正式训练日志——正式日志只有
             * SENS/稀疏/[段号] 那三行一块。
             * AEPROBE = 连续打印到全局第多少样本为止（0/未设 = 完全不出）。
             * 判据用 base_step + done（全局步数），不是段内 done：段短的时候
             * 段内计数每段都归零，会变成"每段各打一条"。 */
            {
                static long long nextg = -1;
                static long long capg = 0;
                /* 打点间隔跟段长走：段界是 AESEG（=批），PROG 也按批打，一块一行；
                 * 以前钉死 1 万，和 15,000 的批对不齐，一次跨两格还会重复打。 */
                const char *es9 = getenv("AESEG");

                long long pstep = (es9 != NULL && atoll(es9) > 0) ? atoll(es9) : 10000;

                if (nextg < 0) {
                    const char *ep = getenv("AEPROBE");

                    capg = ep != NULL ? atoll(ep) : 0;
                    nextg = ((base_step + done) / pstep + 1) * pstep;
                }
                while (capg > 0 && base_step + done >= nextg && nextg <= capg) {
                    double lp = 0.0;
                    int q4;

                    for (q4 = 0; q4 < bt; q4++)
                        lp += hlp[q4];
                    lp /= (double)(bt > 0 ? bt : 1);
                    /* hlp 里存的是取负后的 Q20 损失，所以这里要取反才是正的 nats：
                     * 之前误把 -lp 改成 lp，驱动收到 ce=-10.6xxx，正则匹配不上，
                     * 一块段行都落不下来（这正是"少打印一条段"的真正原因）。 */
                    printf("PROG done=%lld ce=%.4f eta=%.6f lock=%d\n",
                            (long long)(base_step + done), -lp, eta_eff,
                            (int)lr_last);
                    fflush(stdout);
                    nextg += pstep;
                }
            }
            /* 中途检查点：进程不退出，按样本间隔滚动落盘。
             * AEKEEP = 间隔（样本数，0/未设 = 只在整步跑完时落一次）。
             * 权重先写 <输出>.ckpt 再改名成 <输出>，上一份留 <输出>.prev：
             * 进程被硬杀也不会留半份文件，崩了最多丢一个间隔。 */
            {
                static long long keepN = -1;
                static long long nextKeep = 0;

                if (keepN < 0) {
                    const char *kp = getenv("AEKEEP");

                    keepN = kp != NULL ? atoll(kp) : 0;
                    nextKeep = keepN;
                }
                if (keepN > 0 && done >= nextKeep) {
                    char cp1[512], cp2[512];

                    snprintf(cp1, sizeof(cp1), "%s.ckpt", op);
                    snprintf(cp2, sizeof(cp2), "%s.prev", op);
                    if (g_state != NULL) {
                        uint32_t enc = 0u;
                        double ep = eta;

                        if (ep == ep && ep > 0.0) {
                            if (ep > ae_hi())
                                ep = ae_hi();
                            if (ep < ae_lo())
                                ep = ae_lo();
                            enc = 0x80000000u |
                                  (uint32_t)((int64_t)(log(ep) / log(2.0) * 1000.0) + 1048576LL);
                            seg_set_lang_lr(g_state, (uint32_t)g_state_sz, enc);
                        }
                    }
                    if (save_act(cp1, blob, sz, &net, (mem_u32)(base_step + done))) {
                        remove(cp2);
                        rename(op, cp2);
                        remove(op);
                        rename(cp1, op);
                        /* 快表（.qi）跟着检查点一起走，否则回滚后量到的是冷模型。 */
                        if (cfold > 0 && argc > 11) {
                            void *qip = NULL;

                            if (cudaMemcpyFromSymbol(&qip, bp_qi, sizeof(void *)) ==
                                    cudaSuccess &&
                                qip != NULL) {
                                mem_i32 *hb = (mem_i32 *)malloc(
                                    (size_t)BP_OUT * BP_EMB * sizeof(mem_i32));

                                if (hb != NULL) {
                                    char qn[512];

                                    cudaMemcpy(hb, qip,
                                               (size_t)BP_OUT * BP_EMB * sizeof(mem_i32),
                                               cudaMemcpyDeviceToHost);
                                    snprintf(qn, sizeof(qn), "%s.qi", op);
                                    {
                                        FILE *qf = fopen(qn, "wb");

                                        if (qf != NULL) {
                                            fwrite(hb, sizeof(mem_i32),
                                                   (size_t)BP_OUT * BP_EMB, qf);
                                            fclose(qf);
                                        }
                                    }
                                    free(hb);
                                }
                            }
                        }
                        printf("CKPT step=%lld done=%lld 已落 %s\n",
                                (long long)(base_step + done), (long long)done, op);
                    }
                    nextKeep += keepN;
                }
            }
        }
        cudaEventRecord(e1);
        cudaEventSynchronize(e1);
        cudaEventElapsedTime(&ms, e0, e1);
        cs_close();
        fprintf(stderr, "整步 %lld 样本，%.1f ms，%.0f 样本/秒\n", done, ms,
                (double)done / (ms / 1000.0));
        {
            int nb = 0;

            if (cudaMemcpyFromSymbol(&nb, g_nuc_max, sizeof(nb), 0,
                                     cudaMemcpyDeviceToHost) == cudaSuccess)
                fprintf(stderr, "NUC 块内活跃并集最大 %d 行（每窗选 %d 行）\n", nb, spk);
        }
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
        /* 段末的学习率写回整份里的段 5：下一段读到就接着这一段的尾巴走，
         * 不必每段从 2048 重新起跳。写的是 g_state（save_act 拿去落盘的
         * 那一份），blob 只覆盖段 4 的 payload，够不到段表。 */
        if (g_state) {
            uint32_t enc = 0u;
            double ep = eta;

            /* 落盘的只存基准步长（不存已经退火的那个，否则下一段会双重衰减），
             * 并且先在带宽里夹一次：坏值写回去，下一段就从坏值起手。
             * 夹的口径必须跟带宽一致（ae_lo() 到 ae_hi()）——旧版按 3e-4/3e-3 夹，
             * 带宽下移以后若还按老口径，每段都会把步长写回成偏高的数。 */
            if (!(ep > 0.0) || ep != ep)
                ep = 0.0;
            if (ep > ae_hi())
                ep = ae_hi();
            if (ep > 0.0 && ep < ae_lo())
                ep = ae_lo();
            if (ep > 0.0)
                enc = 0x80000000u |
                      (uint32_t)((int64_t)(log(ep) / log(2.0) * 1000.0) + 1048576LL);
            seg_set_lang_lr(g_state, (uint32_t)g_state_sz, enc);
        }
        /* 海马槽跟着模型文件走：段末落一次，段初读一次。它不属于权重，
         * 但属于这份模型的记忆，所以放在 <模型>.slots 旁边一起搬。 */
        hp_save(mp);
        if (!save_act(op, blob, sz, &net, (mem_u32)(base_step + done)))
            return 1;
        /* 旁路跟着段末一起落：下一段（哪怕重开进程）从这里把 LAG 与矩接上。 */
        {
            const char *cp = getenv("AESIDE");

            if (cp != NULL && cp[0] != '\0') {
                if (ct_write(cp, dlag, daml, davl, base_step + done))
                    fprintf(stderr, "续训：%s 已落（step %lld）\n", cp,
                            (long long)(base_step + done));
                else
                    fprintf(stderr, "续训：写 %s 失败\n", cp);
            }
        }
        /* 势能归快机制自己：快表按频次攒（fold）、按保留率漏（ckeep），段末随
         * <state>.qi 落盘、段初读回。慢机制只给判别积累（bpe 权重），不往外送势，
         * 也不接受外边灌势——这里不再从慢机制那边搬东西进来。 */
        {
            unsigned long long fp = 0;
            double chk = 0.0;

            /* 段末复查：拿段尾若干窗用当前权重重新前向一遍，只算损失、不更新。
             * 段损失就报这个数——老账（跨批累加）已经删掉，读数只有这一条通路。 */
            {
                int cn = 256;
                int q2;
                int got = 0;
                long long t2 = 0;

                if (cn > batch)
                    cn = batch;
                for (q2 = 0; q2 < cn; q2++) {
                    long long ix = done - 1 - q2;

                    if (ix < 0)
                        break;
                    if (cs_read(off + ix * stride, buf, BP_CTX + 1) != 0)
                        break;
                    memcpy(hctx + (size_t)q2 * BP_CTX, buf, BP_CTX * 2);
                    htgt[q2] = buf[BP_CTX];
                    got++;
                }
                if (got > 0) {
                    cudaMemcpy(dctx, hctx, (size_t)got * BP_CTX * 2,
                               cudaMemcpyHostToDevice);
                    cudaMemcpy(dtgt, htgt, (size_t)got * 4, cudaMemcpyHostToDevice);
                    cudaMemsetAsync(dloss, 0, (size_t)got * 4);
                    if (tf_eval_nats(blob, hctx, htgt, got, dloss) != 0)
                        return 1;
                    cudaDeviceSynchronize();
                    cudaMemcpy(hloss, dloss, (size_t)got * 4,
                               cudaMemcpyDeviceToHost);
                    for (q2 = 0; q2 < got; q2++)
                        t2 += hloss[q2];
                    chk = (double)t2 / (double)got / 1000.0;
                    fprintf(stderr, "复查 got=%d head=%d avg=%.4f\n", got,
                            hloss[0], chk);
                }
            }
            for (k = 0; k < (int)sz; k++)
                fp = fp * 131 + blob[k];
            printf("gpu fp %llu step %u lock %d\n", fp,
                   (mem_u32)(base_step + done), (int)lr_last);
            /* 最后一块也要一条 PROG：它落在循环之外，只靠循环里那条就打不出来。 */
            printf("PROG done=%lld ce=%.4f eta=%.6f lock=%d\n",
                   (long long)(base_step + done),
                   acc_n > 0 ? acc_now / (double)acc_n : (chk > 0.0 ? chk : seg_last),
                   eta_eff, (int)lr_last);
            fflush(stdout);
            printf("SEG done=%lld total=%lld ms=%.1f loss=%.4f fp=%llu lock=%d lr=%.4f%%\n",
                   done, base_step + done, ms,
                   acc_n > 0 ? acc_now / (double)acc_n : (chk > 0.0 ? chk : seg_last), fp,
                   (int)lr_last, eta_eff * 100.0);
            /* LAG 反向探针：这一段的实测幅度（Q20）。 */
            {
                const char *db = getenv("AELAG_DBG");

                if (db != NULL && db[0] == '1') {
                    int h4[3] = {0, 0, 0};
                    int *dd = NULL;
                    if (cudaMalloc((void **)&dd, 3 * sizeof(int)) == cudaSuccess) {
                        cudaDeviceSynchronize();
                        cudaMemset(dd, 0, 3 * sizeof(int));
                        k_getlag<<<1, 1>>>(dd);
                        cudaMemcpy(h4, dd, 3 * sizeof(int),
                                   cudaMemcpyDeviceToHost);
                        cudaFree(dd);
                    }
                    fprintf(stderr,
                            "LAG 段 |v| %d 输入 |cv_c| %d 梯度 |dvp| %d（Q20）\n",
                            h4[0], h4[1], h4[2]);
                    /* logit 铺开的实测：全表 max−min，Q20 换成 nats。
                     * 若是随机分布，这一栏会小到看不出结构。 */
                    {
                        int hl[2];
                        int *ld = NULL;

                        hl[0] = -2147483647;
                        hl[1] = 2147483647;
                        if (cudaMalloc((void **)&ld, 2 * sizeof(int)) ==
                            cudaSuccess) {
                            cudaMemcpy(ld, hl, 2 * sizeof(int),
                                       cudaMemcpyHostToDevice);
                            k_logit<<<1, 256>>>(ld);
                            cudaMemcpy(hl, ld, 2 * sizeof(int),
                                       cudaMemcpyDeviceToHost);
                            cudaFree(ld);
                            fprintf(stderr,
                                    "LOGIT 铺开 max %d min %d 差 %.3f nats\n",
                                    hl[0], hl[1],
                                    (double)(hl[0] - hl[1]) / (double)BONE);
                            {
                                int hs[4] = {0, 0, 0, 0};
                                int *sd = NULL;

                                if (cudaMalloc((void **)&sd, 4 * sizeof(int)) ==
                                    cudaSuccess) {
                                    cudaMemset(sd, 0, 4 * sizeof(int));
                                    k_scale<<<1, 256>>>(sd);
                                    cudaMemcpy(hs, sd, 4 * sizeof(int),
                                               cudaMemcpyDeviceToHost);
                                    cudaFree(sd);
                                    fprintf(stderr,
                                            "幅度 |e| %d |h| %d |zp| %d |b2| %d（Q20，BONE %d）\n",
                                            hs[0], hs[1], hs[2], hs[3], BONE);
                                    /* Q20 量子账已在批内（k_led 之后）数过，段末
                                     * 账本早被 k_settle 清空，这里不再重复数。 */
                                }
                            }
                        }
                    }
                }
            }
            /* 接触面实测：到底长出多少条、门拦掉多少（不许手改，直接读）。 */
            if (conn > 0) {
                unsigned long long cfm = 0ULL, cps = 0ULL;
                int crow = 0;

                if (cth > 0) {
                    static unsigned char hcnt[AE_VOCAB_MAX];
                    int ci;

                    cudaMemcpyFromSymbol(&cfm, g_cform, sizeof(cfm));
                    cudaMemcpyFromSymbol(&cps, g_cpush, sizeof(cps));
                    cudaMemcpyFromSymbol(hcnt, g_ccnt, BP_OUT);
                    for (ci = 0; ci < BP_OUT; ci++)
                        if ((int)hcnt[ci] >= cth)
                            crow++;
                }
                printf("CONN wall=%d amp=%d th=%d gap=%d formed=%llu push=%llu rows=%d/%d\n",
                       conn, connamp, cth, cgap, cfm, cps, crow, (int)BP_OUT);
                /* 输入侧的增量表跟权重分开放：评估时必须把它一起带上，
                 * 否则量到的是"没有快记忆的冷模型"。文件名 <state>.qi。 */
                if (cfold > 0 && argc > 11) {
                    void *qip = NULL;
                    char qn[512];

                    snprintf(qn, sizeof(qn), "%s.qi", argv[11]);
                    /* 符号里存的是指针本身，先取指针值再拷数据（取地址会拷到指针字节）。 */
                    if (cudaMemcpyFromSymbol(&qip, bp_qi, sizeof(void *)) == cudaSuccess &&
                        qip != NULL) {
                        mem_i32 *hb = (mem_i32 *)malloc((size_t)BP_OUT * BP_EMB * sizeof(mem_i32));

                        if (hb != NULL) {
                            cudaMemcpy(hb, qip, (size_t)BP_OUT * BP_EMB * sizeof(mem_i32),
                                       cudaMemcpyDeviceToHost);
                            FILE *qf = fopen(qn, "wb");

                            if (qf != NULL) {
                                fwrite(hb, sizeof(mem_i32),
                                       (size_t)BP_OUT * BP_EMB, qf);
                                fclose(qf);
                                fprintf(stderr, "输入侧增量已落盘 %s\n", qn);
                            }
                            free(hb);
                        }
                    }
                }
            }
            /* 四样旁路：动量、连接账、连接信用、重放节奏。段末写、段初读。 */
            if (mom_write(mp, &sm))
                fprintf(stderr, "旁路：动量已落 mom.bin\n");
            if (conn > 0 && cth > 0 && cc_write(mp))
                fprintf(stderr, "旁路：连接信用已落 conn.bin\n");
            if (conn > 0 && cfold > 0 && ce_ptr != NULL && ce_write(mp, ce_ptr))
                fprintf(stderr, "旁路：连接账已落 connce.bin\n");
            if (nb_write(mp, nbatch))
                fprintf(stderr, "旁路：重放节奏已落 nbat.bin\n");
            /* 每个突触自定的步长 m/√v 分布：全局 lr 之外，每格自己的灵敏度。 */
            {
                unsigned long long al = 0ULL, am = 0ULL, ah = 0ULL;
                void *sa = NULL;

                cudaMemcpyFromSymbol(&al, bp_a_lo, sizeof(al), 0, cudaMemcpyDeviceToHost);
                cudaMemcpyFromSymbol(&am, bp_a_mid, sizeof(am), 0, cudaMemcpyDeviceToHost);
                cudaMemcpyFromSymbol(&ah, bp_a_hi, sizeof(ah), 0, cudaMemcpyDeviceToHost);
                if (cudaGetSymbolAddress(&sa, bp_a_lo) == cudaSuccess && sa) {
                    cudaMemset(sa, 0, sizeof(al));
                    cudaGetSymbolAddress(&sa, bp_a_mid);
                    if (sa)
                        cudaMemset(sa, 0, sizeof(am));
                    cudaGetSymbolAddress(&sa, bp_a_hi);
                    if (sa)
                        cudaMemset(sa, 0, sizeof(ah));
                }
                {
                    double tot = (double)(al + am + ah);

                    printf("SENS lo=%.2f mid=%.2f hi=%.2f n=%llu err=%s\n",
                           tot > 0 ? 100.0 * (double)al / tot : 0.0,
                           tot > 0 ? 100.0 * (double)am / tot : 0.0,
                           tot > 0 ? 100.0 * (double)ah / tot : 0.0, al + am + ah,
                           cudaGetErrorString(cudaGetLastError()));
                    fflush(stdout);
                }
            }
            /* 稀疏写入的实测：一批平均碰多少格、占整张权重表的多少。 */
            {
                unsigned long long tpm =
                    touch_batches > 0 ? touch_sum / (unsigned long long)touch_batches : 0ULL;
                double pct = 100.0 * (double)tpm / (double)BPSZ_TOT;

                printf("稀疏 批均触及 %llu 格 / 全表 %u = %.2f%%，每样本 %.1f 格\n",
                       tpm, (unsigned)BPSZ_TOT, pct,
                       batch > 0 ? (double)tpm / (double)batch : 0.0);
                fflush(stdout);
            }
        }
        return 0;
    }

    /* 突触直读（理论实现）：AESYN 指向 .syn 表；装上就按密度直接叠 logit。
     * 训练和评测都必须装，否则两条路径量到的不是同一个模型。 */
    syn_open_env();
    lag_dev_open();

    if (is_eval) {        /* 有没有输入侧增量表（快记忆）：有就一起带上，量的才是同一个模型。 */
        {
            char qn[512];
            FILE *qf;

            snprintf(qn, sizeof(qn), "%s.qi", mp);
            qf = fopen(qn, "rb");
            if (qf != NULL) {
                void *qip = NULL;

                if (cudaMalloc(&qip, (size_t)BP_OUT * BP_EMB * sizeof(mem_i32)) == cudaSuccess) {
                    mem_i32 *hb = (mem_i32 *)malloc((size_t)BP_OUT * BP_EMB * sizeof(mem_i32));

                    if (hb != NULL &&
                        fread(hb, sizeof(mem_i32), (size_t)BP_OUT * BP_EMB, qf) ==
                            (size_t)BP_OUT * BP_EMB) {
                        cudaMemcpy(qip, hb, (size_t)BP_OUT * BP_EMB * sizeof(mem_i32),
                                   cudaMemcpyHostToDevice);
                        cudaMemcpyToSymbol(bp_qi, &qip, sizeof(void *));
                        fprintf(stderr, "eval: 带上输入侧增量 %s\n", qn);
                    }
                    if (hb != NULL)
                        free(hb);
                }
                fclose(qf);
            }
        }

        /* 留出集必须和训练报的 loss 走同一条前向：训练用 spk 稀疏前向，
         * 这里不设 g_spk 就会退回稠密全通道，两个数不可比。 */
        int espk = argc > 14 ? atoi(argv[14]) : 0;
        long long stride = argc > 8 ? atol(argv[8]) : 8;
        if (stride < 1)
            stride = 8;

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
            /* 留出必须与训练同一条前向：训练点亮 g_spk 条通道，评测也点同样多。
             * 两边偏差一格，读数就不可比。 */
            g_tf_sk = espk;
            fprintf(stderr, "eval: spk=%d 稀疏前向\n", espk);
        }
        long long done = 0;
        long long lsum = 0;
        FILE *cf = fopen(ip, "rb");
        unsigned short buf[AE_CTX_MAX + 1];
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
                if (fseek(cf, (off + (done + k) * stride) * 2, SEEK_SET) != 0 ||
                    fread(buf, 2, BP_CTX + 1, cf) != BP_CTX + 1) {
                    fprintf(stderr, "short read at %lld\n", done + k);
                    return 1;
                }
                memcpy(hctx + (size_t)k * BP_CTX, buf, BP_CTX * 2);
                htgt[k] = buf[BP_CTX];
            }
            if (tf_eval_nats(blob, hctx, htgt, bt, dloss) != 0) {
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
        {
            const char *db = getenv("AELAG_DBG");

            if (db != NULL && db[0] == '1') {
                int h2[3] = {0, 0, 0};
                int *dd = NULL;

                if (cudaMalloc((void **)&dd, 3 * sizeof(int)) == cudaSuccess) {
                    cudaMemset(dd, 0, 3 * sizeof(int));
                    k_getlag<<<1, 1>>>(dd);
                    cudaMemcpy(h2, dd, 3 * sizeof(int), cudaMemcpyDeviceToHost);
                    cudaFree(dd);
                }
                fprintf(stderr,
                        "LAG 末段 |v| 最大 %d（Q20，满量程 %d = BONE）；输入 |cv_c| 最大 %d；梯度 |dvp| 最大 %d\n",
                        h2[0], BONE, h2[1], h2[2]);
            }
        }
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
                    {
                        int gbd;

                        for (gbd = 0; gbd < nblk; gbd++)
                            cudaMemset((unsigned char *)dgr + (size_t)gbd * (bp_dev_gr_bytes() + BP_GR_HDR) + BP_GR_HDR, 0, bp_dev_gr_bytes());
                    }
                    k_run<<<grid, block, shb_run>>>( dctx, dtgt, cnt, dloss, dchk, 0, NULL);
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
                {
                        int gbd;

                        for (gbd = 0; gbd < nblk; gbd++)
                            cudaMemset((unsigned char *)dgr + (size_t)gbd * (bp_dev_gr_bytes() + BP_GR_HDR) + BP_GR_HDR, 0, bp_dev_gr_bytes());
                    }
                k_run<<<grid, block, shb_run>>>( dctx, dtgt, cnt, dloss, dchk, 0, NULL);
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
                k_run<<<grid, block, shb_run>>>( dctx, dtgt, nwin, NULL, NULL, 1, NULL);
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
        /* check 也只有一条实现：走 tf 前向，不再按层数分叉到单层定点核。 */
        {
            /* gpt2 这一档走通用 transformer（12 层 float），替掉单层定点那条。 */
            unsigned char *dmem_tf = NULL;

            if (cudaMalloc((void **)&dmem_tf, bp_dev_tf_bytes()) != cudaSuccess) {
                fprintf(stderr, "tf 容器分配 %zu B 失败：%s\n",
                        (size_t)bp_dev_tf_bytes(),
                        cudaGetErrorString(cudaGetLastError()));
                return 1;
            }
            if (tf_check_run(dmem_tf, blob, hctx, htgt, nwin, dloss) != 0)
                return 1;
        }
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
    {
        const char *db = getenv("AELAG_DBG");

        if (db != NULL && db[0] == '1') {
            int h3[3] = {0, 0, 0};
            int *dd = NULL;

            if (cudaMalloc((void **)&dd, 3 * sizeof(int)) == cudaSuccess) {
                cudaMemset(dd, 0, 3 * sizeof(int));
                k_getlag<<<1, 1>>>(dd);
                cudaMemcpy(h3, dd, 3 * sizeof(int), cudaMemcpyDeviceToHost);
                cudaFree(dd);
            }
            fprintf(stderr,
                    "LAG 训练探针 |v| %d 输入 |cv_c| %d 梯度 |dvp| %d（Q20）\n",
                    h3[0], h3[1], h3[2]);
        }
    }
    return 0;
}























