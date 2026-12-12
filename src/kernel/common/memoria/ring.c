#include "ring.h"

#include "project_math.h"
#include "score_predict.h"
#include "base_learn.h"
#include "think.h"
#include "lang.h"

/*
 * 学习参数的单例。整份定义在 mem_learn.h，默认值在 mem_learn_default。
 * 只在第一次 mem_init 时铺一次：之后训练改过的数不能被下一次 mem_init
 * 抹回默认，否则"学到的学习能力"在每次重启时归零。
 */
struct mem_learn mem_lr;
static int learn_ready = 0;

/*
 * One chain unit, three subnets, three processors each -- the shape memora
 * trains offline, fixed point and statically allocated.
 *
 * The three strata slots are used as time layers instead of the offline
 * model's three units: slot 0 is the newest thought, slot 1 the one before it,
 * and the promotion/deep-repair rules are unchanged.  With MEM_UNITS == 1 this
 * is what makes the memory do the work the extra units do offline.
 */

#define MEM_RES (MEM_FX_ONE / 10)     /* 0.1 */
#define MEM_THIRD 21845               /* 1/3 */
#define MEM_DENSITY_EDGE 19661        /* 0.3 */
#define MEM_EPS 1                     /* ~1.5e-5, Q16.16 smallest useful */

/* Habituation: one second at 10 Hz, and a sustained channel keeps half of its
 * apparent magnitude.  Fast enough to see, slow enough not to chase noise. */
/* 下面这些数的默认值都在 mem_learn.h 里，是字段不是常量。宏留着名字，
 * 是为了让用它的人不用改一行：值从 mem_lr 取，训练改一处，全场生效。 */
#define MEM_ADAPT_RATE ((mem_fx)mem_lr.adapt_rate)
#define MEM_ADAPT_GAIN ((mem_fx)mem_lr.adapt_gain)

/* Readout Hebbian: tiny per step, gated on novelty, rows held at prior L1. */
#define MEM_HEBB_LR ((mem_fx)mem_lr.hebb_lr)
#define MEM_HEBB_GATE ((mem_fx)mem_lr.hebb_gate)
#define MEM_HEBB_CAP ((mem_fx)mem_lr.hebb_cap)

/* Homeostatic pull back toward the structural prior.  It runs once every
 * pull_every steps at pull_step, which averages to 1/2048 per step (~3.5 min
 * at 10 Hz): doing it every step at 1/2048 would truncate to zero in Q16.16,
 * because a typical prior weight is only ~1/50 of a unit.  Learning wins in
 * the short term, the prior wins in the long term, so a habit that keeps being
 * reinforced survives, an unreinforced one fades, and drift settles instead of
 * walking to the cap. */
#define MEM_PULL_EVERY ((mem_u32)mem_lr.pull_every)
#define MEM_PULL_STEP ((mem_fx)mem_lr.pull_step)

enum subnet_order {
    ORDER_VKQ = 0,
    ORDER_QVK = 1,
    ORDER_KQV = 2
};

struct mem_state {
    mem_fx q[MEM_DEPTHS][MEM_SLOTS][MEM_DIM];
    mem_fx k[MEM_DEPTHS][MEM_SLOTS][MEM_DIM];
    mem_fx v[MEM_DEPTHS][MEM_SLOTS][3][MEM_DIM];
    mem_fx energy[MEM_DEPTHS][MEM_SLOTS];
    mem_u32 stamp[MEM_DEPTHS][MEM_SLOTS];
    mem_fx osc_x;
    mem_fx osc_y;
    mem_fx drives[MEM_DRIVES];
    mem_u32 steps;
    struct mem_report report;

    /* Forward scratch.  Static on purpose: the kernel thread stack is 4 KiB
     * and this core is single-instance by design. */
    mem_fx h[MEM_DIM];
    mem_fx q0[MEM_DIM];
    mem_fx k0[MEM_DIM];
    mem_fx v0[MEM_DIM];
    mem_fx q1[MEM_DIM];
    mem_fx k1[MEM_DIM];
    mem_fx v1[MEM_DIM];
    mem_fx qm[MEM_DIM];
    mem_fx km[MEM_DIM];
    mem_fx vm[MEM_DIM];
    mem_fx qf[MEM_DIM];
    mem_fx kf[MEM_DIM];
    mem_fx vf[MEM_DIM];

    /* Synaptic adapters: one per embedding channel, the substrate of
     * habituation.  Zero means "nothing has repeated yet". */
    mem_fx adapt[MEM_DIM];
    mem_fx he[MEM_DIM];        /* embed digested by the adapters */
};

/*
 * 权重体是全核最大的一块状态，462 KiB。
 *
 * 内核用分片机装它：编译时给 MEM_W_DYNAMIC，这里就只剩一个指针，
 * 由 mem_attach 指到自己的堆上，访问走缺页按片兑现。host 测试和
 * 不开这个宏的链接方式仍然落在静态区，行为完全一致。
 */
#ifdef MEM_W_DYNAMIC
static struct mem_weights *mem_w;

void mem_attach(void *arena, mem_u32 bytes)
{
    if (arena != 0 && bytes >= (mem_u32)sizeof(struct mem_weights))
        mem_w = (struct mem_weights *)arena;
}
#else
static struct mem_weights mem_w_store;
static struct mem_weights *mem_w = &mem_w_store;

void mem_attach(void *arena, mem_u32 bytes)
{
    if (arena != 0 && bytes >= (mem_u32)sizeof(struct mem_weights))
        mem_w = (struct mem_weights *)arena;
    else
        mem_w = &mem_w_store;
}
#endif
static struct mem_state mem_st;
static int mem_ready;


/* The readout as the structural prior left it: L1 per row (the sensitivity the
 * Hebbian rule must preserve) plus a copy for the drift reading. */
static mem_fx mem_out_ref[MEM_DRIVES][MEM_DIM];
static mem_fx mem_out_l1[MEM_DRIVES];

static struct mem_plasticity mem_pl = {
    0u,     /* on: frozen until a caller says otherwise */
    0u,     /* hebb_steps */
    0,      /* habituation */
    0,      /* novelty */
    0       /* drift */
};

/* Deterministic structural prior: same numbers on every boot and in every
 * host test.  No dataset is involved; see the README for why that is the
 * correct meaning of "no training". */
static mem_u32 prior_state = 0x9E3779B9u;

static mem_u32 prior_next(void)
{
    mem_u32 x = prior_state;

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    prior_state = x;
    return x;
}

static mem_fx prior_sym(mem_fx scale)
{
    mem_i32 r = (mem_i32)((prior_next() >> 8) & 0xFFFFu);

    return (mem_fx)(((mem_i64)(r - 32768) * (mem_i64)scale) >> 15);
}

static mem_fx prior_scale(unsigned int fan)
{
    if (fan == 0)
        return MEM_FX_ONE / 2;
    return mem_div(32768, mem_sqrt((mem_fx)((mem_u32)fan << MEM_FX_BITS)));
}

/* Own byte loop: the module must build freestanding, without libc. */
static void memset_unit(struct mem_unit_w *u)
{
    unsigned char *p = (unsigned char *)u;
    mem_u32 i;

    for (i = 0; i < (mem_u32)sizeof(*u); i++)
        p[i] = 0;
}

static void prior_fill(mem_fx *w, unsigned int n, unsigned int fan)
{
    mem_fx scale = prior_scale(fan);
    unsigned int i;

    for (i = 0; i < n; i++)
        w[i] = prior_sym(scale);
}

