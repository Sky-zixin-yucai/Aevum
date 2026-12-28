/*
 * 设备侧的落点。
 *
 * 这里只声明"东西放在哪儿"，没有一行公式：bp.c 里 pp_put/pp_run/pp_grad/
 * pp_back 用的那些名字，主机上是 threadprivate 数组，设备上绑到显存里的
 * 每块一份，名字不变、代码不变。
 *
 *   权重：只读，启动时从 .act 拷一次，全卡共用一份 g_net。
 *   每样本状态：一块一份，g_st[blockIdx.x]。
 *   每块记账：一块一份，g_gr[blockIdx.x]，块尾并到总账。
 *
 * 这份头只在 nvcc（bp.c 的 BP_DEVICE 分支）里真编译。编辑器走普通 C/C++
 * 模式，不认识 __device__ / blockIdx，所以下面先给一套空替身，再放正身：
 * 两边看到的是同一份声明，编辑器不再满屏红线，编译也不受影响。
 */
#ifndef BP_DEV_H
#define BP_DEV_H

/*
 * 自含：BP_CTX/BP_EMB/BP_HID/BP_OUT/BP_IN 与 BP_LAGD/BP_LAGN 在 lang.h，
 * mem_fx/mem_i64 在 base_types.h。不补这两行，只解析这份头的地方
 *（编辑器、按 TU 索引进来的读者）看不到这些名字，整段声明都会报未定义。
 */
#include "base_types.h"
#include "lang.h"
#ifndef BP_MEM_M32_DEFINED
#define BP_MEM_M32_DEFINED
typedef mem_i32 mem_m32;   /* 成熟度：int32 存，可以超过 160 */
#ifndef BP_OPT_DEFINED
#define BP_OPT_DEFINED
/* Adam 两份矩的存储类型：double。float 只有 24 位有效位，
 * m/v 的 EMA 每步都被截一次，步长历史失真。 */
typedef double bp_opt;
#endif
#endif

/* 宿主/编辑器：没有 nvcc 就没有 __device__ 和块下标，这里退化一套。
 * 条件只看"是不是 nvcc"——以前把 AE_CUDA_IDE 也排除在外，编辑器定义了
 * 这个开关就两头都落空。若 cuda_ide.h 已经把这一层铺好（AE_CUDA_IDE_H
 * 已定义），就不再重复定义，免得两份 blockIdx 打架。 */
#if !defined(__CUDACC__)
/* 宿主编译器没有 __forceinline__（MSVC 是单下划线 __forceinline，gcc 是
 * inline + always_inline 属性）。不补这一条，`static __forceinline__ int f(void)`
 * 里的 __forceinline__ 会被当成隐式 int，报"缺少类型说明符 - 假定为 int"。 */
#ifndef __forceinline__
#if defined(_MSC_VER)
#define __forceinline__ __forceinline
#else
#define __forceinline__ inline __attribute__((always_inline))
#endif
#endif
#ifndef AE_CUDA_IDE_H
#define __device__
#define __syncthreads() ((void)0)
struct bp_ide_idx { unsigned x; };
static const struct bp_ide_idx blockIdx = { 0u };
#endif
#endif

/* 声明段不再按编译器分岔：nvcc、宿主 gcc、编辑器看到的是同一份声明。
 * 以前它只认 __CUDACC__ 与 __INTELLISENSE__，而 .vscode 的 GPU 档给的是
 * AE_CUDA_IDE=1 + g++，两个都不成立，整段被跳过，编辑器里 bpe/pbpx 全红。
 * 宿主编译时 __device__ 已在上面退化成空，xtern 声明照样合法。 */

