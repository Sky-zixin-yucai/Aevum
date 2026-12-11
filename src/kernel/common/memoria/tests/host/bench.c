/*
 * 对照实验台。
 *
 * 同一段世界，跑两次：一组只热身一个周期，一组跑满九个周期，然后两组
 * 都在完全相同的第十个周期上被测量。差别只有一个——之前见过多少次。
 *
 * 世界每个周期固定：先安静，再出现"门"，再出现"墙"并撞一下，最后退开。
 * 周期 600 步（60 秒），十个周期十分钟，和真机上的行为谱同量级。
 *
 * 这不是单元测试，输出是给人看的。核是确定性的、没有随机源，所以两组
 * 从同一次 mem_init 出发，权重逐位相同，"同 seed"是天然的。
 */
#include <stdio.h>
#include <string.h>

#include "read_body.h"
#include "write_habit.h"
#include "read_lex.h"
#include "project_math.h"
#include "score_predict.h"
#include "ring.h"

#define PERIOD 600
#define DOOR 11u
#define WALL 22u

struct tally {
    mem_fx caution;
    mem_fx gain_e;
    mem_fx gain_c;
    mem_fx hab_door;
    mem_fx hab_wall;
    mem_fx body;
    mem_fx damage;
    mem_u32 hits;
    mem_u32 words[MEM_LEX_COUNT];
};

/* 按周期内的相位给出这一拍的刺激、错误压力、碰撞与位姿。 */
static mem_u32 world_stim(int ph, mem_fx *err, mem_u32 *hit, mem_fx *impact,
                          struct mem_lex_world *w)
{
    mem_u32 id = 0;

    *err = 0;
    *hit = 0;
    *impact = 0;
    memset(w, 0, sizeof(*w));

    if (ph >= 200 && ph < 400) {
        id = DOOR;
        *err = 6554; /* 0.10：有点紧张，但不算事 */
    } else if (ph >= 400 && ph < 450) {
        id = WALL;
        *err = 32768; /* 0.50：明显不对 */
        if (ph == 400) {
            *hit = 1;
            *impact = 19661; /* 0.30：撞了一下 */
        }
    } else if (ph >= 450) {
        w->posed = 1;
        w->speed = 32768; /* 0.50：在走 */
        if (ph == 450)
            w->arrived = 1; /* 退到了位置 */
    }
    /* 词元层要看到同一份碰撞事实：世界说撞了，身体也记了，它才认。 */
    w->hit = *hit;
    return id;
}

static void run(int warm, struct tally *t)
{
    struct mem_input in;
    struct mem_report r;
    struct mem_lex_world w;
    int step;

    mem_init();
    mem_body_init();
    mem_habit_init();
    mem_lex_init();
    mem_plasticity_set(1);

    memset(t, 0, sizeof(*t));

    for (step = 0; step < (warm + 1) * PERIOD; step++) {
        int ph = step % PERIOD;
        mem_fx err;
        mem_fx impact;
        mem_u32 hit;
        mem_u32 id = world_stim(ph, &err, &hit, &impact, &w);

        memset(&in, 0, sizeof(in));
        in.ch[0] = (mem_fx)(ph * 65536 / PERIOD);
        in.ch[2] = MEM_FX_ONE;
        in.ch[3] = MEM_FX_ONE;
        in.ch[4] = 19661; /* 0.30 */
        in.ch[6] = 13107; /* 0.20 */
        in.ch[9] = err;
        in.ch[11] = MEM_FX_ONE;

        mem_step(&in, &r);
        mem_habit_step(&id, id ? 1u : 0u, hit);
        mem_body_step(6554 /* 0.10：走动不多 */, impact);

        /* 只有最后一个周期进统计：热身段不算。 */
        if (step >= warm * PERIOD) {
            int c;

            t->caution = mem_add(t->caution, r.drives[MEM_DRIVE_CAUTION]);
            t->gain_e = mem_add(t->gain_e, mem_predict_gain(0));
            t->gain_c = mem_add(t->gain_c, mem_predict_gain(1));

            c = mem_lex_step(&w);
            if (c >= 0) {
                t->words[c]++;
                mem_lex_confirm((unsigned)c);
            }
        } else {
            /* 热身段也要把词元消费掉，否则事件会一直挂着。 */
            int c = mem_lex_step(&w);
            if (c >= 0)
                mem_lex_confirm((unsigned)c);
        }
    }

    t->caution = mem_div(t->caution, mem_from_int(PERIOD));
    t->gain_e = mem_div(t->gain_e, mem_from_int(PERIOD));
    t->gain_c = mem_div(t->gain_c, mem_from_int(PERIOD));
    t->hab_door = mem_habit_gain(DOOR);
    t->hab_wall = mem_habit_gain(WALL);
    t->body = mem_body_get()->energy;
    t->damage = mem_body_get()->damage;
    t->hits = mem_body_get()->hits;
}

static double f(mem_fx v)
{
    return (double)v / 65536.0;
}

static void show(const char *name, const struct tally *t)
{
    unsigned int i;

    printf("%-6s caution %.3f  pred %.3f/%.3f  hab door %.2f wall %.2f  "
           "body %.2f dmg %.2f hits %u  words",
           name, f(t->caution), f(t->gain_e), f(t->gain_c), f(t->hab_door),
           f(t->hab_wall), f(t->body), f(t->damage), t->hits);
    for (i = 0; i < MEM_LEX_COUNT; i++)
        printf(" %s=%u", mem_lex_name(i), t->words[i]);
    printf("\n");
}

int main(void)
{
    static const int warms[] = {1, 3, 9, 27};
    struct tally t;
    unsigned int i;

    for (i = 0; i < sizeof(warms) / sizeof(warms[0]); i++) {
        char name[16];

        run(warms[i], &t);
        sprintf(name, "%d", warms[i]);
        show(name, &t);
    }
    return 0;
}
