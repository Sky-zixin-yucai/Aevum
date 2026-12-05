/*
 * 旷野里的一辆车，由核决定怎么走。
 *
 * 分工写死在这一层：
 *   - 核（memoria）只从 16 个通道里读世界，吐 8 个驱动，选出一种 mood；
 *   - 游荡（roam）读 mood 与位姿，吐一个目标点；
 *   - 技能（skill）读位姿、目标、障碍，吐油门与方向；
 *   - 这里只做两件事：把状态翻译成通道，把油门与方向积分成下一帧的位姿。
 *
 * 没有任何一处替核挑路。换向、停、退，都是上面三层的结果。
 *
 * 两种跑法：
 *   driver            跑 1800 拍，输出 CSV，给轨迹图与读数用
 *   driver --serve    常驻，每拍输出一行 JSON，给页面用
 *
 * 运动学用 double：它属于宿主物理，不是核。核与技能层仍然是 Q16.16。
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#define SLEEP_MS(x) Sleep(x)
#else
#include <unistd.h>
#define SLEEP_MS(x) usleep((x) * 1000)
#endif

#include "mem_npc.h"
#include "mem_math.h"
#include "memoria.h"
#include "roam.h"
#include "skill.h"

#define DT 0.1
#define VMAX 1.6
#define VREV 0.5
#define ACC 2.2
#define WHEELBASE 0.572
#define STEER_MAX 0.45
#define CAR_R 0.42
#define WORLD 24.0
#define STEPS 1800
#define PI 3.14159265358979323846
#define BOUND ((mem_fx)1376256) /* 21 m */

static struct skill_obs obs[SKILL_OBS];
static mem_u32 nobs;

static void put_obs(double x, double z, double r)
{
    if (nobs >= SKILL_OBS)
        return;
    obs[nobs].x = (mem_fx)(x * 65536.0);
    obs[nobs].z = (mem_fx)(z * 65536.0);
    obs[nobs].r = (mem_fx)(r * 65536.0);
    nobs++;
}

/* 几块石头。位置固定，谁能绕过去由核与技能决定，不由这里决定。 */
static void place_rocks(void)
{
    nobs = 0;
    put_obs(6.0, 4.0, 0.9);
    put_obs(-8.0, 2.0, 0.72);
    put_obs(2.0, -7.0, 1.08);
    put_obs(-3.0, -3.0, 0.54);
    put_obs(10.0, -1.0, 0.72);
}

