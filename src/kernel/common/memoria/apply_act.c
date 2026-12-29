#include "apply_act.h"
#include <stdlib.h>

#include "project_math.h"
#include "base_types.h"
#include "base_learn.h"
#include "shape.h"   /* 形状的唯一来源：宽度从容器那张表取，不再由本文件的常数定 */

/*
 * 初值不是零。零输出等于停着不动，车永远拿不到第一次奖励，学习就无从开始。
 * 这里给的是一个粗解：油门随前方净空减小而减小，方向朝目标方位打。
 * 学习要做的是把这个粗解改好，而不是从一片空白里赌出来。
 */
/*
 * 这些数的默认值都在 mem_learn.h。宏留着名字是为了不动用它的地方：值从
 * mem_lr 取，核那边改一个数，这里同一步就看到。
 */
#define ACT_LR ((mem_fx)mem_lr.act_lr)       /* 3/100：迹把十拍的梯度攒起来，单拍步长跟着放大，但不能大到漂 */
#define ACT_NOISE ((mem_fx)mem_lr.act_noise) /* 0.10：加了才探索得到，太大车会抖 */
#define ACT_CAP ((mem_fx)mem_lr.act_cap)     /* ±2.0：留出翻转余地，不许吃满 */
#define ACT_TRACE_DECAY ((mem_fx)mem_lr.act_trace_decay) /* γλ = 0.90：一拍的奖励能追到前六拍的动作上 */
#define ACT_GAMMA ((mem_fx)mem_lr.act_gamma)             /* γ = 0.90：下一状态价值的折扣 */
#define ACT_TRACE_CAP ((mem_fx)mem_lr.act_trace_cap)     /* ±3.0：迹不许无限攒 */
#define ACT_VLR ((mem_fx)mem_lr.act_vlr)     /* 5/100：价值头学得比策略快一点 */
#define ACT_VCAP ((mem_fx)mem_lr.act_vcap)   /* ±4.0：价值就这个量级 */
/*
 * 学习率衰减：lr = ACT_LR / (1 + t/HORIZON)。固定学习率跑一万拍会把学到的
 * 东西又推走——策略一直在动，它没有"停在一个好解上"的机会。前三千拍按满速
 * 学，之后越来越慢，最后基本停住。
 */
#define ACT_LR_HORIZON ((mem_i64)mem_lr.act_lr_horizon)

/*
 * 专家。一个专家就是一套 15→2 的线性头。初始只有一个，用满之后才分裂，
 * 每拍只让门控挑中的那个出力——技能模块化、稀疏激活、按需生长是同一
 * 件事的三面。
 *
 * 分裂沿用 memoria 的规矩：新专家先复制当前权重，所以分裂那一步输出
 * 不变，是"函数保持"的，不会把已经调好的东西掀翻。
 */

static const mem_fx act_w0[ACT_OUT][ACT_IN] = {
        /*
         * throttle 看两路：正前净空给前进，目标方位余弦给倒档。feat[1] = cos(rel)，
         * 目标在正后方时是 -1，这一项让"倒车"从第一拍就是一个可用技能，而不是
         * 等 REINFORCE 从零学。退多少、退不退，仍由这一层自己调。
         *
         * 两项必须同号且倒档那项更大：原来这一格写成 -16384，cos(rel) = -1 时
         * 反算成 +0.25，目标在背后反而油门更大，五个种子跑三千拍一次都没退过。
         * 现在 +0.6 对 net 0.3，正前方约 0.9，正后方约 -0.3。
         * steer: 朝目标打，最近那棵树在哪边就往另一边让。
         *
         * 后四路是记忆：上一拍的油门、上一拍的方向、上一拍的速度、连着贴住
         * 几拍。前十一路上全是"现在是什么样"，它看不见自己刚在干什么——退
         * 半米就翻回油门、刚撞上又顶上，都是因为没有这一段。这四路给零权重
         * 起步，让奖励自己决定要不要用。
         */
        { 0, 39322, 0, 0, 19661, 0, 0, 0, 0, 0, 0, 32768, 0, 0, 0 },
        { 49152, 0, 0, 0, 0, 0, 0, 0, 0, -22938, 0, 0, 0, 0, 0 }
};static mem_fx *act_exw;        /* cap * nout * act_nin */
static mem_fx *act_exb;        /* cap * nout */
static mem_u32 act_nout = ACT_OUT; /* 输出维数。车是 2；换任务就换它，不动结构。 */
static mem_u32 act_nin = ACT_IN;   /* 输入维数。车是 17；换数据就换它，不动结构。 */
static mem_u32 act_cap;        /* 已经分配了几个专家的位置 */
static mem_u32 act_nexp = 1u;  /* 活着的专家数 */
static int act_route = 0;      /* 局面路由：按原型就近认领，默认关 */
static int act_route_init = 0; /* 原型还没贴到数据上 */
static mem_fx *act_proto;
static mem_u32 *act_rcnt;
static mem_u32 act_rtick = 0;
static mem_i64 act_last_split = 0;
static int act_sfail = 0;              /* 按成败分裂，默认关 */
static mem_u32 *act_ok;
static mem_u32 *act_fail;
static mem_u32 act_cur;        /* 这一拍被门控选中的那个 */

/*
 * 门控：每个专家一条线性打分 gb + gw·feat，谁高谁上。它回答的不是"该
 * 怎么打方向"，而是"这种局面该交给谁"——路面开阔时一个专家就够了，
 * 贴着树缝、倒着摆正这些情形才需要各自的专家。
 *
 * 打分不用 argmax 硬切：新赢家要连赢 ACT_GATE_HOLD 拍才换人，否则在
 * 两个专家交界处每拍跳一次，迹就散成两半，谁都学不动。
 */
#define ACT_GATE_HOLD 5
#define ACT_GATE_LR ((mem_fx)mem_lr.act_gate_lr)   /* 门控比动作慢 */
/* 门控给落选者的反向推力只算一半：选错要罚，但别把另一个彻底掐死。 */
#define ACT_GATE_NEG ((mem_fx)mem_lr.act_gate_neg)
/*
 * 分裂：某个专家在自己负责的局面里持续吃负优势，说明这一片它一个线性
 * 头罩不住了，才长出第二个。阈值取得很保守——容量从来不是瓶颈，乱长
 * 只会把已经调好的东西拆散。
 */
#define ACT_SPLIT_HOLD 400    /* 连续这么多拍负优势才考虑 */
#define ACT_SPLIT_COOL 4000   /* 两次分裂之间至少隔这么多拍：两次之间得攒够样本，
                               * 否则每个新专家只分到几百拍，学不动，数量长得越多越亏 */

static mem_u32 act_split_hold = ACT_SPLIT_HOLD;
static mem_u32 act_split_cool = ACT_SPLIT_COOL;
#define ACT_SPLIT_MIN 600      /* 这个专家至少训过这么多拍 */
/*
 * 优势均值低于 -0.02。这个 -0.02 是"每拍收益"的刻度，不是 1.0 满值刻度：
 * 每拍奖励是 prog * 6554，prog 封在 ±0.12，所以单拍优势最大才 786，
 * 原来写的 -1311 比它可能取到的最负值还低，这个门永远打不开。
 */
#define ACT_SPLIT_Q (-131)
#define ACT_SPLIT_KNOCK 1638   /* 新专家初始偏置，先让它被选中接手 */
static mem_fx *act_gw;
static mem_fx *act_gb;
static mem_fx *act_q;   /* 被选中时的优势均值，定点 */
static mem_u32 *act_touch;
static mem_u32 *act_bad;
/* 本轮窗口里每个专家被认领了几次，用来判断它是不是白占位置。 */
static mem_u32 *act_hit;
/* 每个专家出生的拍数。刚分裂出来的专家在探索期本来就被选得少，不能
 * 拿"最近没接过手"去判它——那是把新生儿当死人埋。 */
static mem_u32 *act_birth;
static mem_u32 act_wtick;
/* 修剪：四千拍一次都没接过手的专家真拿掉，位置留给下一次分裂。默认开——
 * 这是生长的一环，数量靠它自己平衡，不靠人为设上限。 */
static mem_u32 act_recycle = 1u;
static mem_u32 act_hold;
static mem_u32 act_win;

/*
 * 宽度：一个线性头表达不完的时候，先长一个非线性基，再长第二个——一次
 * 一个，不是一次一层。每个基就是 φ(w·x) 这种固定的弯折，只有它的系数
 * a 要学。a 从 0 起步，所以长出来的那一刻输出一位都不变，跟 memoria 的
 * 加宽是同一个规矩。
 *
 * w 不学。随机固定的基照样能把曲面拧弯，而一学 w 就会和主权重抢梯度，
 * 之前整层隐层输就输在这里：8 个 unit 一起动，车直接不走了。
 */
#define ACT_UNIT_SEED 8        /* 起步给几个，不是上限：要更多就翻倍 */
#define ACT_ULR 3277           /* 0.05：a 从零起步，比主权重快一点才起得来 */
#define ACT_UCAP 65536         /* a 最多到 1.0，再多就把线性头盖住了 */
#define ACT_ZCAP 262144        /* z 到 ±4.0 之后 φ 基本饱和，别让它继续涨 */
static mem_fx *act_uw;         /* act_ucap * act_nin */
static mem_fx *act_ub;         /* act_ucap */
/*
 * 共享基的系数：基函数 uw 是全专家共用的一套，但系数按输出维分开——
 * 同一个弯折，第一维用它往上，第二维可以用它往下。nout*act_ucap。
 */
static mem_fx *act_eua;
static mem_fx *act_h;          /* act_ucap */
static mem_fx *act_ut;         /* act_ucap：基系数的迹 */
static mem_u32 act_nunit;      /* 在用几个 */
static mem_u32 act_ucap;       /* 分配了几个 */
/*
 * 生长判据。不是"误差大于某个数就长"，是看窗口里的平均残差还刷不刷新
 * 自己的低点：连续两个窗口都刷不动，说明现有基吃满了，才加一个；加的
 * 方向取窗口内残差和输入的相关——哪一维的输入老在解释不了的误差上同向
 * 出现，新基就朝哪一维弯。
 */
#define ACT_UL_WIN 512
static mem_i64 *act_ul_corr;   /* nout*act_nin */
static mem_i64 *act_ul_e;      /* nout */
static mem_i64 act_ul_err;
static mem_i64 act_ul_best;
static mem_u32 act_ul_n;
static mem_u32 act_ul_stall;
/*
 * 试用期。新基不是长出来就算数：旧系数全冻结，只让这一个学；几个窗口
 * 压不下误差就删掉，状态回到长它之前。压下去了才转正、旧账重新开动。
 * 跟专家的试用期同一条规矩——新生儿先证明自己，再进主权重。
 */
#define ACT_UTRIAL_NONE 0xffffffffu
static mem_u32 act_utrial;
static mem_u32 act_ut_win;
static mem_i64 *act_bsum;   /* nout*act_nin：一批里攒下的 err*feat */
static mem_u32 act_bn;
static mem_u32 act_batch = 1u;
static mem_i64 act_ut_base;
/* 自动长基默认关：结构通,numeric 上还没换来效果,不能默认开。 */
static int act_ugrow;
/*
 * 分类模式：输出维当成类别分数，目标是类别编号，用结构化感知机更新。
 * 回归那条路（act_set_target）逐位不变——字节不是数，138 和 139 不比
 * 138 和 200 更相近，拿回归去做下一字节预测，目标本身就把模型按住了。
 */
static mem_u32 act_cls;
static mem_u32 act_cls_label;
static mem_u32 act_cls_has;

#define UW(k,j) act_uw[(size_t)(k) * act_nin + (size_t)(j)]

/*
 * 交互项。线性头的权重是常数，它表达不了"前方越窄，转向越该听目标的"
 * 这种条件关系——同一把舵在开阔地和树缝里用的是同一个系数。乘一对特征
 * 就有了条件：左净空 × 目标方位，等于"左边拥挤时，目标在哪边就更重要"。
 *
 * 权重从零起步，所以加进来那一刻输出一位不变。这是一次只长一个参数
 * 的同一种长法，只是方向不同：不是加弯折，是加耦合。
 */
#define ACT_AUG 4
static mem_fx *act_aw;   /* ACT_AUG * nout */
static mem_fx act_af[ACT_AUG];
static mem_fx *act_at;   /* ACT_AUG * nout */
static mem_u32 act_naug;

