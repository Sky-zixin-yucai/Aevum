#ifndef AEVUM_COMMON_SHAPE_H
#define AEVUM_COMMON_SHAPE_H

#include "base_types.h"   /* mem_u32：GPU 侧那张可写的形状表要用 */

/*
 * 形状的唯一来源。
 *
 * 以前这里不是一处。lang_att.h 有 ATT_DIM/ATT_CTX，lang.h 有 BP_HID/
 * BP_VOCAB/BP_LAYER/BP_HEAD，build.ps1 又用 -D 传一遍。三处的默认值
 * 没有一个是 gpt2：默认是 64 宽 / 256 隐层 / 9 层 / 1 头 / 16384 词表。
 *
 * 于是形状不靠"写"决定，靠"这一次编译有没有记得传 -D"决定。漏传不会
 * 报错，编出来照样能跑，只是它悄悄退回了老形状：加载 gpt2 权重时被
 * bp_set 判形状不符；更坏的是那一步要是没判住，就按 128 宽去切
 * 768 宽的字节目，静默读进一份错的权重，然后在语料上算出 10.2 的 nats。
 *
 * 所以改成：形状不许用 -D 传数值，只能报档名。
 *   -DAEVUM_SHAPE_GPT2   gpt2-small，能直接吃官方权重
 *   -DAEVUM_SHAPE_STD    256 宽那套，自己从零训的
 *   -DAEVUM_SHAPE_TINY   128 宽 / 3328 隐层那个 12M 小车
 *
 * 不报档名就编译失败。要改形状，改这一个文件、升版本号，别处不碰。
 * 版本号同时写进 .state 头（BPOH_ver 与各形状字段），落盘的件自己说清
 * 自己是哪一档，跨进程也不用猜。
 */

#if defined(ATT_DIM) || defined(ATT_CTX) || defined(BP_HID) || \
    defined(BP_VOCAB) || defined(BP_LAYER) || defined(BP_HEAD) || defined(BP_FF)
#error "形状不许用 -D 传数值，只能报档名：-DAEVUM_SHAPE_GPT2 / -DAEVUM_SHAPE_STD / -DAEVUM_SHAPE_TINY（见 shape.h）"
#endif

#if defined(AEVUM_SHAPE_GPT2)

/*
 * gpt2-small 原样。判据是可测的：按这一档导出的权重段 sha 必须等于
 * 官方 model.safetensors 里对应的那几张表。
 * wpe 只有 64 行，扩位置编码属于改形状，改这里并升版本号。
 */
#define AEVUM_SHAPE_VER   3u
#define AEVUM_SHAPE_NAME  "gpt2"
#define ATT_DIM           768
#define ATT_CTX           64
#define BP_HID            1024
#define BP_VOCAB          50257
#define BP_LAYER          12
#define BP_HEAD           12
#define BP_FF             (4 * ATT_DIM)

#elif defined(AEVUM_SHAPE_STD)

/* 自己从零训的那套：256 宽、9 层、单头整宽、前馈 4 倍。 */
#define AEVUM_SHAPE_VER   2u
#define AEVUM_SHAPE_NAME  "std256"
#define ATT_DIM           256
#define ATT_CTX           64
#define BP_HID            1024
#define BP_VOCAB          50257
#define BP_LAYER          9
#define BP_HEAD           1
#define BP_FF             (4 * ATT_DIM)

#elif defined(AEVUM_SHAPE_TINY)

/*
 * 12M 小车：128 宽、3328 隐层、9 层（3 单元 x 3 子网）、卷积子核那套。
 * train12m 与 driver 的行为网走这一档。它和 gpt2 不是同一个形状，
 * 也不能互读 .state——这点别指望，两档就是两档。
 */
#define AEVUM_SHAPE_VER   1u
#define AEVUM_SHAPE_NAME  "tiny12m"
#define ATT_DIM           128
#define ATT_CTX           64
#define BP_HID            3328
#define BP_VOCAB          50257
#define BP_LAYER          9
#define BP_HEAD           1
#define BP_FF             (4 * ATT_DIM)