void mem_weights_init(struct mem_weights *w)
{
    /*
     * 只把疲劳那一行的负荷权重留原样：它的主通路不走这张表，走下面第 8
     * 步的直连残差（融合层会把通道顺序混掉，身体信号不能靠它）。
     */
    static const signed short drive_prior[MEM_DRIVES][12] = {
        /* channel, weight in 1/100: link, audio, rate, disk, error, churn */
        {  2, 12,  3,  0,  4, 12,  9, 10, 10,  8, 0, 0 }, /* arousal */
        {  6, 12,  7, 10,  9, 10,  4, -4, 0, 0, 0, 0 },   /* fatigue */
        {  4, 12,  9, -8, 10, -6,  1, -5, 0, 0, 0, 0 },   /* focus */
        { 10, 12,  8,  8, 0, 0, 0, 0, 0, 0, 0, 0 },       /* curiosity */
        {  9, 12, 10, 10, 0, 0, 0, 0, 0, 0, 0, 0 },       /* caution */
        {  2, 12,  3, 10, 0, 0, 0, 0, 0, 0, 0, 0 },       /* social */
        {  1, -10, 9, -8, 0, 0, 0, 0, 0, 0, 0, 0 },       /* energy */
        {  0, 12, 10, -10, 0, 0, 0, 0, 0, 0, 0, 0 }       /* boredom */
    };
    unsigned int d;
    unsigned int i;
    unsigned int j;

    prior_state = 0x9E3779B9u;

    prior_fill(&w->in_w[0][0], MEM_DIM * MEM_IN_WIDTH, MEM_IN_WIDTH);
    /* The embedding starts as a pass-through of the kernel channels so the
     * drive priors below act on something meaningful from the first step. */
    for (i = 0; i < MEM_DIM && i < MEM_IN_EXT; i++)
        w->in_w[i][i] = MEM_FX_ONE;
    /* The oscillator enters the embedding with a fixed alternating sign, so
     * the core keeps a slow rhythm even when every sensor is flat. */
    for (i = 0; i < MEM_DIM; i++) {
        w->in_w[i][MEM_IN_EXT] = (i % 2u) ? -16384 : 16384;
        w->in_w[i][MEM_IN_EXT + 1] = (i % 2u) ? 8192 : -8192;
    }
    for (i = 0; i < MEM_DIM; i++)
        w->in_b[i] = 0;

    for (i = 0; i < 3; i++) {
        for (j = 0; j < MEM_DIM; j++)
            w->gate[i][j] = MEM_FX_ONE;
    }

    prior_fill(&w->q1_w[0][0], MEM_DIM * MEM_DIM, MEM_DIM);
    prior_fill(&w->q2_w[0][0], MEM_DIM * MEM_DIM, MEM_DIM);
    prior_fill(&w->k_w[0][0], MEM_DIM * MEM_DIM, MEM_DIM);
    prior_fill(&w->v1_w[0][0], MEM_DIM * MEM_DIM, MEM_DIM);
    prior_fill(&w->v2_w[0][0], MEM_DIM * MEM_DIM, MEM_DIM);
    for (i = 0; i < MEM_DIM; i++) {
        w->q1_b[i] = 0;
        w->q2_b[i] = 0;
        w->k_b[i] = 0;
        w->v1_b[i] = 0;
        w->v2_b[i] = 0;
    }

    /* Units beyond the first start empty; growth copies unit 0 into them. */
    for (i = 0; i < MEM_UNITS_MAX; i++) {
        memset_unit(&w->unit[i]);
        w->unit[i].unit_w[0] = MEM_FX_ONE;
        w->unit[i].unit_w[1] = MEM_FX_ONE;
        w->unit[i].unit_w[2] = MEM_FX_ONE + MEM_FX_ONE / 2; /* 1.5 */
        w->unit[i].fuse[0] = MEM_FX_ONE;
        w->unit[i].fuse[1] = MEM_FX_ONE;
        w->unit[i].fuse[2] = MEM_FX_ONE;
        w->unit[i].order[0] = ORDER_VKQ;
        w->unit[i].order[1] = ORDER_QVK;
        w->unit[i].order[2] = ORDER_KQV;
    }

    for (i = 0; i < MEM_SUBNETS; i++) {
        for (j = 0; j < 3; j++) {
            struct mem_processor_w *p = &w->unit[0].proc[i][j];
            unsigned int o;

            prior_fill(&p->w1[0][0], MEM_HID * MEM_DIM * 3, MEM_DIM * 3);
            prior_fill(p->b1, MEM_HID, MEM_HID);
            /* w2 rows are MEM_HID_MAX wide, so fill row by row. */
            for (o = 0; o < MEM_DIM; o++)
                prior_fill(&p->w2[o][0], MEM_HID, MEM_HID);
            prior_fill(p->b2, MEM_DIM, MEM_DIM);
        }
    }

    w->units = MEM_UNITS;
    w->hid = MEM_HID;
    w->subnet_res = MEM_RES;
    w->unit_res = MEM_RES;

    for (i = 0; i < 3; i++) {
        prior_fill(&w->tri_w[i][0][0], MEM_DIM * MEM_DIM, MEM_DIM);
        prior_fill(w->tri_b[i], MEM_DIM, MEM_DIM);
    }
    w->tri_gate[0] = 32768; /* 0.5 */
    w->tri_gate[1] = 19661; /* 0.3 */
    w->tri_gate[2] = 13107; /* 0.2 */

    prior_fill(&w->out_w[0][0], MEM_DRIVES * MEM_DIM, MEM_DIM);
    for (d = 0; d < MEM_DRIVES; d++) {
        w->out_b[d] = 0;
        /* Priors are small so the chain still has room to move the drive. */
        for (i = 0; i < 6; i++) {
            unsigned int ch = (unsigned int)drive_prior[d][i * 2];
            mem_fx weight = (mem_fx)((mem_i32)drive_prior[d][i * 2 + 1] * 1200);

            if (ch < MEM_DIM)
                w->out_w[d][ch] = weight;
        }
    }
    /*
     * 疲劳那一路的零点：负荷两成时约 0.45（清醒），满负荷约 0.7（累），
     * 中间那段才是真累了。这个偏置配合下面的负荷直连一起用。
     */
    w->out_b[MEM_DRIVE_FATIGUE] = (mem_fx)18350;   /* 0.28 */

    /* 预测头从"什么都不预测"起步：偏置 0.5，权重全零。第一步就有误差可
     * 学，不需要等 kernal 自己飘起来。 */
    for (i = 0; i < MEM_PRED_TARGETS; i++) {
        for (j = 0; j < MEM_PRED_IN; j++)
            w->predict.w[i][j] = 0;
        w->predict.w[i][MEM_PRED_IN - 1] = MEM_FX_ONE / 2;
        w->predict.pred[i] = MEM_FX_ONE / 2;
        w->predict.err[i] = 0;
        w->predict.gain[i] = 0;
    }
    for (i = 0; i < MEM_PRED_IN; i++)
        w->predict.x_prev[i] = 0;
    w->predict.steps = 0;
    w->predict.trained = 0;
    w->predict.primed = 0;
}

/* 线性层只有一份实现（project_math.c 的 mem_linear），这里只补 Q16.16 的位数。 */
static void mat_vec(mem_fx *out, const mem_fx *w, const mem_fx *b,
                    const mem_fx *x, unsigned int n_out, unsigned int n_in)
{
    mem_linear(out, w, b, x, (mem_u32)n_out, (mem_u32)n_in, MEM_FX_BITS);
}

static void gated_mix(mem_fx *out, const mem_fx *x, const mem_fx *t,
                      const mem_fx *gate)
{
    unsigned int i;

    for (i = 0; i < MEM_DIM; i++) {
        mem_fx g = mem_sigmoid(gate[i]);

        out[i] = mem_add(mem_mul(x[i], g), mem_mul(t[i], MEM_FX_ONE - g));
    }
}

static void valve_run(const mem_fx *q, const mem_fx *k, const mem_fx *v,
                      mem_fx *qo, mem_fx *ko, mem_fx *vo)
{
    mem_fx t[MEM_DIM];
    mem_fx u[MEM_DIM];
    unsigned int i;

    /* Q: two ReLU layers, then a gated mix with the input copy. */
    mat_vec(t, &mem_w->q1_w[0][0], mem_w->q1_b, q, MEM_DIM, MEM_DIM);
    for (i = 0; i < MEM_DIM; i++)
        t[i] = mem_relu(t[i]);
    mat_vec(u, &mem_w->q2_w[0][0], mem_w->q2_b, t, MEM_DIM, MEM_DIM);
    gated_mix(qo, q, u, mem_w->gate[0]);

    /* K: a single tanh projection is enough; the gate still controls it. */
    mat_vec(t, &mem_w->k_w[0][0], mem_w->k_b, k, MEM_DIM, MEM_DIM);
    for (i = 0; i < MEM_DIM; i++)
        t[i] = mem_tanh(t[i]);
    gated_mix(ko, k, t, mem_w->gate[1]);

    /* V: two tanh layers; V is what later stages depend on most. */
    mat_vec(t, &mem_w->v1_w[0][0], mem_w->v1_b, v, MEM_DIM, MEM_DIM);
    for (i = 0; i < MEM_DIM; i++)
        t[i] = mem_relu(t[i]);
    mat_vec(u, &mem_w->v2_w[0][0], mem_w->v2_b, t, MEM_DIM, MEM_DIM);
    for (i = 0; i < MEM_DIM; i++)
        u[i] = mem_tanh(u[i]);
    gated_mix(vo, v, u, mem_w->gate[2]);
}

static void processor_run(const struct mem_processor_w *p, const mem_fx *qv,
                          const mem_fx *kv, const mem_fx *vv, mem_fx *out,
                          unsigned int hid)
{
    mem_fx cat[MEM_DIM * 3];
    mem_fx hid_v[MEM_HID_MAX];
    unsigned int i;
    unsigned int j;

    for (i = 0; i < MEM_DIM; i++) {
        cat[i] = qv[i];
        cat[MEM_DIM + i] = kv[i];
        cat[MEM_DIM * 2 + i] = vv[i];
    }

    /* w2's stride is MEM_HID_MAX, so both projections use explicit strides
     * instead of mat_vec: the active width, not the arena width, is what the
     * arithmetic walks. */
    for (j = 0; j < hid; j++) {
        mem_i64 acc = (mem_i64)p->b1[j];

        for (i = 0; i < MEM_DIM * 3; i++)
            acc += mem_mul64(p->w1[j][i], cat[i]);
        hid_v[j] = (mem_fx)mem_sat(acc);
    }
    mem_rms_norm(hid_v, hid, MEM_EPS);
    for (j = 0; j < hid; j++)
        hid_v[j] = mem_gelu(hid_v[j]);

    for (i = 0; i < MEM_DIM; i++) {
        mem_i64 acc = (mem_i64)p->b2[i];

        for (j = 0; j < hid; j++)
            acc += mem_mul64(p->w2[i][j], hid_v[j]);
        out[i] = (mem_fx)mem_sat(acc);
    }
    mem_rms_norm(out, MEM_DIM, MEM_EPS);
}

/*
 * A subnet runs three processors in a fixed order, each seeing the tensor the
 * previous one wrote.  The three orders are the offline model's: V->K->Q,
 * Q->V->K, K->Q->V.
 */