struct bp_dev_net {
    mem_fx *e;
    mem_fx *w1;
    mem_fx *w2;
    mem_fx *cfw;
    mem_fx *cvk;
    mem_fx *cn;
    mem_fx *cs;
    mem_fx *wp;
    mem_fx *b1;
    mem_fx *b2;
    mem_fx *pos;
    /* LAG 段（卷积→三值的 V→K→Q）：3×16×LAGN + 2×16×16 一个连续块。 */
    mem_fx *lag;
    /* 成熟度：每个权重一个字节，和主机那三张表一一对应。 */
    mem_m32 *me;
    mem_m32 *m1;
    mem_m32 *m2;
    /* Adam 的两份矩。主机从 .act 起步时是零，这里也从零起步。 */
    bp_opt *ame;
    bp_opt *ave;
    bp_opt *am1;
    bp_opt *av1;
    bp_opt *am2;
    bp_opt *av2;
    bp_opt *am6;
    bp_opt *av6;
    bp_opt *cfmw;
    bp_opt *cfvw;
    bp_opt *cvms;
    bp_opt *cvvs;
    bp_opt *cvmn;
    bp_opt *cvvn;
    bp_opt *cvmk;
    bp_opt *cvvk;
    /* LAG 的 V 段（16×LAGN）自己的两份矩：它以前没有结算口，账烂在块里。 */
    bp_opt *aml;
    bp_opt *avl;
    int cf_off;
};

/*
 * 每块状态与每块账：字段全是指针，长度按运行时形状开。
 *
 * 原来这里是静态数组（pxw[BP_CTX * BP_EMB] 之类），尺寸必须是编译期常量，
 * 形状就钉死在编译档上了。改成指针之后，一块状态要多大由 bp_dev_st_bytes()
 * 按 ae_shape_rt 里的数算，权重换形状它跟着换。
 *
 * 对齐口径固定 16 字节：host 侧算出来的指针值和 device 侧解引用的是同一份
 * 布局，不依赖编译器的结构体打包规则。两边调同一个 bind，不会各算一套。
 */
struct bp_dev_st {
    mem_fx *pxw;           /* BP_CTX * BP_EMB */
    mem_fx *px;            /* BP_IN */
    mem_fx *h;             /* BP_HID */
    mem_fx *z;             /* BP_HID */
    mem_fx *l;             /* BP_OUT */
    mem_fx *dlog;          /* BP_OUT，输出层梯度，pp_grad 写、pp_back 读 */
    mem_fx *dh;            /* BP_HID */
    mem_fx *dax;           /* BP_CTX * BP_EMB */
    mem_fx *zp;            /* BP_EMB */
    unsigned short *ctx;   /* BP_CTX */
    mem_fx *cf_n;          /* BP_IN */
    mem_fx *cf_d;          /* BP_IN */
    mem_fx *cv_n;          /* BP_HID * BPCV_N */
    mem_fx *cv_c;          /* BP_HID * BPCV_N */
    mem_fx *cs_n;          /* BP_HID */
    mem_fx *a1n;           /* BP_L1 */
    mem_fx *a1;            /* BP_L1 */
    mem_fx *da1;           /* BP_L1 */
    mem_fx *dz;            /* BP_EMB，pp_back 的中间量 */
    mem_fx *din;           /* BP_IN */
    mem_fx *de;            /* BP_IN */
    mem_i64 *sat1;         /* BP_L1，第一层饱和导数 */
    mem_i64 *satv;         /* BP_HID * BPCV_N */
    mem_fx *lagp;          /* BP_LAGD，饱和前的值 */
    mem_fx *lagv;          /* BP_LAGD，末段 V */
    double *sp;            /* BP_OUT，softmax 概率表 */
    int lmx;               /* 输出层最大分（整数比大小，与顺序无关） */
};

struct bp_dev_gr {
    mem_i64 *ge;           /* BP_OUT * BP_EMB */
    mem_i64 *g1;           /* BP_HID * BP_IN */
    mem_i64 *g2w;          /* BP_HID * BP_L2W */
    mem_i64 *gs;           /* BP_HID * BP_EMB */
    mem_i64 *ga1;          /* BP_HID */
    mem_i64 *ga2;          /* BP_OUT */
    mem_i64 *gpos;         /* BP_CTX * BP_EMB */
    mem_i64 *gcf;          /* BP_HID * BP_IN */
    mem_i64 *gck;          /* BP_HID * BPCV_N * BPCV_W * BP_EMB */
    mem_i64 *gcn;          /* BP_HID * BPCV_N */
    mem_i64 *gcs;          /* BP_HID */
    mem_i64 *glag;         /* BP_LAGD * BP_LAGN */
};