#elif defined(AEVUM_SHAPE_LEGACY)

/*
 * 老核与桥沿用的那一档：64 宽、256 隐层、9 层、单头，词表 50257。
 * 这是 shape.h 出现之前的"默认值"——以前靠 -DBP_VOCAB=50257 在命令行
 * 补上词表，其余全吃默认。现在把那个组合也收成有名字的一档，
 * 免得 board/driver 的形状随默认值改动而悄悄换掉。
 */
#define AEVUM_SHAPE_VER   4u
#define AEVUM_SHAPE_NAME  "legacy"
#define ATT_DIM           64
#define ATT_CTX           64
#define BP_HID            256
#define BP_VOCAB          50257
#define BP_LAYER          9
#define BP_HEAD           1
#define BP_FF             (4 * ATT_DIM)

#elif defined(AEVUM_SHAPE_SELFTEST)

/*
 * 只给落盘容器自检用：8 宽 / 2 层 / 16 词表 / 4 窗口。
 * 这么小是为了让 27 项自检在几百毫秒内跑完，不是给人用的模型。
 * 隐层沿用老的 256——自检不碰老路径，改它只会让基准变。
 */
#define AEVUM_SHAPE_VER   0u
#define AEVUM_SHAPE_NAME  "selftest"
#define ATT_DIM           8
#define ATT_CTX           4
#define BP_HID            256
#define BP_VOCAB          16
#define BP_LAYER          2
#define BP_HEAD           1
#define BP_FF             (4 * ATT_DIM)

#else

#error "必须选一个形状档：-DAEVUM_SHAPE_GPT2 / -DAEVUM_SHAPE_STD / -DAEVUM_SHAPE_TINY（见 shape.h）"

#endif

/*
 * 两条路，各管各的。这是同一件事的两半，不是一件事的两种做法。
 *
 *   主机侧（driver / langd / selftest / 内核）：上面档名定下的就是最终形状，
 *   编译期常量。核里的器官数组、栈上临时量都按常量开。这里必须固定——它防的
 *   是"漏传档名就静默退回老形状、然后按错的宽度切权重"那种漂移。
 *
 *   GPU 侧（train.cu 的 BP_DEVICE 分支）：档名只决定"缺省值"，真形状从
 *   .state 头里读。七个宏在这里改指向一张可写的表，权重段、每块状态、显存
 *   预算全按表里的数算。这样换任何形状的权重都不重编——它要的是"通用"。
 *
 * 同一份源码编两次，两条路各有各的常量与变量，互不干扰。
 */
/*
 * 两张计数表和读窗缓冲的上限。
 *
 * 它们不进权重段：连接信用、习惯化计数按词表行开，读一窗的缓冲按窗口开。
 * 五档里词表最大 50257、窗口最大 64，所以按这两个数开就够——换权重形状
 * 不需要它们跟着变，它们跟的是"词表多大"和"窗多长"这两个上限。
 */
#define AE_VOCAB_MAX 50257u
#define AE_CTX_MAX   64u

/* 表里的位次：设备侧与主机侧共用一个口径，所以放在 #ifdef 外面。 */
#define AE_SR_DIM   0
#define AE_SR_CTX   1
#define AE_SR_HID   2
#define AE_SR_VOCAB 3
#define AE_SR_LAYER 4
#define AE_SR_HEAD  5
#define AE_SR_FF    6
#define AE_SR_CVN   7
#define AE_SR_CVW   8
#define AE_SR_L1    9
#define AE_SR_L1W   10
#define AE_SR_L2W   11
#define AE_SR_N     12

#ifdef BP_DEVICE