static void subnet_run(unsigned int order, const struct mem_processor_w *p,
                       const mem_fx *q, const mem_fx *k, const mem_fx *v,
                       mem_fx *qo, mem_fx *ko, mem_fx *vo, unsigned int hid)
{
    mem_fx a[MEM_DIM];
    mem_fx b[MEM_DIM];
    mem_fx c[MEM_DIM];
    mem_fx t[MEM_DIM];
    unsigned int i;

    for (i = 0; i < MEM_DIM; i++) {
        a[i] = q[i];
        b[i] = k[i];
        c[i] = v[i];
    }

    if (order == ORDER_VKQ) {
        processor_run(&p[0], a, b, c, t, hid);
        for (i = 0; i < MEM_DIM; i++)
            c[i] = mem_add(c[i], mem_mul(mem_w->subnet_res, t[i]));
        processor_run(&p[1], a, b, c, t, hid);
        for (i = 0; i < MEM_DIM; i++)
            b[i] = mem_add(b[i], mem_mul(mem_w->subnet_res, t[i]));
        processor_run(&p[2], a, b, c, t, hid);
        for (i = 0; i < MEM_DIM; i++)
            a[i] = mem_add(a[i], mem_mul(mem_w->subnet_res, t[i]));
    } else if (order == ORDER_QVK) {
        processor_run(&p[0], a, b, c, t, hid);
        for (i = 0; i < MEM_DIM; i++)
            a[i] = mem_add(a[i], mem_mul(mem_w->subnet_res, t[i]));
        processor_run(&p[1], a, b, c, t, hid);
        for (i = 0; i < MEM_DIM; i++)
            c[i] = mem_add(c[i], mem_mul(mem_w->subnet_res, t[i]));
        processor_run(&p[2], a, b, c, t, hid);
        for (i = 0; i < MEM_DIM; i++)
            b[i] = mem_add(b[i], mem_mul(mem_w->subnet_res, t[i]));
    } else {
        /* K -> Q -> V; the third stage reads q_new, k_new and original v. */
        processor_run(&p[0], a, b, c, t, hid);
        for (i = 0; i < MEM_DIM; i++)
            b[i] = mem_add(b[i], mem_mul(mem_w->subnet_res, t[i]));
        processor_run(&p[1], a, b, c, t, hid);
        for (i = 0; i < MEM_DIM; i++)
            a[i] = mem_add(a[i], mem_mul(mem_w->subnet_res, t[i]));
        processor_run(&p[2], a, b, c, t, hid);
        for (i = 0; i < MEM_DIM; i++)
            c[i] = mem_add(c[i], mem_mul(mem_w->subnet_res, t[i]));
    }

    for (i = 0; i < MEM_DIM; i++) {
        qo[i] = a[i];
        ko[i] = b[i];
        vo[i] = c[i];
    }
}

static void chain_run(unsigned int u, const mem_fx *q, const mem_fx *k,
                      const mem_fx *v, mem_fx *qo, mem_fx *ko, mem_fx *vo)
{
    const struct mem_unit_w *uw = &mem_w->unit[u];
    mem_fx q1[MEM_DIM];
    mem_fx k1[MEM_DIM];
    mem_fx v1[MEM_DIM];
    mem_fx q2[MEM_DIM];
    mem_fx k2[MEM_DIM];
    mem_fx v2[MEM_DIM];
    mem_fx q3[MEM_DIM];
    mem_fx k3[MEM_DIM];
    mem_fx v3[MEM_DIM];
    unsigned int i;

    subnet_run(uw->order[0], &uw->proc[0][0], q, k, v, q1, k1, v1, mem_w->hid);
    subnet_run(uw->order[1], &uw->proc[1][0], q1, k1, v1, q2, k2, v2, mem_w->hid);
    subnet_run(uw->order[2], &uw->proc[2][0], q2, k2, v2, q3, k3, v3, mem_w->hid);

    /* V is the dominant output; Q and K stay close to their residual. */
    for (i = 0; i < MEM_DIM; i++) {
        qo[i] = mem_add(mem_mul(q3[i], uw->unit_w[0]),
                        mem_mul(q[i], mem_w->unit_res));
        ko[i] = mem_add(mem_mul(k3[i], uw->unit_w[1]),
                        mem_mul(k[i], mem_w->unit_res));
        vo[i] = mem_add(mem_mul(v3[i], uw->unit_w[2]),
                        mem_mul(v[i], mem_w->unit_res));
    }
}

static mem_fx cos_share(mem_fx dot, mem_fx na, mem_fx nb)
{
    mem_fx den = mem_mul(na, nb);

    if (den <= 0)
        return 0;
    return mem_div(dot, den);
}

/*
 * Tri-balancer: measure how evenly the three branches share magnitude, then
 * rebalance.  Q/K similarity decides how strongly V is regenerated from V
 * itself; a static blend keeps part of the input untouched.
 */
static mem_fx tri_balance(mem_fx *q, mem_fx *k, mem_fx *v)
{
    mem_fx qin[MEM_DIM];
    mem_fx kin[MEM_DIM];
    mem_fx vin[MEM_DIM];
    mem_fx qn[MEM_DIM];
    mem_fx kn[MEM_DIM];
    mem_fx vbal[MEM_DIM];
    mem_fx vgen[MEM_DIM];
    mem_fx t[MEM_DIM];
    mem_fx qnorm;
    mem_fx knorm;
    mem_fx vnorm;
    mem_fx total;
    mem_fx density;
    mem_fx mr;
    mem_fx dot = 0;
    mem_fx vw;
    mem_fx qkw;
    mem_fx sf;
    mem_fx vmean = 0;
    mem_fx scale;
    unsigned int i;

    for (i = 0; i < MEM_DIM; i++) {
        qin[i] = q[i];
        kin[i] = k[i];
        vin[i] = v[i];
    }

    qnorm = mem_norm(q, MEM_DIM);
    knorm = mem_norm(k, MEM_DIM);
    vnorm = mem_norm(v, MEM_DIM);
    total = mem_add(mem_add(qnorm, knorm), vnorm);
    if (total <= 0)
        total = MEM_FX_ONE;

    /* density = 1 - mean(|share - 1/3|) */
    density = MEM_FX_ONE;
    density = mem_sub(density, mem_div(mem_abs(mem_sub(mem_div(qnorm, total), MEM_THIRD)), mem_from_int(3)));
    density = mem_sub(density, mem_div(mem_abs(mem_sub(mem_div(knorm, total), MEM_THIRD)), mem_from_int(3)));
    density = mem_sub(density, mem_div(mem_abs(mem_sub(mem_div(vnorm, total), MEM_THIRD)), mem_from_int(3)));
    density = mem_clamp(density, 0, MEM_FX_ONE);

    for (i = 0; i < MEM_DIM; i++) {
        if (qnorm > 0)
            qn[i] = mem_div(q[i], qnorm);
        else
            qn[i] = 0;
        if (knorm > 0)
            kn[i] = mem_div(k[i], knorm);
        else
            kn[i] = 0;
        dot = mem_add(dot, mem_mul(qn[i], kn[i]));
    }
    mr = mem_tanh(dot);

    /* V path: generate, transform, keep 70% of the original V. */
    vw = mem_sigmoid(mem_w->tri_gate[1]);
    for (i = 0; i < MEM_DIM; i++)
        vgen[i] = mem_mul(v[i], mem_add(MEM_FX_ONE, mem_mul(mr, vw)));
    mat_vec(t, &mem_w->tri_w[2][0][0], mem_w->tri_b[2], vgen, MEM_DIM, MEM_DIM);
    for (i = 0; i < MEM_DIM; i++)
        vbal[i] = mem_add(mem_mul(v[i], 45875), mem_mul(t[i], 19661)); /* 0.7/0.3 */

    /* Q/K path: mix each with the average of V and the other branch. */
    qkw = mem_sigmoid(mem_w->tri_gate[0]);
    for (i = 0; i < MEM_DIM; i++)
        t[i] = mem_div(mem_add(vbal[i], k[i]), mem_from_int(2));
    {
        mem_fx tmp[MEM_DIM];

        mat_vec(tmp, &mem_w->tri_w[0][0][0], mem_w->tri_b[0], t, MEM_DIM, MEM_DIM);
        for (i = 0; i < MEM_DIM; i++)
            q[i] = mem_add(mem_mul(qkw, q[i]),
                           mem_mul(MEM_FX_ONE - qkw, tmp[i]));
    }
    for (i = 0; i < MEM_DIM; i++)
        t[i] = mem_div(mem_add(vbal[i], q[i]), mem_from_int(2));
    {
        mem_fx tmp[MEM_DIM];

        mat_vec(tmp, &mem_w->tri_w[1][0][0], mem_w->tri_b[1], t, MEM_DIM, MEM_DIM);
        for (i = 0; i < MEM_DIM; i++)
            k[i] = mem_add(mem_mul(qkw, k[i]),
                           mem_mul(MEM_FX_ONE - qkw, tmp[i]));
    }

    /* Static blend keeps a fixed fraction of the branch input. */
    sf = mem_sigmoid(mem_w->tri_gate[2]);
    for (i = 0; i < MEM_DIM; i++) {
        q[i] = mem_add(mem_mul(sf, q[i]), mem_mul(MEM_FX_ONE - sf, qin[i]));
        k[i] = mem_add(mem_mul(sf, k[i]), mem_mul(MEM_FX_ONE - sf, kin[i]));
        v[i] = mem_add(mem_mul(sf, vbal[i]), mem_mul(MEM_FX_ONE - sf, vin[i]));
        vmean = mem_add(vmean, v[i]);
    }
    vmean = mem_div(vmean, mem_from_int(MEM_DIM));

    /* Soft clamp: one unit must not dominate the next one. */
    if (vmean > mem_from_int(2) || vmean < 19661) {
        mem_fx target = vmean > mem_from_int(2) ? 98304 : 45875; /* 1.5 / 0.7 */

        if (vmean == 0)
            return density;
        scale = mem_div(target, vmean);
        for (i = 0; i < MEM_DIM; i++) {
            q[i] = mem_mul(q[i], scale);
            k[i] = mem_mul(k[i], scale);
            v[i] = mem_mul(v[i], scale);
        }
    }
    return density;
}

static mem_fx density_of(const mem_fx *const *vecs, unsigned int n,
                         mem_fx *norms)
{
    mem_u32 pairs = 0;
    unsigned int i;
    unsigned int j;
    unsigned int d;

    for (i = 0; i < n; i++)
        norms[i] = mem_norm(vecs[i], MEM_DIM);
    for (i = 0; i < n; i++) {
        for (j = i + 1; j < n; j++) {
            mem_fx dot = 0;

            for (d = 0; d < MEM_DIM; d++)
                dot = mem_add(dot, mem_mul(vecs[i][d], vecs[j][d]));
            if (cos_share(dot, norms[i], norms[j]) > MEM_DENSITY_EDGE)
                pairs++;
        }
    }
    if (n == 0)
        return MEM_FX_ONE;
    return (mem_fx)mem_div((mem_fx)(pairs * 2), (mem_fx)((n + 1) * n));
}