/* 连续显存里的一格长度，一律补到 16 字节边界。 */
#define AE_B16(n) (((size_t)(n) + 15u) & ~(size_t)15u)

/* 一块状态要多少字节：按运行时形状算。 */
__host__ __device__ static inline size_t bp_dev_st_bytes(void)
{
    return AE_B16((size_t)BP_CTX * BP_EMB * sizeof(mem_fx))
         + AE_B16((size_t)BP_IN * sizeof(mem_fx))
         + AE_B16((size_t)BP_HID * sizeof(mem_fx))
         + AE_B16((size_t)BP_HID * sizeof(mem_fx))
         + AE_B16((size_t)BP_OUT * sizeof(mem_fx))
         + AE_B16((size_t)BP_OUT * sizeof(mem_fx))
         + AE_B16((size_t)BP_HID * sizeof(mem_fx))
         + AE_B16((size_t)BP_CTX * BP_EMB * sizeof(mem_fx))
         + AE_B16((size_t)BP_EMB * sizeof(mem_fx))
         + AE_B16((size_t)BP_CTX * sizeof(unsigned short))
         + AE_B16((size_t)BP_IN * sizeof(mem_fx))
         + AE_B16((size_t)BP_IN * sizeof(mem_fx))
         + AE_B16((size_t)BP_HID * BPCV_N * sizeof(mem_fx))
         + AE_B16((size_t)BP_HID * BPCV_N * sizeof(mem_fx))
         + AE_B16((size_t)BP_HID * sizeof(mem_fx))
         + AE_B16((size_t)BP_L1 * sizeof(mem_fx))
         + AE_B16((size_t)BP_L1 * sizeof(mem_fx))
         + AE_B16((size_t)BP_L1 * sizeof(mem_fx))
         + AE_B16((size_t)BP_EMB * sizeof(mem_fx))
         + AE_B16((size_t)BP_IN * sizeof(mem_fx))
         + AE_B16((size_t)BP_IN * sizeof(mem_fx))
         + AE_B16((size_t)BP_L1 * sizeof(mem_i64))
         + AE_B16((size_t)BP_HID * BPCV_N * sizeof(mem_i64))
         + AE_B16((size_t)BP_LAGD * sizeof(mem_fx))
         + AE_B16((size_t)BP_LAGD * sizeof(mem_fx))
         + AE_B16((size_t)BP_OUT * sizeof(double));
}

/* 把 base 起的一块字节按字段切开，填进指针。 */
__host__ __device__ static inline void bp_dev_st_bind(struct bp_dev_st *s, unsigned char *base)
{
    size_t o = 0;
    s->pxw  = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_CTX * BP_EMB * sizeof(mem_fx));
    s->px   = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_IN * sizeof(mem_fx));
    s->h    = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_HID * sizeof(mem_fx));
    s->z    = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_HID * sizeof(mem_fx));
    s->l    = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_OUT * sizeof(mem_fx));
    s->dlog = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_OUT * sizeof(mem_fx));
    s->dh   = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_HID * sizeof(mem_fx));
    s->dax  = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_CTX * BP_EMB * sizeof(mem_fx));
    s->zp   = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_EMB * sizeof(mem_fx));
    s->ctx  = (unsigned short *)(void *)(base + o); o += AE_B16((size_t)BP_CTX * sizeof(unsigned short));
    s->cf_n = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_IN * sizeof(mem_fx));
    s->cf_d = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_IN * sizeof(mem_fx));
    s->cv_n = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_HID * BPCV_N * sizeof(mem_fx));
    s->cv_c = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_HID * BPCV_N * sizeof(mem_fx));
    s->cs_n = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_HID * sizeof(mem_fx));
    s->a1n  = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_L1 * sizeof(mem_fx));
    s->a1   = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_L1 * sizeof(mem_fx));
    s->da1  = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_L1 * sizeof(mem_fx));
    s->dz   = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_EMB * sizeof(mem_fx));
    s->din  = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_IN * sizeof(mem_fx));
    s->de   = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_IN * sizeof(mem_fx));
    s->sat1 = (mem_i64 *)(void *)(base + o); o += AE_B16((size_t)BP_L1 * sizeof(mem_i64));
    s->satv = (mem_i64 *)(void *)(base + o); o += AE_B16((size_t)BP_HID * BPCV_N * sizeof(mem_i64));
    s->lagp = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_LAGD * sizeof(mem_fx));
    s->lagv = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_LAGD * sizeof(mem_fx));
    s->sp   = (double *)(void *)(base + o); o += AE_B16((size_t)BP_OUT * sizeof(double));
    s->lmx  = 0;
}