static double clampd(double v, double lo, double hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

struct rig {
    struct roam_state roam;
    struct skill_pose pose;
    struct skill_out out;
    double head;
    double speed;
    double x;
    double z;
    mem_u32 mood;
    mem_u32 hits;
    mem_u32 outs;
    mem_u32 steps;
};

static void rig_init(struct rig *g)
{
    memset(g, 0, sizeof *g);
    mem_init();
    mem_plasticity_set(1);
    roam_init(&g->roam);
    g->pose.fx = MEM_FX_ONE;
    g->pose.fz = 0;
    g->pose.x = 0;
    g->pose.z = 0;
}

/* 一拍。位姿与动作留在 g 里。 */
static void rig_step(struct rig *g, struct mem_report *rep)
{
    struct mem_input in;
    const struct mem_npc *npc;
    mem_u32 hit = 0;
    mem_u32 before;
    unsigned int i;

    memset(&in, 0, sizeof in);
    in.ch[0] = (mem_fx)((g->steps % 600) * 65536u / 600u);
    in.ch[2] = MEM_FX_ONE;
    in.ch[3] = MEM_FX_ONE;
    in.ch[4] = (mem_fx)45875;
    in.ch[6] = (mem_fx)26214;
    in.ch[9] = (mem_fx)6554;
    in.ch[11] = MEM_FX_ONE;

    mem_step(&in, rep);
    npc = mem_npc_step(rep->drives);
    g->mood = npc->mood;

    g->pose.fx = (mem_fx)(cos(g->head) * 65536.0);
    g->pose.fz = (mem_fx)(sin(g->head) * 65536.0);

    /* 先用当前目标算动作；再看这一步到没到，换了目标就重算。 */
    before = g->roam.turns;
    skill_drive(&g->pose, 1, obs, nobs, g->roam.tx, g->roam.tz, g->mood, &g->out);
    roam_step(&g->roam, &g->pose, 1, g->mood, 0, g->out.arrived, BOUND);
    if (g->roam.turns != before)
        skill_drive(&g->pose, 1, obs, nobs, g->roam.tx, g->roam.tz, g->mood, &g->out);

    g->speed += (double)g->out.throttle * ACC * DT;
    g->speed = clampd(g->speed, -VREV, VMAX);
    if (g->out.arrived)
        g->speed *= 0.5;
    if (g->out.blocked && g->speed > 0)
        g->speed *= 0.5;

    g->head += g->speed / WHEELBASE * tan((double)g->out.steer * STEER_MAX) * DT;
    if (g->head > PI)
        g->head -= 2 * PI;
    if (g->head < -PI)
        g->head += 2 * PI;

    g->x += g->speed * cos(g->head) * DT;
    g->z += g->speed * sin(g->head) * DT;

    if (g->x > WORLD || g->x < -WORLD || g->z > WORLD || g->z < -WORLD) {
        g->x = clampd(g->x, -WORLD, WORLD);
        g->z = clampd(g->z, -WORLD, WORLD);
        g->speed *= -0.3;
        hit = 1;
        g->outs++;
    }

    for (i = 0; i < nobs; i++) {
        double ox = (double)obs[i].x / 65536.0;
        double oz = (double)obs[i].z / 65536.0;
        double orr = (double)obs[i].r / 65536.0;
        double dx = g->x - ox;
        double dz = g->z - oz;
        double d = sqrt(dx * dx + dz * dz);
        if (d < orr + CAR_R) {
            double push = (orr + CAR_R) - d;
            if (d > 1e-6) {
                g->x += dx / d * push;
                g->z += dz / d * push;
            }
            g->speed *= -0.3;
            hit = 1;
            g->hits++;
        }
    }

    g->pose.x = (mem_fx)(g->x * 65536.0);
    g->pose.z = (mem_fx)(g->z * 65536.0);
    g->steps++;
    (void)hit;
}

static int run_csv(void)
{
    struct rig g;
    struct mem_report rep;
    unsigned int count[MEM_NPC_COUNT];
    unsigned int i;
    double dist = 0;
    double px = 0;
    double pz = 0;

    memset(count, 0, sizeof count);
    place_rocks();
    rig_init(&g);

    printf("step,t,x,z,head,v,mood,thr,steer,blocked,arrived\n");
    for (i = 0; i < STEPS; i++) {
        rig_step(&g, &rep);
        count[g.mood]++;
        dist += sqrt((g.x - px) * (g.x - px) + (g.z - pz) * (g.z - pz));
        px = g.x;
        pz = g.z;
        if (i % 10 == 0)
            printf("%u,%.1f,%.2f,%.2f,%.2f,%.2f,%s,%.2f,%.2f,%u,%u\n", i,
                   i * DT, g.x, g.z, g.head, g.speed, mem_npc_mood_name(g.mood),
                   (double)g.out.throttle, (double)g.out.steer, g.out.blocked,
                   g.out.arrived);
    }
    fprintf(stderr, "\n--- %u steps, %.0f s ---\n", STEPS, STEPS * DT);
    fprintf(stderr, "path %.1f m, hits %u, out of bounds %u, target turns %u\n",
            dist, g.hits, g.outs, g.roam.turns);
    for (i = 0; i < MEM_NPC_COUNT; i++)
        fprintf(stderr, "  %-6s %5.1f%%\n", mem_npc_mood_name(i),
                100.0 * count[i] / STEPS);
    return 0;
}

static int run_serve(void)
{
    struct rig g;
    struct mem_report rep;
    unsigned int i;

    place_rocks();
    rig_init(&g);

    /* 第一行把场地交出去：页面据此摆石头，不必自己再写一份。 */
    printf("{\"type\":\"world\",\"half\":%.1f,\"obs\":[", WORLD);
    for (i = 0; i < nobs; i++)
        printf("%s[%.2f,%.2f,%.2f]", i ? "," : "",
               (double)obs[i].x / 65536.0, (double)obs[i].z / 65536.0,
               (double)obs[i].r / 65536.0);
    printf("]}\n");
    fflush(stdout);

    for (;;) {
        rig_step(&g, &rep);
        printf("{\"type\":\"pose\",\"t\":%.1f,\"x\":%.3f,\"z\":%.3f,\"h\":%.4f,"
               "\"v\":%.3f,\"mood\":\"%s\",\"thr\":%.3f,\"steer\":%.3f,"
               "\"blocked\":%u,\"arrived\":%u,\"tx\":%.2f,\"tz\":%.2f,"
               "\"hits\":%u}\n",
               g.steps * DT, g.x, g.z, g.head, g.speed, mem_npc_mood_name(g.mood),
               (double)g.out.throttle, (double)g.out.steer, g.out.blocked,
               g.out.arrived, (double)g.roam.tx / 65536.0,
               (double)g.roam.tz / 65536.0, g.hits);
        fflush(stdout);
        SLEEP_MS(100);
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--serve") == 0)
        return run_serve();
    return run_csv();
}
