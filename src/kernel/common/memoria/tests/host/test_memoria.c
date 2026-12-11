#include <math.h>
#include <stdio.h>
#include <string.h>

#include "read_body.h"
#include "write_habit.h"
#include "read_health.h"
#include "read_lex.h"
#include "score_predict.h"
#include "project_math.h"
#include "score_mood.h"
#include "read_tick.h"
#include "../../../voice/voice.h"
#include "ring.h"
#include "ref_float.h"
#include "pick_safe.h"

static int failures;

static void check(int cond, const char *what)
{
    if (!cond) {
        printf("FAIL: %s\n", what);
        failures++;
    } else {
        printf("ok:   %s\n", what);
    }
}

static mem_fx q(double v)
{
    return (mem_fx)(v * 65536.0);
}

static double d(mem_fx v)
{
    return (double)v / 65536.0;
}

static void mk_input(struct mem_input *in, int link, int audio, double rate,
                     double error, double churn, double phase)
{
    int i;

    memset(in, 0, sizeof(*in));
    in->ch[0] = q(phase);
    in->ch[1] = 0;
    in->ch[2] = link ? MEM_FX_ONE : 0;
    in->ch[3] = audio ? MEM_FX_ONE : 0;
    in->ch[4] = q(rate);
    in->ch[5] = 0;
    in->ch[6] = q(0.1);
    in->ch[7] = q(0.1);
    in->ch[8] = q(0.2);
    in->ch[9] = q(error);
    in->ch[10] = q(churn);
    in->ch[11] = MEM_FX_ONE;
    for (i = 12; i < MEM_IN_EXT; i++)
        in->ch[i] = 0;
}

static void test_math(void)
{
    static const double xs[] = { -6.0, -3.0, -1.0, -0.25, 0.0, 0.25, 1.0, 3.0, 6.0 };
    double worst_rel = 0.0;
    double worst_sig = 0.0;
    double worst_tanh = 0.0;
    double worst_gelu = 0.0;
    unsigned int i;

    for (i = 0; i < sizeof(xs) / sizeof(xs[0]); i++) {
        double x = xs[i];
        double truth = exp(x);
        double rel = fabs(d(mem_exp(q(x))) - truth) / (truth > 1.0 ? truth : 1.0);
        double s = fabs(d(mem_sigmoid(q(x))) - 1.0 / (1.0 + exp(-x)));
        double t = fabs(d(mem_tanh(q(x))) - tanh(x));
        double g = fabs(d(mem_gelu(q(x))) -
                        0.5 * x * (1.0 + tanh(0.7978845608028654 *
                                              (x + 0.044715 * x * x * x))));

        if (rel > worst_rel)
            worst_rel = rel;
        if (s > worst_sig)
            worst_sig = s;
        if (t > worst_tanh)
            worst_tanh = t;
        if (g > worst_gelu)
            worst_gelu = g;
    }
    printf("     exp rel %.6f  sigmoid %.6f  tanh %.6f  gelu %.6f\n",
           worst_rel, worst_sig, worst_tanh, worst_gelu);
    check(worst_rel < 1e-3, "exp within 1e-3 relative");
    check(worst_sig < 2e-3, "sigmoid within 2e-3");
    check(worst_tanh < 2e-3, "tanh within 2e-3");
    check(worst_gelu < 3e-3, "gelu within 3e-3");
    check(mem_sqrt(q(9.0)) / 65536.0 > 2.99 &&
              mem_sqrt(q(9.0)) / 65536.0 < 3.01,
          "sqrt(9) == 3");
}

static void test_determinism(void)
{
    struct mem_input in;
    struct mem_report r1;
    struct mem_report r2;
    mem_fx first[MEM_DRIVES];
    int step;
    int i;
    int same = 1;

    mem_init();
    for (step = 0; step < 30; step++) {
        mk_input(&in, 1, 1, 0.8, 0.1, 0.2, (double)step / 60.0);
        mem_step(&in, &r1);
    }
    for (i = 0; i < MEM_DRIVES; i++)
        first[i] = r1.drives[i];

    mem_init();
    for (step = 0; step < 30; step++) {
        mk_input(&in, 1, 1, 0.8, 0.1, 0.2, (double)step / 60.0);
        mem_step(&in, &r2);
    }
    for (i = 0; i < MEM_DRIVES; i++) {
        if (first[i] != r2.drives[i])
            same = 0;
    }
    check(same, "same inputs give bit-identical drives");
    check(r2.steps == 30, "step counter advances");
}

static void test_float_parity(void)
{
    struct mem_input in;
    struct mem_report r;
    double fdrives[MEM_DRIVES];
    double fdensity = 0.0;
    double worst = 0.0;
    double worst_density = 0.0;
    int step;
    int i;

    ref_float_reset();
    for (step = 0; step < 60; step++) {
        double rate = (step % 20 < 10) ? 0.9 : 0.2;

        mk_input(&in, (step / 15) % 2, (step / 25) % 2, rate,
                 (step % 7 == 0) ? 0.5 : 0.05, 0.1, (double)step / 60.0);
        mem_step(&in, &r);
        ref_float_step(&in, fdrives, &fdensity);
        for (i = 0; i < MEM_DRIVES; i++) {
            double err = fabs(d(r.drives[i]) - fdrives[i]);

            if (err > worst)
                worst = err;
        }
        if (fabs(d(r.density) - fdensity) > worst_density)
            worst_density = fabs(d(r.density) - fdensity);
    }
    printf("     fixed vs double: drive %.6f  density %.6f\n", worst,
           worst_density);
    check(worst < 5e-3, "drive error vs double < 5e-3");
    check(worst_density < 5e-3, "density error vs double < 5e-3");
}

static void test_memory_strata(void)
{
    struct mem_input in;
    struct mem_report r;
    int step;
    int saw_middle = 0;
    int saw_deep = 0;

    mem_init();
    for (step = 0; step < 80; step++) {
        mk_input(&in, 1, 1, 0.8, 0.1, 0.2, (double)step / 60.0);
        mem_step(&in, &r);
        if (step > 2 && r.energy[1] > 0.02)
            saw_middle = 1;
        if (step > 20 && r.energy[2] > 0.01)
            saw_deep = 1;
    }
    printf("     energy now: %.3f / %.3f / %.3f\n", d(r.energy[0]),
           d(r.energy[1]), d(r.energy[2]));
    check(saw_middle, "middle depth receives promoted slots");
    check(saw_deep, "deep depth receives repairs");
    check(r.energy[0] > 0 && r.energy[0] <= MEM_FX_ONE,
          "newest depth energy in range");
    check(r.density >= 0 && r.density <= MEM_FX_ONE, "density in [0,1]");
}

static void test_link_response(void)
{
    struct mem_input in;
    struct mem_report r;
    mem_fx quiet[MEM_DRIVES];
    mem_fx linked[MEM_DRIVES];
    double arousal_delta;
    int step;
    int i;

    mem_init();
    for (step = 0; step < 40; step++) {
        mk_input(&in, 0, 0, 0.0, 0.0, 0.0, 0.3);
        mem_step(&in, &r);
    }
    for (i = 0; i < MEM_DRIVES; i++)
        quiet[i] = r.drives[i];

    mem_init();
    for (step = 0; step < 40; step++) {
        mk_input(&in, 1, 1, 0.9, 0.0, 0.0, 0.3);
        mem_step(&in, &r);
    }
    for (i = 0; i < MEM_DRIVES; i++)
        linked[i] = r.drives[i];

    arousal_delta = d(linked[MEM_DRIVE_AROUSAL]) - d(quiet[MEM_DRIVE_AROUSAL]);
    printf("     arousal quiet %.3f linked %.3f (delta %+.3f)\n",
           d(quiet[MEM_DRIVE_AROUSAL]), d(linked[MEM_DRIVE_AROUSAL]),
           arousal_delta);
    check(arousal_delta > 0.005, "link up raises arousal (structural prior)");
    check(d(linked[MEM_DRIVE_SOCIAL]) > d(quiet[MEM_DRIVE_SOCIAL]),
          "link up raises social");
}