static void strata_store(const mem_fx *q, const mem_fx *k, const mem_fx *vm,
                         const mem_fx *v)
{
    unsigned int s;
    unsigned int d;
    unsigned int i;

    /* 1. Linear decay; a slot loses 30% of its energy each step. */
    for (d = 0; d < MEM_DEPTHS; d++) {
        for (s = 0; s < MEM_SLOTS; s++)
            mem_st.energy[d][s] = mem_mul(mem_st.energy[d][s], 45875);
    }

    /* 2. Deep repair: the weakest deep slot takes the middle slot's copy. */
    {
        unsigned int min_s = 0;

        for (s = 1; s < MEM_SLOTS; s++) {
            if (mem_st.energy[2][s] < mem_st.energy[2][min_s])
                min_s = s;
        }
        if (mem_st.energy[2][min_s] < 6554 && mem_st.energy[1][min_s] > 6554) {
            for (i = 0; i < MEM_DIM; i++) {
                mem_st.q[2][min_s][i] = mem_st.q[1][min_s][i];
                mem_st.k[2][min_s][i] = mem_st.k[1][min_s][i];
                mem_st.v[2][min_s][0][i] = mem_st.v[1][min_s][0][i];
                mem_st.v[2][min_s][1][i] = mem_st.v[1][min_s][1][i];
                mem_st.v[2][min_s][2][i] = mem_st.v[1][min_s][2][i];
            }
            mem_st.energy[2][min_s] = mem_mul(mem_st.energy[1][min_s], 58982);
            mem_st.stamp[2][min_s] = mem_st.steps;
        }
    }

    /* 3. Middle takes the newest for slots that are still alive. */
    for (s = 0; s < MEM_SLOTS; s++) {
        if (mem_st.energy[0][s] > 6554) {
            for (i = 0; i < MEM_DIM; i++) {
                mem_st.q[1][s][i] = mem_st.q[0][s][i];
                mem_st.k[1][s][i] = mem_st.k[0][s][i];
                mem_st.v[1][s][0][i] = mem_st.v[0][s][0][i];
                mem_st.v[1][s][1][i] = mem_st.v[0][s][1][i];
                mem_st.v[1][s][2][i] = mem_st.v[0][s][2][i];
            }
            mem_st.energy[1][s] = mem_mul(mem_st.energy[0][s], 58982);
            mem_st.stamp[1][s] = mem_st.steps;
        }
    }

    /* 4. Rotate the newest layer: slot 2 <- 1 <- 0, then write 0. */
    for (s = MEM_SLOTS - 1; s > 0; s--) {
        for (i = 0; i < MEM_DIM; i++) {
            mem_st.q[0][s][i] = mem_st.q[0][s - 1][i];
            mem_st.k[0][s][i] = mem_st.k[0][s - 1][i];
            mem_st.v[0][s][0][i] = mem_st.v[0][s - 1][0][i];
            mem_st.v[0][s][1][i] = mem_st.v[0][s - 1][1][i];
            mem_st.v[0][s][2][i] = mem_st.v[0][s - 1][2][i];
        }
        mem_st.energy[0][s] = mem_st.energy[0][s - 1];
        mem_st.stamp[0][s] = mem_st.stamp[0][s - 1];
    }

    {
        const mem_fx *vecs[5];
        mem_fx norms[5];
        mem_fx mid[MEM_DIM];

        for (i = 0; i < MEM_DIM; i++) {
            mem_st.q[0][0][i] = q[i];
            mem_st.k[0][0][i] = k[i];
            mem_st.v[0][0][0][i] = vm[i];
            mem_st.v[0][0][1][i] = mem_div(mem_add(vm[i], mem_mul(v[i], 45875)), 111411); /* /1.7 */
            mem_st.v[0][0][2][i] = v[i];
            mid[i] = mem_st.v[0][0][1][i];
        }
        vecs[0] = q;
        vecs[1] = k;
        vecs[2] = vm;
        vecs[3] = mid;
        vecs[4] = v;
        mem_st.energy[0][0] = density_of(vecs, 5, norms);
        mem_st.stamp[0][0] = mem_st.steps;
    }
}

static mem_fx energy_mean(unsigned int depth)
{
    mem_i64 sum = 0;
    unsigned int s;

    for (s = 0; s < MEM_SLOTS; s++)
        sum += mem_st.energy[depth][s];
    return (mem_fx)mem_div64(sum, MEM_SLOTS);
}

void mem_reset(void)
{
    unsigned int d;
    unsigned int s;
    unsigned int i;

    for (d = 0; d < MEM_DEPTHS; d++) {
        for (s = 0; s < MEM_SLOTS; s++) {
            for (i = 0; i < MEM_DIM; i++) {
                mem_st.q[d][s][i] = 0;
                mem_st.k[d][s][i] = 0;
                mem_st.v[d][s][0][i] = 0;
                mem_st.v[d][s][1][i] = 0;
                mem_st.v[d][s][2][i] = 0;
            }
            mem_st.energy[d][s] = MEM_FX_ONE;
            mem_st.stamp[d][s] = 0;
        }
    }
    for (i = 0; i < MEM_DIM; i++) {
        mem_st.adapt[i] = 0;
        mem_st.he[i] = 0;
    }
    mem_pl.hebb_steps = 0;
    mem_pl.habituation = 0;
    mem_pl.novelty = 0;
    mem_pl.drift = 0;
    mem_st.osc_x = MEM_FX_ONE;
    mem_st.osc_y = 0;
    mem_st.steps = 0;
    for (i = 0; i < MEM_DRIVES; i++) {
        mem_st.drives[i] = MEM_FX_ONE / 2;
        mem_st.report.drives[i] = MEM_FX_ONE / 2;
    }
    mem_st.report.density = 0;
    for (d = 0; d < MEM_DEPTHS; d++)
        mem_st.report.energy[d] = MEM_FX_ONE;
    mem_st.report.q_mean = 0;
    mem_st.report.v_mean = 0;
    mem_st.report.steps = 0;
}

static void readout_capture(void)
{
    unsigned int d;
    unsigned int i;

    for (d = 0; d < MEM_DRIVES; d++) {
        mem_i64 l1 = 0;

        for (i = 0; i < MEM_DIM; i++) {
            mem_out_ref[d][i] = mem_w->out_w[d][i];
            l1 += mem_abs(mem_w->out_w[d][i]);
        }
        if (l1 <= 0)
            l1 = MEM_FX_ONE;
        mem_out_l1[d] = (mem_fx)l1;
    }
}

void mem_init(void)
{
    /* 学习参数只在第一次铺默认。读档时 mem_restore 会把文件里的那段盖
     * 上来；之后再调 mem_init 也不许把训练改过的数抹回去。 */
    if (!learn_ready) {
        mem_learn_default(&mem_lr);
        learn_ready = 1;
    }
    mem_weights_init(mem_w);
    readout_capture();
    mem_reset();
    mem_ready = 1;
}

const struct mem_weights *mem_weights_get(void)
{
    return mem_w;
}

mem_u32 mem_weights_bytes(void)
{
    return (mem_u32)sizeof(struct mem_weights);
}

mem_u32 mem_units(void)
{
    return mem_w->units;
}

mem_u32 mem_units_max(void)
{
    return MEM_UNITS_MAX;
}

/*
 * Growth, function preserving at birth.  The newcomer is a copy of unit 0 whose
 * subnet order is rotated one notch and whose processor weights carry a 3%
 * nudge, and it enters the blend with a 2% share.  So the fused branch moves by
 * about 0.02 * (twin - unit0): small on the first step, yet the readout now
 * sees a decorrelated view of the same kernel truth and can grow into it with
 * the plasticity it already has.  Nothing is re-learned, nothing is thrown
 * away: the old unit keeps its exact weights and most of the share.
 */
#define MEM_GROW_FUSE 655       /* 1% share for the new unit */
#define MEM_GROW_NUDGE 1024     /* 1/64 of full scale on copied weights */

int mem_grow_unit(void)
{
    struct mem_unit_w *nu;
    unsigned int s;
    unsigned int p;
    unsigned int i;

    if (!mem_ready)
        mem_init();
    if (mem_w->units >= MEM_UNITS_MAX)
        return -1;

    nu = &mem_w->unit[mem_w->units];
    *nu = mem_w->unit[0];

    for (i = 0; i < MEM_SUBNETS; i++) {
        unsigned int o = (unsigned int)mem_w->unit[0].order[i];

        nu->order[i] = (mem_u8)((o + 1u) % MEM_SUBNETS);
    }
    for (s = 0; s < MEM_SUBNETS; s++) {
        for (p = 0; p < 3; p++) {
            struct mem_processor_w *pr = &nu->proc[s][p];
            mem_fx *pw1 = &pr->w1[0][0];
            unsigned int n;
            unsigned int o;

            for (n = 0; n < mem_w->hid * MEM_DIM * 3; n++)
                pw1[n] = mem_add(pw1[n], prior_sym(MEM_GROW_NUDGE));
            for (o = 0; o < MEM_DIM; o++)
                for (n = 0; n < mem_w->hid; n++)
                    pr->w2[o][n] = mem_add(pr->w2[o][n],
                                           prior_sym(MEM_GROW_NUDGE));
        }
    }

    /* Shares are normalised by their sum at run time, so leaving the others at
     * 1.0 already puts the newcomer at 0.02 / (units + 0.02). */
    nu->fuse[0] = MEM_GROW_FUSE;
    nu->fuse[1] = MEM_GROW_FUSE;
    nu->fuse[2] = MEM_GROW_FUSE;

    mem_w->units++;
    return (int)mem_w->units;
}

const struct mem_report *mem_last_report(void)
{
    return &mem_st.report;
}

mem_u32 mem_hid(void)
{
    return mem_w->hid;
}

mem_u32 mem_hid_max(void)
{
    return MEM_HID_MAX;
}