/*
 * 成熟度。每个权重配一个 0~255 的 m，更新量乘 (255-m)/255。它不是"冻结
 * 一半参数"，是让用得久、吃过甜头的那几格自己变硬——没有谁去指定哪些
 * 该保护。
 *
 * 长的方向也跟别处一样：新参数 m 从 0 起步，天然最软；主干那几格几千拍
 * 跑下来自己就硬了。吃亏的地方会往回软一点，所以错的东西还改得动——
 * 只硬不软就成了化石。
 */
#define ACT_META_CAP ((mem_u32)mem_lr.act_meta_cap)   /* 再硬也留三成可塑性，别把主干变成化石 */
#define ACT_META_FLOOR ((mem_i64)mem_lr.act_meta_floor) /* 最硬也留一点可塑性，别变成彻底不动 */
#define ACT_META_UP ((mem_u32)mem_lr.act_meta_up)     /* 占便宜：一次涨这么多 */
#define ACT_META_DOWN ((mem_u32)mem_lr.act_meta_down) /* 吃了亏：往回退一点 */
#define ACT_META_EVENT ((mem_fx)mem_lr.act_meta_event) /* |adv| 超过这个才算"有事发生" */
#define ACT_META_TRACE ((mem_fx)mem_lr.act_meta_trace) /* 只有真被推过的参数才记账 */
static mem_u32 *act_m;   /* cap * nout * act_nin，成熟度 */
static mem_u32 act_meta;

static mem_fx *last_feat;
static mem_fx *last_eps; /* nout */
static mem_fx *act_ybuf; /* nout：这一拍的输出，宽了也放得下 */
/*
 * 目标驱动：这一拍不是"做了动作、拿了奖励"，而是"该输出这些数"。
 * 误差直接推权重，每个输出维只推自己那一行——delta 规则，不用反向传播，
 * 也不碰别的维。范围外的误差不学，免得一个离谱的目标把权重拽飞。
 */
#define ACT_TCAP 65536
#define ACT_TLR 256
/* 基那一层单独一个步长：它乘进去的是 h（约 7k），比特征小一截，用同一个
 * 步长会爬得比线性那层慢一个量级。 */
#define ACT_TLA 8192
static mem_fx *act_tgt;
static mem_u32 act_tgt_n;
/*
 * 资格迹：每个参数一条，记着"最近几拍是往哪个方向推的、推了多狠"。
 * 奖励不是每拍都有，到点的 +0.25 和撞树的 -0.25 都只能记在迹上，
 * 等它们发生的时候再回头找那几拍的动作算账。这就是 TD(λ) 的 λ。
 */
static mem_fx *act_trace;   /* cap * nout * act_nin */
/*
 * 状态价值 V(s) = vw·feat + vb。它不产生动作，只回答"站在这个位置上，
 * 接下来大概能拿多少奖励"。actor 拿 r - V(s) 当优势，比减一个全局均值
 * 准得多：靠近目标时 V 本来就高，这时候拿到同样的奖励不算功劳；朝空处
 * 走时 V 低，稍微靠近一点就是正优势。
 */
static mem_fx *act_vw;
static mem_fx act_vb;
static mem_fx last_v;
/*
 * 待结算的那一拍：奖励先存着，等下一拍的 V(s') 出来才知道它值多少。
 * 不这么做，撞车的价格只能靠常数——常数没看见"这段路本来就到此为止"。
 */
static mem_fx *act_pend_feat;
static mem_fx act_pend_v;
static mem_i64 act_pend_r;
static mem_u32 act_pend;
static mem_u32 act_term;
static mem_u32 act_td;   /* 1：段末结算（TD）；0：一拍一结的老账 */
static mem_u32 act_ready;
static mem_u32 act_count;
static mem_u32 act_seed = 20261206u;

/*
 * 输出端所有二维表都摊成一维，stride 用运行时的 act_nout。这样一个专家
 * 能有任意多个输出维：车是 2，字表是几百，代码一行不用改。
 */
#define EXW(e,i,j) act_exw[(((mem_u32)(e) * act_nout) + (mem_u32)(i)) * act_nin + (mem_u32)(j)]
#define EXB(e,i)   act_exb[((mem_u32)(e) * act_nout) + (mem_u32)(i)]
#define TRC(e,i,j) act_trace[(((mem_u32)(e) * act_nout) + (mem_u32)(i)) * act_nin + (mem_u32)(j)]
#define EUA(i,k) act_eua[((size_t)(i)) * act_ucap + (size_t)(k)]
#define MET(i,j)   act_m[(mem_u32)(i) * act_nin + (mem_u32)(j)]
#define PROTO(e,j) act_proto[(size_t)(e) * act_nin + (size_t)(j)]
#define GW(e,j)    act_gw[(size_t)(e) * act_nin + (size_t)(j)]
#define VW(j)      act_vw[(size_t)(j)]
#define PF(j)      act_pend_feat[(size_t)(j)]
#define LF(j)      last_feat[(size_t)(j)]
#define AWV(k,i)   act_aw[(mem_u32)(k) * act_nout + (mem_u32)(i)]
#define ATV(k,i)   act_at[(mem_u32)(k) * act_nout + (mem_u32)(i)]

static mem_u32 act_rand(void)
{
    act_seed = mem_lcg_b(act_seed);
    return (act_seed >> 16) & 0x7fffu;
}

/* 一拍探索噪声，±ACT_NOISE，中心为零。 */
static mem_fx act_noise(void)
{
    mem_i32 k = (mem_i32)(act_rand() % 2001u) - 1000;

    return (mem_fx)(k * ACT_NOISE / 1000);
}

static mem_fx act_clamp1(mem_i64 v)
{
    return mem_sat64(v);
}

/*
 * 专家表按需长：从八起步，装满了翻倍。没有"最多几个"的常数——唯一的
 * 止境是内存分配失败，那是物理的，不是谁设的帽子。每个数组单独扩，
 * 任何一个失败就整次放弃，旧指针旧数据原样不动。
 */
static void act_zero(void *p, size_t n)
{
    unsigned char *q = (unsigned char *)p;
    size_t i;

    for (i = 0; i < n; i++)
        q[i] = 0;
}

/*
 * 专家表按需长：从八起步，装满了翻倍。没有"最多几个"的常数——唯一的
 * 止境是内存分配失败，那是物理的，不是谁设的帽子。每个数组单独扩，
 * 任何一个失败就整次放弃，旧指针旧数据原样不动。
 * 新长出来的那几格一律清零：分配器给的旧内容是上一轮的残留，不是状态。
 */
static int act_grow(mem_u32 need)
{
    mem_u32 cap;
    mem_u32 old = act_cap;
    mem_u32 add;
    void *p;

    if (need <= act_cap)
        return 1;
    cap = act_cap ? act_cap : 8u;
    while (cap < need) {
        if (cap > 0x10000000u)
            return 0;
        cap *= 2u;
    }
    add = cap - old;
    p = realloc(act_exw, (size_t)cap * act_nout * act_nin * sizeof(mem_fx));
    if (!p)
        return 0;
    act_exw = p;
    act_zero((char *)act_exw + (size_t)old * act_nout * act_nin * sizeof(mem_fx),
             (size_t)add * act_nout * act_nin * sizeof(mem_fx));
    p = realloc(act_trace, (size_t)cap * act_nout * act_nin * sizeof(mem_fx));
    if (!p)
        return 0;
    act_trace = p;
    act_zero((char *)act_trace + (size_t)old * act_nout * act_nin * sizeof(mem_fx),
             (size_t)add * act_nout * act_nin * sizeof(mem_fx));
    p = realloc(act_exb, (size_t)cap * act_nout * sizeof(mem_fx));
    if (!p)
        return 0;
    act_exb = p;
    act_zero((char *)act_exb + (size_t)old * act_nout * sizeof(mem_fx),
             (size_t)add * act_nout * sizeof(mem_fx));
    p = realloc(act_gw, (size_t)cap * act_nin * sizeof(mem_fx));
    if (!p)
        return 0;
    act_gw = p;
    act_zero((char *)act_gw + (size_t)old * act_nin * sizeof(mem_fx),
             (size_t)add * act_nin * sizeof(mem_fx));
    p = realloc(act_gb, (size_t)cap * sizeof *act_gb);
    if (!p)
        return 0;
    act_gb = p;
    act_zero((char *)act_gb + (size_t)old * sizeof(mem_fx),
             (size_t)add * sizeof(mem_fx));
    p = realloc(act_proto, (size_t)cap * act_nin * sizeof(mem_fx));
    if (!p)
        return 0;
    act_proto = p;
    act_zero((char *)act_proto + (size_t)old * act_nin * sizeof(mem_fx),
             (size_t)add * act_nin * sizeof(mem_fx));
    p = realloc(act_q, (size_t)cap * sizeof *act_q);
    if (!p)
        return 0;
    act_q = p;
    act_zero((char *)act_q + (size_t)old * sizeof(mem_fx),
             (size_t)add * sizeof(mem_fx));
    p = realloc(act_touch, (size_t)cap * sizeof *act_touch);
    if (!p)
        return 0;
    act_touch = p;
    act_zero((char *)act_touch + (size_t)old * sizeof(mem_u32),
             (size_t)add * sizeof(mem_u32));
    p = realloc(act_bad, (size_t)cap * sizeof *act_bad);
    if (!p)
        return 0;
    act_bad = p;
    act_zero((char *)act_bad + (size_t)old * sizeof(mem_u32),
             (size_t)add * sizeof(mem_u32));
    p = realloc(act_ok, (size_t)cap * sizeof *act_ok);
    if (!p)
        return 0;
    act_ok = p;
    act_zero((char *)act_ok + (size_t)old * sizeof(mem_u32),
             (size_t)add * sizeof(mem_u32));
    p = realloc(act_fail, (size_t)cap * sizeof *act_fail);
    if (!p)
        return 0;
    act_fail = p;
    act_zero((char *)act_fail + (size_t)old * sizeof(mem_u32),
             (size_t)add * sizeof(mem_u32));
    p = realloc(act_rcnt, (size_t)cap * sizeof *act_rcnt);
    if (!p)
        return 0;
    act_rcnt = p;
    act_zero((char *)act_rcnt + (size_t)old * sizeof(mem_u32),
             (size_t)add * sizeof(mem_u32));
    p = realloc(act_hit, (size_t)cap * sizeof *act_hit);
    if (!p)
        return 0;
    act_hit = p;
    act_zero((char *)act_hit + (size_t)old * sizeof(mem_u32),
             (size_t)add * sizeof(mem_u32));
    p = realloc(act_birth, (size_t)cap * sizeof *act_birth);
    if (!p)
        return 0;
    act_birth = p;
    act_zero((char *)act_birth + (size_t)old * sizeof(mem_u32),
             (size_t)add * sizeof(mem_u32));
    p = realloc(act_aw, (size_t)ACT_AUG * act_nout * sizeof(mem_fx));
    if (!p)
        return 0;
    act_aw = p;
    p = realloc(act_at, (size_t)ACT_AUG * act_nout * sizeof(mem_fx));
    if (!p)
        return 0;
    act_at = p;
    p = realloc(act_m, (size_t)act_nout * act_nin * sizeof(mem_u32));
    if (!p)
        return 0;
    act_m = p;
    p = realloc(last_eps, (size_t)act_nout * sizeof(mem_fx));
    if (!p)
        return 0;
    last_eps = p;
    p = realloc(act_ybuf, (size_t)act_nout * sizeof(mem_fx));
    if (!p)
        return 0;
    act_ybuf = p;
    p = realloc(act_bsum, (size_t)act_nout * act_nin * sizeof(mem_i64));
    if (!p)
        return 0;
    act_bsum = p;
    p = realloc(act_ul_corr, (size_t)act_nout * act_nin * sizeof(mem_i64));
    if (!p)
        return 0;
    act_ul_corr = p;
    p = realloc(act_ul_e, (size_t)act_nout * sizeof(mem_i64));
    if (!p)
        return 0;
    act_ul_e = p;
    p = realloc(last_feat, (size_t)act_nin * sizeof(mem_fx));
    if (!p)
        return 0;
    last_feat = p;
    p = realloc(act_vw, (size_t)act_nin * sizeof(mem_fx));
    if (!p)
        return 0;
    act_vw = p;
    p = realloc(act_pend_feat, (size_t)act_nin * sizeof(mem_fx));
    if (!p)
        return 0;
    act_pend_feat = p;
    p = realloc(act_eua, (size_t)act_nout *
                              (act_ucap ? act_ucap : ACT_UNIT_SEED) * sizeof(mem_fx));
    if (!p)
        return 0;
    act_eua = p;
    act_cap = cap;
    return 1;
}
static int act_unit_grow(mem_u32 need)
{
    mem_u32 cap = act_ucap ? act_ucap : ACT_UNIT_SEED;
    mem_u32 old = act_ucap;
    mem_fx *p;
    mem_fx *nu;
    mem_u32 k;
    mem_u32 i;
    mem_u32 j;

    if (need <= act_ucap)
        return 1;
    while (cap < need)
        cap *= 2;
    p = realloc(act_uw, (size_t)cap * act_nin * sizeof(mem_fx));
    if (!p)
        return 0;
    act_uw = p;
    p = realloc(act_ub, (size_t)cap * sizeof(mem_fx));
    if (!p)
        return 0;
    act_ub = p;
    p = realloc(act_h, (size_t)cap * sizeof(mem_fx));
    if (!p)
        return 0;
    act_h = p;
    p = realloc(act_ut, (size_t)cap * sizeof(mem_fx));
    if (!p)
        return 0;
    act_ut = p;
    /* 系数按维摊在 ucap 上，stride 一变就得整块重建。 */
    nu = (mem_fx *)calloc((size_t)(act_nout ? act_nout : 1u) * cap, sizeof(mem_fx));
    if (!nu)
        return 0;
    if (act_eua) {
        for (i = 0; i < act_nout; i++)
            for (k = 0; k < old; k++)
                nu[(size_t)i * cap + k] = act_eua[(size_t)i * old + k];
        free(act_eua);
    }
    act_eua = nu;
    act_ucap = cap;
    for (k = old; k < cap; k++) {
        mem_u32 u = k * 7919u + 3u;

        act_ub[k] = 0;
        act_h[k] = 0;
        act_ut[k] = 0;
        for (j = 0; j < act_nin; j++) {
            u = mem_lcg_b(u);
            UW(k,j) = (mem_fx)((mem_i32)((u >> 16) & 0x7fffu) % 16385 - 8192);
        }
    }
    return 1;
}

