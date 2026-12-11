#include "ring_core.h"

#include "base_learn.h"
#include "lang.h"
#include "apply_act.h"
#include "score_mood.h"
#include "read_tick.h"
#include "pick_goal.h"
#include "write_hub.h"
#include "diff_result.h"

/*
 * 主干所有状态的唯一持有者。全项目只有一个这个结构。
 * 不分配、不读文件、不打印——那是外设的事。
 */
static struct skill_avoid g_avoid;
static struct mem_tick g_tick;
static struct roam_state g_roam;
static mem_u32 g_last_arrived;
static mem_u32 g_steps;
static mem_u32 g_inited;
static mem_u32 g_rw_pulse; /* 刚被奖励的余味，按拍衰减 */
static mem_u32 g_was_arrived; /* 上一拍到没到，用来抓上升沿 */
static mem_u32 g_was_rest;    /* 上一拍是不是在休息 */
static mem_u32 g_touch;       /* 上一拍是否在接触 */
static mem_u32 g_run;         /* 这一轮连着贴住几拍 */
static mem_u32 g_hit_ep;      /* 碰撞段数 */
static mem_u32 g_rewards;     /* 够到与休息的次数合计 */
static int g_temp;
static unsigned int g_topk;
static char g_trace[64];

/*
 * 本文件不借 libc：清零与拷贝自己写。
 * 这是新增文件的自我约束——主干不该隐式依赖外设的 memcpy/memset。
 */
static void zero(void *p, mem_u32 n)
{
    unsigned char *b = (unsigned char *)p;
    mem_u32 i;
    for (i = 0; i < n; i++)
        b[i] = 0;
}

static void copy(void *dst, const void *src, mem_u32 n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    mem_u32 i;
    for (i = 0; i < n; i++)
        d[i] = s[i];
}

static char *put_flag(char *p, const char *name, int v)
{
    while (*name)
        *p++ = *name++;
    *p++ = '=';
    *p++ = v ? '1' : '0';
    *p++ = ' ';
    return p;
}

/* 一次学习请求：不再分别记动作与心情的账，走统一入口。 */
static void learn(mem_fx v, mem_u32 scope)
{
    struct mem_learn_req r;

    zero(&r, (mem_u32)sizeof r);
    r.value = v;
    r.scope = scope;
    mem_learn_apply(&r);
}

void core_init(void)
{
    if (g_inited)
        return;
    g_inited = 1;
    g_steps = 0;
    g_last_arrived = 0;
    g_rw_pulse = 0;
    g_was_arrived = 0;
    g_was_rest = 0;
    g_touch = 0;
    g_run = 0;
    g_hit_ep = 0;
    g_rewards = 0;
    g_temp = (int)(mem_lr.lang_temp != 0u ? mem_lr.lang_temp : 65536u); /* 1.0 */
    g_topk = mem_lr.lang_topk;
    zero(g_trace, sizeof g_trace);

    mem_init();
    bp_init();
    act_init();
    act_clear_target();
    skill_avoid_init(&g_avoid);
    mem_npc_init();
    roam_init(&g_roam);
}

void core_reset(void)
{
    mem_reset();
    act_init();
    act_clear_target();
    skill_avoid_init(&g_avoid);
    mem_npc_init();
    roam_init(&g_roam);
    g_last_arrived = 0;
    g_steps = 0;
    g_rw_pulse = 0;
    g_was_arrived = 0;
    g_was_rest = 0;
    g_touch = 0;
    g_run = 0;
    g_hit_ep = 0;
    g_rewards = 0;
    zero(g_trace, sizeof g_trace);
}

void core_set_pick(int temp_q, unsigned int topk)
{
    g_temp = temp_q;
    g_topk = topk;
    /* 采样也是模型配置的一部分，改了就跟着权重一起走。 */
    if (temp_q > 0) {
        mem_lr.lang_temp = (mem_u32)temp_q;
        mem_lr.lang_topk = topk;
    }
}

