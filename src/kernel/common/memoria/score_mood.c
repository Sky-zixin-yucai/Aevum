#include "score_mood.h"

#include "project_math.h"
#include "base_types.h"

/*
 * Fixed circuits.  These are the parts a trainer cannot improve: a body that
 * has run out of energy stops, and a body that is threatened withdraws.  They
 * read the drives at the rail, so they fire only when the core is already
 * telling the whole system it is in trouble.
 */
#define MEM_NPC_COLLAPSE 62259   /* fatigue >= 0.95 -> rest */
#define MEM_NPC_FLINCH 60293     /* caution >= 0.92 -> avoid */

/*
 * The selector.  A mood must be held for 30 steps (3 s at 10 Hz) before it can
 * lose, the incumbent carries a 0.06 bonus, and the scores read the drives
 * through a 0.8 s filter.  Together those three are what separate a stance from
 * a twitch: on an idle kernel the raw drives wander by a couple of hundredths
 * per second, which is enough to reorder two close moods on every step.
 */
#define MEM_NPC_MIN_DWELL 30u
#define MEM_NPC_STICK 3932       /* 0.06: enough to break ties, not to freeze */
#define MEM_NPC_MARGIN 1966      /* 0.03: a challenger must lead, not just tie */
#define MEM_NPC_IDLE_BIAS 1966   /* 0.03, so a calm core idles instead of tying */
#define MEM_NPC_SEEN_RATE 8192   /* 1/8 per step: ~0.8 s time constant */

/*
 * 退避不许多年不变。caution 的权重是学出来的，学到了饱和就每拍都压着
 * 0.92 的反射线，标签于是永远停在 avoid：身体在慢慢蹭，心里一直躲。
 * 这里不是改判据，是给"一直躲"本身加个时限：连着躲满 RUN 拍就先放一放，
 * 冷却期内不许再被选中，等它用别的状态看一眼世界再谈怕不怕。
 */
#define MEM_NPC_AVOID_RUN 100u   /* 10 s */
#define MEM_NPC_AVOID_COOL 80u   /* 8 s */
/*
 * 环视也必须有尽头。环视的目标点放在右前方三米、只转不走， boredom 一涨
 * 它就越站越稳，incumbent 的 0.06 再压一把 —— 停下来看 → 更无聊 → 更该
 * 环视，正反馈把车钉在原地。原来只有避障有时限，环视没有，于是"停"成了
 * 唯一稳定解。这里给环视和避障一样的时限，到点就交给向前。
 */
#define MEM_NPC_SCAN_RUN 30u     /* 3 s：看一眼就够，剩下的时间得走路 */
#define MEM_NPC_PENALTY 26214    /* 0.40: 够把 avoid 从第一拉到后面 */

/*
 * 疲劳不是开关。身体在累到崩溃之前会先想歇一会儿，所以休息不该只在
 * 0.95 的硬反射里才被承认。这一段把"开始累了"直接算成 rest 的分数：
 * 疲劳过了 TIRED 就线性加分，越累越想歇，还没到崩溃就已经值得停。
 * 低于 TIRED 时一分不给，所以不累的时候它照旧不会赖着不动。
 */
#define MEM_NPC_TIRED 41288      /* 0.63 */
#define MEM_NPC_TIRED_W 327680   /* 5.0: 累满时压过 seek 也压过 scan */

/* Attention gain per mood: what the mood does to sensing.  Bounded so the
 * loop action -> attention -> drives -> action cannot run away. */
static const mem_i32 npc_gain[MEM_NPC_COUNT] = {
    55706,  /* rest  0.85 */
    62259,  /* idle  0.95 */
    75366,  /* scan  1.15 */
    72090,  /* seek  1.10 */
    68813,  /* work  1.05 */
    65536   /* avoid 1.00 */
};

/* Scores in Q16.16.  Columns follow the drive order in memoria.h:
 * arousal, fatigue, focus, curiosity, caution, social, energy, boredom.
 *
 * 这张表原来是常量，现在是被奖励改的权重：初值就是原来那张百分数表
 * 乘 655，数值逐位不变。可塑性的位置从"驱动量"挪到"选心情"这一层。
 *
 * scan 的 boredom 权重保持 100（原表值）。c47ddab 把它压到 40 时，一并
 * 收窄了 seek 的疲劳负权，想让"该歇了"更容易赢；代价是 boredom 再高也
 * 只能推出 seek，scan 这一个状态在静态输入下永远选不出来。注视变化是
 * 六核里唯一对"世界在动"的反应，不能没有，所以回到原值，接受休息那一
 * 侧被削弱一点。 */