/*
 * 按窗口里攒下的残差方向长一个新基。系数为零，加进去那一刻输出不变。
 * 不对准残差的话，新基就是又掷一次骰子，长一千个也不解决问题。
 */
static int act_unit_birth(void)
{
    mem_u32 bi = 0;
    mem_u32 i;
    mem_u32 j;
    mem_i64 be = -1;
    mem_i64 m = 0;

    if (!act_unit_grow(act_nunit + 1u))
        return 0;
    /* 残差最大的那一维先解决；方向一套共用，一维一维来。 */
    for (i = 0; i < act_nout; i++)
        if (act_ul_e[i] > be) {
            be = act_ul_e[i];
            bi = i;
        }
    for (j = 0; j < act_nin; j++) {
        mem_i64 c = act_ul_corr[(size_t)bi * act_nin + j];

        if (c < 0)
            c = -c;
        if (c > m)
            m = c;
    }
    if (m == 0)
        return 0; /* 残差和哪一维输入都不相关，这个方向长不出东西 */
    /*
     * 放到 1.0 满刻度：z 才会进 φ 的弯折段。放小了不起作用——z 落在
     * ±0.1 附近时 φ 几乎是直的，等于又加了一条线性维。
     */
    for (j = 0; j < act_nin; j++)
        UW(act_nunit,j) = (mem_fx)(act_ul_corr[(size_t)bi * act_nin + j] * 65536 / m);
    act_ub[act_nunit] = 0;
    act_h[act_nunit] = 0;
    act_ut[act_nunit] = 0;
    for (i = 0; i < act_nout; i++)
        EUA(i, act_nunit) = 0;
    act_nunit++;
    return 1;
}

mem_u32 act_width(void)
{
    return act_nout;
}

/*
 * 换输出维数：把每个专家的输出层换宽或换窄。已有的维原样搬过去，新维
 * 权重为零——加宽那一刻输出一位不变，和分裂、加基是同一条规矩。迹不搬，
 * 旧迹是按旧宽度算的账。
 * 共享基的系数 act_ua 现在还是全局一组，所有输出维共用；这一步先把
 * "宽度"放开，等宽度真的用起来，再给每个输出维分一套系数。
 */
int act_set_width(mem_u32 n)
{
    mem_fx *ne;
    mem_fx *nt;
    mem_fx *nb;
    mem_fx *na;
    mem_fx *nat;
    mem_u32 *nm;
    mem_u32 cap;
    mem_u32 old;
    mem_u32 e;
    mem_u32 i;
    mem_u32 j;
    mem_u32 k;

    if (n == 0u)
        return 0;
    if (!act_grow(act_cap ? act_cap : 8u))
        return 0;
    old = act_nout;
    if (n == old)
        return 1;
    cap = act_cap;
    ne = (mem_fx *)calloc((size_t)cap * n * act_nin, sizeof(mem_fx));
    nt = (mem_fx *)calloc((size_t)cap * n * act_nin, sizeof(mem_fx));
    nb = (mem_fx *)calloc((size_t)cap * n, sizeof(mem_fx));
    na = (mem_fx *)calloc((size_t)ACT_AUG * n, sizeof(mem_fx));
    nat = (mem_fx *)calloc((size_t)ACT_AUG * n, sizeof(mem_fx));
    nm = (mem_u32 *)calloc((size_t)n * act_nin, sizeof(mem_u32));
    if (!ne || !nt || !nb || !na || !nat || !nm) {
        if (ne)
            free(ne);
        if (nt)
            free(nt);
        if (nb)
            free(nb);
        if (na)
            free(na);
        if (nat)
            free(nat);
        if (nm)
            free(nm);
        return 0;
    }
    for (e = 0; e < cap; e++) {
        for (i = 0; i < n && i < old; i++) {
            nb[(size_t)e * n + i] = EXB(e,i);
            for (j = 0; j < act_nin; j++)
                ne[((size_t)e * n + i) * act_nin + j] = EXW(e,i,j);
        }
    }
    for (i = 0; i < n && i < old; i++) {
        for (j = 0; j < act_nin; j++)
            nm[(size_t)i * act_nin + j] = MET(i,j);
        for (k = 0; k < ACT_AUG; k++) {
            na[(size_t)k * n + i] = AWV(k,i);
            nat[(size_t)k * n + i] = ATV(k,i);
        }
    }
    free(act_exw);
    free(act_trace);
    free(act_exb);
    free(act_aw);
    free(act_at);
    free(act_m);
    act_exw = ne;
    act_trace = nt;
    act_exb = nb;
    act_aw = na;
    act_at = nat;
    act_m = nm;
    {
        mem_fx *ne2 = (mem_fx *)realloc(last_eps, (size_t)n * sizeof(mem_fx));

        if (ne2) {
            last_eps = ne2;
            for (i = 0; i < n; i++)
                last_eps[i] = 0;
        }
    }
    {
        mem_fx *ny = (mem_fx *)realloc(act_ybuf, (size_t)n * sizeof(mem_fx));

        if (ny) {
            act_ybuf = ny;
            for (i = 0; i < n; i++)
                act_ybuf[i] = 0;
        }
    }
    {
        mem_fx *nu = (mem_fx *)calloc((size_t)n * (act_ucap ? act_ucap : ACT_UNIT_SEED),
                                      sizeof(mem_fx));

        if (!nu) {
            act_nout = n;
            return 0;
        }
        if (act_eua)
            for (i = 0; i < n && i < old; i++)
                for (k = 0; k < act_ucap; k++)
                    nu[(size_t)i * act_ucap + k] =
                        act_eua[(size_t)i * act_ucap + k];
        free(act_eua);
        act_eua = nu;
    }
    {
        /* 残差统计也是按输出维摊的，维数一变就得跟着重建。 */
        mem_i64 *nc = (mem_i64 *)calloc((size_t)n * act_nin, sizeof(mem_i64));
        mem_i64 *nb2 = (mem_i64 *)calloc((size_t)n, sizeof(mem_i64));

        if (!nc || !nb2) {
            free(nc);
            free(nb2);
            act_nout = n;
            return 0;
        }
        if (act_ul_corr && act_ul_e)
            for (i = 0; i < n && i < old; i++) {
                nb2[i] = act_ul_e[i];
                for (j = 0; j < act_nin; j++)
                    nc[(size_t)i * act_nin + j] = act_ul_corr[(size_t)i * act_nin + j];
            }
        {
            mem_i64 *nb3 = (mem_i64 *)calloc((size_t)n * act_nin, sizeof(mem_i64));

            if (!nb3) {
                free(nc); free(nb2);
                act_nout = n;
                return 0;
            }
            if (act_bsum)
                for (i = 0; i < n && i < old; i++)
                    for (j = 0; j < act_nin; j++)
                        nb3[(size_t)i * act_nin + j] = act_bsum[(size_t)i * act_nin + j];
            free(act_bsum);
            act_bsum = nb3;
        }
        free(act_ul_corr);
        free(act_ul_e);
        act_ul_corr = nc;
        act_ul_e = nb2;
    }
    act_nout = n;
    return 1;
}

/*
 * 换输入维数：所有带输入 stride 的表整块重建，旧维原样搬过去，新维为零。
 * 跟换输出宽度同一条规矩——加维那一下旧维输出不变，多出来的几维自己学。
 * 迹和窗口统计不搬：那是按旧 stride 记的账，搬过去是错位。
 */
mem_u32 act_nin_of(void)
{
    return act_nin;
}

