/*
 * 避障本能的验收：不接核、不接游荡，只看技能层这一条反射。
 *
 * 四个场景：
 *   1 正前直线接近，必须提前转向、不撞；
 *   2 左前方 45°，必须往右躲，不是原地退；
 *   3 窄口，要么过去，要么明确后退，不许在口上抽；
 *   4 同一侧危情反复出现，增益衰减；撤离后恢复。
 *
 * 第 4 条是习惯化的另一半：没有它，同一块石头会越躲越敷衍。
 */
#include <math.h>
#include <stdio.h>

#include <string.h>

#include "pick_safe.h"

#define DT 0.1
#define VMAX 1.6
#define VREV 0.5
#define ACC 2.2
#define WHEELBASE 0.572
#define STEER_MAX 0.45
#define CAR_R 0.42
#define PI 3.14159265358979323846

static int g_fail;

static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        g_fail = 1;
}

static double clampd(double v, double lo, double hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static mem_fx fx(double v)
{
    return (mem_fx)(v * 65536.0);
}

struct car {
    struct skill_pose pose;
    struct skill_out out;
    struct skill_avoid avoid;
    double head;
    double speed;
    double x;
    double z;
};

static void car_init(struct car *c, double x, double z, double head)
{
    memset(c, 0, sizeof *c);
    c->x = x;
    c->z = z;
    c->head = head;
    skill_avoid_init(&c->avoid);
}

static void car_step(struct car *c, const struct skill_obs *obs, mem_u32 nobs,
                     double tx, double tz, mem_u32 mood, unsigned *hits)
{
    c->pose.x = fx(c->x);
    c->pose.z = fx(c->z);
    c->pose.fx = fx(cos(c->head));
    c->pose.fz = fx(sin(c->head));

    skill_drive(&c->pose, 1, obs, nobs, fx(tx), fx(tz), mood, &c->avoid, &c->out);

    c->speed += (double)c->out.throttle * ACC * DT;
    c->speed = clampd(c->speed, -VREV, VMAX);
    if (c->out.blocked && c->speed > 0)
        c->speed *= 0.5;

    c->head += c->speed / WHEELBASE * tan((double)c->out.steer * STEER_MAX) * DT;
    if (c->head > PI)
        c->head -= 2 * PI;
    if (c->head < -PI)
        c->head += 2 * PI;

    c->x += c->speed * cos(c->head) * DT;
    c->z += c->speed * sin(c->head) * DT;

    if (hits != 0) {
        mem_u32 i;

        for (i = 0; i < nobs; i++) {
            double ox = (double)obs[i].x / 65536.0;
            double oz = (double)obs[i].z / 65536.0;
            double orr = (double)obs[i].r / 65536.0;
            double dx = c->x - ox;
            double dz = c->z - oz;
            double d = sqrt(dx * dx + dz * dz);

            if (d < orr + CAR_R) {
                double push = (orr + CAR_R) - d;

                if (d > 1e-6) {
                    c->x += dx / d * push;
                    c->z += dz / d * push;
                }
                c->speed *= -0.3;
                (*hits)++;
            }
        }
    }
}

/* 场景 1：正前 3.0 m、半径 0.25 的石头，目标在正前方 8 m。 */
static void case_head_on(void)
{
    struct skill_obs obs[1];
    struct car c;
    unsigned hits = 0;
    double min_surf = 1e9;
    int i;

    obs[0].x = fx(0);
    obs[0].z = fx(3.0);
    obs[0].r = fx(0.25);

    car_init(&c, 0, 0, PI / 2);
    for (i = 0; i < 120; i++) {
        double d;

        car_step(&c, obs, 1, 0, 8.0, SKILL_WORK, &hits);
        d = sqrt(c.x * c.x + (c.z - 3.0) * (c.z - 3.0)) - 0.25;
        if (d < min_surf)
            min_surf = d;
    }

    printf("  head-on: min surface %.2f m, hits %u, end (%.2f, %.2f), thr %.2f\n",
           min_surf, hits, c.x, c.z, (double)c.out.throttle / 65536.0);
    check(hits == 0, "head-on stone is not hit");
    check(min_surf > 0.50, "surface never comes closer than 0.50 m");
    check(c.z > 3.2, "and the car gets past it");
}

/* 场景 2：左前方 45° 的石头，必须往右躲。 */
static void case_left_oblique(void)
{
    struct skill_obs obs[1];
    struct car c;
    unsigned hits = 0;
    double max_steer = 0;
    int i;

    obs[0].x = fx(-1.5);
    obs[0].z = fx(1.5);
    obs[0].r = fx(0.25);

    car_init(&c, 0, 0, PI / 2);
    for (i = 0; i < 60; i++) {
        double s;

        car_step(&c, obs, 1, 0, 6.0, SKILL_WORK, &hits);
        s = (double)c.out.steer / 65536.0;
        if (s > max_steer)
            max_steer = s;
    }

    printf("  left oblique: max steer %.2f, hits %u, end (%.2f, %.2f)\n",
           max_steer, hits, c.x, c.z);
    check(max_steer > 0.3, "an obstacle on the left steers right");
    check(hits == 0, "and does not clip it");
}

/* 场景 3：两侧各一块石头夹出 1.0 m 的口。 */
static void case_gap(void)
{
    struct skill_obs obs[2];
    struct car c;
    unsigned hits = 0;
    double last_steer = 0;
    int flips = 0;
    int i;

    obs[0].x = fx(-1.0);
    obs[0].z = fx(3.0);
    obs[0].r = fx(0.25);
    obs[1].x = fx(1.0);
    obs[1].z = fx(3.0);
    obs[1].r = fx(0.25);

    car_init(&c, 0, 0, PI / 2);
    for (i = 0; i < 160; i++) {
        double s;

        car_step(&c, obs, 2, 0, 7.0, SKILL_WORK, &hits);
        s = (double)c.out.steer / 65536.0;
        if ((s > 0.05 && last_steer < -0.05) || (s < -0.05 && last_steer > 0.05))
            flips++;
        if (fabs(s) > 0.05)
            last_steer = s;
        if (c.out.arrived)
            break; /* 到点就停：之后是返航收敛，与避障无关 */
    }

    printf("  gap 1.5 m: hits %u, steer flips %d, end (%.2f, %.2f)\n", hits,
           flips, c.x, c.z);
    check(hits == 0, "the gap is not forced");
    check(flips <= 6, "and the car does not dither at the mouth");
}

/* 场景 4：习惯化与恢复。纯函数调用，不积分位姿。 */
static void case_habituation(void)
{
    struct skill_obs obs[1];
    struct skill_pose p;
    struct skill_out out;
    struct skill_avoid av;
    mem_fx low;
    int i;

    memset(&p, 0, sizeof p);
    p.fx = MEM_FX_ONE;
    p.fz = 0;
    obs[0].x = fx(0.5);
    obs[0].z = fx(0);
    obs[0].r = fx(0.1);

    skill_avoid_init(&av);
    for (i = 0; i < 30; i++)
        skill_drive(&p, 1, obs, 1, MEM_FX_ONE, 0, SKILL_WORK, &av, &out);
    low = out.gain;

    obs[0].x = fx(5.0); /* 撤离 */
    for (i = 0; i < 20; i++)
        skill_drive(&p, 1, obs, 1, MEM_FX_ONE, 0, SKILL_WORK, &av, &out);

    printf("  habituation: gain %.3f after 30, %.3f after 20 calm\n",
           (double)low / 65536.0, (double)out.gain / 65536.0);
    check(low < (mem_fx)36045, "repeated danger drives the gain below 0.55");
    check(out.gain > (mem_fx)52429, "and calm brings it back above 0.80");
}

int main(void)
{
    printf("avoidtest: instinct only, no core\n");
    case_head_on();
    case_left_oblique();
    case_gap();
    case_habituation();
    if (g_fail) {
        printf("avoidtest: FAIL\n");
        return 1;
    }
    printf("avoidtest: PASS\n");
    return 0;
}