static void test_stability(void)
{
    struct mem_input in;
    struct mem_report r;
    int step;
    int i;
    int bounded = 1;

    mem_init();
    for (step = 0; step < 2000; step++) {
        double phase = (double)(step % 100) / 100.0;
        int link = (step % 97) < 40;
        double err = (step % 13 == 0) ? 1.0 : 0.0;

        mk_input(&in, link, link, (step % 5) / 4.0, err, (step % 31 == 0), phase);
        in.ch[1] = (step % 11 == 0) ? -MEM_FX_ONE : 0;
        mem_step(&in, &r);
        for (i = 0; i < MEM_DRIVES; i++) {
            if (r.drives[i] < 0 || r.drives[i] > MEM_FX_ONE)
                bounded = 0;
        }
        if (r.density < 0 || r.density > MEM_FX_ONE)
            bounded = 0;
        if (r.q_mean > MEM_FX_MAX || r.q_mean < MEM_FX_MIN)
            bounded = 0;
    }
    check(bounded, "2000 steps stay inside the fixed point range");
    printf("     after 2000 steps: arousal %.3f fatigue %.3f focus %.3f\n",
           d(r.drives[MEM_DRIVE_AROUSAL]), d(r.drives[MEM_DRIVE_FATIGUE]),
           d(r.drives[MEM_DRIVE_FOCUS]));
}

static void test_footprint(void)
{
    printf("     weights %u bytes, %u parameters, ceiling %u units x hid %u\n",
           mem_weights_bytes(), mem_weights_bytes() / 4u, mem_units_max(),
           mem_hid_max());
    check(mem_weights_bytes() < 512u * 1024u,
          "weights with units and width room under 512 KiB");
}

/*
 * 体检。它只读，所以第一件事是证明它真的没碰核心：跑 probe 前后的检查点
 * 必须逐字节相同。之后才是两条验收——同一序列两跑快照一致；把读出层人为
 * 拉饱和，体检必须报出来。
 */
static unsigned char ckpt_a[512 * 1024];
static unsigned char ckpt_b[512 * 1024];
static unsigned char health_buf[256];

static void run_sequence(int steps)
{
    struct mem_input in;
    struct mem_report r;
    int step;

    for (step = 0; step < steps; step++) {
        mk_input(&in, 1, 1, (step % 3) ? 0.2 : 0.9, 0.1, 0.2,
                 (double)(step % 60) / 60.0);
        mem_step(&in, &r);
    }
}

static void test_health(void)
{
    struct mem_health h;
    struct mem_health back;
    struct mem_weights *w;
    mem_u32 n;
    int i;

    mem_init();
    run_sequence(120);
    n = mem_checkpoint(ckpt_b, sizeof(ckpt_b));
    check(n == mem_checkpoint_bytes(), "checkpoint fits the snapshot buffer");

    mem_health_probe(&h);
    check(mem_checkpoint(ckpt_a, sizeof(ckpt_a)) == n &&
              memcmp(ckpt_a, ckpt_b, n) == 0,
          "health probe leaves the core bit identical");

    check(h.flags == 0u, "a clean core reports no health flag");
    check(h.w_sat_cnt == 0u, "a clean readout has no saturated weight");
    check(h.units == MEM_UNITS && h.hid == MEM_HID,
          "health sees the boot shape");
    check(h.w_cnt == 1259u, "health counted every weight in the three groups");
    check(h.row_l1_min > 0, "readout rows carry weight from the prior");

    /* 同一序列，两次独立启动，快照必须逐字节一致。 */
    mem_init();
    run_sequence(120);
    check(mem_checkpoint(ckpt_a, sizeof(ckpt_a)) == n &&
              memcmp(ckpt_a, ckpt_b, n) == 0,
          "same sequence, same checkpoint bytes");

    /*
     * 破坏性检查：把读出层每一行顶到 2.0。对象本身不是 const，写它是合法
     * 的，只是违反 API 语义，仅测试这么做；下面 mem_init 会复位。
     */
    w = (struct mem_weights *)mem_weights_get();
    for (i = 0; i < MEM_DRIVES; i++) {
        int j;

        for (j = 0; j < MEM_DIM; j++)
            w->out_w[i][j] = (mem_fx)(MEM_FX_ONE * 2);
    }
    mem_health_probe(&h);
    check((h.flags & MEM_HEALTH_F_SAT) != 0u,
          "a saturated readout is reported");
    check((h.flags & MEM_HEALTH_F_ROW_HOT) != 0u,
          "a saturated readout shows up as a hot row");
    check(h.row_l1_max >= (mem_fx)(MEM_FX_ONE * MEM_DIM),
          "row L1 matches the saturation we wrote");

    /* 快照往返，以及撕裂的块要被拒绝。 */
    mem_init();
    mem_health_probe(&h);
    check(mem_health_bytes() <= (mem_u32)sizeof(health_buf),
          "health blob fits its buffer");
    check(mem_health_save(&h, health_buf, (mem_u32)sizeof(health_buf)) ==
              mem_health_bytes(),
          "health snapshot written");
    check(mem_health_load(health_buf, mem_health_bytes(), &back) == 0,
          "health snapshot read back");
    check(memcmp(&h, &back, sizeof(h)) == 0, "health snapshot round trips");
    health_buf[sizeof(struct mem_health_head) + 3] ^= 0xFFu;
    check(mem_health_load(health_buf, mem_health_bytes(), &back) == -1,
          "a torn health snapshot is rejected");
}

/*
 * 熟悉机制。四条：同一个东西见多了会降，没见过的东西仍是满的，久不出现会
 * 回来，撞过的东西不许降到麻木。
 */