/* 牵着走：目标由外设定，游荡层不自己换。位置被换过就重挑一段。 */
void core_goal_set(mem_fx tx, mem_fx tz)
{
    if (!g_inited)
        core_init();
    g_roam.tx = tx;
    g_roam.tz = tz;
    g_roam.have = 1;
    g_roam.lock = 1;
}

void core_goal_free(void)
{
    if (!g_inited)
        core_init();
    g_roam.lock = 0;
    g_roam.have = 0;
}

mem_u32 core_goal_locked(void) { return g_roam.lock; }

void core_tick_init(mem_u32 hz, mem_u32 catchup)
{
    mem_tick_init(&g_tick, hz, catchup);
}

mem_u32 core_sync(mem_u64 now_us)
{
    if (!g_inited)
        core_init();
    return mem_tick_sync(&g_tick, now_us);
}

mem_u64 core_tick_lag(mem_u64 now_us)
{
    return mem_tick_lag_us(&g_tick, now_us);
}

/*
 * 奖励同时结算两处：动作核的资格迹，和行为层"这一拍选的心情"。
 * 两处的规则各自不变，这里只负责"同一份奖励送到两个地方"。
 */
void core_reward(mem_fx reward)
{
    /* 一份奖励，动作迹与心情评分同时结账——这就是"合一效果"。 */
    learn(reward, MEM_LEARN_ALL);
    /* 同一份奖励还给它三十拍的余味：偏置口在这段时间里抬着，好让"那一下
       动作"和"那一下好"落在同一段拍里，而不是散在一秒之外。 */
    g_rw_pulse = 30u;
}

void core_episode_end(void) { act_episode_end(); }
mem_u32 core_steps(void) { return g_steps; }
const char *core_trace(void) { return g_trace; }

/* 容量口：一个实例只有一份容量表，读写都从这里过，两边同一拍。 */
void core_cap(struct mem_cap *c) { mem_cap_get(c); }
mem_u32 core_cap_grow(void) { return mem_cap_grow(); }
mem_u32 core_cap_widen(void) { return mem_cap_widen(); }
void core_cap_recycle(void) { mem_cap_recycle(); }