/* 一本账要多少字节。 */
__host__ __device__ static inline size_t bp_dev_gr_bytes(void)
{
    return AE_B16((size_t)BP_OUT * BP_EMB * sizeof(mem_i64))
         + AE_B16((size_t)BP_HID * BP_IN * sizeof(mem_i64))
         + AE_B16((size_t)BP_HID * BP_L2W * sizeof(mem_i64))
         + AE_B16((size_t)BP_HID * BP_EMB * sizeof(mem_i64))
         + AE_B16((size_t)BP_HID * sizeof(mem_i64))
         + AE_B16((size_t)BP_OUT * sizeof(mem_i64))
         + AE_B16((size_t)BP_CTX * BP_EMB * sizeof(mem_i64))
         + AE_B16((size_t)BP_HID * BP_IN * sizeof(mem_i64))
         + AE_B16((size_t)BP_HID * BPCV_N * BPCV_W * BP_EMB * sizeof(mem_i64))
         + AE_B16((size_t)BP_HID * BPCV_N * sizeof(mem_i64))
         + AE_B16((size_t)BP_HID * sizeof(mem_i64))
         + AE_B16((size_t)BP_LAGD * BP_LAGN * sizeof(mem_i64));
}

__host__ __device__ static inline void bp_dev_gr_bind(struct bp_dev_gr *s, unsigned char *base)
{
    size_t o = 0;
    s->ge   = (mem_i64 *)(void *)(base + o); o += AE_B16((size_t)BP_OUT * BP_EMB * sizeof(mem_i64));
    s->g1   = (mem_i64 *)(void *)(base + o); o += AE_B16((size_t)BP_HID * BP_IN * sizeof(mem_i64));
    s->g2w  = (mem_i64 *)(void *)(base + o); o += AE_B16((size_t)BP_HID * BP_L2W * sizeof(mem_i64));
    s->gs   = (mem_i64 *)(void *)(base + o); o += AE_B16((size_t)BP_HID * BP_EMB * sizeof(mem_i64));
    s->ga1  = (mem_i64 *)(void *)(base + o); o += AE_B16((size_t)BP_HID * sizeof(mem_i64));
    s->ga2  = (mem_i64 *)(void *)(base + o); o += AE_B16((size_t)BP_OUT * sizeof(mem_i64));
    s->gpos = (mem_i64 *)(void *)(base + o); o += AE_B16((size_t)BP_CTX * BP_EMB * sizeof(mem_i64));
    s->gcf  = (mem_i64 *)(void *)(base + o); o += AE_B16((size_t)BP_HID * BP_IN * sizeof(mem_i64));
    s->gck  = (mem_i64 *)(void *)(base + o); o += AE_B16((size_t)BP_HID * BPCV_N * BPCV_W * BP_EMB * sizeof(mem_i64));
    s->gcn  = (mem_i64 *)(void *)(base + o); o += AE_B16((size_t)BP_HID * BPCV_N * sizeof(mem_i64));
    s->gcs  = (mem_i64 *)(void *)(base + o); o += AE_B16((size_t)BP_HID * sizeof(mem_i64));
    s->glag = (mem_i64 *)(void *)(base + o); o += AE_B16((size_t)BP_LAGD * BP_LAGN * sizeof(mem_i64));
}