#define NPC_W(q) ((mem_i32)(q) * 655)
static mem_i32 npc_w[MEM_NPC_COUNT][MEM_DRIVES] = {
    { NPC_W(0),   NPC_W(140), NPC_W(-40), NPC_W(-30), NPC_W(10),  NPC_W(-40), NPC_W(-60), NPC_W(10) },  /* rest  */
    { NPC_W(-10), NPC_W(20),  NPC_W(-30), NPC_W(-20), NPC_W(0),   NPC_W(-10), NPC_W(10),  NPC_W(10) },  /* idle  */
    { NPC_W(20),  NPC_W(-30), NPC_W(10),  NPC_W(60),  NPC_W(20),  NPC_W(10),  NPC_W(10),  NPC_W(100) }, /* scan  */
    { NPC_W(30),  NPC_W(-20), NPC_W(0),   NPC_W(120), NPC_W(-40), NPC_W(30),  NPC_W(20),  NPC_W(40) },  /* seek  */
    { NPC_W(10),  NPC_W(-30), NPC_W(130), NPC_W(0),   NPC_W(0),   NPC_W(-20), NPC_W(30),  NPC_W(-60) }, /* work  */
    { NPC_W(40),  NPC_W(-20), NPC_W(-10), NPC_W(-40), NPC_W(140), NPC_W(-40), NPC_W(0),   NPC_W(-20) }  /* avoid */
};

static const char npc_names[][6] = {
    "rest", "idle", "scan", "seek", "work", "avoid"
};

static const char npc_verbs[][9] = {
    "rest", "wait", "look", "approach", "work", "withdraw"
};

static struct mem_npc npc;
/* 不落盘的临时计数：躲了多久、冷却还剩多久。换二进制就重来，无妨。 */
static mem_u32 avoid_run;
static mem_u32 scan_run;
static mem_u32 avoid_cool;

/*
 * 学习：奖励来了，把"当时身体是这个感觉"和"选了这件事"绑得更紧。
 * 只改被选中那一行——没发生的选择不该分到信用。这是策略梯度的单样本
 * 形式 Δw = lr · r · dev，dev 是当时 drives 相对中位的偏差。
 */
#define MEM_NPC_LR 262        /* 1/250：一行只有八个权重，不必像 out_w 那么慢 */
#define MEM_NPC_EVENT 13107   /* 0.20：超过算一次"好事"，不是每拍都算 */
#define MEM_NPC_EVENT_GAP 20u /* 一次奖励最多记一次，别把三十拍的脉冲记三十遍 */
#define MEM_NPC_W_CAP 65536   /* ±1.0：留出翻转的余地，也不许吃满 */

/* 原表每行绝对值之和：学完按这个量贴回，行与行始终可比，不会有一行独大。 */
static const mem_i32 npc_l1[MEM_NPC_COUNT] = {
    216150, 72050, 131000, 196500, 183400, 203050
};

static mem_fx credit_dev[MEM_DRIVES];   /* 上一拍选心情时读的那套偏差 */
static mem_u32 credit_mood;             /* 上一拍选中的那一行 */
static mem_u32 credit_ready;            /* 第一拍还没有账可结 */
static mem_u32 credit_gap;              /* 事件档的冷却，单位拍 */
static mem_u32 credit_count;            /* 改过多少次，核对用 */

static mem_fx score_mood(unsigned int mood, const mem_fx drives[MEM_DRIVES])
{
    mem_i64 acc = 0;
    unsigned int d;

    for (d = 0; d < MEM_DRIVES; d++) {
        mem_fx dev = mem_sub(drives[d], 32768);
        mem_i32 w = npc_w[mood][d];

        acc += mem_mul64(w, dev);
    }
    if (mood == MEM_NPC_IDLE)
        acc += MEM_NPC_IDLE_BIAS;
    if (mood == MEM_NPC_REST) {
        mem_fx t = mem_sub(drives[MEM_DRIVE_FATIGUE], MEM_NPC_TIRED);

        if (t > 0)
            acc += mem_mul(t, (mem_fx)MEM_NPC_TIRED_W);
    }
    return (mem_fx)mem_sat(acc);
}