/*
 * Width growth, exact at birth.  The hidden block is doubled: every row is
 * duplicated, and the new output columns of w2 stay at zero.  Two things make
 * this the identity rather than an approximation:
 *
 *   - the duplicated rows have the same activations as their originals, so the
 *     sum of squares doubles and the count doubles, leaving the RMS divisor
 *     (mean over width) on the same value - the normalised values are
 *     unchanged, and only the eps=1 term in the sqrt shifts them by ~1e-5;
 *   - w2's new columns are zero, so the duplicates contribute exactly nothing
 *     to the processor output.
 *
 * So the widened core computes the old function, and only then has twice the
 * hidden room to grow into.  The duplicates exist so unit level plasticity
 * (next step) has something to pull apart.
 */
int mem_widen_hidden(void)
{
    unsigned int u;
    unsigned int s;
    unsigned int p;
    unsigned int o;
    unsigned int j;
    unsigned int base;

    if (!mem_ready)
        mem_init();
    base = mem_w->hid;
    if (base >= MEM_HID_MAX || base * 2u > MEM_HID_MAX)
        return -1;

    for (u = 0; u < MEM_UNITS_MAX; u++) {
        for (s = 0; s < MEM_SUBNETS; s++) {
            for (p = 0; p < 3; p++) {
                struct mem_processor_w *pr = &mem_w->unit[u].proc[s][p];

                for (j = base; j < base * 2u; j++) {
                    unsigned int src = j - base;

                    for (o = 0; o < MEM_DIM * 3; o++)
                        pr->w1[j][o] = pr->w1[src][o];
                    pr->b1[j] = pr->b1[src];
                }
                for (o = 0; o < MEM_DIM; o++)
                    for (j = base; j < base * 2u; j++)
                        pr->w2[o][j] = 0;
            }
        }
    }

    mem_w->hid = base * 2u;
    return (int)mem_w->hid;
}

const char *mem_drive_name(unsigned int drive)
{
    static const char *names[MEM_DRIVES] = {
        "arousal", "fatigue", "focus", "curiosity",
        "caution", "social", "energy", "boredom"
    };

    return drive < MEM_DRIVES ? names[drive] : "?";
}

/* Drift: how far the readout travelled from its prior, relative to the
 * prior's own mass.  0 = never learned, 1 = fully moved. */
static void drift_measure(void)
{
    unsigned int d;
    unsigned int i;
    mem_i64 moved = 0;
    mem_i64 base = 0;

    for (d = 0; d < MEM_DRIVES; d++) {
        for (i = 0; i < MEM_DIM; i++) {
            moved += mem_abs(mem_sub(mem_w->out_w[d][i], mem_out_ref[d][i]));
            base += mem_abs(mem_out_ref[d][i]);
        }
    }
    if (base <= 0)
        base = MEM_FX_ONE;
    mem_pl.drift = mem_clamp(mem_div((mem_fx)moved, (mem_fx)base), 0, MEM_FX_ONE);
}

void mem_forget_once(void)
{
    unsigned int i;

    if (!mem_ready)
        mem_init();
    for (i = 0; i < MEM_DIM; i++)
        mem_st.adapt[i] = 0;
    mem_pl.habituation = 0;
    drift_measure();
}

/*
 * 三因子学习：资格迹。
 *
 * Hebbian 那条规则是"现在一起亮的就连一点"，问题是奖励总是晚到——等到
 * 人拍了车，动作早换了好几拍，权重根本不知道是哪一步换来的分。这里按
 * 生物的做法补一条痕：每个权重自己记一段"最近一起亮过多少"，约两秒
 * 的样子衰减；奖励到达时，按痕的深浅一起调，而不是只调当前一拍。
 *
 * 奖励电平走 ch[11]：基线是 1.0，抬起来的部分才算奖励。惩罚以后走错误
 * 压力那条通道，符号一翻就行，这里先把正向的做通。
 */
#define MEM_TRACE_DECAY ((mem_fx)mem_lr.trace_decay)
#define MEM_TRACE_LR ((mem_fx)mem_lr.trace_lr)

static mem_fx hebb_tr[MEM_DRIVES][MEM_DIM];
/* 奖励真的按下过多少次改善：不落盘，只用来核对这条路径通没通。 */
static mem_u32 credit_steps;

mem_u32 mem_credit_steps(void)
{
    return credit_steps;
}

static void credit_update(mem_fx bias)
{
    unsigned int d;
    unsigned int i;
    static mem_u32 last_credit_step;
    /*
     * 奖励是事件，不是电平：余味会持续三十拍，若每拍都按迹调一遍，同一段
     * 迹会被重复记三十次。
     * 但进度是每拍都在的细流，不能按同一个节拍压。所以：高过基线很多的
     * 算事件，二十拍内只记一次；只高一点点的算进度，每拍都记。
     */
    if (!mem_pl.on)
        return;
    if (bias <= MEM_FX_ONE)
        return;
    {
        mem_fx over = mem_sub(bias, MEM_FX_ONE);
        mem_u32 step_now = mem_st.steps;

        if (over > (mem_fx)13107) {          /* 0.20 以上算事件 */
            if (step_now - last_credit_step < 20u)
                return;
            last_credit_step = step_now;
        }
    }

    {
        mem_fx r = mem_sub(bias, MEM_FX_ONE);

        if (r > MEM_FX_ONE / 2)
            r = MEM_FX_ONE / 2;  /* 一次最多算半份，免得一拍把权重顶飞 */
        for (d = 0; d < MEM_DRIVES; d++) {
            mem_fx post = mem_sub(mem_st.drives[d], MEM_FX_ONE / 2);
            mem_i64 l1 = 0;

            if (post == 0)
                post = 1;
            for (i = 0; i < MEM_DIM; i++) {
                mem_fx g = mem_mul(mem_mul(mem_mul(hebb_tr[d][i], r), post),
                                   MEM_TRACE_LR);

                if (g == 0)
                    continue;
                mem_w->out_w[d][i] = mem_clamp(mem_add(mem_w->out_w[d][i], g),
                                               -MEM_HEBB_CAP, MEM_HEBB_CAP);
            }
            /* 和上面一样的道理：学的是方向，不是总量，每行贴回原质量。 */
            for (i = 0; i < MEM_DIM; i++)
                l1 += mem_abs(mem_w->out_w[d][i]);
            if (l1 > 0) {
                mem_fx scale = mem_div(mem_out_l1[d], (mem_fx)l1);

                for (i = 0; i < MEM_DIM; i++)
                    mem_w->out_w[d][i] = mem_mul(mem_w->out_w[d][i], scale);
            }
        }
        credit_steps++;
    }
}

/*
 * Readout Hebbian, novelty gated.  The post term is (drive - rest), so the
 * rule is covariance rather than raw co-activation: a fused state that keeps
 * appearing while a drive sits above rest pulls that channel up, and the
 * opposite pulls it down.  Each row is rescaled to the L1 it had in the
 * structural prior, so learning rotates the readout instead of inflating it,
 * and the per weight cap stops a single channel running away.
 */
static void hebb_update(const mem_fx *he)
{
    unsigned int d;
    unsigned int i;

    /* 迹自己会褪，学不学都褪：它是"刚才"的记性，不是账本。 */
    for (d = 0; d < MEM_DRIVES; d++)
        for (i = 0; i < MEM_DIM; i++)
            hebb_tr[d][i] = mem_mul(hebb_tr[d][i], MEM_TRACE_DECAY);

    if (!mem_pl.on || mem_pl.novelty < MEM_HEBB_GATE)
        return;

    for (d = 0; d < MEM_DRIVES; d++) {
        mem_fx post = mem_sub(mem_st.drives[d], MEM_FX_ONE / 2);
        mem_i64 l1 = 0;

        if (post == 0)
            post = 1;              /* a resting drive still gets a whisper */
        for (i = 0; i < MEM_DIM; i++) {
            mem_fx g = mem_mul(mem_mul(he[i], post), MEM_HEBB_LR);

            hebb_tr[d][i] = mem_add(hebb_tr[d][i], mem_mul(he[i], post));
            mem_w->out_w[d][i] = mem_clamp(mem_add(mem_w->out_w[d][i], g),
                                          -MEM_HEBB_CAP, MEM_HEBB_CAP);
        }
        for (i = 0; i < MEM_DIM; i++)
            l1 += mem_abs(mem_w->out_w[d][i]);
        if (l1 > 0) {
            mem_fx scale = mem_div(mem_out_l1[d], (mem_fx)l1);

            for (i = 0; i < MEM_DIM; i++)
                mem_w->out_w[d][i] = mem_mul(mem_w->out_w[d][i], scale);
        }
    }
    mem_pl.hebb_steps++;

    /* Homeostatic pull: every 64 steps each weight creeps a little back
     * toward the prior, so drift has an equilibrium instead of an unbounded
     * walk.  Done in one lump because per-step creep would truncate away. */
    if ((mem_st.steps % MEM_PULL_EVERY) == 0u) {
        for (d = 0; d < MEM_DRIVES; d++) {
            for (i = 0; i < MEM_DIM; i++) {
                mem_fx back = mem_sub(mem_out_ref[d][i], mem_w->out_w[d][i]);

                mem_w->out_w[d][i] = mem_add(mem_w->out_w[d][i],
                                            mem_mul(back, MEM_PULL_STEP));
            }
        }
    }

    /* Drift: how far the readout travelled from its prior, relative to the
     * prior's own mass.  0 = never learned, 1 = fully moved. */
    drift_measure();
}

const struct mem_plasticity *mem_plasticity_get(void)
{
    return &mem_pl;
}

void mem_plasticity_set(mem_u32 on)
{
    mem_pl.on = on ? 1u : 0u;
    if (!mem_pl.on) {
        /* Freezing also stops the adapters from drifting, so a frozen core
         * holds exactly the state the caller wanted to keep. */
        mem_u32 i;

        for (i = 0; i < MEM_DIM; i++)
            mem_st.adapt[i] = 0;
        mem_pl.habituation = 0;
    }
}

