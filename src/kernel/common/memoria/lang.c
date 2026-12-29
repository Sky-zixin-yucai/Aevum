#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

#include "lang.h"
#include "project_math.h"

#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#endif

/*
 * 定点前馈：嵌入查表 → 隐藏 → 输出，误差逐层回传。
 *
 * 为什么敢自己写：整条链只有三处乘法，前向一次 26 万次乘加，反向同量级，
 * 单核每秒两千万拍，跑一个核就够。算力不是瓶颈，参数怎么摆才是。
 *
 * softmax 与激活导数用 double 算。每拍只有几百次，占不到千分之一；
 * 而定点做指数要先造一张表，表本身又是新的常数来源，不划算。
 */
/*
 * 精度用 Q20，不是 act 那套 Q16。Q16 在 0.03 量级的权重上只剩三位有效小数，
 * 每步梯度右移十六位直接归零，看起来"不学"其实是精度不够。
 * Q20 下同样的步长还能落到个位，代价只是乘法中间值要在 64 位里走。
 */
#define BSHIFT 20
/*
 * 虚拟精度：权重恒为 Q20（一个字的位宽不变），只把"梯度攒账"那一段往下多留
 * BP_VQ 位。Q20 下一个乘积不足 2^20 就被右移抹成 0，攒不起来；多留 8 位以后
 * 门槛降到 2^12，同一个乘积至少留下尾数。账仍是 int64，内存不涨。
 * BP_VQ=0 时全部位移与 898300c 逐位相同。
 */
#ifndef BP_VQ
#define BP_VQ 0
#endif
#define BVQ (1LL << BP_VQ)
#define BVQSH (BSHIFT - BP_VQ)
/* 动量账（m/v）用 double 存，见 lang_dev.h 的 bp_opt。 */
/*
 * 直读旁路：窗口末尾几个词的嵌入直接叠进输出空间，不经 bpwp 的隐层投影。
 * 密度的图装在 bpe 里，只有这条通路能让输出层直接读到它。
 * BP_DR_W 取几位；BP_DR_GAIN 是这一项的强度（Q16，65536 = 1.0）。
 */
#define BP_DR_W 4
#define BP_DR_GAIN 0   /* 实验暂停：直读项归零，尺子回到干净状态 */
/*
 * 交叉熵上限（千分之一 nats）。它只挡两件事：整数溢出、一条离群样本把整批
 * 均值拉爆；它不是学习信号的上限。旧值 6000（6 nats）低于 50257 词表均匀
 * 分布的 ln(50257)=10.8 nats，随机初值从第一步就被钳在 6.0000，损失读数因此
 * 一直不动、看不出在学。取 3 倍均匀分布约 33 nats，坏样本也留得住。
 */
#define BP_LOSS_CAP 33000
/* BPCV_N / BPCV_W 已挪进 lang.h：lang_dev.h 的每块状态要按它开长度。 */
/*
 * 子核看哪几帧：总跨度不动（仍是 ATT_TAIL 尾部那一段），把这一段分给各子核。
 * 第 n 个子核拿 [BPCV_FRAME(n,0) .. BPCV_FRAME(n,BPCV_W-1)] 这几帧，n 越大越靠近当前。
 * 两个子核时等于用同样的乘加量把局部视野从三帧摊成六帧。
 */
#define BPCV_FRAME(n, j) (ATT_TAIL - BPCV_N * BPCV_W + (n) * BPCV_W + (j))
/*
 * 隐层拆细：原来每个隐单元看全部 BP_IN 维，一共 BP_HID 个。
 * 现在第一层给 BP_L1 个神经元，每个只看 BP_L1W 维环形切片，
 * 权重总数 BP_L1×BP_L1W 与原 BP_HID×BP_IN 完全相等——同样的钱，神经元多出十六倍。
 * 切片丢掉的跨维关系由第二层（BP_HID 个，每个看 BP_L2W 个第一层神经元）重新拼回。
 * 这就是 depthwise 之后再 pointwise：细可以便宜，但必须有组合层接住。
 */
/* 细切片条数，只改计算路径不改表长：BP_L1×BP_L1W 必须 ≤ BP_HID×BP_IN。
 * 这三个数（BP_L1/BP_L1W/BP_L2W）与 LAG 的 BP_LAGD/BP_LAGN 都在 lang.h 里：
 * 主机、设备、编辑器三端都从那一处拿，只解析头的地方不会再看见未定义。 */
#define BONE (1 << BSHIFT)
/*
 * 输出分数的边界（±16 nats）。
 *
 * 这不是给学习设上限：5 万词表上均匀分布本身就是 10.8 nats，模型能到
 * 十几 nats 的分数差已经是"分布被压得很尖"了。这条边界只挡溢出——
 * 分数是 int32 存的，一旦累加回绕成符号相反的大数，p[target] 会被 exp
 * 压成 0，损失就被钳到 ln(1e12)=27.63，于是训练报的损失和留出报告变成
 * 两把对不上的尺子。
 */
/* 分数的边界只剩"物理能装下多少"，不再是行为上的上限：
 * int32 + Q20 的满量程是 ±2047 nats（2^31-1 / 2^20）。16 nats 是旧的安全值，
 * 模型一尖化就顶死在那里，softmax 与梯度都失真。 */
#define BP_LOG_CAP (2047LL << BSHIFT)
/* 特征（zp，输入侧的落点）用它自己的尺度：16 nats。这是它原来就在用的那条线，
 * 与分数上限是两件事，只是以前共用一个常量，改分数时被一并改掉了。 */
#define BP_FEAT_CAP (16LL << BSHIFT)
/*
 * 夹子已经全部拆掉：没有权重上限、没有嵌入上限、没有位置上限，也没有
 * "按命中次数抬档"的天花板。值落到 32 位放不下的地方就是 32 位的事，
 * 这里不再提前替它决定能长到多大。——唯一的例外是输出分数，见上面一段。
 */

/*
 * 同一段数学，两种跑法。
 *   主机：BP_NT=1、BP_T0=0，循环一步一步走，和原来的串行逐位相同。
 *   设备：BP_NT=blockDim.x、BP_T0=threadIdx.x，4096 条切片按线程铺开。
 * BP_SYNC 只在设备上立栅栏，主机上是空语句。
 */
#ifdef BP_DEVICE
#define BP_PPF static __device__
#define BP_NT (blockDim.x)
#define BP_T0 (threadIdx.x)
#define BP_SYNC() __syncthreads()
#else
#define BP_PPF static
#define BP_NT 1u
#define BP_T0 0u
#define BP_SYNC()
#endif

#ifdef BP_DEVICE
#include "lang_dev.h"
#endif

#ifdef BP_DEVICE
/* 本批真正被改动的突触格数。bp_adam 只在梯度非零的分支里被调到，
 * 所以这个计数就是"稀疏写入"的实测口径：一步到底碰了多少格。 */
__device__ unsigned long long bp_touch_n = 0ULL;
/* 每个突触自己的灵敏度：m/√v 就是这一步"按自己的历史算出来的相对步长"，
 * 全局 lr 只是把它乘到权重尺度上。统计它的分布，看是不是真的每格不同。 */
__device__ unsigned long long bp_a_lo = 0ULL;   /* < 5% */
__device__ unsigned long long bp_a_mid = 0ULL;  /* 5% ~ 50% */
__device__ unsigned long long bp_a_hi = 0ULL;   /* > 50% */
#endif

#ifdef BP_DEVICE
/*
 * GPU 侧的形状表。数字从 .state 头里读；不从头里来，才退回编译档名定的缺省值。
 *
 * 主机侧没有这两本表：那边的形状是编译期常量，核里的数组按常量开。两条路
 * 编的不是同一份东西，共用的是同一份源码——这是 shape.h 末尾那两个分支的意思。
 *
 * 表长 AE_SR_N 项，一项一个量：dim ctx hid vocab layer head ff（档表里那七个），
 * 再加 cvn cvw l1 l1w l2w（原先 lang.h 顶上 #ifndef 兜底的五个卷积/拼接宽度）。
 * 后五个也在表里，GPU 侧就没有一处编译期尺寸了。
 *
 * 两本表同步写：device 侧读常量内存那份（循环边界每处都在读，常量内存最省），
 * host 侧读普通全局那份（算显存预算、打印，常量内存 host 读不到）。
 */
/* ae_shape_d 的定义在 shape.h（单 TU 下那边就是定义）；这里只给 host 那本。 */
mem_u32 ae_shape_h[AE_SR_N];

void ae_shape_rt_init(void)
{
    ae_shape_h[AE_SR_DIM]   = (mem_u32)AE_DEF_DIM;
    ae_shape_h[AE_SR_CTX]   = (mem_u32)AE_DEF_CTX;
    ae_shape_h[AE_SR_HID]   = (mem_u32)AE_DEF_HID;
    ae_shape_h[AE_SR_VOCAB] = (mem_u32)AE_DEF_VOCAB;
    ae_shape_h[AE_SR_LAYER] = (mem_u32)AE_DEF_LAYER;
    ae_shape_h[AE_SR_HEAD]  = (mem_u32)AE_DEF_HEAD;
    ae_shape_h[AE_SR_FF]    = (mem_u32)AE_DEF_FF;
    ae_shape_h[AE_SR_CVN]   = (mem_u32)AE_DEF_CVN;
    ae_shape_h[AE_SR_CVW]   = (mem_u32)AE_DEF_CVW;
    ae_shape_h[AE_SR_L1]    = (mem_u32)AE_DEF_L1;
    ae_shape_h[AE_SR_L1W]   = (mem_u32)AE_DEF_L1W;
    ae_shape_h[AE_SR_L2W]   = (mem_u32)AE_DEF_L2W;
    cudaMemcpyToSymbol(ae_shape_d, ae_shape_h, sizeof(ae_shape_h), 0,
                       cudaMemcpyHostToDevice);
}

void ae_shape_rt_set(const mem_u32 *tab)
{
    int i;

    if (tab == 0)
        return;
    for (i = 0; i < AE_SR_N; i++)
        ae_shape_h[i] = tab[i];
    cudaMemcpyToSymbol(ae_shape_d, ae_shape_h, sizeof(ae_shape_h), 0,
                       cudaMemcpyHostToDevice);
}
#endif

#ifndef BP_DEVICE
/*
 * 主机侧同一张表。模型形状这一层走表：标准层（bs_* / bps_* / bp_wsize /
 * bp_take_w）读它，老切片路径（bp_* 那套静态数组）仍读 BP_* 编译期常量——
 * 那些数组的长度必须是常量，改不了，也不该改。
 *
 * 缺省按编译档名铺一遍；bp_set 读到 .state 头之后按文件覆盖。以后加一档，
 * 只在 shape.h 的表里添一个位置，这里一行都不用动。
 */
mem_u32 ae_shape_h[AE_SR_N];

static int ae_sh_ready;

void ae_shape_rt_init(void)
{
    if (ae_sh_ready)
        return;
    ae_shape_h[AE_SR_DIM]   = (mem_u32)BP_EMB;
    ae_shape_h[AE_SR_CTX]   = (mem_u32)BP_CTX;
    ae_shape_h[AE_SR_HID]   = (mem_u32)BP_HID;
    ae_shape_h[AE_SR_VOCAB] = (mem_u32)BP_VOCAB;
    ae_shape_h[AE_SR_LAYER] = (mem_u32)BP_LAYER;
    ae_shape_h[AE_SR_HEAD]  = (mem_u32)BP_HEAD;
    ae_shape_h[AE_SR_FF]    = (mem_u32)BP_FF;
    ae_shape_h[AE_SR_CVN]   = (mem_u32)BPCV_N;
    ae_shape_h[AE_SR_CVW]   = (mem_u32)BPCV_W;
    ae_shape_h[AE_SR_L1]    = (mem_u32)BP_L1;
    ae_shape_h[AE_SR_L1W]   = (mem_u32)BP_L1W;
    ae_shape_h[AE_SR_L2W]   = (mem_u32)BP_L2W;
    ae_sh_ready = 1;
}

void ae_shape_rt_set(const mem_u32 *tab)
{
    int i;

    if (tab == 0)
        return;
    ae_shape_rt_init();
    for (i = 0; i < AE_SR_N; i++)
        ae_shape_h[i] = tab[i];
}
#endif

/* 一步 Adam：返回 Q20 位移（未乘成熟度）。结算和反向两边都要用。
 * 学习率走 double：没有整数截断，也没有任何夹子的位置。 */
BP_PPF mem_i64 bp_adam(double *m, double *v, mem_i64 grad, double lr)
{
    /* 动量账就是 double：存的是 double，算的也是 double，中间不落任何低精度。
     * 这版与"改精度"之前的实现逐句相同。 */
    double g = (double)grad / (double)BONE;
#ifdef BP_DEVICE
    atomicAdd(&bp_touch_n, 1ULL);
#endif

    /* 一阶矩、二阶矩照标准 EMA 累积：m = 0.9m + 0.1g，v = 0.999v + 0.001g²；
     * 不对"第一次触碰"另开一支。 */
    *m = *m * 0.9 + g * 0.1;
    *v = *v * 0.999 + g * g * 0.001;
#ifdef BP_DEVICE
    {
        double a = fabs(*m) / (sqrt(*v) + 1e-6);

        if (a < 0.05)
            atomicAdd(&bp_a_lo, 1ULL);
        else if (a < 0.5)
            atomicAdd(&bp_a_mid, 1ULL);
        else
            atomicAdd(&bp_a_hi, 1ULL);
    }
#endif
    {
        double s = (*m / (sqrt(*v) + 1e-6)) * lr;

        /* 截断会把每一格的小步都抹成 0（而且是朝零抹，带系统性缩水）。
         * 四舍五入把这一步的分辨率翻一倍，且不再偏心。 */
        return (mem_i64)(s >= 0.0 ? s + 0.5 : s - 0.5);
    }
}

#define BP_META_CAP 160
/*
 * 虚拟成熟度上限（许诺层）：乘子是 (CAP + m)/CAP，m 封在 CAP 时上限恒为 2 倍，
 * 所以把 CAP 从 160 改到 320 也读不出差别——是公式把天花板锁死在 2，不是精度不够。
 * 这里不改任何一步的 Q20 算术（真精度局限照旧），只让"分数"这一侧的许诺额度放大
 * BP_VP 倍：m 可以记到 CAP*BP_VP，乘子随之到 1+BP_VP 倍。BP_VP=1 与老行为逐位相同。
 */
#ifndef BP_VP
#define BP_VP 1
#endif
#define BP_META_VCAP (BP_META_CAP * BP_VP)
#define BP_META_FLOOR 32
/* 相对步长：一步最多走自身幅度的 1/BP_REL_DEN。
 * 别设太大：权重初值 ±32767，取 256 时 lim≈64，而 lr 是 700 量级，
 * 于是 bp_rel 把每一步都削到 64 —— 名义 lr 只兑现了 9%，曲线爬得慢。
 * 取 8：lim≈2048，lr 到两千以内都原样生效；小权重（|w|=100 → lim=12）照样有保护。 */
#define BP_REL_DEN 8
#define BP_META_EVENTQ 104858LL

/* 相对步长限幅：Adam 把 m/√v 归一到 ±1，所以 bp_adam 给出的位移永远是
 * lr 个 Q20 单位，与这个权重本身多大毫无关系。小权重会被一步改掉整截，
 * 于是权重复位、输出全错、损失顶到天花板——eta 只决定多少步走到那一步。
 * 这里按权重自身幅度把位移夹住（BP_REL_DEN 分之一），权重小时步子自然小。 */
BP_PPF mem_i64 bp_rel(mem_i64 d, mem_i64 w)
{
    mem_i64 lim = (w < 0 ? -w : w) / BP_REL_DEN;

    if (lim < 1)
        lim = 1;
    if (d > lim)
        return lim;
    if (d < -lim)
        return -lim;
    return d;
}
 /* 0.10 的 Q20 上取整，判"有进展"用整数比 */

/*
 * 成熟度只缩放步长、不封顶：零时原样，满格 2 倍，永不归零。
 * Adam 里梯度整体乘系数是自归一的（m 与 v 同比例，a=|m|/√v 基本不变），
 * 所以这一步只是"越熟练越不敏感"，不会把任何一格关死。
 */
/* 成熟度存 int32：没传钥匙(AECAP)时不封顶，分数一直涨；传了钥匙就封回 160，等于老行为。 */
#ifndef BP_MEM_M32_DEFINED
#define BP_MEM_M32_DEFINED
typedef mem_i32 mem_m32;
/*
 * 动量账（m/v）的类型。设备侧由 lang_dev.h 定义同一个名字，这里给主机侧
 * 补上：BP_DEVICE 分支才 include 那份头，主机侧只编这一份文件时原本没有
 * 这条 typedef，301 行往后所有 bp_opt 声明都报"未定义标识符"。
 * 两边必须是同一条 typedef，否则同一步在主机与卡上的矩精度不一致。
 */
#ifndef BP_OPT_DEFINED
#define BP_OPT_DEFINED
typedef double bp_opt;
#endif
#endif
#ifdef BP_DEVICE
__device__ mem_i32 bp_meta_cap = 0;
#else
mem_i32 bp_meta_cap = 0;
#endif
BP_PPF mem_i64 bp_msg(mem_m32 *m, mem_i64 d)
{
    mem_i64 keep = (mem_i64)BP_META_CAP + (mem_i64)(*m);

    if (keep < 1)
        keep = 1;
    return (d * keep + (d >= 0 ? BP_META_CAP / 2 : -(BP_META_CAP / 2))) / BP_META_CAP;
}
BP_PPF void bp_touch(mem_m32 *m, mem_i64 d, mem_i64 advq);

/* 成熟度只按位移记账（bp_touch 里），不参与缩放任何步长。 */
/* 输入侧的增量表（BP_OUT × BP_EMB，int32）：快+连接两条路径攒出来的东西只落在这里，
 * 上下文取向量时加进去，输出打分读的仍是 bpe 那份。NULL 时整条路径静默。 */
#ifdef BP_DEVICE
__device__ mem_i32 *bp_qi = NULL;
#else
mem_i32 *bp_qi = NULL;   /* 主机侧同名的全局：造件与 host 测试也要看到它 */
#endif

#ifndef BP_DEVICE
static mem_fx *bpe;    /* BP_OUT × BP_EMB，每个字一个向量 */
static mem_fx *bpw1;   /* 第一层细核：BP_L1 × BP_L1W，与 BP_HID × BP_IN 同尺寸，直接复用这块 */
static mem_fx *bpw2;   /* 第二层组合：BP_HID × BP_L2W */
static mem_fx bpa1n[BP_L1];   /* 第一层各神经元饱和前 */
static mem_fx bpa1[BP_L1];    /* 第一层各神经元饱和后 */
static mem_fx bpda1[BP_L1];   /* 第一层梯度，反向时逐条摊 */
/*
 * 对比通路：差分不压缩。
 *
 * 差值是逐维算的——第 d 维减第 d 维，不跨维混合，所以差完还是满的
 * BP_IN 维（八位置 × 三十二维），一个字都没丢。这正是上一版失败的地方：
 * 那版把八位置压成八个标量，带宽太窄，等于自己先把差异抹平了。
 *
 * 饱和是必需的：线性差分 w1 自己就能算，只有过了软饱和的差分才是
 * w1 造不出的东西。组合交给 bpcfw（BP_HID × BP_IN，位置特异），
 * 每个隐单元看全部差分维度，和 w1 看嵌入是同一规格。
 */
static int bp_cf_off;    /* BP_CF=0 时整条对比通路静默，用来跑同种子对照 */
static mem_fx *bpcfw;    /* BP_HID × BP_IN，差分组合，位置特异 */
static mem_fx bpcfn[BP_IN];  /* 饱和前的差值 */
static mem_fx bpcfd[BP_IN];  /* 饱和后的差值 */
/*
 * 局部卷积：一个单元一套核，不合成、不降数。
 *
 * 上一版把二百五十六个单元压成三十二个卷积通道，等于几个单元共享一个核，
 * 信息当场就摊平了——这正是"几个变成一个"的代价。这一版反过来：
 * 每个隐单元各有自己的一组三 × 三十二局部核（九十六个权重），只看窗口
 * 最后三个位置，输出还是它自己那一个单元，数量一个不少。
 * 位置之间不再靠共享核混池，每个单元爱看什么形状自己学。
 */
static mem_fx *bpcvk;    /* BP_HID × BPCV_N × 3 × BP_EMB，每单元 BPCV_N 套局部核 */
static mem_fx *bpcn;     /* BP_HID × BPCV_N，每子核一个幅度，从零起 */
static mem_fx *bpcs;     /* BP_HID，差分支路幅度，从零起 */
static mem_fx bpcvn[BP_HID * BPCV_N];  /* 各子核饱和前 */
static mem_fx bpcvc[BP_HID * BPCV_N];  /* 各子核饱和后 */
static mem_fx bpcsn[BP_HID];  /* 差分合成后的总量，反向要用 */
/*
 * 2 号 网络层：卷积 → 三值网络之间那一段 LAG。权重只有这一份，
 * 三份切片（Q/K/V 各两个滞后）与两个段间混合都在这里。
 * BP_LAGD/BP_LAGN 的形状定义在 lang.h，这里不再重复一遍。
 */
static mem_fx *bplagw;
static unsigned int bplag_sq[BP_LAGN], bplag_sk[BP_LAGN], bplag_sv[BP_LAGN];
static mem_fx *bpb1;   /* BP_HID */
/*
 * 输出层和嵌入共用一张表：先把隐层压回 BP_EMB 维（bpwp），
 * 再拿嵌入表的行去打分。这样输出权重不是另一套自由参数，
 * 而是"让隐层落到哪个字的向量上"，省掉乙个 BP_OUT×BP_HID 的大表。
 * 绑定之后，同一个字的输入向量和输出方向被同一份统计推动，
 * 语料里见得少的字不会两头各学一半。
 */
static mem_fx *bpwp;   /* BP_HID × BP_EMB，隐层压回嵌入空间 */
static mem_fx *bpb2;   /* BP_OUT */
static mem_fx bpzp[BP_EMB];
static mem_fx bpdz[BP_EMB];
/* 成熟度：每个权重一个字节，和 act 同一套账。 */
static mem_m32 *bpme;
static mem_m32 *bpm1;
static mem_m32 *bpm2;
/*
 * 一阶动量。梯度不是每一步都可信——同一个权重在不同样本上被推向
 * 相反方向是常态，纯 SGD 就这么互相抵消掉了。存一份指数平均，
 * 方向稳定的那部分才会累积起来。
 */
/*
 * 二阶矩。一阶只管"往哪走"，管不了"走多远"——梯度大的地方该收步，
 * 梯度小的地方该迈大。按梯度平方的移动平均开方来分步长，这就是 Adam
 * 的后半截。这里用 double 只因为开方在定点上要额外一张近似表，
 * 每步三十多万次开方，double 也就是一毫秒，不值得为它再造一套常数。
 */
static bp_opt *bpam1;
static bp_opt *bpam2;
static bp_opt *bpame;
static bp_opt *bpav1;
static bp_opt *bpam6;   /* 第二层组合权重的一阶动量 */
static bp_opt *bpav6;   /* 第二阶 */
static mem_i64 *bcgw2;  /* 第二层组合权重的批梯度 */
static bp_opt *bpav2;
static bp_opt *bpave;
/* LAG 的 V 段（16×LAGN）：账、两份矩。它以前只有账没有结算口。 */
static mem_i64 *bcglag;
static bp_opt *bpaml;
static bp_opt *bpavl;

/*
 * 基线和对数概率的差都改走 Q20 定点：原来用 double 存，主机与显卡的 log()
 * 差一个 ulp 就会让 bp_touch 在 0.10 这条边界上翻边，成熟度逐项差一级，
 * 长跑以后两者的 bp_lim 也差一级、权重就慢慢分岔了。改成整数以后，
 * 边界判定只比整数，两边逐位相同。
 */
#define BP_AVQ0  (-5815125LL)  /* -5.545 的 Q20 */
static mem_i64 bp_avq = BP_AVQ0;
static mem_i64 bp_advq;

static mem_fx bpxw[BP_CTX * BP_EMB];  /* 嵌入叠加位置后的窗口 */
static mem_fx bppos[BP_CTX * BP_EMB]; /* 位置表，和权重一起训 */
static mem_fx bpdin[BP_IN];           /* 注意力输出的梯度 */
static mem_fx bpx[BP_IN];
static mem_fx bph[BP_HID];
static mem_fx bpz[BP_HID];   /* 激活前的 z，导数要用 */
static mem_fx bpl[BP_OUT];
static mem_fx bpdh[BP_HID];
static unsigned short bpctx[BP_CTX];

static mem_i32 bplr = 2048;  /* 0.00195，在 Q20 下落到整数位 */
static mem_u32 bpstep;
static mem_u32 bprnd = 20261207u;
static int bpdiag;
static int bp_noatt;
static mem_i32 bp_lrfix;   /* 非零时学习率不再衰减，诊断用 */
static mem_fx bpdx[BP_CTX * BP_EMB];
/*
 * 批累积。单步单样本给的方向，噪声比信号大：条件关系那部分梯度在不同
 * 样本上符号是反的，Adam 拿十步窗口去平均也压不住，一路抵消到零，
 * 最后只剩字频这种"所有样本一起推"的东西能积累起来。
 *
 * 那就别每步都动。反向只把梯度往这张账上记，记满一批再一次性结算，
 * 结算时用的是整批的意见——样本之间的反向自然在账上抵消，同向的部分
 * 才浮出来。这就是全批量梯度下降和随机梯度下降的差别，这里取中间的批。
 */
static int bp_batchn = 1;      /* 一批几步，1 就是老路子 */
static int bp_batchn_now;      /* 这一批已经记了几步 */
static bp_opt *bcfmw, *bcfvw;   /* BP_HID × BP_IN，差分组合的动量账 */
static mem_i64 *bcfgcf;         /* BP_HID × BP_IN，差分组合的批账 */
static bp_opt *bcvmk, *bcvvk;   /* 局部核的动量账 */
static bp_opt *bcvmn, *bcvvn;   /* 子核幅度的动量账 */
static bp_opt *bcvms, *bcvvs;   /* BP_HID，局部增益的动量账 */
static mem_i64 *bcgck;          /* 局部核的批账 */
static mem_i64 *bcgcn;          /* 子核幅度的批账 */
static mem_i64 *bcgcs;          /* BP_HID */
static mem_i64 *bpge;          /* 嵌入表梯度账 */
static int bp_exam;      /* 阶段性考试：开则按分数缩放该样本的学习量 */
static int bp_lref = 7600;  /* 本轮考试的基准，千分位 bit，摸底后冻结 */
static unsigned int bp_lref_n;  /* 摸底样本数，满 4096 就冻住基准 */
static mem_i64 bp_s_sum;    /* 分数累计，报均值用 */
static unsigned int bp_s_n;
static mem_i64 *bpg1;          /* W1 梯度账 */
static mem_i64 *bpgp;          /* 投影梯度账 */
static mem_i64 *bpga1;         /* b1 梯度账 */
static mem_i64 *bpga2;         /* b2 梯度账 */
static mem_i64 *bpgpos;        /* 位置表梯度账 */

/* 外部加法偏置，和权重一起不过盘：它由调用方每次重算，不进模型档。 */
static void (*bp_biasfn)(const unsigned short *ctx, int base, mem_fx *out);
static mem_fx bpbias[BP_OUT];
static double bp_oscale = 1.0;

void bp_set_lrfix(mem_fx lr)
{
    bp_lrfix = (mem_i32)lr;
}

/*
 * 阶段性考试：这一步考几分。
 *   S = 100 - 20*(L - Lref + 2)
 * L 是这一步的交叉熵（bit），Lref 是这一阶段开始时摸底得到的水平。
 * 100 分：比摸底好 2 bit；80 分：好 1 bit（正确字概率翻倍）；60 分：正好平手；
 * 0 分：差 3 bit 以上。分数只决定这一步学多少，没有负号，也不压低错项。
 *
 * 基准必须冻住。早先让它跟着训练流滑动（时间常数 4096 步），结果 Lref 必然
 * 追平 L，分数恒在 100 附近，等于全程满分、什么也没区分——那不算考试。
 * 现在的口径是"阶段考"：开头 4096 个样本拿来摸底，之后整轮都按这个基准评分。
 */
static int bp_score(int loss)
{
    return 100 - (loss - bp_lref + 2000) / 50;
}

void bp_set_exam(int on)
{
    bp_exam = on > 0 ? 1 : 0;
    bp_s_sum = 0;
    bp_s_n = 0;
    bp_lref_n = 0;
}

/*
 * 摸底：前 4096 个样本按算术平均定出本轮基准，之后一律不动。
 */
static void bp_exam_track(int loss)
{
    bp_lref_n++;
    if (bp_lref_n == 1u)
        bp_lref = loss;
    else
        bp_lref += (loss - bp_lref) / (int)bp_lref_n;
}

/*
 * 把分数折成学习量的倍数，25% 到 100%。
 * 低分只是给得少，不是罚：留个下限，免得一句难句把这一步直接停掉。
 *
 * 现在没有调用点：分数只对外读（bp_score_mean），不折进 lr。
 * 代码留着待定，不参与编译——否则"定义了没人用"又是一条告警。
 */
#if 0
static int bp_exam_fac(int sc)
{
    return 25 + (75 * sc) / 100;
}
#endif

/*
 * 给外部读分数：训练日志里要能画出分数曲线，不然考试只存在内存里，
 * 跑完只剩一个 bpc，看不出"什么时候开始答得出"。
 */
double bp_score_mean(void)
{
    return bp_s_n ? (double)bp_s_sum / (double)bp_s_n : 0.0;
}

void bp_set_batch(int n)
{
    bp_batchn = n > 1 ? n : 1;
    bp_batchn_now = 0;
}

void bp_set_oscale(double s)
{
    bp_oscale = s > 0.0 ? s : 0.0;
}

void bp_set_bias(void (*fn)(const unsigned short *ctx, int base, mem_fx *out))
{
    bp_biasfn = fn;
}

void bp_set_diag(int on)
{
    bpdiag = on;
}

void bp_set_noatt(int on)
{
    bp_noatt = on;
}

/*
 * 三个版本：BPR1 只有权重，BPR2 加了成熟度，BPR3 又加了位置表和注意力。
 * 读旧版本照旧能跑，新的部分按初值走。
 */
#define BP_MAGIC 0x42505231u
#define BP_MAGIC2 0x42505232u
#define BP_MAGIC3 0x42505233u
/* BPR4：输出层与嵌入绑定，W2 换成 BP_HID×BP_EMB 的投影。 */
#define BP_MAGIC4 0x42505234u
/* BPR5：词表 256 字节 → 4096 字符，宽度全变，旧档一律拒收。 */
#define BP_MAGIC5 0x42505252u  /* 子核改为各带上下文窗口，旧档作废 */
#define BP_MAGIC6 0x42505253u  /* 落盘只剩标准层：老切片/成熟度/att 块全部摘除 */

static int bp_rand(void)
{
    bprnd = mem_lcg_a(bprnd);
    return (int)(bprnd >> 16) - 32768;
}

#endif

/* 权重/嵌入/位置/激活的"夹子"已经不存在了，只剩类型转换：
 * i64 进 32 位定点就截位，没有阈值、没有 if。 */
#define bp_wcv(v) ((int)(v))
#define bp_acv(v) ((int)(v))
/* 输出分数专用：唯一一处还留着的边界，只为挡 int32 回绕，见 BP_LOG_CAP。 */
#define bp_lc(v)                                                               \
    ((int)((v) > BP_LOG_CAP                                                    \
               ? (int)BP_LOG_CAP                                               \
               : ((v) < -BP_LOG_CAP ? (int)-BP_LOG_CAP : (int)(v))))
/* 输入侧特征（zp）的边界：按它自己的 16 nats 尺度，不跟分数共用。 */
#define bp_fc(v)                                                               \
    ((int)((v) > BP_FEAT_CAP                                                   \
               ? (int)BP_FEAT_CAP                                              \
               : ((v) < -BP_FEAT_CAP ? (int)-BP_FEAT_CAP : (int)(v))))
#define bp_ecv(v) ((mem_i64)(v))
#define bp_pcv(v) ((mem_i64)(v))

#ifndef BP_DEVICE

/*
 * 卷积池单独一份口：只给思考环用。
 *
 * 池子就是权重自己那一张 bpcvk（BP_HID × BPCV_N 个外层子核，
 * 每个子核 BPCV_W × BP_EMB 个格），初值也用同一配方 bp_rand()*2。
 * 权重真进来以后 bp_init 拿到的就是这张，不另建第二张——这就是"统一到卷积池"。
 * 核进程里不分配权重那一整套大表，所以这里只占 384 KB。
 */
void bp_conv_only_init(void)
{
    unsigned int i;

    if (bpcvk)
        return;
    bpcvk = (mem_fx *)calloc((size_t)BP_HID * BPCV_N * BPCV_W * BP_EMB, sizeof(mem_fx));
    if (!bpcvk)
        return;
    for (i = 0; i < (unsigned int)BP_HID * BPCV_N * BPCV_W * BP_EMB; i++)
        bpcvk[i] = bp_rand() * 2;
}

/* 一帧有多宽（就是 BP_EMB），调用者按它铺帧，别自己猜。 */
mem_u32 bp_conv_emb(void)
{
    return (mem_u32)BP_EMB;
}

/* 第 cell 个外层子核读这一帧的响应。cell = u*BPCV_N + n2，范围 BP_HID×BPCV_N。 */
int bp_conv_value(mem_u32 cell, const mem_fx *frame)
{
    mem_i64 s = 0;
    unsigned int j2, i;
    mem_u32 u = cell / BPCV_N;
    mem_u32 n2 = cell % BPCV_N;

    if (!bpcvk || u >= (mem_u32)BP_HID)
        return 0;
    for (j2 = 0; j2 < (unsigned int)BPCV_W; j2++)
        for (i = 0; i < (unsigned int)BP_EMB; i++)
            s += (mem_i64)bpcvk[(((size_t)u * BPCV_N + n2) * BPCV_W + (size_t)j2) *
                                BP_EMB + i] * frame[i];
    return bp_acv(s >> BSHIFT);
}

/* 这个子核刚刚被用到：按这一帧把它往那个方向推一点（思考环的 Hebb）。 */
void bp_conv_learn(mem_u32 cell, const mem_fx *frame, mem_i64 gain)
{
    unsigned int j2, i;
    mem_u32 u = cell / BPCV_N;
    mem_u32 n2 = cell % BPCV_N;

    if (!bpcvk || u >= (mem_u32)BP_HID)
        return;
    for (j2 = 0; j2 < (unsigned int)BPCV_W; j2++)
        for (i = 0; i < (unsigned int)BP_EMB; i++) {
            size_t at = (((size_t)u * BPCV_N + n2) * BPCV_W + (size_t)j2) * BP_EMB + i;
            mem_i64 acc = (mem_i64)bpcvk[at] + ((mem_i64)frame[i] * gain >> 12);

            if (acc > 39321) acc = 39321;
            if (acc < -39321) acc = -39321;
            bpcvk[at] = (mem_fx)acc;
        }
}

/* 卷积池整体进快照：思考环的 48 路就是它，重启不该重来。 */mem_u32 bp_conv_size(void)
{
    return (mem_u32)((size_t)BP_HID * BPCV_N * BPCV_W * BP_EMB * sizeof(mem_fx));
}

mem_u32 bp_conv_get(mem_fx *buf, mem_u32 cap)
{
    if (!bpcvk)
        bp_conv_only_init();
    if (!buf || cap < bp_conv_size())
        return 0;
    memcpy(buf, bpcvk, bp_conv_size());
    return bp_conv_size();
}

mem_u32 bp_conv_set(const mem_fx *buf, mem_u32 n)
{
    if (n < bp_conv_size())
        return 0;
    if (!bpcvk)
        bp_conv_only_init();
    memcpy(bpcvk, buf, bp_conv_size());
    return bp_conv_size();
}

void bp_init(void)
{
    unsigned int i;

    if (bpe)
        return;
    bpe = (mem_fx *)calloc((size_t)BP_OUT * BP_EMB, sizeof(mem_fx));
    bpw1 = (mem_fx *)calloc((size_t)BP_HID * BP_IN, sizeof(mem_fx));
    bpw2 = (mem_fx *)calloc((size_t)BP_HID * BP_L2W, sizeof(mem_fx));
    bpcfw = (mem_fx *)calloc((size_t)BP_HID * BP_IN, sizeof(mem_fx));
    /* 思考环先把池子立起来的话，这里就用同一张，不另建第二张。 */
    if (!bpcvk)
        bpcvk = (mem_fx *)calloc((size_t)BP_HID * BPCV_N * BPCV_W * BP_EMB, sizeof(mem_fx));
    bplagw = (mem_fx *)calloc((size_t)(3 * BP_LAGD * BP_LAGN + 2 * BP_LAGD * BP_LAGD),
                             sizeof(mem_fx));
    bpcn = (mem_fx *)calloc((size_t)BP_HID * BPCV_N, sizeof(mem_fx));
    bpcs = (mem_fx *)calloc(BP_HID, sizeof(mem_fx));
    bpb1 = (mem_fx *)calloc(BP_HID, sizeof(mem_fx));
    bpwp = (mem_fx *)calloc((size_t)BP_HID * BP_EMB, sizeof(mem_fx));
    bpb2 = (mem_fx *)calloc(BP_OUT, sizeof(mem_fx));
    bpme = (mem_m32 *)calloc((size_t)BP_OUT * BP_EMB, sizeof(mem_m32));
    bpm1 = (mem_m32 *)calloc((size_t)BP_HID * BP_IN, sizeof(mem_m32));
    bpm2 = (mem_m32 *)calloc((size_t)BP_HID * BP_EMB, sizeof(mem_m32));
    bpame = (bp_opt *)calloc((size_t)BP_OUT * BP_EMB, sizeof(bp_opt));
    bpam1 = (bp_opt *)calloc((size_t)BP_HID * BP_IN, sizeof(bp_opt));
    bpam2 = (bp_opt *)calloc((size_t)BP_HID * BP_EMB, sizeof(bp_opt));
    bpave = (bp_opt *)calloc((size_t)BP_OUT * BP_EMB, sizeof(bp_opt));
    bpav1 = (bp_opt *)calloc((size_t)BP_HID * BP_IN, sizeof(bp_opt));
    bpav2 = (bp_opt *)calloc((size_t)BP_HID * BP_EMB, sizeof(bp_opt));
    bpge = (mem_i64 *)calloc((size_t)BP_OUT * BP_EMB, sizeof(mem_i64));
    bcfmw = (bp_opt *)calloc((size_t)BP_HID * BP_IN, sizeof(bp_opt));
    bcfvw = (bp_opt *)calloc((size_t)BP_HID * BP_IN, sizeof(bp_opt));
    bcfgcf = (mem_i64 *)calloc((size_t)BP_HID * BP_IN, sizeof(mem_i64));
    bcvmk = (bp_opt *)calloc((size_t)BP_HID * BPCV_N * BPCV_W * BP_EMB, sizeof(bp_opt));
    bcvmn = (bp_opt *)calloc((size_t)BP_HID * BPCV_N, sizeof(bp_opt));
    bcvvn = (bp_opt *)calloc((size_t)BP_HID * BPCV_N, sizeof(bp_opt));
    bcvvk = (bp_opt *)calloc((size_t)BP_HID * BPCV_N * BPCV_W * BP_EMB, sizeof(bp_opt));
    bcvms = (bp_opt *)calloc(BP_HID, sizeof(bp_opt));
    bcvvs = (bp_opt *)calloc(BP_HID, sizeof(bp_opt));
    bcgck = (mem_i64 *)calloc((size_t)BP_HID * BPCV_N * BPCV_W * BP_EMB, sizeof(mem_i64));
    bcgcn = (mem_i64 *)calloc((size_t)BP_HID * BPCV_N, sizeof(mem_i64));
    bcgcs = (mem_i64 *)calloc(BP_HID, sizeof(mem_i64));
    bpg1 = (mem_i64 *)calloc((size_t)BP_HID * BP_IN, sizeof(mem_i64));
    bpgp = (mem_i64 *)calloc((size_t)BP_HID * BP_EMB, sizeof(mem_i64));
    bpga1 = (mem_i64 *)calloc(BP_HID, sizeof(mem_i64));
    bpga2 = (mem_i64 *)calloc(BP_OUT, sizeof(mem_i64));
    bpam6 = (bp_opt *)calloc((size_t)BP_HID * BP_L2W, sizeof(bp_opt));
    bpav6 = (bp_opt *)calloc((size_t)BP_HID * BP_L2W, sizeof(bp_opt));
    bcgw2 = (mem_i64 *)calloc((size_t)BP_HID * BP_L2W, sizeof(mem_i64));
    bpgpos = (mem_i64 *)calloc((size_t)BP_CTX * BP_EMB, sizeof(mem_i64));
    /* BPSZ_LAG 那组宏写在文件后半（结算段才用得上），这里用等价的字面量：
     * 主机侧 initbig 也要编这个函数，宏在那儿还没声明。 */
    bcglag = (mem_i64 *)calloc((size_t)(BP_LAGD * BP_LAGN), sizeof(mem_i64));
    bpaml = (bp_opt *)calloc((size_t)(BP_LAGD * BP_LAGN), sizeof(bp_opt));
    bpavl = (bp_opt *)calloc((size_t)(BP_LAGD * BP_LAGN), sizeof(bp_opt));
    if (!bpe || !bpw1 || !bpw2 || !bpb1 || !bpwp || !bpb2 || !bpme || !bpm1 || !bpm2 ||
        !bpam6 || !bpav6 || !bcgw2 ||
        !bpcfw ||
        !bpcvk || !bpcn || !bpcs ||
        !bplagw ||
        !bpame || !bpam1 || !bpam2 ||
        !bpave || !bpav1 || !bpav2 ||
        !bpge || !bpg1 || !bpgp || !bpga1 || !bpga2 || !bpgpos)
        return;
    /*
     * 输入现在是 256 维（注意力给出末尾八个位置的落点），
     * 嵌入 ±0.5，位置 ±0.125，隐藏层 ±0.25，绑定投影 ±0.031。
     * 这样 softmax 第一步就有区分度，又不会一上来就锁死。
     */
    for (i = 0; i < (unsigned int)BP_OUT * BP_EMB; i++)
        bpe[i] = bp_rand() * 16;
    /*
     * W1 初值从 ×8 降到 ×1。输入二百五十六维、每维 ±0.5，×8 时 z 落在
     * 正负八，软饱和 h=z/(1+|z|) 已经到 0.89，导数只剩 1/81——
     * 隐层几乎不更新，模型退化成只调输出层的字频表。
     * 降到 ×1，z 落在 1 附近，导数回到 1/4，隐层才学得动。
     */
    for (i = 0; i < (unsigned int)BP_HID * BP_IN; i++)
        bpw1[i] = bp_rand() * 8;
    /*
     * 第二层组合权重比第一层小：每个组合神经元要拿 64 项相加，
     * 项数比第一层的 16 项多四倍，初值就得小一半以上，否则一开步就饱和。
     */
    for (i = 0; i < (unsigned int)BP_HID * BP_L2W; i++)
        bpw2[i] = bp_rand() * 2;
    /*
     * 差分组合初值比 w1 小一半：它是后加的支路，先轻轻参与，
     * 让主干照旧主导，这条只负责在饱和后补上 w1 没有的那部分。
     */
    /* 两路组装：组合权重给小随机初值、幅度从零起——幅度拿得到梯度自己长大，
     * 组合权重等幅度长起来再学。两边都零就是死锁：合成量恒零，谁都动不了。 */
    for (i = 0; i < (unsigned int)BP_HID * BP_IN; i++)
        bpcfw[i] = bp_rand() * 2;
    for (i = 0; i < (unsigned int)BP_HID; i++)
        bpcs[i] = 0;
    for (i = 0; i < (unsigned int)BP_HID * BPCV_N; i++)
        bpcn[i] = 0;
    /* 局部核：每个单元一组三 × 三十二，初值小，先当细纹 */
    for (i = 0; i < (unsigned int)BP_HID * BPCV_N * BPCV_W * BP_EMB; i++)
        bpcvk[i] = bp_rand() * 2;
    /*
     * LAG 的三份投影与两段混合。量级照实验：投影 0.0625、混合 0.05，
     * 都是小初值，进去先当扰动。切片按滞后划：Q 拿 0/1，K 拿 2/3，V 拿 4/5。
     */
    for (i = 0; i < (unsigned int)(3 * BP_LAGD * BP_LAGN); i++)
        bplagw[i] = bp_rand() * 4096 / 32768;
    for (i = 0; i < (unsigned int)(2 * BP_LAGD * BP_LAGD); i++)
        bplagw[3 * BP_LAGD * BP_LAGN + i] = bp_rand() * 3277 / 32768;
    for (i = 0; i < (unsigned int)BP_HID; i++) {
        bplag_sq[i * 2] = i * BPCV_N + 0;
        bplag_sq[i * 2 + 1] = i * BPCV_N + 1;
        bplag_sk[i * 2] = i * BPCV_N + 2;
        bplag_sk[i * 2 + 1] = i * BPCV_N + 3;
        bplag_sv[i * 2] = i * BPCV_N + 4;
        bplag_sv[i * 2 + 1] = i * BPCV_N + 5;
    }
    /* 绑定的投影把 256 维压到 32 维，项数少，初值放小，免得一上来就顶到上限。 */
    for (i = 0; i < (unsigned int)BP_HID * BP_EMB; i++)
        bpwp[i] = bp_rand();
    /*
     * 位置表给得很小：它只负责把"第几个字节"标出来，不该抢嵌入的活。
     * 给大了等于每个位置自带一个强偏置，注意力还没学就先被位置决定。
     */
    for (i = 0; i < (unsigned int)BP_CTX * BP_EMB; i++)
        bppos[i] = bp_rand() * 4;
    {   /* 对照开关：跑基线时设 BP_CF=0，其余参数一字不改 */
        const char *e = getenv("BP_CF");

        bp_cf_off = (e && e[0] == 0x30 && e[1] == 0);
    }
    att_init();
    bpstep = 0;
}

/*
 * 只前向的一份初始化。核进程里没有 Adam 那一堆动量账（bpe 的 4 张 double
 * 就是一百多兆），所以不调 bp_init，只把前向用得到的表立起来，初值配方照抄。
 * 思考环要的那张卷积池仍然共用，不另建。
 */
static void bp_put(const unsigned short *ctx);
static void bp_run(int base);

void bp_forward_init(void)
{
    unsigned int i;

    if (bpe)
        return;
    bpe = (mem_fx *)calloc((size_t)BP_OUT * BP_EMB, sizeof(mem_fx));
    bpw1 = (mem_fx *)calloc((size_t)BP_HID * BP_IN, sizeof(mem_fx));
    bpw2 = (mem_fx *)calloc((size_t)BP_HID * BP_L2W, sizeof(mem_fx));
    bpcfw = (mem_fx *)calloc((size_t)BP_HID * BP_IN, sizeof(mem_fx));
    if (!bpcvk)
        bpcvk = (mem_fx *)calloc((size_t)BP_HID * BPCV_N * BPCV_W * BP_EMB, sizeof(mem_fx));
    bplagw = (mem_fx *)calloc((size_t)(3 * BP_LAGD * BP_LAGN + 2 * BP_LAGD * BP_LAGD),
                             sizeof(mem_fx));
    bpcn = (mem_fx *)calloc((size_t)BP_HID * BPCV_N, sizeof(mem_fx));
    bpcs = (mem_fx *)calloc(BP_HID, sizeof(mem_fx));
    bpb1 = (mem_fx *)calloc(BP_HID, sizeof(mem_fx));
    bpwp = (mem_fx *)calloc((size_t)BP_HID * BP_EMB, sizeof(mem_fx));
    bpb2 = (mem_fx *)calloc(BP_OUT, sizeof(mem_fx));
    if (!bpe || !bpw1 || !bpw2 || !bpcfw || !bpcvk || !bplagw || !bpcn || !bpcs ||
        !bpb1 || !bpwp || !bpb2)
        return;
    for (i = 0; i < (unsigned int)BP_OUT * BP_EMB; i++)
        bpe[i] = bp_rand() * 16;
    for (i = 0; i < (unsigned int)BP_HID * BP_IN; i++)
        bpw1[i] = bp_rand() * 8;
    for (i = 0; i < (unsigned int)BP_HID * BP_L2W; i++)
        bpw2[i] = bp_rand() * 2;
    for (i = 0; i < (unsigned int)BP_HID * BP_IN; i++)
        bpcfw[i] = bp_rand() * 2;
    for (i = 0; i < (unsigned int)BP_HID * BPCV_N * BPCV_W * BP_EMB; i++)
        if (bpcvk[i] == 0)
            bpcvk[i] = bp_rand() * 2;
    for (i = 0; i < (unsigned int)(3 * BP_LAGD * BP_LAGN); i++)
        bplagw[i] = bp_rand() * 4096 / 32768;
    for (i = 0; i < (unsigned int)(2 * BP_LAGD * BP_LAGD); i++)
        bplagw[3 * BP_LAGD * BP_LAGN + i] = bp_rand() * 3277 / 32768;
    for (i = 0; i < (unsigned int)BP_HID; i++) {
        bplag_sq[i * 2] = i * BPCV_N + 0;
        bplag_sq[i * 2 + 1] = i * BPCV_N + 1;
        bplag_sk[i * 2] = i * BPCV_N + 2;
        bplag_sk[i * 2 + 1] = i * BPCV_N + 3;
        bplag_sv[i * 2] = i * BPCV_N + 4;
        bplag_sv[i * 2 + 1] = i * BPCV_N + 5;
    }
    for (i = 0; i < (unsigned int)BP_HID * BP_EMB; i++)
        bpwp[i] = bp_rand();
    for (i = 0; i < (unsigned int)BP_CTX * BP_EMB; i++)
        bppos[i] = bp_rand() * 4;
    att_init();
    bpstep = 0;
}

/* 一拍语言前向：给 64 个位置的字号，注意力整窗扫一遍，再走卷积池、细切片、组合层。 */
int bp_forward_tick(const unsigned short *ctx)
{
    if (!bpe || !ctx)
        return 0;
    bp_put(ctx);
    att_forward(bpxw);
    bp_run(BP_CTX - 1);
    bpstep++;
    return 1;
}

/* 前向出来的隐层签名：BP_HID 段均值压成 n 个数，Q20 降到 Q16。 */
mem_u32 bp_forward_sig(mem_fx *out, mem_u32 n)
{
    unsigned int g, i;
    mem_u32 per;

    if (!bpe || !out || n == 0u)
        return 0;
    per = (mem_u32)BP_HID / n;
    if (per == 0u)
        return 0;
    for (g = 0; g < n; g++) {
        mem_i64 s = 0;

        for (i = 0; i < per; i++)
            s += bph[g * per + i];
        out[g] = (mem_fx)mem_sat((s / (mem_i64)per) >> 4);
    }
    return n;
}

/* 输出层打分的前 k 名：这就是页面上那张计分卡片的数。 */
mem_u32 bp_forward_top(mem_u32 *ids, mem_i64 *sc, mem_u32 k)
{
    mem_u32 i, m, j;

    if (!bpe || !ids || !sc || k == 0u)
        return 0;
    m = 0u;
    for (i = 0; i < (mem_u32)BP_OUT; i++) {
        mem_i64 v = bpl[i];

        if (v < 0)
            continue;
        if (m < k) {
            j = m;
            while (j > 0u && sc[j - 1u] < v) {
                sc[j] = sc[j - 1u];
                ids[j] = ids[j - 1u];
                j--;
            }
            sc[j] = v;
            ids[j] = i;
            m++;
        } else if (v > sc[k - 1u]) {
            j = k - 1u;
            while (j > 0u && sc[j - 1u] < v) {
                sc[j] = sc[j - 1u];
                ids[j] = ids[j - 1u];
                j--;
            }
            sc[j] = v;
            ids[j] = i;
        }
    }
    return m;
}

void bp_set_lr(mem_fx lr)
{
    bplr = lr;
}

mem_u32 bp_steps(void)
{
    return bpstep;
}

/* ================= 标准主路径：gpt2 同构 ================= */
/*
 * 冲突一律按 gpt2：LayerNorm 带 weight/bias、绝对位置表、单头、
 * c_attn / c_fc / c_proj 的权重是 (in, out)、输出与词嵌入绑定。
 * 切片、卷积子核、阀门、成熟度仍留在老路径里，bp_set_std(0) 切回；
 * 它们是"我们的"，语义包装成私有旁路，不去抢标准键的位置。
 *
 * 权重存 float32，与 safetensors 里的字节逐位一致，导出即所见。
 */
static int bp_std = 1;

void bp_set_std(int on) { bp_std = on ? 1 : 0; }
int bp_std_on(void) { return bp_std; }

static float *bs_ln1w, *bs_ln1b;
static float *bs_aw,  *bs_wo;
static float *bs_ab,  *bs_aob;
static float *bs_ln2w, *bs_ln2b;
static float *bs_fw,  *bs_fb;
static float *bs_pw,  *bs_pb;
static float *bs_lnfw, *bs_lnfb;
/*
 * 词嵌入与位置表在标准层里必须是 float。
 * 老路径那份是 Q20 定点（bpe/bppos），精度 1e-6；训练时一步的权重增量在 1e-7 量级，
 * 落到整数上直接被截断成 0——实测 lr 从 0.05 加到 3 都学不动，只有抖动。
 * 所以训练与前向都读这两张 float 表，bpe/bppos 只作落盘与导出的 Q20 表示。
 */
static float *bs_wte, *bs_wpe;
/*
 * 成熟度：每个权重一格字节，与梯度块 bs_groot 同序同长。
 * 0 最软（全量更新），255 完全定型（这一批不动它）。
 * 式子与 apply_act.c:201 的 (255-m)/255 是同一个 —— 两边同一套账，
 * 不是"语言侧另立一杆秤"。它记的是定型度，不是冻结开关：
 * 尝到甜头才涨，吃了亏退一半，所以错的东西还改得动。
 */
static unsigned char *bs_mat;
#define BS_MCAP 255
static double *bs_act;

/*
 * 反向要用的两笔账：
 *   - 梯度与权重一一对应，用 double 记账，最后一步才落到 float 上。
 *   - 逐层前向缓存。一层存下 x_in / a1 / qkv / o / x_mid / a2n / h_pre / h / att，
 *     反向时不用重算前向，省一半时间，代价是 9 层约 19 MB。
 */
static double *g_ln1w, *g_ln1b, *g_aw, *g_ab, *g_aob;
static double *g_wo, *g_ln2w, *g_ln2b;
static double *g_fw, *g_fb, *g_pw, *g_pb;
static double *g_lnfw, *g_lnfb;
static double *g_wte, *g_wpe;
static double *bs_gtmp;
static double *bs_groot;      /* 梯度整块，become 一次清零 */
static double *bs_gbk;        /* 反向工作区 */
static double *bs_logit;      /* 输出层的双精度分数，训练侧不走 Q20 */
/*
 * 输出层是整条链上最大的一块：一窗 64 位、词表 50257，前向一次
 * 64×50257×256 ≈ 8.2 亿次乘加，反向还要再走一遍同样规模。
 * 为了能并行，整窗分数一次性铺成 64×50257（约 26 MB），
 * 每行留 max / sum / 目标 / 该行损失，反向再按词表列切给各线程。
 */
static double *bs_glg;        /* BP_CTX × BP_OUT 整窗分数 */
static double *bs_glm;        /* 每行 softmax 的 max */
static double *bs_gls;        /* 每行 softmax 的和 */
static double *bs_glo;        /* 每行的损失 */
static int    *bs_glt;        /* 每行的目标 id */

/* 从末层激活直接算一遍 logits（double）：
 * bps_run 会把结果压成 Q20 写进 bpl，那是给推理用的；
 * 训练要的是没量化的数，否则数值梯度会被 1e-6 的台阶淹掉。 */
static void bps_logits(int n, double *out)
{
    const int D = (int)BP_EMB;
    const double *xl = bs_act + (size_t)(n - 1) * D;
    int f, d;

    for (f = 0; f < BP_OUT; f++) {
        const float *e = bs_wte + (size_t)f * D;
        double s = 0.0;

        for (d = 0; d < D; d++) s += xl[d] * (double)e[d];
        out[f] = s;
    }
}

/* 同上，但指定是哪一行——整窗训练要对每个位置各算一次。
 * par=1 时按词表列并行；外层已经在并行时传 0，避免嵌套抢线程。 */
static void bps_logits_row_n(int row, double *out, int par)
{
    const int D = (int)BP_EMB;
    const double *xl = bs_act + (size_t)row * D;
    int f, d;

#ifdef _OPENMP
#pragma omp parallel for schedule(static) private(f, d) if (par)
#endif
    for (f = 0; f < BP_OUT; f++) {
        const float *e = bs_wte + (size_t)f * D;
        double s = 0.0;

        for (d = 0; d < D; d++) s += xl[d] * (double)e[d];
        out[f] = s;
    }
}

static void bps_logits_row(int row, double *out)
{
    bps_logits_row_n(row, out, 1);
}
/*
 * 标准层的形状：从表里来。
 *
 * 模型形状这一层按表走——BP_* 仍是编译期常量（老切片路径和那一批静态数组
 * 靠它，数组长度改不了），标准层另用 SH* 这六个，读运行时表 ae_shape_h。
 * 以后加一档，只在 shape.h 的表里添一个位置；这一段代码一行都不用动。
 */
#define SHD ((size_t)ae_shape_h[AE_SR_DIM])    /* 每层宽 */
#define SHV ((size_t)ae_shape_h[AE_SR_VOCAB])  /* 词表 */
#define SHL ((size_t)ae_shape_h[AE_SR_LAYER])  /* 层数 */
#define SHH ((size_t)ae_shape_h[AE_SR_HEAD])   /* 头数 */
#define SHF ((size_t)ae_shape_h[AE_SR_FF])     /* 前馈宽 */
#define SHC ((size_t)ae_shape_h[AE_SR_CTX])    /* 窗口 */

/* 一层缓存的列数：8 个 D 段 + 2 个 FF 段 + H 张 att（每头一张 n×n） */
#define BS_GRW ((size_t)8 * SHD + (size_t)2 * SHF)
#define BS_GRSZ (SHC * BS_GRW + SHC * SHC * SHH)
/* 反向工作区：dx / da / dtp 各一层 D，dq 一层 3D，dt2 一层 FF，另加 H 张 n×n */
#define BS_GBK (SHC * ((size_t)6 * SHD + SHF) + SHC * SHC * SHH)
/* 梯度总元素数，和 BS_WSTD 对齐，另外加上绑定词嵌入与位置表 */
#define BS_GTOT ((size_t)BS_WSTD + SHV * SHD + SHC * SHD)
#define BS_SZ_D  SHD
#define BS_SZ_F  SHF
#define BS_SZ_L  SHL
#define BS_SZ_Q  ((size_t)3 * SHD)

/* 标准层权重的元素总数（float 与 mem_fx 都是 4 字节，可共用同一段字节流）。 */
#define BS_WSTD (BS_SZ_L * (BS_SZ_D * 2 + BS_SZ_D * BS_SZ_Q + BS_SZ_Q + \
                  BS_SZ_D * BS_SZ_D + BS_SZ_D + BS_SZ_D * 2 + \
                  BS_SZ_D * BS_SZ_F + BS_SZ_F + BS_SZ_F * BS_SZ_D + \
                  BS_SZ_D) + BS_SZ_D * 2)

static float *bs_new(size_t n)
{
    float *p = (float *)calloc(n ? n : 1, sizeof(float));
    if (!p) { fprintf(stderr, "bp_std: oom %zu\n", n); exit(1); }
    return p;
}

static void bs_fill(float *p, size_t n, float s)
{
    size_t i;
    for (i = 0; i < n; i++)
        p[i] = ((float)rand() / (float)RAND_MAX * 2.0f - 1.0f) * s;
}

static void bs_set1(float *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) p[i] = 1.0f;
}

/*
 * 只前向的开关。全尺寸下梯度一块 990 MB（BS_GTOT 个 double），
 * 而算一次 nats 根本用不到它——实测那样的进程在 Windows 上 7 分钟只用了
 * 6 秒 CPU、工作集 10 GB，时间全花在换页上。关掉它，前向就只占权重那点内存。
 * 关掉之后 bps_back / bps_apply 会因为梯度块是空的而直接报错，不会静默算错。
 */
static int bs_fwd_only;
/* 只取隐状态、不算词表分数。词表那一步是 50257×768 次点积，一拍近四千万次
 * 乘加——而行为侧要的只是末位隐状态，分数一个都用不上。由 bp_forward_n
 * 打开，整表打分的程序照旧关着。 */
static int bs_skip_logits;

void bps_set_fwd_only(int on)
{
    bs_fwd_only = on ? 1 : 0;
}

static void bs_alloc(void)
{
#ifndef BP_DEVICE
    /* 主机侧：表按编译档名铺一遍（幂等），标准层的尺寸都从它拿。 */
    ae_shape_rt_init();
#endif
    if (bs_ln1w) {
        /* 权重已经就位，只缺成熟度表（老档读进来后补它）：单独补，别整块重建。 */
        if (!bs_mat) {
            bs_mat = (unsigned char *)calloc((size_t)BS_GTOT, 1);
            if (!bs_mat) { fprintf(stderr, "bp_std: oom mat\n"); exit(1); }
        }
        return;
    }
    bs_ln1w = bs_new(BS_SZ_L * BS_SZ_D); bs_ln1b = bs_new(BS_SZ_L * BS_SZ_D);
    bs_aw   = bs_new(BS_SZ_L * BS_SZ_D * BS_SZ_Q);
    bs_wo   = bs_new(BS_SZ_L * BS_SZ_D * BS_SZ_D);
    bs_ab   = bs_new(BS_SZ_L * BS_SZ_Q);
    bs_aob  = bs_new(BS_SZ_L * BS_SZ_D);
    bs_ln2w = bs_new(BS_SZ_L * BS_SZ_D); bs_ln2b = bs_new(BS_SZ_L * BS_SZ_D);
    bs_fw   = bs_new(BS_SZ_L * BS_SZ_D * BS_SZ_F);
    bs_fb   = bs_new(BS_SZ_L * BS_SZ_F);
    bs_pw   = bs_new(BS_SZ_L * BS_SZ_F * BS_SZ_D);
    bs_pb   = bs_new(BS_SZ_L * BS_SZ_D);
    bs_lnfw = bs_new(BS_SZ_D); bs_lnfb = bs_new(BS_SZ_D);
    bs_wte  = bs_new(SHV * SHD);
    bs_wpe  = bs_new(SHC * SHD);
    /* 成熟度与梯度同序同长：一格一字节，全零起步 = 每一格都最软。 */
    bs_mat = (unsigned char *)calloc((size_t)BS_GTOT, 1);
    if (!bs_mat) { fprintf(stderr, "bp_std: oom mat\n"); exit(1); }
    /*
     * 工作区：x / a / qkv(3D) / att(H 张 n·n) / o / h(FF) / t(FF)。
     * 列数是 7D + 2FF —— t 和 h 各占一段 FF，少算一段就会越界写后面的梯度块。
     */
    bs_act  = (double *)calloc((size_t)BP_CTX * (BS_SZ_D * 7 + BS_SZ_F * 2) +
                               (size_t)BP_CTX * BP_CTX * BP_HEAD, sizeof(double));
    if (!bs_act) { fprintf(stderr, "bp_std: oom act\n"); exit(1); }
    /* gpt2 的初值：权重 U(-0.02, 0.02)，LayerNorm 权重 1、偏置 0 */
    bs_fill(bs_aw, BS_SZ_L * BS_SZ_D * BS_SZ_Q, 0.02f);
    bs_fill(bs_wo, BS_SZ_L * BS_SZ_D * BS_SZ_D, 0.02f);
    bs_fill(bs_fw, BS_SZ_L * BS_SZ_D * BS_SZ_F, 0.02f);
    bs_fill(bs_fb, BS_SZ_L * BS_SZ_F, 0.02f);
    bs_fill(bs_pw, BS_SZ_L * BS_SZ_F * BS_SZ_D, 0.02f);
    bs_fill(bs_pb, BS_SZ_L * BS_SZ_D, 0.02f);
    bs_set1(bs_ln1w, BS_SZ_L * BS_SZ_D);
    bs_set1(bs_ln2w, BS_SZ_L * BS_SZ_D);
    bs_set1(bs_lnfw, BS_SZ_D);
    bs_fill(bs_wte, (size_t)BP_OUT * BP_EMB, 0.02f);
    bs_fill(bs_wpe, (size_t)BP_CTX * BP_EMB, 0.01f);
    /* 梯度和前向缓存：一整块切开，顺序只在自己手里，不与落盘格式绑定 */
    if (bs_fwd_only) {
        /*
         * 只前向：梯度块不建。这几张指针留空，反向与更新一碰就会报错，
         * 不会拿空指针算出一份看起来正常的数。
         */
        bs_groot = NULL;
        g_ln1w = g_ln1b = g_aw = g_ab = g_aob = g_wo = NULL;
        g_ln2w = g_ln2b = g_fw = g_fb = g_pw = g_pb = NULL;
        g_lnfw = g_lnfb = g_wte = g_wpe = NULL;
    } else {
        size_t o = 0;
        double *g = (double *)calloc(BS_GTOT, sizeof(double));
        if (!g) { fprintf(stderr, "bp_std: oom grad\n"); exit(1); }
        bs_groot = g;
        g_ln1w = g + o; o += BS_SZ_L * BS_SZ_D;
        g_ln1b = g + o; o += BS_SZ_L * BS_SZ_D;
        g_aw   = g + o; o += BS_SZ_L * BS_SZ_D * BS_SZ_Q;
        g_ab   = g + o; o += BS_SZ_L * BS_SZ_Q;
        g_aob  = g + o; o += BS_SZ_L * BS_SZ_D;
        g_wo   = g + o; o += BS_SZ_L * BS_SZ_D * BS_SZ_D;
        g_ln2w = g + o; o += BS_SZ_L * BS_SZ_D;
        g_ln2b = g + o; o += BS_SZ_L * BS_SZ_D;
        g_fw   = g + o; o += BS_SZ_L * BS_SZ_D * BS_SZ_F;
        g_fb   = g + o; o += BS_SZ_L * BS_SZ_F;
        g_pw   = g + o; o += BS_SZ_L * BS_SZ_F * BS_SZ_D;
        g_pb   = g + o; o += BS_SZ_L * BS_SZ_D;
        g_lnfw = g + o; o += BS_SZ_D;
        g_lnfb = g + o; o += BS_SZ_D;
        g_wte  = g + o; o += (size_t)BP_OUT * BP_EMB;
        g_wpe  = g + o; o += (size_t)BP_CTX * BP_EMB;
        if (o != BS_GTOT) { fprintf(stderr, "bp_std: grad size %zu != %zu\n", o, BS_GTOT); exit(1); }
    }
    /*
     * 多开一槽：最后一层输出（LNf 之前）也要留一份，LNf 是原地改写。
     * 只前向的核不建它：这一块是给反向读中间量用的，前向里每一层那几段
     * 回写（x/a/qkv/o/FF 各一份，一拍十几 MB 纯搬运）全都白做。
     * 各处的 if (bs_gtmp) 本来就当它是"训练才有"，这里留空即是跳过。
     */
    bs_gtmp = bs_fwd_only ? NULL
                          : (double *)calloc(((size_t)BS_SZ_L + 1) * BS_GRSZ,
                                             sizeof(double));
    if (!bs_gtmp && !bs_fwd_only) { fprintf(stderr, "bp_std: oom tmp\n"); exit(1); }
    bs_gbk = (double *)calloc(BS_GBK, sizeof(double));
    if (!bs_gbk) { fprintf(stderr, "bp_std: oom bk\n"); exit(1); }
    bs_logit = (double *)calloc((size_t)BP_OUT, sizeof(double));
    if (!bs_logit) { fprintf(stderr, "bp_std: oom logit\n"); exit(1); }
    bs_glg = (double *)calloc((size_t)BP_CTX * (size_t)BP_OUT, sizeof(double));
    bs_glm = (double *)calloc((size_t)BP_CTX, sizeof(double));
    bs_gls = (double *)calloc((size_t)BP_CTX, sizeof(double));
    bs_glo = (double *)calloc((size_t)BP_CTX, sizeof(double));
    bs_glt = (int *)calloc((size_t)BP_CTX, sizeof(int));
    if (!bs_glg || !bs_glm || !bs_gls || !bs_glo || !bs_glt) {
        fprintf(stderr, "bp_std: oom logit grid\n");
        exit(1);
    }
}

/* 落盘的 Q20 定点 → 标准层的 float 表（读档之后调一次）。 */
static void bps_from_q20(void)
{
    const double q20 = 1048576.0;
    size_t k, nte = (size_t)BP_OUT * BP_EMB, npe = (size_t)BP_CTX * BP_EMB;

    if (!bs_wte) return;
    if (bpe)
        for (k = 0; k < nte; k++) bs_wte[k] = (float)((double)bpe[k] / q20);
    if (bppos)
        for (k = 0; k < npe; k++) bs_wpe[k] = (float)((double)bppos[k] / q20);
}

/* float 表 → Q20 定点（落盘与导出之前调一次，保证两边一致）。 */
static void bps_to_q20(void)
{
    const double q20 = 1048576.0;
    size_t k, nte = (size_t)BP_OUT * BP_EMB, npe = (size_t)BP_CTX * BP_EMB;

    if (!bs_wte) return;
    if (bpe)
        for (k = 0; k < nte; k++)
            bpe[k] = (mem_fx)((double)bs_wte[k] * q20);
    if (bppos)
        for (k = 0; k < npe; k++)
            bppos[k] = (mem_fx)((double)bs_wpe[k] * q20);
}

static void bs_lnorm(double *v, int n, const float *w, const float *b)
{
    const int D = (int)BP_EMB;
    int i, d;
    for (i = 0; i < n; i++) {
        double *r = v + (size_t)i * D;
        double mu = 0.0, var = 0.0, inv;
        for (d = 0; d < D; d++) mu += r[d];
        mu /= (double)D;
        for (d = 0; d < D; d++) { double t = r[d] - mu; var += t * t; }
        var /= (double)D;
        inv = 1.0 / sqrt(var + 1e-5);
        for (d = 0; d < D; d++)
            r[d] = (r[d] - mu) * inv * (double)w[d] + (double)b[d];
    }
}

static double bs_gelu(double v)
{
    /*
     * tanh 走 float 版：这一层的输入本来就是 float 权重算出来的，
     * 七位有效数字够用；双精度 tanh 慢一倍多，而一拍要算六十多万次
     * （十二层 × 18 位 × 3072 隐宽），实测这里曾是整拍的第二大开销。
     */
    return 0.5 * v * (1.0 + (double)tanhf((float)(0.7978845608028654 *
                     (v + 0.044715 * v * v * v))));
}

/* (in, out) 的稠密乘：a 是 n 行 IN 列，W 是 IN×OUT，o 是 n 行 OUT 列 */
#define BS_MM_COL 256

static void bs_mm(const double *a, int n, const float *W, int IN, int OUT,
                  double *o)
{
    int i, d, u, ub;

    for (i = 0; i < n; i++) {
        double *oi = o + (size_t)i * OUT;

        for (u = 0; u < OUT; u++)
            oi[u] = 0.0;
    }
    /*
     * 按输出的列块并行，块内先走输入维、再走块里那 256 列。
     * 三件事叠在一起才够快：
     *   1 权重全拍只读一遍。原来是样本行在外层，W 被 18 个样本各整扫一次，
     *     四百多 MB 的权重一拍要读九 GB，内存带宽直接见底——实测每拍 141 ms
     *     里有八成是这么等掉的。
     *   2 块内 W 的一行是连续 1 KB，顺序流，缓存吃得下；按输出列扫的写法
     *     每推一列跳 OUT 个 float，一步 12 KB，一条缓存行也用不上几次。
     *   3 列块之间互不重叠，各线程写各自的输出列，不需要任何同步。
     * 累加器 o 是 n 行小表（最宽一层也才 440 KB），按行跨步复用，落在 L2。
     */
#ifdef _OPENMP
#pragma omp parallel for schedule(static) private(ub, d, u, i)
#endif
    for (ub = 0; ub < OUT; ub += BS_MM_COL) {
        int hi = ub + BS_MM_COL < OUT ? ub + BS_MM_COL : OUT;

        for (d = 0; d < IN; d++) {
            const float *wr = W + (size_t)d * OUT;

            for (u = ub; u < hi; u++) {
                const double wv = (double)wr[u];

                for (i = 0; i < n; i++)
                    o[(size_t)i * OUT + u] += a[(size_t)i * IN + d] * wv;
            }
        }
    }
}

/*
 * 推理侧的转置权重：布局按 [层][出][入] 重排。
 * 这样外层走输出，每个输出的权重是连续 IN 个 float——整份权重一拍只读一遍；
 * 输入那 n 行（行为侧就 18 行）常驻 L1，同一行的十八个乘加共享一次读。
 * 上面的 bs_mm 是给训练侧用的：那里权重每步都在动，重建转置不值当。
 * 只前向的核（driver 的 --lang）才建这份，内存约与权重同量。
 */
static float *bs_awt, *bs_wot, *bs_fwt, *bs_pwt;
static int bs_tr_on;

static float *bs_tr_make(const float *W, int L, int IN, int OUT)
{
    size_t lay = (size_t)IN * (size_t)OUT, l, a, b;
    float *T;

    if (!W || !lay)
        return NULL;
    T = (float *)malloc(lay * (size_t)L * sizeof(float));
    if (!T)
        return NULL;
    for (l = 0; l < (size_t)L; l++) {
        const float *src = W + l * lay;
        float *dst = T + l * lay;

        for (a = 0; a < (size_t)IN; a++)
            for (b = 0; b < (size_t)OUT; b++)
                dst[b * (size_t)IN + a] = src[a * (size_t)OUT + b];
    }
    return T;
}

static void bs_mm_tr_build(void)
{
    if (bs_tr_on || !bs_fwd_only)
        return;
    /* 注意：BS_SZ_Q 本身就是 3·D（2304），不是"头数"那种 3，别再乘一遍。 */
    bs_awt = bs_tr_make(bs_aw, (int)BS_SZ_L, (int)BS_SZ_D, (int)BS_SZ_Q);
    bs_wot = bs_tr_make(bs_wo, (int)BS_SZ_L, (int)BS_SZ_D, (int)BS_SZ_D);
    bs_fwt = bs_tr_make(bs_fw, (int)BS_SZ_L, (int)BS_SZ_D, (int)BS_SZ_F);
    bs_pwt = bs_tr_make(bs_pw, (int)BS_SZ_L, (int)BS_SZ_F, (int)BS_SZ_D);
    if (bs_awt && bs_wot && bs_fwt && bs_pwt) {
        bs_tr_on = 1;
        fprintf(stderr, "bp_std: 转置权重就位（一拍只读一遍）\n");
    } else {
        fprintf(stderr, "bp_std: 转置权重建不起来，回落到逐列扫\n");
    }
}

/* 用转置权重做这一乘：输出外层、输入内层，输出只写一次，权重只读一遍。 */
static void bs_mmt(const double *a, int n, const float *T, int IN, int OUT,
                   double *o)
{
    int i, d, u;

#ifdef _OPENMP
#pragma omp parallel for schedule(static) private(u, d, i)
#endif
    for (u = 0; u < OUT; u++) {
        const float *wu = T + (size_t)u * (size_t)IN;

        for (i = 0; i < n; i++) {
            const double *ai = a + (size_t)i * (size_t)IN;
            double s = 0.0;

            for (d = 0; d < IN; d++)
                s += ai[d] * (double)wu[d];
            o[(size_t)i * (size_t)OUT + (size_t)u] = s;
        }
    }
}

/* 一处分派：转置表在就用它，不在就回落到原来那版。 */
static void bs_mm_l(const double *a, int n, const float *W, const float *T,
                    int IN, int OUT, double *o)
{
    if (T && n > 0 && n <= (int)BP_CTX)
        bs_mmt(a, n, T, IN, OUT, o);
    else
        bs_mm(a, n, W, IN, OUT, o);
}

/*
 * 一次前向只算 base 那一位往前的 causal 窗，取末位分数。
 * 输入直接复用 bpxw（bpe + bppos 的 Q20 结果），所以与老路径共用同一张
 * 词嵌入表和位置表——换的是隐层，不是语言。
 */
static void bps_run(int base, const unsigned short *ctx)
{
    const int D = (int)SHD;
    const int FF = (int)SHF;
    const int H = (int)SHH;
    const int HD = D / H;                /* 每头维数，gpt2-small 是 64 */
    const double scale = 1.0 / sqrt((double)HD);
    int n = base + 1, l, i, j, d, f, hh, a0;
    double *x, *a, *qkv, *att, *o, *h, *t;
    double *rg, *rgx, *rga1, *rgq, *rgo, *rgm, *rg2, *rghp, *rgh, *rgat;

    if (n < 1) n = 1;
    if (n > (int)SHC) n = (int)SHC;
    bs_alloc();
    /* 只前向的核：权重就位后建一次转置表，之后每拍都走那版乘法。 */
    if (bs_fwd_only && !bs_tr_on)
        bs_mm_tr_build();

    x   = bs_act;
    a   = x + (size_t)n * D;
    qkv = a + (size_t)n * D;
    att = qkv + (size_t)n * (size_t)D * 3;
    o   = att + (size_t)n * n * H;
    h   = o + (size_t)n * D;
    t   = h + (size_t)n * FF;

    /* 训练/前向读 float 表；只有老推理路径（没有 ctx）才退回 bpxw 的 Q20 结果。 */
    for (i = 0; i < n; i++)
        for (d = 0; d < D; d++)
            x[(size_t)i * D + d] = ctx
                ? ((double)bs_wte[(size_t)ctx[i] * D + d] +
                   (double)bs_wpe[(size_t)i * D + d])
                : (double)bpxw[(size_t)i * D + d] / 1048576.0;

    for (l = 0; l < (int)BS_SZ_L; l++) {
        const float *ln1w = bs_ln1w + (size_t)l * D;
        /*
         * 反向缓存：只有训练侧才立 bs_gtmp。推理时不进这一段，
         * 免得每步白白多写 19 MB。
         */
        if (bs_gtmp) {
            rg   = bs_gtmp + (size_t)l * BS_GRSZ;
            rgx  = rg;
            rga1 = rgx  + (size_t)n * D;
            rgq  = rga1 + (size_t)n * D;
            rgo  = rgq  + (size_t)n * 3 * D;
            rgm  = rgo  + (size_t)n * D;
            rg2  = rgm  + (size_t)n * D;
            rghp = rg2  + (size_t)n * D;
            rgh  = rghp + (size_t)n * FF;
            rgat = rgh  + (size_t)n * FF;
            for (i = 0; i < n; i++)
                for (d = 0; d < D; d++)
                    rgx[(size_t)i * D + d] = x[(size_t)i * D + d];
        }
        const float *ln1b = bs_ln1b + (size_t)l * D;
        const float *W    = bs_aw   + (size_t)l * D * 3 * D;
        const float *Wo   = bs_wo   + (size_t)l * D * D;
        const float *ab   = bs_ab   + (size_t)l * 3 * D;
        const float *aob  = bs_aob  + (size_t)l * D;
        const float *ln2w = bs_ln2w + (size_t)l * D;
        const float *ln2b = bs_ln2b + (size_t)l * D;
        const float *Wf   = bs_fw   + (size_t)l * D * FF;
        const float *bf   = bs_fb   + (size_t)l * FF;
        const float *Wp   = bs_pw   + (size_t)l * FF * D;
        const float *pb   = bs_pb   + (size_t)l * D;
        /* 同一个“层偏移”转到转置表上：只前向时走这四份，训练时它们是空的。 */
        const float *Wt3  = bs_awt  ? bs_awt + (size_t)l * D * 3 * D : NULL;
        const float *Wot  = bs_wot  ? bs_wot + (size_t)l * D * D     : NULL;
        const float *Wft  = bs_fwt  ? bs_fwt + (size_t)l * FF * D    : NULL;
        const float *Wpt  = bs_pwt  ? bs_pwt + (size_t)l * D * FF    : NULL;

        for (i = 0; i < n; i++)
            for (d = 0; d < D; d++) a[(size_t)i * D + d] = x[(size_t)i * D + d];
        bs_lnorm(a, n, ln1w, ln1b);
        if (bs_gtmp)
            for (i = 0; i < n; i++)
                for (d = 0; d < D; d++) rga1[(size_t)i * D + d] = a[(size_t)i * D + d];
        bs_mm_l(a, n, W, Wt3, D, 3 * D, qkv);
        for (i = 0; i < n; i++)
            for (d = 0; d < 3 * D; d++)
                qkv[(size_t)i * 3 * D + d] += (double)ab[d];
        if (bs_gtmp)
            for (i = 0; i < n; i++)
                for (d = 0; d < 3 * D; d++) rgq[(size_t)i * 3 * D + d] = qkv[(size_t)i * 3 * D + d];

        /* 多头注意力：q/k/v 各 D 维按 hd 切 H 份，每头一套自己的 n×n 权重。
           gpt2 的 c_attn 就是按这个切法分的，单头整宽等于算错。 */
        for (hh = 0; hh < H; hh++) {
            const int off = hh * HD;

            for (i = 0; i < n; i++) {
                const double *qi = qkv + (size_t)i * 3 * D + off;
                double mx = -1e30, sum = 0.0;

                for (j = 0; j <= i; j++) {
                    const double *kj = qkv + (size_t)j * 3 * D + D + off;
                    double s = 0.0;

                    for (d = 0; d < HD; d++) s += qi[d] * kj[d];
                    s *= scale;
                    att[((size_t)hh * n + i) * n + j] = s;
                    if (s > mx) mx = s;
                }
                for (j = 0; j <= i; j++) {
                    double e = exp(att[((size_t)hh * n + i) * n + j] - mx);

                    att[((size_t)hh * n + i) * n + j] = e;
                    sum += e;
                }
                for (j = 0; j <= i; j++) att[((size_t)hh * n + i) * n + j] /= sum;
                for (j = i + 1; j < n; j++) att[((size_t)hh * n + i) * n + j] = 0.0;
            }
        }
        if (bs_gtmp)
            for (i = 0; i < H * n * n; i++) rgat[i] = att[i];
        for (i = 0; i < n; i++) {
            double *oi = o + (size_t)i * D;

            for (d = 0; d < D; d++) oi[d] = 0.0;
        }
        for (hh = 0; hh < H; hh++) {
            const int off = hh * HD;

            for (i = 0; i < n; i++) {
                double *oi = o + (size_t)i * D + off;

                for (j = 0; j <= i; j++) {
                    const double *vj = qkv + (size_t)j * 3 * D + 2 * D + off;
                    double w = att[((size_t)hh * n + i) * n + j];

                    for (d = 0; d < HD; d++) oi[d] += w * vj[d];
                }
            }
        }
        if (bs_gtmp)
            for (i = 0; i < n; i++)
                for (d = 0; d < D; d++) rgo[(size_t)i * D + d] = o[(size_t)i * D + d];
        bs_mm_l(o, n, Wo, Wot, D, D, t);
        for (i = 0; i < n; i++)
            for (d = 0; d < D; d++)
                x[(size_t)i * D + d] += t[(size_t)i * D + d] + (double)aob[d];
        if (bs_gtmp)
            for (i = 0; i < n; i++)
                for (d = 0; d < D; d++) rgm[(size_t)i * D + d] = x[(size_t)i * D + d];

        for (i = 0; i < n; i++)
            for (d = 0; d < D; d++) a[(size_t)i * D + d] = x[(size_t)i * D + d];
        bs_lnorm(a, n, ln2w, ln2b);
        if (bs_gtmp)
            for (i = 0; i < n; i++)
                for (d = 0; d < D; d++) rg2[(size_t)i * D + d] = a[(size_t)i * D + d];
        bs_mm_l(a, n, Wf, Wft, D, FF, h);
        for (i = 0; i < n; i++)
            for (f = 0; f < FF; f++) {
                double u = h[(size_t)i * FF + f] + (double)bf[f];
                if (bs_gtmp) rghp[(size_t)i * FF + f] = u;
                h[(size_t)i * FF + f] = bs_gelu(u);
            }
        if (bs_gtmp)
            for (i = 0; i < n; i++)
                for (f = 0; f < FF; f++) rgh[(size_t)i * FF + f] = h[(size_t)i * FF + f];
        bs_mm_l(h, n, Wp, Wpt, FF, D, t);
        for (i = 0; i < n; i++)
            for (d = 0; d < D; d++)
                x[(size_t)i * D + d] += t[(size_t)i * D + d] + (double)pb[d];
    }

    if (bs_gtmp) {
        double *rf = bs_gtmp + (size_t)BS_SZ_L * BS_GRSZ;
        for (i = 0; i < n; i++)
            for (d = 0; d < D; d++) rf[(size_t)i * D + d] = x[(size_t)i * D + d];
    }
    bs_lnorm(x, n, bs_lnfw, bs_lnfb);

    /* 输出与词嵌入绑定：末位与整张 float 词嵌入点积，bpb2 不在标准键里，不参与 */
    {
        const double *xl = x + (size_t)(n - 1) * D;
        /* 末位隐状态留一份：行为侧读的是它，不是词表分数。 */
        for (d = 0; d < D; d++)
            bph[d] = (mem_fx)(long long)(xl[d] * 1048576.0);
        /*
         * 整表打分只给需要词表分数的调用；行为侧只要 bph，这一段整节跳过。
         * 一拍 50257 个点积、每个 768 维，近四千万次乘加，跳掉就是实打实省下的。
         */
        if (!bs_skip_logits) {
            for (f = 0; f < BP_OUT; f++) {
                const float *e = bs_wte + (size_t)f * D;
                double s = 0.0, q;
                for (d = 0; d < D; d++) s += xl[d] * (double)e[d];
                q = s * 1048576.0;
                if (q > 2147483000.0) q = 2147483000.0;
                if (q < -2147483000.0) q = -2147483000.0;
                bpl[f] = (mem_fx)(long long)(q >= 0 ? q + 0.5 : q - 0.5);
            }
        }
    }
}

/* ---------------- 标准层反向（主机侧，双精度记账） ---------------- */

/*
 * 这里的每一行都和 bps_run 一一对应：前向写下的中间量在 bs_gtmp 里，
 * 反向只读它，不重算前向。causal 遮罩在前向已经落进 att（上三角为 0），
 * softmax 反向顺着这个形状走就行，不需要再判断 j<=i。
 */

/* C = A@W 的梯度：dW += A^T@dC；dA = dC@W^T（dA 传 NULL 就跳过） */
static void bs_bp_mm(const double *A, int n, int IN, const float *W, int OUT,
                     const double *dC, double *dW, double *dA)
{
    int i, d, u;
    double g;

    /*
     * dW 按 out 列切给各线程：同一列只被一个线程写，跨步访存换掉累加冲突。
     * 若按行并行，dW[d*OUT+u] 会同时被多行写，得加原子操作，比串行还慢。
     */
#ifdef _OPENMP
#pragma omp parallel for schedule(static) private(i, d, u, g)
#endif
    for (u = 0; u < OUT; u++) {
        for (i = 0; i < n; i++) {
            const double *Ai = A + (size_t)i * IN;

            g = dC[(size_t)i * OUT + u];
            if (g == 0.0) continue;
            for (d = 0; d < IN; d++)
                dW[(size_t)d * OUT + u] += Ai[d] * g;
        }
    }
    if (!dA) return;
#ifdef _OPENMP
#pragma omp parallel for schedule(static) private(i, d, u, g)
#endif
    for (i = 0; i < n; i++) {
        const double *dCi = dC + (size_t)i * OUT;
        double *dAi = dA + (size_t)i * IN;

        for (d = 0; d < IN; d++) dAi[d] = 0.0;
        for (u = 0; u < OUT; u++) {
            g = dCi[u];
            if (g == 0.0) continue;
            for (d = 0; d < IN; d++)
                dAi[d] += g * (double)W[(size_t)d * OUT + u];
        }
    }
}

/* LayerNorm 反向：x 是 LN 的输入，dy 是输出梯度，dx 可传 NULL（只收参数梯度） */
static void bs_bp_ln(const double *x, const double *dy, int n,
                     const float *w, double *dw, double *db, double *dx)
{
    const int D = (int)BP_EMB;
    int i, d;
    double mu, var, inv, mx, s2, xh, dxh;

    for (i = 0; i < n; i++) {
        const double *xi = x + (size_t)i * D;
        const double *yi = dy + (size_t)i * D;

        mu = 0.0;
        for (d = 0; d < D; d++) mu += xi[d];
        mu /= (double)D;
        var = 0.0;
        for (d = 0; d < D; d++) { double t = xi[d] - mu; var += t * t; }
        var /= (double)D;
        inv = 1.0 / sqrt(var + 1e-5);
        mx = 0.0;
        s2 = 0.0;
        for (d = 0; d < D; d++) {
            xh = (xi[d] - mu) * inv;
            dxh = yi[d] * (double)w[d];
            dw[d] += yi[d] * xh;
            db[d] += yi[d];
            mx += dxh;
            s2 += dxh * xh;
        }
        if (!dx) continue;
        mx /= (double)D;
        s2 /= (double)D;
        for (d = 0; d < D; d++) {
            xh = (xi[d] - mu) * inv;
            dx[(size_t)i * D + d] = (yi[d] * (double)w[d] - mx - xh * s2) * inv;
        }
    }
}

/* tanh 版 gelu 的导数，必须和 bs_gelu 同一个近似，否则校验对不上 */
static double bs_gelu_d(double v)
{
    const double c = 0.7978845608028654;
    double t = tanh(c * (v + 0.044715 * v * v * v));

    return 0.5 * (1.0 + t) +
           0.5 * v * (1.0 - t * t) * c * (1.0 + 3.0 * 0.044715 * v * v);
}

/* 只前向拿一次交叉熵，给数值梯度校验用（不改任何权重）。
 * win 与 bps_back 同口径：0 = 只算末位，1 = 整窗平均。 */
static double bps_fwd_loss(const unsigned short *ctx, int base,
                           unsigned int target, int win)
{
    int f, i0, n = base + 1;
    double loss = 0.0;

    if (n < 1) n = 1;
    if (n > (int)BP_CTX) n = (int)BP_CTX;

    bp_put(ctx);
    bps_run(base, ctx);
    {
        const double inv_n = win ? 1.0 / (double)n : 1.0;

        for (i0 = (win ? 0 : n - 1); i0 < n; i0++) {
            int tgt = (i0 == n - 1) ? (int)target : (int)ctx[i0 + 1];
            double mx = -1e300, s = 0.0;

            bps_logits_row(i0, bs_logit);
            for (f = 0; f < BP_OUT; f++)
                if (bs_logit[f] > mx) mx = bs_logit[f];
            for (f = 0; f < BP_OUT; f++) s += exp(bs_logit[f] - mx);
            loss += ((mx + log(s)) - bs_logit[tgt]) * inv_n;
        }
    }
    return loss;
}

/*
 * 一步：前向 + 反向，梯度累加进 g_*（不清零，调用方自己按批清零）。
 * ctx 是这一窗的 token id，用来给词嵌入与位置表记账；
 * base 是"窗里第几位当末位"，与 bp_run 同口径。返回自然对数交叉熵。
 *
 * 只有末位那一行有题，但 causal 让它依赖整窗，所以梯度铺满 n 行。
 */
static double bps_back(const unsigned short *ctx, int base, unsigned int target,
                       int win)
{
    const int D = (int)BP_EMB, FF = (int)BP_FF, L = (int)BS_SZ_L;
    const int H = (int)BP_HEAD, HD = (int)BP_EMB / (int)BP_HEAD;
    const double q20 = 1048576.0;
    const double scale = 1.0 / sqrt((double)HD);
    int n = base + 1, l, i, j, d, f, c, hh;

    if (!bs_groot) {
        fprintf(stderr, "bps_back: 这一路是只前向（bps_set_fwd_only），没有梯度块\n");
        return 0.0;
    }
    double loss, mx, sum, s, gg;
    double *dx, *da, *dq, *dt2, *dtp, *dat, *xfin, *rgf;
    double *rg, *rgx, *rga1, *rgq, *rgo, *rgm, *rg2, *rghp, *rgh, *rgat;

    if (!bs_ln1w) bs_alloc();
    if (n < 1) n = 1;
    if (n > (int)BP_CTX) n = (int)BP_CTX;

    bp_put(ctx);                         /* 窗口必须先落地，否则前向读的是上一轮的 */
    bps_run(base, ctx);                       /* 顺手把中间量写进 bs_gtmp */
    xfin = bs_act;                       /* LNf 之后 */

    dx  = bs_gbk;
    da  = dx  + (size_t)BP_CTX * D;
    dq  = da  + (size_t)BP_CTX * D;
    dt2 = dq  + (size_t)BP_CTX * 3 * D;
    dtp = dt2 + (size_t)BP_CTX * FF;
    dat = dtp + (size_t)BP_CTX * D;

    /*
     * ---- 输出层：tied 词嵌入 ----
     * win=0：只有末位有题，给数值梯度校验用（与 bps_fwd_loss 同口径）。
     * win=1：整窗每个位置都有题（第 i 位预测 ctx[i+1]，末位预测 target），
     *        损失与梯度都按 n 取平均——不然一步只能学一个 token，CPU 上永远训不出来。
     */
    for (i = 0; i < n; i++)
        for (d = 0; d < D; d++) dx[(size_t)i * D + d] = 0.0;

    loss = 0.0;
    {
        const double inv_n = win ? 1.0 / (double)n : 1.0;
        int i0, start = win ? 0 : n - 1;

        /*
         * 第一段：整窗分数一次铺成 n×BP_OUT，每行留 max / sum / 目标 / 损失。
         * 第二段：按词表列并行反传，词嵌入梯度每列只归一个线程写；
         *         对 x 的梯度会冲突，所以每线程先记本地缓冲，最后并进 dx。
         */
#ifdef _OPENMP
#pragma omp parallel for schedule(dynamic, 1) private(i0, f)
#endif
        for (i0 = start; i0 < n; i0++) {
            double *row = bs_glg + (size_t)i0 * BP_OUT;
            double lmx = -1e300, lsum = 0.0;

            bps_logits_row_n(i0, row, 0);
            for (f = 0; f < BP_OUT; f++)
                if (row[f] > lmx) lmx = row[f];
            for (f = 0; f < BP_OUT; f++) lsum += exp(row[f] - lmx);
            bs_glm[i0] = lmx;
            bs_gls[i0] = lsum;
            bs_glt[i0] = (i0 == n - 1) ? (int)target : (int)ctx[i0 + 1];
            bs_glo[i0] = ((lmx + log(lsum)) - row[bs_glt[i0]]) * inv_n;
        }
        for (i0 = start; i0 < n; i0++) loss += bs_glo[i0];

#ifdef _OPENMP
#pragma omp parallel
#endif
        {
            double *ldx = (double *)calloc((size_t)n * D, sizeof(double));

            if (!ldx) {
                fprintf(stderr, "bp_std: oom ldx\n");
                exit(1);
            }
#ifdef _OPENMP
#pragma omp for schedule(static) private(i0, d, gg)
#endif
            for (f = 0; f < BP_OUT; f++) {
                double *grow = g_wte + (size_t)f * D;
                const float *e = bs_wte + (size_t)f * D;

                for (i0 = start; i0 < n; i0++) {
                    const double *row = bs_glg + (size_t)i0 * BP_OUT;
                    const double *xl = xfin + (size_t)i0 * D;
                    double gg = (exp(row[f] - bs_glm[i0]) / bs_gls[i0] -
                                 (f == bs_glt[i0] ? 1.0 : 0.0)) * inv_n;

                    if (gg == 0.0) continue;
                    for (d = 0; d < D; d++) {
                        grow[d] += gg * xl[d];
                        ldx[(size_t)i0 * D + d] += gg * (double)e[d];
                    }
                }
            }
#ifdef _OPENMP
#pragma omp critical
#endif
            for (i0 = start; i0 < n; i0++)
                for (d = 0; d < D; d++)
                    dx[(size_t)i0 * D + d] += ldx[(size_t)i0 * D + d];
            free(ldx);
        }
    }

    /* ---- 末层 LN ---- */
    rgf = bs_gtmp + (size_t)L * BS_GRSZ;
    bs_bp_ln(rgf, dx, n, bs_lnfw, g_lnfw, g_lnfb, dtp);
    for (i = 0; i < n; i++)
        for (d = 0; d < D; d++) dx[(size_t)i * D + d] = dtp[(size_t)i * D + d];

    /* ---- 逐层回传 ---- */
    for (l = L - 1; l >= 0; l--) {
        const float *ln1w  = bs_ln1w + (size_t)l * D;
        const float *ln2w  = bs_ln2w + (size_t)l * D;
        const float *W     = bs_aw   + (size_t)l * D * 3 * D;
        const float *Wo    = bs_wo   + (size_t)l * D * D;
        const float *Wf    = bs_fw   + (size_t)l * D * FF;
        const float *Wp    = bs_pw   + (size_t)l * FF * D;
        double *gaw  = g_aw  + (size_t)l * D * 3 * D;
        double *gwo  = g_wo  + (size_t)l * D * D;
        double *gfw  = g_fw  + (size_t)l * D * FF;
        double *gpw  = g_pw  + (size_t)l * FF * D;
        double *gaob = g_aob + (size_t)l * D;
        double *gpb  = g_pb  + (size_t)l * D;
        double *gfb  = g_fb  + (size_t)l * FF;
        double *gab  = g_ab  + (size_t)l * 3 * D;
        double *gln1w = g_ln1w + (size_t)l * D;
        double *gln1b = g_ln1b + (size_t)l * D;
        double *gln2w = g_ln2w + (size_t)l * D;
        double *gln2b = g_ln2b + (size_t)l * D;

        rg   = bs_gtmp + (size_t)l * BS_GRSZ;
        rgx  = rg;
        rga1 = rgx  + (size_t)n * D;
        rgq  = rga1 + (size_t)n * D;
        rgo  = rgq  + (size_t)n * 3 * D;
        rgm  = rgo  + (size_t)n * D;
        rg2  = rgm  + (size_t)n * D;
        rghp = rg2  + (size_t)n * D;
        rgh  = rghp + (size_t)n * FF;
        rgat = rgh  + (size_t)n * FF;

        /* ① 后一个残差：x_out = x_mid + t2 + pb */
        for (d = 0; d < D; d++) {
            s = 0.0;
            for (i = 0; i < n; i++) s += dx[(size_t)i * D + d];
            gpb[d] += s;
        }
        /* ② t2 = h @ Wp → dh 进 dt2 */
        bs_bp_mm(rgh, n, FF, Wp, D, dx, gpw, dt2);

        /* ③ gelu 反向：rghp 里存的是 u = h_pre + bf */
        for (i = 0; i < n; i++)
            for (f = 0; f < FF; f++) {
                gg = dt2[(size_t)i * FF + f] * bs_gelu_d(rghp[(size_t)i * FF + f]);
                dt2[(size_t)i * FF + f] = gg;
                gfb[f] += gg;
            }

        /* ④ h_pre = a2n @ Wf → da2n 进 da */
        bs_bp_mm(rg2, n, D, Wf, FF, dt2, gfw, da);

        /* ⑤ LN2 反向：输入是 x_mid（rgm），得到对 x_mid 的贡献 */
        bs_bp_ln(rgm, da, n, ln2w, gln2w, gln2b, dtp);
        for (i = 0; i < n; i++)
            for (d = 0; d < D; d++) dx[(size_t)i * D + d] += dtp[(size_t)i * D + d];

        /* ⑥ 前一个残差：x_mid = x_in + t1 + aob */
        for (d = 0; d < D; d++) {
            s = 0.0;
            for (i = 0; i < n; i++) s += dx[(size_t)i * D + d];
            gaob[d] += s;
        }
        /* ⑦ t1 = o @ Wo → do 进 dtp */
        bs_bp_mm(rgo, n, D, Wo, D, dx, gwo, dtp);

        /* ⑧ o = att @ v（逐头）：datt 进 dat，dv 直接落进 dq 的 v 段 */
        for (i = 0; i < n; i++)
            for (c = 0; c < 3 * D; c++) dq[(size_t)i * 3 * D + c] = 0.0;
        for (hh = 0; hh < H; hh++) {
            const int off = hh * HD;

            for (i = 0; i < n; i++)
                for (j = 0; j <= i; j++) {
                    s = 0.0;
                    for (d = 0; d < HD; d++)
                        s += dtp[(size_t)i * D + off + d] *
                             rgq[(size_t)j * 3 * D + 2 * D + off + d];
                    dat[((size_t)hh * n + i) * n + j] = s;
                }
            for (j = 0; j < n; j++)
                for (d = 0; d < HD; d++) {
                    s = 0.0;
                    for (i = j; i < n; i++)
                        s += rgat[((size_t)hh * n + i) * n + j] *
                             dtp[(size_t)i * D + off + d];
                    dq[(size_t)j * 3 * D + 2 * D + off + d] = s;
                }

            /* ⑨ softmax 反向（causal：j 只到 i），顺手把 scale 并进去 */
            for (i = 0; i < n; i++) {
                s = 0.0;
                for (j = 0; j <= i; j++)
                    s += rgat[((size_t)hh * n + i) * n + j] *
                         dat[((size_t)hh * n + i) * n + j];
                for (j = 0; j <= i; j++)
                    dat[((size_t)hh * n + i) * n + j] =
                        rgat[((size_t)hh * n + i) * n + j] *
                        (dat[((size_t)hh * n + i) * n + j] - s) * scale;
            }

            /* ⑩ dq / dk：q 在 0..HD-1，k 在 D..D+HD-1，v 在 2D..2D+HD-1 */
            for (i = 0; i < n; i++)
                for (d = 0; d < HD; d++) {
                    s = 0.0;
                    for (j = 0; j <= i; j++)
                        s += dat[((size_t)hh * n + i) * n + j] *
                             rgq[(size_t)j * 3 * D + D + off + d];
                    dq[(size_t)i * 3 * D + off + d] += s;
                }
            for (j = 0; j < n; j++)
                for (d = 0; d < HD; d++) {
                    s = 0.0;
                    for (i = j; i < n; i++)
                        s += dat[((size_t)hh * n + i) * n + j] *
                             rgq[(size_t)i * 3 * D + off + d];
                    dq[(size_t)j * 3 * D + D + off + d] += s;
                }
        }

        /* ⑪ qkv = a1 @ W + ab → da1 进 da */
        for (i = 0; i < n; i++)
            for (c = 0; c < 3 * D; c++) gab[c] += dq[(size_t)i * 3 * D + c];
        bs_bp_mm(rga1, n, D, W, 3 * D, dq, gaw, da);

        /* ⑫ LN1 反向：输入是层输入 rgx；x_in 的梯度 = 残差直通 + 经 LN1 的那份 */
        bs_bp_ln(rgx, da, n, ln1w, gln1w, gln1b, dtp);
        for (i = 0; i < n; i++)
            for (d = 0; d < D; d++)
                dx[(size_t)i * D + d] = dtp[(size_t)i * D + d] + dx[(size_t)i * D + d];
    }

    /* ---- 输入 = (bpe[ctx[i]] + bppos[i]) / BONE，两条表各拿一份梯度 ---- */
    for (i = 0; i < n; i++) {
        unsigned int tk = (unsigned int)ctx[i];
        double *gw, *gp;

        if (tk >= (unsigned int)BP_OUT) tk = 0;
        gw = g_wte + (size_t)tk * D;
        gp = g_wpe + (size_t)i * D;
        for (d = 0; d < D; d++) {
            gg = dx[(size_t)i * D + d];   /* 输入是 float 表，不再折 Q20 */
            gw[d] += gg;
            gp[d] += gg;
        }
    }
    return loss;
}

/* 训练器入口：清梯度、算一步、取梯度。 */
void bps_grad_zero(void)
{
    if (!bs_ln1w) bs_alloc();
    if (!bs_groot) return;   /* 只前向那一路没有梯度块，清零无从谈起 */
    memset(bs_groot, 0, BS_GTOT * sizeof(double));
}

/* 对照用：把几段梯度的开头打出来，和 PyTorch 的 autograd 比 */
void bpstd_print_grad(const unsigned short *ctx)
{
    size_t k = (size_t)ctx[0] * (size_t)BP_EMB;

    printf("[g] lnfw %.8e %.8e %.8e %.8e\n",
           g_lnfw[0], g_lnfw[1], g_lnfw[2], g_lnfw[3]);
    printf("[g] lnfb %.8e %.8e %.8e %.8e\n",
           g_lnfb[0], g_lnfb[1], g_lnfb[2], g_lnfb[3]);
    printf("[g] aw   %.8e %.8e %.8e %.8e\n",
           g_aw[0], g_aw[1], g_aw[2], g_aw[3]);
    printf("[g] wo   %.8e %.8e %.8e %.8e\n",
           g_wo[0], g_wo[1], g_wo[2], g_wo[3]);
    printf("[g] aob  %.8e %.8e %.8e %.8e\n",
           g_aob[0], g_aob[1], g_aob[2], g_aob[3]);
    printf("[g] fw   %.8e %.8e %.8e %.8e\n",
           g_fw[0], g_fw[1], g_fw[2], g_fw[3]);
    printf("[g] pw   %.8e %.8e %.8e %.8e\n",
           g_pw[0], g_pw[1], g_pw[2], g_pw[3]);
    printf("[g] wte  %.8e %.8e %.8e %.8e\n",
           g_wte[k + 0], g_wte[k + 1], g_wte[k + 2], g_wte[k + 3]);
    printf("[g] wpe  %.8e %.8e %.8e %.8e\n",
           g_wpe[0], g_wpe[1], g_wpe[2], g_wpe[3]);
}

/*
 * 只前向、不动权重，交出这一窗的平均交叉熵（nats）。
 * 用处是给"同一份权重在这一版二进制里是多少 nats"一个数——
 * 换个前向实现（比如搬到 GPU）就要拿它对齐，对不上就是搬错了。
 * win=1 与 std_train 的训练口径完全一致（整窗、内部 shift）。
 */
double bps_loss_window(const unsigned short *ctx, int base,
                       unsigned int target, int win)
{
    return bps_fwd_loss(ctx, base, target, win);
}

double bps_back_step(const unsigned short *ctx, int base, unsigned int target,
                     int win)
{
    return bps_back(ctx, base, target, win);
}

/*
 * 只前向，不要梯度：把第 base 位的 logits 以 float 交出去（没量化）。
 * 生成与别人侧核对都走这条；base 与 bp_run 同口径，窗里第几位当末位。
 */
int bps_forward(const unsigned short *ctx, int base, float *out, int cap)
{
    double *tmp;
    int i;

    if (!bs_ln1w) bs_alloc();
    if (!ctx || !out || cap < BP_OUT) return 0;
    if (base < 0) base = 0;
    if (base > (int)BP_CTX - 1) base = (int)BP_CTX - 1;
    tmp = (double *)malloc(sizeof(double) * (size_t)BP_OUT);
    if (!tmp) return 0;
    bp_put(ctx);
    bps_run(base, ctx);
    bps_logits_row(base, tmp);
    for (i = 0; i < BP_OUT; i++) out[i] = (float)tmp[i];
    free(tmp);
    return BP_OUT;
}

/*
 * 梯度更新：全局范数裁剪后做一步 SGD，写回 14 张 float 表与两张 Q20 表。
 * 不用 Adam：词嵌入 1288 万个数，Adam 要再加两份 8 字节状态 ≈ 206 MB，
 * 而标准层每次前向本来就慢，先要的是"能降"，不是"降得快"。
 * bpe/bppos 是 Q20 定点，梯度是 double，折算回去要乘 q20 再取整。
 */
double bps_apply(double lr, double clip, int adv)
{
    const double q20 = 1048576.0;
    double ss = 0.0, sc;
    size_t k;

    (void)q20;
    if (!bs_ln1w) bs_alloc();
    if (!bs_mat) bs_alloc();
    if (!bs_mat) {
        fprintf(stderr, "bp_std: 成熟度表没建起来，拒绝更新\n");
        return 0.0;
    }
    if (!bs_groot) {
        fprintf(stderr, "bp_std: 这一路是只前向（bps_set_fwd_only），没有梯度块，拒绝更新\n");
        return 0.0;
    }
    for (k = 0; k < BS_GTOT; k++) ss += bs_groot[k] * bs_groot[k];
    ss = sqrt(ss);
    sc = (clip > 0.0 && ss > clip) ? clip / ss : 1.0;

    /*
     * 每张表各自一块内存，必须逐表更新，不能当成一整块连续写。
     *
     * 更新量与成熟度同一条式子：(255-m)/255 —— m=255 那一格这一批一步不动。
     * 记账跟更新在同一遍里做完，adv 是"这一批比基线好还是差"：
     *   adv > 0  有改进 → 被推过的格 m 涨一分（尝到甜头，变硬）
     *   adv < 0  退步了 → m 退一半（吃了亏，退回可塑；只硬不软就成了化石）
     *   adv = 0  不动账
     * "被推过"按这一批梯度非零判，与 apply_act.c 的 ACT_META_TRACE 同口径：
     * 只有真被推过的参数才记账，没沾过的不动它的成熟度。
     */
#define BS_APPLY(p, gp, n)                                              \
    do {                                                                \
        size_t _k;                                                      \
        unsigned char *_mp = bs_mat + (size_t)((gp) - bs_groot);        \
        for (_k = 0; _k < (size_t)(n); _k++) {                          \
            double _g = (gp)[_k];                                       \
            unsigned _m = (unsigned)_mp[_k];                            \
            if (_g != 0.0 && _m < BS_MCAP)                              \
                (p)[_k] -= (float)(lr * sc * _g *                        \
                                  (double)(BS_MCAP - _m) / BS_MCAP);    \
            if (_g != 0.0) {                                            \
                if (adv > 0) {                                          \
                    if (_mp[_k] < BS_MCAP) _mp[_k]++;                   \
                } else if (adv < 0) {                                   \
                    _mp[_k] = (unsigned char)(_mp[_k] >> 1);            \
                }                                                       \
            }                                                           \
        }                                                               \
    } while (0)
    BS_APPLY(bs_ln1w, g_ln1w, BS_SZ_L * BS_SZ_D);
    BS_APPLY(bs_ln1b, g_ln1b, BS_SZ_L * BS_SZ_D);
    BS_APPLY(bs_aw,   g_aw,   BS_SZ_L * BS_SZ_D * BS_SZ_Q);
    BS_APPLY(bs_ab,   g_ab,   BS_SZ_L * BS_SZ_Q);
    BS_APPLY(bs_aob,  g_aob,  BS_SZ_L * BS_SZ_D);
    BS_APPLY(bs_wo,   g_wo,   BS_SZ_L * BS_SZ_D * BS_SZ_D);
    BS_APPLY(bs_ln2w, g_ln2w, BS_SZ_L * BS_SZ_D);
    BS_APPLY(bs_ln2b, g_ln2b, BS_SZ_L * BS_SZ_D);
    BS_APPLY(bs_fw,   g_fw,   BS_SZ_L * BS_SZ_D * BS_SZ_F);
    BS_APPLY(bs_fb,   g_fb,   BS_SZ_L * BS_SZ_F);
    BS_APPLY(bs_pw,   g_pw,   BS_SZ_L * BS_SZ_F * BS_SZ_D);
    BS_APPLY(bs_pb,   g_pb,   BS_SZ_L * BS_SZ_D);
    BS_APPLY(bs_lnfw, g_lnfw, BS_SZ_D);
    BS_APPLY(bs_lnfb, g_lnfb, BS_SZ_D);
    BS_APPLY(bs_wte,  g_wte,  (size_t)BP_OUT * BP_EMB);
    BS_APPLY(bs_wpe,  g_wpe,  (size_t)BP_CTX * BP_EMB);
#undef BS_APPLY

    /* 落盘用的是 Q20 那一份，训练完立刻同步过去，免得存档比自己晚一步。 */
    bps_to_q20();
    bpstep++;           /* 一步 = 权重重写一次；落盘头里的 step 靠这个计数 */
    return ss;
}

/*
 * 数值梯度校验：对每张表挑几个元素做中心差分，与反向结果比。
 * 只在小配置下跑（-DBP_VOCAB=16 -DATT_DIM=8 -DBP_LAYER=2 -DATT_CTX=4）：
 * 全尺寸时一次前向就要几百毫秒，校验要跑几百次，不现实。
 * 返回最大相对误差；detail 里写最差的那一条。
 */
typedef struct { const char *nm; float *w; double *g; size_t n; } bs_tbl_t;

double bpstd_gradcheck(const unsigned short *ctx, int base, unsigned int target,
                       int per_tbl, double eps, char *detail, int dcap)
{
    bs_tbl_t T[16];
    int nt = 0, t, k;
    double worst = 0.0;

    if (!bs_ln1w) bs_alloc();
    if (per_tbl < 1) per_tbl = 1;
    if (detail && dcap > 1) detail[0] = 0;

#define BS_TB(nm_, w_, g_, n_)                                  \
    do {                                                        \
        T[nt].nm = (nm_); T[nt].w = (w_); T[nt].g = (g_);       \
        T[nt].n = (n_); nt++;                                   \
    } while (0)
    BS_TB("ln1w", bs_ln1w, g_ln1w, BS_SZ_L * BS_SZ_D);
    BS_TB("ln1b", bs_ln1b, g_ln1b, BS_SZ_L * BS_SZ_D);
    BS_TB("aw",   bs_aw,   g_aw,   BS_SZ_L * BS_SZ_D * BS_SZ_Q);
    BS_TB("ab",   bs_ab,   g_ab,   BS_SZ_L * BS_SZ_Q);
    BS_TB("aob",  bs_aob,  g_aob,  BS_SZ_L * BS_SZ_D);
    BS_TB("wo",   bs_wo,   g_wo,   BS_SZ_L * BS_SZ_D * BS_SZ_D);
    BS_TB("ln2w", bs_ln2w, g_ln2w, BS_SZ_L * BS_SZ_D);
    BS_TB("ln2b", bs_ln2b, g_ln2b, BS_SZ_L * BS_SZ_D);
    BS_TB("fw",   bs_fw,   g_fw,   BS_SZ_L * BS_SZ_D * BS_SZ_F);
    BS_TB("fb",   bs_fb,   g_fb,   BS_SZ_L * BS_SZ_F);
    BS_TB("pw",   bs_pw,   g_pw,   BS_SZ_L * BS_SZ_F * BS_SZ_D);
    BS_TB("pb",   bs_pb,   g_pb,   BS_SZ_L * BS_SZ_D);
    BS_TB("lnfw", bs_lnfw, g_lnfw, BS_SZ_D);
    BS_TB("lnfb", bs_lnfb, g_lnfb, BS_SZ_D);
#undef BS_TB

    bps_grad_zero();
    (void)bps_back(ctx, base, target, 0);

    if (getenv("BS_GDBG")) {
        double a0 = bps_fwd_loss(ctx, base, target, 0);
        double a1 = bps_fwd_loss(ctx, base, target, 0);
        double a2;

        bs_aw[0] += 0.1f;
        a2 = bps_fwd_loss(ctx, base, target, 0);
        bs_aw[0] -= 0.1f;
        printf("[dbg] loss %.12f %.12f  aw[0]+0.1 -> %.12f\n", a0, a1, a2);
        printf("[dbg] bpe=%d bppos=%d ln1b0=%.6f ab0=%.6f aob0=%.6f aw0=%.6f\n",
               (int)bpe[(size_t)ctx[0] * BP_EMB], (int)bppos[0],
               (double)bs_ln1b[0], (double)bs_ab[0], (double)bs_aob[0],
               (double)bs_aw[0]);
        printf("[dbg] bpl[0..3]=%d %d %d %d\n",
               (int)bpl[0], (int)bpl[1], (int)bpl[2], (int)bpl[3]);
    }

    for (t = 0; t < nt; t++) {
        size_t n = T[t].n;
        double tw = 0.0;

        if (!n) continue;
        for (k = 0; k < per_tbl; k++) {
            size_t idx = ((size_t)(k + 1) * 7919u + 13u) % n;
            float orig = T[t].w[idx];
            double lp, lm, num, ana, rel;

            T[t].w[idx] = orig + (float)eps;
            lp = bps_fwd_loss(ctx, base, target, 0);
            T[t].w[idx] = orig - (float)eps;
            lm = bps_fwd_loss(ctx, base, target, 0);
            T[t].w[idx] = orig;
            num = (lp - lm) / (2.0 * eps);
            ana = T[t].g[idx];
            rel = fabs(num - ana) / (fabs(num) + fabs(ana) + 1e-12);
            if (rel > tw) tw = rel;
            if (getenv("BS_GDBG"))
                printf("    %-5s[%zu] num=%.6e ana=%.6e rel=%.3e\n",
                       T[t].nm, idx, num, ana, rel);
            if (rel > worst) {
                worst = rel;
                if (detail && dcap > 1)
                    snprintf(detail, (size_t)dcap, "%s[%zu] num=%.6e ana=%.6e",
                             T[t].nm, idx, num, ana);
            }
        }
        printf("  %-5s worst_rel=%.3e\n", T[t].nm, tw);
    }

    /* 词嵌入与位置表在标准层已经是 float，按 float 扰动；Q20 那份只是落盘表示 */
    {
        const double eq = 1e-3;

        for (k = 0; k < per_tbl; k++) {
            size_t idx = ((size_t)(k + 1) * 104729u + 7u) %
                         ((size_t)BP_OUT * BP_EMB);
            float orig = bs_wte[idx];
            double lp, lm, num, ana, rel;

            bs_wte[idx] = orig + (float)eq;
            lp = bps_fwd_loss(ctx, base, target, 0);
            bs_wte[idx] = orig - (float)eq;
            lm = bps_fwd_loss(ctx, base, target, 0);
            bs_wte[idx] = orig;
            num = (lp - lm) / (2.0 * eq);
            ana = g_wte[idx];
            rel = fabs(num - ana) / (fabs(num) + fabs(ana) + 1e-12);
            if (rel > worst) {
                worst = rel;
                if (detail && dcap > 1)
                    snprintf(detail, (size_t)dcap, "wte[%zu] num=%.6e ana=%.6e",
                             idx, num, ana);
            }
        }
        for (k = 0; k < per_tbl; k++) {
            size_t idx = ((size_t)(k + 1) * 65537u + 3u) %
                         ((size_t)BP_CTX * BP_EMB);
            float orig = bs_wpe[idx];
            double lp, lm, num, ana, rel;

            bs_wpe[idx] = orig + (float)eq;
            lp = bps_fwd_loss(ctx, base, target, 0);
            bs_wpe[idx] = orig - (float)eq;
            lm = bps_fwd_loss(ctx, base, target, 0);
            bs_wpe[idx] = orig;
            num = (lp - lm) / (2.0 * eq);
            ana = g_wpe[idx];
            rel = fabs(num - ana) / (fabs(num) + fabs(ana) + 1e-12);
            if (rel > worst) {
                worst = rel;
                if (detail && dcap > 1)
                    snprintf(detail, (size_t)dcap, "wpe[%zu] num=%.6e ana=%.6e",
                             idx, num, ana);
            }
        }
    }
    return worst;
}

/* ---------------- 导出：safetensors + config.json ---------------- */

static int bs_wr(FILE *f, const void *p, size_t n)
{
    return fwrite(p, 1, n, f) == n;
}

int bpstd_export(const char *dir)
{
    typedef struct { char nm[64]; int n0, n1; const void *src; int zero; int q20; } bt_t;
    /* 张量数 = 4 个全局 + 每层 12 个；按 BS_SZ_L 算，写死 128 装不进 12 层 */
    bt_t T[4 + BS_SZ_L * 12];
    int k = 0, l, i;
    char path[512];
    char *hdr;
    size_t hcap = 1 << 16, hlen = 0, off = 0, total = 0;
    FILE *f;

    if (!bs_ln1w) bs_alloc();
    bps_to_q20();   /* 档/导出都用 Q20 那份，先对齐再说 */

#ifdef _WIN32
    _mkdir(dir);
#else
    mkdir(dir, 0755);
#endif

#define BS_ADD(nm_, a_, b_, p_, z_, q_)                       \
    do {                                                      \
        snprintf(T[k].nm, sizeof(T[k].nm), "%s", (nm_));      \
        T[k].n0 = (a_); T[k].n1 = (b_); T[k].src = (p_);      \
        T[k].zero = (z_); T[k].q20 = (q_); k++;               \
    } while (0)

    BS_ADD("transformer.wte.weight", BP_OUT, (int)BP_EMB, bs_wte, 0, 0);
    BS_ADD("transformer.wpe.weight", BP_CTX, (int)BP_EMB, bs_wpe, 0, 0);

    for (l = 0; l < (int)BS_SZ_L; l++) {
        const int D = (int)BP_EMB, FF = (int)BP_FF;
        char nm[64];
        snprintf(nm, sizeof(nm), "h.%d.ln_1.weight", l);
        BS_ADD(nm, D, 0, bs_ln1w + (size_t)l * D, 0, 0);
        snprintf(nm, sizeof(nm), "h.%d.ln_1.bias", l);
        BS_ADD(nm, D, 0, bs_ln1b + (size_t)l * D, 0, 0);
        snprintf(nm, sizeof(nm), "h.%d.attn.c_attn.weight", l);
        BS_ADD(nm, D, 3 * D, bs_aw + (size_t)l * D * 3 * D, 0, 0);
        snprintf(nm, sizeof(nm), "h.%d.attn.c_attn.bias", l);
        BS_ADD(nm, 3 * D, 0, bs_ab + (size_t)l * 3 * D, 0, 0);
        snprintf(nm, sizeof(nm), "h.%d.attn.c_proj.weight", l);
        BS_ADD(nm, D, D, bs_wo + (size_t)l * D * D, 0, 0);
        snprintf(nm, sizeof(nm), "h.%d.attn.c_proj.bias", l);
        BS_ADD(nm, D, 0, bs_aob + (size_t)l * D, 0, 0);
        snprintf(nm, sizeof(nm), "h.%d.ln_2.weight", l);
        BS_ADD(nm, D, 0, bs_ln2w + (size_t)l * D, 0, 0);
        snprintf(nm, sizeof(nm), "h.%d.ln_2.bias", l);
        BS_ADD(nm, D, 0, bs_ln2b + (size_t)l * D, 0, 0);
        snprintf(nm, sizeof(nm), "h.%d.mlp.c_fc.weight", l);
        BS_ADD(nm, D, FF, bs_fw + (size_t)l * D * FF, 0, 0);
        snprintf(nm, sizeof(nm), "h.%d.mlp.c_fc.bias", l);
        BS_ADD(nm, FF, 0, bs_fb + (size_t)l * FF, 0, 0);
        snprintf(nm, sizeof(nm), "h.%d.mlp.c_proj.weight", l);
        BS_ADD(nm, FF, D, bs_pw + (size_t)l * FF * D, 0, 0);
        snprintf(nm, sizeof(nm), "h.%d.mlp.c_proj.bias", l);
        BS_ADD(nm, D, 0, bs_pb + (size_t)l * D, 0, 0);
    }
    BS_ADD("transformer.ln_f.weight", (int)BP_EMB, 0, bs_lnfw, 0, 0);
    BS_ADD("transformer.ln_f.bias", (int)BP_EMB, 0, bs_lnfb, 0, 0);
#undef BS_ADD

    hdr = (char *)calloc(hcap, 1);
    if (!hdr) return -1;
    hlen += (size_t)snprintf(hdr + hlen, hcap - hlen, "{");
    for (i = 0; i < k; i++) {
        size_t n = (size_t)T[i].n0 * (T[i].n1 ? T[i].n1 : 1);
        size_t bytes = n * sizeof(float);
        if (T[i].n1)
            hlen += (size_t)snprintf(hdr + hlen, hcap - hlen,
                "%s\"%s\":{\"dtype\":\"F32\",\"shape\":[%d,%d],\"data_offsets\":[%zu,%zu]}",
                i ? "," : "", T[i].nm, T[i].n0, T[i].n1, off, off + bytes);
        else
            hlen += (size_t)snprintf(hdr + hlen, hcap - hlen,
                "%s\"%s\":{\"dtype\":\"F32\",\"shape\":[%d],\"data_offsets\":[%zu,%zu]}",
                i ? "," : "", T[i].nm, T[i].n0, off, off + bytes);
        off += bytes;
        total += bytes;
    }
    hlen += (size_t)snprintf(hdr + hlen, hcap - hlen,
        ",\"__metadata__\":{\"format\":\"pt\"}}");
    while (hlen % 8) hdr[hlen++] = ' ';

    snprintf(path, sizeof(path), "%s/model.safetensors", dir);
    f = fopen(path, "wb");
    if (!f) { free(hdr); return -2; }
    {
        unsigned long long hl = (unsigned long long)hlen;
        bs_wr(f, &hl, 8);
        bs_wr(f, hdr, hlen);
    }
    free(hdr);
    for (i = 0; i < k; i++) {
        size_t n = (size_t)T[i].n0 * (T[i].n1 ? T[i].n1 : 1);
        size_t j;
        if (T[i].zero || !T[i].src) {
            float z = 0.0f;
            for (j = 0; j < n; j++) bs_wr(f, &z, sizeof(z));
        } else if (T[i].q20) {
            const mem_fx *p = (const mem_fx *)T[i].src;
            for (j = 0; j < n; j++) {
                float v = (float)((double)p[j] / 1048576.0);
                bs_wr(f, &v, sizeof(v));
            }
        } else {
            bs_wr(f, T[i].src, n * sizeof(float));
        }
    }
    fclose(f);

    snprintf(path, sizeof(path), "%s/config.json", dir);
    f = fopen(path, "wb");
    if (!f) return -3;
    {
        char cfg[1024];
        int cl = snprintf(cfg, sizeof(cfg),
            "{\n"
            "  \"model_type\": \"gpt2\",\n"
            "  \"architectures\": [\"GPT2LMHeadModel\"],\n"
            "  \"vocab_size\": %d,\n"
            "  \"n_positions\": %d,\n"
            "  \"n_ctx\": %d,\n"
            "  \"n_embd\": %d,\n"
            "  \"n_layer\": %d,\n"
            "  \"n_head\": %d,\n"
            "  \"n_inner\": %d,\n"
            "  \"activation_function\": \"gelu_new\",\n"
            "  \"layer_norm_epsilon\": 1e-05,\n"
            "  \"tie_word_embeddings\": true,\n"
            "  \"eos_token_id\": %d,\n"
            "  \"bos_token_id\": %d,\n"
            "  \"_aevum\": {\"origin\": \"c-bp-std\", \"hid\": %d, \"ff\": %d, \"layers\": %d, \"heads\": %d,\n"
            "             \"subcore\": \"bpcvk/bpcfw/bpcn/bpcs\", \"bias2\": \"bpb2\"}\n"
            "}\n",
            BP_OUT, BP_CTX, BP_CTX, (int)BP_EMB, (int)BP_LAYER, (int)BP_HEAD, (int)BP_FF,
            BP_OUT - 1, BP_OUT - 1,
            (int)BP_EMB, (int)BP_FF, (int)BP_LAYER, (int)BP_HEAD);
        bs_wr(f, cfg, (size_t)cl);
    }
    fclose(f);

    fprintf(stderr, "bp_std export: %d tensors, %zu bytes -> %s\n", k, total, dir);
    return 0;
}

/* 把分词器一起放进导出目录：别人 AutoTokenizer.from_pretrained(那个目录) 就能用。 */
static int bs_copy_file(const char *dst, const char *src)
{
    FILE *in = fopen(src, "rb"), *out;
    char buf[65536];
    size_t n;

    if (!in) return -1;
    out = fopen(dst, "wb");
    if (!out) { fclose(in); return -2; }
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) { fclose(in); fclose(out); return -3; }
    }
    fclose(in);
    fclose(out);
    return 0;
}

/* 从 tokenizer.json 的 added_tokens 里读 <|endoftext|> 的编号；读不到返回 -1。 */
static int bs_tok_eos(const char *path)
{
    FILE *f;
    long n;
    char *b;
    const char *p;
    int id = -1;

    if (!path) return -1;
    f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    n = ftell(f);
    if (n <= 0 || n > (1L << 26)) { fclose(f); return -1; }
    rewind(f);
    b = (char *)malloc((size_t)n + 1);
    if (!b) { fclose(f); return -1; }
    if (fread(b, 1, (size_t)n, f) != (size_t)n) {
        free(b);
        fclose(f);
        return -1;
    }
    fclose(f);
    b[n] = 0;
    p = strstr(b, "<|endoftext|>");
    if (p) {
        const char *q = p;

        while (q > b + 5) {
            q--;
            if (!strncmp(q, "\"id\":", 5)) { id = atoi(q + 5); break; }
        }
    }
    free(b);
    return id;
}

/* 把 config.json 里 eos/bos 两行改成实际编号（长度按需挪动，不假定位数）。 */
static void bs_cfg_eos(const char *path, int eos)
{
    FILE *f = fopen(path, "rb");
    char buf[4096];
    long n;
    size_t len;
    int k;
    const char *keys[2] = { "\"eos_token_id\": ", "\"bos_token_id\": " };

    if (!f) return;
    n = (long)fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    if (n <= 0) return;
    buf[n] = 0;

    for (k = 0; k < 2; k++) {
        char *p = strstr(buf, keys[k]);
        char num[16];
        long oldlen, newlen;

        if (!p) continue;
        p += strlen(keys[k]);
        oldlen = 0;
        {
            char *q = p;

            while (*q >= '0' && *q <= '9') { q++; oldlen++; }
            if (strncmp(q, ",\n", 2) == 0 || *q == ',') { /* 保持分隔符原样 */ }
        }
        if (!oldlen) continue;
        snprintf(num, sizeof num, "%d", eos);
        newlen = (long)strlen(num);
        len = (size_t)n;
        if (newlen != oldlen) {
            memmove(p + newlen, p + oldlen, len - (size_t)(p - buf) -
                    (size_t)oldlen + 1);
            n = (long)(len - (size_t)oldlen + newlen);
        }
        memcpy(p, num, (size_t)newlen);
    }
    f = fopen(path, "wb");
    if (!f) return;
    fwrite(buf, 1, (size_t)n, f);
    fclose(f);
}

int bpstd_copy_tok(const char *dir, const char *tokdir)
{
    char dst[1024], src[1024], tok[1024];
    int r1, r2, eos;

    if (!dir || !tokdir) return -1;
    snprintf(tok, sizeof tok, "%s/tokenizer.json", dir);
    snprintf(src, sizeof src, "%s/tokenizer.json", tokdir);
    r1 = bs_copy_file(tok, src);
    snprintf(dst, sizeof dst, "%s/vocab.txt", dir);
    snprintf(src, sizeof src, "%s/vocab.txt", tokdir);
    r2 = bs_copy_file(dst, src);
    /*
     * 结束符编号由分词器自己定，不是词表末位。这套 BPE 把 <|endoftext|>
     * 放在 0 号，config.json 里写成 50256 就和分词器对不上，生成时停不下来。
     * 所以从 tokenizer.json 里读一次，把 config 的两行改过来。
     */
    eos = bs_tok_eos(r1 == 0 ? tok : NULL);
    if (eos >= 0) {
        snprintf(dst, sizeof dst, "%s/config.json", dir);
        bs_cfg_eos(dst, eos);
    }
    fprintf(stderr, "bp_std tok: tokenizer.json %s, vocab.txt %s, eos %d -> %s\n",
            r1 == 0 ? "ok" : "miss", r2 == 0 ? "ok" : "miss", eos, dir);
    return (r1 == 0 && r2 == 0) ? 0 : -1;
}

/* ---------------- 读取：别人的 safetensors ---------------- */

static int st_scan(const char *hdr, const char *name, int *n0, int *n1,
                   size_t *o0, size_t *o1)
{
    char pat[96];
    const char *p, *q;

    snprintf(pat, sizeof(pat), "\"%s\"", name);
    p = strstr(hdr, pat);
    if (!p) {
        /*
         * 两种存法都要认：官方仓库的那份带 transformer. 前缀，
         * 由 pytorch_model.bin 直接转出来的那份把前缀剥了（键就是 h.0....）。
         */
        snprintf(pat, sizeof(pat), "\"transformer.%s\"", name);
        p = strstr(hdr, pat);
    }
    if (!p)
        return 0;
    p = strstr(p, "\"shape\":[");
    if (!p)
        return 0;
    q = p + 9;
    *n0 = (int)strtol(q, NULL, 10);
    *n1 = 0;
    while (*q && *q != ']') {
        if (*q == ',') {
            *n1 = (int)strtol(q + 1, NULL, 10);
            break;
        }
        q++;
    }
    p = strstr(p, "\"data_offsets\":[");
    if (!p)
        return 0;
    q = p + 16;
    *o0 = (size_t)strtoull(q, NULL, 10);
    *o1 = *o0;
    while (*q && *q != ']') {
        if (*q == ',') {
            *o1 = (size_t)strtoull(q + 1, NULL, 10);
            break;
        }
        q++;
    }
    return 1;
}

static void st_q(mem_fx *dst, size_t n, const unsigned char *p)
{
    size_t i;
    for (i = 0; i < n; i++) {
        double v = (double)((const float *)p)[i] * 1048576.0;
        if (v > 2147483000.0) v = 2147483000.0;
        if (v < -2147483000.0) v = -2147483000.0;
        dst[i] = (mem_fx)(long long)(v >= 0 ? v + 0.5 : v - 0.5);
    }
}

/*
 * 吃别人的草：读 dir/model.safetensors，按 gpt2 命名灌进标准层与 bpe/bppos。
 * 词嵌入与位置表是 Q20，进来时转定点；其余是 float，原样。
 */
int bp_std_load(const char *dir)
{
    char path[512];
    FILE *f;
    unsigned char *buf;
    long sz;
    unsigned long long hl;
    const char *hdr;
    size_t base;
    int n0, n1, l, got = 0;
    size_t o0, o1;

    if (!bs_ln1w)
        bs_alloc();

    snprintf(path, sizeof(path), "%s/model.safetensors", dir);
    f = fopen(path, "rb");
    if (!f)
        return -1;
    if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) <= 16) {
        fclose(f);
        return -1;
    }
    rewind(f);
    buf = (unsigned char *)malloc((size_t)sz);
    if (!buf) { fclose(f); return -1; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf); fclose(f); return -1;
    }
    fclose(f);

    memcpy(&hl, buf, 8);
    if ((size_t)hl + 8 > (size_t)sz) { free(buf); return -1; }
    hdr = (const char *)buf + 8;
    base = 8 + (size_t)hl;

#define ST_F(dst_, nm_, N0, N1)                                         \
    do {                                                                \
        if (st_scan(hdr, nm_, &n0, &n1, &o0, &o1) && n0 == (N0) &&       \
            n1 == (N1)) {                                               \
            memcpy((dst_), buf + base + o0, (size_t)(o1) - (o0));        \
            got++;                                                      \
        }                                                               \
    } while (0)

#define ST_Q(dst_, nm_, N0)                                             \
    do {                                                                \
        if (st_scan(hdr, nm_, &n0, &n1, &o0, &o1) && n0 == (N0) &&       \
            n1 == (int)BP_EMB) {                                        \
            st_q((dst_), (size_t)(N0) * (size_t)(n1), buf + base + o0);  \
            got++;                                                      \
        }                                                               \
    } while (0)

    ST_F(bs_wte, "wte.weight", BP_OUT, (int)BP_EMB);
    /*
     * 位置表：别人的长度是 n_positions（gpt2 是 1024），我们的窗只有 BP_CTX 行，
     * 只取前 BP_CTX 行。写死按 (BP_CTX, D) 匹配会让整张表装不进来。
     */
    if (st_scan(hdr, "wpe.weight", &n0, &n1, &o0, &o1) &&
        n1 == (int)BP_EMB && n0 >= (int)BP_CTX &&
        (size_t)(o1 - o0) >= (size_t)BP_CTX * BP_EMB * sizeof(float)) {
        memcpy(bs_wpe, buf + base + o0, (size_t)BP_CTX * BP_EMB * sizeof(float));
        got++;
    }

    for (l = 0; l < (int)BS_SZ_L; l++) {
        const int D = (int)BP_EMB, FF = (int)BP_FF;
        char nm[64];
        snprintf(nm, sizeof(nm), "h.%d.ln_1.weight", l);
        ST_F(bs_ln1w + (size_t)l * D, nm, D, 0);
        snprintf(nm, sizeof(nm), "h.%d.ln_1.bias", l);
        ST_F(bs_ln1b + (size_t)l * D, nm, D, 0);
        snprintf(nm, sizeof(nm), "h.%d.attn.c_attn.weight", l);
        ST_F(bs_aw + (size_t)l * D * 3 * D, nm, D, 3 * D);
        snprintf(nm, sizeof(nm), "h.%d.attn.c_attn.bias", l);
        ST_F(bs_ab + (size_t)l * 3 * D, nm, 3 * D, 0);
        snprintf(nm, sizeof(nm), "h.%d.attn.c_proj.weight", l);
        ST_F(bs_wo + (size_t)l * D * D, nm, D, D);
        snprintf(nm, sizeof(nm), "h.%d.attn.c_proj.bias", l);
        ST_F(bs_aob + (size_t)l * D, nm, D, 0);
        snprintf(nm, sizeof(nm), "h.%d.ln_2.weight", l);
        ST_F(bs_ln2w + (size_t)l * D, nm, D, 0);
        snprintf(nm, sizeof(nm), "h.%d.ln_2.bias", l);
        ST_F(bs_ln2b + (size_t)l * D, nm, D, 0);
        snprintf(nm, sizeof(nm), "h.%d.mlp.c_fc.weight", l);
        ST_F(bs_fw + (size_t)l * D * FF, nm, D, FF);
        snprintf(nm, sizeof(nm), "h.%d.mlp.c_fc.bias", l);
        ST_F(bs_fb + (size_t)l * FF, nm, FF, 0);
        snprintf(nm, sizeof(nm), "h.%d.mlp.c_proj.weight", l);
        ST_F(bs_pw + (size_t)l * FF * D, nm, FF, D);
        snprintf(nm, sizeof(nm), "h.%d.mlp.c_proj.bias", l);
        ST_F(bs_pb + (size_t)l * D, nm, D, 0);
    }
    ST_F(bs_lnfw, "ln_f.weight", (int)BP_EMB, 0);
    ST_F(bs_lnfb, "ln_f.bias", (int)BP_EMB, 0);
#undef ST_F
#undef ST_Q

    free(buf);
    fprintf(stderr, "bp_std load: %d/%d tensors <- %s\n",
            got, 4 + (int)BS_SZ_L * 12, dir);
    return got > 0 ? 0 : -2;
}

/* 把窗口摊成输入：每个字节查自己那 32 维，叠上位置，按时间顺序排。
 * 查表与叠位置的实现只有一份，在 project_math.c 的 mem_emb_place；
 * 这里只负责把 id 抄进 bpctx。 */
static void bp_put(const unsigned short *ctx)
{
    unsigned int t;

    /*
     * 标准层（bp_std）从 bs_wte 取词嵌入，不读 bpxw，也不读 bpe。
     * 老路径才需要先把 64 个位置的字向量铺进 bpxw；这条分支省掉它，
     * 顺带让只前向的核不必为 bpe 那张 BP_OUT×BP_EMB 的表再分一份内存。
     */
    if (!bp_std)
        mem_emb_place(bpxw, BP_EMB, bpe, BP_EMB, ctx, BP_CTX, 0, bppos);
    for (t = 0; t < BP_CTX; t++)
        bpctx[t] = ctx[t];
}

/*
 * base 是"把窗口里第几位当作末位"。取它前面 ATT_TAIL 个位置的落点拼成输入。
 * 全窗前向只做一次，不同 base 只是换一段切片——同一窗里每个位置本来就
 * 该出一道题，之前只考末位，等于一窗只用一个字的信息。
 */static void bp_run(int base)
{
    unsigned int u;
    unsigned int i;
    unsigned int k;
    int d;
    const mem_fx *pos;

    pos = bp_noatt ? bpxw : att_pos();
    if (bp_std) { bps_run(base, bpctx); return; }
    for (k = 0; k < (unsigned int)ATT_TAIL; k++) {
        int t = base - (ATT_TAIL - 1) + (int)k;

        for (d = 0; d < BP_EMB; d++)
            bpx[k * BP_EMB + d] =
                (t >= 0 && t < BP_CTX) ? pos[t * BP_EMB + d] : 0;
    }
    for (k = (unsigned int)ATT_TAIL * BP_EMB; k < BP_IN; k++)
        bpx[k] = 0;
    /*
     * 对比通路：逐维差分，八位置 × 三十二维一个不少，不压成标量。
     * 差值先乘四再软饱和；边界位置把缺掉的邻居当成自己，差值自然为 0。
     */
    for (k = 0; k < (unsigned int)ATT_TAIL; k++) {
        const mem_fx *e0 = &bpx[(size_t)k * BP_EMB];
        const mem_fx *em = k > 0 ? &bpx[(size_t)(k - 1) * BP_EMB] : e0;

        for (d = 0; d < BP_EMB; d++) {
            mem_i64 v = ((mem_i64)e0[d] - em[d]) * 4;
            mem_i64 a = v < 0 ? -v : v;

            bpcfn[(size_t)k * BP_EMB + d] = (mem_fx)bp_acv(v);
            bpcfd[(size_t)k * BP_EMB + d] =
                (mem_fx)((v * BONE) / (BONE + a));
        }
    }
    /* 局部卷积：一个单元内部挂 BPCV_N 个子核，各自一套 3×32 核、各自饱和 */
    for (u = 0; u < BP_HID; u++) {
        unsigned int n2;

        for (n2 = 0; n2 < (unsigned int)BPCV_N; n2++) {
            mem_i64 s = 0;
            unsigned int j2;

            for (j2 = 0; j2 < BPCV_W; j2++)
                for (i = 0; i < (unsigned int)BP_EMB; i++)
                    s += (mem_i64)bpcvk[(((size_t)u * BPCV_N + n2) * BPCV_W +
                                        (size_t)j2) * BP_EMB + i] *
                         bpx[(size_t)BPCV_FRAME(n2, j2) * BP_EMB + i];
            bpcvn[(size_t)u * BPCV_N + n2] = (mem_fx)bp_acv(s >> BSHIFT);
            {
                mem_i64 a = bpcvn[(size_t)u * BPCV_N + n2] < 0 ?
                            -(mem_i64)bpcvn[(size_t)u * BPCV_N + n2] :
                             (mem_i64)bpcvn[(size_t)u * BPCV_N + n2];

                bpcvc[(size_t)u * BPCV_N + n2] =
                    (mem_fx)(((mem_i64)bpcvn[(size_t)u * BPCV_N + n2] * BONE) /
                             (BONE + a));
            }
        }
    }
    /* 第一层：细切片。每条的权重只有 BP_L1W 个，看的是环形切片。 */
    for (k = 0; k < (unsigned int)BP_L1; k++) {
        mem_i64 s = 0;
        const mem_fx *w = &bpw1[(size_t)k * BP_L1W];
        unsigned int j2;

        for (j2 = 0; j2 < (unsigned int)BP_L1W; j2++)
            s += ((mem_i64)w[j2] *
                  bpx[(size_t)((k * BP_L1W + j2) & (BP_IN - 1))]) >> BSHIFT;
        bpa1n[k] = (mem_fx)bp_acv(s);
        {
            mem_i64 a = bpa1n[k] < 0 ? -(mem_i64)bpa1n[k] : (mem_i64)bpa1n[k];

            bpa1[k] = (mem_fx)(((mem_i64)bpa1n[k] * BONE) / (BONE + a));
        }
    }
    for (u = 0; u < BP_HID; u++) {
        mem_i64 z = bpb1[u];
        const mem_fx *w = &bpw2[(size_t)u * BP_L2W];
        unsigned int i2;

        for (i2 = 0; i2 < (unsigned int)BP_L2W; i2++)
            z += ((mem_i64)w[i2] *
                  bpa1[(size_t)((i2 * BP_HID + u) & (BP_L1 - 1))]) >> BSHIFT;
        if (!bp_cf_off) {
            const mem_fx *c = &bpcfw[(size_t)u * BP_IN];
            mem_i64 ds = 0;

            for (i2 = 0; i2 < BP_IN; i2++)
                ds += ((mem_i64)c[i2] * bpcfd[i2]) >> BSHIFT;
            bpcsn[u] = (mem_fx)bp_acv(ds);
            z += ((mem_i64)bpcs[u] * bpcsn[u]) >> BSHIFT;
            for (i2 = 0; i2 < (unsigned int)BPCV_N; i2++)
                z += ((mem_i64)bpcn[(size_t)u * BPCV_N + i2] *
                      bpcvc[(size_t)u * BPCV_N + i2]) >> BSHIFT;
        }
        bpz[u] = (mem_fx)bp_acv(z);
        {
            mem_i64 a = bpz[u] < 0 ? -(mem_i64)bpz[u] : (mem_i64)bpz[u];

            bph[u] = (mem_fx)((mem_i64)bpz[u] * BONE / (BONE + a));
        }
    }
    /* 隐层先落到嵌入空间，再由嵌入表打分，输出权重就是这张表本身。 */
    for (k = 0; k < BP_EMB; k++) {
        mem_i64 s = 0;

        for (u = 0; u < BP_HID; u++)
            s += (mem_i64)bpwp[(size_t)u * BP_EMB + k] * bph[u];
        bpzp[k] = (mem_fx)bp_acv(s >> BSHIFT);
        /* 直读旁路：上下文自己那几行的嵌入，直接叠进输出空间。
           图在嵌入表里，这条不经过 bpwp 的随机投影，输出层才读得到。 */
        {
            mem_i64 a = 0;
            int j;

            for (j = 0; j < BP_DR_W; j++)
                a += (mem_i64)bpe[(size_t)bpctx[BP_CTX - BP_DR_W + j] * BP_EMB + k];
            bpzp[k] = (mem_fx)mem_sat((mem_i64)bpzp[k] +
                                      ((a / BP_DR_W) * (mem_i64)BP_DR_GAIN >> MEM_FX_BITS));
        }
    }
    /*
     * 输出层是连续的嵌入打分，交给 mem_linear，shift 传 20（这个器官的位数）。
     * 逐项移位、累加顺序与从前一致，只是把这段循环收进唯一实现。
     */
    mem_linear(bpl, bpe, bpb2, bpzp, BP_OUT, BP_EMB, BSHIFT);
    for (i = 0; i < BP_OUT; i++)
        bpl[i] = (mem_fx)bp_lc(bpl[i]);
    /*
     * 外部偏置垫在 softmax 之前。它只跟窗里 base-1 那一位有关，与权重无关，
     * 所以后面算 p - 独热 时梯度照样只回给网络——表抢不走网络的活。
     */
    if (bp_oscale != 1.0)
        for (i = 0; i < BP_OUT; i++)
            bpl[i] = (mem_fx)((double)bpl[i] * bp_oscale);
    if (bp_biasfn) {
        for (i = 0; i < BP_OUT; i++)
            bpbias[i] = 0;
        bp_biasfn(bpctx, base, bpbias);
        for (i = 0; i < BP_OUT; i++)
            bpl[i] = (mem_fx)bp_lc((mem_i64)bpl[i] + (mem_i64)bpbias[i]);
    }
}

/*
 * 卷积这一侧的唯一出口：把刚算出来的子核响应按 LAG 接法压成 Q/K/V。
 * 调用者：先 bp_run（卷积），再 bp_lag_qkv（这一段），最后交给三值网络。
 */
void bp_lag_qkv(mem_fx *q, mem_fx *k, mem_fx *v)
{
    static mem_fx sub[BP_HID * BPCV_N];
    unsigned int i;

    if (!bplagw)
        return;
    /*
     * 子核响应是 Q20，LAG 按 Q16 算，所以逐项右移四位；再饱和到 ±1，
     * 和实验里"按维标准化"之后的量级同一档。符号与相对大小都留着。
     */
    for (i = 0; i < (unsigned int)BP_HID * BPCV_N; i++)
        sub[i] = mem_sat64((mem_i64)bpcvc[i] >> 4);

    mem_net_lag(q, k, v, sub,
                bplag_sq, bplag_sk, bplag_sv, (mem_u32)BP_LAGN,
                bplagw,
                bplagw + (size_t)BP_LAGD * BP_LAGN,
                bplagw + (size_t)2 * BP_LAGD * BP_LAGN,
                bplagw + (size_t)3 * BP_LAGD * BP_LAGN,
                bplagw + (size_t)3 * BP_LAGD * BP_LAGN + (size_t)BP_LAGD * BP_LAGD,
                (mem_u32)BP_LAGD);
}

static double bp_absfx(const mem_fx *v, size_t n)
{
    size_t i;
    double s = 0.0;

    for (i = 0; i < n; i++)
        s += v[i] < 0 ? -(double)v[i] : (double)v[i];
    return n ? s / (double)n : 0.0;
}

/*
 * 训练探针：只看幅度是真的离开零还是仍冻在初值。
 * 子核幅度按子核分开报，差分的合成量单独报——合不起来就是支路死了。
 */
void bp_stats(void)
{
    unsigned int u, n;

    printf("score: mean=%.1f n=%u\n",
           bp_s_n ? (double)bp_s_sum / (double)bp_s_n : 0.0, bp_s_n);
    printf("stats: |w1|=%.1f |cfw|=%.1f |k|=%.1f |cs|=%.1f |c|=%.1f\n",
           bp_absfx(bpw1, (size_t)BP_HID * BP_IN),
           bp_absfx(bpcfw, (size_t)BP_HID * BP_IN),
           bp_absfx(bpcvk, (size_t)BP_HID * BPCV_N * BPCV_W * BP_EMB),
           bp_absfx(bpcs, BP_HID),
           bp_absfx(bpcn, (size_t)BP_HID * BPCV_N));
    for (n = 0; n < (unsigned int)BPCV_N; n++) {
        double m = 0.0;

        for (u = 0; u < (unsigned int)BP_HID; u++) {
            mem_i64 v = bpcn[(size_t)u * BPCV_N + n];

            m += v < 0 ? -(double)v : (double)v;
        }
        m /= (double)BP_HID;
        printf("stats: alpha[%u]=%.1f\n", n, m);
    }
}

/*
 * ── 突触直读（连接点 · 全局累积 · 直接加在 logit 上，不经隐层） ──
 * 理论形态：
 *   1 身份门：只有词表里的 id 才是节点（这里以 0..BP_OUT-1 为准）；
 *   2 连接点：同一接触窗内共现的一对关键词成一条突触，无序、去重；
 *   3 强度：每接触一次，那一格加一次，跨窗口/跨文本/跨训练段都不清零；
 *   4 读出面：强度归一化成密度，直接叠到 logit 层。
 * 表由外部工具统计成文件（.syn），这里只负责装载与读。
 * 环境变量：AESYN=<path> 打开；AEGAIN=<double> 读出面增益；AEU=<double> 一个 1.0 的定点刻度。
 */
static int syn_on = 0;
static int syn_ready = 0;
static double syn_gain = 1.0;
static double syn_unit = 1048576.0;
static int *syn_head = NULL;          /* BP_OUT 行头，-1 表示空 */
static unsigned short *syn_tb = NULL; /* 每格另一端的词 id */
static unsigned int *syn_tc = NULL;   /* 每格的累积次数（强度） */
static int *syn_tn = NULL;            /* 同行下一条 */
static unsigned int syn_nent = 0;
static unsigned long long *syn_row = NULL; /* 每一行强度之和 */

static int syn_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    unsigned int n = 0, i;
    unsigned short a, b;
    char mg[4];

    if (!f)
        return -1;
    if (fread(mg, 1, 4, f) != 4 || mg[0] != 'S' || mg[1] != 'Y' || mg[2] != 'N' ||
        mg[3] != '1' || fread(&n, 4, 1, f) != 1 || n == 0) {
        fclose(f);
        return -1;
    }
    syn_head = (int *)malloc(sizeof(int) * BP_OUT);
    syn_tb = (unsigned short *)malloc(sizeof(unsigned short) * 2 * n);
    syn_tc = (unsigned int *)malloc(sizeof(unsigned int) * 2 * n);
    syn_tn = (int *)malloc(sizeof(int) * 2 * n);
    syn_row = (unsigned long long *)calloc(BP_OUT, sizeof(unsigned long long));
    if (!syn_head || !syn_tb || !syn_tc || !syn_tn || !syn_row) {
        fclose(f);
        return -1;
    }
    for (i = 0; i < (unsigned int)BP_OUT; i++)
        syn_head[i] = -1;
    for (i = 0; i < 2 * n; i++)
        syn_tn[i] = -1;
    for (i = 0; i < n; i++) {
        unsigned int c;

        if (fread(&a, 2, 1, f) != 1 || fread(&b, 2, 1, f) != 1 ||
            fread(&c, 4, 1, f) != 1)
            break;
        /* 双向登记：无序的一对，从任意一端出发都要查得到 */
        syn_tb[2 * i] = b;
        syn_tc[2 * i] = c;
        syn_tn[2 * i] = syn_head[a];
        syn_head[a] = (int)(2 * i);
        syn_row[a] += c;
        syn_tb[2 * i + 1] = a;
        syn_tc[2 * i + 1] = c;
        syn_tn[2 * i + 1] = syn_head[b];
        syn_head[b] = (int)(2 * i + 1);
        syn_row[b] += c;
    }
    fclose(f);
    syn_nent = 2 * i;
    syn_ready = 1;
    fprintf(stderr, "突触表：%u 格，%u 行有强度\n", syn_nent, (unsigned int)BP_OUT);
    return 0;
}

static void syn_init_env(void)
{
    const char *p, *g, *u;

    if (syn_ready)
        return;
    syn_ready = 1;
    p = getenv("AESYN");
    if (!p || !p[0])
        return;
    g = getenv("AEGAIN");
    if (g && g[0])
        syn_gain = atof(g);
    u = getenv("AEU");
    if (u && u[0])
        syn_unit = atof(u);
    if (syn_load(p) == 0)
        syn_on = 1;
}

static void syn_bias(const unsigned short *ctx, int base, mem_fx *out)
{
    unsigned short a = ctx[base];
    unsigned long long rs = syn_row ? syn_row[a] : 0;
    int e;

    if (!syn_on || !rs)
        return;
    for (e = syn_head[a]; e >= 0; e = syn_tn[e]) {
        double d = (double)syn_tc[e] / (double)rs;

        out[syn_tb[e]] = (mem_fx)(syn_gain * d * syn_unit);
    }
}

const mem_fx *bp_forward(const unsigned short *ctx)
{
    if (!bpe)
        bp_init();
    if (!syn_ready) {
        syn_init_env();
        if (syn_on)
            bp_biasfn = syn_bias;
    }
    bp_put(ctx);
    /*
     * 标准层那条路（bp_std）直接按 token 从 bs_wte 取嵌入，另有自己的十二层
     * 因果注意力；att_forward 是老路径的整窗注意力，它写下的 bpxw 在这条路上
     * 一个字节都不读。窗宽 64 位、每层三次 768×768 乘向量，一拍一亿两千万次
     * 乘加白做——占实测每拍的一多半。只在老路径上叫它。
     */
    if (!bp_std && !bp_noatt)
        att_forward(bpxw);
    bp_run(BP_CTX - 1);
    return bpl;
}

/*
 * 只前向，返回末位隐状态（BP_HID 维，Q20），不是词表分数。
 * n 是窗口里真正有几个字：不满一窗就只算 n 位。行为侧每一步都要问一次，
 * 省下的就是实时的命；末尾那些空位置不参与，也不占时间。
 */
const mem_fx *bp_forward_n(const unsigned short *ctx, int n)
{
    if (!bpe)
        bp_init();
    if (!syn_ready) {
        syn_init_env();
        if (syn_on)
            bp_biasfn = syn_bias;
    }
    if (n < 1)
        n = 1;
    if (n > (int)BP_CTX)
        n = (int)BP_CTX;
    bp_put(ctx);
    if (!bp_std && !bp_noatt)
        att_forward(bpxw);   /* 同 bp_forward：标准层这条路用不到整窗注意力 */
    /* 这一路只要末位隐状态，整表打分那四千万次乘加整节跳过。 */
    bs_skip_logits = 1;
    bp_run(n - 1);
    bs_skip_logits = 0;
    return bph;
}

/*
 * 数值稳定的 softmax：在 BONE 定标上取最大，再减它取指数、归一。
 * 训练那一步（bp_grad）与逐批前向（bp_train_soft）原来各写一遍，
 * 现在只有这一份。分片与 device 路径那两处仍然各自保留——
 * 那两处按线程切分，合成一次就变成跨线程串行。
 */
static void bp_softmax_all(double *p)
{
    double mx = bpl[0] / (double)BONE;
    double sum = 0.0;
    unsigned int i;

    for (i = 1; i < (unsigned int)BP_OUT; i++) {
        double v = bpl[i] / (double)BONE;

        if (v > mx)
            mx = v;
    }
    for (i = 0; i < (unsigned int)BP_OUT; i++) {
        p[i] = exp(bpl[i] / (double)BONE - mx);
        sum += p[i];
    }
    for (i = 0; i < (unsigned int)BP_OUT; i++)
        p[i] /= sum;
}

/*
 * 交叉熵与输出层梯度。dlog 是 softmax 减独热，缩到 ±2048——
 * 不缩的话，一步就能把一个输出权重推到上限，学不到任何条件关系。
 */
static int bp_grad(unsigned int target, mem_fx *dlog)
{
    /*
     * 分数是 Q20，换算回实数必须除 BONE。这里早先还留着 Q16 时代的
     * 65536，等于把温度缩小十六倍，softmax 只认第一名，其余全被压死，
     * 生成必然锁进重复串。
     */
    double p[BP_OUT];
    unsigned int i;
    int loss;

    bp_softmax_all(p);
    loss = (int)(-log(p[target] > 1e-12 ? p[target] : 1e-12) * 1000.0);
    if (loss > BP_LOSS_CAP)
        loss = BP_LOSS_CAP;
    /*
     * 存的是负梯度：交叉熵对分数的导数是 p - 独热，权重要沿它的反方向走。
     * 直接存 (独热 - p)，后面就统一做加法，少一处容易搞反的减号。
     * 放大到 ±32768 是为了在 Q20 下还能占住整数位。
     */
    for (i = 0; i < BP_OUT; i++)
        dlog[i] = (mem_fx)(((i == target ? 1.0 : 0.0) - p[i]) * (double)BONE);
    /*
     * 这一拍比基线好还是差，就是成熟度的账。基线跟得慢（千分之二），
     * 跟快了等于每一步都和自己比，adv 永远是零。
     */
    {
        double lp = log(p[target] > 1e-12 ? p[target] : 1e-12);
        mem_i64 lpq = (mem_i64)(lp * (double)BONE);

        bp_advq = lpq - bp_avq;
        bp_avq += (bp_advq * 2) / 1000;
    }
    return loss;
}

/*
 * 反向一趟。顺序不能换：隐藏层误差与输入误差都得用旧权重算，
 * 算完才动权重——先更新后回传，等于拿新参数去解释旧输出。
 */
static void bp_back_head(int base, mem_fx *dlog)
{
    unsigned int u;
    unsigned int i;
    unsigned int k;
    mem_i32 lr = bplr;

    /*
     * 输出层是绑定的，梯度分两路走：
     * 先拿"隐层落到嵌入空间"的 z 去更新嵌入表（这是输出侧），
     * 再把 dlog 经嵌入表反推回 z，供 bpwp 与隐层使用。
     */
    for (k = 0; k < BP_EMB; k++) {
        mem_i64 s = 0;

        for (i = 0; i < BP_OUT; i++)
            s += (mem_i64)bpe[(size_t)i * BP_EMB + k] * dlog[i];
        bpdz[k] = (mem_fx)bp_acv(s >> BSHIFT);
    }
    for (u = 0; u < BP_HID; u++) {
        mem_i64 s = 0;

        for (k = 0; k < BP_EMB; k++)
            s += (mem_i64)bpwp[(size_t)u * BP_EMB + k] * bpdz[k];
        bpdh[u] = (mem_fx)bp_acv(s >> BSHIFT);
    }
    for (u = 0; u < BP_HID; u++) {
        mem_i64 a = bpz[u] < 0 ? -(mem_i64)bpz[u] : (mem_i64)bpz[u];
        double q = 1.0 + (double)a / (double)BONE;

        bpdh[u] = (mem_fx)(bpdh[u] / (q * q));
    }
    /* 嵌入表吃输出侧的梯度：dE[i][k] += dlog[i] · z[k]。 */
    for (i = 0; i < BP_OUT; i++) {
        mem_fx *w = &bpe[(size_t)i * BP_EMB];
        mem_m32 *mw = &bpme[(size_t)i * BP_EMB];

        for (k = 0; k < BP_EMB; k++) {
            mem_i64 grad = ((mem_i64)bpzp[k] * dlog[i]) >> BSHIFT;

            if (bp_batchn > 1) {
                bpge[(size_t)i * BP_EMB + k] += grad;
                continue;
            }
            {
                mem_i64 d = bp_adam(&bpame[(size_t)i * BP_EMB + k],
                                    &bpave[(size_t)i * BP_EMB + k],
                                    grad, lr);
                mem_i64 v = (mem_i64)w[k] + bp_msg(&mw[k], d);

        v = bp_ecv(v);
                w[k] = (mem_fx)v;
                bp_touch(&mw[k], d, bp_advq);
            }
        }
        if (bp_batchn > 1) {
            bpga2[i] += dlog[i];
        } else {
            mem_i64 v = (mem_i64)bpb2[i] + (((mem_i64)dlog[i] * lr) >> BSHIFT);

            bpb2[i] = (mem_fx)bp_wcv(v);
        }
    }
    /* 再把隐层压向嵌入空间的这张表自己学出来。 */
    for (u = 0; u < BP_HID; u++) {
        mem_fx *w = &bpwp[(size_t)u * BP_EMB];
        mem_m32 *mw = &bpm2[(size_t)u * BP_EMB];

        for (k = 0; k < BP_EMB; k++) {
            mem_i64 grad = ((mem_i64)bph[u] * bpdz[k]) >> BSHIFT;

            if (bp_batchn > 1) {
                bpgp[(size_t)u * BP_EMB + k] += grad;
                continue;
            }
            {
                mem_i64 d = bp_adam(&bpam2[(size_t)u * BP_EMB + k],
                                    &bpav2[(size_t)u * BP_EMB + k],
                                    grad, lr);
                mem_i64 v = (mem_i64)w[k] + bp_msg(&mw[k], d);

                w[k] = (mem_fx)bp_wcv(v);
                bp_touch(&mw[k], d, bp_advq);
            }
        }
    }
    /*
     * 隐藏层往回：一边更新 W1，一边攒出"注意力输出该往哪调"。
     * 用更新前的权重算输入梯度，否则等于拿新参数解释旧输出。
     */
    memset(bpdin, 0, sizeof bpdin);
    memset(bpda1, 0, sizeof bpda1);
    /* 第二层组合：拿第一层激活算 w2 的梯度，同时攒第一层该往哪改。 */
    for (u = 0; u < BP_HID; u++) {
        mem_fx *w = &bpw2[(size_t)u * BP_L2W];

        for (i = 0; i < BP_L2W; i++) {
            size_t ia = (size_t)((i * BP_HID + u) & (BP_L1 - 1));
            mem_i64 grad = ((mem_i64)bpa1[ia] * bpdh[u]) >> BSHIFT;

            if (bp_batchn > 1) {
                bcgw2[(size_t)u * BP_L2W + i] += grad;
                bpda1[ia] = (mem_fx)bp_acv((mem_i64)bpda1[ia] +
                                              (((mem_i64)w[i] * bpdh[u]) >> BSHIFT));
                continue;
            }
            {
                mem_i64 d = bp_adam(&bpam6[(size_t)u * BP_L2W + i],
                                    &bpav6[(size_t)u * BP_L2W + i], grad, lr);

                bpda1[ia] = (mem_fx)bp_acv((mem_i64)bpda1[ia] +
                                              (((mem_i64)w[i] * bpdh[u]) >> BSHIFT));
                w[i] = (mem_fx)bp_wcv((mem_i64)w[i] + d);
            }
        }
        if (bp_batchn > 1) {
            bpga1[u] += bpdh[u];
        } else {
            mem_i64 v = (mem_i64)bpb1[u] + (((mem_i64)bpdh[u] * lr) >> BSHIFT);

            bpb1[u] = (mem_fx)bp_wcv(v);
        }
    }
    /*
     * 第一层细核：靠饱和导数把每条神经元的梯度摊回它自己那截切片。
     * 切片是环形的，所以同一个输入维会被若干条神经元共享，梯度要累加。
     */
    for (k = 0; k < (unsigned int)BP_L1; k++) {
        mem_fx *w = &bpw1[(size_t)k * BP_L1W];
        mem_m32 *mw = &bpm1[(size_t)k * BP_L1W];
        mem_i64 a = bpa1n[k] < 0 ? -(mem_i64)bpa1n[k] : (mem_i64)bpa1n[k];
        mem_i64 gsat = ((mem_i64)bpda1[k] * BONE * BONE) /
                       ((BONE + a) * (BONE + a));
        unsigned int j2;

        for (j2 = 0; j2 < (unsigned int)BP_L1W; j2++) {
            size_t ii = (size_t)((k * BP_L1W + j2) & (BP_IN - 1));
            mem_i64 grad = ((mem_i64)bpx[ii] * gsat) >> BSHIFT;

            if (bp_batchn > 1) {
                bpg1[(size_t)k * BP_L1W + j2] += grad;
                bpdin[ii] = (mem_fx)bp_acv((mem_i64)bpdin[ii] +
                                              (((mem_i64)w[j2] * gsat) >> BSHIFT));
                continue;
            }
            {
                mem_i64 d = bp_adam(&bpam1[(size_t)k * BP_L1W + j2],
                                    &bpav1[(size_t)k * BP_L1W + j2],
                                    grad, lr);

                bpdin[ii] = (mem_fx)bp_acv((mem_i64)bpdin[ii] +
                                              (((mem_i64)w[j2] * gsat) >> BSHIFT));
                w[j2] = (mem_fx)bp_wcv((mem_i64)w[j2] + bp_msg(&mw[j2], d));
                bp_touch(&mw[j2], d, bp_advq);
            }
        }
    }
    /*
     * 对比通路反向：先由差分组合收回全维梯度，再过饱和导数，
     * 最后按逐维差分摊回相邻两个位置的嵌入。增益四在这里抵掉。
     */
    if (!bp_cf_off) {
        mem_i64 cg[BP_IN];
        unsigned int ii;

        for (ii = 0; ii < (unsigned int)BP_IN; ii++)
            cg[ii] = 0;
        for (u = 0; u < BP_HID; u++) {
            const mem_fx *c = &bpcfw[(size_t)u * BP_IN];
            mem_i64 dhe = ((mem_i64)bpcs[u] * bpdh[u]) >> BSHIFT;

            for (ii = 0; ii < (unsigned int)BP_IN; ii++) {
                size_t iw = (size_t)u * BP_IN + ii;
                mem_i64 g = ((mem_i64)bpcfd[ii] * dhe) >> BSHIFT;

                if (bp_batchn > 1) {
                    bcfgcf[iw] += g;
                } else {
                    bpcfw[iw] = (mem_fx)bp_wcv((mem_i64)bpcfw[iw] +
                        bp_adam(&bcfmw[iw], &bcfvw[iw], g, lr));
                }
                cg[ii] += ((mem_i64)c[ii] * dhe) >> BSHIFT;
            }
        }
        for (ii = 0; ii < (unsigned int)BP_IN; ii++) {
            mem_i64 a = bpcfn[ii] < 0 ? -(mem_i64)bpcfn[ii] : (mem_i64)bpcfn[ii];
            /* softsign 的导数在存储尺度下是 BONE²/(BONE+a)²：正向存的是
             * BONE·softsign(v)，求导得 BONE³/(BONE+a)²，再除一次 BONE 换回
             * 存储梯度，净两个 BONE。这里少一个就和 bpw1(1420)、bpcn(1508)
             * 相差一百万倍，整条对比通路的梯度等于被抹平。分两步除，避免
             * cg*BONE*BONE 在 int64 里溢出。 */
            mem_i64 q = BONE + a;
            mem_i64 g = (((mem_i64)cg[ii] * BONE) / q * BONE) / q;
            mem_i64 de = g * 4;
            unsigned int kk = ii / (unsigned int)BP_EMB;
            unsigned int dd = ii % (unsigned int)BP_EMB;

            bpdin[(size_t)kk * BP_EMB + dd] =
                (mem_fx)bp_acv((mem_i64)bpdin[(size_t)kk * BP_EMB + dd] + de);
            if (kk > 0)
                bpdin[(size_t)(kk - 1) * BP_EMB + dd] =
                    (mem_fx)bp_acv((mem_i64)bpdin[(size_t)(kk - 1) * BP_EMB + dd] -
                                      de);
        }
    }
    if (!bp_cf_off) {
        for (u = 0; u < BP_HID; u++) {
            unsigned int n2;

            /* 差分那一路：幅度拿 合成量，合成量拿 幅度 */
            {
                mem_i64 gs = ((mem_i64)bpcsn[u] * bpdh[u]) >> BSHIFT;

                if (bp_batchn > 1) {
                    bcgcs[u] += gs;
                } else {
                    bpcs[u] = (mem_fx)bp_wcv((mem_i64)bpcs[u] +
                        bp_adam(&bcvms[u], &bcvvs[u], gs, lr));
                }
            }
            for (n2 = 0; n2 < (unsigned int)BPCV_N; n2++) {
                size_t ib = (size_t)u * BPCV_N + n2;
                mem_i64 a = bpcvn[ib] < 0 ? -(mem_i64)bpcvn[ib] : (mem_i64)bpcvn[ib];
                mem_i64 gs = ((mem_i64)bpcvc[ib] * bpdh[u]) >> BSHIFT;
                mem_i64 g = ((mem_i64)bpcn[ib] * bpdh[u]) >> BSHIFT;
                mem_i64 gsat = (g * BONE * BONE) / ((BONE + a) * (BONE + a));
                unsigned int j2;

                if (bp_batchn > 1) {
                    bcgcn[ib] += gs;
                } else {
                    bpcn[ib] = (mem_fx)bp_wcv((mem_i64)bpcn[ib] +
                        bp_adam(&bcvmn[ib], &bcvvn[ib], gs, lr));
                }
                for (j2 = 0; j2 < BPCV_W; j2++)
                    for (i = 0; i < (unsigned int)BP_EMB; i++) {
                        size_t ik = ib * BPCV_W * BP_EMB + (size_t)j2 * BP_EMB + i;
                        size_t it = (size_t)BPCV_FRAME(n2, j2) * BP_EMB + i;
                        mem_i64 kv = bpcvk[ik];
                        mem_i64 kg = (mem_i64)bpx[it] * gsat;

                        bpdin[it] = (mem_fx)bp_acv((mem_i64)bpdin[it] +
                                                      ((kv * gsat) >> BSHIFT));
                        if (bp_batchn > 1) {
                            bcgck[ik] += kg;
                        } else {
                            bpcvk[ik] = (mem_fx)bp_wcv((mem_i64)kv +
                                bp_adam(&bcvmk[ik], &bcvvk[ik], kg, lr));
                        }
                    }
            }
        }
    }
    /* 这一位的梯度先攒着，等整窗的题都做完再一起回传。 */
    if (bp_noatt) {
        int t0 = base - (ATT_TAIL - 1);
        int kk;

        for (kk = 0; kk < ATT_TAIL; kk++) {
            int tt = t0 + kk;
            int d;

            if (tt < 0 || tt >= BP_CTX)
                continue;
            for (d = 0; d < BP_EMB; d++)
                bpdx[tt * BP_EMB + d] += bpdin[kk * BP_EMB + d];
        }
    } else {
        att_dy_add(base, bpdin);
    }
}

/*
 * 整窗的题做完了，梯度回传一次，顺手更新嵌入与位置。
 * 位置表没有成熟度——它每个位置只被访问一次，记账没有意义。
 */
static void bp_back_input(mem_i32 lr)
{
    unsigned int t;
    unsigned int k;
    const mem_fx *dwin;

    (void)lr;
    if (bp_noatt) {
        dwin = bpdx;
    } else {
        att_backward();
        dwin = att_dx();
    }
    for (t = 0; t < BP_CTX; t++) {
        mem_fx *row = &bpe[(size_t)bpctx[t] * BP_EMB];
        mem_m32 *mrow = &bpme[(size_t)bpctx[t] * BP_EMB];

        for (k = 0; k < BP_EMB; k++) {
            mem_i64 gw = dwin[(size_t)t * BP_EMB + k];

            /*
             * 累积模式只记账。嵌入表这一路的账和输出侧共用一本
             * （同一个字既当输入又当输出），位置表单独一本。
             */
            if (bp_batchn > 1) {
                bpge[(size_t)bpctx[t] * BP_EMB + k] += gw;
                bpgpos[(size_t)t * BP_EMB + k] += gw;
                continue;
            }
            {
                mem_i64 step = bp_adam(&bpame[(size_t)bpctx[t] * BP_EMB + k],
                                       &bpave[(size_t)bpctx[t] * BP_EMB + k],
                                       gw, lr);
                mem_i64 d = step;
                mem_i64 v = (mem_i64)row[k] + bp_msg(&mrow[k], d);
                mem_i64 p = (mem_i64)bppos[(size_t)t * BP_EMB + k] + step;

        v = bp_ecv(v);
        p = bp_pcv(p);
                row[k] = (mem_fx)v;
                bppos[(size_t)t * BP_EMB + k] = (mem_fx)p;
                bp_touch(&mrow[k], d, bp_advq);
            }
        }
    }
}

#endif  /* BP_DEVICE：主机侧的前向与反向到此为止，下面这笔结算两边共用 */

/*
 * 设备上把结算要用的名字都指到显存：权重、成熟度、Adam 的矩、并起来的那本账。
 * 指向就放在这一处，结算本体的代码一个字不改——主机看到还是那些数组。
 */
#ifdef BP_DEVICE
#define bpme  (g_net.me)
#define bpm1  (g_net.m1)
#define bpm2  (g_net.m2)
#define bpame (g_net.ame)
#define bpave (g_net.ave)
#define bpam1 (g_net.am1)
#define bpav1 (g_net.av1)
#define bpam2 (g_net.am2)
#define bpav2 (g_net.av2)
#define bpam6 (g_net.am6)
#define bpav6 (g_net.av6)
#define bcfmw (g_net.cfmw)
#define bcfvw (g_net.cfvw)
#define bcvms (g_net.cvms)
#define bcvvs (g_net.cvvs)
#define bcvmn (g_net.cvmn)
#define bcvvn (g_net.cvvn)
#define bcvmk (g_net.cvmk)
#define bcvvk (g_net.cvvk)
#define bpaml (g_net.aml)
#define bpavl (g_net.avl)
/*
 * 结算读的那本账：平时是总账 g_led，轮到哪一块结算时由 host 把 g_led
 * 临时指到那一块自己的 g_gr[b]，结完再指回来。这样一块 8 个样本
 * 结算完就把自己的账清掉，不用先把 64 份并成一本来。
 */
#define bpge  (g_led->ge)
#define bpg1  (g_led->g1)
#define bcgw2 (g_led->g2w)
#define bpgp  (g_led->gs)
#define bpga1 (g_led->ga1)
#define bpga2 (g_led->ga2)
#define bpgpos (g_led->gpos)
#define bcfgcf (g_led->gcf)
#define bcgck (g_led->gck)
#define bcgcn (g_led->gcn)
#define bcgcs (g_led->gcs)
#define bcglag (g_led->glag)
#endif  /* BP_DEVICE：结算用到的名字都落到显存 */

/* 账上加：共享账时多块会碰到同一格，必须原子；每块一本时直接加就够。 */
#if defined(BP_DEVICE) && defined(BP_SHARE_LED)
#define LED_ADD(p, v) atomicAdd((unsigned long long *)&(p), (unsigned long long)(v))
#else
#define LED_ADD(p, v) ((p) += (v))
#endif

BP_PPF void bp_touch(mem_m32 *m, mem_i64 d, mem_i64 advq)
{
    mem_i64 step;

    if (d == 0)
        return;
    /* 一次触碰 = 一分：不做任何尺度换算，160 分 = 160 步，
     * 不再等于一个门的位移（那 40.96 Q20/分 是从 BONE/CAP² 反推出来的构造）。 */
    step = 1;
    if (advq > BP_META_EVENTQ) {            /* 还在改进：退账，别扣它 */
        *m = (mem_m32)((*m) >> 1);  /* 有真改进就按比例退账（原先每次只减 1，追不上加的 1） */
    } else if (advq < -BP_META_EVENTQ) {    /* 不改进：吃账，闸慢慢合拢 */
        if (bp_meta_cap > 0 && (mem_i64)(*m) + step >= (mem_i64)bp_meta_cap) *m = (mem_m32)bp_meta_cap;
        else *m += (mem_m32)step;
    }
}

/*
 * 结算按"编号"摊开，主机与设备共用这一份。
 *
 * 每张表首尾相接编成一个号：第 k 号只碰它自己那一个权重——读自己的账、
 * 走自己的 Adam、改自己的成熟度、清自己的账。谁先算谁后算都不改结果，
 * 所以主机上一个循环走完、设备上一条线程一格，落到的数必须一模一样。
 * 账上为零的直接跳过，这一批没被碰过的权重不动它的动量和二阶矩。
 */
#define BPSZ_E   ((unsigned int)BP_OUT * BP_EMB)
#define BPSZ_G1  ((unsigned int)BP_HID * BP_IN)
#define BPSZ_W2  ((unsigned int)BP_HID * BP_L2W)
#define BPSZ_CF  ((unsigned int)BP_HID * BP_IN)
#define BPSZ_CS  ((unsigned int)BP_HID)
#define BPSZ_CN  ((unsigned int)BP_HID * BPCV_N)
#define BPSZ_CK  ((unsigned int)BP_HID * BPCV_N * BPCV_W * BP_EMB)
#define BPSZ_WP  ((unsigned int)BP_HID * BP_EMB)
#define BPSZ_B1  ((unsigned int)BP_HID)
#define BPSZ_B2  ((unsigned int)BP_OUT)
#define BPSZ_POS ((unsigned int)BP_CTX * BP_EMB)
/* LAG 的 V 段：它是这条接线下唯一为输出负责的那一份权重（16×LAGN）。 */
#define BPSZ_LAG ((unsigned int)(BP_LAGD * BP_LAGN))
#define BPSZ_TOT                                                              \
    (BPSZ_E + BPSZ_G1 + BPSZ_W2 + BPSZ_CF + BPSZ_CS + BPSZ_CN + BPSZ_CK +   \
     BPSZ_WP + BPSZ_B1 + BPSZ_B2 + BPSZ_POS + BPSZ_LAG)

BP_PPF void bp_settle_one(unsigned int k, int n, double lr, mem_i64 advq)
{
    unsigned int i = k;
    mem_i64 grad;
    mem_i64 d;
    mem_i64 v;

    if (i < BPSZ_E) {
        if (!bpge[i])
            return;
        grad = bpge[i] / n;
        bpge[i] = 0;
        d = bp_rel(bp_adam(&bpame[i], &bpave[i], grad, lr), (mem_i64)bpe[i]);
        v = (mem_i64)bpe[i] + bp_msg(&bpme[i], d);
        v = bp_ecv(v);
        bpe[i] = (mem_fx)v;
        bp_touch(&bpme[i], d, advq);
        return;
    }
    i -= BPSZ_E;
    if (i < BPSZ_G1) {
        if (!bpg1[i])
            return;
        grad = bpg1[i] / n;
        bpg1[i] = 0;
        d = bp_rel(bp_adam(&bpam1[i], &bpav1[i], grad, lr), (mem_i64)bpw1[i]);
        v = (mem_i64)bpw1[i] + bp_msg(&bpm1[i], d);
        bpw1[i] = (mem_fx)bp_wcv(v);
        bp_touch(&bpm1[i], d, advq);
        return;
    }
    i -= BPSZ_G1;
    if (i < BPSZ_W2) {
        if (!bcgw2[i])
            return;
        grad = bcgw2[i] / n;
        bcgw2[i] = 0;
        d = bp_rel(bp_adam(&bpam6[i], &bpav6[i], grad, lr), (mem_i64)bpw2[i]);
        bpw2[i] = (mem_fx)bp_wcv((mem_i64)bpw2[i] + d);
        return;
    }
    i -= BPSZ_W2;
    if (i < BPSZ_CF) {
        if (!bcfgcf[i])
            return;
        d = bp_rel(bp_adam(&bcfmw[i], &bcfvw[i], bcfgcf[i] / n, lr), (mem_i64)bpcfw[i]);
        bcfgcf[i] = 0;
        bpcfw[i] = (mem_fx)bp_wcv((mem_i64)bpcfw[i] + d);
        return;
    }
    i -= BPSZ_CF;
    if (i < BPSZ_CS) {
        if (!bcgcs[i])
            return;
        d = bp_rel(bp_adam(&bcvms[i], &bcvvs[i], bcgcs[i] / n, lr), (mem_i64)bpcs[i]);
        bcgcs[i] = 0;
        bpcs[i] = (mem_fx)bp_wcv((mem_i64)bpcs[i] + d);
        return;
    }
    i -= BPSZ_CS;
    if (i < BPSZ_CN) {
        if (!bcgcn[i])
            return;
        d = bp_rel(bp_adam(&bcvmn[i], &bcvvn[i], bcgcn[i] / n, lr), (mem_i64)bpcn[i]);
        bcgcn[i] = 0;
        bpcn[i] = (mem_fx)bp_wcv((mem_i64)bpcn[i] + d);
        return;
    }
    i -= BPSZ_CN;
    if (i < BPSZ_CK) {
        if (!bcgck[i])
            return;
        d = bp_rel(bp_adam(&bcvmk[i], &bcvvk[i], bcgck[i] / n, lr), (mem_i64)bpcvk[i]);
        bcgck[i] = 0;
        bpcvk[i] = (mem_fx)bp_wcv((mem_i64)bpcvk[i] + d);
        return;
    }
    i -= BPSZ_CK;
    if (i < BPSZ_WP) {
        if (!bpgp[i])
            return;
        grad = bpgp[i] / n;
        bpgp[i] = 0;
        d = bp_rel(bp_adam(&bpam2[i], &bpav2[i], grad, lr), (mem_i64)bpwp[i]);
        v = (mem_i64)bpwp[i] + bp_msg(&bpm2[i], d);
        bpwp[i] = (mem_fx)bp_wcv(v);
        bp_touch(&bpm2[i], d, advq);
        return;
    }
    i -= BPSZ_WP;
    if (i < BPSZ_B1) {
        if (!bpga1[i])
            return;
        v = (mem_i64)bpb1[i] + (((bpga1[i] / n) * (mem_i64)lr) >> BSHIFT);
        bpb1[i] = (mem_fx)bp_wcv(v);
        bpga1[i] = 0;
        return;
    }
    i -= BPSZ_B1;
    if (i < BPSZ_B2) {
        if (!bpga2[i])
            return;
        v = (mem_i64)bpb2[i] + (((bpga2[i] / n) * (mem_i64)lr) >> BSHIFT);
        bpb2[i] = (mem_fx)bp_wcv(v);
        bpga2[i] = 0;
        return;
    }
    i -= BPSZ_B2;
    if (i < BPSZ_POS) {
        if (!bpgpos[i])
            return;
        v = bp_pcv((mem_i64)bppos[i] +
                      (((bpgpos[i] / n) * (mem_i64)lr) >> BSHIFT));
        bppos[i] = (mem_fx)v;
        bpgpos[i] = 0;
        return;
    }
    i -= BPSZ_POS;
    if (i < BPSZ_LAG) {
        mem_i64 d;
        size_t off = (size_t)2 * BP_LAGD * BP_LAGN + i;

        if (!bcglag[i])
            return;
        d = bp_rel(bp_adam(&bpaml[i], &bpavl[i], bcglag[i] / n, lr),
                   (mem_i64)bplagw[off]);
        bcglag[i] = 0;
        bplagw[off] = (mem_fx)bp_wcv((mem_i64)bplagw[off] + d);
        return;
    }
}

#ifndef BP_DEVICE
/*
 * 一批记满，一次结算。
 *
 * 除数用"这一批实际记了几步"，不硬用 bp_batchn——尾巴上最后一批可能记不满，
 * 硬除会把最后那几步的梯度缩小，等于白跑。
 *
 * 账上为零的权重直接跳过。它这一批没被任何样本碰到，硬走一次 Adam 只是
 * 让动量和二阶矩白白衰减，还顺手把它推向一个跟本批无关的方向。
 *
 * 位置表这里用纯步长，不走 Adam。原先是跟嵌入表共用同一个 step，可那要求
 * 逐行对应；攒成账以后一行对应多个窗口，共用就不成立了。它每行只被
 * 每个窗口访问一次，本质是个弱偏置，给它一套独立动量没有多少可学的。
 */
static void bp_flush(void)
{
    unsigned int k;
    int n = bp_batchn_now;
    mem_i32 lr = bplr;

    if (n <= 0)
        return;
    for (k = 0; k < BPSZ_TOT; k++)
        bp_settle_one(k, n, lr, bp_advq);
    bp_batchn_now = 0;
}

#endif  /* BP_DEVICE：主机侧的账本和串行路径到此为止 */

/*
 * ===== 按样本并行 =====
 *
 * 每步只有零点几毫秒，一行一个并行区，线程启停的开销正好把它吃回去，
 * 十二个核跑出来还不如一个。换成按样本分：一批 n 个样本，每个线程从头到尾
 * 跑完自己那几个，梯度记在自己账上，最后并到总账再走一步。一个并行区是
 * n 个样本的活，开销摊到千分之几。
 *
 * 中间态必须每线程一份，否则两个线程同时写 bph 就互相覆盖。下面这一整套
 * 用 threadprivate 复制，没有加锁、没有原子写，只有最后合并账时用原子加。
 *
 * 注意力暂时不走：att 的表和 dy 缓冲也是全局的，要一并线程化工作量翻倍，
 * 而实测开不开它读数一样（6.740 对 6.740）。先把并行跑通，mult 再补。
 */
#ifndef BP_DEVICE
static mem_fx pbpxw[BP_CTX * BP_EMB];
static mem_fx pbpx[BP_IN];
static mem_fx pbph[BP_HID];
static mem_fx pbpz[BP_HID];
static mem_fx pbpl[BP_OUT];
static mem_fx pbpdh[BP_HID];
static mem_fx pbpdax[BP_CTX * BP_EMB];
static mem_fx pbpzp[BP_EMB];
static unsigned short pbpctx[BP_CTX];
static mem_i64 pbpge[BP_OUT * BP_EMB];
static mem_i64 pbpg1[BP_HID * BP_IN];   /* 第一层细核的批梯度，尺寸与旧 w1 相同 */
static mem_i64 pbpg2w[BP_HID * BP_L2W];
static mem_fx pba1n[BP_L1];
static mem_fx pba1[BP_L1];
static mem_fx pbda1[BP_L1];
static mem_i64 pbpgs[BP_HID * BP_EMB];
static mem_i64 pbpga1[BP_HID];
static mem_i64 pbpga2[BP_OUT];
static mem_i64 pbpgpos[BP_CTX * BP_EMB];
static mem_fx pbpcfn[BP_IN];
static mem_fx pbpcfd[BP_IN];
static mem_i64 pbcgcf[BP_HID * BP_IN];
static mem_fx pbcvn[BP_HID * BPCV_N];
static mem_fx pbcvc[BP_HID * BPCV_N];
static mem_fx pbpcsn[BP_HID];
static mem_i64 pbcgck[BP_HID * BPCV_N * BPCV_W * BP_EMB];
static mem_i64 pbcgcn[BP_HID * BPCV_N];
static mem_i64 pbcgcs[BP_HID];
/* 输出层概率表：16384 项是 128 KB，放不进栈，只能走线程私有的静态区。 */
static double pbsp[BP_OUT];

/*
 * 线程私有只服务于训练批：那一串 pb* 是每线程一份的批次梯度缓存。
 * 代价很实在——PE 的 TLS 节会按线程整份复制它们，静态链接进 driver 之后
 * 能把 exe 从几百 KB 胀到四百多 MB。只做前向的核（driver）一个都不用，
 * 所以这份声明挂在单独的宏后面：编训练程序时定义 AE_BP_TLS，编核时不定义，
 * 它们就退回普通静态区，既不胀 TLS 也不影响前向。
 */
#if defined(_OPENMP) && defined(AE_BP_TLS)
#pragma omp threadprivate(pbpxw, pbpx, pbph, pbpz, pbpl, pbpdh, pbpdax, \
                          pbpzp, pbpctx, pbpge, pbpg1, pbpgs,     \
                          pbpga1, pbpga2, pbpgpos,               \
                          pbpcfn, pbpcfd, pbcgcf,                \
                          pba1n, pba1, pbda1, pbpg2w,             \
                          pbcvn, pbcvc, pbcgck, pbcgcs, pbcgcn, pbpcsn, \
                          pbsp)
#endif  /* _OPENMP && AE_BP_TLS */
#endif

/* 摊开给线程：主机 NT=1、T0=0，就是原来那一条一条的串行。 */
BP_PPF void pp_put(const unsigned short *ctx)
{
    unsigned int n;

    for (n = BP_T0; n < (unsigned int)(BP_CTX * BP_EMB); n += BP_NT) {
        unsigned int t = n / BP_EMB;
        unsigned int k = n % BP_EMB;
        const mem_fx *row = &bpe[(size_t)ctx[t] * BP_EMB];
        /* 输入侧增量（快+连接那本账）：只进上下文，不进输出打分。
         * 慢记忆（bpe）继续走 Adam 管判别；这一份由连接账按频次攒、按保留率漏。 */
        mem_fx add = bp_qi != NULL ? (mem_fx)bp_qi[(size_t)ctx[t] * BP_EMB + k] : 0;

        pbpctx[t] = ctx[t];
        pbpxw[n] = (mem_fx)bp_acv((mem_i64)row[k] + (mem_i64)add + bppos[n]);
    }
    BP_SYNC();
}

BP_PPF void pp_run(void)
{
    unsigned int n;
    unsigned int m;
    unsigned int u;
    unsigned int i;
    unsigned int k;
    unsigned int i2;
    int base = BP_CTX - 1;

    for (n = BP_T0; n < (unsigned int)(ATT_TAIL * BP_EMB); n += BP_NT) {
        int t = base - (ATT_TAIL - 1) + (int)(n / BP_EMB);

        i2 = n % BP_EMB;
        pbpx[n] = (t >= 0 && t < BP_CTX) ? pbpxw[(size_t)t * BP_EMB + i2] : 0;
    }
    for (n = (unsigned int)(ATT_TAIL * BP_EMB) + BP_T0; n < (unsigned int)BP_IN;
         n += BP_NT)
        pbpx[n] = 0;
    BP_SYNC();
    for (n = BP_T0; n < (unsigned int)(ATT_TAIL * BP_EMB); n += BP_NT) {
        unsigned int f = n / BP_EMB;
        const mem_fx *e0 = &pbpx[(size_t)f * BP_EMB];
        const mem_fx *em = f > 0 ? &pbpx[(size_t)(f - 1) * BP_EMB] : e0;
        i2 = n % BP_EMB;
        mem_i64 v = ((mem_i64)e0[i2] - em[i2]) * 4;
        mem_i64 a = v < 0 ? -v : v;

        pbpcfn[n] = (mem_fx)bp_acv(v);
        pbpcfd[n] = (mem_fx)((v * BONE) / (BONE + a));
    }
    BP_SYNC();
    for (m = BP_T0; m < (unsigned int)(BP_HID * BPCV_N); m += BP_NT) {
        unsigned int uu = m / (unsigned int)BPCV_N;
        unsigned int n2 = m % (unsigned int)BPCV_N;
        mem_i64 s = 0;
        mem_i64 a;
        unsigned int j2;

        for (j2 = 0; j2 < BPCV_W; j2++)
            for (i = 0; i < (unsigned int)BP_EMB; i++)
                s += (mem_i64)bpcvk[(((size_t)uu * BPCV_N + n2) * BPCV_W +
                                    (size_t)j2) * BP_EMB + i] *
                     pbpx[(size_t)BPCV_FRAME(n2, j2) * BP_EMB + i];
        pbcvn[m] = (mem_fx)bp_acv(s >> BSHIFT);
        a = pbcvn[m] < 0 ? -(mem_i64)pbcvn[m] : (mem_i64)pbcvn[m];
        pbcvc[m] = (mem_fx)(((mem_i64)pbcvn[m] * BONE) / (BONE + a));
    }
    BP_SYNC();
    /* 第一层细切片，与串行同构：环形成员、每段 BP_L1W 维。 */
    for (k = BP_T0; k < (unsigned int)BP_L1; k += BP_NT) {
        mem_i64 s = 0;
        const mem_fx *w = &bpw1[(size_t)k * BP_L1W];
        unsigned int j2;

        for (j2 = 0; j2 < (unsigned int)BP_L1W; j2++)
            s += ((mem_i64)w[j2] *
                  pbpx[(size_t)((k * BP_L1W + j2) & (BP_IN - 1))]) >> BSHIFT;
        pba1n[k] = (mem_fx)bp_acv(s);
        {
            mem_i64 a = pba1n[k] < 0 ? -(mem_i64)pba1n[k] : (mem_i64)pba1n[k];

            pba1[k] = (mem_fx)(((mem_i64)pba1n[k] * BONE) / (BONE + a));
        }
    }
    BP_SYNC();
    for (u = BP_T0; u < BP_HID; u += BP_NT) {
        mem_i64 z = bpb1[u];
        const mem_fx *w = &bpw2[(size_t)u * BP_L2W];

        for (i = 0; i < (unsigned int)BP_L2W; i++)
            z += ((mem_i64)w[i] *
                  pba1[(size_t)((i * BP_HID + u) & (BP_L1 - 1))]) >> BSHIFT;
        if (!bp_cf_off) {
            const mem_fx *c = &bpcfw[(size_t)u * BP_IN];
            mem_i64 ds = 0;

            for (i = 0; i < (unsigned int)BP_IN; i++)
                ds += ((mem_i64)c[i] * pbpcfd[i]) >> BSHIFT;
            pbpcsn[u] = (mem_fx)bp_acv(ds);
            z += ((mem_i64)bpcs[u] * pbpcsn[u]) >> BSHIFT;
            for (i = 0; i < (unsigned int)BPCV_N; i++)
                z += ((mem_i64)bpcn[(size_t)u * BPCV_N + i] *
                      pbcvc[(size_t)u * BPCV_N + i]) >> BSHIFT;
        }
        pbpz[u] = (mem_fx)bp_acv(z);
        {
            mem_i64 a = pbpz[u] < 0 ? -(mem_i64)pbpz[u] : (mem_i64)pbpz[u];

            pbph[u] = (mem_fx)((mem_i64)pbpz[u] * BONE / (BONE + a));
        }
    }
    BP_SYNC();
    for (k = BP_T0; k < (unsigned int)BP_EMB; k += BP_NT) {
        mem_i64 s = 0;

        for (u = 0; u < BP_HID; u++)
            s += (mem_i64)bpwp[(size_t)u * BP_EMB + k] * pbph[u];
        pbpzp[k] = (mem_fx)bp_acv(s >> BSHIFT);
    }
    BP_SYNC();
    for (i = BP_T0; i < (unsigned int)BP_OUT; i += BP_NT) {
        mem_i64 s = bpb2[i];
        const mem_fx *w = &bpe[(size_t)i * BP_EMB];

        for (k = 0; k < (unsigned int)BP_EMB; k++)
            s += ((mem_i64)w[k] * pbpzp[k]) >> BSHIFT;
        pbpl[i] = (mem_fx)bp_lc(s);
    }
    BP_SYNC();
}

#ifdef BP_DEVICE
/* 稀疏通道索引表在动态共享内存里的起点，避开每窗 BP_IN 份 px/din。 */
#define SPIOFF (NT * BP_IN)
/*
 * 批前向：一块吃 BP_TILE 个窗，权重外层、窗内层。
 *
 * 与 pp_run 同一份公式、同一累加次序（k 升序），只把循环次序反过来：
 * 一份权重读一次，喂满整块的所有窗，搬运摊薄 BP_TILE 倍。
 * 结果落在 g_bst[blockIdx.x * BP_TILE + t]，逐窗状态与 g_st 同构，
 * 交给 pp_back 时回拷即可。
 */
__device__ unsigned long long g_tm[16];
/* 设备侧的"关注意力"开关：主机那个 bp_noatt 不在这一编译侧。 */
__device__ int g_noatt = 0;
/*
 * 设备侧 LAG 段：卷积子核响应 → V→K→Q 链式 → 三值网络输入。
 * 数学与主机 mem_net_lag 同一套（project_math.c:351），这里只是设备可调用。
 * 权重 g_lagw 由主机 bplagw 拷上来；布局同一份：
 *   [wq: 16×LAGN][wk: 16×LAGN][wv: 16×LAGN][mk: 16×16][mq: 16×16]
 */
__device__ int g_lag_on = 0;
/* 并进三值输入的增益，Q20：BONE = 1.0，即机制原样并进，不放大也不压缩。 */
__device__ mem_fx g_lag_g = BONE;
__device__ int g_lag_dbg = 0;       /* |v| 的最大值，Q20，给主机读 */
__device__ int g_lag_dbg2 = 0;      /* |cv_c| 的最大值，Q20，给主机读 */
__device__ int g_lag_dbg3 = 0;      /* |dvp| 的最大值，Q20，给主机读 */
__device__ int g_nuc_max = 0;       /* 一块内「活跃集并集」的最大行数，给主机读：
                                     * 记账是按并集记的（见 pp_back_sp），
                                     * 并集越大，每窗多记的账越多。 */

void lag_dev_open(void)
{
    const char *e = getenv("AELAG");
    const char *ge;
    mem_fx g = BONE;
    int one = 1;

    if (e != NULL && e[0] == '0') {
        fprintf(stderr, "LAG：关（默认开，只有显式 AELAG=0 才关）\n");
        return;
    }
    if (g_lag_on)
        return;
    ge = getenv("AELAG_G");
    if (ge != NULL && ge[0] != '\0')
        g = (mem_fx)atoi(ge);
    cudaMemcpyToSymbol(g_lag_g, &g, sizeof(mem_fx));
    cudaMemcpyToSymbol(g_lag_on, &one, sizeof(int));
    fprintf(stderr, "LAG：设备段已接，增益 %d\n", (int)g);
}

#define __TMARK(i) __syncthreads(); if (threadIdx.x == 0) { unsigned long long _c = clock64(); atomicAdd((unsigned long long *)&g_tm[i], _c - g_tc); g_tc = _c; }

static __device__ mem_fx bp_soft(mem_i64 v)
{
    mem_i64 a = v < 0 ? -v : v;

    return (mem_fx)((v * BONE) / (BONE + a));
}
#define BSOFT(v) bp_soft((mem_i64)(v))
/*
 * 模板按窗数实例化：NT 是编译期常量，窗循环可完全展开，
 * 每窗的累加器（acc/ds）落在寄存器里，不落 local memory。
 * off 是本批在本块状态池里的起点。
 */
/* 直读项：窗口末尾 BP_DR_W 个词的嵌入取平均，Q16，和 zp 同档。 */
template <int NT>
static __device__ mem_i64 bp_dr_k(const struct bp_dev_st *s, unsigned int k)
{
    mem_i64 a = 0;
    int j;

    for (j = 0; j < BP_DR_W; j++)
        a += (mem_i64)bpe[(size_t)s->ctx[BP_CTX - BP_DR_W + j] * BP_EMB + k];
    return (((a / BP_DR_W) * (mem_i64)BP_DR_GAIN) >> MEM_FX_BITS);
}

template <int NT>
static __device__ void pp_batch_t(const unsigned short *ctxs, int off)
{
    struct bp_dev_st *bs = &g_bst[(size_t)bp_slot() * BP_TILE + off];
    extern __shared__ int sh[];
    /* LAG 三段的输出按窗放着，组合层要读 */
    static __shared__ mem_fx s_lagv[BP_TILE * BP_LAGD];
    static __shared__ mem_fx s_lagk[BP_TILE * BP_LAGD];
    static __shared__ mem_fx s_lagq[BP_TILE * BP_LAGD];
    int t, n, m, u, i, k, j2;
    unsigned int tt, kk;

#pragma unroll
    for (t = 0; t < NT; t++) {
        for (n = threadIdx.x; n < BP_CTX * BP_EMB; n += blockDim.x)
            bs[t].dax[n] = 0;
    }
    __syncthreads();
#pragma unroll
    for (t = 0; t < NT; t++) {
        for (n = threadIdx.x; n < BP_CTX * BP_EMB; n += blockDim.x) {
            tt = (unsigned int)n / BP_EMB;
            kk = (unsigned int)n % BP_EMB;
            {
                unsigned short c = ctxs[(size_t)t * BP_CTX + tt];
                mem_fx add = bp_qi != NULL ? (mem_fx)bp_qi[(size_t)c * BP_EMB + kk] : 0;

                bs[t].ctx[tt] = c;
                bs[t].pxw[n] =
                    (mem_fx)bp_acv((mem_i64)bpe[(size_t)c * BP_EMB + kk] +
                                      (mem_i64)add + bppos[n]);
            }
        }
    }
    __syncthreads();
#pragma unroll
    for (t = 0; t < NT; t++) {
        struct bp_dev_st *s = &bs[t];

        /*
         * 整窗读满 · 位置保留版。
         * 上一版（段均值）把 8 个位置的顺序平均掉了：内容进来了，位置没了，
         * 规则（谁在谁后面）失去载体，实测 1.6M 样本只降 0.41 nat、比旧链还慢。
         * 这一版换成"64 个位置 × 每个位置 8 维"：512 维仍然不变，但每个位置
         * 独占一个 8 维槽（q 是帧内第几个位置，d 是这一位置的维组），位置和顺序
         * 原样保留，只把每个词的 64 维压成 8 维。
         * 布局：px[f*64 + q*8 + d]，f=帧(8)，q=帧内位置(8)，d=维组(8)。
         */
        for (n = threadIdx.x; n < ATT_TAIL * BP_EMB; n += blockDim.x) {
            const int POSF = BP_CTX / ATT_TAIL;   /* 每帧位置数 8 */
            const int DG = BP_EMB / POSF;         /* 每位置维组数 8 */
            unsigned int f = (unsigned int)n / BP_EMB;
            unsigned int r = (unsigned int)n % BP_EMB;
            unsigned int q = r / (unsigned int)DG;
            unsigned int d = r % (unsigned int)DG;
            int tpos = (int)f * POSF + (int)q;
            int j;
            mem_i64 acc = 0;

            for (j = 0; j < DG; j++)
                acc += (mem_i64)s->pxw[(size_t)tpos * BP_EMB + (int)d * DG + j];
            s->px[n] = (mem_fx)(acc / DG);
        }
        __syncthreads();
        for (n = threadIdx.x; n < ATT_TAIL * BP_EMB; n += blockDim.x) {
            unsigned int f = (unsigned int)n / BP_EMB;
            unsigned int i2 = (unsigned int)n % BP_EMB;
            const mem_fx *e0 = &s->px[(size_t)f * BP_EMB];
            const mem_fx *em = f > 0 ? &s->px[(size_t)(f - 1) * BP_EMB] : e0;
            mem_i64 v = ((mem_i64)e0[i2] - em[i2]) * 4;
            mem_i64 a = v < 0 ? -v : v;

            s->cf_n[n] = (mem_fx)bp_acv(v);
            s->cf_d[n] = (mem_fx)((v * BONE) / (BONE + a));
        }
        __syncthreads();
        for (n = threadIdx.x; n < BP_IN; n += blockDim.x)
            sh[t * BP_IN + n] = s->px[n];
    }
    __syncthreads();
    /* 第二段：六个子核的局部卷积，一份 cvk 喂满 NT 个窗。 */
    for (m = threadIdx.x; m < BP_HID * BPCV_N; m += blockDim.x) {
        int uu = m / BPCV_N;
        int n2 = m % BPCV_N;
        mem_i64 acc[NT];

#pragma unroll
        for (t = 0; t < NT; t++)
            acc[t] = 0;
        for (j2 = 0; j2 < BPCV_W; j2++)
            for (i = 0; i < BP_EMB; i++) {
                mem_i64 wv = bpcvk[((size_t)(uu * BPCV_N + n2) * BPCV_W + j2) *
                                   BP_EMB + i];

#pragma unroll
                for (t = 0; t < NT; t++)
                    acc[t] += wv * sh[t * BP_IN + BPCV_FRAME(n2, j2) * BP_EMB + i];
            }
#pragma unroll
        for (t = 0; t < NT; t++) {
            int v = bp_acv(acc[t] >> BSHIFT);

            bs[t].cv_n[m] = (mem_fx)v;
            bs[t].cv_c[m] = BSOFT(v);
        }
    }
    __syncthreads();
    /*
     * 卷积之后、三值输入之前：LAG 那一段（V→K→Q 依次接）。
     * 输入是这一窗自己的子核响应 cv_c，按滞后切三份：Q 取 0/1、K 取 2/3、V 取 4/5。
     * 输出留在共享里，组合层按单元并进 acc（每 16 个单元共享一维）。
     */
    if (g_lag_on) {
        const mem_u32 ns = (mem_u32)BP_LAGN;
        const mem_fx *wq = bplagw;
        const mem_fx *wk = bplagw + (size_t)BP_LAGD * ns;
        const mem_fx *wv = bplagw + (size_t)2 * BP_LAGD * ns;
        const mem_fx *mk = bplagw + (size_t)3 * BP_LAGD * ns;
        const mem_fx *mq = mk + (size_t)BP_LAGD * BP_LAGD;
        int stage;

        for (stage = 0; stage < 3; stage++) {
            for (n = threadIdx.x; n < NT * BP_LAGD; n += blockDim.x) {
                int tw = n / BP_LAGD;
                int jd = n % BP_LAGD;
                const mem_fx *w = (stage == 0) ? wv : ((stage == 1) ? wk : wq);
                int lag0 = (stage == 0) ? 4 : ((stage == 1) ? 2 : 0);
                mem_i64 a = 0;
                mem_u32 e;
                int m2;

                for (e = 0; e < ns; e++) {
                    int unit = (int)(e >> 1);
                    /* 这里不 >>4：设备按 BSHIFT=20 移位，比 mem_mul64 的 16 位多砍 16×，
                     * 取原档正好把它补回来，末段才够满量程。 */
                    /* 按机制本身的口径：主机 mem_net_lag 收到的就是 cv 右移四位后的值，
                     * 不额外放大，能力多大就多大。 */
                    mem_fx sb = (mem_fx)(bs[tw].cv_c[(size_t)unit * BPCV_N + lag0 +
                                                       (int)(e & 1)] >> 4);
                    if (e == 0) {
                        int as = (int)(sb < 0 ? -sb : sb);

                        atomicMax(&g_lag_dbg2, as);
                    }

                    a += ((mem_i64)w[(size_t)jd * ns + e] * sb) >> BSHIFT;
                }
                if (stage == 1)
                    for (m2 = 0; m2 < BP_LAGD; m2++)
                        a += ((mem_i64)mk[(size_t)jd * BP_LAGD + m2] *
                              s_lagv[tw * BP_LAGD + m2]) >> BSHIFT;
                if (stage == 2)
                    for (m2 = 0; m2 < BP_LAGD; m2++)
                        a += ((mem_i64)mq[(size_t)jd * BP_LAGD + m2] *
                              s_lagk[tw * BP_LAGD + m2]) >> BSHIFT;
                {
                    mem_fx pre = bp_acv((mem_fx)(a * 16));
                    mem_fx y = BSOFT(pre);

                    if (stage == 0) {
                        int ay = (int)(y < 0 ? -y : y);

                        atomicMax(&g_lag_dbg, ay);
                        bs[tw].lagp[jd] = pre;
                        bs[tw].lagv[jd] = y;
                    }
                    if (stage == 0)
                        s_lagv[tw * BP_LAGD + jd] = y;
                    else if (stage == 1)
                        s_lagk[tw * BP_LAGD + jd] = y;
                    else
                        s_lagq[tw * BP_LAGD + jd] = y;
                }
            }
            __syncthreads();
        }
    }
    /* 第三段：第一层细切片，一份 w1 行喂满 NT 个窗。 */
    for (k = threadIdx.x; k < BP_L1; k += blockDim.x) {
        const mem_fx *w = &bpw1[(size_t)k * BP_L1W];
        mem_i64 acc[NT];

#pragma unroll
        for (t = 0; t < NT; t++)
            acc[t] = 0;
        for (j2 = 0; j2 < BP_L1W; j2++) {
            int pi = (k * BP_L1W + j2) & (BP_IN - 1);
            mem_i64 wv = w[j2];

#pragma unroll
            for (t = 0; t < NT; t++)
                acc[t] += (wv * sh[t * BP_IN + pi]) >> BSHIFT;
        }
#pragma unroll
        for (t = 0; t < NT; t++) {
            bs[t].a1n[k] = (mem_fx)bp_acv(acc[t]);
            bs[t].a1[k] = BSOFT(bp_acv(acc[t]));
        }
    }
    __syncthreads();
#pragma unroll
    for (t = 0; t < NT; t++)
        for (n = threadIdx.x; n < BP_IN; n += blockDim.x)
            sh[t * BP_IN + n] = bs[t].cf_d[n];
    __syncthreads();
    /* 第四段：组合层，一份 w2 行 + 一份 cfw 行喂满 NT 个窗。 */
    for (u = threadIdx.x; u < BP_HID; u += blockDim.x) {
        const mem_fx *w = &bpw2[(size_t)u * BP_L2W];
        mem_i64 acc[NT];

#pragma unroll
        for (t = 0; t < NT; t++)
            acc[t] = bpb1[u];
        for (i = 0; i < BP_L2W; i++) {
            int ai = (i * BP_HID + u) & (BP_L1 - 1);
            mem_i64 wv = w[i];

#pragma unroll
            for (t = 0; t < NT; t++)
                acc[t] += (wv * bs[t].a1[ai]) >> BSHIFT;
        }
        if (!bp_cf_off) {
            const mem_fx *c = &bpcfw[(size_t)u * BP_IN];
            mem_i64 ds[NT];

#pragma unroll
            for (t = 0; t < NT; t++)
                ds[t] = 0;
            for (i = 0; i < BP_IN; i++) {
                mem_i64 wv = c[i];

#pragma unroll
                for (t = 0; t < NT; t++)
                    ds[t] += (wv * sh[t * BP_IN + i]) >> BSHIFT;
            }
#pragma unroll
            for (t = 0; t < NT; t++) {
                int csn = bp_acv(ds[t]);

                bs[t].cs_n[u] = (mem_fx)csn;
                acc[t] += ((mem_i64)bpcs[u] * csn) >> BSHIFT;
            }
            for (i = 0; i < BPCV_N; i++) {
                mem_i64 wv = bpcn[(size_t)u * BPCV_N + i];

#pragma unroll
                for (t = 0; t < NT; t++)
                    acc[t] += (wv * bs[t].cv_c[(size_t)u * BPCV_N + i]) >> BSHIFT;
            }
        }
        /* LAG 末段 V 并进三值输入：每 BP_LAGD 个单元共享一维，增益 g_lag_g。 */
        if (g_lag_on)
            for (t = 0; t < NT; t++)
                acc[t] += ((mem_i64)g_lag_g *
                           s_lagv[t * BP_LAGD + (u & (BP_LAGD - 1))]) >> BSHIFT;
#pragma unroll
        for (t = 0; t < NT; t++) {
            int z = bp_acv(acc[t]);

            bs[t].z[u] = (mem_fx)z;
            bs[t].h[u] = BSOFT(z);
        }
    }
    __syncthreads();
    /* 第五段：汇回嵌入宽。
     * 稠密：一份 wp 列喂满 NT 个窗。
     * 稀疏（g_spk>0）：每窗先选 |h| 最大的 g_spk 个通道，只对这几行求和——
     * 权重读量从 BP_HID 行降到 g_spk 行，等于把「激活」之外的通道真正关掉。
     */
    if (g_spk > 0) {
        int nk = g_spk > BP_SK ? BP_SK : g_spk;

        __syncthreads();
        for (t = 0; t < NT; t++) {
            if ((int)threadIdx.x == t) {
                mem_i64 hv[BP_SK];
                int ix[BP_SK];
                int j, uu;

                for (j = 0; j < nk; j++) {
                    hv[j] = -1;
                    ix[j] = -1;
                }
                for (uu = 0; uu < BP_HID; uu++) {
                    mem_i64 a = bs[t].h[uu];

                    a = a < 0 ? -a : a;
                    if (a <= hv[nk - 1])
                        continue;
                    for (j = nk - 1; j > 0 && hv[j - 1] < a; j--) {
                        hv[j] = hv[j - 1];
                        ix[j] = ix[j - 1];
                    }
                    hv[j] = a;
                    ix[j] = uu;
                }
                for (j = 0; j < nk; j++)
                    sh[SPIOFF + t * BP_SK + j] = ix[j];
                for (j = 0; j < nk; j++)
                    g_spi[((size_t)(bp_slot() * BP_TILE + t)) * BP_SK + j] =
                        (unsigned short)ix[j];
            }
        }
        __syncthreads();
        for (k = threadIdx.x; k < BP_EMB; k += blockDim.x) {
            mem_i64 acc[NT];
            int j;

#pragma unroll
            for (t = 0; t < NT; t++)
                acc[t] = 0;
            for (j = 0; j < nk; j++)
#pragma unroll
                for (t = 0; t < NT; t++) {
                    int u = sh[SPIOFF + t * BP_SK + j];

                    if (u >= 0)
                        acc[t] += (mem_i64)bpwp[(size_t)u * BP_EMB + k] * bs[t].h[u];
                }
#pragma unroll
            for (t = 0; t < NT; t++) {
                bs[t].zp[k] = (mem_fx)bp_fc((mem_i64)bp_acv(acc[t] >> BSHIFT) + bp_dr_k<NT>(&bs[t], k));
                sh[t * BP_EMB + k] = (int)bs[t].zp[k];
            }
        }
        __syncthreads();
    } else {
    for (k = threadIdx.x; k < BP_EMB; k += blockDim.x) {
        mem_i64 acc[NT];

#pragma unroll
        for (t = 0; t < NT; t++)
            acc[t] = 0;
        for (u = 0; u < BP_HID; u++) {
            mem_i64 wv = bpwp[(size_t)u * BP_EMB + k];

#pragma unroll
            for (t = 0; t < NT; t++)
                acc[t] += wv * bs[t].h[u];
        }
#pragma unroll
        for (t = 0; t < NT; t++) {
            bs[t].zp[k] = (mem_fx)bp_fc((mem_i64)bp_acv(acc[t] >> BSHIFT) + bp_dr_k<NT>(&bs[t], k));
            sh[t * BP_EMB + k] = (int)bs[t].zp[k];
        }
    }
    }
    __syncthreads();    /* 第六段：输出层，一份 e 行喂满 NT 个窗。 */
    for (i = threadIdx.x; i < BP_OUT; i += blockDim.x) {
        const mem_fx *w = &bpe[(size_t)i * BP_EMB];
        mem_i64 acc[NT];

#pragma unroll
        for (t = 0; t < NT; t++)
            acc[t] = bpb2[i];
        for (k = 0; k < BP_EMB; k++) {
            mem_i64 wv = w[k];

#pragma unroll
            for (t = 0; t < NT; t++)
                acc[t] += (wv * sh[t * BP_EMB + k]) >> BSHIFT;
        }
#pragma unroll
        for (t = 0; t < NT; t++)
            bs[t].l[i] = (mem_fx)bp_lc(acc[t]);
    }
    __syncthreads();
}

static __device__ void pp_run_batch(const unsigned short *ctxs, int nt)
{
    int i;

    if (nt <= 0)
        return;
    if (nt == BP_TILE) {
        pp_batch_t<BP_TILE>(ctxs, 0);
        return;
    }
    for (i = 0; i < nt; i++)
        pp_batch_t<1>(ctxs + (size_t)i * BP_CTX, i);
}

/*
 * 批版输出层梯度：NT 窗各一张概率表。
 * 最大值与指数按窗并行；归一化那一步仍由每窗一个线程按 0..BP_OUT-1
 * 顺序走，与单窗实现逐位同序；dlog 落在 g_bst 的每窗状态里。
 */
/* 突触直读（理论实现）：表在显存里常驻，批前向算完 logit 就按密度直接叠偏置，
 * 不经隐层转译。AESYN 指向 .syn 才打开，关掉时整条路径不碰。 */
__device__ int g_syn_on = 0;
/* 连接账的接口：训练器把它的显存指针拷进来，突触命中时往这里记输入。 */
__device__ mem_i32 *g_fast = NULL;
/* 读口（慢→快）：慢表算出的输入侧误差单独记一本，只有快表可以读。 */
__device__ mem_i32 *g_pqi = NULL;
__device__ double g_syn_gain = 1.0;
__device__ double g_syn_unit = 1048576.0;
__device__ int *g_syn_head = NULL;
__device__ unsigned short *g_syn_b = NULL;
__device__ unsigned int *g_syn_c = NULL;
__device__ int *g_syn_n = NULL;
__device__ unsigned long long *g_syn_row = NULL;

void syn_open_env(void)
{
    const char *p = getenv("AESYN");
    const char *ge = getenv("AEGAIN");
    const char *ue = getenv("AEU");
    FILE *f;
    unsigned int n = 0, i;
    unsigned short a, b;
    unsigned int c;
    char mg[4];
    int *head, *nxt;
    unsigned short *tb;
    unsigned int *tc;
    unsigned long long *row;
    void *dev;
    int one = 1;
    double gain = 1.0, unit = 1048576.0;

    if (p == NULL || p[0] == '\0') {
        /* 默认开：没给 AESYN 就用仓库里那份扫好的表；AESYN=off 才是关。 */
        p = "lab/lrprobe/train3m.syn";
    }
    if (strcmp(p, "off") == 0) {
        fprintf(stderr, "突触直读：关（AESYN=off）\n");
        return;
    }
    if (ge != NULL && ge[0] != '\0')
        gain = atof(ge);
    if (ue != NULL && ue[0] != '\0')
        unit = atof(ue);
    f = fopen(p, "rb");
    if (f == NULL) {
        fprintf(stderr, "突触表打不开：%s\n", p);
        return;
    }
    if (fread(mg, 1, 4, f) != 4 || mg[0] != 'S' || mg[1] != 'Y' || mg[2] != 'N' ||
        mg[3] != '1' || fread(&n, 4, 1, f) != 1 || n == 0) {
        fclose(f);
        fprintf(stderr, "突触表头不对：%s\n", p);
        return;
    }
    head = (int *)malloc(sizeof(int) * BP_OUT);
    row = (unsigned long long *)calloc(BP_OUT, sizeof(unsigned long long));
    tb = (unsigned short *)malloc(sizeof(unsigned short) * 2 * n);
    tc = (unsigned int *)malloc(sizeof(unsigned int) * 2 * n);
    nxt = (int *)malloc(sizeof(int) * 2 * n);
    if (head == NULL || row == NULL || tb == NULL || tc == NULL || nxt == NULL) {
        fclose(f);
        fprintf(stderr, "突触表内存不够\n");
        return;
    }
    for (i = 0; i < BP_OUT; i++)
        head[i] = -1;
    {
        unsigned short *pa = (unsigned short *)malloc(sizeof(unsigned short) * n);
        unsigned short *pb = (unsigned short *)malloc(sizeof(unsigned short) * n);
        unsigned int *pc = (unsigned int *)malloc(sizeof(unsigned int) * n);

        if (pa == NULL || pb == NULL || pc == NULL) {
            fclose(f);
            fprintf(stderr, "突触表内存不够\n");
            return;
        }
        /* 落盘是"先整列 a、再整列 b、再整列 cnt"，不是逐条三元组。 */
        if (fread(pa, 2, n, f) != n || fread(pb, 2, n, f) != n ||
            fread(pc, 4, n, f) != n) {
            fclose(f);
            fprintf(stderr, "突触表读不全：%s\n", p);
            return;
        }
        fclose(f);
        for (i = 0; i < n; i++) {
            a = pa[i];
            b = pb[i];
            c = pc[i];
            if ((int)a >= BP_OUT || (int)b >= BP_OUT)
                continue;
            tb[2 * i] = b; tc[2 * i] = c; nxt[2 * i] = head[a]; head[a] = (int)(2 * i);
            row[a] += c;
            tb[2 * i + 1] = a; tc[2 * i + 1] = c; nxt[2 * i + 1] = head[b];
            head[b] = (int)(2 * i + 1);
            row[b] += c;
        }
        free(pa); free(pb); free(pc);
    }

    dev = NULL;
    if (cudaMalloc(&dev, sizeof(int) * BP_OUT) != cudaSuccess)
        goto fail;
    cudaMemcpy(dev, head, sizeof(int) * BP_OUT, cudaMemcpyHostToDevice);
    cudaMemcpyToSymbol(g_syn_head, &dev, sizeof(void *));
    dev = NULL;
    if (cudaMalloc(&dev, sizeof(unsigned long long) * BP_OUT) != cudaSuccess)
        goto fail;
    cudaMemcpy(dev, row, sizeof(unsigned long long) * BP_OUT, cudaMemcpyHostToDevice);
    cudaMemcpyToSymbol(g_syn_row, &dev, sizeof(void *));
    dev = NULL;
    if (cudaMalloc(&dev, sizeof(unsigned short) * 2 * n) != cudaSuccess)
        goto fail;
    cudaMemcpy(dev, tb, sizeof(unsigned short) * 2 * n, cudaMemcpyHostToDevice);
    cudaMemcpyToSymbol(g_syn_b, &dev, sizeof(void *));
    dev = NULL;
    if (cudaMalloc(&dev, sizeof(unsigned int) * 2 * n) != cudaSuccess)
        goto fail;
    cudaMemcpy(dev, tc, sizeof(unsigned int) * 2 * n, cudaMemcpyHostToDevice);
    cudaMemcpyToSymbol(g_syn_c, &dev, sizeof(void *));
    dev = NULL;
    if (cudaMalloc(&dev, sizeof(int) * 2 * n) != cudaSuccess)
        goto fail;
    cudaMemcpy(dev, nxt, sizeof(int) * 2 * n, cudaMemcpyHostToDevice);
    cudaMemcpyToSymbol(g_syn_n, &dev, sizeof(void *));
    cudaMemcpyToSymbol(g_syn_gain, &gain, sizeof(double));
    cudaMemcpyToSymbol(g_syn_unit, &unit, sizeof(double));
    cudaMemcpyToSymbol(g_syn_on, &one, sizeof(int));
    fprintf(stderr, "突触表上显存：%u 格 / gain=%.3g unit=%.6g\n", n, gain, unit);
    free(head); free(row); free(tb); free(tc); free(nxt);
    return;

fail:
    fprintf(stderr, "突触表上显存失败\n");
    free(head); free(row); free(tb); free(tc); free(nxt);
}

static __device__ void syn_bias_dev(struct bp_dev_st *s, int tgt)
{
    int a = (int)s->ctx[BP_CTX - 1];
    unsigned long long rs;
    int e;

    if (!g_syn_on)
        return;
    rs = g_syn_row[a];
    if (!rs)
        return;
    for (e = g_syn_head[a]; e >= 0; e = g_syn_n[e]) {
        double d = (double)g_syn_c[e] / (double)rs;
        mem_i64 v = (mem_i64)s->l[g_syn_b[e]] +
                    (mem_i64)(g_syn_gain * d * g_syn_unit);

        if (v > 2147483000LL)
            v = 2147483000LL;
        if (v < -2147483000LL)
            v = -2147483000LL;
        s->l[g_syn_b[e]] = (mem_fx)v;
        /*
         * 直连突触与连接账通电：这条边真的指向本窗要预测的词，才给目的地
         * 行按密度把来源词的内容记一笔（输入，不是能力）。其余边只影响
         * 当下判断，不在账上长肉——否则等于把整张表抄一遍。
         */
        if (g_fast != NULL && (int)g_syn_b[e] == tgt) {
            size_t rb = (size_t)tgt * BP_EMB;
            size_t ra = (size_t)a * BP_EMB;
            int k;

            for (k = 0; k < BP_EMB; k++) {
                long long inc = (long long)(d * (double)bpe[ra + k]);

                atomicAdd((int *)&g_fast[rb + k], (int)inc);
            }
        }
    }
}

template <int NT>
static __device__ void pp_grad_batch(const unsigned int *tgts, int *loss,
                                     mem_fx *dlogs, double *lps, int off)
{
    struct bp_dev_st *bs = &g_bst[(size_t)bp_slot() * BP_TILE + off];
    __shared__ double ssum[NT];
    int t, i;
    long long n;

    if (g_syn_on && threadIdx.x == 0) {
        for (t = 0; t < NT; t++)
            syn_bias_dev(&bs[t], (int)tgts[t]);
    }
    __syncthreads();

    if (threadIdx.x < (unsigned int)NT) {
        t = (int)threadIdx.x;
        bs[t].lmx = (int)bs[t].l[0];
    }
    __syncthreads();
    for (n = threadIdx.x; n < (long long)NT * BP_OUT; n += blockDim.x) {
        t = (int)(n / BP_OUT);
        i = (int)(n % BP_OUT);
        atomicMax(&bs[t].lmx, (int)bs[t].l[i]);
    }
    __syncthreads();
    for (n = threadIdx.x; n < (long long)NT * BP_OUT; n += blockDim.x) {
        t = (int)(n / BP_OUT);
        i = (int)(n % BP_OUT);
        bs[t].sp[i] = exp((double)bs[t].l[i] / (double)BONE -
                          (double)bs[t].lmx / (double)BONE);
    }
    __syncthreads();
    if (threadIdx.x < (unsigned int)NT) {
        t = (int)threadIdx.x;
        {
            double s = 0.0;

            for (i = 0; i < BP_OUT; i++)
                s += bs[t].sp[i];
            ssum[t] = s;
        }
    }
    __syncthreads();
    if (threadIdx.x < (unsigned int)NT) {
        t = (int)threadIdx.x;
        {
            double pt = bs[t].sp[tgts[t]] / ssum[t];
            double lp = log(pt > 1e-12 ? pt : 1e-12);
            int l = (int)(-lp * 1000.0);

            if (l > BP_LOSS_CAP)
                l = BP_LOSS_CAP;
            if (loss != NULL)
                loss[t] = l;
            if (lps != NULL)
                lps[t] = lp;
        }
    }
    __syncthreads();
    for (n = threadIdx.x; n < (long long)NT * BP_OUT; n += blockDim.x) {
        t = (int)(n / BP_OUT);
        i = (int)(n % BP_OUT);
        {
            double pi = bs[t].sp[i] / ssum[t];

            bs[t].dlog[i] =
                (mem_fx)(((i == (int)(tgts[t] & 0xFFFFFFFFu) ? 1.0 : 0.0) - pi) *
                         (double)BONE);
        }
    }
    __syncthreads();
    if (dlogs != NULL) {
        for (n = threadIdx.x; n < (long long)NT * BP_OUT; n += blockDim.x) {
            t = (int)(n / BP_OUT);
            i = (int)(n % BP_OUT);
            dlogs[(size_t)t * BP_OUT + i] = bs[t].dlog[i];
        }
        __syncthreads();
    }
}
/*
 * 批版反向：与 pp_back 同一份公式，同样"一格一个主人"，只是主人手里
 * 循环 NT 个窗——一份权重读一次，喂满整批。
 *
 * 中间量（dz / dh / da1 / din / de / sat1 / satv）是每窗各自的，按窗分开
 * 存在 g_bst 里，每窗内部的累加次序仍是原来的 u 升序 / k 升序，所以截断
 * 位置一致；账本是 int64 整数加，跨窗谁先谁后不影响结果。
 */
template <int NT>
static __device__ void pp_back_batch(int off)
{
    struct bp_dev_st *bs = &g_bst[(size_t)bp_slot() * BP_TILE + off];
    unsigned int u, i, k, ii, n2, j2, kk, uu, dd, jj, nn;
    long long n;
    int t;

    /* 输出层回传到嵌入宽。 */
    for (k = threadIdx.x; k < (unsigned int)BP_EMB; k += blockDim.x) {
        mem_i64 s[NT];

#pragma unroll
        for (t = 0; t < NT; t++)
            s[t] = 0;
        for (i = 0; i < (unsigned int)BP_OUT; i++) {
            mem_i64 wv = bpe[(size_t)i * BP_EMB + k];

#pragma unroll
            for (t = 0; t < NT; t++)
                s[t] += wv * bs[t].dlog[i];
        }
#pragma unroll
        for (t = 0; t < NT; t++)
            bs[t].dz[k] = (mem_fx)bp_acv(s[t] >> BSHIFT);
    }
    __syncthreads();
    /* 嵌入宽回传到隐层。 */
    for (u = threadIdx.x; u < (unsigned int)BP_HID; u += blockDim.x) {
        mem_i64 s[NT];

#pragma unroll
        for (t = 0; t < NT; t++)
            s[t] = 0;
        for (k = 0; k < (unsigned int)BP_EMB; k++) {
            mem_i64 wv = bpwp[(size_t)u * BP_EMB + k];

#pragma unroll
            for (t = 0; t < NT; t++)
                s[t] += wv * bs[t].dz[k];
        }
#pragma unroll
        for (t = 0; t < NT; t++)
            bs[t].dh[u] = (mem_fx)bp_acv(s[t] >> BSHIFT);
    }
    __syncthreads();
    /* 饱和导数。 */
    for (u = threadIdx.x; u < (unsigned int)BP_HID; u += blockDim.x) {
#pragma unroll
        for (t = 0; t < NT; t++) {
            mem_i64 a = bs[t].z[u] < 0 ? -(mem_i64)bs[t].z[u]
                                      : (mem_i64)bs[t].z[u];
            double q = 1.0 + (double)a / (double)BONE;

            bs[t].dh[u] = (mem_fx)(bs[t].dh[u] / (q * q));
        }
        for (n2 = 0; n2 < (unsigned int)BPCV_N; n2++) {
            size_t ib = (size_t)u * BPCV_N + n2;

#pragma unroll
            for (t = 0; t < NT; t++) {
                mem_i64 a = bs[t].cv_n[ib] < 0 ? -(mem_i64)bs[t].cv_n[ib]
                                               : (mem_i64)bs[t].cv_n[ib];
                mem_i64 g = ((mem_i64)bpcn[ib] * bs[t].dh[u]) >> BSHIFT;

                bs[t].satv[ib] = (g * BONE * BONE) / ((BONE + a) * (BONE + a));
            }
        }
    }
    __syncthreads();
    /* 输出层的权重账与偏置账。 */
    for (i = threadIdx.x; i < (unsigned int)BP_OUT; i += blockDim.x) {
        mem_i64 d[NT];
        mem_i64 a2 = 0;

#pragma unroll
        for (t = 0; t < NT; t++)
            d[t] = bs[t].dlog[i];
        for (k = 0; k < (unsigned int)BP_EMB; k++) {
            mem_i64 g = 0;

#pragma unroll
            for (t = 0; t < NT; t++)
                g += ((mem_i64)bs[t].zp[k] * d[t]) >> BSHIFT;
            LED_ADD(pbpge[(size_t)i * BP_EMB + k], g);
        }
#pragma unroll
        for (t = 0; t < NT; t++)
            a2 += d[t];
        LED_ADD(pbpga2[i], a2);
    }
    /* gpt2 这一档是 12 层 transformer：隐层的账在 tf.glay（train.cu 的
     * tf_layer_bwd），下面 12M 单层那几段（gs/g1/gcf/gck/gcn/gcs/glag）在这档
     * 没有对应张量，照着写就是越界寻址。所以到这里收住——输出层与嵌入（tied，
     * 同一张 bpe）的账已经记完，够先把"梯度→权重"这条链跑通。隐层接 tf 路径
     * 之前不往下走。 */
    __syncthreads();
    if (BP_LAYER > 1) {
        __syncthreads();
        return;
    }
    /* 隐层到嵌入宽的权重账。 */
    for (u = threadIdx.x; u < (unsigned int)BP_HID; u += blockDim.x) {
        mem_i64 hh[NT];

#pragma unroll
        for (t = 0; t < NT; t++)
            hh[t] = bs[t].h[u];
        for (k = 0; k < (unsigned int)BP_EMB; k++) {
            mem_i64 g = 0;

#pragma unroll
            for (t = 0; t < NT; t++)
                g += ((mem_i64)hh[t] * bs[t].dz[k]) >> BSHIFT;
            LED_ADD(pbpgs[(size_t)u * BP_EMB + k], g);
        }
    }
    /* 每窗的 da1 与 din 从零起。 */
    for (n = threadIdx.x; n < (long long)NT * BP_L1; n += blockDim.x) {
        t = (int)(n / BP_L1);
        bs[t].da1[n % BP_L1] = 0;
    }
    for (n = threadIdx.x; n < (long long)NT * BP_IN; n += blockDim.x) {
        t = (int)(n / BP_IN);
        bs[t].din[n % BP_IN] = 0;
    }
    __syncthreads();
    /* 组合层：权重账、第一层的那份 da1、偏置账。 */
    for (u = threadIdx.x; u < (unsigned int)BP_HID; u += blockDim.x) {
        const mem_fx *w = &bpw2[(size_t)u * BP_L2W];
        mem_i64 ga = 0;

        for (i = 0; i < (unsigned int)BP_L2W; i++) {
            size_t ia = (size_t)((i * BP_HID + u) & (BP_L1 - 1));
            mem_i64 g2 = 0;

#pragma unroll
            for (t = 0; t < NT; t++) {
                g2 += ((mem_i64)bs[t].a1[ia] * bs[t].dh[u]) >> BSHIFT;
                bs[t].da1[ia] = (mem_fx)bp_acv(
                    (mem_i64)bs[t].da1[ia] +
                    (((mem_i64)w[i] * bs[t].dh[u]) >> BSHIFT));
            }
            LED_ADD(pbpg2w[(size_t)u * BP_L2W + i], g2);
        }
#pragma unroll
        for (t = 0; t < NT; t++)
            ga += bs[t].dh[u];
        LED_ADD(pbpga1[u], ga);
    }
    /* 第一层饱和导数，权重账与输入账共用。 */
    for (k = threadIdx.x; k < (unsigned int)BP_L1; k += blockDim.x) {
#pragma unroll
        for (t = 0; t < NT; t++) {
            mem_i64 a = bs[t].a1n[k] < 0 ? -(mem_i64)bs[t].a1n[k]
                                        : (mem_i64)bs[t].a1n[k];

            bs[t].sat1[k] = ((mem_i64)bs[t].da1[k] * BONE * BONE) /
                            ((BONE + a) * (BONE + a));
        }
    }
    __syncthreads();
    /* 第一层切片的权重账。 */
    for (k = threadIdx.x; k < (unsigned int)BP_L1; k += blockDim.x) {
        const mem_fx *w = &bpw1[(size_t)k * BP_L1W];

        for (j2 = 0; j2 < (unsigned int)BP_L1W; j2++) {
            size_t ix = (size_t)((k * BP_L1W + j2) & (BP_IN - 1));
            mem_i64 g = 0;

#pragma unroll
            for (t = 0; t < NT; t++)
                g += ((mem_i64)bs[t].px[ix] * bs[t].sat1[k]) >> BSHIFT;
            LED_ADD(pbpg1[(size_t)k * BP_L1W + j2], g);
        }
    }
    __syncthreads();
    /* 第一层切片的输入账：ii 只有一个 j2 与它同余，k 每 BP_IN/BP_L1W 一次。 */
    for (ii = threadIdx.x; ii < (unsigned int)BP_IN; ii += blockDim.x) {
        unsigned int j = ii % (unsigned int)BP_L1W;
        unsigned int k0 = (ii - j) / (unsigned int)BP_L1W;
        unsigned int step = (unsigned int)(BP_IN / BP_L1W);
        mem_fx acc[NT];

#pragma unroll
        for (t = 0; t < NT; t++)
            acc[t] = bs[t].din[ii];
        for (kk = k0; kk < (unsigned int)BP_L1; kk += step) {
            mem_fx wv = bpw1[(size_t)kk * BP_L1W + j];

#pragma unroll
            for (t = 0; t < NT; t++)
                acc[t] = (mem_fx)bp_acv(((mem_i64)acc[t] +
                                            (((mem_i64)wv * bs[t].sat1[kk]) >> BSHIFT)));
        }
#pragma unroll
        for (t = 0; t < NT; t++)
            bs[t].din[ii] = acc[t];
    }
    __syncthreads();
    if (!bp_cf_off) {
        /* 差分通路的权重账。 */
        for (u = threadIdx.x; u < (unsigned int)BP_HID; u += blockDim.x) {
            mem_i64 dhe[NT];

#pragma unroll
            for (t = 0; t < NT; t++)
                dhe[t] = ((mem_i64)bpcs[u] * bs[t].dh[u]) >> BSHIFT;
            for (ii = 0; ii < (unsigned int)BP_IN; ii++) {
                mem_i64 g = 0;

#pragma unroll
                for (t = 0; t < NT; t++)
                    g += ((mem_i64)bs[t].cf_d[ii] * dhe[t]) >> BSHIFT;
                pbcgcf[(size_t)u * BP_IN + ii] += g;
            }
        }
        __syncthreads();
        /* 与 u 无关的那一部分：每格自己按 u 升序加。 */
        for (ii = threadIdx.x; ii < (unsigned int)BP_IN; ii += blockDim.x) {
            mem_i64 cg[NT];

#pragma unroll
            for (t = 0; t < NT; t++)
                cg[t] = 0;
            for (uu = 0; uu < (unsigned int)BP_HID; uu++) {
                mem_fx wv = bpcfw[(size_t)uu * BP_IN + ii];
                mem_i64 dhe[NT];

#pragma unroll
                for (t = 0; t < NT; t++)
                    dhe[t] = ((mem_i64)bpcs[uu] * bs[t].dh[uu]) >> BSHIFT;
#pragma unroll
                for (t = 0; t < NT; t++)
                    cg[t] += ((mem_i64)wv * dhe[t]) >> BSHIFT;
            }
#pragma unroll
            for (t = 0; t < NT; t++) {
                mem_i64 a = bs[t].cf_n[ii] < 0 ? -(mem_i64)bs[t].cf_n[ii]
                                               : (mem_i64)bs[t].cf_n[ii];
                /* 与 bpcn(2854)、bpw1(2936) 同一个量纲：softsign 存的是
                 * BONE·softsign(v)，导数 BONE³/(BONE+a)²，再除一次换回存储
                 * 梯度，净两个 BONE。原来这里只有一个，整条差分通路的梯度
                 * 小了 1048576 倍。分两步除，防 cg*BONE*BONE 溢出。 */
                mem_i64 q = BONE + a;
                mem_i64 g = (((cg[t] * BONE) / q) * BONE) / q;

                bs[t].de[ii] = (mem_fx)(g * 4);
            }
        }
        __syncthreads();
        for (ii = threadIdx.x; ii < (unsigned int)BP_IN; ii += blockDim.x) {
#pragma unroll
            for (t = 0; t < NT; t++) {
                mem_fx v = (mem_fx)bp_acv((mem_i64)bs[t].din[ii] +
                                             bs[t].de[ii]);

                if (ii + (unsigned int)BP_EMB < (unsigned int)BP_IN)
                    v = (mem_fx)bp_acv((mem_i64)v -
                                          bs[t].de[ii + (unsigned int)BP_EMB]);
                bs[t].din[ii] = v;
            }
        }
        __syncthreads();
        /* 卷积项的权重账与偏置账。 */
        for (u = threadIdx.x; u < (unsigned int)BP_HID; u += blockDim.x) {
            mem_i64 gs = 0;

#pragma unroll
            for (t = 0; t < NT; t++)
                gs += ((mem_i64)bs[t].cs_n[u] * bs[t].dh[u]) >> BSHIFT;
            pbcgcs[u] += gs;
            for (n2 = 0; n2 < (unsigned int)BPCV_N; n2++) {
                size_t ib = (size_t)u * BPCV_N + n2;
                mem_i64 gcn = 0;

#pragma unroll
                for (t = 0; t < NT; t++)
                    gcn += ((mem_i64)bs[t].cv_c[ib] * bs[t].dh[u]) >> BSHIFT;
                pbcgcn[ib] += gcn;
                for (j2 = 0; j2 < (unsigned int)BPCV_W; j2++)
                    for (i = 0; i < (unsigned int)BP_EMB; i++) {
                        size_t ik = ib * BPCV_W * BP_EMB +
                                    (size_t)j2 * BP_EMB + i;
                        size_t it = (size_t)BPCV_FRAME(n2, j2) * BP_EMB + i;
                        mem_i64 g = 0;

#pragma unroll
                        for (t = 0; t < NT; t++)
                            g += (mem_i64)bs[t].px[it] * bs[t].satv[ib];
                        pbcgck[ik] += g;
                    }
            }
        }
        __syncthreads();
        /* 卷积项的输入账：一格 (n2,j2,i) 一个主人，u 升序。 */
        for (ii = threadIdx.x; ii < (unsigned int)(BPCV_N * BPCV_W * BP_EMB);
             ii += blockDim.x) {
            unsigned int ddd = ii % (unsigned int)BP_EMB;
            unsigned int jjj =
                (ii / (unsigned int)BP_EMB) % (unsigned int)BPCV_W;
            unsigned int nnn = ii / (unsigned int)(BP_EMB * BPCV_W);
            size_t it = (size_t)BPCV_FRAME(nnn, jjj) * BP_EMB + ddd;
            mem_fx acc[NT];

#pragma unroll
            for (t = 0; t < NT; t++)
                acc[t] = bs[t].din[it];
            for (uu = 0; uu < (unsigned int)BP_HID; uu++) {
                size_t ib = (size_t)uu * BPCV_N + nnn;
                size_t ik = ib * BPCV_W * BP_EMB + (size_t)jjj * BP_EMB + ddd;
                mem_fx wv = bpcvk[ik];

#pragma unroll
                for (t = 0; t < NT; t++)
                    acc[t] = (mem_fx)bp_acv(((mem_i64)acc[t] +
                                                (((mem_i64)wv * bs[t].satv[ib]) >> BSHIFT)));
            }
#pragma unroll
            for (t = 0; t < NT; t++)
                bs[t].din[it] = acc[t];
        }
        __syncthreads();
    }
    /* 窗口那一路：差分落到注意力表的账上。整窗读满（位置保留），梯度按维组摊回源维。 */
    {
        const int POSF = BP_CTX / ATT_TAIL;
        const int DG = BP_EMB / POSF;

        for (n = threadIdx.x; n < (long long)NT * ATT_TAIL * BP_EMB;
             n += blockDim.x) {
            int f = (int)((n % (long long)(ATT_TAIL * BP_EMB)) / BP_EMB);
            int r = (int)(n % BP_EMB);
            int q = r / DG;
            int d = r % DG;
            int tpos = f * POSF + q;
            int j;
            mem_fx dg;

            t = (int)(n / (long long)(ATT_TAIL * BP_EMB));
            dg = (mem_fx)(bs[t].din[(size_t)f * BP_EMB + r] / DG);
            for (j = 0; j < DG; j++)
                bs[t].dax[(size_t)tpos * BP_EMB + d * DG + j] += dg;
        }
    }
    __syncthreads();
    /* 位置与嵌入：同一个字既是输入又是输出，两本账落到同一张表上。 */
    for (n = threadIdx.x; n < (long long)NT * BP_CTX * BP_EMB;
         n += blockDim.x) {
        unsigned int q = (unsigned int)(n % (long long)(BP_CTX * BP_EMB));
        mem_i64 gw;

        t = (int)(n / (long long)(BP_CTX * BP_EMB));
        gw = bs[t].dax[q];
        if (!gw)
            continue;
        atomicAdd((unsigned long long *)&pbpge[(size_t)bs[t].ctx[q / BP_EMB] *
                                                   BP_EMB + q % BP_EMB],
                  (unsigned long long)gw);
        atomicAdd((unsigned long long *)&pbpgpos[q], (unsigned long long)gw);
        /* 读口：慢表算出的这笔误差同时记一份给快表读（除快以外无人可读）。 */
        if (g_pqi != NULL)
            atomicAdd((int *)&g_pqi[(size_t)bs[t].ctx[q / BP_EMB] * BP_EMB +
                                    q % BP_EMB], (int)gw);
    }
    __syncthreads();
}
/*
 * 稀疏反向：前向只有 g_spk 个通道非零，dh 就只在同几行非零，
 * 所有以 u 为索引的账只算并集里的行，第一层只算活跃 (u,i) 对应的 ai。
 * 这是真梯度而不是近似——其余通道的 dh 本来就是 0。
 *
 * 省下来的量：cf 段 340 万次/窗 → nuc×BP_IN，cvk 250 万 → nuc×768，
 * g1 与输入账 200 万 → nuc×BP_L2W×BP_L1W。nuc=16 时各自降两个量级。
 * din 落在共享内存里，散列累加用共享原子，避开跨步读。
 */
template <int NT>
static __device__ void pp_back_sp(int off, const unsigned int *tgts)
{
    struct bp_dev_st *bs = &g_bst[(size_t)bp_slot() * BP_TILE + off];
    extern __shared__ int sh[];
    __shared__ int sp_pos[BP_TILE];
    __shared__ int sp_neg[BP_TILE];
    int *bm = &sh[SPIOFF];              /* 位图 BP_HID/32 字 + 末尾一个计数 */
    int *tb = &sh[SPIOFF + (BP_HID / 32 + 1)];  /* 活跃 u 并集表，最多 BP_TILE*BP_SK 项 */
    int *sdin = sh;                     /* 每窗 BP_IN 份输入账 */
    unsigned u, i, k, ii, n2, j2, idx;
    int t, ju, nuc;
    long long n;
    unsigned long long g_tc = clock64();

    for (i = threadIdx.x; i < (unsigned)(BP_HID / 32 + 1); i += blockDim.x)
        bm[i] = 0;
    __syncthreads();
    for (t = 0; t < NT; t++)
        for (j2 = threadIdx.x; j2 < (unsigned)g_spk; j2 += blockDim.x) {
            unsigned u2 =
                g_spi[((size_t)(bp_slot() * BP_TILE + t)) * BP_SK + j2];

            if (u2 < (unsigned)BP_HID)
                atomicOr(&bm[u2 >> 5], 1 << (u2 & 31));
        }
    __syncthreads();
    for (u = threadIdx.x; u < (unsigned)BP_HID; u += blockDim.x)
        if ((bm[u >> 5] >> (u & 31)) & 1) {
            int pos = atomicAdd(&bm[BP_HID / 32], 1);

            if (pos < BP_TILE * BP_SK)
                tb[pos] = (int)u;
        }
    __syncthreads();
    nuc = bm[BP_HID / 32];
    if (nuc > BP_TILE * BP_SK)
        nuc = BP_TILE * BP_SK;
    atomicMax(&g_nuc_max, nuc);
    /* 把这一轮碰到的通道并进本块的账本位图，合并时只搬这些行。 */
    for (idx = threadIdx.x; idx < (unsigned)nuc; idx += blockDim.x) {
        unsigned u3 = (unsigned)tb[idx];

        atomicOr(&g_spub[(size_t)blockIdx.x * (BP_HID / 32 + 1) + (u3 >> 5)],
                 1 << (u3 & 31));
    }
    __TMARK(0); /* ── 输出层回传到嵌入宽：dlog 只有两行非零，只取这两行 ── */
    {
        int w = (int)(threadIdx.x >> 5), ln = (int)(threadIdx.x & 31);

        if (w < NT) {
            mem_fx bv = bs[w].l[ln];
            int bi = ln;
            int o;

            for (int i3 = ln + 32; i3 < BP_OUT; i3 += 32)
                if (bs[w].l[i3] > bv) {
                    bv = bs[w].l[i3];
                    bi = (int)i3;
                }
            for (o = 16; o > 0; o >>= 1) {
                mem_fx ov = __shfl_down_sync(0xffffffffu, bv, o);
                int oi = __shfl_down_sync(0xffffffffu, bi, o);

                if (ov > bv) {
                    bv = ov;
                    bi = oi;
                }
            }
            if (ln == 0) {
                sp_neg[w] = bi;
                sp_pos[w] = (int)tgts[w];
            }
        }
    }
    __syncthreads();
    /* 输出层权重账这一轮只落在 pos/neg 两行，一并记进本位图。 */
    if ((int)threadIdx.x < NT) {
        int pp = sp_pos[threadIdx.x], pn = sp_neg[threadIdx.x];
        size_t ob = (size_t)blockIdx.x * (BP_OUT / 32 + 1);

        atomicOr(&g_spgb[ob + (pp >> 5)], 1 << (pp & 31));
        atomicOr(&g_spgb[ob + (pn >> 5)], 1 << (pn & 31));
    }
    for (k = threadIdx.x; k < (unsigned)BP_EMB; k += blockDim.x) {
        mem_i64 s[NT];

#pragma unroll
        for (t = 0; t < NT; t++) {
            int ip = sp_pos[t];
            int in = sp_neg[t];

            s[t] = (mem_i64)bpe[(size_t)ip * BP_EMB + k] * bs[t].dlog[ip];
            if (in != ip)
                s[t] += (mem_i64)bpe[(size_t)in * BP_EMB + k] * bs[t].dlog[in];
        }
#pragma unroll
        for (t = 0; t < NT; t++)
            bs[t].dz[k] = (mem_fx)bp_acv(s[t] >> BSHIFT);
    }
    __syncthreads();
    __TMARK(1); /* ── 嵌入宽回传到隐层，只走活跃行；warp 协作，读合并 ── */
    {
        int w = (int)(threadIdx.x >> 5), l = (int)(threadIdx.x & 31);
        int nw = (int)(blockDim.x >> 5);

        for (idx = (unsigned)w; idx < (unsigned)(nuc * NT); idx += (unsigned)nw) {
            int t2 = (int)(idx / (unsigned)nuc);
            mem_i64 s = 0;
            int mem = 0;
            int q;

            u = (unsigned)tb[idx % (unsigned)nuc];
            /* 前向只对这个窗自己选中的 g_spk 行求和，所以 wp 那一行对它的梯度
             * 也只在这些行上非零。旧写法按「8 窗并集」给每个窗都记满 nuc 行，
             * k 一宽并集就大，多记的虚账随风长——k=14 并集 47、k=24 并集 75。 */
            for (q = 0; q < (int)g_spk; q++)
                if ((unsigned)g_spi[((size_t)(bp_slot() * BP_TILE + t2)) * BP_SK +
                                    (unsigned)q] == u) {
                    mem = 1;
                    break;
                }
            if (mem)
                for (k = (unsigned)l; k < (unsigned)BP_EMB; k += 32)
                    s += (mem_i64)bpwp[(size_t)u * BP_EMB + k] * bs[t2].dz[k];
            for (int o = 16; o > 0; o >>= 1)
                s += __shfl_down_sync(0xffffffffu, s, o);
            if (l == 0)
                bs[t2].dh[u] = mem ? (mem_fx)bp_acv(s >> BSHIFT) : (mem_fx)0;
        }
    }
    __syncthreads();
    __TMARK(2); /* ── 饱和导数与 satv，同样按 (通道,窗) 摊开 ── */
    for (idx = threadIdx.x; idx < (unsigned)(nuc * NT); idx += blockDim.x) {
        int t2 = (int)(idx / (unsigned)nuc);

        u = (unsigned)tb[idx % (unsigned)nuc];
        {
            mem_i64 a = bs[t2].z[u] < 0 ? -(mem_i64)bs[t2].z[u]
                                        : (mem_i64)bs[t2].z[u];

            bs[t2].dh[u] = (mem_fx)(bs[t2].dh[u] /
                                    ((1.0 + (double)a / (double)BONE) *
                                     (1.0 + (double)a / (double)BONE)));
        }
        for (n2 = 0; n2 < (unsigned)BPCV_N; n2++) {
            size_t ib = (size_t)u * BPCV_N + n2;
            mem_i64 a = bs[t2].cv_n[ib] < 0 ? -(mem_i64)bs[t2].cv_n[ib]
                                            : (mem_i64)bs[t2].cv_n[ib];
            mem_i64 g = ((mem_i64)bpcn[ib] * bs[t2].dh[u]) >> BSHIFT;

            bs[t2].satv[ib] = (g * BONE * BONE) / ((BONE + a) * (BONE + a));
        }
    }
    /*
     * LAG 段反向（V 段）：并进时 acc[u] += v[u & 15]，所以 dv[j] 就是
     * 同余那一组单元的 dh 之和；过末段饱和导数后，落到 wv 那一份账上。
     */
    if (g_lag_on) {
        int ln;

        for (ln = (int)threadIdx.x; ln < NT * BP_LAGD; ln += (int)blockDim.x) {
            int tw = ln / BP_LAGD;
            int jd = ln % BP_LAGD;
            mem_i64 dv = 0;
            mem_i64 lpv;
            mem_i64 dvp;
            int uu;
            int le;

            for (uu = jd; uu < BP_HID; uu += BP_LAGD)
                dv += (mem_i64)bs[tw].dh[uu];
            lpv = bs[tw].lagp[jd] < 0 ? -(mem_i64)bs[tw].lagp[jd]
                                      : (mem_i64)bs[tw].lagp[jd];
            dvp = (dv * (mem_i64)BONE * (mem_i64)BONE) /
                  ((BONE + lpv) * (BONE + lpv));
            {
                mem_i64 am = dvp < 0 ? -dvp : dvp;

                atomicMax(&g_lag_dbg3, (int)(am >> BSHIFT));
            }
            for (le = 0; le < BP_LAGN; le++) {
                size_t e2 = (size_t)jd * BP_LAGN + (size_t)le;
                int unit = le >> 1;
                mem_fx sb = (mem_fx)(bs[tw].cv_c[(size_t)unit * BPCV_N + 4 +
                                                  (le & 1)] >> 4);

                /* sb 是 Q16（cv_c 右移了 4 位），dvp 是 Q20。账要按 Q20 记，
                 * 所以补回那 4 位——否则结算时 bp_adam 会把它当 Q20 读，少算 16 倍。 */
                pbcglag[e2] += (dvp * sb) >> (BSHIFT - 4);
            }
        }
    }
    __syncthreads();
    __TMARK(3); /* ── 输出层权重账：dlog 只有两行非零，只算这两行 ── */
    for (k = threadIdx.x; k < (unsigned)BP_EMB; k += blockDim.x)
#pragma unroll
        for (t = 0; t < NT; t++) {
            int ip = sp_pos[t];
            int in = sp_neg[t];
            mem_i64 zp = (mem_i64)bs[t].zp[k];

            if (!bs[t].dlog[ip] && !bs[t].dlog[in])
                continue;
            if (bs[t].dlog[ip])
                atomicAdd((unsigned long long *)&pbpge[(size_t)ip * BP_EMB + k],
                          (unsigned long long)((zp * bs[t].dlog[ip]) >> BSHIFT));
            if (in != ip && bs[t].dlog[in])
                atomicAdd((unsigned long long *)&pbpge[(size_t)in * BP_EMB + k],
                          (unsigned long long)((zp * bs[t].dlog[in]) >> BSHIFT));
        }
    for (t = 0; t < NT; t++)
        if ((int)threadIdx.x == t) {
            int ip = sp_pos[t];
            int in = sp_neg[t];

            atomicAdd((unsigned long long *)&pbpga2[ip], (unsigned long long)bs[t].dlog[ip]);
            if (in != ip)
                atomicAdd((unsigned long long *)&pbpga2[in], (unsigned long long)bs[t].dlog[in]);
        }
    __TMARK(4); /* ── 隐层到嵌入宽（gs），只走活跃行，按 (通道,维) 摊开 ── */
    for (idx = threadIdx.x; idx < (unsigned)(nuc * BP_EMB); idx += blockDim.x) {
        mem_i64 g = 0;
        int t2;

        u = (unsigned)tb[idx / (unsigned)BP_EMB];
        k = idx % (unsigned)BP_EMB;
        for (t2 = 0; t2 < NT; t2++)
            g += ((mem_i64)bs[t2].h[u] * bs[t2].dz[k]) >> BSHIFT;
        LED_ADD(pbpgs[(size_t)u * BP_EMB + k], g);
    }
    /* da1 与 din 清零：din 落共享内存，避开跨步读 */
    for (n = threadIdx.x; n < (long long)NT * BP_L1; n += blockDim.x) {
        t = (int)(n / BP_L1);
        bs[t].da1[n % BP_L1] = 0;
    }
    for (n = threadIdx.x; n < (long long)NT * BP_IN; n += blockDim.x)
        sdin[n] = 0;
    __syncthreads();
    __TMARK(5); /* ── 组合层：w2 权重账、da1、偏置账，只走活跃行 ── */
    for (ju = threadIdx.x; ju < nuc; ju += blockDim.x) {
        const mem_fx *w;
        mem_i64 ga = 0;

        u = (unsigned)tb[ju];
        w = &bpw2[(size_t)u * BP_L2W];
        for (i = 0; i < (unsigned)BP_L2W; i++) {
            size_t ia = (size_t)((i * BP_HID + u) & (BP_L1 - 1));
            mem_i64 g2 = 0;

#pragma unroll
            for (t = 0; t < NT; t++) {
                g2 += ((mem_i64)bs[t].a1[ia] * bs[t].dh[u]) >> BSHIFT;
                bs[t].da1[ia] = (mem_fx)bp_acv(
                    (mem_i64)bs[t].da1[ia] +
                    (((mem_i64)w[i] * bs[t].dh[u]) >> BSHIFT));
            }
            LED_ADD(pbpg2w[(size_t)u * BP_L2W + i], g2);
        }
#pragma unroll
        for (t = 0; t < NT; t++)
            ga += bs[t].dh[u];
        LED_ADD(pbpga1[u], ga);
    }
    __syncthreads();
    __TMARK(6); /* ── 第一层：只看活跃 (u,i) 对应的 ai，算 sat1、g1 权重账与 din ── */
    for (ju = threadIdx.x; ju < nuc * BP_L2W; ju += blockDim.x) {
        int m = ju / BP_L2W;
        int i3 = ju % BP_L2W;
        size_t ai;
        mem_i64 s1[NT];

        u = (unsigned)tb[m];
        ai = (size_t)((i3 * BP_HID + u) & (BP_L1 - 1));
#pragma unroll
        for (t = 0; t < NT; t++) {
            mem_i64 a = bs[t].a1n[ai] < 0 ? -(mem_i64)bs[t].a1n[ai]
                                          : (mem_i64)bs[t].a1n[ai];

            s1[t] = ((mem_i64)bs[t].da1[ai] * BONE * BONE) /
                    ((BONE + a) * (BONE + a));
        }
        for (j2 = 0; j2 < (unsigned)BP_L1W; j2++) {
            size_t ix = (size_t)((ai * BP_L1W + j2) & (BP_IN - 1));
            mem_i64 g = 0;
            mem_fx wv = bpw1[(size_t)ai * BP_L1W + j2];

#pragma unroll
            for (t = 0; t < NT; t++) {
                g += ((mem_i64)bs[t].px[ix] * s1[t]) >> BSHIFT;
            }
            LED_ADD(pbpg1[(size_t)ai * BP_L1W + j2], g);
#pragma unroll
            for (t = 0; t < NT; t++) {
                mem_i64 d = ((mem_i64)wv * s1[t]) >> BSHIFT;

                if (d != 0)
                    atomicAdd(&sdin[(size_t)t * BP_IN + ix], (int)d);
            }
        }
    }
    __syncthreads();
    __TMARK(7); /* ── 差分通路：权重账只走活跃行，按 (通道,维) 摊开 ── */
    for (idx = threadIdx.x; idx < (unsigned)(nuc * BP_IN); idx += blockDim.x) {
        mem_i64 g = 0;
        int t2;

        u = (unsigned)tb[idx / (unsigned)BP_IN];
        ii = idx % (unsigned)BP_IN;
        for (t2 = 0; t2 < NT; t2++) {
            mem_i64 dhe = ((mem_i64)bpcs[u] * bs[t2].dh[u]) >> BSHIFT;

            g += ((mem_i64)bs[t2].cf_d[ii] * dhe) >> BSHIFT;
        }
        pbcgcf[(size_t)u * BP_IN + ii] += g;
    }
    __syncthreads();
    __TMARK(8); /* ── 差分输入账：每格按活跃集求和，再走饱和修正 ── */
    for (ii = threadIdx.x; ii < (unsigned)BP_IN; ii += blockDim.x) {
        mem_i64 cg[NT];
        int jj;

#pragma unroll
        for (t = 0; t < NT; t++)
            cg[t] = 0;
        for (jj = 0; jj < nuc; jj++) {
            unsigned u2 = (unsigned)tb[jj];
            mem_fx wv = bpcfw[(size_t)u2 * BP_IN + ii];
            mem_i64 dhe[NT];

#pragma unroll
            for (t = 0; t < NT; t++)
                dhe[t] = ((mem_i64)bpcs[u2] * bs[t].dh[u2]) >> BSHIFT;
#pragma unroll
            for (t = 0; t < NT; t++)
                cg[t] += ((mem_i64)wv * dhe[t]) >> BSHIFT;
        }
#pragma unroll
        for (t = 0; t < NT; t++) {
            mem_i64 a = bs[t].cf_n[ii] < 0 ? -(mem_i64)bs[t].cf_n[ii]
                                           : (mem_i64)bs[t].cf_n[ii];
            mem_i64 g = (cg[t] * BONE) / ((BONE + a) * (BONE + a));

            bs[t].de[ii] = (mem_fx)(g * 4);
        }
    }
    __syncthreads();
    for (ii = threadIdx.x; ii < (unsigned)BP_IN; ii += blockDim.x) {
#pragma unroll
        for (t = 0; t < NT; t++) {
            mem_fx v = (mem_fx)bp_acv((mem_i64)sdin[(size_t)t * BP_IN + ii] +
                                         bs[t].de[ii]);

            if (ii + (unsigned int)BP_EMB < (unsigned int)BP_IN)
                v = (mem_fx)bp_acv((mem_i64)v -
                                      bs[t].de[ii + (unsigned int)BP_EMB]);
            sdin[(size_t)t * BP_IN + ii] = (int)v;
        }
    }
    __syncthreads();
    __TMARK(9); /* ── 卷积项：权重账走活跃行，按 (通道,子核,框位,维) 摊开 ── */
    for (idx = threadIdx.x;
         idx < (unsigned)(nuc * BPCV_N * BPCV_W * BP_EMB); idx += blockDim.x) {
        mem_i64 g = 0;
        int t2;
        size_t ib, ik, it;
        unsigned rem = idx % (unsigned)(BPCV_N * BPCV_W * BP_EMB);

        u = (unsigned)tb[idx / (unsigned)(BPCV_N * BPCV_W * BP_EMB)];
        n2 = rem / (unsigned)(BPCV_W * BP_EMB);
        j2 = (rem / (unsigned)BP_EMB) % (unsigned)BPCV_W;
        i = rem % (unsigned)BP_EMB;
        ib = (size_t)u * BPCV_N + n2;
        ik = ib * BPCV_W * BP_EMB + (size_t)j2 * BP_EMB + i;
        it = (size_t)BPCV_FRAME(n2, j2) * BP_EMB + i;
        for (t2 = 0; t2 < NT; t2++)
            g += (mem_i64)bs[t2].px[it] * bs[t2].satv[ib];
        pbcgck[ik] += g;
    }
    for (ju = threadIdx.x; ju < nuc; ju += blockDim.x) {
        mem_i64 gs = 0;

        u = (unsigned)tb[ju];
#pragma unroll
        for (t = 0; t < NT; t++)
            gs += ((mem_i64)bs[t].cs_n[u] * bs[t].dh[u]) >> BSHIFT;
        pbcgcs[u] += gs;
        for (n2 = 0; n2 < (unsigned)BPCV_N; n2++) {
            size_t ib = (size_t)u * BPCV_N + n2;
            mem_i64 gcn = 0;

#pragma unroll
            for (t = 0; t < NT; t++)
                gcn += ((mem_i64)bs[t].cv_c[ib] * bs[t].dh[u]) >> BSHIFT;
            pbcgcn[ib] += gcn;
        }
    }
    __syncthreads();
    __TMARK(10); /* ── 卷积输入账：一格 (n2,j2,i) 一个主人，按活跃集求和 ── */
    for (ii = threadIdx.x; ii < (unsigned)(BPCV_N * BPCV_W * BP_EMB);
         ii += blockDim.x) {
        unsigned int ddd = ii % (unsigned int)BP_EMB;
        unsigned int jjj = (ii / (unsigned int)BP_EMB) % (unsigned int)BPCV_W;
        unsigned int nnn = ii / (unsigned int)(BP_EMB * BPCV_W);
        size_t it = (size_t)BPCV_FRAME(nnn, jjj) * BP_EMB + ddd;
        mem_fx acc[NT];
        int jj;

#pragma unroll
        for (t = 0; t < NT; t++)
            acc[t] = (mem_fx)sdin[(size_t)t * BP_IN + it];
        for (jj = 0; jj < nuc; jj++) {
            unsigned u2 = (unsigned)tb[jj];
            size_t ib = (size_t)u2 * BPCV_N + nnn;
            size_t ik = ib * BPCV_W * BP_EMB + (size_t)jjj * BP_EMB + ddd;
            mem_fx wv = bpcvk[ik];

#pragma unroll
            for (t = 0; t < NT; t++)
                acc[t] = (mem_fx)bp_acv(
                    ((mem_i64)acc[t] + (((mem_i64)wv * bs[t].satv[ib]) >> BSHIFT)));
        }
#pragma unroll
        for (t = 0; t < NT; t++)
            sdin[(size_t)t * BP_IN + it] = (int)acc[t];
    }
    __syncthreads();
    __TMARK(11); /* ── 窗口那一路：整窗读满（位置保留），梯度按维组摊回源维 ── */
    {
        const int POSF = BP_CTX / ATT_TAIL;
        const int DG = BP_EMB / POSF;

        for (n = threadIdx.x; n < (long long)NT * ATT_TAIL * BP_EMB;
             n += blockDim.x) {
            int f = (int)((n % (long long)(ATT_TAIL * BP_EMB)) / BP_EMB);
            int r = (int)(n % BP_EMB);
            int q = r / DG;
            int d = r % DG;
            int tpos = f * POSF + q;
            int j;
            mem_fx dg;

            t = (int)(n / (long long)(ATT_TAIL * BP_EMB));
            dg = (mem_fx)(sdin[(size_t)t * BP_IN + (size_t)f * BP_EMB + r] / DG);
            for (j = 0; j < DG; j++)
                bs[t].dax[(size_t)tpos * BP_EMB + d * DG + j] += dg;
        }
    }
    __syncthreads();
    __TMARK(12); /* ── 位置与嵌入 ── */
    for (n = threadIdx.x; n < (long long)NT * BP_CTX * BP_EMB;
         n += blockDim.x) {
        unsigned int q = (unsigned int)(n % (long long)(BP_CTX * BP_EMB));
        mem_i64 gw;

        t = (int)(n / (long long)(BP_CTX * BP_EMB));
        gw = bs[t].dax[q];
        if (!gw)
            continue;
        {
            int ow = (int)bs[t].ctx[q / BP_EMB];

            atomicOr(&g_spgb[(size_t)blockIdx.x * (BP_OUT / 32 + 1) +
                             (ow >> 5)],
                     1 << (ow & 31));
        }
        atomicAdd((unsigned long long *)&pbpge[(size_t)bs[t].ctx[q / BP_EMB] *
                                                   BP_EMB + q % BP_EMB],
                  (unsigned long long)gw);
        atomicAdd((unsigned long long *)&pbpgpos[q], (unsigned long long)gw);
        /* 读口：慢表算出的这笔误差同时记一份给快表读（除快以外无人可读）。 */
        if (g_pqi != NULL)
            atomicAdd((int *)&g_pqi[(size_t)bs[t].ctx[q / BP_EMB] * BP_EMB +
                                    q % BP_EMB], (int)gw);
    }
    __syncthreads();
}
#undef BSOFT
#endif

BP_PPF int pp_grad(unsigned int target, mem_fx *dlog, double *lp_out)
{
#ifdef BP_DEVICE
    /*
     * 概率表 2048 字时是 16 KB 共享内存；扩到 16384 后 128 KB 超过静态
     * 共享上限，改放每块一份的显存（g_st[blockIdx.x].sp）。0 号线程仍按
     * 0..BP_OUT-1 顺序累加，与 CPU 端逐位同序。
     */
    double *sp = g_st[blockIdx.x].sp;
    __shared__ int smx;
    __shared__ double ssum;
#else
    /*
     * 主机侧每个线程各拿一份：bp_train_par 是多线程并行，共用一块表会让
     * 同批几个样本互相踩，读数随线程数漂。128 KB 放栈上又怕爆，所以走
     * 文件作用域的线程私有区（pbsp，已在上面的 threadprivate 里）。
     */
    double *sp = pbsp;
    int smx;
    double ssum;
#endif
    unsigned int i;
    double mx;
    int loss;

    /*
     * 最大值：整数比大小，谁先谁后都一样，所以分片取最再归约也没差。
     * 指数和与归一化必须按 0..BP_OUT-1 的顺序来，才和原来的 double 求和逐位相同，
     * 那一步交给 0 号线程顺序走（2048 次共享内存读，微秒级）。
     */
    if (BP_T0 == 0u)
        smx = (int)pbpl[0];
    BP_SYNC();
    for (i = BP_T0; i < (unsigned int)BP_OUT; i += BP_NT) {
#ifdef BP_DEVICE
        atomicMax(&smx, (int)pbpl[i]);
#else
        if ((int)pbpl[i] > smx)
            smx = (int)pbpl[i];
#endif
    }
    BP_SYNC();
    mx = (double)smx / (double)BONE;

    for (i = BP_T0; i < (unsigned int)BP_OUT; i += BP_NT)
        sp[i] = exp(pbpl[i] / (double)BONE - mx);
    BP_SYNC();
    if (BP_T0 == 0u) {
        double s = 0.0;

        for (i = 0; i < (unsigned int)BP_OUT; i++)
            s += sp[i];
        ssum = s;
    }
    BP_SYNC();
    {
        double pt = sp[target] / ssum;
        double lp = log(pt > 1e-12 ? pt : 1e-12);
        int l = (int)(-lp * 1000.0);

        if (l > BP_LOSS_CAP)
            l = BP_LOSS_CAP;
        loss = l;
        if (BP_T0 == 0u)
            *lp_out = lp;
    }
    for (i = BP_T0; i < (unsigned int)BP_OUT; i += BP_NT) {
        double pi = sp[i] / ssum;

        dlog[i] = (mem_fx)(((i == target ? 1.0 : 0.0) - pi) * (double)BONE);
    }
    BP_SYNC();
    return loss;
}

/*
 * 反向。每一格都有唯一的"主人"，主人按原来的先后把贡献加到自己的格上，
 * 所以换多少线程，求和顺序都不变——和 CPU 串行逐位相同，不是近似相同。
 *
 *   嵌入回传、隐层回传、输出层权重：一格一个主人，直接按 k/u/i 分片。
 *   第一层切片：权重那本按 k 分；din 那一本按"格"分——ii 只有唯一一个 j2
 *     与它同余，其余 k 每隔 BP_IN/BP_L1W 出现一次，顺序还是 k 升序。
 *   卷积项：din 按 (n2,j2,i) 分，u 升序在主人手里循环。
 *   差分项：din[ii] 的两次加法（+de[ii]、-de[ii+BP_EMB]）都归 ii 所有。
 *   位置项：按 (帧,d) 分。
 */
BP_PPF void pp_back(mem_fx *dlog)
{
#ifdef BP_DEVICE
#define BPDZ  pbpdz
#define BPDIN pbpdin
#define BPDE  pbpde
#define BPS1  pbpsat1
#define BPSV  pbpsatv
#else
    mem_fx dz_buf[BP_EMB];
    mem_fx din_buf[BP_IN];
    mem_fx de_buf[BP_IN];
    mem_i64 sat1_buf[BP_L1];
    mem_i64 satv_buf[BP_HID * BPCV_N];
#define BPDZ  dz_buf
#define BPDIN din_buf
#define BPDE  de_buf
#define BPS1  sat1_buf
#define BPSV  satv_buf
#endif
    unsigned int u;
    unsigned int i;
    unsigned int k;
    unsigned int ii;
    unsigned int n2;
    unsigned int j2;

    for (k = BP_T0; k < (unsigned int)BP_EMB; k += BP_NT) {
        mem_i64 s = 0;

        for (i = 0; i < (unsigned int)BP_OUT; i++)
            s += (mem_i64)bpe[(size_t)i * BP_EMB + k] * dlog[i];
        BPDZ[k] = (mem_fx)bp_acv(s >> BSHIFT);
    }
    BP_SYNC();
    for (u = BP_T0; u < BP_HID; u += BP_NT) {
        mem_i64 s = 0;

        for (k = 0; k < (unsigned int)BP_EMB; k++)
            s += (mem_i64)bpwp[(size_t)u * BP_EMB + k] * BPDZ[k];
        pbpdh[u] = (mem_fx)bp_acv(s >> BSHIFT);
    }
    BP_SYNC();
    for (u = BP_T0; u < BP_HID; u += BP_NT) {
        mem_i64 a = pbpz[u] < 0 ? -(mem_i64)pbpz[u] : (mem_i64)pbpz[u];
        double q = 1.0 + (double)a / (double)BONE;

        pbpdh[u] = (mem_fx)(pbpdh[u] / (q * q));
    }
    BP_SYNC();
    /* 卷积那一路的饱和导数：每 (u,n2) 一次，两条通路共用。 */
    for (u = BP_T0; u < BP_HID; u += BP_NT) {
        for (n2 = 0; n2 < (unsigned int)BPCV_N; n2++) {
            size_t ib = (size_t)u * BPCV_N + n2;
            mem_i64 a = pbcvn[ib] < 0 ? -(mem_i64)pbcvn[ib] : (mem_i64)pbcvn[ib];
            mem_i64 g = ((mem_i64)bpcn[ib] * pbpdh[u]) >> BSHIFT;

            BPSV[ib] = (g * BONE * BONE) / ((BONE + a) * (BONE + a));
        }
    }
    BP_SYNC();
    for (i = BP_T0; i < (unsigned int)BP_OUT; i += BP_NT) {
        for (k = 0; k < (unsigned int)BP_EMB; k++)
            LED_ADD(pbpge[(size_t)i * BP_EMB + k], ((mem_i64)pbpzp[k] * dlog[i]) >> BSHIFT);
        LED_ADD(pbpga2[i], dlog[i]);
    }
    for (u = BP_T0; u < BP_HID; u += BP_NT) {
        for (k = 0; k < (unsigned int)BP_EMB; k++)
            LED_ADD(pbpgs[(size_t)u * BP_EMB + k], ((mem_i64)pbph[u] * BPDZ[k]) >> BSHIFT);
    }
    for (k = BP_T0; k < (unsigned int)BP_L1; k += BP_NT)
        pbda1[k] = 0;
    for (k = BP_T0; k < (unsigned int)BP_IN; k += BP_NT)
        BPDIN[k] = 0;
    BP_SYNC();
    for (u = BP_T0; u < BP_HID; u += BP_NT) {
        const mem_fx *w = &bpw2[(size_t)u * BP_L2W];

        for (i = 0; i < (unsigned int)BP_L2W; i++) {
            size_t ia = (size_t)((i * BP_HID + u) & (BP_L1 - 1));

            LED_ADD(pbpg2w[(size_t)u * BP_L2W + i], ((mem_i64)pba1[ia] * pbpdh[u]) >> BSHIFT);
            pbda1[ia] = (mem_fx)bp_acv((mem_i64)pbda1[ia] +
                                          (((mem_i64)w[i] * pbpdh[u]) >> BSHIFT));
        }
        LED_ADD(pbpga1[u], pbpdh[u]);
    }
    /* 第一层的饱和导数：一轮算完，权重账与输入账共用，省掉两倍的 64 位除法。 */
    for (k = BP_T0; k < (unsigned int)BP_L1; k += BP_NT) {
        mem_i64 a = pba1n[k] < 0 ? -(mem_i64)pba1n[k] : (mem_i64)pba1n[k];

        BPS1[k] = ((mem_i64)pbda1[k] * BONE * BONE) /
                  ((BONE + a) * (BONE + a));
    }
    BP_SYNC();
    /* 第一层切片的权重账：k 各占一行。 */
    for (k = BP_T0; k < (unsigned int)BP_L1; k += BP_NT) {
        for (j2 = 0; j2 < (unsigned int)BP_L1W; j2++) {
            size_t ix = (size_t)((k * BP_L1W + j2) & (BP_IN - 1));

            LED_ADD(pbpg1[(size_t)k * BP_L1W + j2], ((mem_i64)pbpx[ix] * BPS1[k]) >> BSHIFT);
        }
    }
    BP_SYNC();
    /*
     * 第一层切片的输入账：按格分。BP_IN 是 BP_L1W 的整数倍，
     * 于是每一格 ii 只有一个 j2 与它同余，k 从 (ii-j2)/BP_L1W 起每
     * BP_IN/BP_L1W 出现一次，正好复现原来 k 升序的加法次序。
     */
    for (ii = BP_T0; ii < (unsigned int)BP_IN; ii += BP_NT) {
        unsigned int j = ii % (unsigned int)BP_L1W;
        unsigned int k0 = (ii - j) / (unsigned int)BP_L1W;
        unsigned int step = (unsigned int)(BP_IN / BP_L1W);
        mem_fx acc = BPDIN[ii];
        unsigned int kk;

        for (kk = k0; kk < (unsigned int)BP_L1; kk += step) {
            const mem_fx *w = &bpw1[(size_t)kk * BP_L1W];

            acc = (mem_fx)bp_acv((mem_i64)acc +
                                    (((mem_i64)w[j] * BPS1[kk]) >> BSHIFT));
        }
        BPDIN[ii] = acc;
    }
    BP_SYNC();
    if (!bp_cf_off) {
        for (u = BP_T0; u < BP_HID; u += BP_NT) {
            mem_i64 dhe = ((mem_i64)bpcs[u] * pbpdh[u]) >> BSHIFT;

            for (ii = 0; ii < (unsigned int)BP_IN; ii++)
                pbcgcf[(size_t)u * BP_IN + ii] +=
                    ((mem_i64)pbpcfd[ii] * dhe) >> BSHIFT;
        }
        BP_SYNC();
        /* 与 u 无关的那一部分：每格自己按 u 升序加，和串行的顺序一样。 */
        for (ii = BP_T0; ii < (unsigned int)BP_IN; ii += BP_NT) {
            mem_i64 cg = 0;
            mem_i64 a = pbpcfn[ii] < 0 ? -(mem_i64)pbpcfn[ii] : (mem_i64)pbpcfn[ii];
            mem_i64 g;
            unsigned int uu;

            for (uu = 0; uu < BP_HID; uu++) {
                mem_i64 dhe = ((mem_i64)bpcs[uu] * pbpdh[uu]) >> BSHIFT;

                cg += ((mem_i64)bpcfw[(size_t)uu * BP_IN + ii] * dhe) >> BSHIFT;
            }
            g = ((mem_i64)cg * BONE) / ((BONE + a) * (BONE + a));
            BPDE[ii] = (mem_fx)(g * 4);
        }
        BP_SYNC();
        /*
         * 差分项的两次加法都归本格：din[ii] += de[ii]，随后 din[ii] -= de[ii+BP_EMB]，
         * 这就是串行里 ii 与 ii+BP_EMB 两轮落在同一格上的先后。
         */
        for (ii = BP_T0; ii < (unsigned int)BP_IN; ii += BP_NT) {
            mem_fx v = (mem_fx)bp_acv((mem_i64)BPDIN[ii] + BPDE[ii]);

            if (ii + (unsigned int)BP_EMB < (unsigned int)BP_IN)
                v = (mem_fx)bp_acv((mem_i64)v -
                                      BPDE[ii + (unsigned int)BP_EMB]);
            BPDIN[ii] = v;
        }
        BP_SYNC();
        /* 卷积项的权重账：一行 u 一个主人。 */
        for (u = BP_T0; u < BP_HID; u += BP_NT) {
            pbcgcs[u] += ((mem_i64)pbpcsn[u] * pbpdh[u]) >> BSHIFT;
            for (n2 = 0; n2 < (unsigned int)BPCV_N; n2++) {
                size_t ib = (size_t)u * BPCV_N + n2;
                mem_i64 gs = ((mem_i64)pbcvc[ib] * pbpdh[u]) >> BSHIFT;
                mem_i64 gsat = BPSV[ib];

                pbcgcn[ib] += gs;
                for (j2 = 0; j2 < (unsigned int)BPCV_W; j2++)
                    for (i = 0; i < (unsigned int)BP_EMB; i++) {
                        size_t ik = ib * BPCV_W * BP_EMB +
                                    (size_t)j2 * BP_EMB + i;
                        size_t it = (size_t)BPCV_FRAME(n2, j2) * BP_EMB + i;

                        pbcgck[ik] += (mem_i64)pbpx[it] * gsat;
                    }
            }
        }
        BP_SYNC();
        /* 卷积项的输入账：一格 (n2,j2,i) 一个主人，u 升序。 */
        for (ii = BP_T0; ii < (unsigned int)(BPCV_N * BPCV_W * BP_EMB);
             ii += BP_NT) {
            unsigned int dd = ii % (unsigned int)BP_EMB;
            unsigned int jj = (ii / (unsigned int)BP_EMB) % (unsigned int)BPCV_W;
            unsigned int nn = ii / (unsigned int)(BP_EMB * BPCV_W);
            size_t it = (size_t)BPCV_FRAME(nn, jj) * BP_EMB + dd;
            mem_fx acc = BPDIN[it];
            unsigned int uu;

            for (uu = 0; uu < BP_HID; uu++) {
                size_t ib = (size_t)uu * BPCV_N + nn;
                size_t ik = ib * BPCV_W * BP_EMB + (size_t)jj * BP_EMB + dd;

                acc = (mem_fx)bp_acv((mem_i64)acc +
                                        ((bpcvk[ik] * BPSV[ib]) >> BSHIFT));
            }
            BPDIN[it] = acc;
        }
        BP_SYNC();
    }
    {
        int t0 = BP_CTX - 1 - (ATT_TAIL - 1);
        unsigned int n;

        for (n = BP_T0; n < (unsigned int)(ATT_TAIL * BP_EMB); n += BP_NT) {
            int kk2 = (int)(n / BP_EMB);
            int tt = t0 + kk2;

            if (tt < 0 || tt >= BP_CTX)
                continue;
            pbpdax[(size_t)tt * BP_EMB + (n % BP_EMB)] += BPDIN[n];
        }
    }
    BP_SYNC();
#undef BPDZ
#undef BPDIN
#undef BPDE
#undef BPS1
#undef BPSV
}

/*
 * 整窗回传之后，把窗口那一路的账落到嵌入与位置上。
 * 输出侧的账在 pp_back 里已经记过了，这里是位置那一份——同一个字既当
 * 输入又当输出，所以两本账落到同一张表上。
 * 两个位置可能落到同一个字，设备上要原子加；主机上各线程自己有账，直接加。
 */
#ifdef BP_DEVICE
#define PP_LED_ADD(p, v)                                           \
    atomicAdd((unsigned long long *)&(p), (unsigned long long)(v))
#else
#define PP_LED_ADD(p, v) ((p) += (v))
#endif

BP_PPF void pp_ctx_led(void)
{
    unsigned int n;

    for (n = BP_T0; n < (unsigned int)(BP_CTX * BP_EMB); n += BP_NT) {
        unsigned int t = n / BP_EMB;
        unsigned int k = n % BP_EMB;
        mem_i64 gw = pbpdax[n];

        if (!gw)
            continue;
        PP_LED_ADD(pbpge[(size_t)pbpctx[t] * BP_EMB + k], gw);
        PP_LED_ADD(pbpgpos[n], gw);
    }
}

/*
 * 一批 n 个样本并行跑完，梯度并账，再走一步。
 * ctxs 是 n 段窗口首尾相接（每段 BP_CTX 个 id），targets 是对应的下一个字。
 */
#ifndef BP_DEVICE
int bp_train_par(const unsigned short *ctxs, const unsigned short *targets,
                 int n)
{
    int loss_sum = 0;
    int i;
    int j;
    double *lps;

    if (!bpe)
        bp_init();
    if (n < 1)
        return 0;
    /*
     * 基线跟账必须按样本先后串行走：那是个累加，谁先谁后结果不一样。
     * 所以并行区只管把每样本的 log 概率落到 lps[i]，批后再一条线程按
     * i 升序推到 bp_avq，最后留下的就是这一批末尾那个 adv。
     */
    lps = (double *)malloc(sizeof(double) * (size_t)n);
    if (!lps)
        return 0;
    if (bp_lrfix > 0)
        bplr = bp_lrfix;
    att_set_lr(bplr);
#ifdef _OPENMP
#pragma omp parallel reduction(+:loss_sum)
#endif
    {
#ifdef _OPENMP
#pragma omp for schedule(static)
#endif
        for (i = 0; i < n; i++) {
            const unsigned short *win = ctxs + (size_t)i * BP_CTX;
            mem_fx dlog[BP_OUT];

            memset(pbpdax, 0, sizeof pbpdax);
            pp_put(win);
            pp_run();
            int loss_i = pp_grad((unsigned int)targets[i], dlog, &lps[i]);

            loss_sum += loss_i;
            if (bp_exam) {
                int sc = bp_score(loss_i);

#ifdef _OPENMP
#pragma omp atomic
#endif
                bp_s_sum += sc;
#ifdef _OPENMP
#pragma omp atomic
#endif
                bp_s_n += 1;
            }
            pp_back(dlog);
            pp_ctx_led();
        }
        /* 并账：各线程把自己的加到总账，随即清零，下一批从头记。 */
#ifdef _OPENMP
#pragma omp for schedule(static)
#endif
        for (j = 0; j < (int)(BP_OUT * BP_EMB); j++) {
            mem_i64 v = pbpge[j];

            pbpge[j] = 0;
#ifdef _OPENMP
#pragma omp atomic
#endif
            bpge[j] += v;
        }
#ifdef _OPENMP
#pragma omp for schedule(static)
#endif
        for (j = 0; j < (int)(BP_HID * BP_L2W); j++) {
            mem_i64 v = pbpg2w[j];

            pbpg2w[j] = 0;
#ifdef _OPENMP
#pragma omp atomic
#endif
            bcgw2[j] += v;
        }
#ifdef _OPENMP
#pragma omp for schedule(static)
#endif
        for (j = 0; j < (int)(BP_HID * BP_IN); j++) {
            mem_i64 v = pbpg1[j];

            pbpg1[j] = 0;
#ifdef _OPENMP
#pragma omp atomic
#endif
            bpg1[j] += v;
        }
#ifdef _OPENMP
#pragma omp for schedule(static)
#endif
        for (j = 0; j < (int)(BP_HID * BP_EMB); j++) {
            mem_i64 v = pbpgs[j];

            pbpgs[j] = 0;
#ifdef _OPENMP
#pragma omp atomic
#endif
            bpgp[j] += v;
        }
#ifdef _OPENMP
#pragma omp for schedule(static)
#endif
        for (j = 0; j < (int)(BP_HID); j++) {
            mem_i64 v = pbpga1[j];

            pbpga1[j] = 0;
#ifdef _OPENMP
#pragma omp atomic
#endif
            bpga1[j] += v;
        }
#ifdef _OPENMP
#pragma omp for schedule(static)
#endif
        for (j = 0; j < (int)(BP_OUT); j++) {
            mem_i64 v = pbpga2[j];

            pbpga2[j] = 0;
#ifdef _OPENMP
#pragma omp atomic
#endif
            bpga2[j] += v;
        }
#ifdef _OPENMP
#pragma omp for schedule(static)
#endif
        for (j = 0; j < (int)(BP_CTX * BP_EMB); j++) {
            mem_i64 v = pbpgpos[j];

            pbpgpos[j] = 0;
#ifdef _OPENMP
#pragma omp atomic
#endif
            bpgpos[j] += v;
        }
#ifdef _OPENMP
#pragma omp for schedule(static)
#endif
        for (j = 0; j < (int)(BP_HID * BP_IN); j++) {
            mem_i64 v = pbcgcf[j];

            pbcgcf[j] = 0;
#ifdef _OPENMP
#pragma omp atomic
#endif
            bcfgcf[j] += v;
        }
#ifdef _OPENMP
#pragma omp for schedule(static)
#endif
        for (j = 0; j < (int)(BP_HID * BPCV_N * BPCV_W * BP_EMB); j++) {
            mem_i64 v = pbcgck[j];

            pbcgck[j] = 0;
#ifdef _OPENMP
#pragma omp atomic
#endif
            bcgck[j] += v;
        }
#ifdef _OPENMP
#pragma omp for schedule(static)
#endif
        for (j = 0; j < (int)(BP_HID); j++) {
            mem_i64 v = pbcgcs[j];

            pbcgcs[j] = 0;
#ifdef _OPENMP
#pragma omp atomic
#endif
            bcgcs[j] += v;
        }
#ifdef _OPENMP
#pragma omp for schedule(static)
#endif
        for (j = 0; j < (int)(BP_HID * BPCV_N); j++) {
            mem_i64 v = pbcgcn[j];

            pbcgcn[j] = 0;
#ifdef _OPENMP
#pragma omp atomic
#endif
            bcgcn[j] += v;
        }
    }
    /*
     * 批后串行跟账：按 i 升序遍历，bp_avq 一步步推，最后留下的 bp_advq
     * 就是这一批末尾那个样本的偏离量——显卡那边也是同一个口径。
     */
    bp_advq = 0;
    for (i = 0; i < n; i++) {
        mem_i64 lpq = (mem_i64)(lps[i] * (double)BONE);

        bp_advq = lpq - bp_avq;
        bp_avq += (bp_advq * 2) / 1000;
    }
    free(lps);
    bp_batchn_now = n;
    /*
     * 考试分数只记账，不乘进学习率：把分数乘进步长等于每批各改一次 lr，
     * 那是人为乘子，不是学习。
     */
    if (bp_exam) {
        int mean = (int)(loss_sum / n);

        bp_exam_track(mean);
    }
    bp_flush();
    /* 进度按样本数记，不按批记：学习率衰减的口径必须和串行那条一致，
     * 否则同样的样本量下并行版还停在很高的步长上，读数不可比。 */
    bpstep += (mem_u32)n;
    return loss_sum;
}

/*
 * 一窗多题：窗里末尾 span 个位置各出一道"下一位是什么"的题，前向只做一次，
 * 反向把 span 份梯度攒齐再统一走一遍。
 *
 * 之前一窗只考末位，前面 127 个字节只当上下文用，等于每条数据只拿到一个
 * 标记。同一窗里第 120 位的下一位也摆在眼前，没理由不问。
 *
 * targets[k] 对应 base = BP_CTX - span + k 的下一位。
 */
int bp_train_span(const unsigned short *ctx, const unsigned short *targets,
                  int span)
{
    mem_fx dlog[BP_OUT];
    int loss = 0;
    int k;
    int base0;
    int sc = 100;
    mem_i32 lrbase;
    mem_i32 lreff;

    if (!bpe)
        bp_init();
    if (span < 1)
        span = 1;
    if (span > BP_CTX - ATT_TAIL)
        span = BP_CTX - ATT_TAIL;
    /* 学习率不随步数衰减：没有退火表，也没有下限。 */
    if (bp_lrfix > 0)
        bplr = bp_lrfix;
    /*
     * 一窗多题不摊学习率：Adam 归一化后位移恒等于 lr，摊它等于人为压步长。
     */
    att_set_lr(bplr);
    lrbase = bplr;
    lreff = bplr;
    bp_put(ctx);
    if (bp_noatt) {
        memset(bpdx, 0, sizeof bpdx);
    } else {
        att_forward(bpxw);
        att_dy_clear();
    }
    base0 = BP_CTX - span;
    for (k = 0; k < span; k++) {
        bp_run(base0 + k);
        loss = bp_grad(targets[k], dlog);
        if (bpdiag && bpstep < 8u && k == span - 1)
            fprintf(stderr,
                    "s%u loss %d | t %u | logit0..2 %d %d %d | h0 %d | w2_00 %d | w1_00 %d | e %d %d\n",
                    bpstep, loss, targets[k], bpl[0], bpl[1], bpl[2], bph[0],
                    bpwp[0], bpw1[0], bpe[0], bpe[1]);
        sc = 100;
        if (bp_exam) {
            sc = bp_score(loss);
            bp_exam_track(loss);
            bp_s_sum += sc;
            bp_s_n++;
            lreff = lrbase;
            bplr = lreff;
        }
        bp_back_head(base0 + k, dlog);
    }
    bp_back_input(bp_exam ? lreff : bplr);
    bplr = lrbase;
    if (bp_batchn > 1) {
        bp_batchn_now++;
        if (bp_batchn_now >= bp_batchn)
            bp_flush();
    }
    bpstep++;
    return loss;}

int bp_train(const unsigned short *ctx, unsigned int target)
{
    unsigned short t = (unsigned short)target;

    return bp_train_span(ctx, &t, 1);
}

/*
 * 蒸馏一步：目标不是独热，而是一整条分布（已归一化）。
 *
 * 独热只说"这个字对，其余全错"，梯度里只有一个正位；三元表知道
 * "这几个字都接得上、那个更常见"，整条坡度密得多，一步能改到的东西
 * 不止一个方向。表当老师，网络是唯一输出，两者不打架。
 */
int bp_train_soft(const unsigned short *ctx, const double *tgt)
{
    mem_fx dlog[BP_OUT];
    double p[BP_OUT];
    double loss = 0.0;
    unsigned int i;
    int base = BP_CTX - 1;

    if (!bpe)
        bp_init();
    if (bp_lrfix > 0)
        bplr = bp_lrfix;
    att_set_lr(bplr);
    bp_put(ctx);
    if (bp_noatt) {
        memset(bpdx, 0, sizeof bpdx);
    } else {
        att_forward(bpxw);
        att_dy_clear();
    }
    bp_run(base);

    bp_softmax_all(p);

    /*
     * 目标分布大部分位置是二元的极小值，对损失贡献可以忽略；
     * 只累加真正有份量的几项，否则每步两千次 log 比矩阵乘还贵。
     */
    for (i = 0; i < BP_OUT; i++)
        if (tgt[i] > 1e-4)
            loss -= tgt[i] * log(p[i] > 1e-12 ? p[i] : 1e-12);
    for (i = 0; i < BP_OUT; i++)
        dlog[i] = (mem_fx)((tgt[i] - p[i]) * (double)BONE);

    bp_back_head(base, dlog);
    bp_back_input(bplr);
    if (bp_batchn > 1) {
        bp_batchn_now++;
        if (bp_batchn_now >= bp_batchn)
            bp_flush();
    }
    bpstep++;
    if (loss > (double)BP_LOSS_CAP)
        loss = (double)BP_LOSS_CAP;
    return (int)(loss * 1000.0);
}

/*
 * 采样。贪心在字节级必然踩进两三个字的小环，跳出环靠的不是更大模型，
 * 是别每次都取第一名。温度与 top-k 都在这里，训练那边不用管。
 */
unsigned int bp_pick(const mem_fx *score, int temp_q, unsigned int topk)
{
    double p[BP_OUT];
    double sum = 0.0;
    double r;
    unsigned int i;
    unsigned int keep = BP_OUT;

    if (temp_q <= 0)
        temp_q = 65536;
    if (topk > 0 && topk < BP_OUT)
        keep = topk;
    /* 取前 keep 名：分数过一遍，找第 keep 大的阈值。类只有 256，直接排。 */
    {
        mem_fx th = (mem_fx)(-2147483647 - 1); /* 32 位最小，当"没有阈值"用 */

        if (keep < BP_OUT) {
            mem_fx tmp[BP_OUT];

            memcpy(tmp, score, sizeof tmp);
            for (i = 0; i < keep; i++) {
                unsigned int j;
                unsigned int best = i;

                for (j = i + 1; j < BP_OUT; j++)
                    if (tmp[j] > tmp[best])
                        best = j;
                {
                    mem_fx s = tmp[i];

                    tmp[i] = tmp[best];
                    tmp[best] = s;
                }
            }
            th = tmp[keep - 1];
        }
        /*
         * 分数是 Q20，温度是 Q16 的倍数，两套定标差 16 倍。
         * 早先直接按 Q16 除，等于把 logit 放大十六倍，采样退化成贪心，
         * 一路只会挑第一名，生成锁死在一个字节上。
         */
        for (i = 0; i < BP_OUT; i++) {
            if (keep < BP_OUT && score[i] < th) {
                p[i] = 0.0;
                continue;
            }
            /* 分数已经右移四位，采样这边直接按温度除，不再多缩十六倍。 */
            p[i] = exp((score[i] - th) / (16.0 * (double)temp_q));
            sum += p[i];
        }
        if (sum <= 0.0) {
            unsigned int best = 0;

            for (i = 1; i < BP_OUT; i++)
                if (score[i] > score[best])
                    best = i;
            return best;
        }
        bprnd = mem_lcg_a(bprnd);
        r = (double)((bprnd >> 8) & 0xffffu) / 65536.0 * sum;
        for (i = 0; i < BP_OUT; i++) {
            if (p[i] <= 0.0)
                continue;
            r -= p[i];
            if (r <= 0.0)
                return i;
        }
    }
    return 0u;
}

/* ============================================================
 * 落盘容器（MAGIC7 / "BPRT"）
 *
 * 里面那一段权重的顺序、类型一字不动（还是 MAGIC6 那一份），容器只在它外面
 * 加一层自述：这是什么形状、多少步、稀疏度几、成熟度多长。
 *
 * 为什么要有这一层：MAGIC6 的读法只判"字节数够不够"。把一个 3328 宽、
 * 层数不同的箱子塞进 256 宽的槽里，只要字节数对得上就一路读下去，得到的
 * 是"形状对、数值无意义"的表——静默错，比报错难查得多。有了头，装载时
 * 先比形状，不合就报出两边数字并拒收。
 *
 * 布局：头 96 字节 | 权重段 | 权重段的 crc32（4 字节）。
 * 头里字段全是小端 u32。头自己不带 crc——头写坏了，形状与字节数两处
 * 对不上就先拦住了。
 * ============================================================ */
#define BP_MAGIC7  0x42505254u   /* "BPRT" */
#define BP_CHEAD   96u           /* 头长（字节） */
#define BP_CVER    1u
#define BP_CFLAG_MAT 0x1u        /* bit0：后面跟着成熟度段 */
#define BP_CFLAG_SPK 0x2u        /* bit1：这一档是稀疏口径训出来的 */

/* 头的字段序号（×4 = 字节偏移）。改这个枚举就是改格式，BP_CVER 要同时加一。 */
enum {
    BPOH_MAGIC = 0, BPOH_VER, BPOH_BYTES, BPOH_CRC,
    BPOH_STEP, BPOH_FLAGS,
    BPOH_VOCAB, BPOH_EMB, BPOH_HID, BPOH_LAYER, BPOH_HEAD, BPOH_CTX, BPOH_FF,
    BPOH_TAIL, BPOH_CH,
    BPOH_WBYTES, BPOH_SPK, BPOH_LRBASE, BPOH_MATBYTES, BPOH_SEGN,
    BPOH_TAG = 20            /* 80 字节起：16 字节家族名，不足补 0 */
};

static mem_u32 bp_crc32(const unsigned char *p, size_t n)
{
    static mem_u32 tab[256];
    static int ready = 0;
    mem_u32 c = 0xFFFFFFFFu;
    size_t i;

    if (!ready) {
        mem_u32 k, j, v;

        for (k = 0; k < 256u; k++) {
            v = k;
            for (j = 0; j < 8u; j++)
                v = (v & 1u) ? (0xEDB88320u ^ (v >> 1)) : (v >> 1);
            tab[k] = v;
        }
        ready = 1;
    }
    for (i = 0; i < n; i++)
        c = tab[(c ^ (mem_u32)p[i]) & 0xffu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

/* 权重段本身的字节数（不含头与 crc）。 */
static mem_u32 bp_wsize(void)
{
    /*
     * 魔数 + 步数 + 词嵌入（float）+ 标准层 float + 位置表（float）。
     * 步数必须存：学习率按步数衰减，重载后从零算等于把 lr 顶回初值，
     * 续训会把已经学到的东西冲掉——实测续训两万步 loss 反涨。
     * 老切片、子核、成熟度、att 整块不在这一段里：标准层不读它们。
     */
    return (mem_u32)(8 + 4 * (SHV * SHD) + 4 * BS_WSTD +
                     4 * (SHC * SHD));
}

/* 把整张成熟度表填一个值：全 0 = 每一格都最软，全 255 = 全部定型。
 * 自检用它验"定型后这一步不动"；将来要人显式定型，也走这一个口。 */
void bps_mat_fill(unsigned char v)
{
    if (!bs_mat)
        bs_alloc();
    if (!bs_mat)
        return;
    memset(bs_mat, v, (size_t)BS_GTOT);
}

/* 成熟度段的字节数：一格一字节，与权重段同序；没建表就是 0（老档形态）。 */
static mem_u32 bp_matbytes(void)
{
    return bs_mat ? (mem_u32)((size_t)BS_GTOT) : 0u;
}

/*
 * 权重段与成熟度段各有多长：容器头要记这两个数，读的人不必先拆段
 * 就能认出这是一份什么权重的家。两个数都按"表已经立起来"之后算。
 */
mem_u32 bp_wbytes(void)
{
    if (!bs_mat)
        bs_alloc();
    return bp_wsize();
}

mem_u32 bp_matbytes_n(void)
{
    if (!bs_mat)
        bs_alloc();
    return bp_matbytes();
}

mem_u32 bp_size(void)
{
    /* 长度必须反映真实段长：成熟度表还没建就先建，否则算出来的少一段，
     * 调用方按短长度分缓冲、写的时候就越界（堆损坏就是这么来的）。 */
    if (!bs_mat)
        bs_alloc();
    return (mem_u32)((size_t)BP_CHEAD + (size_t)bp_wsize() +
                     (size_t)bp_matbytes() + 4u);
}

/*
 * 谱系名：这份件是从哪来的。
 * 形状另有 7 个数字字段逐个比对（见 bp_set），这里记的是"血统"——
 * 自训的、从 gpt2 导入的、生长出来的。16 字节，写在头 80 字节处
 * （BPOH_TAG 那一格）。读进一份件时原样收下、再落盘时原样写回，
 * 于是"基于谁的权重"这件事在导入导出之间不丢。
 */
static char bp_fam[17];
void bp_fam_set(const char *s)
{
    size_t i;

    if (!s) { bp_fam[0] = 0; return; }
    for (i = 0; i < 16u && s[i]; i++) bp_fam[i] = s[i];
    bp_fam[i] = 0;
}

mem_u32 bp_get(void *out, mem_u32 cap)
{
    unsigned char *z = (unsigned char *)out;
    mem_u32 *h = (mem_u32 *)out;
    mem_u32 need;
    size_t off;

    if (!out || !bpe)
        return 0;
    if (!bs_ln1w)
        bs_alloc();
    if (!bs_ln1w)
        return 0;
    /* 成熟度表也是这一段的一部分：它没建起来之前算出来的长度是不含它的。 */
    if (!bs_mat)
        bs_alloc();
    need = bp_size();
    if (cap < need) {
        fprintf(stderr, "bp_get: 缓冲 %u B，这一版要 %u B（含成熟度段 %u B）\n",
                (unsigned)cap, (unsigned)need, (unsigned)bp_matbytes());
        return 0;
    }

    memset(z, 0, (size_t)BP_CHEAD);
    off = (size_t)BP_CHEAD;
    /*
     * 权重段自己的头：魔数 + 步数。老档就是靠开头这 8 字节认出来的，
     * 容器把它原样包进去，于是同一段既能当容器的内胆，也能单独当老档被读。
     */
    memcpy(z + off, &(mem_u32){BP_MAGIC6}, 4);
    off += 4;
    memcpy(z + off, &bpstep, 4);
    off += 4;
#define BS_PUT(ptr, n)                                         \
    do {                                                       \
        memcpy(z + off, (ptr), (size_t)(n) * sizeof(float));   \
        off += (size_t)(n) * sizeof(float);                    \
    } while (0)
    BS_PUT(bs_wte, (size_t)BP_OUT * BP_EMB);
    /*
     * 层内十二段按层排，和生态里那份权重同一种排法（pre → layer × L → post）。
     * 内存里仍是段排（bs_ln1w + l*D），只在这里换搬运的偏移。
     * bp_take_w 是它的逆，两处必须一起改，否则写读两边对不上。
     */
    {
        const size_t D = SHD, Q = 3u * SHD, F = SHF;
        const size_t lf = (4u * D * D + 2u * D * F + 9u * D + F) * sizeof(float);
        size_t l;

        for (l = 0; l < SHL; l++) {
            unsigned char *p = z + off + l * lf;
            size_t o = 0;

#define LPUT(ptr, stride, k)                                            \
            do {                                                        \
                memcpy(p + o, (ptr) + l * (stride),                     \
                       (size_t)(k) * sizeof(float));                    \
                o += (size_t)(k) * sizeof(float);                       \
            } while (0)
            LPUT(bs_ln1w, D, D);
            LPUT(bs_ln1b, D, D);
            LPUT(bs_aw,   Q * D, Q * D);
            LPUT(bs_ab,   Q, Q);
            LPUT(bs_aob,  D, D);
            LPUT(bs_wo,   D * D, D * D);
            LPUT(bs_ln2w, D, D);
            LPUT(bs_ln2b, D, D);
            LPUT(bs_fw,   D * F, D * F);
            LPUT(bs_fb,   F, F);
            LPUT(bs_pw,   F * D, F * D);
            LPUT(bs_pb,   D, D);
#undef LPUT
        }
        off += SHL * lf;
    }
    BS_PUT(bs_lnfw, BS_SZ_D);
    BS_PUT(bs_lnfb, BS_SZ_D);
    BS_PUT(bs_wpe, (size_t)(BP_CTX * BP_EMB));
#undef BS_PUT
    /* 成熟度段紧跟在权重段后面：与权重段同序同长，一格一字节。 */
    {
        mem_u32 mb = bp_matbytes();

        if (mb > 0u) {
            memcpy(z + off, bs_mat, (size_t)mb);
            off += (size_t)mb;
        }
    }
    {
        mem_u32 c = bp_crc32(z + (size_t)BP_CHEAD, off - (size_t)BP_CHEAD);

        h[BPOH_MAGIC]    = BP_MAGIC7;
        h[BPOH_VER]      = BP_CVER;
        h[BPOH_BYTES]    = need;
        h[BPOH_CRC]      = c;
        h[BPOH_STEP]     = bpstep;
        h[BPOH_FLAGS]    = (bp_matbytes() > 0u) ? BP_CFLAG_MAT : 0u;
        h[BPOH_VOCAB]    = (mem_u32)BP_OUT;
        h[BPOH_EMB]      = (mem_u32)BP_EMB;
        h[BPOH_HID]      = (mem_u32)BP_HID;
        h[BPOH_LAYER]    = (mem_u32)BP_LAYER;
        h[BPOH_HEAD]     = (mem_u32)BP_HEAD;
        h[BPOH_CTX]      = (mem_u32)BP_CTX;
        h[BPOH_FF]       = (mem_u32)BP_FF;
        h[BPOH_TAIL]     = 0;   /* 标准层单头整宽，不分尾位 */
        h[BPOH_CH]       = 0;   /* 不分通道；尾位/通道是 lang_att 与 12M 档的概念 */
        h[BPOH_WBYTES]   = bp_wsize();
        h[BPOH_SPK]      = 0;   /* 标准层这一路没有稀疏档位，0 = 稠密 */
        h[BPOH_LRBASE]   = 0;
        h[BPOH_MATBYTES] = bp_matbytes();
        h[BPOH_SEGN]     = 1;
        {
            /* 谱系：没指定过就记自训；导入的件保留它原来的来源名。 */
            const char *fam = bp_fam[0] ? bp_fam : "aevum-std";
            size_t fl = strlen(fam);

            if (fl > 16u) fl = 16u;
            memcpy(z + 80, fam, fl);   /* 头已 memset 0，不足自然补 0 */
        }
        memcpy(z + off, &c, 4);
        off += 4;
    }
    return (mem_u32)off;
}

/* 只吃权重段：z 指向段首，n 是段长。老档与新档共用这一份读法。 */
static int bp_take_w(const unsigned char *z, mem_u32 n)
{
    size_t off;

    if (!z || n < 8)
        return 0;
    memcpy(&bpstep, z + 4, 4);
    off = 8;
    if (n < bp_wsize())
        return 0;
    if (!bpe)
        bp_init();
    if (!bs_ln1w)
        bs_alloc();
    if (!bs_ln1w)
        return 0;
#define BS_TAKE(ptr, k)                                              \
    do {                                                             \
        memcpy((ptr), z + off, (size_t)(k) * sizeof(float));         \
        off += (size_t)(k) * sizeof(float);                          \
    } while (0)
    BS_TAKE(bs_wte, SHV * SHD);
    /*
     * 层内十二段按层排，不按段排：容器与生态里那份权重都是 pre → layer × L
     * → post。整段跨层连拷会把层 1 的 ln1w 当成层 0 的 ln1b，一路错位到底。
     * 内存里仍是段排，只在这里换搬运的偏移；bp_get 是它的逆。
     */
    {
        const size_t D = SHD, Q = 3u * SHD, F = SHF;
        const size_t lf = (4u * D * D + 2u * D * F + 9u * D + F) * sizeof(float);
        size_t l;

        for (l = 0; l < SHL; l++) {
            const unsigned char *p = z + off + l * lf;
            size_t o = 0;

#define LTAKE(ptr, stride, k)                                           \
            do {                                                        \
                memcpy((ptr) + l * (stride), p + o,                     \
                       (size_t)(k) * sizeof(float));                    \
                o += (size_t)(k) * sizeof(float);                       \
            } while (0)
            LTAKE(bs_ln1w, D, D);
            LTAKE(bs_ln1b, D, D);
            LTAKE(bs_aw,   Q * D, Q * D);
            LTAKE(bs_ab,   Q, Q);
            LTAKE(bs_aob,  D, D);
            LTAKE(bs_wo,   D * D, D * D);
            LTAKE(bs_ln2w, D, D);
            LTAKE(bs_ln2b, D, D);
            LTAKE(bs_fw,   D * F, D * F);
            LTAKE(bs_fb,   F, F);
            LTAKE(bs_pw,   F * D, F * D);
            LTAKE(bs_pb,   D, D);
#undef LTAKE
        }
        off += SHL * lf;
    }
    BS_TAKE(bs_lnfw, BS_SZ_D);
    BS_TAKE(bs_lnfb, BS_SZ_D);
    BS_TAKE(bs_wpe, SHC * SHD);
#undef BS_TAKE
    return 1;
}

/* 只吃成熟度段：与权重段同序同长，一格一字节。长度不对就是形状不对，整份拒。 */
static int bp_take_m(const unsigned char *z, mem_u32 n)
{
    if (!z || !bs_mat)
        return 0;
    if (n != (mem_u32)((size_t)BS_GTOT)) {
        fprintf(stderr, "bp_take_m: 成熟度段 %u B，这一版要 %u B\n",
                (unsigned)n, (unsigned)((size_t)BS_GTOT));
        return 0;
    }
    memcpy(bs_mat, z, (size_t)n);
    return 1;
}

int bp_set(const void *in, mem_u32 n)
{
    const unsigned char *z = (const unsigned char *)in;
    mem_u32 magic;

    if (!in || n < 4u)
        return 0;
    memcpy(&magic, z, 4);

    if (magic == BP_MAGIC7) {
        const mem_u32 *h = (const mem_u32 *)z;

        /*
         * 形状按头走：模型形状这一层由文件决定，不再拿编译期常量去比对。
         * 表写下去之后，标准层的 bs_alloc / bp_wsize / bp_take_w 全都跟着它走；
         * 老切片路径那些静态数组仍按编译期常量，这里不碰它们。
         */
        {
            mem_u32 tab[AE_SR_N];
            int ti;

            /* 先拷当前表（含档名缺省）：头里只给七个数，卷积那五项的缺省要留住。 */
            for (ti = 0; ti < AE_SR_N; ti++)
                tab[ti] = ae_shape_h[ti];
            tab[AE_SR_DIM]   = h[BPOH_EMB];
            tab[AE_SR_CTX]   = h[BPOH_CTX];
            tab[AE_SR_HID]   = h[BPOH_HID];
            tab[AE_SR_VOCAB] = h[BPOH_VOCAB];
            tab[AE_SR_LAYER] = h[BPOH_LAYER];
            tab[AE_SR_HEAD]  = h[BPOH_HEAD];
            tab[AE_SR_FF]    = h[BPOH_FF];
            ae_shape_rt_set(tab);
            bs_ln1w = 0;
            bs_mat = 0;
        }

        if (n < BP_CHEAD + 4u || h[BPOH_VER] != BP_CVER) {
            fprintf(stderr, "bp_set: 头不完整，或版本不是 %u\n", (unsigned)BP_CVER);
            return 0;
        }
        if (h[BPOH_BYTES] != n) {
            fprintf(stderr, "bp_set: 头记 %u B，实际 %u B\n",
                    (unsigned)h[BPOH_BYTES], (unsigned)n);
            return 0;
        }
        /*
         * 谱系不拒：记下来，落盘时原样写回。
         * 它的作用是回答"这份权重基于谁"，不是判断能不能加载——
         * 能不能加载由上面 7 个数字字段加权重段长度管。
         */
        {
            size_t fi;

            for (fi = 0; fi < 16u && z[80 + fi]; fi++)
                bp_fam[fi] = (char)z[80 + fi];
            bp_fam[fi] = 0;
        }
        if (h[BPOH_WBYTES] != bp_wsize()) {
            fprintf(stderr, "bp_set: 权重段 %u B，这一版要 %u B\n",
                    (unsigned)h[BPOH_WBYTES], (unsigned)bp_wsize());
            return 0;
        }
        if (h[BPOH_MATBYTES] != 0u &&
            h[BPOH_MATBYTES] != (mem_u32)((size_t)BS_GTOT)) {
            fprintf(stderr, "bp_set: 成熟度段 %u B，这一版要么 0 要么 %u B\n",
                    (unsigned)h[BPOH_MATBYTES], (unsigned)((size_t)BS_GTOT));
            return 0;
        }
        {
            mem_u32 c, want, covered = bp_wsize() + h[BPOH_MATBYTES];

            memcpy(&want, z + (size_t)BP_CHEAD + (size_t)covered, 4);
            c = bp_crc32(z + (size_t)BP_CHEAD, (size_t)covered);
            if (c != want) {
                fprintf(stderr, "bp_set: crc 不符（档里 %08x，算出来 %08x）\n",
                        (unsigned)want, (unsigned)c);
                return 0;
            }
        }
        if (!bp_take_w(z + (size_t)BP_CHEAD, bp_wsize()))
            return 0;
        if (h[BPOH_MATBYTES] > 0u) {
            if (!(h[BPOH_FLAGS] & BP_CFLAG_MAT)) {
                fprintf(stderr, "bp_set: 头里有成熟度段，flags 却没置位\n");
                return 0;
            }
            if (!bp_take_m(z + (size_t)BP_CHEAD + (size_t)bp_wsize(),
                           h[BPOH_MATBYTES]))
                return 0;
        } else if (bs_mat) {
            /* 档里没有成熟度段：从零算，全零 = 每一格最软。 */
            memset(bs_mat, 0, (size_t)BS_GTOT);
        }
        return 1;
    }

    if (magic == BP_MAGIC6) {
        /*
         * 老档：只有权重段，没有头。仍认，但只能靠长度判断形状——
         * 它没法告诉我们自己是几层几头，长度对上就收，对不上就报两边数字。
         */
        if (n != bp_wsize()) {
            fprintf(stderr, "bp_set: 老档 %u B，这一版权重段 %u B\n",
                    (unsigned)n, (unsigned)bp_wsize());
            return 0;
        }
        if (!bp_take_w(z, n))
            return 0;
        /* 老档没有成熟度段：全零起步，等于"每一格都还没定型"。 */
        if (bs_mat)
            memset(bs_mat, 0, (size_t)BS_GTOT);
        return 1;
    }

    fprintf(stderr, "bp_set: 认不得的魔数 %08x（认 %08x 容器 / %08x 老档）\n",
            (unsigned)magic, (unsigned)BP_MAGIC7, (unsigned)BP_MAGIC6);
    return 0;
}

/* ---------------- 标准层只前向：给 driver 的 --lang 用 ----------------
 *
 * 老路径（bp_forward_init / bp_forward_tick）建的是切片那套
 * bpe/bpw1/bpw2/bpcvk/bplagw，一次前向只认 128 维的 BP_HID 隐层，走不到
 * gpt2 的 12 层标准层。这一组是另一条路：表由 bs_alloc 立，前向就是 bps_run，
 * 和 std_nats / bps_forward 完全同一份实现，不再有第二套。
 */

/* 立标准层 + 只前向模式。顺序不能反：bs_fwd_only 先置上，bs_alloc 才会跳过
 * 那 990 MB 梯度块；反过来就先按全量分配了。权重随后由 bp_set 装进来。 */
void bp_forward_init_std(void)
{
    bps_set_fwd_only(1);
    bp_set_std(1);
    bpstep = 0;
}

/* 第 base 位、LNf 之后的隐层（BP_EMB 个 float）。
 * 器官的读出矩阵就吃这一份，不再经过 act_nin 那几十维感知特征。 */
void bps_last_h(int base, float *out, int cap)
{
    int d;

    if (!bs_act || !out || cap < (int)BP_EMB)
        return;
    if (base < 0) base = 0;
    if (base > (int)BP_CTX - 1) base = (int)BP_CTX - 1;
    for (d = 0; d < (int)BP_EMB; d++)
        out[d] = (float)bs_act[(size_t)base * BP_EMB + d];
}
#endif  /* BP_DEVICE：装载、落盘、批结算都是主机侧的活 */



