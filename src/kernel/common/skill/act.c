#include "act.h"

#include "mem_math.h"
#include "mem_types.h"

/*
 * 初值不是零。零输出等于停着不动，车永远拿不到第一次奖励，学习就无从开始。
 * 这里给的是一个粗解：油门随前方净空减小而减小，方向朝目标方位打。
 * 学习要做的是把这个粗解改好，而不是从一片空白里赌出来。
 */
#define ACT_LR 1966       /* 3/100：迹把十拍的梯度攒起来，单拍步长跟着放大，但不能大到漂 */
#define ACT_NOISE 6554    /* 0.10：加了才探索得到，太大车会抖 */
#define ACT_CAP 131072    /* ±2.0：留出翻转余地，不许吃满 */
#define ACT_TRACE_DECAY 58982 /* γλ = 0.90：一拍的奖励能追到前六拍的动作上 */
#define ACT_TRACE_CAP 196608  /* ±3.0：迹不许无限攒 */
#define ACT_VLR 3277      /* 5/100：价值头学得比策略快一点，baseline 才跟得上 */
#define ACT_VCAP 262144   /* ±4.0：价值就这个量级，不许再大 */
/*
 * 学习率衰减：lr = ACT_LR / (1 + t/HORIZON)。固定学习率跑一万拍会把学到的
 * 东西又推走——策略一直在动，它没有"停在一个好解上"的机会。前三千拍按满速
 * 学，之后越来越慢，最后基本停住。
 */
#define ACT_LR_HORIZON 3000

/*
 * 专家。一个专家就是一套 15→2 的线性头。初始只有一个，用满之后才分裂，
 * 每拍只让门控挑中的那个出力——技能模块化、稀疏激活、按需生长是同一
 * 件事的三面。
 *
 * 分裂沿用 memoria 的规矩：新专家先复制当前权重，所以分裂那一步输出
 * 不变，是"函数保持"的，不会把已经调好的东西掀翻。
 */
#define ACT_EXP_MAX 4

static mem_fx act_exw[ACT_EXP_MAX][ACT_OUT][ACT_IN] = {
    {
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
    }
};
static mem_fx act_exb[ACT_EXP_MAX][ACT_OUT];
static mem_u32 act_nexp = 1u;  /* 活着的专家数 */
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
#define ACT_GATE_LR 983        /* ACT_LR 的一半，门控比动作慢 */
/* 门控给落选者的反向推力只算一半：选错要罚，但别把另一个彻底掐死。 */
#define ACT_GATE_NEG 32768
/*
 * 分裂：某个专家在自己负责的局面里持续吃负优势，说明这一片它一个线性
 * 头罩不住了，才长出第二个。阈值取得很保守——容量从来不是瓶颈，乱长
 * 只会把已经调好的东西拆散。
 */
#define ACT_SPLIT_HOLD 400     /* 连续这么多拍负优势才考虑 */
#define ACT_SPLIT_MIN 600      /* 这个专家至少训过这么多拍 */
#define ACT_SPLIT_Q (-1311)    /* 优势均值低于 -0.02 */
#define ACT_SPLIT_KNOCK 1638   /* 新专家初始偏置，先让它被选中接手 */
static mem_fx act_gw[ACT_EXP_MAX][ACT_IN];
static mem_fx act_gb[ACT_EXP_MAX];
static mem_fx act_q[ACT_EXP_MAX];   /* 被选中时的优势均值，定点 */
static mem_u32 act_touch[ACT_EXP_MAX];
static mem_u32 act_bad[ACT_EXP_MAX];
static mem_u32 act_hold;
static mem_u32 act_win;

static mem_fx last_feat[ACT_IN];
static mem_fx last_eps[ACT_OUT];
/*
 * 资格迹：每个参数一条，记着"最近几拍是往哪个方向推的、推了多狠"。
 * 奖励不是每拍都有，到点的 +0.25 和撞树的 -0.25 都只能记在迹上，
 * 等它们发生的时候再回头找那几拍的动作算账。这就是 TD(λ) 的 λ。
 */
static mem_fx act_trace[ACT_EXP_MAX][ACT_OUT][ACT_IN];
/*
 * 状态价值 V(s) = vw·feat + vb。它不产生动作，只回答"站在这个位置上，
 * 接下来大概能拿多少奖励"。actor 拿 r - V(s) 当优势，比减一个全局均值
 * 准得多：靠近目标时 V 本来就高，这时候拿到同样的奖励不算功劳；朝空处
 * 走时 V 低，稍微靠近一点就是正优势。
 */