mem_u32 mem_crc32(const void *buf, mem_u32 len)
{
    const unsigned char *p = (const unsigned char *)buf;
    mem_u32 crc = 0xFFFFFFFFu;
    mem_u32 i;
    int b;

    for (i = 0; i < len; i++) {
        crc ^= (mem_u32)p[i];
        for (b = 0; b < 8; b++)
            crc = (crc & 1u) ? (crc >> 1) ^ 0xEDB88320u : (crc >> 1);
    }
    return ~crc;
}

static void blob_put(unsigned char *dst, const void *src, mem_u32 n)
{
    const unsigned char *s = (const unsigned char *)src;
    mem_u32 i;

    for (i = 0; i < n; i++)
        dst[i] = s[i];
}

static void blob_get(void *dst, const unsigned char *src, mem_u32 n)
{
    unsigned char *d = (unsigned char *)dst;
    mem_u32 i;

    for (i = 0; i < n; i++)
        d[i] = src[i];
}

/*
 * 学习参数段。位置在这里，是因为它和权重、状态、可塑性一样，都是主件
 * 的一部分：谁要落盘就调 mem_checkpoint，没人再在外面另写一段。头 8 字节
 * 自述长度，读的时候先认 magic 再认长度，短了不当真、长了不认识的多出来
 * 的部分也不当真，跟主件各段同一个规矩。
 */
void mem_learn_default(struct mem_learn *p)
{
    if (p == 0)
        return;
    p->adapt_rate = 6554u;      /* 0.1/拍 */
    p->adapt_gain = 32768u;     /* 0.5 */
    p->hebb_lr = 16u;           /* 1/4096 */
    p->hebb_gate = 1311u;       /* novelty 0.02 */
    p->hebb_cap = 262144u;      /* ±4.0 */
    p->pull_every = 64u;
    p->pull_step = 2048u;       /* 1/32 */
    p->trace_decay = 61604u;    /* 0.94 */
    p->trace_lr = 164u;         /* 1/400 */
    p->act_lr = 1966u;          /* 3/100 */
    p->act_lr_horizon = 3000u;
    p->act_noise = 6554u;       /* 0.10 */
    p->act_cap = 131072u;       /* ±2.0 */
    p->act_trace_decay = 58982u;/* 0.90 */
    p->act_gamma = 58982u;      /* 0.90 */
    p->act_trace_cap = 196608u; /* ±3.0 */
    p->act_vlr = 3277u;         /* 0.05 */
    p->act_vcap = 262144u;      /* ±4.0 */
    p->act_gate_lr = 983u;      /* 0.015 */
    p->act_gate_neg = 32768u;   /* 落选半价 */
    p->act_meta_cap = 160u;
    p->act_meta_floor = 32u;
    p->act_meta_up = 1u;
    p->act_meta_down = 1u;
    p->act_meta_event = 8192u;  /* 0.125 */
    p->act_meta_trace = 8192u;  /* 0.125 */
    p->lang_lr = 2048u;         /* train.cu 原 lrbase 默认 */
    p->lang_lr_horizon = 40000u;/* train.cu 原退火除数 */
    p->ring_rwd_gain = 16384u;  /* 0.25 */
    p->ring_hit_gain = 65536u;  /* 1.0，用时取负 */
    p->ring_pulse = 30u;
    p->lang_temp = 65536u;      /* 1.0 */
    p->lang_topk = 0u;
}

struct mem_learn_ckpt {
    mem_u32 magic;
    mem_u32 bytes;
    struct mem_learn v;
};

mem_u32 mem_learn_bytes(void)
{
    return (mem_u32)sizeof(struct mem_learn_ckpt);
}

mem_u32 mem_learn_write(void *dst, const struct mem_learn *p)
{
    struct mem_learn_ckpt c;
    mem_u32 n = mem_learn_bytes();

    if (dst == 0 || p == 0)
        return 0;
    c.magic = MEM_LEARN_MAGIC;
    c.bytes = n;
    blob_put((unsigned char *)&c.v, p, (mem_u32)sizeof(struct mem_learn));
    blob_put((unsigned char *)dst, &c, n);
    return n;
}

int mem_learn_read(struct mem_learn *p, const void *src, mem_u32 len)
{
    mem_u32 magic;
    mem_u32 bytes;
    mem_u32 n;

    if (p == 0 || src == 0 || len < 8u)
        return -1;
    blob_get(&magic, (const unsigned char *)src, 4u);
    blob_get(&bytes, (const unsigned char *)src + 4u, 4u);
    if (magic != MEM_LEARN_MAGIC || bytes < 8u || bytes > len)
        return -1;
    /*
     * 旧表短、新表长：先填一份默认，再按文件里真有的字段覆盖。
     * 加字段不必迁移，短表读到的新字段就是默认值。
     */
    mem_learn_default(p);
    n = bytes - 8u;
    if (n > (mem_u32)sizeof(struct mem_learn))
        n = (mem_u32)sizeof(struct mem_learn);
    if (n > 0u)
        blob_get(p, (const unsigned char *)src + 8u, n);
    return 0;
}

/*
 * 段 1 的子头：一个模型、两种能力。
 *
 * 行为网与语言网的权重都写在这一个权重段里，不再给语言另开段 4
 * ——段 4 只留词汇表这种"器官数据"，权重一律归段 1。
 *
 * 老件没有这个子头（段 1 的字节数正好等于 sizeof(struct mem_weights)），
 * 读侧照老规则认；新件带子头，读侧按里面的长度各取一块。
 */
struct mem_wblk {
    mem_u32 magic;
    mem_u32 version;
    mem_u32 wbytes;   /* 行为网字节数 */
    mem_u32 lbytes;   /* 语言网字节数；没有就是 0 */
};

#define MEM_WBLK_MAGIC 0x314B4257u   /* 'W','B','K','1' */

static mem_u32 mem_wblk_bytes(void)
{
    return (mem_u32)(sizeof(struct mem_wblk) + sizeof(struct mem_weights) + bp_size());
}

/*
 * 段 4 只放语言能力的"器官"——词表。权重不进这里：一个模型两种能力，
 * 两种权重都在段 1。词表是宿主填进来的一张固定宽度的字面表，核自己
 * 不知道宽度，所以长度由填入方给，读侧原样交回。
 */
static const void *mem_vocab_src;
static mem_u32 mem_vocab_len;
static const void *mem_vocab_in;
static mem_u32 mem_vocab_in_len;

void mem_vocab_set(const void *p, mem_u32 n)
{
    mem_vocab_src = p;
    mem_vocab_len = p ? n : 0u;
}

mem_u32 mem_vocab_size(void)
{
    return mem_vocab_len;
}

const void *mem_vocab_restored(mem_u32 *n)
{
    if (n)
        *n = mem_vocab_in_len;
    return mem_vocab_in;
}

mem_u32 mem_checkpoint_bytes(void)
{
    return (mem_u32)(sizeof(struct mem_ckpt_head) +
                     (5u + (mem_vocab_len ? 1u : 0u)) * sizeof(struct mem_ckpt_section) +
                     mem_wblk_bytes() +
                     mem_vocab_len +
                     sizeof(struct mem_persist) +
                     sizeof(struct mem_plasticity) +
                     mem_learn_bytes() +
                     mem_think_size());
}

/*
 * Payload: [sec weights][weights][sec status][persist][sec plastic][plastic].
 * Each section carries an id and a length, so a later build can add one
 * without rewriting the reader; unknown ids are skipped on load.
 */