int act_set_in(mem_u32 n)
{
    mem_u32 old = act_nin;
    mem_u32 cap;
    mem_u32 ucap;
    mem_u32 e;
    mem_u32 i;
    mem_u32 j;
    mem_u32 k;
    mem_fx *ne;
    mem_fx *nt;
    mem_fx *ng;
    mem_fx *npr;
    mem_fx *nw;
    mem_fx *nl;
    mem_fx *nv;
    mem_fx *np;
    mem_u32 *nm;
    mem_i64 *nc;
    mem_i64 *nb2;
    mem_i64 *nb3;

    if (n == 0u)
        return 0;
    if (n == act_nin)
        return 1;
    if (!act_grow(act_cap ? act_cap : 8u))
        return 0;
    if (!act_unit_grow(act_ucap ? act_ucap : ACT_UNIT_SEED))
        return 0;
    cap = act_cap;
    ucap = act_ucap;
    ne = (mem_fx *)calloc((size_t)cap * act_nout * n, sizeof(mem_fx));
    nt = (mem_fx *)calloc((size_t)cap * act_nout * n, sizeof(mem_fx));
    ng = (mem_fx *)calloc((size_t)cap * n, sizeof(mem_fx));
    npr = (mem_fx *)calloc((size_t)cap * n, sizeof(mem_fx));
    nw = (mem_fx *)calloc((size_t)ucap * n, sizeof(mem_fx));
    nl = (mem_fx *)calloc(n, sizeof(mem_fx));
    nv = (mem_fx *)calloc(n, sizeof(mem_fx));
    np = (mem_fx *)calloc(n, sizeof(mem_fx));
    nm = (mem_u32 *)calloc((size_t)act_nout * n, sizeof(mem_u32));
    nc = (mem_i64 *)calloc((size_t)act_nout * n, sizeof(mem_i64));
    nb2 = (mem_i64 *)calloc(act_nout ? act_nout : 1u, sizeof(mem_i64));
    nb3 = (mem_i64 *)calloc((size_t)act_nout * n, sizeof(mem_i64));
    if (!ne || !nt || !ng || !npr || !nw || !nl || !nv || !np || !nm || !nc ||
        !nb2 || !nb3) {
        free(ne);
        free(nt);
        free(ng);
        free(npr);
        free(nw);
        free(nl);
        free(nv);
        free(np);
        free(nm);
        free(nc);
        free(nb2);
        free(nb3);
        return 0;
    }
    for (e = 0; e < cap; e++) {
        for (i = 0; i < act_nout; i++)
            for (j = 0; j < old; j++)
                ne[((size_t)e * act_nout + i) * n + j] = EXW(e,i,j);
        for (j = 0; j < old; j++) {
            ng[(size_t)e * n + j] = GW(e,j);
            npr[(size_t)e * n + j] = PROTO(e,j);
        }
    }
    for (i = 0; i < act_nout; i++)
        for (j = 0; j < old; j++)
            nm[(size_t)i * n + j] = MET(i,j);
    for (k = 0; k < ucap; k++) {
        mem_u32 u = k * 7919u + 3u;

        for (j = 0; j < n; j++) {
            if (j < old)
                nw[(size_t)k * n + j] = act_uw[(size_t)k * old + j];
            else {
                u = mem_lcg_b(u);
                nw[(size_t)k * n + j] =
                    (mem_fx)((mem_i32)((u >> 16) & 0x7fffu) % 16385 - 8192);
            }
        }
    }
    for (j = 0; j < old; j++) {
        nl[j] = last_feat[j];
        nv[j] = act_vw[j];
        np[j] = act_pend_feat[j];
    }
    for (i = 0; i < act_nout; i++)
        nb2[i] = act_ul_e[i];
    free(act_exw);
    free(act_trace);
    free(act_gw);
    free(act_proto);
    free(act_uw);
    free(last_feat);
    free(act_vw);
    free(act_pend_feat);
    free(act_m);
    free(act_ul_corr);
    free(act_ul_e);
    free(act_bsum);
    act_exw = ne;
    act_trace = nt;
    act_gw = ng;
    act_proto = npr;
    act_uw = nw;
    last_feat = nl;
    act_vw = nv;
    act_pend_feat = np;
    act_m = nm;
    act_ul_corr = nc;
    act_ul_e = nb2;
    act_bsum = nb3;
    act_nin = n;
    return 1;
}
void act_init(void)
{    unsigned int i;
    unsigned int j;
    unsigned int k;

    /*
     * 形状只有一个来源：容器那张表。没人指定过宽度就取表值，出生即表形状——
     * 不留"先按旧宽分配、再扩宽"那条路，那条路会留下为旧形状写的位。
     */
    if (act_nin == (mem_u32)ACT_IN && ae_shape_h[AE_SR_DIM] != 0u &&
        ae_shape_h[AE_SR_DIM] != (mem_u32)ACT_IN)
        act_nin = ae_shape_h[AE_SR_DIM];
    if (!act_grow(8u))
        return;
    for (k = 0; k < act_cap; k++) {
        for (i = 0; i < act_nout; i++) {
            EXB(k,i) = 0;
            for (j = 0; j < act_nin; j++) {
                TRC(k,i,j) = 0;
                EXW(k,i,j) = 0;
                MET(i,j) = 0;
            }
        }
        for (j = 0; j < act_nin; j++)
            GW(k,j) = 0;
        for (j = 0; j < act_nin; j++)
            PROTO(k,j) = 0;
        act_rcnt[k] = 0;
        act_ok[k] = 0;
        act_fail[k] = 0;
        act_gb[k] = 0;
        act_q[k] = 0;
        act_touch[k] = 0;
        act_bad[k] = 0;
        act_hit[k] = 0;
        act_birth[k] = 0;
    }
    /* 0 号是生来就有的那个，其余专家都是后来分裂出来的。 */
    for (i = 0; i < act_nout; i++)
        for (j = 0; j < act_nin; j++)
            /*
             * 那张粗解表是 17 形状下写的，每一格都对着"这一维是什么"。
             * 形状不是 17 的时候没有位可对，只能零起——不是不要粗解，
             * 是这份粗解搬不过去。
             */
            EXW(0,i,j) = (act_nin == (mem_u32)ACT_IN && j < ACT_IN) ? act_w0[i][j] : 0;
    act_wtick = 0;
    act_hold = 0;
    act_win = 0;
    act_cur = 0;
    act_route_init = 0;
    act_last_split = 0;
    /*
     * 基函数：w 是固定的伪随机，同一台机器每次开机都一样，落盘只要存 a。
     * ±0.125 这个幅度是按特征尺度挑的——十五路各 ±1 左右，乘起来 z 落在
     * ±1 附近，正好是 φ 半饱和那一段，弯折最有效。
     */
    if (!act_unit_grow(ACT_UNIT_SEED))
        return;
    for (k = 0; k < act_ucap; k++) {
        mem_u32 u = k * 7919u + 3u;

        act_ub[k] = 0;
        for (i = 0; i < act_nout; i++)
            EUA(i,k) = 0;
        act_h[k] = 0;
        act_ut[k] = 0;
        for (j = 0; j < act_nin; j++) {
            u = mem_lcg_b(u);
            UW(k,j) = (mem_fx)((mem_i32)((u >> 16) & 0x7fffu) % 16385 - 8192);
        }
    }
    act_nunit = 0u;
    act_ul_err = 0;
    act_ul_best = 0;
    act_ul_n = 0;
    act_ul_stall = 0;
    act_utrial = ACT_UTRIAL_NONE;
    act_ut_win = 0;
    act_ut_base = 0;
    act_bn = 0;
    for (i = 0; i < act_nout; i++) {
        for (j = 0; j < act_nin; j++)
            act_bsum[(size_t)i * act_nin + j] = 0;
        act_ul_e[i] = 0;
        for (j = 0; j < act_nin; j++)
            act_ul_corr[(size_t)i * act_nin + j] = 0;
    }
    for (k = 0; k < ACT_AUG; k++) {
        act_af[k] = 0;
        for (i = 0; i < act_nout; i++) {
            AWV(k,i) = 0;
            ATV(k,i) = 0;
        }
    }
    act_naug = 0u;
    for (i = 0; i < act_nout; i++)
        for (j = 0; j < act_nin; j++)
            MET(i,j) = 0;
    act_nexp = 1u;
    for (j = 0; j < act_nin; j++) {
        act_vw[j] = 0;
        last_feat[j] = 0;
        act_pend_feat[j] = 0;
    }
    act_vb = 0;
    last_v = 0;
    act_ready = 0;
    act_count = 0;
    /* seed 不在这里重置：命令行可能在 init 前后设，重置会把它吃掉。 */
}

static mem_i64 act_score(mem_u32 e, const mem_fx *feat)
{
    mem_i64 s = act_gb[e];
    unsigned int j;

    for (j = 0; j < act_nin; j++)
        s += (mem_i64)GW(e,j) * (mem_i64)feat[j] / 65536;
    return s;
}

static void act_select(const mem_fx *feat)
{
    mem_u32 e;
    mem_u32 best = 0;
    mem_i64 bs = 0;

    if (act_nexp <= 1u) {
        act_cur = 0;
        act_win = 0;
        return;
    }
    if (act_route) {
        mem_u32 j2;
        mem_i64 bd = 0;

        for (e = 0; e < act_nexp; e++) {
            mem_i64 d = 0;

            for (j2 = 0; j2 < act_nin; j2++) {
                mem_i64 df = (mem_i64)feat[j2] - (mem_i64)PROTO(e,j2);

                d += df * df;
            }
            if (e == 0u || d < bd) {
                bd = d;
                best = e;
            }
        }
        (void)bs;
    } else {
        bs = act_score(0, feat);
        for (e = 1; e < act_nexp; e++) {
            mem_i64 s = act_score(e, feat);

            if (s > bs) {
                bs = s;
                best = e;
            }
        }
    }
    if (best == act_cur) {
        act_hold = 0;
        act_win = best;
        return;
    }
    if (best == act_win)
        act_hold++;
    else {
        act_win = best;
        act_hold = 1;
    }
    if (act_hold >= ACT_GATE_HOLD) {
        act_cur = best;
        act_hold = 0;
    }
}

/*
 * 长出新专家。规矩跟 memoria 的生长一样：新的那套先原样复制旧的，所以
 * 分裂那一拍输出一位都不变——能力是"保住了原来会的，再多一个位置去学"，
 * 不是把已经会的掀翻重来。
 */
static void act_split_from(mem_u32 src)
{
    mem_u32 e = act_nexp;
    unsigned int i;
    unsigned int j;

    if (!act_grow(e + 1u))
        return;
    for (i = 0; i < act_nout; i++) {
        EXB(e,i) = EXB(src,i);
        for (j = 0; j < act_nin; j++) {
            EXW(e,i,j) = EXW(src,i,j);
            TRC(e,i,j) = 0;
        }
    }
    for (j = 0; j < act_nin; j++)
        GW(e,j) = GW(src,j);
    /*
     * 原型也要分家：复制父代的那份，再沿"目标偏哪边""左右谁更空"推开。
     * 推的不是权重是位置，所以分出来的新专家立刻在特征空间里占住一片，
     * 样本才会真的流过去——这正是老门控卡住的地方。
     */
    for (j = 0; j < act_nin; j++)
        PROTO(e,j) = PROTO(src,j);
    /*
     * 往不同方向推，别都推同一边：强制预分裂时三兄弟都从 0 号复制，推
     * 的方向一样就等于三个重影，按距离选永远只选第一个，后面两个饿死。
     */
    switch (e % 4u) {
    case 1u:
        PROTO(e,3) -= 13107;
        break;
    case 2u:
        PROTO(e,5) += 13107;
        break;
    case 3u:
        PROTO(e,4) -= 13107;
        break;
    default:
        PROTO(e,1) += 13107;
        break;
    }
    act_rcnt[e] = 0;
    act_gb[e] = act_gb[src] + ACT_SPLIT_KNOCK;
    /*
     * 两套权重一字不差就永远分不出谁管哪片：门控打分相同，先选中的那个
     * 一直占着，新的那个永远拿不到梯度。给方向感和左右净空这几路各推
     * 一点，让它在某些局面上先占优，剩下的交给奖励。
     */
    GW(e,1) += 1311;
    GW(e,3) -= 1311;
    GW(e,5) += 1311;
    act_q[e] = 0;
    act_touch[e] = 0;
    act_bad[e] = 0;
    act_ok[e] = 0;
    act_fail[e] = 0;
    act_hit[e] = 0;
    act_birth[e] = act_count;
    act_bad[src] = 0;
    act_nexp = e + 1u;
    act_cur = e;
    act_hold = 0;
    act_win = e;
    act_last_split = (mem_i64)act_count;
}

/*
 * 把一个专家真正从表里拿掉：和最后一个换位，活着的数目减一。这是修剪，
 * 不是"重置成别人的副本"——上次那样做过，被回收的专家会把还在学的东西
 * 一起打回去，一万拍到点从 27.6 掉到 25.1。空出来的位置留给下一次分裂。
 */
static void act_drop(mem_u32 e)
{
    mem_u32 last;
    mem_u32 i;
    mem_u32 j;
    mem_fx t;

    if (e >= act_nexp || act_nexp <= 1u)
        return;
    last = act_nexp - 1u;
    if (e != last) {
        for (i = 0; i < act_nout; i++) {
            for (j = 0; j < act_nin; j++) {
                t = EXW(e,i,j);
                EXW(e,i,j) = EXW(last,i,j);
                EXW(last,i,j) = t;
                t = TRC(e,i,j);
                TRC(e,i,j) = TRC(last,i,j);
                TRC(last,i,j) = t;
            }
            t = EXB(e,i);
            EXB(e,i) = EXB(last,i);
            EXB(last,i) = t;
        }
        for (j = 0; j < act_nin; j++) {
            t = GW(e,j);
            GW(e,j) = GW(last,j);
            GW(last,j) = t;
            t = PROTO(e,j);
            PROTO(e,j) = PROTO(last,j);
            PROTO(last,j) = t;
        }
        t = act_gb[e]; act_gb[e] = act_gb[last]; act_gb[last] = t;
        t = act_q[e]; act_q[e] = act_q[last]; act_q[last] = t;
        {
            mem_u32 u;

            u = act_touch[e]; act_touch[e] = act_touch[last]; act_touch[last] = u;
            u = act_bad[e]; act_bad[e] = act_bad[last]; act_bad[last] = u;
            u = act_ok[e]; act_ok[e] = act_ok[last]; act_ok[last] = u;
            u = act_fail[e]; act_fail[e] = act_fail[last]; act_fail[last] = u;
            u = act_rcnt[e]; act_rcnt[e] = act_rcnt[last]; act_rcnt[last] = u;
            u = act_hit[e]; act_hit[e] = act_hit[last]; act_hit[last] = u;
            u = act_birth[e]; act_birth[e] = act_birth[last]; act_birth[last] = u;
        }
    }
    act_nexp = last;
}

/* 结算一拍。定义在 act_credit 后面，act_step 先要它，得先声明。 */
static void act_settle(mem_i64 r, mem_fx v, mem_fx vnext, mem_u32 use_td);

/*
 * 修剪：四千拍里一次都没接过手的那个，是真的白占位置——把它从表里拿掉，
 * 位置留给下一次分裂。这是生长的一个环节，不是给数量设帽子：有本事的
 * 就留着长，没本事的自己下去。
 *
 * 规则只有这一份：动作头内部的定时器到点走它，统一容量口也从外面走它。
 * 两个触发口、同一段代码，不是一个功能的两种实现。
 */