static void enter(unsigned int mood, unsigned int reflex)
{
    if (mood != npc.mood || reflex != npc.reflex)
        npc.turns++;
    npc.mood = (mem_u8)mood;
    npc.reflex = (mem_u8)reflex;
    npc.dwell = 0;
    npc.gain = npc_gain[mood];
}

void mem_npc_init(void)
{
    unsigned int i;

    npc.mood = MEM_NPC_IDLE;
    npc.reflex = 0;
    npc.dwell = 0;
    npc.turns = 0;
    npc.urgency = 0;
    npc.gain = npc_gain[MEM_NPC_IDLE];
    avoid_run = 0;
    scan_run = 0;
    avoid_cool = 0;
    credit_ready = 0;
    credit_gap = 0;
    credit_count = 0;
    for (i = 0; i < MEM_NPC_COUNT; i++)
        npc.score[i] = 0;
    for (i = 0; i < MEM_DRIVES; i++)
        npc.seen[i] = 32768;
}

const struct mem_npc *mem_npc_step(const mem_fx drives[MEM_DRIVES])
{
    unsigned int best = 0;
    unsigned int second = 0;
    unsigned int i;
    mem_fx best_score = 0;
    mem_fx second_score = 0;
    int have_second = 0;

    /* 1. Fixed circuits first: they do not negotiate and they do not wait.
     * They read the raw drives: a reflex is the one thing that must not lag. */
    if (drives[MEM_DRIVE_FATIGUE] >= MEM_NPC_COLLAPSE) {
        enter(MEM_NPC_REST, 1);
        npc.urgency = MEM_FX_ONE;
        goto done;
    }
    if (drives[MEM_DRIVE_CAUTION] >= MEM_NPC_FLINCH && avoid_cool == 0u) {
        enter(MEM_NPC_AVOID, 2);
        npc.urgency = MEM_FX_ONE;
        goto done;
    }

    /* 2. Smooth, then score.  The filter is what makes the choice a stance:
     * a single step's noise must not be able to reorder two close moods. */
    for (i = 0; i < MEM_DRIVES; i++) {
        mem_fx delta = mem_sub(drives[i], npc.seen[i]);

        npc.seen[i] = mem_add(npc.seen[i], mem_mul(delta, MEM_NPC_SEEN_RATE));
    }

    /* 3. Score every mood on the same vector; the incumbent carries the stick
     * bonus so ties resolve towards holding still. */
    for (i = 0; i < MEM_NPC_COUNT; i++) {
        mem_fx s = score_mood(i, npc.seen);

        if (i == npc.mood)
            s = mem_add(s, MEM_NPC_STICK);
        /* 冷却期内退避没有资格参选：权重学到饱和，它本来就永远第一。 */
        if (i == MEM_NPC_AVOID && avoid_cool > 0u)
            s = mem_sub(s, (mem_fx)MEM_NPC_PENALTY * 4);
        npc.score[i] = s;
        if (i == 0 || s > best_score) {
            best = i;
            best_score = s;
        }
    }

    /* 4. Runner up, for how decided the choice was. */
    for (i = 0; i < MEM_NPC_COUNT; i++) {
        if (i == best)
            continue;
        if (!have_second || npc.score[i] > second_score) {
            have_second = 1;
            second_score = npc.score[i];
            second = i;
        }
    }
    npc.urgency = mem_clamp(mem_sub(best_score, second_score), 0, MEM_FX_ONE);

    npc.reflex = 0;
    /* 5. Dwell gate: a mood can only be replaced after it has had its time,
     * and only by a challenger that leads it by a margin.  A tie is not a
     * decision; without the margin the core flips between two moods whose
     * scores differ by less than the noise they are computed from. */
    if (best != npc.mood && npc.dwell >= MEM_NPC_MIN_DWELL &&
        mem_sub(best_score, npc.score[npc.mood]) >= MEM_NPC_MARGIN)
        enter(best, 0);

done:
    /*
     * 躲满时限就放一放：切到这一拍分数第二的那个状态，并给退避一段冷却。
     * 冷却不是惩罚，只是让别的状态有机会被看见——不然标签一辈子不变。
     */
    if (npc.mood == MEM_NPC_AVOID) {
        if (avoid_run < 0xFFFFFFFFu)
            avoid_run++;
        if (avoid_run >= MEM_NPC_AVOID_RUN) {
            unsigned int to = second;

            avoid_run = 0;
            avoid_cool = MEM_NPC_AVOID_COOL;
            /*
             * 放一放要放出动作来。原样交给第二名多半是环视或发呆，车会
             * 站着不动八秒，标签换了、事还是没做。除了躲，就只剩往前。
             */
            if (to == MEM_NPC_AVOID || to == MEM_NPC_SCAN ||
                to == MEM_NPC_IDLE || to == MEM_NPC_REST)
                to = MEM_NPC_SEEK;
            enter(to, 0);
        }
    } else {
        avoid_run = 0;
    }
    /*
     * 环视的时限：到点就走，不管分数还高不高。它只转不走，站着就会更无聊，
     * 更无聊就更容易再被选上——这条正反馈不剪断，车永远不动。
     */
    if (npc.mood == MEM_NPC_SCAN) {
        if (scan_run < 0xFFFFFFFFu)
            scan_run++;
        if (scan_run >= MEM_NPC_SCAN_RUN) {
            scan_run = 0;
            enter(MEM_NPC_SEEK, 0);
        }
    } else {
        scan_run = 0;
    }
    if (avoid_cool > 0u)
        avoid_cool--;
    if (npc.dwell < 0xFFFFFFFFu)
        npc.dwell++;
    /* 记下这一拍是谁凭着什么被选中的：奖励下一拍才到，账要记在这上头。 */
    for (i = 0; i < MEM_DRIVES; i++)
        credit_dev[i] = mem_sub(npc.seen[i], 32768);
    credit_mood = npc.mood;
    credit_ready = 1;
    return &npc;
}