mem_u32 mem_checkpoint(void *dst, mem_u32 cap)
{
    struct mem_ckpt_head head;
    struct mem_ckpt_section sec;
    struct mem_persist keep;
    unsigned char *p = (unsigned char *)dst;
    mem_u32 total = mem_checkpoint_bytes();
    mem_u32 off;

    if (dst == 0 || cap < total)
        return 0;

    keep.steps = mem_st.steps;
    keep.osc_x = mem_st.osc_x;
    keep.osc_y = mem_st.osc_y;
    blob_put((unsigned char *)keep.q, mem_st.q, (mem_u32)sizeof(keep.q));
    blob_put((unsigned char *)keep.k, mem_st.k, (mem_u32)sizeof(keep.k));
    blob_put((unsigned char *)keep.v, mem_st.v, (mem_u32)sizeof(keep.v));
    blob_put((unsigned char *)keep.energy, mem_st.energy, (mem_u32)sizeof(keep.energy));
    blob_put((unsigned char *)keep.stamp, mem_st.stamp, (mem_u32)sizeof(keep.stamp));
    blob_put((unsigned char *)keep.adapt, mem_st.adapt, (mem_u32)sizeof(keep.adapt));
    blob_put((unsigned char *)keep.drives, mem_st.drives, (mem_u32)sizeof(keep.drives));

    off = (mem_u32)sizeof(head);

    sec.id = MEM_CKPT_SECTION_WEIGHTS;
    {
        /*
         * 语言网只有在前向/训练把表立起来之后才导得出来；导不出来就写 0，
         * 读侧看到 lbytes == 0 就当这份件还没有语言权重。
         * 段的字节数要等导出完才知道，所以先占位、写完回来补两个长度。
         */
        struct mem_wblk lb;
        mem_u32 sec_at = off, lb_at, ln = 0;

        lb.magic = MEM_WBLK_MAGIC;
        lb.version = 1u;
        lb.wbytes = (mem_u32)sizeof(struct mem_weights);
        lb.lbytes = 0u;
        blob_put(p + off, &sec, (mem_u32)sizeof(sec));
        off += (mem_u32)sizeof(sec);
        lb_at = off;
        blob_put(p + off, &lb, (mem_u32)sizeof(lb));
        off += (mem_u32)sizeof(lb);
        blob_put(p + off, mem_w, lb.wbytes);
        off += lb.wbytes;
        if (bp_size() > 0u)
            ln = bp_get(p + off, bp_size());
        off += ln;
        lb.lbytes = ln;
        sec.bytes = (mem_u32)sizeof(lb) + lb.wbytes + ln;
        blob_put(p + sec_at, &sec, (mem_u32)sizeof(sec));
        blob_put(p + lb_at, &lb, (mem_u32)sizeof(lb));
    }

    /* 段 4：词汇表。没有词表就不写这一段，老件也不受影响。 */
    if (mem_vocab_len && mem_vocab_src) {
        sec.id = MEM_CKPT_SECTION_LANG;
        sec.bytes = mem_vocab_len;
        blob_put(p + off, &sec, (mem_u32)sizeof(sec));
        off += (mem_u32)sizeof(sec);
        blob_put(p + off, mem_vocab_src, sec.bytes);
        off += sec.bytes;
    }

    sec.id = MEM_CKPT_SECTION_STATUS;
    sec.bytes = (mem_u32)sizeof(keep);
    blob_put(p + off, &sec, (mem_u32)sizeof(sec));
    off += (mem_u32)sizeof(sec);
    blob_put(p + off, &keep, sec.bytes);
    off += sec.bytes;

    sec.id = MEM_CKPT_SECTION_PLASTIC;
    sec.bytes = (mem_u32)sizeof(struct mem_plasticity);
    blob_put(p + off, &sec, (mem_u32)sizeof(sec));
    off += (mem_u32)sizeof(sec);
    blob_put(p + off, &mem_pl, sec.bytes);
    off += sec.bytes;

    /* 学习参数。核和头共用这一份，不另开文件、不另写段。 */
    sec.id = MEM_CKPT_SECTION_LEARN;
    sec.bytes = mem_learn_bytes();
    blob_put(p + off, &sec, (mem_u32)sizeof(sec));
    off += (mem_u32)sizeof(sec);
    off += mem_learn_write(p + off, &mem_lr);

    /* 无限思考环：想了一整夜的子核、LAG 和读出表，跟权重一起走。 */
    sec.id = MEM_CKPT_SECTION_THINK;
    sec.bytes = mem_think_size();
    blob_put(p + off, &sec, (mem_u32)sizeof(sec));
    off += (mem_u32)sizeof(sec);
    mem_think_get((mem_fx *)(p + off), sec.bytes);
    off += sec.bytes;

    head.magic = MEM_CKPT_MAGIC;
    head.version = MEM_CKPT_VERSION;
    head.bytes = off - (mem_u32)sizeof(head);
    head.dim = (mem_u32)MEM_DIM;
    head.steps = mem_st.steps;
    head.sections = mem_vocab_len ? 6u : 5u;
    head.flags = 0u;   /* nothing left behind: weights, working memory, adapt */
    head.crc = mem_crc32(p + sizeof(head), head.bytes);
    blob_put(p, &head, (mem_u32)sizeof(head));

    return off;
}

/* The v4 header, kept so a new build can still read a file written before it. */
struct mem_ckpt_head_v4 {
    mem_u32 magic;
    mem_u32 version;
    mem_u32 bytes;
    mem_u32 dim;
    mem_u32 steps;
    mem_u32 crc;
};

static struct mem_restore_info mem_rinfo;

const struct mem_restore_info *mem_restore_last(void)
{
    return &mem_rinfo;
}

/*
 * v4 recorded only the weights; adapters, oscillator phase and the plasticity
 * ledger lived in RAM and died with the process.  Lifting it forward starts
 * from the prior and lays the learned weights on top: whatever came from
 * repetition is gone because it was never written down.
 */
static int restore_v4(const unsigned char *p, mem_u32 len)
{
    struct mem_ckpt_head_v4 old;
    mem_u32 bytes = (mem_u32)sizeof(struct mem_weights);

    if (len < (mem_u32)sizeof(old) + bytes)
        return -1;
    blob_get(&old, p, (mem_u32)sizeof(old));
    if (old.magic != MEM_CKPT_MAGIC || old.dim != (mem_u32)MEM_DIM ||
        old.bytes != bytes)
        return -1;
    if (mem_crc32(p + sizeof(old), old.bytes) != old.crc)
        return -1;

    mem_init();
    blob_get(mem_w, p + sizeof(old), bytes);
    mem_st.steps = old.steps;

    mem_rinfo.version_in = 4u;
    mem_rinfo.version_out = MEM_CKPT_VERSION;
    mem_rinfo.migrations = 1u;
    mem_rinfo.sections = 1u;
    mem_rinfo.carried_status = 0u;
    drift_measure();
    return 0;
}

int mem_restore(const void *src, mem_u32 len)
{
    struct mem_ckpt_head head;
    const unsigned char *p = (const unsigned char *)src;
    mem_u32 off;
    mem_u32 end;
    mem_u32 sections = 0;
    mem_u32 got_weights = 0;
    mem_u32 got_status = 0;
    mem_u32 got_plastic = 0;
    mem_u32 got_learn = 0;
    mem_u32 got_think = 0;

    if (src == 0 || len < (mem_u32)sizeof(head))
        return -1;
    blob_get(&head, p, (mem_u32)sizeof(head));
    if (head.magic != MEM_CKPT_MAGIC || head.dim != (mem_u32)MEM_DIM)
        return -1;
    if (head.version == 4u)
        return restore_v4(p, len);
    if (head.version != MEM_CKPT_VERSION)
        return -1;
    if (len < (mem_u32)sizeof(head) + head.bytes)
        return -1;
    if (mem_crc32(p + sizeof(head), head.bytes) != head.crc)
        return -1;

    if (!mem_ready)
        mem_init();

    off = (mem_u32)sizeof(head);
    end = off + head.bytes;
    while (off + (mem_u32)sizeof(struct mem_ckpt_section) <= end) {
        struct mem_ckpt_section sec;

        blob_get(&sec, p + off, (mem_u32)sizeof(sec));
        off += (mem_u32)sizeof(sec);
        if (sec.bytes > end - off)
            return -1;
        if (sec.id == MEM_CKPT_SECTION_WEIGHTS) {
            /*
             * 两种段 1 都认：老件是裸的行为网；新件前面多了 16 字节子头，
             * 后面还跟着语言网。语言网这一段 ring 不装——它由核那边的
             * 语言前向自己从同一个段里取，行为网先落地。
             */
            if (sec.bytes == (mem_u32)sizeof(struct mem_weights)) {
                blob_get(mem_w, p + off, sec.bytes);
                got_weights = 1u;
            } else if (sec.bytes >= (mem_u32)sizeof(struct mem_wblk)) {
                struct mem_wblk lb;

                blob_get(&lb, p + off, (mem_u32)sizeof(lb));
                if (lb.magic == MEM_WBLK_MAGIC &&
                    lb.wbytes == (mem_u32)sizeof(struct mem_weights) &&
                    (mem_u32)sizeof(lb) + lb.wbytes <= sec.bytes) {
                    blob_get(mem_w, p + off + (mem_u32)sizeof(lb), lb.wbytes);
                    got_weights = 1u;
                }
            }
        } else if (sec.id == MEM_CKPT_SECTION_STATUS &&
                   sec.bytes == (mem_u32)sizeof(struct mem_persist)) {
            struct mem_persist keep;

            blob_get(&keep, p + off, sec.bytes);
            mem_st.steps = keep.steps;
            mem_st.osc_x = keep.osc_x;
            mem_st.osc_y = keep.osc_y;
            blob_get(mem_st.q, (const unsigned char *)keep.q, (mem_u32)sizeof(keep.q));
            blob_get(mem_st.k, (const unsigned char *)keep.k, (mem_u32)sizeof(keep.k));
            blob_get(mem_st.v, (const unsigned char *)keep.v, (mem_u32)sizeof(keep.v));
            blob_get(mem_st.energy, (const unsigned char *)keep.energy, (mem_u32)sizeof(keep.energy));
            blob_get(mem_st.stamp, (const unsigned char *)keep.stamp, (mem_u32)sizeof(keep.stamp));
            blob_get(mem_st.adapt, (const unsigned char *)keep.adapt, (mem_u32)sizeof(keep.adapt));
            blob_get(mem_st.drives, (const unsigned char *)keep.drives, (mem_u32)sizeof(keep.drives));
            got_status = 1u;
        } else if (sec.id == MEM_CKPT_SECTION_PLASTIC &&
                   sec.bytes == (mem_u32)sizeof(struct mem_plasticity)) {
            blob_get(&mem_pl, p + off, sec.bytes);
            got_plastic = 1u;
        } else if (sec.id == MEM_CKPT_SECTION_LEARN &&
                   sec.bytes == mem_learn_bytes()) {
            /*
             * 学习参数。读不到这段的老件不是错：默认值就是老件的值，
             * 行为逐位不变；读到了才盖上来。
             */
            if (mem_learn_read(&mem_lr, p + off, sec.bytes) == 0)
                got_learn = 1u;
        } else if (sec.id == MEM_CKPT_SECTION_LANG) {
            /*
             * 段 4 现在装的是词表这张器官数据。核自己不装它，只记下位置，
             * 由宿主（driver）决定要不要拿它当字面表。权重不在这里。
             */
            mem_vocab_in = (const void *)(p + off);
            mem_vocab_in_len = sec.bytes;
        } else if (sec.id == MEM_CKPT_SECTION_THINK &&
                   sec.bytes == mem_think_size()) {
            /* 思考环：老件没有这一段，那就让它按自己的小初值重新起势。 */
            if (mem_think_set((const mem_fx *)(p + off), sec.bytes))
                got_think = 1u;
        }
        /* Unknown sections are skipped: a newer build may write more. */
        off += sec.bytes;
        sections++;
    }
    if (!got_weights)
        return -1;
    (void)got_think;   /* 只是记下这段在不在；缺了不算错 */

    /* 老件没有学习参数段：退回默认，也就是老版的那些数。 */
    if (!got_learn)
        mem_learn_default(&mem_lr);

    mem_rinfo.version_in = MEM_CKPT_VERSION;
    mem_rinfo.version_out = MEM_CKPT_VERSION;
    mem_rinfo.migrations = 0u;
    mem_rinfo.sections = sections;
    mem_rinfo.carried_status = (got_status && got_plastic) ? 1u : 0u;
    drift_measure();
    return 0;
}