static const mem_u32 stim_door[1] = { 11 };
static const mem_u32 stim_wall[1] = { 22 };
static const mem_u32 stim_eight[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
static const mem_u32 stim_seven[7] = { 1, 2, 3, 4, 5, 6, 7 };
static const mem_u32 stim_nine[1] = { 9 };

static int habit_has(mem_u32 id)
{
    const struct mem_habit *h = mem_habit_get();
    int i;

    for (i = 0; i < MEM_STIM; i++)
        if (h->slot[i].id == id)
            return 1;
    return 0;
}

/*
 * 把同一件事接进核：错误压力通道的值先乘上习惯化增益，再看核报出来的
 * caution。habitual 为 0 时不乘，作为对照。
 */
static double mean_caution(int steps, int habitual, mem_fx impact)
{
    struct mem_input in;
    struct mem_report r;
    mem_u32 id = 77;
    mem_fx gain = MEM_FX_ONE;
    double sum = 0.0;
    int i;
    int n = 0;

    mem_init();
    mem_habit_init();
    for (i = 0; i < steps; i++) {
        mk_input(&in, 1, 1, 0.2, 0.1, 0.2, 0.4);
        in.ch[9] = mem_mul(52429, gain);   /* 0.80 的错误压力 */
        mem_step(&in, &r);
        mem_habit_step(&id, 1, (i == 0) ? impact : 0);
        if (habitual)
            gain = mem_habit_gain(id);
        if (i >= steps - 20) {
            sum += d(r.drives[MEM_DRIVE_CAUTION]);
            n++;
        }
    }
    return sum / n;
}

static void test_habit(void)
{
    mem_fx settled;
    mem_fx back;
    mem_fx hurt;
    mem_fx plain;
    int step;

    mem_habit_init();
    check(mem_habit_gain(11) == MEM_FX_ONE,
          "an unseen stimulus is fully salient");
    check(mem_habit_slots() == 0u, "nothing takes a slot before it happens");

    for (step = 0; step < 20; step++)
        mem_habit_step(stim_door, 1, 0);
    check(mem_habit_slots() == 1u, "one stimulus takes one slot");
    check(mem_habit_gain(11) > 52429, "twenty steps is not yet familiar");

    for (step = 0; step < 180; step++)
        mem_habit_step(stim_door, 1, 0);
    settled = mem_habit_gain(11);
    check(settled < 32768, "two hundred steps make it familiar");
    check(settled >= MEM_HABIT_FLOOR - 100,
          "and it settles at the floor instead of fading to nothing");

    check(mem_habit_gain(22) == MEM_FX_ONE,
          "a stimulus never seen before is still fully salient");

    for (step = 0; step < 800; step++)
        mem_habit_step(0, 0, 0);
    back = mem_habit_gain(11);
    check(back > 55706,
          "eighty seconds without it brings the response back above 0.85");

    /* 痛觉优先：撞过的东西，习惯化的底被抬高。 */
    mem_habit_init();
    mem_habit_step(stim_wall, 1, MEM_FX_ONE);
    for (step = 0; step < 200; step++)
        mem_habit_step(stim_wall, 1, 0);
    hurt = mem_habit_gain(22);

    mem_habit_init();
    for (step = 0; step < 200; step++)
        mem_habit_step(stim_door, 1, 0);
    plain = mem_habit_gain(11);

    check(hurt > plain,
          "a stimulus that hurt stays sharper than one that did not");
    check(hurt > 42598, "and it never settles below 0.65");
    check(plain < 36045, "while the unharmed one settles under 0.55");

    /* 槽满了，挤掉的是最久没出现的那个。 */
    mem_habit_init();
    mem_habit_step(stim_eight, 8, 0);
    check(mem_habit_slots() == MEM_STIM, "slots stop at the ceiling");
    for (step = 0; step < 40; step++)
        mem_habit_step(stim_seven, 7, 0);
    mem_habit_step(stim_nine, 1, 0);
    check(habit_has(1), "a stimulus that kept showing up keeps its slot");
    check(!habit_has(8), "the one that stopped showing up is the one evicted");
    check(habit_has(9), "the newcomer gets a slot");
    check(mem_habit_get()->evicted == 1u, "the eviction is counted");

    /*
     * 接进核：习惯化做在输入侧，所以要看它能不能改核给出的反应。同一条错
     * 误压力通道喂满二百四十步后，核报的 caution 确实低了一点；幅度不大，
     * 因为读出层把单通道稀释掉了，但方向稳定，且撞过之后不再降到那么低。
     */
    {
        double plain = mean_caution(240, 0, 0);
        double used = mean_caution(240, 1, 0);
        double hurt = mean_caution(240, 1, MEM_FX_ONE);

        check(used < plain, "habituation lowers the caution the core reports");
        check(hurt > used,
              "a hit keeps the same stimulus sharper than plain exposure");
    }
}

/*
 * 身体。它是行为核之外唯一会长疤的地方，所以四条都要验：耗得掉、回得来、
 * 见底锁住、撞了留疤且疤不会自己好。
 */
static unsigned char body_buf[128];

/* 测试专用：对象本身不是 const，写它合法，只是违反 API 语义。 */
static void body_force_damage(mem_fx v)
{
    struct mem_body *b = (struct mem_body *)mem_body_get();

    b->damage = v;
}

static void test_body(void)
{
    const struct mem_body *b;
    mem_fx low_damage;
    mem_fx high_damage;
    mem_fx at_collapse;
    int step;
    int woke = -1;

    mem_body_init();
    b = mem_body_get();
    check(b->energy == MEM_FX_ONE && b->damage == 0 && b->collapsed == 0u,
          "a newborn body starts full and undamaged");

    /* 全速工作会掉，停着会回，且都不会越过满格。 */
    for (step = 0; step < 200; step++)
        mem_body_step(MEM_FX_ONE, 0);
    b = mem_body_get();
    check(b->energy < MEM_FX_ONE, "working drains the body");
    check(b->energy > MEM_FX_ONE / 2, "two hundred steps do not empty it");

    for (step = 0; step < 400; step++)
        mem_body_step(0, 0);
    b = mem_body_get();
    check(b->energy == MEM_FX_ONE, "rest restores to the cap and stops there");

    /* 见底：锁住，且锁住期间喂 effort 也推不动。 */
    for (step = 0; step < 4000 && !b->collapsed; step++) {
        b = mem_body_step(MEM_FX_ONE, 0);
    }
    check(b->collapsed == 1u, "running out of energy collapses the body");
    check(b->collapses == 1u, "the collapse is counted once");
    at_collapse = b->energy;
    b = mem_body_step(MEM_FX_ONE, 0);
    check(b->energy >= at_collapse,
          "a collapsed body refuses work even when effort is fed");

    /* 缓过来才解锁，且解锁前必须真的歇够。 */
    for (step = 0; step < 4000; step++) {
        b = mem_body_step(0, 0);
        if (!b->collapsed) {
            woke = step;
            break;
        }
    }
    check(woke >= 0, "rest eventually wakes the body");
    check(b->energy >= MEM_BODY_WAKE, "it wakes with real energy, not a sliver");

    /* 碰撞：立刻扣，留下不可逆的疤。 */
    mem_body_init();
    b = mem_body_step(0, MEM_FX_ONE);
    check(b->energy == mem_sub(MEM_FX_ONE, MEM_BODY_HIT_COST),
          "an impact costs energy at once");
    check(b->damage == MEM_BODY_HIT_DAMAGE, "an impact leaves damage");
    check(b->hits == 1u, "the hit is counted");
    for (step = 0; step < 2000; step++)
        mem_body_step(0, 0);
    check(b->energy == b->cap && b->cap < MEM_FX_ONE,
          "resting never heals the damage, only the energy under the cap");

    /* 疤让同样的事更贵。 */
    mem_body_init();
    body_force_damage(0);
    for (step = 0; step < 200; step++)
        mem_body_step(MEM_FX_ONE, 0);
    low_damage = mem_body_get()->energy;

    mem_body_init();
    body_force_damage(32768);   /* 0.5 */
    for (step = 0; step < 200; step++)
        mem_body_step(MEM_FX_ONE, 0);
    high_damage = mem_body_get()->energy;
    check(high_damage < low_damage, "damage makes the same work cost more");

    /* 疤压低上限：坏透的身体回不满。 */
    mem_body_init();
    body_force_damage(MEM_FX_ONE);
    for (step = 0; step < 3000; step++)
        mem_body_step(0, 0);
    b = mem_body_get();
    check(b->cap == MEM_FX_ONE / 2, "a fully damaged body caps at half");
    check(b->energy == b->cap, "and it cannot rest above that cap");

    /* 六态到做功强度：停着不该费劲，专注该最费劲。 */
    check(mem_body_effort_for_mood(MEM_NPC_REST) == 0,
          "rest costs nothing");
    check(mem_body_effort_for_mood(MEM_NPC_IDLE) <
              mem_body_effort_for_mood(MEM_NPC_SCAN),
          "scanning costs more than idling");
    check(mem_body_effort_for_mood(MEM_NPC_SEEK) <
              mem_body_effort_for_mood(MEM_NPC_WORK),
          "working costs more than seeking");
    check(mem_body_effort_for_mood(MEM_NPC_AVOID) > 0,
          "withdrawing is not free either");

    /*
     * 闭环：身体对意图有否决权。干到倒下，同一个 work 意图必须被降成休息；
     * 缓过来之后才放行。这是"可损伤"能改行为的最小证明。
     */
    mem_body_init();
    for (step = 0; step < 4000 && !mem_body_get()->collapsed; step++)
        mem_body_step(mem_body_effort_for_mood(MEM_NPC_WORK), 0);
    check(mem_body_get()->collapsed == 1u, "a work loop eventually collapses");
    check(mem_body_gate(MEM_NPC_WORK) == MEM_NPC_REST,
          "a collapsed body overrides a work intent");
    check(mem_body_gate(MEM_NPC_SEEK) == MEM_NPC_REST,
          "and it overrides every other intent too");
    for (step = 0; step < 4000; step++) {
        mem_body_step(mem_body_effort_for_mood(mem_body_gate(MEM_NPC_WORK)), 0);
        if (!mem_body_get()->collapsed)
            break;
    }
    check(mem_body_gate(MEM_NPC_WORK) == MEM_NPC_WORK,
          "once recovered, the same intent is allowed again");

    /* 快照。 */
    mem_body_init();
    mem_body_step(0, 32768);
    check(mem_body_save(body_buf, (mem_u32)sizeof(body_buf)) ==
              mem_body_bytes(),
          "body snapshot written");
    at_collapse = mem_body_get()->energy;
    mem_body_init();
    check(mem_body_restore(body_buf, mem_body_bytes()) == 0,
          "body snapshot read back");
    check(mem_body_get()->energy == at_collapse,
          "restore brings the body back");
    body_buf[sizeof(struct mem_body_head) + 2] ^= 0xFFu;
    check(mem_body_restore(body_buf, mem_body_bytes()) == -1,
          "a torn body snapshot is rejected");
}

/*
 * 预测头。三件事：新生时报中间值、冻结时不学、打开可塑性后误差真的降下来。
 * 最后一条是这一阶段唯一的验收标准——落不下去的预测头只是多了一堆参数。
 */
static void test_predict(void)
{
    struct mem_input in;
    struct mem_report r;
    mem_fx early = 0;
    mem_fx late;
    mem_u32 n;
    mem_fx trained_before;
    mem_fx pred_before;
    int step;

    mem_init();
    check(mem_predict_value(0) == MEM_FX_ONE / 2 &&
              mem_predict_value(1) == MEM_FX_ONE / 2,
          "a newborn head predicts the middle of the range");
    check(mem_predict_get()->trained == 0u, "and nothing has been trained");
    check(mem_predict_error(0) == 0, "and there is no error to settle yet");

    for (step = 0; step < 300; step++) {
        mk_input(&in, 1, 1, (step % 3) ? 0.2 : 0.9, 0.1, 0.2,
                 (double)(step % 60) / 60.0);
        mem_step(&in, &r);
    }
    check(mem_predict_get()->trained == 0u,
          "a frozen core does not train the head");
    check(mem_predict_value(1) == MEM_FX_ONE / 2,
          "and the prediction stays at the prior");

    /*
     * 学习只在世界可预测时能被干净地量出来。恒定输入下，一步前瞻的误差
     * 在三千步里降掉三分之一；带噪声的那组只降一成多，因为随机的那部分
     * 本来就不可预测。两个数都记在这里，免得把上限当成能力。
     */
    mem_init();
    mem_plasticity_set(1);
    for (step = 0; step < 3000; step++) {
        if (step == 300)
            early = mem_predict_gain(1);
        mk_input(&in, 1, 1, 0.3, 0.05, 0.1, 0.5);
        mem_step(&in, &r);
    }
    late = mem_predict_gain(1);
    check(mem_predict_get()->trained > 2500u,
          "the head trains on almost every step once plasticity is on");
    check(early > 0, "there is an error signal to learn from");
    check(late < early * 9 / 10,
          "three thousand steps cut the prediction error by more than a tenth");
    check(late > 0, "and the head keeps a live residual rather than collapsing");
    check(mem_predict_gain(0) < 3277,
          "the energy residual stays under five percent");

    /* 预测头是权重的一部分，所以它必须跟着检查点走。 */
    n = mem_checkpoint(ckpt_a, sizeof(ckpt_a));
    trained_before = (mem_fx)mem_predict_get()->trained;
    pred_before = mem_predict_value(0);
    mem_init();
    check(mem_predict_get()->trained == 0u, "init hands the head back blank");
    check(mem_restore(ckpt_a, n) == 0, "a checkpoint restores");
    check((mem_fx)mem_predict_get()->trained == trained_before,
          "the head travels with the weights it was learned against");
    check(mem_predict_value(0) == pred_before,
          "and its last prediction comes back with it");

    /* 版本边界：v3 的快照不该被当 v4 读进来。 */
    n = mem_checkpoint(ckpt_a, sizeof(ckpt_a));
    ((struct mem_ckpt_head *)ckpt_a)->version = 3u;
    check(mem_restore(ckpt_a, n) == -1, "a v3 snapshot is refused");

    mem_plasticity_set(0);
    mem_init();
}
static void test_frozen_by_default(void)
{
    struct mem_input in;
    struct mem_report r;
    const struct mem_plasticity *p;
    int step;
    int moved = 0;

    mem_init();
    p = mem_plasticity_get();
    check(p->on == 0u, "core boots frozen");

    for (step = 0; step < 200; step++) {
        mk_input(&in, 1, 1, (step % 3) ? 0.2 : 0.9, 0.1, 0.2, 0.4);
        mem_step(&in, &r);
    }
    if (p->hebb_steps != 0u || p->habituation != 0 || p->drift != 0)
        moved = 1;
    check(!moved, "frozen core learns nothing (no weights, no adapters)");
}

static void test_habituation(void)
{
    struct mem_input in;
    struct mem_report r;
    const struct mem_plasticity *p;
    mem_fx first_novelty;
    mem_fx habit;
    int step;

    mem_init();
    mem_plasticity_set(1);
    mk_input(&in, 1, 1, 0.8, 0.1, 0.2, 0.5);
    mem_step(&in, &r);
    first_novelty = mem_plasticity_get()->novelty;

    /* Same stimulus, one second per step: the adapters saturate. */
    for (step = 0; step < 120; step++)
        mem_step(&in, &r);
    p = mem_plasticity_get();
    habit = p->habituation;
    printf("     habituation %.3f  novelty %.4f -> %.4f\n", d(habit),
           d(first_novelty), d(p->novelty));
    check(habit > q(0.05), "sustained stimulus builds habituation");
    check(p->novelty < first_novelty, "habituation lowers novelty");

    /* A changed stimulus must dis-habituate: novelty jumps back. */
    {
        mem_fx before = p->novelty;

        mk_input(&in, 0, 0, 0.0, 0.9, 0.0, 0.9);
        mem_step(&in, &r);
        printf("     novelty after change %.4f (was %.4f)\n",
               d(mem_plasticity_get()->novelty), d(before));
        check(mem_plasticity_get()->novelty > before,
              "changed stimulus raises novelty again");
    }
}

static void test_hebbian_and_restore(void)
{
    static unsigned char saved[512 * 1024];
    static unsigned char again[512 * 1024];
    struct mem_input in;
    struct mem_report r;
    const struct mem_plasticity *p;
    mem_u32 len;
    int step;
    int bad_crc_rejected;
    int round_trip;

    check(mem_checkpoint_bytes() <= (mem_u32)sizeof(saved),
          "checkpoint blob size matches the buffer");
    check(mem_checkpoint(saved, mem_checkpoint_bytes() - 1u) == 0u,
          "checkpoint refuses a short buffer");

    mem_init();
    mem_plasticity_set(1);
    for (step = 0; step < 300; step++) {
        double rate = (step % 40 < 20) ? 0.9 : 0.1;

        mk_input(&in, (step / 50) % 2, (step / 70) % 2, rate,
                 (step % 9 == 0) ? 0.6 : 0.05, 0.1, (double)(step % 60) / 60.0);
        mem_step(&in, &r);
    }
    p = mem_plasticity_get();
    printf("     hebb steps %u  drift %.3f\n", p->hebb_steps, d(p->drift));
    check(p->hebb_steps > 0u, "readout Hebbian moves the weights");
    check(p->drift > q(0.001), "weights drifted away from the prior");
    check(p->drift < q(0.5), "row rescaling keeps drift bounded");

    len = mem_checkpoint(saved, sizeof(saved));
    check(len == mem_checkpoint_bytes(), "checkpoint written");

    /* Teach it something else, then come back. */
    for (step = 0; step < 200; step++) {
        mk_input(&in, 1, 1, 1.0, 1.0, 1.0, 0.0);
        mem_step(&in, &r);
    }
    check(mem_restore(saved, len) == 0, "restore accepts its own checkpoint");
    len = mem_checkpoint(again, sizeof(again));
    round_trip = len == mem_checkpoint_bytes() &&
                 memcmp(saved + sizeof(struct mem_ckpt_head),
                        again + sizeof(struct mem_ckpt_head),
                        len - sizeof(struct mem_ckpt_head)) == 0;
    check(round_trip, "restore round-trips the weights bit exactly");

    saved[sizeof(struct mem_ckpt_head) + 100u] ^= 0xFFu;
    bad_crc_rejected = mem_restore(saved, len) != 0;
    check(bad_crc_rejected, "a torn checkpoint is rejected, not loaded");
}

/*
 * Migration.  A build that only had v4 wrote a 24-byte header plus the weights;
 * this build has to lift that file forward instead of refusing it, and it has
 * to say plainly that the adapters did not travel, because v4 never recorded
 * them.
 */
static void test_v4_migration(void)
{
    static unsigned char blob[512 * 1024];
    static unsigned char v4[512 * 1024];
    static unsigned char after[512 * 1024];
    struct mem_input in;
    struct mem_report r;
    const struct mem_restore_info *info;
    const struct mem_ckpt_head *head;
    const unsigned char *wp;
    mem_u32 wlen = (mem_u32)sizeof(struct mem_weights);
    mem_u32 n;
    int step;

    mem_init();
    mem_plasticity_set(1);
    for (step = 0; step < 400; step++) {
        double rate = (step % 30 < 15) ? 0.9 : 0.15;

        mk_input(&in, (step / 60) % 2, (step / 90) % 2, rate,
                 (step % 7 == 0) ? 0.7 : 0.05, 0.2, (double)(step % 50) / 50.0);
        mem_step(&in, &r);
    }

    n = mem_checkpoint(blob, sizeof(blob));
    check(n > 0, "v5 checkpoint written before the migration test");
    head = (const struct mem_ckpt_head *)(const void *)blob;
    wp = blob + sizeof(struct mem_ckpt_head) + sizeof(struct mem_ckpt_section);

    /* The file the previous build would have left behind: six words, weights. */
    {
        mem_u32 *h = (mem_u32 *)(void *)v4;

        h[0] = MEM_CKPT_MAGIC;
        h[1] = 4u;
        h[2] = wlen;
        h[3] = (mem_u32)MEM_DIM;
        h[4] = head->steps;
        h[5] = mem_crc32(wp, wlen);
    }
    memcpy(v4 + 24u, wp, wlen);

    mem_init();
    check(mem_restore(v4, 24u + wlen) == 0, "a v4 file is migrated, not refused");
    info = mem_restore_last();
    check(info->version_in == 4u && info->version_out == MEM_CKPT_VERSION,
          "the restore reports the version it came from");
    check(info->migrations == 1u, "and counts the migration it ran");
    check(info->carried_status == 0u,
          "v4 had no adapters to carry, and the restore says so");

    n = mem_checkpoint(after, sizeof(after));
    check(n > 0 &&
          memcmp(after + sizeof(struct mem_ckpt_head) + sizeof(struct mem_ckpt_section),
                 wp, wlen) == 0,
          "the weights come through the migration bit exactly");

    mem_plasticity_set(0);
    mem_init();
}

/*
 * Growth.  The claim under test is "add a unit and the behaviour is still
 * there".  Both runs start from a fresh core and see the same 60 inputs; the
 * only difference is the growth right before the last step, so any gap in the
 * drives is the newcomer's share and nothing else.
 */
static void run_then_step(int grow, struct mem_report *out)
{
    struct mem_input in;
    int step;

    mem_init();
    for (step = 0; step < 60; step++) {
        mk_input(&in, 1, 1, 0.8, 0.2, 0.2, 0.3);
        mem_step(&in, NULL);
    }
    if (grow)
        mem_grow_unit();
    mk_input(&in, 1, 1, 0.8, 0.2, 0.2, 0.3);
    mem_step(&in, out);
}

/* Same idea for width: identical history, only the last step sees a wider core. */
static void run_then_step_widen(int widen, struct mem_report *out)
{
    struct mem_input in;
    int step;

    mem_init();
    for (step = 0; step < 60; step++) {
        mk_input(&in, 1, 1, 0.8, 0.2, 0.2, 0.3);
        mem_step(&in, NULL);
    }
    if (widen)
        mem_widen_hidden();
    mk_input(&in, 1, 1, 0.8, 0.2, 0.2, 0.3);
    mem_step(&in, out);
}

static void test_growth_preserves(void)
{
    struct mem_report before;
    struct mem_report after;
    mem_fx worst = 0;
    int step;
    int i;

    mem_init();
    check(mem_units() == MEM_UNITS, "core starts at the prior unit count");
    check(mem_grow_unit() == (int)MEM_UNITS + 1,
          "growth returns the new unit count");
    check(mem_units() == MEM_UNITS + 1u, "unit count advanced");
    check(mem_units_max() > MEM_UNITS, "the core has compiled growth room");
    {
        const struct mem_weights *snap = mem_weights_get();

        check(snap->unit[0].unit_w[2] == MEM_FX_ONE + MEM_FX_ONE / 2,
              "the incumbent keeps its own output weights");
        check(snap->unit[MEM_UNITS].order[0] != snap->unit[0].order[0],
              "the newcomer runs its subnets in a rotated order");
        check(snap->unit[MEM_UNITS].fuse[0] < snap->unit[0].fuse[0],
              "the newcomer enters as a minority share");
    }

    run_then_step(0, &before);
    run_then_step(1, &after);
    for (i = 0; i < MEM_DRIVES; i++) {
        mem_fx diff = mem_abs(mem_sub(after.drives[i], before.drives[i]));

        if (diff > worst)
            worst = diff;
    }
    printf("     growth: units %u, worst drive shift %.4f\n", mem_units(),
           d(worst));
    check(worst < q(0.03), "growth preserves behaviour (< 0.03 per drive)");

    /* Growth continues to the ceiling and then refuses. */
    check(mem_grow_unit() == (int)MEM_UNITS + 2, "second growth accepted");
    check(mem_grow_unit() == -1, "growth stops at the compiled ceiling");
    check(mem_units() == mem_units_max(), "core sits at its ceiling");

    /* A grown core still learns, and its snapshot round-trips. */
    {
        static unsigned char blob[512 * 1024];
        static unsigned char again[512 * 1024];
        struct mem_input in;
        mem_u32 len;

        mem_plasticity_set(1);
        for (step = 0; step < 120; step++) {
            mk_input(&in, 1, 1, 0.9, 0.3, 0.2, 0.4);
            mem_step(&in, &after);
        }
        check(mem_plasticity_get()->hebb_steps > 0u,
              "a grown core still learns");
        len = mem_checkpoint(blob, sizeof(blob));
        check(len == mem_checkpoint_bytes(), "grown core snapshots");
        mem_init();
        check(mem_units() == MEM_UNITS, "re-init returns to one unit");
        check(mem_restore(blob, len) == 0, "grown snapshot restores");
        check(mem_units() == mem_units_max(), "restore brings the units back");
        check(mem_checkpoint(again, sizeof(again)) == len &&
                  memcmp(blob + sizeof(struct mem_ckpt_head),
                         again + sizeof(struct mem_ckpt_head),
                         len - sizeof(struct mem_ckpt_head)) == 0,
              "grown snapshot round-trips bit exactly");
    }
}

/*
 * Width growth.  Duplicated rows plus zeroed output columns must leave the
 * function where it was: only the eps=1 inside the RMS sqrt is allowed to
 * move anything, which is a few 1e-5 relative.
 */
static void test_widen_preserves(void)
{
    struct mem_report before;
    struct mem_report after;
    mem_fx worst = 0;
    int step;
    int i;

    mem_init();
    check(mem_hid() == MEM_HID, "core starts at the prior hidden width");
    run_then_step_widen(0, &before);
    run_then_step_widen(1, &after);
    check(mem_widen_hidden() == -1, "widening stops at the compiled ceiling");
    check(mem_hid() == mem_hid_max(), "core sits at its width ceiling");
    for (i = 0; i < MEM_DRIVES; i++) {
        mem_fx diff = mem_abs(mem_sub(after.drives[i], before.drives[i]));

        if (diff > worst)
            worst = diff;
    }
    printf("     widen: hid %u, worst drive shift %d LSB (%.5f)\n", mem_hid(),
           (int)worst, d(worst));
    check(worst < q(0.002), "widening preserves behaviour (< 0.002 per drive)");

    /* A widened core still learns and still snapshots both ways. */
    {
        static unsigned char blob[512 * 1024];
        struct mem_input w_in;
        mem_u32 len;

        mem_plasticity_set(1);
        for (step = 0; step < 120; step++) {
            mk_input(&w_in, 1, 1, 0.9, 0.3, 0.2, 0.4);
            mem_step(&w_in, &after);
        }
        check(mem_plasticity_get()->hebb_steps > 0u,
              "a widened core still learns");
        len = mem_checkpoint(blob, sizeof(blob));
        check(len == mem_checkpoint_bytes(), "widened core snapshots");
        mem_init();
        check(mem_hid() == MEM_HID, "re-init returns to the prior width");
        check(mem_restore(blob, len) == 0, "widened snapshot restores");
        check(mem_hid() == MEM_HID * 2u, "restore brings the width back");
    }
}

/*
 * Behaviour layer.  Drives are handed in directly here: this tests the FSM and
 * the modulation of it, not the core that produces the drives.
 */
static void mk_drives(mem_fx *dr, double aw, double fat, double foc, double cur,
                      double cau, double soc, double ene, double bor)
{
    dr[0] = q(aw);
    dr[1] = q(fat);
    dr[2] = q(foc);
    dr[3] = q(cur);
    dr[4] = q(cau);
    dr[5] = q(soc);
    dr[6] = q(ene);
    dr[7] = q(bor);
}

static unsigned int drive_mood(double aw, double fat, double foc, double cur,
                               double cau, double soc, double ene, double bor,
                               int steps)
{
    mem_fx dr[MEM_DRIVES];
    const struct mem_npc *s = 0;
    int i;

    mem_npc_init();
    mk_drives(dr, aw, fat, foc, cur, cau, soc, ene, bor);
    for (i = 0; i < steps; i++)
        s = mem_npc_step(dr);
    return s ? s->mood : 255u;
}

static void test_npc_selector(void)
{
    check(drive_mood(0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 40) == MEM_NPC_IDLE,
          "a calm core idles");
    check(drive_mood(0.2, 0.75, 0.2, 0.2, 0.2, 0.2, 0.15, 0.2, 40) == MEM_NPC_REST,
          "exhausted core rests");
    check(drive_mood(0.4, 0.2, 0.9, 0.4, 0.2, 0.3, 0.7, 0.3, 40) == MEM_NPC_WORK,
          "focused core works");
    check(drive_mood(0.6, 0.2, 0.3, 0.9, 0.2, 0.5, 0.6, 0.3, 40) == MEM_NPC_SEEK,
          "curious core seeks");
    check(drive_mood(0.4, 0.15, 0.2, 0.45, 0.2, 0.3, 0.6, 0.95, 40) == MEM_NPC_SCAN,
          "bored core scans");
    check(drive_mood(0.6, 0.3, 0.2, 0.2, 0.7, 0.1, 0.5, 0.2, 40) == MEM_NPC_AVOID,
          "threatened core withdraws");

    /* Dwell: the same vector needs its 30 steps before it may take over. */
    check(drive_mood(0.4, 0.2, 0.9, 0.4, 0.2, 0.3, 0.7, 0.3, 20) == MEM_NPC_IDLE,
          "a new mood waits for the dwell gate");
    check(drive_mood(0.4, 0.2, 0.9, 0.4, 0.2, 0.3, 0.7, 0.3, 45) == MEM_NPC_WORK,
          "and takes over once the gate opens");

    /* Reflexes bypass the gate entirely: a flinch that waits is not a flinch. */
    {
        mem_fx dr[MEM_DRIVES];
        const struct mem_npc *s;

        mem_npc_init();
        mk_drives(dr, 0.9, 0.9, 0.5, 0.5, 0.95, 0.5, 0.5, 0.5);
        s = mem_npc_step(dr);
        check(s->mood == MEM_NPC_AVOID && s->reflex == 2u,
              "a threat at the rail flinches on the first step");

        mem_npc_init();
        mk_drives(dr, 0.5, 0.96, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5);
        s = mem_npc_step(dr);
        check(s->mood == MEM_NPC_REST && s->reflex == 1u,
              "exhaustion at the rail collapses on the first step");
    }
}

static void test_npc_no_flap(void)
{
    mem_fx dr[MEM_DRIVES];
    const struct mem_npc *s;
    unsigned int turns;
    unsigned int worst_stay = 0xFFFFFFFFu;
    unsigned int last;
    unsigned int stay = 0;
    int step;

    /* Two moods within shouting distance, and a drive that wobbles every step:
     * exactly the input that makes a per-step argmax chatter. */
    mem_npc_init();
    s = mem_npc_get();
    last = s->mood;
    for (step = 0; step < 600; step++) {
        double wobble = (step & 1) ? 0.02 : -0.02;

        mk_drives(dr, 0.45 + wobble, 0.25, 0.55, 0.72 + wobble, 0.20, 0.35,
                  0.55, 0.55 + wobble);
        s = mem_npc_step(dr);
        if (s->mood != last) {
            if (stay < worst_stay)
                worst_stay = stay;
            stay = 0;
            last = s->mood;
        }
        stay++;
    }
    turns = s->turns;
    printf("     npc: 600 noisy steps, %u turns, shortest stay %u steps\n",
           turns, worst_stay);
    check(turns <= 8u, "noisy drives do not make the mood chatter");
    check(worst_stay >= 30u, "every mood change waited for the dwell gate");
    check(s->urgency >= 0 && s->urgency <= MEM_FX_ONE,
          "urgency stays in 0..1");
    check(s->gain >= q(0.85) && s->gain <= q(1.15),
          "attention gain stays bounded");
}

/*
 * The mouth.  mem_voice_step is fed a synthetic npc state, because the point
 * under test is the policy, not the selector: when does a mood earn a sentence,
 * when does silence win, and does an outage get said exactly once.
 */
static struct mem_npc vn;

static void voice_set(unsigned int mood, unsigned int reflex)
{
    vn.mood = (mem_u8)mood;
    vn.reflex = (mem_u8)reflex;
    vn.dwell = 0;
    vn.urgency = 0;
    vn.gain = MEM_FX_ONE;
}

/* Run `steps` steps with a fixed mood/link state; return the first cue said
 * (or -1), and confirm each one the way the kernel does. */
static int voice_run(unsigned int mood, unsigned int reflex, int steps,
                     int link_ok, int audio_ok, int *lines)
{
    int first = -1;
    int i;

    voice_set(mood, reflex);
    for (i = 0; i < steps; i++) {
        int cue = mem_voice_step(&vn, link_ok, audio_ok);

        if (cue >= 0) {
            if (first < 0)
                first = cue;
            if (lines)
                (*lines)++;
            mem_voice_confirm((unsigned int)cue);
        }
    }
    return first;
}

static struct mem_report lex_rep(mem_fx energy, mem_fx fatigue)
{
    struct mem_report r;
    unsigned int i;

    memset(&r, 0, sizeof(r));
    for (i = 0; i < MEM_DRIVES; i++)
        r.drives[i] = MEM_FX_ONE / 2;
    r.drives[MEM_DRIVE_ENERGY] = energy;
    r.drives[MEM_DRIVE_FATIGUE] = fatigue;
    return r;
}

/* 跑若干步，返回这期间出现过的第一个词元；没有就是 -1。 */
static int lex_run(const struct mem_report *rep, const struct mem_body *bod,
                   const struct mem_lex_world *w, int steps)
{
    int i;
    int got = -1;

    for (i = 0; i < steps; i++) {
        int c = mem_lex_step_at(rep, bod, w);
        if (c >= 0 && got < 0)
            got = c;
    }
    return got;
}

static void test_lex(void)
{
    struct mem_report full;
    struct mem_report hungry;
    struct mem_report hungrier;
    struct mem_report tired;
    struct mem_lex_world w;

    full = lex_rep(MEM_FX_ONE, 0);
    hungry = lex_rep(16384 /* 0.25 */, 0);
    hungrier = lex_rep(9830 /* 0.15 */, 0);
    tired = lex_rep(MEM_FX_ONE, 49152 /* 0.75 */);
    memset(&w, 0, sizeof(w));

    /* 一个什么都不知道的核没有词。 */
    mem_lex_init();
    check(lex_run(&full, 0, &w, 200) < 0,
          "a fresh core has no word for its state");

    /* 饿要成立够久才准说，说出来的就是"饿"。 */
    mem_lex_init();
    check(lex_run(&hungry, 0, &w, (int)MEM_LEX_HOLD - 1) < 0,
          "hunger has to hold before it is named");
    check(lex_run(&hungry, 0, &w, 4) == MEM_LEX_HUNGRY,
          "a held hunger gets its word");

    /* 同一档只说一次：一直饿不等于一直说话。 */
    mem_lex_confirm(MEM_LEX_HUNGRY);
    check(lex_run(&hungry, 0, &w, 200) < 0,
          "the same hunger is not repeated at the same level");

    /* 更深一档才值得再说一次。 */
    check(lex_run(&hungrier, 0, &w, 60) == MEM_LEX_HUNGRY,
          "a deeper hunger earns a second word");

    /* 负样本：energy 不低，饿过的核也不许说饿。 */
    mem_lex_init();
    check(lex_run(&full, 0, &w, 200) < 0,
          "a fed core never says it is hungry");

    /* 累由 fatigue 触发，与饿互不代劳。 */
    mem_lex_init();
    check(lex_run(&tired, 0, &w, 60) == MEM_LEX_TIRED,
          "high fatigue gets the tired word");

    /* 挡：外部说撞了，还得身体自己认账。 */
    {
        struct mem_body fake;
        memset(&fake, 0, sizeof(fake));
        fake.cap = MEM_FX_ONE;
        fake.energy = MEM_FX_ONE;
        w.hit = 1;
        mem_lex_init();
        check(lex_run(&full, &fake, &w, 10) < 0,
              "a hit the body has no record of is not a word");

        mem_body_init();
        (void)mem_body_step(MEM_FX_ONE, MEM_BODY_HIT_COST);
        memset(&w, 0, sizeof(w));
        w.hit = 1;
        mem_lex_init();
        check(lex_run(&full, mem_body_get(), &w, 1) == MEM_LEX_BLOCKED,
              "a real hit speaks on the step it lands");
    }

    /* 走：没有位姿，速度是别人的说法，不说。 */
    mem_lex_init();
    memset(&w, 0, sizeof(w));
    w.speed = 39322 /* 0.60 */;
    check(lex_run(&full, 0, &w, 60) < 0,
          "speed without a pose is not movement");
    w.posed = 1;
    check(lex_run(&full, 0, &w, 60) == MEM_LEX_MOVING,
          "a posed, moving body gets the moving word");

    /* 到：同样要有位姿，且一步就说，不必等够时间。 */
    mem_lex_init();
    memset(&w, 0, sizeof(w));
    w.arrived = 1;
    check(lex_run(&full, 0, &w, 10) < 0,
          "an arrival without a pose is not believed");
    mem_lex_init();
    memset(&w, 0, sizeof(w));
    w.posed = 1;
    w.arrived = 1;
    check(lex_run(&full, 0, &w, 1) == MEM_LEX_ARRIVED,
          "a posed arrival speaks on the first step");

    /* 事件没被消费就一直算数：设备忙过去之后还得补上。 */
    memset(&w, 0, sizeof(w));
    w.posed = 1;
    w.arrived = 1;
    (void)mem_lex_step_at(&full, 0, &w);
    w.arrived = 0;
    check(mem_lex_step_at(&full, 0, &w) == MEM_LEX_ARRIVED,
          "an arrival stays pending until it is spoken");
    mem_lex_confirm(MEM_LEX_ARRIVED);
    check(mem_lex_step_at(&full, 0, &w) < 0,
          "and is not said twice");

    /* 事件压过状态：又饿又撞，先说撞。 */
    {
        mem_lex_init();
        (void)lex_run(&hungrier, 0, &w, (int)MEM_LEX_HOLD);
        mem_body_init();
        (void)mem_body_step(MEM_FX_ONE, MEM_BODY_HIT_COST);
        memset(&w, 0, sizeof(w));
        w.hit = 1;
        check(mem_lex_step_at(&hungrier, mem_body_get(), &w) == MEM_LEX_BLOCKED,
              "a hit outranks hunger");
    }

    /*
     * 护栏，不是验证："饿"在真实核上说不出来。
     *
     * 把抖动、负载、错误、积压全推到极限，energy 驱动最低也只到 0.48，
     * 而"饿"的线在 0.30。所以不是阈值设高了，是核里没有这个量：它的
     * energy 是一个稳态偏置，不是会耗尽的赤字。机制是通的（上面合成报告
     * 已经验过），缺的是可绑定的真值。
     *
     * 这条断言留给未来：哪天核能把 energy 真的压下去，它会失败，那时候
     * 再来定线。现在把线挪到 0.48 让它"能说"，只是把一个空词装成有内容。
     */
    {
        struct mem_input in;
        struct mem_report r;
        int i;
        int said_hungry = 0;

        mem_init();
        mem_plasticity_set(0);
        mem_lex_init();
        memset(&w, 0, sizeof(w));
        for (i = 0; i < 1500; i++) {
            memset(&in, 0, sizeof(in));
            in.ch[1] = (i & 1) ? MEM_FX_ONE : -MEM_FX_ONE;
            in.ch[2] = MEM_FX_ONE;
            in.ch[3] = MEM_FX_ONE;
            in.ch[4] = 19661;
            in.ch[5] = MEM_FX_ONE;
            in.ch[6] = MEM_FX_ONE;
            in.ch[7] = MEM_FX_ONE;
            in.ch[8] = 13107;
            in.ch[9] = MEM_FX_ONE;
            in.ch[11] = MEM_FX_ONE;
            mem_step(&in, &r);
            if (mem_lex_step_at(&r, 0, &w) == MEM_LEX_HUNGRY)
                said_hungry = 1;
        }
        check(!said_hungry,
              "the core has no energy deficit yet, so it never says hungry");
    }
}

static mem_u32 lcg_next(mem_u32 *s)
{
    *s = *s * 1664525u + 1013904223u;
    return *s;
}

static void test_tick(void)
{
    struct mem_tick t;
    mem_u64 now;
    mem_u64 total;
    mem_u32 i;

    /* 完美等距：一拍一步，不丢时间，落后小于一个周期。 */
    mem_tick_init(&t, 10, 3);
    now = 1000000;
    check(mem_tick_sync(&t, now) == 0, "the first sync only sets the base");
    for (i = 0; i < 1000; i++) {
        now += 100000;
        check(mem_tick_sync(&t, now) == 1,
              "an even 10 Hz clock asks for one step each time");
    }
    check(t.steps == 1000, "and settles exactly a thousand steps");
    check(t.skipped_us == 0, "with nothing dropped");
    check(mem_tick_lag_us(&t, now) < t.period_us,
          "and lags by less than one period");

    /* 60 Hz 帧率驱动同一个 10 Hz 核：步数只能由时间决定，不能由帧数决定。 */
    mem_tick_init(&t, 10, 3);
    now = 0;
    (void)mem_tick_sync(&t, now);
    for (i = 0; i < 6000; i++) {
        now += 16667;
        (void)mem_tick_sync(&t, now);
    }
    check(t.steps >= 999 && t.steps <= 1001,
          "six thousand frames at 60 Hz is a thousand core steps");
    check(t.skipped_us == 0, "a fast frame rate drops nothing");

    /* 抖动 ±5 ms：步数仍然守在时间上。 */
    {
        mem_u32 seed = 12345u;
        mem_u32 max_due = 0;

        mem_tick_init(&t, 10, 3);
        now = 0;
        (void)mem_tick_sync(&t, now);
        for (i = 0; i < 6000; i++) {
            mem_u32 d;
            mem_u32 j = lcg_next(&seed) % 10001u;

            now += 16667u + (mem_u64)j - 5000u;
            d = mem_tick_sync(&t, now);
            if (d > max_due)
                max_due = d;
        }
        check(t.steps >= 997 && t.steps <= 1003,
              "jittered frames still land a thousand steps");
        check(max_due <= 2, "and never need a burst bigger than two");
        check(t.skipped_us == 0, "jitter alone drops nothing");
    }

    /* 一次半秒的卡顿：补到上限就停，剩下的记账丢掉，不雪崩。 */
    mem_tick_init(&t, 10, 3);
    now = 0;
    (void)mem_tick_sync(&t, now);
    for (i = 0; i < 60; i++) {
        now += 16667;
        (void)mem_tick_sync(&t, now);
    }
    total = t.steps;
    now += 500000;
    check(mem_tick_sync(&t, now) == 3, "a half second stall is capped at three");
    check(t.overruns == 1, "and counted as one overrun");
    check(t.skipped_us >= 150000 && t.skipped_us <= 250000,
          "the rest of the stall is dropped, not hidden");
    check(t.steps == total + 3, "the core does not run the whole backlog");

    /* 丢掉的时间永久退出，下一拍不会又被要求补回来。 */
    now += 16667;
    check(mem_tick_sync(&t, now) <= 1, "the dropped time does not come back");

    /* 时钟回退不崩，也不算步。 */
    mem_tick_init(&t, 10, 3);
    (void)mem_tick_sync(&t, 5000000);
    now = 4000000;
    check(mem_tick_sync(&t, now) == 0, "a clock that goes backwards is ignored");
    check(t.regress == 1, "and noted");

    /* 一小时：步数与真实时间只差一个周期的量化，没有累积漂移。 */
    mem_tick_init(&t, 10, 3);
    now = 0;
    (void)mem_tick_sync(&t, now);
    for (i = 0; i < 36000; i++) {
        now += 100000;
        (void)mem_tick_sync(&t, now);
    }
    check(t.steps == 36000, "an hour is thirty-six thousand steps");
    check(now - t.steps * t.period_us < t.period_us,
          "and there is no drift left over");
}

static void test_voice_policy(void)
{
    int lines;

    /* A core that is doing nothing has nothing to say. */
    mem_voice_init();
    check(voice_run(MEM_NPC_IDLE, 0, 200, 1, 1, 0) < 0,
          "an idle core stays quiet");

    /* A mood has to settle before it speaks, and then says it once. */
    mem_voice_init();
    check(voice_run(MEM_NPC_WORK, 0, MEM_VOICE_HOLD - 1, 1, 1, 0) < 0,
          "a fresh mood does not speak before it holds");
    mem_voice_init();
    lines = 0;
    check(voice_run(MEM_NPC_WORK, 0, 300, 1, 1, &lines) == MEM_VOICE_ON_TASK,
          "a held work mood says its line");
    check(lines == 1, "and says it only once while the mood persists");

    /* Moving on to another mood earns a new line. */
    mem_voice_init();
    voice_run(MEM_NPC_WORK, 0, 120, 1, 1, 0);
    check(voice_run(MEM_NPC_SCAN, 0, 120, 1, 1, 0) == MEM_VOICE_LOOK_AROUND,
          "a new mood gets its own line");

    /* Fixed circuits speak at once: a collapse is not something to wait out. */
    mem_voice_init();
    check(voice_run(MEM_NPC_REST, 1, 1, 1, 1, 0) == MEM_VOICE_TIRED,
          "a collapse speaks on the first step");
    mem_voice_init();
    check(voice_run(MEM_NPC_AVOID, 2, 1, 1, 1, 0) == MEM_VOICE_WITHDRAW,
          "a flinch speaks on the first step");

    /* Curiosity has no line: silence is a behaviour. */
    mem_voice_init();
    check(voice_run(MEM_NPC_SEEK, 0, 300, 1, 1, 0) < 0,
          "seeking says nothing");

    /* A connect window is not an outage: the ACL comes up before the media
     * channel is negotiated, and naming that would open every session with
     * "link unstable".  Ten steps of no stream is still just connecting. */
    mem_voice_init();
    check(voice_run(MEM_NPC_IDLE, 0, 10, 1, 0, 0) < 0,
          "the connect window stays quiet");
    check(voice_run(MEM_NPC_IDLE, 0, MEM_VOICE_BAD_HOLD - 11, 1, 0, 0) < 0,
          "and stays quiet until the outage has lasted");

    /* Link up with nothing streaming is a fact, said once per outage. */
    mem_voice_init();
    lines = 0;
    check(voice_run(MEM_NPC_IDLE, 0, 400, 1, 0, &lines) == MEM_VOICE_LINK_SLOW,
          "an outage outranks the mood and speaks once it has held");
    check(lines == 1, "an outage is announced once, not every step");

    /* Recovery re-arms it: a link that flaps twice is reported twice. */
    mem_voice_init();
    voice_run(MEM_NPC_IDLE, 0, MEM_VOICE_BAD_HOLD, 1, 0, 0);
    voice_run(MEM_NPC_IDLE, 0, 1, 1, 1, 0);
    check(voice_run(MEM_NPC_IDLE, 0, MEM_VOICE_BAD_HOLD, 1, 0, 0) ==
              MEM_VOICE_LINK_SLOW,
          "a second outage is reported again");

    /* Silence after a line: the gap is paid in steps, not in intent. */
    mem_voice_init();
    voice_run(MEM_NPC_REST, 1, 1, 1, 1, 0);
    voice_set(MEM_NPC_WORK, 0);
    check(mem_voice_step(&vn, 1, 1) < 0,
          "nothing is said while the gap is owed");
    {
        unsigned int i;
        int heard = 0;

        for (i = 0; i < MEM_VOICE_GAP + MEM_VOICE_HOLD + 4u; i++) {
            int cue = mem_voice_step(&vn, 1, 1);

            if (cue >= 0) {
                heard = cue;
                mem_voice_confirm((unsigned int)cue);
                break;
            }
        }
        check(heard == MEM_VOICE_ON_TASK,
              "and speech resumes once the gap and the hold are paid");
    }
}

/*
 * 技能层不是核的一部分，但它和核共用一套定点原语与一套构建，所以测试放
 * 在这里跑。它要证明的只有一件事：同样的位姿、目标、障碍，两次调用逐位
 * 相同，且方向符号与世界坐标一致（x 右、z 前）。
 */
static void test_skill(void)
{
    struct skill_pose p;
    struct skill_obs obs[2];
    struct skill_out a;
    struct skill_out b;

    /* 六态数值必须与核一致，否则桥接时静默错位。 */
    check((int)SKILL_REST == (int)MEM_NPC_REST && (int)SKILL_IDLE == (int)MEM_NPC_IDLE &&
              (int)SKILL_SCAN == (int)MEM_NPC_SCAN && (int)SKILL_SEEK == (int)MEM_NPC_SEEK &&
              (int)SKILL_WORK == (int)MEM_NPC_WORK && (int)SKILL_AVOID == (int)MEM_NPC_AVOID,
          "skill moods line up with the core");

    p.x = 0;
    p.z = 0;
    p.fx = 0;
    p.fz = MEM_FX_ONE; /* 朝 +z，也就是正前 */

    /* 正前方一米、无遮挡：给油、几乎不打方向。 */
    skill_drive(&p, 1, 0, 0, 0, MEM_FX_ONE, SKILL_WORK, 0, &a);
    check(a.throttle > q(0.5), "a clear target ahead gets throttle");
    check(a.steer > -q(0.1) && a.steer < q(0.1), "and almost no steering");
    check(a.blocked == 0, "nothing in the way");
    check(a.arrived == 0, "and not there yet");

    /* 目标在左（-x）：方向向左，steer 为负，油门要收，但不是停。 */
    skill_drive(&p, 1, 0, 0, -MEM_FX_ONE, 0, SKILL_WORK, 0, &a);
    check(a.steer < -q(0.5), "a target on the left steers left");
    check(a.throttle > 0 && a.throttle < q(0.75), "and eases off while turning");

    /* 目标在右：反过来。 */
    skill_drive(&p, 1, 0, 0, MEM_FX_ONE, 0, SKILL_WORK, 0, &a);
    check(a.steer > q(0.5), "a target on the right steers right");

    /* 背后：分不出左右，但必须打满方向并收油。 */
    skill_drive(&p, 1, 0, 0, 0, -MEM_FX_ONE, SKILL_WORK, 0, &a);
    check(a.steer > q(0.9) || a.steer < -q(0.9), "a target behind turns hard");
    check(a.throttle > 0 && a.throttle < q(0.75), "and does not floor it");

    /* 到点只是事实，不是停车的命令：油门照旧由 mood 给，停不停归动作头。 */
    skill_drive(&p, 1, 0, 0, 0, q(0.05), SKILL_WORK, 0, &a);
    check(a.arrived == 1, "a target underfoot is arrival");
    check(a.throttle > 0, "and arrival does not brake on its own");

    /* 正前方 0.3 m 一根半径 0.1 的柱子：表面 0.2，被挡，停下。 */
    obs[0].x = 0;
    obs[0].z = q(0.3);
    obs[0].r = q(0.1);
    skill_drive(&p, 1, obs, 1, 0, MEM_FX_ONE, SKILL_WORK, 0, &a);
    check(a.blocked == 1, "a post right ahead blocks");
    check(a.throttle < 0, "and the car backs off instead of pushing");

    /* 同样的柱子放到侧方：不挡。 */
    obs[0].x = q(0.4);
    obs[0].z = 0;
    skill_drive(&p, 1, obs, 1, 0, MEM_FX_ONE, SKILL_WORK, 0, &a);
    check(a.blocked == 0, "a post beside the path does not block");

    /* 意图：休息不动，退避往前绕（不倒退），扫描只转不走。 */
    skill_drive(&p, 1, 0, 0, 0, MEM_FX_ONE, SKILL_REST, 0, &a);
    check(a.throttle == 0, "rest does not move");
    skill_drive(&p, 1, 0, 0, 0, MEM_FX_ONE, SKILL_AVOID, 0, &a);
    check(a.throttle > 0, "avoid goes around, not back");
    skill_drive(&p, 1, 0, 0, -MEM_FX_ONE, 0, SKILL_SCAN, 0, &a);
    check(a.throttle == 0 && a.steer < 0, "scan turns in place");

    /* 没有位姿：什么都不做。 */
    skill_drive(&p, 0, 0, 0, 0, MEM_FX_ONE, SKILL_WORK, 0, &a);
    check(a.throttle == 0 && a.steer == 0 && a.arrived == 0,
          "no pose, no motion");

    /* 纯函数：同输入两次调用逐位相同。 */
    obs[0].x = 0;
    obs[0].z = q(0.6);
    obs[0].r = q(0.1);
    skill_drive(&p, 1, obs, 1, q(0.4), MEM_FX_ONE, SKILL_WORK, 0, &a);
    skill_drive(&p, 1, obs, 1, q(0.4), MEM_FX_ONE, SKILL_WORK, 0, &b);
    check(a.throttle == b.throttle && a.steer == b.steer &&
              a.front == b.front && a.blocked == b.blocked &&
              a.arrived == b.arrived,
          "same input, same output, bit for bit");
}

int main(void)
{
    test_math();
    test_determinism();
    test_float_parity();
    test_memory_strata();
    test_link_response();
    test_stability();
    test_footprint();
    test_health();
    test_habit();
    test_body();
    test_predict();
    test_frozen_by_default();
    test_habituation();
    test_hebbian_and_restore();
    test_v4_migration();
    test_growth_preserves();
    test_widen_preserves();
    test_npc_selector();
    test_npc_no_flap();
    test_voice_policy();
    test_lex();
    test_tick();
    test_skill();

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("all memoria core tests passed\n");
    return 0;
}
