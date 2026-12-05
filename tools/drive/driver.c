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
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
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
    struct skill_avoid avoid;
    struct skill_pose pose;
    struct skill_out out;
    mem_u32 avoid_prints;
    double head;
    double speed;
    double x;
    double z;
    mem_u32 mood;
    mem_u32 hits;
    mem_u32 outs;
    mem_u32 steps;
};

static char g_state[512];
static volatile sig_atomic_t g_stop;
static unsigned char *g_blob;
static size_t g_blob_cap;

static void on_stop(int sig)
{
    (void)sig;
    g_stop = 1;
}

/*
 * 快照只装核。车站在哪里是这个世界的事，不是核的事，所以它单独一行落在
 * 快照旁边，换二进制时两边一起读，画面不会跳回原点。
 */
static void state_save(const struct rig *g)
{
    char side[600];
    FILE *f;
    mem_u32 need;
    mem_u32 n;

    if (g_state[0] == 0)
        return;
    need = mem_checkpoint_bytes();
    /* 读进来的旧文件按旧布局分配，写回去得按现在的布局要地方。 */
    if (!g_blob || g_blob_cap < (size_t)need) {
        free(g_blob);
        g_blob = (unsigned char *)malloc(need);
        g_blob_cap = g_blob ? (size_t)need : 0u;
    }
    if (!g_blob)
        return;
    n = mem_checkpoint(g_blob, need);
    if (n == 0)
        return;
    f = fopen(g_state, "wb");
    if (!f)
        return;
    fwrite(g_blob, 1u, n, f);
    fclose(f);

    snprintf(side, sizeof side, "%s.rig", g_state);
    f = fopen(side, "w");
    if (!f)
        return;
    /* 走到哪、朝哪、还有多远的一段：这些都是"被打断的地方"，一起落下来，
       换二进制时接得上，不用从头再挑一次方向。 */
    fprintf(f, "%.6f %.6f %.6f %.6f %u %u %u %.0f %.0f %u %u %u %u\n", g->x,
            g->z, g->head, g->speed, g->steps, g->hits, g->outs,
            (double)g->roam.tx, (double)g->roam.tz, g->roam.have, g->roam.leg,
            g->roam.taps, g->roam.turns);
    fclose(f);
}

static void state_load(struct rig *g)
{
    char side[600];
    const struct mem_restore_info *ri;
    FILE *f;
    long sz;
    double tx;
    double tz;
    size_t got;

    if (g_state[0] == 0)
        return;
    f = fopen(g_state, "rb");
    if (!f) {
        fprintf(stderr, "state: %s not there, starting from nothing\n", g_state);
        return;
    }
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 4L * 1024 * 1024) {
        fclose(f);
        fprintf(stderr, "state: %s has no sane size, ignored\n", g_state);
        return;
    }
    g_blob = (unsigned char *)malloc((size_t)sz);
    if (!g_blob) {
        fclose(f);
        return;
    }
    g_blob_cap = (size_t)sz;
    got = fread(g_blob, 1u, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz || mem_restore(g_blob, (mem_u32)sz) != 0) {
        fprintf(stderr, "state: %s did not restore, starting from nothing\n",
                g_state);
        return;
    }
    ri = mem_restore_last();
    fprintf(stderr, "state: restored %ld B, v%u -> v%u, %u migration(s), "
                    "carried status %u\n",
            sz, ri->version_in, ri->version_out, ri->migrations,
            ri->carried_status);
    fprintf(stderr, "state: %u units, %u wide, %u steps that moved weights, "
                    "habituation %.3f\n",
            mem_units(), mem_hid(), mem_plasticity_get()->hebb_steps,
            (double)mem_plasticity_get()->habituation / 65536.0);

    snprintf(side, sizeof side, "%s.rig", g_state);
    f = fopen(side, "r");
    if (!f)
        return;
    if (fscanf(f, "%lf %lf %lf %lf %u %u %u", &g->x, &g->z, &g->head,
               &g->speed, &g->steps, &g->hits, &g->outs) != 7) {
        fprintf(stderr, "state: %s unreadable, pose left at the origin\n", side);
        fclose(f);
        return;
    }
    /* 老的一行只有七项：那时还没存目标，读不到就让它自己重新挑一段。 */
    if (fscanf(f, "%lf %lf %u %u %u %u", &tx, &tz, &g->roam.have, &g->roam.leg,
               &g->roam.taps, &g->roam.turns) == 6) {
        g->roam.tx = (mem_fx)tx;
        g->roam.tz = (mem_fx)tz;
    }
    fclose(f);
    g->pose.fx = (mem_fx)(cos(g->head) * 65536.0);
    g->pose.fz = (mem_fx)(sin(g->head) * 65536.0);
    g->pose.x = (mem_fx)(g->x * 65536.0);
    g->pose.z = (mem_fx)(g->z * 65536.0);
}

static void rig_init(struct rig *g)
{
    memset(g, 0, sizeof *g);
    mem_init();
    mem_plasticity_set(1);
    roam_init(&g->roam);
    skill_avoid_init(&g->avoid);
    g->pose.fx = MEM_FX_ONE;
    g->pose.fz = 0;
    g->pose.x = 0;
    g->pose.z = 0;
    state_load(g);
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
    skill_drive(&g->pose, 1, obs, nobs, g->roam.tx, g->roam.tz, g->mood, &g->avoid, &g->out);
    roam_step(&g->roam, &g->pose, 1, g->mood, 0, g->out.arrived, BOUND);
    if (g->roam.turns != before)
        skill_drive(&g->pose, 1, obs, nobs, g->roam.tx, g->roam.tz, g->mood, &g->avoid, &g->out);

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

    /* 前 20 次避障打一行：石头在哪一侧、打多少方向、增益被压到多少。 */
    if ((g->out.gain < MEM_FX_ONE || g->out.blocked) && g->avoid_prints < 20u) {
        g->avoid_prints++;
        fprintf(stderr, "avoid: front=%.2f thr=%.2f steer=%.2f gain=%.2f\n",
                (double)g->out.front, (double)g->out.throttle,
                (double)g->out.steer, (double)g->out.gain);
    }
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
    signal(SIGINT, on_stop);
    signal(SIGTERM, on_stop);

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
        /* 每五秒落一次：杀进程不带商量，不能只指望退出那一拍。 */
        if (g.steps % 50u == 0u)
            state_save(&g);
        if (g_stop)
            break;
        SLEEP_MS(100);
    }
    state_save(&g);
    fprintf(stderr, "state: saved on the way out\n");
    return 0;
}

int main(int argc, char **argv)
{
    int serve = 0;
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--serve") == 0) {
            serve = 1;
        } else if (strcmp(argv[i], "--state") == 0 && i + 1 < argc) {
            snprintf(g_state, sizeof g_state, "%s", argv[++i]);
        }
    }
    /* 哪个二进制在跑，日志里要认得出，不然"换了没有"没法核对。 */
    fprintf(stderr, "build: %s %s\n", __DATE__, __TIME__);
    if (serve)
        return run_serve();
    return run_csv();
}