static void act_prune(void)
{
    mem_u32 e3;
    mem_u32 lo2 = act_nexp;
    mem_u32 lh = 0xffffffffu;

    for (e3 = 1u; e3 < act_nexp; e3++) {
        /* 试用期：出生不足八千拍的先不判，让它在自己那摊局面上试。 */
        if (act_count - act_birth[e3] < 8192u)
            continue;
        if (e3 != act_cur && act_hit[e3] < lh) {
            lh = act_hit[e3];
            lo2 = e3;
        }
    }
    if (lo2 < act_nexp && lh * 100u < 4096u * 1u && act_q[lo2] < 0)
        act_drop(lo2);
    act_wtick = 0;
    for (e3 = 0; e3 < act_nexp; e3++)
        act_hit[e3] = 0;
}

void act_recycle_now(void)
{
    if (act_recycle)
        act_prune();
}

void act_step(const mem_fx *feat, struct act_out *out)
{
    unsigned int i;
    unsigned int j;
    unsigned int k;
    mem_fx *y = act_ybuf;
    mem_i64 vnew;
    /*
     * 先把上一个状态结掉：现在才知道 V(s')，也才知道那段路是不是撞死了。
     * 必须排在 act_select 前面——上一拍的专家号、迹、特征都还指着它。
     */
    /*
     * 价值头是同一个点积器官，交给 mem_linear，shift 传 Q16.16。
     * 从前这里是逐项 /65536，移位与除法在负数上差 1 个单位，十七维最多
     * 差 1.7e-4，V 值域 ±4，可忽略；换来的是内核里不再有软件除法。
     */
    {
        mem_fx vf;

        mem_linear(&vf, act_vw, &act_vb, feat, 1u, act_nin, MEM_FX_BITS);
        vnew = (mem_i64)vf;
    }
    if (vnew > ACT_VCAP)
        vnew = ACT_VCAP;
    else if (vnew < -ACT_VCAP)
        vnew = -ACT_VCAP;
    if (act_td) {
        /* 上一拍攒下的奖励，现在配着这一拍的 V(s') 一起结。 */
        act_settle(act_pend_r, act_pend_v, act_term ? 0 : (mem_fx)vnew, 1u);
        act_pend = 0;
        act_pend_r = 0;
    }
    act_term = 0;

    /*
     * 一个专家的时候不走门控，直接用它——这一步必须和改造前逐位一致，
     * 否则接生长之前就已经把已经调好的策略改了。
     */
    /*
     * 第一个样本进来，把每个专家的原型都贴上去，只保留分裂时的相互偏移。
     * 原型从零起步的话，离数据近的那个一开局就赢，赢一次就更近，另一个
     * 永远拿不到样本——跑到最后就是"一个专家加三个摆设"。
     */
    if (act_route && !act_route_init) {
        mem_u32 e0;

        for (e0 = 0; e0 < act_nexp; e0++) {
            for (j = 0; j < act_nin; j++)
                PROTO(e0,j) += feat[j];
        }
        act_route_init = 1;
    }
    act_select(feat);
    /*
     * 局面原型跟着走一步：认领了这一拍的专家，把自己的原型朝这个特征
     * 挪八分之一。这是竞争学习的滑动平均，不动动作头，也不碰门控。
     */
    if (act_route) {
        for (j = 0; j < act_nin; j++) {
            mem_i64 d = (mem_i64)feat[j] - (mem_i64)PROTO(act_cur,j);

            PROTO(act_cur,j) += (mem_fx)(d / 8);
        }
        if (act_rcnt[act_cur] != 0xffffffffu)
            act_rcnt[act_cur]++;
        if (act_hit[act_cur] != 0xffffffffu)
            act_hit[act_cur]++;
        /*
         * 饿死的专家：推到当前局面上重新竞争。开局那一下推开的方向要是
         * 正好没撞上数据，它一辈子拿不到样本，等于白占一个位置。
         */
        act_rtick++;
        if (act_rtick >= 512u) {
            mem_u32 e2;
            mem_u32 lo = act_nexp;

            for (e2 = 0; e2 < act_nexp; e2++) {
                if (act_rcnt[e2] == 0u) {
                    lo = e2;
                    break;
                }
            }
            if (lo < act_nexp) {
                for (j = 0; j < act_nin; j++)
                    PROTO(lo,j) = feat[j];
                act_rcnt[lo] = 1;
            }
        }
        /*
         * 修剪：规则在 act_prune 里，这里只管"到点了没有"。
         */
        act_wtick++;
        if (act_recycle && act_wtick >= 4096u)
            act_prune();
    }
    /*
     * 四对耦合：左边挤不挤 × 目标偏哪边、右边挤不挤 × 目标偏哪边、
     * 正前净空 × 目标偏左偏右、贴着树贴了多久 × 目标偏哪边。都在 ±1
     * 量级，乘出来还是一个数，不加尺度。
     */
    act_af[0] = (mem_fx)((mem_i64)feat[3] * (mem_i64)feat[1] / 65536);
    act_af[1] = (mem_fx)((mem_i64)feat[5] * (mem_i64)feat[1] / 65536);
    act_af[2] = (mem_fx)((mem_i64)feat[4] * (mem_i64)feat[0] / 65536);
    act_af[3] = (mem_fx)((mem_i64)feat[14] * (mem_i64)feat[1] / 65536);
    for (k = 0; k < act_nunit; k++) {
        mem_i64 z = act_ub[k];
        mem_i64 az;

        for (j = 0; j < act_nin; j++)
            z += (mem_i64)UW(k,j) * (mem_i64)feat[j] / 65536;
        if (z > ACT_ZCAP)
            z = ACT_ZCAP;
        else if (z < -ACT_ZCAP)
            z = -ACT_ZCAP;
        az = z < 0 ? -z : z;
        /* 软饱和 z/(1+|z|)：不到 ±1，导数也处处不为零。 */
        act_h[k] = (mem_fx)(z * 65536 / (65536 + az));
    }
    for (i = 0; i < act_nout; i++) {
        mem_i64 s = EXB(act_cur,i);

        for (j = 0; j < act_nin; j++)
            s += (mem_i64)EXW(act_cur,i,j) * (mem_i64)feat[j] / 65536;
        for (k = 0; k < act_nunit; k++)
            s += (mem_i64)EUA(i,k) * (mem_i64)act_h[k] / 65536;
        for (k = 0; k < act_naug; k++)
            s += (mem_i64)AWV(k,i) * (mem_i64)act_af[k] / 65536;
        if (act_cls) {
            /* 分类时 y 是分数，只防溢出，不压到 ±1：压了所有类都一样大，argmax 就没了。 */
            if (s > 1073741824LL)
                s = 1073741824LL;
            else if (s < -1073741824LL)
                s = -1073741824LL;
            last_eps[i] = 0;
            y[i] = (mem_fx)s;
            continue;
        }
        last_eps[i] = (act_tgt_n == act_nout) ? 0 : act_noise();
        y[i] = act_clamp1(s + (mem_i64)last_eps[i]);
    }
    last_v = (mem_fx)vnew;
    for (j = 0; j < act_nin; j++) {
        last_feat[j] = feat[j];
        act_pend_feat[j] = feat[j];
    }
    act_pend_v = (mem_fx)vnew;
    act_pend_r = 0;
    act_pend = 1;
    act_ready = 1;

    out->throttle = act_nout > 0u ? y[0] : 0;
    out->steer = act_nout > 1u ? y[1] : 0;
    /*
     * 分类更新：只看谁是第一名。猜错了就把正确类往这一拍的特征方向推一把，
     * 同时把猜错的那类往回推同样多——结构化感知机。更新量和回归那边同尺度，
     * 每步也照样裁到 ±500，不让一次误判把权重推飞。
     */
    if (act_cls && act_cls_has && act_cls_label < act_nout) {
        mem_u32 best = 0u;
        mem_i64 lr;

        for (i = 1; i < act_nout; i++)
            if (y[i] > y[best])
                best = i;
        if (best != act_cls_label) {
            /*
             * 分类的步子要比回归大：回归一次改 256 个数、误差是连续值；
             * 分类一次只推两个类，每个类还得在 256 维模板上立起来，
             * 同一个步长在 256 类里分不开。
             */
            lr = (mem_i64)ACT_TLR * 16 * ACT_LR_HORIZON /
                 (ACT_LR_HORIZON + (mem_i64)act_count);
            if (lr < (mem_i64)(ACT_TLR * 16 / 32))
                lr = ACT_TLR * 16 / 32;
            for (j = 0; j < act_nin; j++) {
                mem_i64 dw = (mem_i64)65536 * (mem_i64)feat[j] * lr / 4294967296LL;
                mem_i64 v;

                if (dw > 500)
                    dw = 500;
                else if (dw < -500)
                    dw = -500;
                if (dw == 0)
                    continue;
                v = (mem_i64)EXW(act_cur, act_cls_label, j) + dw;
                if (v > ACT_CAP)
                    v = ACT_CAP;
                else if (v < -ACT_CAP)
                    v = -ACT_CAP;
                EXW(act_cur, act_cls_label, j) = (mem_fx)v;
                v = (mem_i64)EXW(act_cur, best, j) - dw;
                if (v > ACT_CAP)
                    v = ACT_CAP;
                else if (v < -ACT_CAP)
                    v = -ACT_CAP;
                EXW(act_cur, best, j) = (mem_fx)v;
            }
            act_count++;
        }
    }
    /*
     * 有目标就照着目标改。这一段和上面的奖励路径互不相干：没有目标时
     * 目标数长为零，一步都不进。
     */
    if (act_tgt_n == act_nout) {
        for (i = 0; i < act_nout; i++) {
            mem_i64 err = (mem_i64)act_tgt[i] - (mem_i64)y[i];

            if (err > ACT_TCAP)
                err = ACT_TCAP;
            else if (err < -ACT_TCAP)
                err = -ACT_TCAP;
            if (err != 0) {
                mem_i64 ae = err < 0 ? -err : err;

                act_ul_err += ae;
                act_ul_e[i] += ae;
                for (j = 0; j < act_nin; j++) {
                    mem_i64 c = act_ul_corr[(size_t)i * act_nin + j] +
                                err * (mem_i64)feat[j] / 65536;

                    if (c > 1073741824LL)
                        c = 1073741824LL;
                    else if (c < -1073741824LL)
                        c = -1073741824LL;
                    act_ul_corr[(size_t)i * act_nin + j] = c;
                }
            }
            if (err == 0)
                continue;
            /* 已经顶在范围边上还往同一边推，就是追一个够不着的数，不学。 */
            if ((y[i] >= 65536 && err > 0) || (y[i] <= -65536 && err < 0))
                continue;
            if (act_utrial == ACT_UTRIAL_NONE) {
            if (act_batch <= 1u) {
            for (j = 0; j < act_nin; j++) {
                mem_i64 dw;

                /* 先乘后除：小误差单独除两次 65536 会直接截成 0。 */
                dw = err * (mem_i64)feat[j] * ACT_TLR / 4294967296LL;
                if (dw == 0)
                    continue;
                {
                    mem_i64 v = (mem_i64)EXW(act_cur,i,j) + dw;

                    if (v > ACT_CAP)
                        v = ACT_CAP;
                    else if (v < -ACT_CAP)
                        v = -ACT_CAP;
                    EXW(act_cur,i,j) = (mem_fx)v;
                }
            }
            } else {
                for (j = 0; j < act_nin; j++)
                    act_bsum[(size_t)i * act_nin + j] += err * (mem_i64)feat[j];
            }
            }
            /*
             * 基的系数也照着误差学。这一层是弯的：同一个 φ_k，第一维可以
             * 用它往上、第二维用它往下，不然所有维只能朝同一个方向弯。
             */
            {
            mem_u32 k0 = act_utrial == ACT_UTRIAL_NONE ? 0u : act_utrial;
            mem_u32 k1 = act_utrial == ACT_UTRIAL_NONE ? act_nunit : act_utrial + 1u;

            for (k = k0; k < k1; k++) {
                mem_i64 da;

                da = err * (mem_i64)act_h[k] * ACT_TLA / 4294967296LL;
                if (da == 0)
                    continue;
                {
                    mem_i64 v = (mem_i64)EUA(i,k) + da;

                    if (v > ACT_UCAP)
                        v = ACT_UCAP;
                    else if (v < -ACT_UCAP)
                        v = -ACT_UCAP;
                    EUA(i,k) = (mem_fx)v;
                }
            }
            }
        }
        /*
         * 一批攒够就按批平均推一次。单样本推一次，噪声大过信号；平均之后
         * 步长还是同一个，方向清楚了。
         */
        if (act_batch > 1u && act_utrial == ACT_UTRIAL_NONE) {
            act_bn++;
            if (act_bn >= act_batch) {
                for (i = 0; i < act_nout; i++)
                    for (j = 0; j < act_nin; j++) {
                        mem_i64 g = act_bsum[(size_t)i * act_nin + j] / (mem_i64)act_bn;
                        mem_i64 dw;

                        act_bsum[(size_t)i * act_nin + j] = 0;
                        dw = g * ACT_TLR / 4294967296LL;
                        if (dw == 0)
                            continue;
                        {
                            mem_i64 v = (mem_i64)EXW(act_cur,i,j) + dw;

                            if (v > ACT_CAP)
                                v = ACT_CAP;
                            else if (v < -ACT_CAP)
                                v = -ACT_CAP;
                            EXW(act_cur,i,j) = (mem_fx)v;
                        }
                    }
                act_bn = 0;
            }
        }
        act_ul_n++;
        if (act_ul_n >= ACT_UL_WIN) {
            mem_i64 mean = act_ul_err / (mem_i64)act_ul_n;

            if (act_utrial != ACT_UTRIAL_NONE) {
                /*
                 * 试用：只比"比长它之前低没低"。低了就转正，旧账重新开动；
                 * 三个窗口都压不下去就删掉——删的是最后一个，前面的系数
                 * 一直是冻结的，删完输出和试用前一模一样。
                 */
                act_ut_win++;
                if (act_ut_base > 0 && mean * 100 < act_ut_base * 97) {
                    act_utrial = ACT_UTRIAL_NONE;
                    act_ul_best = mean;
                } else if (act_ut_win >= 3u) {
                    if (act_nunit > 0u) {
                        act_nunit--;
                        for (i = 0; i < act_nout; i++)
                            EUA(i, act_nunit) = 0;
                    }
                    act_utrial = ACT_UTRIAL_NONE;
                    act_ul_best = 0;
                }
            } else if (act_ugrow) {
                if (act_ul_best == 0 || mean < act_ul_best) {
                    act_ul_best = mean;
                    act_ul_stall = 0;
                } else
                    act_ul_stall++;
                if (act_ul_stall >= 2u && act_unit_birth()) {
                    act_utrial = act_nunit - 1u;
                    act_ut_base = mean;
                    act_ut_win = 0;
                    act_ul_stall = 0;
                }
            }
            act_ul_err = 0;
            act_ul_n = 0;
            for (i = 0; i < act_nout; i++) {
                act_ul_e[i] = 0;
                for (j = 0; j < act_nin; j++)
                    act_ul_corr[(size_t)i * act_nin + j] = 0;
            }
        }
    }
}