static mem_fx act_vw[ACT_IN];
static mem_fx act_vb;
static mem_fx last_v;
static mem_u32 act_ready;
static mem_u32 act_count;
static mem_u32 act_seed = 20261206u;

static mem_u32 act_rand(void)
{
    act_seed = act_seed * 1103515245u + 12345u;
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
    if (v > 65536)
        return 65536;
    if (v < -65536)
        return -65536;
    return (mem_fx)v;
}

void act_init(void)
{
    unsigned int i;
    unsigned int j;
    unsigned int k;

    for (k = 0; k < ACT_EXP_MAX; k++) {
        for (i = 0; i < ACT_OUT; i++) {
            act_exb[k][i] = 0;
            for (j = 0; j < ACT_IN; j++)
                act_trace[k][i][j] = 0;
        }
        for (j = 0; j < ACT_IN; j++)
            act_gw[k][j] = 0;
        act_gb[k] = 0;
        act_q[k] = 0;
        act_touch[k] = 0;
        act_bad[k] = 0;
    }
    act_hold = 0;
    act_win = 0;
    act_cur = 0;
    act_nexp = 1u;
    for (j = 0; j < ACT_IN; j++)
        act_vw[j] = 0;
    act_vb = 0;
    last_v = 0;
    act_ready = 0;
    act_count = 0;
    /* seed 不在这里重置：命令行可能在 init 前后设，重置会把它吃掉。 */
}

static mem_i64 act_score(mem_u32 e, const mem_fx feat[ACT_IN])
{
    mem_i64 s = act_gb[e];
    unsigned int j;

    for (j = 0; j < ACT_IN; j++)
        s += (mem_i64)act_gw[e][j] * (mem_i64)feat[j] / 65536;
    return s;
}