void core_step(const struct core_in *in, struct core_out *out)
{
    struct mem_input ch;
    const struct mem_npc *npc;
    mem_fx bound;
    mem_fx st;
    double md;
    mem_u32 before;

    if (!g_inited)
        core_init();
    if (in == 0 || out == 0)
        return;

    zero(out, (mem_u32)sizeof *out);

    /*
     * 调用就是完整一个架构：所有输入必须齐。缺任何一段都不跑半套，
     * 直接记一笔 invalid 返回——这不是开关，是不接受残缺调用。
     */
    if (in->senses == 0 || in->ctx == 0 ||
        in->nctx < (unsigned int)BP_CTX || in->feat == 0 ||
        in->nfeat < (mem_u32)ACT_IN || in->pose == 0 || in->posed == 0) {
        char *p = g_trace;
        p[0] = 'i'; p[1] = 'n'; p[2] = 'v'; p[3] = 'a';
        p[4] = 'l'; p[5] = 'i'; p[6] = 'd'; p[7] = '\0';
        return;
    }

    /* 一、感知：字 → 语言。写回也走同一个口：LANG scope。 */
    {
        const mem_fx *score;
        unsigned int tgt = in->target;
        if (tgt != (unsigned int)-1 && tgt < (unsigned int)BP_VOCAB) {
            struct mem_learn_req req;
            req.value = 0;
            req.scope = MEM_LEARN_LANG;
            req.ctx = in->ctx;
            req.tgt = tgt;
            mem_learn_apply(&req);
        }
        score = bp_forward(in->ctx);
        out->score = score;
        out->nscore = (unsigned int)BP_OUT;
        out->next_word = bp_pick(score, g_temp, g_topk);
    }

    /*
     * 二、备料：世界给的通道照抄；偏置口由主干自己合成——刚被奖励的余味按
     * 三十拍线性落下，再把本拍进度叠上去。这是核的记账，不是世界量。
     */
    copy(&ch, in->senses, (mem_u32)sizeof ch);
    {
        mem_fx pulse = (mem_fx)((g_rw_pulse * (MEM_FX_ONE / 30u)) / 2u);
        ch.ch[11] = MEM_FX_ONE + pulse + in->prog;
    }
    if (g_rw_pulse != 0)
        g_rw_pulse--;

    /* 三、状态：世界量 → 记忆。 */
    mem_step(&ch, &out->mem);

    /*
     * 四、姿态：先结上一拍的账，再选这一拍的心情——奖励落在已经发生的那次
     * 选择上，这个先后不能翻。
     */
    learn(ch.ch[11], MEM_LEARN_MOOD);
    npc = mem_npc_step(out->mem.drives);
    out->mood = npc->mood;
    out->mood_gain = npc->gain;
    out->urgency = npc->urgency;

    /*
     * 五、安全：先用当前目标算动作。原驱动器就是先算一次，到点了才换目标、
     * 换完再算一次；这里照原样，不合并成一次。
     * 被牵着走时心情听 SEEK：方向听绳子的，避障照样在技能层里躲。
     */
    {
        mem_u32 mood = g_roam.lock ? (mem_u32)MEM_NPC_SEEK : (mem_u32)npc->mood;
        skill_drive(in->pose, in->posed, in->obs, in->nobs, g_roam.tx,
                    g_roam.tz, mood, &g_avoid, &out->inst);
    }

    /* 六、目标：到点是事实，只报给游荡层换目标；减不减速不在这里定。 */
    before = g_roam.turns;
    bound = in->bound != 0 ? in->bound : MEM_FX_ONE * 20;
    roam_step(&g_roam, in->pose, in->posed,
              g_roam.lock ? (mem_u32)MEM_NPC_SEEK : (mem_u32)npc->mood,
              in->hit, out->inst.arrived, bound);
    out->tx = g_roam.tx;
    out->tz = g_roam.tz;

    /* 换了目标就按新目标重算一次：这一拍的动作用的是新目标。 */
    if (g_roam.turns != before) {
        mem_u32 mood = g_roam.lock ? (mem_u32)MEM_NPC_SEEK : (mem_u32)npc->mood;
        skill_drive(in->pose, in->posed, in->obs, in->nobs, g_roam.tx,
                    g_roam.tz, mood, &g_avoid, &out->inst);
    }

    /*
     * 七、决策：动作头只允许说话时才跑。原驱动器 --act 0 时它一拍都不跑，
     * 连步数都不涨；这里照原样，不然"只学不说"会变成"偷偷在学"。
     */
    if (in->act_mix > 0) {
        learn((mem_fx)((double)in->prog / 10.0), MEM_LEARN_ACT);
        act_step(in->feat, &out->act);
    }

    /*
     * 八、出口：默认只听技能层（原驱动器的 --act 0）。动作头要说话，必须由
     * 调用方给比例，而且技能层的安全边界仍然压在上面：前方 0.6 米内有东西
     * 时油门不许超过技能给的，技能判定要退时不许前冲。摆正时技能层独占。
     */
    st = out->inst.throttle;
    md = (double)in->act_mix / (double)MEM_FX_ONE;
    if (md < 0.0)
        md = 0.0;
    if (md > 1.0)
        md = 1.0;
    if (md > 0.0 && g_avoid.turn == 0) {
        mem_fx at = (mem_fx)((1.0 - md) * (double)st +
                             md * (double)out->act.throttle);
        mem_fx as = (mem_fx)((1.0 - md) * (double)out->inst.steer +
                             md * (double)out->act.steer);

        if (out->inst.front < (mem_fx)39322 && at > st)
            at = st;
        if (st < 0 && at > 0)
            at = st;
        out->throttle = at;
        out->steer = as;
        out->source = CORE_SRC_MIX;
    } else {
        out->throttle = st;
        out->steer = out->inst.steer;
        out->source = CORE_SRC_SKILL;
    }

    /*
     * 九、账：到点与"进休息"都只抓上升沿，各自记一分、给三十拍余味；
     * 撞上也只抓上升沿——贴着树磨二十拍是一件痛，不该记二十次。
     * 奖励计数与余味无条件记；动作头的学习只在它被允许说话时发生。
     */
    {
        struct ring_now now;
        struct ring_prev prev;
        struct ring_result res;
        struct ring_ledger led;

        now.arrived = out->inst.arrived != 0 ? 1u : 0u;
        now.rest = out->mood == MEM_NPC_REST ? 1u : 0u;
        now.touch = in->hit != 0 ? 1u : 0u;
        prev.was_arrived = g_was_arrived;
        prev.was_rest = g_was_rest;
        prev.touch = g_touch;

        /*
         * 判定一处、结算一处：三个沿由 ring_result 一次说清，
         * 账由 ring_ledger 一次记完。谁要问"这一拍发生了什么"，都从这里取。
         */
        ring_result(&now, &prev, &res);
        ring_ledger(&res, in->act_mix > 0 ? 1u : 0u,
                    (in->target != (unsigned int)-1 &&
                     in->target < (unsigned int)BP_VOCAB) ? 1u : 0u, &led);

        g_rewards += led.rewards;
        if (led.pulse != 0u)
            g_rw_pulse = led.pulse;
        g_hit_ep += led.hits;

        g_was_arrived = now.arrived;
        g_was_rest = now.rest;
        if (now.touch != 0u)
            g_run++;
        else
            g_run = 0;
        g_touch = now.touch;
    }

    g_steps++;

    {
        char *p = g_trace;
        p = put_flag(p, "lang", 1);
        p = put_flag(p, "mem", 1);
        p = put_flag(p, "npc", 1);
        p = put_flag(p, "act", in->act_mix > 0 ? 1 : 0);
        p = put_flag(p, "inst", 1);
        p = put_flag(p, "src", (int)out->source);
        p = put_flag(p, "mood", (int)out->mood);
        p[-1] = '\0'; /* 退掉最后一个空格当终止符 */
    }
}