void act_set_target(const mem_fx *tgt, mem_u32 n)
{
    mem_u32 i;

    if (!tgt || n == 0u || n != act_nout) {
        act_tgt_n = 0;
        return;
    }
    if (!act_tgt) {
        act_tgt = (mem_fx *)malloc((size_t)n * sizeof(mem_fx));
        if (!act_tgt) {
            act_tgt_n = 0;
            return;
        }
    }
    for (i = 0; i < n; i++)
        act_tgt[i] = tgt[i];
    act_tgt_n = n;
}

void act_clear_target(void)
{
    act_tgt_n = 0;
}

const mem_fx *act_out_vec(void)
{
    return act_ybuf;
}

void act_credit(mem_fx reward)
{
    unsigned int i;
    unsigned int j;
    unsigned int k;

    /*
     * 新动作产生了，就把这一拍的 ε⊗feat 叠进迹。同一拍记第二次账时
     * （act_step 之后的碰撞）沿用现有迹，不把同一个方向叠两遍。
     */
    if (act_ready) {
        for (i = 0; i < act_nout; i++) {
            for (j = 0; j < act_nin; j++) {
                mem_i64 t = (mem_i64)TRC(act_cur,i,j) * ACT_TRACE_DECAY / 65536;

                t += (mem_i64)last_eps[i] * (mem_i64)last_feat[j] / 65536;
                if (t > ACT_TRACE_CAP)
                    t = ACT_TRACE_CAP;
                else if (t < -ACT_TRACE_CAP)
                    t = -ACT_TRACE_CAP;
                TRC(act_cur,i,j) = (mem_fx)t;
            }
        }
        for (k = 0; k < act_naug; k++) {
            for (i = 0; i < act_nout; i++) {
                mem_i64 t = (mem_i64)ATV(k,i) * ACT_TRACE_DECAY / 65536;

                t += (mem_i64)last_eps[i] * (mem_i64)act_af[k] / 65536;
                if (t > ACT_TRACE_CAP)
                    t = ACT_TRACE_CAP;
                else if (t < -ACT_TRACE_CAP)
                    t = -ACT_TRACE_CAP;
                ATV(k,i) = (mem_fx)t;
            }
        }
        act_ready = 0;
    }
    /*
     * 开 TD 时只记账不结算：这一拍的奖励要等下一拍的 V(s') 出来才算得出
     * 它到底是"比预期好"还是"这条路走不通"。同一拍记两次账（进度 + 到点、
     * 进度 + 撞）并成一笔，不把同一个动作推两遍。
     */
    if (act_td) {
        act_pend_r += (mem_i64)reward;
        act_pend = 1;
        return;
    }
    /* 老账：当场和这个状态的价值比，rew 再小也立刻落地。 */
    act_settle((mem_i64)reward, last_v, 0, 0u);
}

/*
 * 这一趟到头了。下一拍从起点重来，但结算撞车那一拍时不能拿新起点的价值
 * 当 V(s')——终点后面没有路，剩下的价值是零。撞车的价格就落在这里。
 */
void act_episode_end(void)
{
    act_term = 1;
}

/*
 * 开关。默认关：老账一拍一结，和 1df653e 逐位一致。开起来才延迟结算、
 * 才认段末。跑分用 ACT_TD=1 拉开，对照同一套权重。
 */
void act_set_td(mem_u32 on)
{
    act_td = on != 0u;
    act_pend = 0;
    act_pend_r = 0;
    act_term = 0;
}

static void act_settle(mem_i64 r, mem_fx v, mem_fx vnext, mem_u32 use_td)
{
    unsigned int i;
    unsigned int j;
    unsigned int k;
    mem_fx adv;
    mem_i64 d;

    /*
     * 结算一拍。开 TD 时用"拿到的 + 下一拍还值多少 − 这个状态原本值多少"，
     * 撞死那拍的下一状态价值记 0，亏掉的是剩下整段路；关着时就是老账——
     * 拿到的减状态价值，一拍一拍当场对。差别只有这一行。
     */
    if (use_td)
        d = (mem_i64)r + (mem_i64)ACT_GAMMA * (mem_i64)vnext / 65536 - (mem_i64)v;
    else
        d = (mem_i64)r - (mem_i64)v;
    if (d > 16384)
        d = 16384;
    else if (d < -16384)
        d = -16384;
    adv = (mem_fx)d;

    /* critic：把 V(那一拍的状态) 拉向 TD 目标。误差是 d，梯度是那一拍的特征。 */
    {
        mem_i64 dv = (mem_i64)adv * ACT_VLR / 65536;

        for (j = 0; j < act_nin; j++) {
            mem_i64 dwv = (mem_i64)adv * (mem_i64)act_pend_feat[j] / 65536;

            dwv = dwv * ACT_VLR / 65536;
            if (dwv > 500)
                dwv = 500;
            else if (dwv < -500)
                dwv = -500;
            if (dwv == 0)
                continue;
            act_vw[j] += (mem_fx)dwv;
            if (act_vw[j] > ACT_VCAP)
                act_vw[j] = ACT_VCAP;
            else if (act_vw[j] < -ACT_VCAP)
                act_vw[j] = -ACT_VCAP;
        }
        if (dv > 500)
            dv = 500;
        else if (dv < -500)
            dv = -500;
        act_vb += (mem_fx)dv;
        if (act_vb > ACT_VCAP)
            act_vb = ACT_VCAP;
        else if (act_vb < -ACT_VCAP)
            act_vb = -ACT_VCAP;
    }

    /*
     * 门控也在学：这一拍把局面交给 act_cur，它拿到了 adv，就说明"这种
     * 局面该归它"；落选的专家被推反方向，但要付半价，免得一次负奖励
     * 就把另一个专家掐死。只有一个专家的时候不做，保持改造前的行为。
     */
    if (act_nexp > 1u && adv != 0) {
        mem_u32 e;

        for (j = 0; j < act_nin; j++) {
            mem_i64 dw = (mem_i64)adv * (mem_i64)last_feat[j] / 65536;

            dw = dw * ACT_GATE_LR / 65536;
            if (dw > 200)
                dw = 200;
            else if (dw < -200)
                dw = -200;
            if (dw == 0)
                continue;
            GW(act_cur,j) += (mem_fx)dw;
            if (GW(act_cur,j) > ACT_CAP)
                GW(act_cur,j) = ACT_CAP;
            else if (GW(act_cur,j) < -ACT_CAP)
                GW(act_cur,j) = -ACT_CAP;
            for (e = 0; e < act_nexp; e++) {
                mem_i64 nw;

                if (e == act_cur)
                    continue;
                nw = dw * ACT_GATE_NEG / 65536;
                GW(e,j) -= (mem_fx)nw;
                if (GW(e,j) > ACT_CAP)
                    GW(e,j) = ACT_CAP;
                else if (GW(e,j) < -ACT_CAP)
                    GW(e,j) = -ACT_CAP;
            }
        }
    }

    /*
     * 专家质量：只统计"被选中时的优势"。一个专家在自己那片局面上持续
     * 吃负优势，就说明这一片它一个线性头罩不住了——这时候长第二个才
     * 有意义。
     */
    {
        mem_fx q = act_q[act_cur];

        act_q[act_cur] = (mem_fx)(q + ((mem_i64)adv - (mem_i64)q) / 64);
        if (act_touch[act_cur] != 0xffffffffu)
            act_touch[act_cur]++;
        if (act_q[act_cur] < ACT_SPLIT_Q) {
            if (act_bad[act_cur] != 0xffffffffu)
                act_bad[act_cur]++;
        } else
            act_bad[act_cur] = 0;
        if (act_grow(act_nexp + 1u) && act_touch[act_cur] >= ACT_SPLIT_MIN &&
            act_bad[act_cur] >= act_split_hold &&
            act_count - act_last_split >= (mem_i64)act_split_cool)
            act_split_from(act_cur);
        /*
         * 绝对成败那条路：这位专家管过的趟里七成撞了，就是它罩不住这片。
         * 八趟才判，免得两三次倒霉就分家。
         */
        if (act_sfail && act_grow(act_nexp + 1u) &&
            act_count - act_last_split >= (mem_i64)act_split_cool) {
            mem_u32 tot = act_ok[act_cur] + act_fail[act_cur];

            if (tot >= 8u && act_fail[act_cur] * 100u >= tot * 70u)
                act_split_from(act_cur);
        }
    }

    if (adv == 0)
        return;

    for (i = 0; i < act_nout; i++) {
        for (j = 0; j < act_nin; j++) {
            mem_i64 lr = (mem_i64)ACT_LR * ACT_LR_HORIZON /
                         (ACT_LR_HORIZON + (mem_i64)act_count);
            mem_i64 tr = (mem_i64)TRC(act_cur,i,j);
            mem_i64 dw = (mem_i64)adv * tr / 65536;

            dw = dw * lr / 65536;
            if (act_meta) {
                mem_i64 lim = (mem_i64)(255u - MET(i,j));

                if (lim < ACT_META_FLOOR)
                    lim = ACT_META_FLOOR;
                dw = dw * lim / 255;
                /*
                 * 记账：只有真被推过、而且这一拍确实有事（|adv| 够大）的
                 * 参数才动 m。普通拍优势只有零点零几，让它们来改成熟度
                 * 等于噪声在给权重定终身。
                 */
                if (tr > ACT_META_TRACE || tr < -ACT_META_TRACE) {
                    if (adv > ACT_META_EVENT) {
                        if (MET(i,j) < ACT_META_CAP - ACT_META_UP)
                            MET(i,j) += ACT_META_UP;
                        else
                            MET(i,j) = ACT_META_CAP;
                    } else if (adv < -ACT_META_EVENT) {
                        if (MET(i,j) > ACT_META_DOWN)
                            MET(i,j) -= ACT_META_DOWN;
                        else
                            MET(i,j) = 0u;
                    }
                }
            }
            /*
             * 单步梯度裁剪。碰撞那一拍 rewards 是 ±16384，乘上攒了十拍的迹，
             * 一步就能把权重推到边界；权重一锁在 ACT_CAP，策略就再也回不来。
             * 限住单步，让它一步一步挪，而不是一巴掌打飞。
             */
            if (dw > 500)
                dw = 500;
            else if (dw < -500)
                dw = -500;
            if (dw == 0)
                continue;
            EXW(act_cur,i,j) += (mem_fx)dw;
            if (EXW(act_cur,i,j) > ACT_CAP)
                EXW(act_cur,i,j) = ACT_CAP;
            else if (EXW(act_cur,i,j) < -ACT_CAP)
                EXW(act_cur,i,j) = -ACT_CAP;
        }
    }
    /*
     * 耦合项的权重，和主权重同一套 lr 与迹，只是自变量换成乘积。
     */
    for (k = 0; k < act_naug; k++) {
        /* 只给转向。耦合项一旦能碰油门，它第一件事就是把车开慢——
           撞树的惩罚比进度奖励重得多，新自由度总是先用来躲罚。 */
        for (i = 1; i < act_nout; i++) {
            /* 新参数不跟着主权重一起衰减：它是这几百拍才长出来的，
               主权重那个计数早跑完了，拿同一个 lr 等于让它没时间学。 */
            mem_i64 lr = ACT_LR;
            mem_i64 dw = (mem_i64)adv * (mem_i64)ATV(k,i) / 65536;

            dw = dw * lr / 65536;
            if (dw > 500)
                dw = 500;
            else if (dw < -500)
                dw = -500;
            if (dw == 0)
                continue;
            AWV(k,i) += (mem_fx)dw;
            if (AWV(k,i) > ACT_CAP)
                AWV(k,i) = ACT_CAP;
            else if (AWV(k,i) < -ACT_CAP)
                AWV(k,i) = -ACT_CAP;
        }
    }

    /*
     * 学每个基的系数。advantage 每拍只有零点零几，单拍乘上去基本被整数
     * 除法抹平；给它一条自己的迹，方向一致的微小优势才能攒成一个可见
     * 的步子。w 仍然不动。
     */
    for (k = 0; k < act_nunit; k++) {
        mem_i64 ut = (mem_i64)act_ut[k] * ACT_TRACE_DECAY / 65536;
        mem_i64 da;

        ut += (mem_i64)adv * (mem_i64)act_h[k] / 65536;
        if (ut > ACT_TRACE_CAP)
            ut = ACT_TRACE_CAP;
        else if (ut < -ACT_TRACE_CAP)
            ut = -ACT_TRACE_CAP;
        act_ut[k] = (mem_fx)ut;

        da = ut * ACT_ULR / 65536;
        if (da > 300)
            da = 300;
        else if (da < -300)
            da = -300;
        if (da == 0)
            continue;
        /*
         * 奖励只有一个数，分不出哪一维该背多少，所以每个输出维等量推一下；
         * 各自学到什么还是各自存。
         */
        for (i = 0; i < act_nout; i++) {
            mem_i64 v = (mem_i64)EUA(i,k) + da;

            if (v > ACT_UCAP)
                v = ACT_UCAP;
            else if (v < -ACT_UCAP)
                v = -ACT_UCAP;
            EUA(i,k) = (mem_fx)v;
        }
    }
    act_count++;
}