/*
 * 通用 transformer 层容器：device 侧按表切张量。
 *
 * 这里没有任何模型的层内排布。gpt2 的 c_attn 怎么把 QKV 拼成一张 3D×D 的表、
 * c_proj 是 Conv1D 要转置——这些在加载器 bp_take_w 那一侧就消化掉了，
 * device 拿到的永远是分好的块：
 *
 *   一层 = ln1(w,b) | wqkv(3D×D) bqkv(3D) bo(D) | wo(D×D) | ln2(w,b) |
 *          wf1(D×FF) bf1(FF) | wf2(FF×D) bf2(D)
 *
 * 层数、宽度、头数、前馈宽全从表来，所以一份二进制覆盖 std / tiny / gpt2，
 * 表里加一个位置就多一个形状，这段代码不用动。
 *
 * 12M 那套单层加卷积子核不属于这个层族，仍走上面的 bp_dev_net，互不干扰。
 */
struct bp_dev_tf_lay {
    mem_fx *ln1w, *ln1b;
    mem_fx *wqkv, *bqkv, *bo;   /* QKV 合并投影与它的偏置、输出偏置 */
    mem_fx *wo;                 /* 注意力输出投影 */
    mem_fx *ln2w, *ln2b;
    mem_fx *wf1, *bf1;          /* 前馈上 */
    mem_fx *wf2, *bf2;          /* 前馈下 */
};

struct bp_dev_tf {
    mem_fx *wte;      /* BP_OUT × BP_EMB，词嵌入 */
    mem_fx *wpe;      /* BP_CTX × BP_EMB，位置表 */
    mem_fx *lay;      /* BP_LAYER 层，每层 bp_dev_tf_lflt() 个 float */
    mem_i64 *glay;    /* 与 lay 同长同序，梯度账 */
    mem_m32 *mlay;    /* 与 lay 同长，一格一字节成熟度 */
    mem_fx *lnfw, *lnfb;   /* 末层 LN */
    mem_i64 *glnf;         /* 2 * BP_EMB，末层 LN 的梯度 */
    int L;
};

/* 一层多少个 float。 */__host__ __device__ static inline size_t bp_dev_tf_lflt(void)
{
    size_t D = (size_t)BP_EMB, FF = (size_t)BP_FF;

    return D * 2 + D * 3 * D + D * 3 + D + D * D + D * 2
         + D * FF + FF + FF * D + D;
}

/* 把一层的起点按上面那串次序切开。层内按元素偏移，不需要额外对齐。 */
__host__ __device__ static inline void bp_dev_tf_lbind(struct bp_dev_tf_lay *p, mem_fx *base)
{
    size_t D = (size_t)BP_EMB, FF = (size_t)BP_FF;
    mem_fx *q = base;

    p->ln1w = q; q += D;
    p->ln1b = q; q += D;
    p->wqkv = q; q += D * 3 * D;
    p->bqkv = q; q += D * 3;
    p->bo   = q; q += D;
    p->wo   = q; q += D * D;
    p->ln2w = q; q += D;
    p->ln2b = q; q += D;
    p->wf1  = q; q += D * FF;
    p->bf1  = q; q += FF;
    p->wf2  = q; q += FF * D;
    p->bf2  = q; q += D;
}

__host__ __device__ static inline size_t bp_dev_tf_bytes(void)
{
    size_t lf = bp_dev_tf_lflt();

    return AE_B16((size_t)BP_OUT * BP_EMB * sizeof(mem_fx))
         + AE_B16((size_t)BP_CTX * BP_EMB * sizeof(mem_fx))
         + AE_B16((size_t)BP_LAYER * lf * sizeof(mem_fx))
         + AE_B16((size_t)BP_LAYER * lf * sizeof(mem_i64))
         + AE_B16((size_t)BP_LAYER * lf)
         + AE_B16((size_t)BP_EMB * 2 * sizeof(mem_fx))
         + AE_B16((size_t)BP_EMB * 2 * sizeof(mem_i64));
}