/*
 * 一个实例一份 .state：
 *   [头][记忆 MCPK][语言 bp 块][动作 act 块][本能状态]
 * 每段长度都写进头里，装载时逐段核对，尺寸不符直接拒绝。
 * 不做跨宽度迁移——bp 与 act 的布局依赖编译宏，换了宽度那是另一份模型。
 */
struct core_head {
    mem_u32 magic;
    mem_u32 version;
    mem_u32 bytes;
    mem_u32 steps;
    mem_u32 mem_bytes;
    mem_u32 lang_bytes;
    mem_u32 act_bytes;
    mem_u32 inst_bytes;
    mem_u32 crc;
};

static mem_u32 inst_bytes_of(void)
{
    return (mem_u32)(sizeof(struct skill_avoid) + sizeof(mem_u32));
}

/*
 * 装载失败的原因。主干不打印，把原因留成串给调用方读——
 * 不然 host 上只能看到 -1，不知道是哪一段不合。
 */
static const char *g_load_why = "ok";

const char *core_load_why(void) { return g_load_why; }

mem_u32 core_size(void)
{
    return (mem_u32)sizeof(struct core_head) + mem_checkpoint_bytes() +
           bp_size() + act_blob_size() + inst_bytes_of();
}

mem_u32 core_save(void *dst, mem_u32 cap)
{
    struct core_head *h;
    unsigned char *base = (unsigned char *)dst;
    unsigned char *p;
    mem_u32 mem_n;
    mem_u32 lang_n;
    mem_u32 act_n;
    mem_u32 inst_n;
    mem_u32 total;

    if (dst == 0)
        return 0;

    mem_n = mem_checkpoint_bytes();
    lang_n = bp_size();
    act_n = act_blob_size();
    inst_n = inst_bytes_of();
    total = (mem_u32)sizeof(struct core_head) + mem_n + lang_n + act_n + inst_n;
    if (cap < total)
        return 0;

    h = (struct core_head *)dst;
    zero(h, (mem_u32)sizeof *h);
    h->magic = CORE_STATE_MAGIC;
    h->version = CORE_STATE_VERSION;
    h->bytes = total;
    h->steps = g_steps;
    h->mem_bytes = mem_n;
    h->lang_bytes = lang_n;
    h->act_bytes = act_n;
    h->inst_bytes = inst_n;

    p = base + sizeof(struct core_head);

    if (mem_checkpoint(p, mem_n) != mem_n)
        return 0;
    p += mem_n;

    if (bp_get(p, lang_n) != lang_n)
        return 0;
    p += lang_n;

    if (act_blob_get(p, act_n) != act_n)
        return 0;
    p += act_n;

    {
        mem_u32 n = inst_n - (mem_u32)sizeof(mem_u32);
        copy(p, &n, (mem_u32)sizeof n);
        p += sizeof n;
        copy(p, &g_avoid, (mem_u32)sizeof g_avoid);
        p += sizeof g_avoid;
    }

    h->crc = mem_crc32(base + sizeof(struct core_head),
                       total - (mem_u32)sizeof(struct core_head));
    return total;
}