static void act_select(const mem_fx feat[ACT_IN])
{
    mem_u32 e;
    mem_u32 best = 0;
    mem_i64 bs;

    if (act_nexp <= 1u) {
        act_cur = 0;
        act_win = 0;
        return;
    }
    bs = act_score(0, feat);
    for (e = 1; e < act_nexp; e++) {
        mem_i64 s = act_score(e, feat);

        if (s > bs) {
            bs = s;
            best = e;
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

    if (e >= ACT_EXP_MAX)
        return;
    for (i = 0; i < ACT_OUT; i++) {
        act_exb[e][i] = act_exb[src][i];
        for (j = 0; j < ACT_IN; j++) {
            act_exw[e][i][j] = act_exw[src][i][j];
            act_trace[e][i][j] = 0;
        }
    }
    for (j = 0; j < ACT_IN; j++)
        act_gw[e][j] = act_gw[src][j];
    act_gb[e] = act_gb[src] + ACT_SPLIT_KNOCK;
    /*
     * 两套权重一字不差就永远分不出谁管哪片：门控打分相同，先选中的那个
     * 一直占着，新的那个永远拿不到梯度。给方向感和左右净空这几路各推
     * 一点，让它在某些局面上先占优，剩下的交给奖励。
     */
    act_gw[e][1] += 1311;
    act_gw[e][3] -= 1311;
    act_gw[e][5] += 1311;
    act_q[e] = 0;
    act_touch[e] = 0;
    act_bad[e] = 0;
    act_bad[src] = 0;
    act_nexp = e + 1u;
    act_cur = e;
    act_hold = 0;
    act_win = e;
}

void act_step(const mem_fx feat[ACT_IN], struct act_out *out)
{
    unsigned int i;
    unsigned int j;
    mem_fx y[ACT_OUT];

    /*
     * 一个专家的时候不走门控，直接用它——这一步必须和改造前逐位一致，
     * 否则接生长之前就已经把已经调好的策略改了。
     */
    act_select(feat);
    for (i = 0; i < ACT_OUT; i++) {
        mem_i64 s = act_exb[act_cur][i];

        for (j = 0; j < ACT_IN; j++)
            s += (mem_i64)act_exw[act_cur][i][j] * (mem_i64)feat[j] / 65536;
        last_eps[i] = act_noise();
        y[i] = act_clamp1(s + (mem_i64)last_eps[i]);
    }
    {
        mem_i64 v = act_vb;

        for (j = 0; j < ACT_IN; j++)
            v += (mem_i64)act_vw[j] * (mem_i64)feat[j] / 65536;
        if (v > ACT_VCAP)
            v = ACT_VCAP;
        else if (v < -ACT_VCAP)
            v = -ACT_VCAP;
        last_v = (mem_fx)v;
    }
    for (j = 0; j < ACT_IN; j++)
        last_feat[j] = feat[j];
    act_ready = 1;

    out->throttle = y[0];
    out->steer = y[1];
}

void act_credit(mem_fx reward)
{
    unsigned int i;
    unsigned int j;
    mem_fx adv;

    /*
     * 新动作产生了，就把这一拍的 ε⊗feat 叠进迹。同一拍记第二次账时
     * （act_step 之后的碰撞）沿用现有迹，不把同一个方向叠两遍。
     */
    if (act_ready) {
        for (i = 0; i < ACT_OUT; i++) {
            for (j = 0; j < ACT_IN; j++) {
                mem_i64 t = (mem_i64)act_trace[act_cur][i][j] * ACT_TRACE_DECAY / 65536;

                t += (mem_i64)last_eps[i] * (mem_i64)last_feat[j] / 65536;
                if (t > ACT_TRACE_CAP)
                    t = ACT_TRACE_CAP;
                else if (t < -ACT_TRACE_CAP)
                    t = -ACT_TRACE_CAP;
                act_trace[act_cur][i][j] = (mem_fx)t;
            }
        }
        act_ready = 0;
    }

    /*
     * 优势 = 实际拿到的奖励 - 这个状态本来就值多少。V 由下面的 critic
     * 自己学，所以"因为快到目标了所以有进度"这件事不再算动作的功劳，
     * 只有超出预期的部分才推权重。
     */
    adv = reward - last_v;
    if (adv > 16384)
        adv = 16384;
    else if (adv < -16384)
        adv = -16384;

    /* critic：把 V(last_feat) 拉向 reward。误差是 adv，梯度是特征本身。 */
    {
        mem_i64 dv = (mem_i64)adv * ACT_VLR / 65536;

        for (j = 0; j < ACT_IN; j++) {
            mem_i64 dwv = (mem_i64)adv * (mem_i64)last_feat[j] / 65536;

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

        for (j = 0; j < ACT_IN; j++) {
            mem_i64 dw = (mem_i64)adv * (mem_i64)last_feat[j] / 65536;

            dw = dw * ACT_GATE_LR / 65536;
            if (dw > 200)
                dw = 200;
            else if (dw < -200)
                dw = -200;
            if (dw == 0)
                continue;
            act_gw[act_cur][j] += (mem_fx)dw;
            if (act_gw[act_cur][j] > ACT_CAP)
                act_gw[act_cur][j] = ACT_CAP;
            else if (act_gw[act_cur][j] < -ACT_CAP)
                act_gw[act_cur][j] = -ACT_CAP;
            for (e = 0; e < act_nexp; e++) {
                mem_i64 nw;

                if (e == act_cur)
                    continue;
                nw = dw * ACT_GATE_NEG / 65536;
                act_gw[e][j] -= (mem_fx)nw;
                if (act_gw[e][j] > ACT_CAP)
                    act_gw[e][j] = ACT_CAP;
                else if (act_gw[e][j] < -ACT_CAP)
                    act_gw[e][j] = -ACT_CAP;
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
        if (act_nexp < ACT_EXP_MAX && act_touch[act_cur] >= ACT_SPLIT_MIN &&
            act_bad[act_cur] >= ACT_SPLIT_HOLD)
            act_split_from(act_cur);
    }

    if (adv == 0)
        return;

    for (i = 0; i < ACT_OUT; i++) {
        for (j = 0; j < ACT_IN; j++) {
            mem_i64 lr = (mem_i64)ACT_LR * ACT_LR_HORIZON /
                         (ACT_LR_HORIZON + (mem_i64)act_count);
            mem_i64 dw = (mem_i64)adv * (mem_i64)act_trace[act_cur][i][j] / 65536;

            dw = dw * lr / 65536;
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
            act_exw[act_cur][i][j] += (mem_fx)dw;
            if (act_exw[act_cur][i][j] > ACT_CAP)
                act_exw[act_cur][i][j] = ACT_CAP;
            else if (act_exw[act_cur][i][j] < -ACT_CAP)
                act_exw[act_cur][i][j] = -ACT_CAP;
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
    while (act_nexp < n && act_nexp < ACT_EXP_MAX)
        act_split_from(0);
}

mem_fx *act_w(void)
{
    return &act_exw[act_cur][0][0];
}

mem_fx *act_b(void)
{
    return act_exb[act_cur];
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