mem_u32 act_steps(void)
{
    return act_count;
}

/* 现在有几位专家。诊断与落盘都要看它。 */
mem_u32 act_experts(void)
{
    return act_nexp;
}

/*
 * 强制长到 n 位。不经过"能力不足"的判断，只给跑分用：先回答一个更根本
 * 的问题——就算真长到两位，它能不能比一位做得更好？不能的话，自动生长
 * 就没有存在的理由，不用再往上堆机制。
 */
void act_grow_to(mem_u32 n)
{
    while (act_nexp < n && act_grow(act_nexp + 1u))
        act_split_from(0);
}

/* 宽度：直接指定用几个基。新基的系数从 0 起步，所以加宽的瞬间输出不变。 */
void act_set_units(mem_u32 n)
{
    if (!act_unit_grow(n))
        return;
    act_nunit = n;
}

mem_u32 act_units(void)
{
    return act_nunit;
}

/* 每个基的系数，诊断用：看它到底学到了东西还是原地躺着。 */
void act_set_batch(mem_u32 n)
{
    act_batch = n ? n : 1u;
    act_bn = 0;
}

void act_set_ugrow(int on)
{
    act_ugrow = on;
}

mem_u32 act_unit_cap(void)
{
    return act_ucap;
}

mem_fx act_unit_a(mem_u32 k)
{
    return k < act_nunit ? EUA(0,k) : 0;
}

/* 耦合项的开关与诊断。0 个就是纯线性头，用来做对照。 */
void act_set_aug(mem_u32 n)
{
    if (n <= ACT_AUG)
        act_naug = n;
}

/* 分类模式与当前标签。回归路径不看这两个，置零后逐位不变。 */
void act_set_cls(mem_u32 on)
{
    act_cls = on ? 1u : 0u;
}

mem_u32 act_cls_on(void)
{
    return act_cls;
}

void act_set_label(mem_u32 k)
{
    act_cls_label = k;
    act_cls_has = 1u;
}

void act_clear_label(void)
{
    act_cls_has = 0u;
}

mem_u32 act_augs(void)
{
    return act_naug;
}

mem_fx act_aug_w(mem_u32 k, mem_u32 i)
{
    if (k >= ACT_AUG || i >= act_nout)
        return 0;
    return AWV(k,i);
}

/* 成熟度开关与查询。关掉时与改造前逐位一致。 */
void act_set_meta(mem_u32 on)
{
    act_meta = on ? 1u : 0u;
}

mem_u32 act_meta_on(void)
{
    return act_meta;
}

void act_set_route(mem_u32 on)
{
    act_route = on ? 1 : 0;
}

mem_u32 act_route_on(void)
{
    return (mem_u32)act_route;
}

mem_u32 act_route_cnt(mem_u32 e)
{
    if (e >= act_nexp)
        return 0;
    return act_rcnt[e];
}

void act_set_split_gate(mem_u32 hold, mem_u32 cool)
{
    act_split_hold = hold;
    act_split_cool = cool;
}

void act_set_split_fail(mem_u32 on)
{
    act_sfail = on ? 1 : 0;
}

void act_set_recycle(mem_u32 on)
{
    act_recycle = on ? 1u : 0u;
}

void act_note_outcome(mem_u32 ok)
{
    if (act_cur >= act_nexp)
        return;
    if (ok) {
        if (act_ok[act_cur] != 0xffffffffu)
            act_ok[act_cur]++;
    } else {
        if (act_fail[act_cur] != 0xffffffffu)
            act_fail[act_cur]++;
    }
}

/*
 * 一位专家摊平之后有几个数：两路动作各 act_nin 个权重、两个偏置、
 * 一份原型、一份门控、门控偏置，外加计数、质量、命中次数四个整数。
 */
mem_u32 act_expert_rec(void)
{
    return act_nout * act_nin + act_nout + act_nin * 2u + 5u;
}

mem_u32 act_export(mem_fx *out, mem_u32 cap)
{
    mem_u32 e;
    unsigned int i;
    unsigned int j;
    mem_u32 k = 0;

    for (e = 0; e < act_nexp; e++) {
        for (i = 0; i < act_nout; i++) {
            for (j = 0; j < act_nin; j++) {
                if (k < cap)
                    out[k] = EXW(e,i,j);
                k++;
            }
            if (k < cap)
                out[k] = EXB(e,i);
            k++;
        }
        for (j = 0; j < act_nin; j++) {
            if (k < cap)
                out[k] = PROTO(e,j);
            k++;
        }
        for (j = 0; j < act_nin; j++) {
            if (k < cap)
                out[k] = GW(e,j);
            k++;
        }
        if (k < cap)
            out[k] = act_gb[e];
        k++;
        if (k < cap)
            out[k] = (mem_fx)act_rcnt[e];
        k++;
        if (k < cap)
            out[k] = (mem_fx)act_touch[e];
        k++;
        if (k < cap)
            out[k] = (mem_fx)act_bad[e];
        k++;
        if (k < cap)
            out[k] = act_q[e];
        k++;
    }
    return k;
}

mem_u32 act_import(const mem_fx *in, mem_u32 n)
{
    mem_u32 rec = act_expert_rec();
    mem_u32 k = 0;
    mem_u32 cnt = 0;

    if (!act_grow(n / rec + 1u))
        return 0;
    while (k + rec <= n && cnt < act_cap) {
        mem_u32 e = cnt;
        unsigned int i;
        unsigned int j;

        for (i = 0; i < act_nout; i++) {
            for (j = 0; j < act_nin; j++) {
                EXW(e,i,j) = in[k];
                TRC(e,i,j) = 0;
                k++;
            }
            EXB(e,i) = in[k];
            k++;
        }
        for (j = 0; j < act_nin; j++) {
            PROTO(e,j) = in[k];
            k++;
        }
        for (j = 0; j < act_nin; j++) {
            GW(e,j) = in[k];
            k++;
        }
        act_gb[e] = in[k];
        k++;
        act_rcnt[e] = (mem_u32)in[k];
        k++;
        act_touch[e] = (mem_u32)in[k];
        k++;
        act_bad[e] = (mem_u32)in[k];
        k++;
        act_q[e] = in[k];
        k++;
        cnt++;
    }
    if (cnt == 0u)
        return 0;
    act_nexp = cnt;
    act_cur = 0;
    act_win = 0;
    act_hold = 0;
    /*
     * 原型是从盘上带回来的，已经在数据上；再拿第一拍特征去覆盖，等于
     * 把分好的区抹平，所以这里直接把"已贴数据"标上。
     */
    act_route_init = 1;
    return cnt;
}

mem_u32 act_mature(mem_u32 i, mem_u32 j)
{
    if (i >= act_nout || j >= act_nin)
        return 0;
    return MET(i,j);
}

mem_fx *act_w(void)
{
    return &EXW(act_cur,0,0);
}

mem_fx *act_b(void)
{
    return &act_exb[(mem_u32)act_cur * act_nout];
}

mem_fx *act_v(void)
{
    return act_vw;
}

mem_fx *act_vbias(void)
{
    return &act_vb;
}

mem_fx act_noise_level(void)
{
    return ACT_NOISE;
}

/* 诊断用：换一条探索噪声序列。单次跑分不清是效果还是运气，靠它做多种子对照。 */
void act_seed_set(mem_u32 s)
{
    act_seed = s ? s : 1u;
}

/*
 * 整模型存取：全部状态摊成一块字节，调用方自己写文件。
 * act.c 里不出现任何路径，也不 include 任何 I/O——内核侧照旧只调内存。
 * 一个模型训到底，靠的就是这块：断开、再来，从这一块接着往前。
 */
struct act_blob_hdr {
    char magic[8];
    mem_u32 nin;
    mem_u32 nout;
    mem_u32 cap;
    mem_u32 nexp;
    mem_u32 nunit;
    mem_u32 ucap;
    mem_u32 naug;
    mem_u32 count;
    mem_u32 seed;
    mem_u32 meta;
    mem_u32 route;
    mem_u32 batch;
    mem_u32 utrial;
    mem_u32 ul_n;
    mem_u32 ul_stall;
    mem_u32 bn;
    mem_fx vb;
    mem_i64 ul_err;
    mem_i64 ul_best;
    mem_i64 ut_base;
};

static size_t act_blob_calc(void)
{
    size_t n = sizeof(struct act_blob_hdr);

    n += (size_t)act_cap * act_nout * act_nin * sizeof(mem_fx);
    n += (size_t)act_cap * act_nout * sizeof(mem_fx);
    n += (size_t)act_cap * act_nin * sizeof(mem_fx);
    n += (size_t)act_cap * sizeof(mem_fx);
    n += (size_t)act_cap * act_nin * sizeof(mem_fx);
    n += (size_t)act_cap * sizeof(mem_fx);
    n += (size_t)act_cap * sizeof(mem_u32) * 7u;
    n += (size_t)act_ucap * act_nin * sizeof(mem_fx);
    n += (size_t)act_ucap * sizeof(mem_fx) * 3u;
    n += (size_t)act_nout * act_ucap * sizeof(mem_fx);
    n += (size_t)act_nout * act_nin * sizeof(mem_u32);
    n += (size_t)act_nin * sizeof(mem_fx);
    n += (size_t)ACT_AUG * act_nout * sizeof(mem_fx) * 2u;
    return n;
}