__host__ __device__ static inline void bp_dev_tf_bind(struct bp_dev_tf *s, unsigned char *base)
{
    size_t o = 0, lf = bp_dev_tf_lflt();

    s->wte  = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_OUT * BP_EMB * sizeof(mem_fx));
    s->wpe  = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_CTX * BP_EMB * sizeof(mem_fx));
    s->lay  = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_LAYER * lf * sizeof(mem_fx));
    s->glay = (mem_i64 *)(void *)(base + o); o += AE_B16((size_t)BP_LAYER * lf * sizeof(mem_i64));
    s->mlay = (mem_m32 *)(void *)(base + o); o += AE_B16((size_t)BP_LAYER * lf);
    s->lnfw = (mem_fx *)(void *)(base + o); o += AE_B16((size_t)BP_EMB * 2 * sizeof(mem_fx));
    s->lnfb = s->lnfw + (size_t)BP_EMB;
    s->glnf = (mem_i64 *)(void *)(base + o);
    s->L    = (int)BP_LAYER;
}

/*
 * 单 TU 编译时 nvcc 会把 extern __device__ 当成本 TU 的 static 定义
 * （警告 20044），这正是我们要的语义，就地关掉，免得刷屏。
 */
#if defined(__CUDACC__)
#pragma nv_diag_suppress 20044
#endif
extern __device__ struct bp_dev_net g_net;
extern __device__ struct bp_dev_st *g_st;
extern __device__ struct bp_dev_gr *g_gr;
/* 各块的账并起来的那一本，结算时全卡只读它。 */
extern __device__ struct bp_dev_gr *g_led;
/*
 * 批前向的每窗状态：一块 BP_TILE 窗，权重驻留复用。
 * 布局 g_bst[blockIdx.x * BP_TILE + t]，与 g_st 同构，逐窗回拷即可交给 pp_back。
 */
#ifndef BP_TILE
#define BP_TILE 8
#endif
extern __device__ struct bp_dev_st *g_bst;

/* 状态槽号：许诺层把槽按「驻留块数」收窄时（g_slot_res>0），超出驻留的块
 * 排进后面的波、复用前一波的槽，显存只按同时能算的块数给。
 * g_slot_res=0（默认）时就是自己的块号，与从前逐位一致。
 * 定义放在本头里（static，翻译单元内一份）：train.cu 把 lang.c 整份包进来，
 * 设备代码因此只有一个翻译单元，host 侧 cudaMemcpyToSymbol 打的就是这一份。 */
static __device__ int g_slot_res = 0;
static __device__ __forceinline__ int bp_slot(void)
{
    return g_slot_res > 0
               ? (int)((unsigned int)blockIdx.x % (unsigned int)g_slot_res)
               : (int)blockIdx.x;
}
/*
 * 激活稀疏度：0 稠密；>0 每窗只保留 |h| 最大的 g_spk 个通道汇回嵌入。
 * 前向一稀疏，梯度自然只在同几行非零，反传才谈得上「真而少算」。
 */
#define BP_SK 32
extern __device__ int g_spk;
/* 每窗一张活跃通道表，占 [blockIdx*BP_TILE+t]*BP_SK .. +g_spk，反向只走这几行。 */
extern __device__ unsigned short *g_spi;
/*
 * 稀疏账本：整批里某块碰过哪些行，位图留给合并那一步，只搬这些行。
 * g_spub：按通道的并集，每块 BP_HID/32+1 个字。
 * g_spgb：输出层权重的并集，每块 BP_OUT/32+1 个字。
 * 每批清一次，批内跨轮累积。
 */
