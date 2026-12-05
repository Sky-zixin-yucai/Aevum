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
 * 运动学用 double：它属于宿主物理，不是核。核与技能层仍然是 Q16.16。
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "mem_npc.h"
#include "mem_math.h"
#include "memoria.h"
#include "roam.h"
#include "skill.h"

#define DT 0.1
#define VMAX 1.2
#define VREV 0.4
#define ACC 1.6
#define WHEELBASE 0.57
#define STEER_MAX 0.45
#define CAR_R 0.16
#define WORLD 24.0
#define STEPS 1800
#define PI 3.14159265358979323846

static struct skill_obs obs[SKILL_OBS];
static mem_u32 nobs;

static void put_obs(mem_fx x, mem_fx z, mem_fx r)
{
    if (nobs >= SKILL_OBS)
        return;
    obs[nobs].x = x;
    obs[nobs].z = z;
    obs[nobs].r = r;
    nobs++;
}

/* 几块石头。位置固定，谁能绕过去由核与技能决定，不由这里决定。 */
static void place_rocks(void)
{
    nobs = 0;
    put_obs((mem_fx)393216, (mem_fx)262144, (mem_fx)32768);    /*  6.0,  4.0, r .5 */
    put_obs((mem_fx)-524288, (mem_fx)131072, (mem_fx)26214);   /* -8.0,  2.0, r .4 */
    put_obs((mem_fx)131072, (mem_fx)-458752, (mem_fx)39322);   /*  2.0, -7.0, r .6 */
    put_obs((mem_fx)-196608, (mem_fx)-196608, (mem_fx)19661);  /* -3.0, -3.0, r .3 */
    put_obs((mem_fx)655360, (mem_fx)-65536, (mem_fx)26214);    /* 10.0, -1.0, r .4 */
}

static double clampd(double v, double lo, double hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

int main(void)
{
    struct roam_state roam;
    struct skill_pose pose;
    struct skill_out out;
    struct mem_input in;
    struct mem_report rep;
    const struct mem_npc *npc;
    double head = 0;
    double speed = 0;
    double origin_x = 0;
    double origin_z = 0;
    double dist = 0;
    double last_x = 0;
    double last_z = 0;
    unsigned int step;
    unsigned int hits = 0;
    unsigned int outs = 0;
    unsigned int mood_count[MEM_NPC_COUNT];
    unsigned int i;

    memset(mood_count, 0, sizeof mood_count);
    place_rocks();

    mem_init();
    mem_plasticity_set(1);
    roam_init(&roam);

    pose.x = 0;
    pose.z = 0;
    pose.fx = MEM_FX_ONE;
    pose.fz = 0;
    memset(&out, 0, sizeof out);

    printf("step,t,x,z,head,v,mood,thr,steer,blocked,arrived\n");

    for (step = 0; step < STEPS; step++) {
        mem_u32 mood;
        mem_u32 hit = 0;

        /* 眼：现在只有一路"链路在、负载不高"的常数，别的通道没有真实来源，
         * 就不假装有。相位是唯一真正在变的输入。 */
        memset(&in, 0, sizeof in);
        in.ch[0] = (mem_fx)((step % 600) * 65536u / 600u);
        in.ch[2] = MEM_FX_ONE;
        in.ch[3] = MEM_FX_ONE;
        in.ch[4] = (mem_fx)45875;
        in.ch[6] = (mem_fx)26214;
        in.ch[9] = (mem_fx)6554;
        in.ch[11] = MEM_FX_ONE;

        mem_step(&in, &rep);
        npc = mem_npc_step(rep.drives);
        mood = npc->mood;
        mood_count[mood]++;

        pose.fx = (mem_fx)(cos(head) * 65536.0);
        pose.fz = (mem_fx)(sin(head) * 65536.0);

        /* 先用当前目标算一遍动作；再用这一步的到点/受阻情况决定要不要
         * 换目标，换了就立刻重算，免得动作落后目标一拍。 */
        {
            mem_u32 before = roam.turns;

            skill_drive(&pose, 1, obs, nobs, roam.tx, roam.tz, mood, &out);
            roam_step(&roam, &pose, 1, mood, hit, out.arrived, (mem_fx)1376256);
            if (roam.turns != before)
                skill_drive(&pose, 1, obs, nobs, roam.tx, roam.tz, mood, &out);
        }

        speed += (double)out.throttle * ACC * DT;
        speed = clampd(speed, -VREV, VMAX);
        if (out.arrived)
            speed *= 0.5;
        if (out.blocked && speed > 0)
            speed *= 0.5;

        head += speed / WHEELBASE * tan((double)out.steer * STEER_MAX) * DT;
        if (head > PI)
            head -= 2 * PI;
        if (head < -PI)
            head += 2 * PI;

        last_x = (double)pose.x / 65536.0;
        last_z = (double)pose.z / 65536.0;

        origin_x += speed * cos(head) * DT;
        origin_z += speed * sin(head) * DT;

        /* 出界当作软墙，并被记成一次撞击；roam 会因此换向。 */
        if (origin_x > WORLD || origin_x < -WORLD || origin_z > WORLD ||
            origin_z < -WORLD) {
            origin_x = clampd(origin_x, -WORLD, WORLD);
            origin_z = clampd(origin_z, -WORLD, WORLD);
            speed *= -0.3;
            hit = 1;
            outs++;
        }

        /* 撞石头：算表面距离，进不去就弹回来。 */
        for (i = 0; i < nobs; i++) {
            double ox = (double)obs[i].x / 65536.0;
            double oz = (double)obs[i].z / 65536.0;
            double orr = (double)obs[i].r / 65536.0;
            double dx = origin_x - ox;
            double dz = origin_z - oz;
            double d = sqrt(dx * dx + dz * dz);
            if (d < orr + CAR_R) {
                double push = (orr + CAR_R) - d;
                if (d > 1e-6) {
                    origin_x += dx / d * push;
                    origin_z += dz / d * push;
                }
                speed *= -0.3;
                hit = 1;
                hits++;
            }
        }

        pose.x = (mem_fx)(origin_x * 65536.0);
        pose.z = (mem_fx)(origin_z * 65536.0);

        dist += sqrt((origin_x - last_x) * (origin_x - last_x) +
                     (origin_z - last_z) * (origin_z - last_z));

        if (step % 10 == 0) {
            printf("%u,%.1f,%.2f,%.2f,%.2f,%.2f,%s,%.2f,%.2f,%u,%u\n", step,
                   step * DT, origin_x, origin_z, head, speed,
                   mem_npc_mood_name(mood), (double)out.throttle,
                   (double)out.steer, out.blocked, out.arrived);
        }
    }

    fprintf(stderr, "\n--- %u steps, %.0f s ---\n", STEPS, STEPS * DT);
    fprintf(stderr, "path %.1f m, hits %u, out of bounds %u, target turns %u\n",
            dist, hits, outs, roam.turns);
    for (i = 0; i < MEM_NPC_COUNT; i++)
        fprintf(stderr, "  %-6s %5.1f%%\n", mem_npc_mood_name(i),
                100.0 * mood_count[i] / STEPS);
    return 0;
}