static void act_blob_put(void *dst, size_t *off, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst + *off;
    const unsigned char *s = (const unsigned char *)src;
    size_t i;

    for (i = 0; i < n; i++)
        d[i] = s[i];
    *off += n;
}

static int act_blob_take(const void *src, size_t *off, void *dst, size_t n)
{
    const unsigned char *s = (const unsigned char *)src + *off;
    unsigned char *d = (unsigned char *)dst;
    size_t i;

    for (i = 0; i < n; i++)
        d[i] = s[i];
    *off += n;
    return 1;
}

mem_u32 act_blob_size(void)
{
    return (mem_u32)act_blob_calc();
}

mem_u32 act_blob_get(void *out, mem_u32 cap)
{
    struct act_blob_hdr h;
    size_t off = 0;
    size_t need = act_blob_calc();
    size_t a;

    if (!out || (size_t)cap < need)
        return 0;
    {
        unsigned char *z = (unsigned char *)&h;
        size_t t;

        for (t = 0; t < sizeof h; t++)
            z[t] = 0;
    }
    h.magic[0] = 'A'; h.magic[1] = 'E'; h.magic[2] = 'V'; h.magic[3] = 'A';
    h.magic[4] = 'C'; h.magic[5] = 'T'; h.magic[6] = 'M'; h.magic[7] = '1';
    h.nin = act_nin;
    h.nout = act_nout;
    h.cap = act_cap;
    h.nexp = act_nexp;
    h.nunit = act_nunit;
    h.ucap = act_ucap;
    h.naug = act_naug;
    h.count = act_count;
    h.seed = act_seed;
    h.meta = act_meta;
    h.route = (mem_u32)act_route;
    h.batch = act_batch;
    h.utrial = act_utrial;
    h.ul_n = act_ul_n;
    h.ul_stall = act_ul_stall;
    h.bn = act_bn;
    h.vb = act_vb;
    h.ul_err = act_ul_err;
    h.ul_best = act_ul_best;
    h.ut_base = act_ut_base;
    act_blob_put(out, &off, &h, sizeof h);
    a = (size_t)act_cap * act_nout * act_nin * sizeof(mem_fx);
    act_blob_put(out, &off, act_exw, a);
    act_blob_put(out, &off, act_exb, (size_t)act_cap * act_nout * sizeof(mem_fx));
    act_blob_put(out, &off, act_gw, (size_t)act_cap * act_nin * sizeof(mem_fx));
    act_blob_put(out, &off, act_gb, (size_t)act_cap * sizeof(mem_fx));
    act_blob_put(out, &off, act_proto, (size_t)act_cap * act_nin * sizeof(mem_fx));
    act_blob_put(out, &off, act_q, (size_t)act_cap * sizeof(mem_fx));
    act_blob_put(out, &off, act_touch, (size_t)act_cap * sizeof(mem_u32));
    act_blob_put(out, &off, act_bad, (size_t)act_cap * sizeof(mem_u32));
    act_blob_put(out, &off, act_ok, (size_t)act_cap * sizeof(mem_u32));
    act_blob_put(out, &off, act_fail, (size_t)act_cap * sizeof(mem_u32));
    act_blob_put(out, &off, act_rcnt, (size_t)act_cap * sizeof(mem_u32));
    act_blob_put(out, &off, act_hit, (size_t)act_cap * sizeof(mem_u32));
    act_blob_put(out, &off, act_birth, (size_t)act_cap * sizeof(mem_u32));
    act_blob_put(out, &off, act_uw, (size_t)act_ucap * act_nin * sizeof(mem_fx));
    act_blob_put(out, &off, act_ub, (size_t)act_ucap * sizeof(mem_fx));
    act_blob_put(out, &off, act_h, (size_t)act_ucap * sizeof(mem_fx));
    act_blob_put(out, &off, act_ut, (size_t)act_ucap * sizeof(mem_fx));
    act_blob_put(out, &off, act_eua, (size_t)act_nout * act_ucap * sizeof(mem_fx));
    act_blob_put(out, &off, act_m, (size_t)act_nout * act_nin * sizeof(mem_u32));
    act_blob_put(out, &off, act_vw, (size_t)act_nin * sizeof(mem_fx));
    act_blob_put(out, &off, act_aw, (size_t)ACT_AUG * act_nout * sizeof(mem_fx));
    act_blob_put(out, &off, act_at, (size_t)ACT_AUG * act_nout * sizeof(mem_fx));
    return (mem_u32)off;
}

/*
 * 从一块字节恢复。维度跟盘上不一样就先改维度再灌——所以同一个模型文件，
 * 换了大维度读进来，旧的那部分接着用，新的那几维从零开始学。
 */
/* 文件里那块字节有多大，按它自己记的维度算，不能按当前表的维度算。 */
static size_t act_blob_need(const struct act_blob_hdr *h)
{
    size_t s = sizeof *h;

    s += (size_t)h->cap * h->nout * h->nin * sizeof(mem_fx);
    s += (size_t)h->cap * h->nout * sizeof(mem_fx);
    s += (size_t)h->cap * h->nin * sizeof(mem_fx);
    s += (size_t)h->cap * sizeof(mem_fx);
    s += (size_t)h->cap * h->nin * sizeof(mem_fx);
    s += (size_t)h->cap * sizeof(mem_fx);
    s += (size_t)h->cap * sizeof(mem_u32) * 7u;
    s += (size_t)h->ucap * h->nin * sizeof(mem_fx);
    s += (size_t)h->ucap * sizeof(mem_fx) * 3u;
    s += (size_t)h->nout * h->ucap * sizeof(mem_fx);
    s += (size_t)h->nout * h->nin * sizeof(mem_u32);
    s += (size_t)h->nin * sizeof(mem_fx);
    s += (size_t)ACT_AUG * h->nout * sizeof(mem_fx) * 2u;
    return s;
}

/*
 * 从一块字节恢复。维度跟盘上不一样就先改维度再灌——同一个模型文件换了大
 * 维度读进来，旧的那部分接着用，新的那几维从零开始学。
 * 逐格搬，不整块拷：盘上的行宽是它自己的 nin/nout，跟当前表不一定一样。
 */
int act_blob_set(const void *in, mem_u32 n)
{
    struct act_blob_hdr h;
    size_t off = 0;
    mem_u32 e;
    mem_u32 i;
    mem_u32 j;
    mem_u32 k;
    mem_fx v;
    mem_u32 u;

    if (!in || n < sizeof h)
        return 0;
    act_blob_take(in, &off, &h, sizeof h);
    if (h.magic[0] != 'A' || h.magic[1] != 'E' || h.magic[2] != 'V' ||
        h.magic[3] != 'A' || h.magic[4] != 'C' || h.magic[5] != 'T' ||
        h.magic[6] != 'M' || h.magic[7] != '1')
        return 0;
    if (h.nin == 0u || h.nout == 0u || h.cap == 0u || h.ucap == 0u)
        return 0;
    if (act_blob_need(&h) > (size_t)n)
        return 0;
    if (act_cap == 0u && !act_grow(8u))
        return 0;
    if (h.nout != act_nout && !act_set_width(h.nout))
        return 0;
    if (h.nin != act_nin && !act_set_in(h.nin))
        return 0;
    if (!act_grow(h.cap) || !act_unit_grow(h.ucap))
        return 0;

    /*
     * 分段读，顺序必须与 act_blob_get 的写出完全一致：
     * 整块 exw → 整块 exb → 整块 gw → 整块 gb。
     * 早先这里是按专家交错读（每个专家的 exw 后紧跟它的 exb），
     * 只要专家数大于 1，偏置就被读进权重的位置，重启后整表错位。
     */
    for (e = 0; e < h.cap; e++)
        for (i = 0; i < h.nout; i++)
            for (j = 0; j < h.nin; j++) {
                act_blob_take(in, &off, &v, sizeof v);
                if (e < act_cap && i < act_nout && j < act_nin)
                    EXW(e,i,j) = v;
            }
    for (e = 0; e < h.cap; e++)
        for (i = 0; i < h.nout; i++) {
            act_blob_take(in, &off, &v, sizeof v);
            if (e < act_cap && i < act_nout)
                EXB(e,i) = v;
        }
    for (e = 0; e < h.cap; e++)
        for (j = 0; j < h.nin; j++) {
            act_blob_take(in, &off, &v, sizeof v);
            if (e < act_cap && j < act_nin)
                GW(e,j) = v;
        }
    for (e = 0; e < h.cap; e++) {
        act_blob_take(in, &off, &v, sizeof v);
        if (e < act_cap)
            act_gb[e] = v;
    }
    for (e = 0; e < h.cap; e++) {
        for (j = 0; j < h.nin; j++) {
            act_blob_take(in, &off, &v, sizeof v);
            if (e < act_cap && j < act_nin)
                PROTO(e,j) = v;
        }
        act_blob_take(in, &off, &v, sizeof v);
        if (e < act_cap)
            act_q[e] = v;
        act_blob_take(in, &off, &u, sizeof u);
        if (e < act_cap)
            act_touch[e] = u;
        act_blob_take(in, &off, &u, sizeof u);
        if (e < act_cap)
            act_bad[e] = u;
        act_blob_take(in, &off, &u, sizeof u);
        if (e < act_cap)
            act_ok[e] = u;
        act_blob_take(in, &off, &u, sizeof u);
        if (e < act_cap)
            act_fail[e] = u;
        act_blob_take(in, &off, &u, sizeof u);
        if (e < act_cap)
            act_rcnt[e] = u;
        act_blob_take(in, &off, &u, sizeof u);
        if (e < act_cap)
            act_hit[e] = u;
        act_blob_take(in, &off, &u, sizeof u);
        if (e < act_cap)
            act_birth[e] = u;
    }
    for (k = 0; k < h.ucap; k++) {
        for (j = 0; j < h.nin; j++) {
            act_blob_take(in, &off, &v, sizeof v);
            if (k < act_ucap && j < act_nin)
                act_uw[(size_t)k * act_nin + j] = v;
        }
    }
    for (k = 0; k < h.ucap; k++) {
        act_blob_take(in, &off, &v, sizeof v);
        if (k < act_ucap)
            act_ub[k] = v;
    }
    for (k = 0; k < h.ucap; k++) {
        act_blob_take(in, &off, &v, sizeof v);
        if (k < act_ucap)
            act_h[k] = v;
    }
    for (k = 0; k < h.ucap; k++) {
        act_blob_take(in, &off, &v, sizeof v);
        if (k < act_ucap)
            act_ut[k] = v;
    }
    for (i = 0; i < h.nout; i++)
        for (k = 0; k < h.ucap; k++) {
            act_blob_take(in, &off, &v, sizeof v);
            if (i < act_nout && k < act_ucap)
                EUA(i,k) = v;
        }
    for (i = 0; i < h.nout; i++)
        for (j = 0; j < h.nin; j++) {
            act_blob_take(in, &off, &u, sizeof u);
            if (i < act_nout && j < act_nin)
                MET(i,j) = u;
        }
    for (j = 0; j < h.nin; j++) {
        act_blob_take(in, &off, &v, sizeof v);
        if (j < act_nin)
            act_vw[j] = v;
    }
    for (k = 0; k < ACT_AUG; k++)
        for (i = 0; i < h.nout; i++) {
            act_blob_take(in, &off, &v, sizeof v);
            if (i < act_nout)
                AWV(k,i) = v;
        }
    for (k = 0; k < ACT_AUG; k++)
        for (i = 0; i < h.nout; i++) {
            act_blob_take(in, &off, &v, sizeof v);
            if (i < act_nout)
                ATV(k,i) = v;
        }
    act_nexp = h.nexp <= act_cap ? h.nexp : act_cap;
    if (act_nexp == 0u)
        act_nexp = 1u;
    act_nunit = h.nunit <= act_ucap ? h.nunit : act_ucap;
    act_naug = h.naug <= ACT_AUG ? h.naug : ACT_AUG;
    act_count = h.count;
    act_seed = h.seed;
    act_meta = h.meta;
    act_route = (int)h.route;
    act_batch = h.batch ? h.batch : 1u;
    act_utrial = h.utrial;
    act_ul_n = h.ul_n;
    act_ul_stall = h.ul_stall;
    act_bn = h.bn;
    act_vb = h.vb;
    act_ul_err = h.ul_err;
    act_ul_best = h.ul_best;
    act_ut_base = h.ut_base;
    act_route_init = 1;
    act_cur = 0;
    act_win = 0;
    act_hold = 0;
    act_ready = 0;
    return 1;
}