/* 先把档值固化成常量：下面一 #undef 就再也读不到那些宏了。 */
enum {
    AE_DEF_DIM   = ATT_DIM,
    AE_DEF_CTX   = ATT_CTX,
    AE_DEF_HID   = BP_HID,
    AE_DEF_VOCAB = BP_VOCAB,
    AE_DEF_LAYER = BP_LAYER,
    AE_DEF_HEAD  = BP_HEAD,
    AE_DEF_FF    = BP_FF,
    /*
     * 这五个不在档表里，原本是 lang.h 顶上的 #ifndef 兜底
     * （BPCV_N 6 / BPCV_W 1 / BP_L1 4096 / BP_L1W 16 / BP_L2W 16）。
     * 它们同样是形状——12M 卷积与拼接层的宽度。收进表之后，GPU 侧
     * 再没有一处编译期尺寸，换档只改这张表。
     */
    AE_DEF_CVN   = 6,
    AE_DEF_CVW   = 1,
    AE_DEF_L1    = 4096,
    AE_DEF_L1W   = 16,
    AE_DEF_L2W   = 16
};

#undef  ATT_DIM
#undef  ATT_CTX
#undef  BP_HID
#undef  BP_VOCAB
#undef  BP_LAYER
#undef  BP_HEAD
#undef  BP_FF

/*
 * 两本表，同一组数：
 *   ae_shape_d  放常量内存，device 侧每个循环边界都读它；
 *   ae_shape_h  主机侧一份普通全局，host 侧（算显存预算、打印）读它。
 *
 * 分两本是因为 __constant__ 变量 host 不能直接读，而 BP_* 两边都要用。
 * __CUDA_ARCH__ 只在 device 编译阶段定义，用它选表，两边各读各的。
 * 两个入口（init / set）把两本同步写一遍，设备侧读到的一定是最新的。
 */
/* 单 TU 下 nvcc 把 __constant__ 直接当定义（和 lang_dev.h 里 g_st 那套同一回事），
 * 所以这里写定义、不再另留一份 extern + 定义，否则报"重定义"。 */
__constant__ mem_u32 ae_shape_d[AE_SR_N];
extern mem_u32 ae_shape_h[AE_SR_N];

#ifdef __CUDA_ARCH__
#define AE_SHAPE_AT(i) (ae_shape_d[i])
#else
#define AE_SHAPE_AT(i) (ae_shape_h[i])
#endif

#define ATT_DIM    (AE_SHAPE_AT(AE_SR_DIM))
#define ATT_CTX    (AE_SHAPE_AT(AE_SR_CTX))
#define BP_HID     (AE_SHAPE_AT(AE_SR_HID))
#define BP_VOCAB   (AE_SHAPE_AT(AE_SR_VOCAB))
#define BP_LAYER   (AE_SHAPE_AT(AE_SR_LAYER))
#define BP_HEAD    (AE_SHAPE_AT(AE_SR_HEAD))
#define BP_FF      (AE_SHAPE_AT(AE_SR_FF))
#define BPCV_N     (AE_SHAPE_AT(AE_SR_CVN))
#define BPCV_W     (AE_SHAPE_AT(AE_SR_CVW))
#define BP_L1      (AE_SHAPE_AT(AE_SR_L1))
#define BP_L1W     (AE_SHAPE_AT(AE_SR_L1W))
#define BP_L2W     (AE_SHAPE_AT(AE_SR_L2W))

/*
 * 按编译档名铺缺省值（fresh 造新件、手编自检用）；bp_set 读到 .state 头之后
 * 用头里的数字覆盖它。两个入口都不去动上面的档名枚举。
 */

void ae_shape_rt_init(void);
void ae_shape_rt_set(const mem_u32 *tab);

#else /* 主机侧：同一张表，按编译档名铺缺省，标准层读它；老切片路径仍用 BP_* 常量 */

extern mem_u32 ae_shape_h[AE_SR_N];
void ae_shape_rt_init(void);
void ae_shape_rt_set(const mem_u32 *tab);

#endif /* BP_DEVICE */

#endif /* AEVUM_COMMON_SHAPE_H */