void mem_step(const struct mem_input *in, struct mem_report *out)
{
    struct mem_input x;
    unsigned int i;

    if (!mem_ready)
        mem_init();

    /* 1. Assemble the input vector; the core owns the recurrence channels. */
    for (i = 0; i < MEM_IN_EXT; i++)
        x.ch[i] = in->ch[i];
    x.ch[12] = mem_st.drives[MEM_DRIVE_AROUSAL];
    x.ch[13] = mem_st.drives[MEM_DRIVE_FATIGUE];
    x.ch[14] = mem_st.drives[MEM_DRIVE_FOCUS];
    x.ch[15] = mem_st.drives[MEM_DRIVE_CURIOSITY];

    mem_st.steps++;

    /* 2. Oscillator: a fixed-angle rotation, the structural prior that gives
     * the core a rhythm without any training. */
    {
        mem_fx nx = mem_sub(mem_mul(mem_st.osc_x, 59313), mem_mul(mem_st.osc_y, 27904));
        mem_fx ny = mem_add(mem_mul(mem_st.osc_x, 27904), mem_mul(mem_st.osc_y, 59313));

        if (nx > MEM_FX_ONE || nx < -MEM_FX_ONE)
            nx = mem_clamp(nx, -MEM_FX_ONE, MEM_FX_ONE);
        if (ny > MEM_FX_ONE || ny < -MEM_FX_ONE)
            ny = mem_clamp(ny, -MEM_FX_ONE, MEM_FX_ONE);
        mem_st.osc_x = nx;
        mem_st.osc_y = ny;
    }

    /* 3. 语义入口（1 号）：全项目只有这一份，实现在 project_math.c。
     * 词那一路还没接，wv/tab/ids/perm/pos 全传空，结果与从前的 18→16 投影逐位相同。 */
    {
        mem_fx cat[MEM_IN_WIDTH];

        for (i = 0; i < MEM_IN_EXT; i++)
            cat[i] = x.ch[i];
        cat[MEM_IN_EXT] = mem_st.osc_x;
        cat[MEM_IN_EXT + 1] = mem_st.osc_y;
        mem_emb_run(mem_st.h, MEM_DIM,
                    &mem_w->in_w[0][0], mem_w->in_b, cat, MEM_IN_WIDTH,
                    0, 0, 0u, 0, 0u, 0, 0u, 0, 0,
                    MEM_FX_BITS);
    }

    /* 4. Synaptic adaptation (habituation).  The adapter follows the channel
     * with a one second constant; what the chain sees is the raw value minus
     * half the adapter.  A channel that keeps repeating therefore loses half
     * its apparent magnitude, and a channel that changes gets its full range
     * back.  Frozen, adapters stay at zero and this block is the identity. */
    {
        mem_i64 nov = 0;
        mem_i64 hab = 0;

        for (i = 0; i < MEM_DIM; i++) {
            mem_fx d = mem_sub(mem_st.h[i], mem_st.adapt[i]);

            nov += mem_abs(d);
            if (mem_pl.on)
                mem_st.adapt[i] = mem_add(mem_st.adapt[i],
                                          mem_mul(d, MEM_ADAPT_RATE));
            mem_st.he[i] = mem_sub(mem_st.h[i],
                                   mem_mul(mem_st.adapt[i], MEM_ADAPT_GAIN));
            hab += mem_abs(mem_st.adapt[i]);
        }
        mem_pl.novelty = mem_div((mem_fx)mem_sat(nov), mem_from_int(MEM_DIM));
        mem_pl.habituation = mem_div((mem_fx)mem_sat(hab), mem_from_int(MEM_DIM));
    }

    /* 5. Gated valve, then the chain units blended by their fuse shares.
     * With one unit this is the old single chain bit for bit: the shares sum
     * to one and the divide is by that same sum. */
    valve_run(mem_st.he, mem_st.he, mem_st.he, mem_st.q0, mem_st.k0, mem_st.v0);
    {
        mem_fx sumq = 0;
        mem_fx sumk = 0;
        mem_fx sumv = 0;
        mem_fx uq[MEM_DIM];
        mem_fx uk[MEM_DIM];
        mem_fx uv[MEM_DIM];
        unsigned int u;

        for (i = 0; i < MEM_DIM; i++) {
            mem_st.q1[i] = 0;
            mem_st.k1[i] = 0;
            mem_st.v1[i] = 0;
        }
        for (u = 0; u < mem_w->units; u++) {
            const struct mem_unit_w *uw = &mem_w->unit[u];

            sumq = mem_add(sumq, uw->fuse[0]);
            sumk = mem_add(sumk, uw->fuse[1]);
            sumv = mem_add(sumv, uw->fuse[2]);
            chain_run(u, mem_st.q0, mem_st.k0, mem_st.v0, uq, uk, uv);
            for (i = 0; i < MEM_DIM; i++) {
                mem_st.q1[i] = mem_add(mem_st.q1[i], mem_mul(uq[i], uw->fuse[0]));
                mem_st.k1[i] = mem_add(mem_st.k1[i], mem_mul(uk[i], uw->fuse[1]));
                mem_st.v1[i] = mem_add(mem_st.v1[i], mem_mul(uv[i], uw->fuse[2]));
            }
        }
        if (sumq > 0)
            for (i = 0; i < MEM_DIM; i++)
                mem_st.q1[i] = mem_div(mem_st.q1[i], sumq);
        if (sumk > 0)
            for (i = 0; i < MEM_DIM; i++)
                mem_st.k1[i] = mem_div(mem_st.k1[i], sumk);
        if (sumv > 0)
            for (i = 0; i < MEM_DIM; i++)
                mem_st.v1[i] = mem_div(mem_st.v1[i], sumv);
    }

    /* 5. Tri-balancer. */
    mem_st.report.density = tri_balance(mem_st.q1, mem_st.k1, mem_st.v1);

    /* 6. Strata memory: store this step, read the newest slot back. */
    strata_store(mem_st.q1, mem_st.k1, mem_st.v0, mem_st.v1);
    for (i = 0; i < MEM_DIM; i++) {
        mem_st.qm[i] = mem_st.q[0][0][i];
        mem_st.km[i] = mem_st.k[0][0][i];
        mem_st.vm[i] = mem_st.v[0][0][2][i];
    }
    mem_st.report.energy[0] = energy_mean(0);
    mem_st.report.energy[1] = energy_mean(1);
    mem_st.report.energy[2] = energy_mean(2);

    /* 7. Fuse memory, branch output and the embedding. */
    for (i = 0; i < MEM_DIM; i++) {
        mem_st.qf[i] = mem_add(mem_add(mem_mul(mem_st.qm[i], 32768),
                                       mem_mul(mem_st.q1[i], 19661)),
                               mem_mul(mem_st.he[i], 13107)); /* .5/.3/.2 */
        mem_st.kf[i] = mem_add(mem_add(mem_mul(mem_st.km[i], 32768),
                                       mem_mul(mem_st.k1[i], 19661)),
                               mem_mul(mem_st.he[i], 13107));
        mem_st.vf[i] = mem_add(mem_add(mem_mul(mem_st.vm[i], 39322),
                                       mem_mul(mem_st.v1[i], 19661)),
                               mem_mul(mem_st.he[i], 6554)); /* .6/.3/.1 */
    }

    /* 8. Output projection -> drives in [0,1]. */
    {
        mem_fx raw[MEM_DRIVES];

        mat_vec(raw, &mem_w->out_w[0][0], mem_w->out_b, mem_st.qf, MEM_DRIVES, MEM_DIM);
        /*
         * 负荷直连疲劳。融合层把 16 个通道混成一团，投影到疲劳那一路的
         * 只剩几个千分点，负荷从两成压到满它只动 0.02——"累了"在数值上
         * 不存在，行为层当然永远不会选休息。这条残差不经过融合，用原始
         * 负荷直接推：跑起来就累，停下来就缓。
         */
        raw[MEM_DRIVE_FATIGUE] = mem_add(
            raw[MEM_DRIVE_FATIGUE],
            mem_mul(mem_sub(in->ch[6], 32768), (mem_fx)100271)); /* 1.53 */
        for (i = 0; i < MEM_DRIVES; i++)
            mem_st.drives[i] = mem_sigmoid(raw[i]);
    }

    /* 9. Readout plasticity, then diagnostics. */
    hebb_update(mem_st.he);
    /*
     * 9b. 三因子信用分配。上面那一更新只看当前这一拍，奖励晚了三拍就记不到
     * 谁头上。这里先让每条权重攒一段"最近谁和谁一起亮"的迹，奖励到达时按迹
     * 一起记账：Dale 的规则是相关性，这里再乘一个门（奖励）。
     */
    credit_update(in->ch[11]);
    {
        mem_fx qs = 0;
        mem_fx vs = 0;

        for (i = 0; i < MEM_DIM; i++) {
            qs = mem_add(qs, mem_st.qf[i]);
            vs = mem_add(vs, mem_st.vf[i]);
        }
        mem_st.report.q_mean = mem_div(qs, mem_from_int(MEM_DIM));
        mem_st.report.v_mean = mem_div(vs, mem_from_int(MEM_DIM));
    }
    for (i = 0; i < MEM_DRIVES; i++)
        mem_st.report.drives[i] = mem_st.drives[i];
    mem_st.report.steps = mem_st.steps;

    /* 10. 预测头。它读报告、不改报告，所以放在最后，任何一步的输出都不受
     * 它的影响。冻结时只预测不学。 */
    mem_predict_step(&mem_w->predict, in->ch, mem_st.drives, mem_pl.on);

    if (out != 0)
        *out = mem_st.report;
}

const struct mem_predict *mem_predict_get(void)
{
    return &mem_w->predict;
}