/*
 * 把权重按原表每行的 L1 贴回去。学习可以改相对结构，但不许让某一行
 * 把分数整体抬高——六行必须一直在同一把尺子上比。
 */
static void npc_pull(unsigned int m)
{
    mem_i64 sum = 0;
    unsigned int d;

    for (d = 0; d < MEM_DRIVES; d++)
        sum += npc_w[m][d] < 0 ? -(mem_i64)npc_w[m][d] : (mem_i64)npc_w[m][d];
    if (sum == 0)
        return;
    for (d = 0; d < MEM_DRIVES; d++)
        npc_w[m][d] = (mem_i32)((mem_i64)npc_w[m][d] * npc_l1[m] / sum);
}

void mem_npc_credit(mem_fx level)
{
    mem_fx over;
    mem_i64 r;
    unsigned int d;

    if (credit_gap > 0u)
        credit_gap--;
    if (!credit_ready)
        return;
    /* 1.0 是基线。只认明确的事件（到点、进休息），不认进度：
       进度是控制层的功劳，同一份信号喂两层就是重复记账，二十拍就能把
       这张手写的表涂花。
       基线两侧都算数：0.5 是"这样不对"（punish），1.5 是"这样对"（reward）。
       只有正的一侧时，这张表只会被拉向一个方向，学不到"别这么干"——负侧
       走同一条路，只差符号。 */
    over = mem_sub(level, MEM_FX_ONE);
    if (over < MEM_NPC_EVENT && over > -MEM_NPC_EVENT)
        return;
    if (credit_gap > 0u)
        return;
    credit_gap = MEM_NPC_EVENT_GAP;
    r = (mem_i64)over;
    if (r > 32768)
        r = 32768;
    if (r < -32768)
        r = -32768;
    for (d = 0; d < MEM_DRIVES; d++) {
        mem_i64 dw = r * (mem_i64)credit_dev[d] / 65536;
        mem_i64 v;

        dw = dw * MEM_NPC_LR / 65536;
        if (dw == 0)
            continue;
        v = (mem_i64)npc_w[credit_mood][d] + dw;
        if (v > MEM_NPC_W_CAP)
            v = MEM_NPC_W_CAP;
        else if (v < -MEM_NPC_W_CAP)
            v = -MEM_NPC_W_CAP;
        npc_w[credit_mood][d] = (mem_i32)v;
    }
    npc_pull(credit_mood);
    credit_count++;
}

mem_u32 mem_npc_credit_steps(void)
{
    return credit_count;
}

mem_i32 *mem_npc_w(void)
{
    return &npc_w[0][0];
}

const struct mem_npc *mem_npc_get(void)
{
    return &npc;
}

const char *mem_npc_mood_name(unsigned int mood)
{
    if (mood >= MEM_NPC_COUNT)
        return "?";
    return npc_names[mood];
}

const char *mem_npc_verb(unsigned int mood)
{
    if (mood >= MEM_NPC_COUNT)
        return "?";
    return npc_verbs[mood];
}