extern __device__ int *g_spub;
extern __device__ int *g_spgb;
/* 由位图展开的紧凑表：每块一串通道号，g_spn 记个数。 */
extern __device__ unsigned short *g_spul;
extern __device__ int *g_spn;
#if defined(__CUDACC__)
#pragma nv_diag_default 20044
#endif

#define bpe (g_net.e)
#define bpw1 (g_net.w1)
#define bpw2 (g_net.w2)
#define bpcfw (g_net.cfw)
#define bpcvk (g_net.cvk)
#define bpcn (g_net.cn)
#define bpcs (g_net.cs)
#define bpwp (g_net.wp)
#define bpb1 (g_net.b1)
#define bpb2 (g_net.b2)
#define bppos (g_net.pos)
#define bplagw (g_net.lag)
#define bp_cf_off (g_net.cf_off)

#define pbpxw (g_st[blockIdx.x].pxw)
#define pbpx (g_st[blockIdx.x].px)
#define pbph (g_st[blockIdx.x].h)
#define pbpz (g_st[blockIdx.x].z)
#define pbpl (g_st[blockIdx.x].l)
#define pbpdl (g_st[blockIdx.x].dlog)
#define pbpdh (g_st[blockIdx.x].dh)
#define pbpdax (g_st[blockIdx.x].dax)
#define pbpzp (g_st[blockIdx.x].zp)
#define pbpctx (g_st[blockIdx.x].ctx)
#define pbpcfn (g_st[blockIdx.x].cf_n)
#define pbpcfd (g_st[blockIdx.x].cf_d)
#define pbcvn (g_st[blockIdx.x].cv_n)
#define pbcvc (g_st[blockIdx.x].cv_c)
#define pbpcsn (g_st[blockIdx.x].cs_n)
#define pba1n (g_st[blockIdx.x].a1n)
#define pba1 (g_st[blockIdx.x].a1)
#define pbda1 (g_st[blockIdx.x].da1)
#define pbpdz (g_st[blockIdx.x].dz)
#define pbpdin (g_st[blockIdx.x].din)
#define pbpde (g_st[blockIdx.x].de)
#define pbpsat1 (g_st[blockIdx.x].sat1)
#define pbpsatv (g_st[blockIdx.x].satv)

/*
 * 账的两种放法：
 *   缺省：每块一本 g_gr[blockIdx.x]，块内直接 +=，批末由 k_led 并成一本。
 *   BP_SHARE_LED：一本总账 g_led，所有块原子加进去，显存里只留一份 131.8 MB。
 * 后者省的是 nblk 份复制（24 块 3.16 GB），换来的是同格多块碰到的累加顺序
 * 由硬件定，不再按块序固定。
 */
#ifdef BP_SHARE_LED
#define pbpge (g_led->ge)
#define pbpg1 (g_led->g1)
#define pbpg2w (g_led->g2w)
#define pbpgs (g_led->gs)
#define pbpga1 (g_led->ga1)
#define pbpga2 (g_led->ga2)
#define pbpgpos (g_led->gpos)
#define pbcgcf (g_led->gcf)
#define pbcgck (g_led->gck)
#define pbcgcn (g_led->gcn)
#define pbcgcs (g_led->gcs)
#define pbcglag (g_led->glag)
#else
#define pbpge (g_gr[blockIdx.x].ge)
#define pbpg1 (g_gr[blockIdx.x].g1)
#define pbpg2w (g_gr[blockIdx.x].g2w)
#define pbpgs (g_gr[blockIdx.x].gs)
#define pbpga1 (g_gr[blockIdx.x].ga1)
#define pbpga2 (g_gr[blockIdx.x].ga2)
#define pbpgpos (g_gr[blockIdx.x].gpos)
#define pbcgcf (g_gr[blockIdx.x].gcf)
#define pbcgck (g_gr[blockIdx.x].gck)
#define pbcgcn (g_gr[blockIdx.x].gcn)
#define pbcgcs (g_gr[blockIdx.x].gcs)
#define pbcglag (g_gr[blockIdx.x].glag)
#endif

#endif  /* BP_DEV_H */