int core_load(const void *src, mem_u32 len)
{
    const struct core_head *h = (const struct core_head *)src;
    const unsigned char *base = (const unsigned char *)src;
    const unsigned char *p;
    mem_u32 total;

    if (src == 0)
        return -1;
    if (len < (mem_u32)sizeof(struct core_head)) {
        g_load_why = "short";
        return -1;
    }
    if (h->magic != CORE_STATE_MAGIC || h->version != CORE_STATE_VERSION) {
        g_load_why = "magic";
        return -1;
    }

    total = (mem_u32)sizeof(struct core_head) + h->mem_bytes + h->lang_bytes +
            h->act_bytes + h->inst_bytes;
    if (h->bytes != total || total != len) {
        g_load_why = "length";
        return -1;
    }
    if (h->inst_bytes != inst_bytes_of()) {
        g_load_why = "inst-size";
        return -1;
    }
    if (h->mem_bytes != mem_checkpoint_bytes() || h->lang_bytes != bp_size() ||
        h->act_bytes != act_blob_size()) {
        g_load_why = "segment-size";
        return -1;
    }
    if (mem_crc32(base + sizeof(struct core_head),
                  total - (mem_u32)sizeof(struct core_head)) != h->crc) {
        g_load_why = "crc";
        return -1;
    }

    if (!g_inited)
        core_init();

    p = base + sizeof(struct core_head);

    if (mem_restore(p, h->mem_bytes) != 0) {
        g_load_why = "mem-restore";
        return -1;
    }
    p += h->mem_bytes;

    /*
     * 注意成功约定：memoria 与 bp/act 相反。
     * mem_restore 返回 0 成功；bp_set / act_blob_set 返回 1 成功。
     * 这是三个核各自长出来的约定，收口在 core 这一层，不再往下传染。
     */
    if (bp_set(p, h->lang_bytes) != 1) {
        g_load_why = "lang-set";
        return -1;
    }
    p += h->lang_bytes;

    if (act_blob_set(p, h->act_bytes) != 1) {
        g_load_why = "act-set";
        return -1;
    }
    p += h->act_bytes;

    {
        mem_u32 n = 0;
        copy(&n, p, (mem_u32)sizeof n);
        p += sizeof n;
        if (n != (mem_u32)sizeof(struct skill_avoid)) {
            g_load_why = "inst-len";
            return -1;
        }
        copy(&g_avoid, p, (mem_u32)sizeof g_avoid);
    }

    g_steps = h->steps;
    g_load_why = "ok";
    return 0;
}
