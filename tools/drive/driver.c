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
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <io.h>
#define SLEEP_MS(x) Sleep(x)
#define NOW_MS() ((unsigned long long)GetTickCount64())
#else
#include <unistd.h>
#include <time.h>
#define SLEEP_MS(x) usleep((x) * 1000)
static unsigned long long NOW_MS(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000ull + (unsigned long long)ts.tv_nsec / 1000000ull;
}
#endif

#include "shape.h"   /* 形状档：BP_VOCAB / BP_EMB 等从这里取，不再靠命令行 -D 传 */
#include "score_mood.h"
#include "project_math.h"
#include "base_family.h"
#include "ring.h"
#include "pick_goal.h"
#include "pick_safe.h"
#include "think.h"
#include "gramlib.h"
#include "apply_act.h"
#include "lang.h"      /* 语言侧入口：bp_forward 拿隐状态，行为读它 */

#define DT 0.1
#define VMAX 3.0
#define VREV 0.8
#define ACC 9.0
/* 阻力两项：空气随速度平方近似成线性，滚阻按接地常数。一起决定稳态车速。 */
#define DRAG 2.2
#define ROLL 0.60
#define WHEELBASE 0.572
#define STEER_MAX 0.45
#define CAR_R 0.42
#define WORLD 14.0
#define GOAL_NEAR 2.0   /* 目标最近放在几米外：太近一步就到，奖励没意义 */
#define GOAL_FAR 6.5
#define GOAL_SPREAD 2.2 /* 目标只落在车头正前方这个半角内，不必原地掉头 */
#define STEPS 1800

/*
 * 停不停、在哪停，是意图，归核与动作头判断。这里不设"到点刹停"：
 * 2026-12-06 试过加 SETTLE_TICKS，被指出来是替智能做决定——技能只提供
 * 能停、能退的动作，什么时候用不归它管。
 */

/*
 * 矫正夹子。像驼背戴背夹子：不改想法，只让坏动作做不出来。戴够一段时间，
 * 权重上留下痕，习惯就成形，那时候把这一段整块删掉，看它还直不直。
 * 夹的是"倒车"：退得再急也只到 0.2 m/s，退不远，只能在原地转向绕着走。
 *
 * 已摘。权重里本来就有倒车（.act 的 cos(rel) 项为负），夹子把它压成
 * 0.2 m/s，等于没有这个技能。
 */
#define CORRECTION_BRACKET 0
#if CORRECTION_BRACKET
#define VREV_USED 0.20
#else
#define VREV_USED VREV
#endif
/*
 * 夹子戴不戴，启动时定：默认照着 VREV_USED 夹，带 --no-bracket 就摘掉，
 * 倒车回到满量程。同一份权重两边都能跑，才比得出夹子到底改了什么。
 */
static double vrev_used = VREV_USED;
#define PI 3.14159265358979323846
/*
 * 奖励余味：被夸之后三十拍内偏置口抬起来。一拍就给到 1.5，然后线性落回 1.0，
 * 好让"那一下动作"和"那一下好"在同一段时间里对上，而不是散在一秒之外。
 */
#define RW_PULSE 30u
/*
 * 休息记账的门槛。原来只要 mood 从别处跳进 REST 就记一分，可卡住时 mood
 * 会在 REST 与 SEEK 之间按拍来回抖，一跳一记——实测 60 拍记了 30 次，动作
 * 头学到的就是"别动"。现在要求真的歇住：连续 REST 满 REST_HOLD 拍才算一次，
 * 记完冷却 REST_COOL 拍，抖着来回跳的一次都记不上。
 */
#define REST_HOLD 8u
#define REST_COOL 30u
#define BOUND ((mem_fx)327680) /* 5 m */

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

/*
 * 一条射线打出去，看最近的树表面还有多远，归一化成 0..1（1 = reach 内无遮挡）。
 * 只算"擦得到的"：树心在后方、或者横向偏出车身加树半径的，不算遮挡。
 *
 * reach 取一米，和 skill 层的 SKILL_FAR 对齐：那边 front 在 1 m 外就是满值，
 * 早先按 6.5 m 归一，两米外只给三成油，车爬不动，一直停在树前。
 */
#define CLEAR_REACH 1.0

static double ray_clear(double x, double z, double dx, double dz, double reach)
{
    unsigned int i;
    double best = reach;

    for (i = 0; i < nobs; i++) {
        double ox = (double)obs[i].x / 65536.0;
        double oz = (double)obs[i].z / 65536.0;
        double orr = (double)obs[i].r / 65536.0;
        double rx = ox - x;
        double rz = oz - z;
        double t = rx * dx + rz * dz;
        double p;

        if (t <= 0.0)
            continue;
        p = rx * dz - rz * dx;
        if (p < 0.0)
            p = -p;
        if (p > orr + CAR_R)
            continue;
        if (t - orr < best)
            best = t - orr;
    }
    if (best < 0.0)
        best = 0.0;
    if (best > reach)
        best = reach;
    return best / reach;
}

/* 一片松林。同一颗种子撒出来的位置每次都一样，谁能绕过去由核与技能决定，
   不由这里决定。树与树之间留的缝比车宽一倍多，林子穿得过去。 */
static mem_u32 g_seed;
/* 林子的种子。默认值就是原来写死的那个；bench 换种子才动它。 */
static unsigned int g_forest_seed = 20261205u;
/* 跑分时闭嘴：前 60 拍的 dh、前 20 次避障那些是给人看的，不是给 csv 看的。 */
static int g_quiet;

static mem_u32 forest_rand(void)
{
    g_seed = g_seed * 1103515245u + 12345u;
    return (g_seed >> 16) & 0x7fffu;
}

/* 树与树之间的最小净空。默认 2.6 是现在这套林子的留白；跑分可以调小，
   把局面压得更挤，用来看"任务变难之后它还需不需要更多容量"。 */
static double g_gap = 2.6;

static void place_forest(void)
{
    unsigned int tries;
    unsigned int i;

    nobs = 0;

    /* 外围一圈松林：林子的边界，也是画面里最像森林的那一层。 */
    g_seed = g_forest_seed;
    for (tries = 0; tries < 8000u && nobs < SKILL_OBS; tries++) {
        double ang = (double)(forest_rand() % 1000u) / 1000.0 * 2.0 * 3.14159265358979;
        /* 两道林带夹着跑道：内带贴里圈，外带往外退，中间给车留出一米多的净空。 */
        double rad = (forest_rand() & 1u)
                      ? 2.4 + (double)(forest_rand() % 1000u) / 1000.0 * 0.7
                      : 7.8 + (double)(forest_rand() % 1000u) / 1000.0 * 1.5;
        double x = cos(ang) * rad;
        double z = sin(ang) * rad;
        double r = 0.52 + (double)(forest_rand() % 40u) / 100.0;
        int ok = 1;

        for (i = 0; i < nobs; i++) {
            double ox = (double)obs[i].x / 65536.0;
            double oz = (double)obs[i].z / 65536.0;
            double orr = (double)obs[i].r / 65536.0;
            double dx = x - ox;
            double dz = z - oz;
            if (sqrt(dx * dx + dz * dz) < r + orr + g_gap) {
                ok = 0;
                break;
            }
        }
        if (ok)
            put_obs(x, z, r);
    }
    fprintf(stderr, "forest: %u trees in %.0f m square\n", nobs, WORLD * 2.0);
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
    double load;
    double prev_dist;   /* 上一拍到目标的距离，用来算每拍进度 */
    double prog;        /* 这一拍的进度，正数是在靠近 */
    mem_u32 mood;
    mem_u32 hits;
    mem_u32 outs;
    mem_u32 steps;
    mem_u32 rewards;
    mem_u32 was_arrived;
    mem_u32 was_rest;
    mem_u32 rest_run;      /* 这一串连续休息已经几拍，抖到别处就归零 */
    mem_u32 rest_at;       /* 上次因休息记账的步数，冷却用 */
    mem_u32 rw_pulse;      /* 刚被奖励的余味，按拍衰减，叠到偏置口上 */
    mem_u32 touch;         /* 上一拍是否在接触，用来抓碰撞的上升沿 */
    mem_u32 hit_ep;        /* 碰撞段数：贴住磨二十拍只算一次 */
    mem_u32 run;           /* 当前这段贴住已经几拍 */
    mem_u32 run_max;       /* 最长的一段 */
    mem_u32 dead;          /* 撞上了，这一趟结束 */
};

/* 挑一个车此刻够得着的目标：落在车头前半个扇面里、空地、还不贴边。
   挑不出来就交给 roam 自己的随机点，反正核会照着走。 */
static int pick_goal(struct rig *g, double *gx, double *gz)
{
    unsigned int k;
    unsigned int i;
    double lim = WORLD - 1.2;

    for (k = 0; k < 32u; k++) {
        double a = g->head + ((double)(forest_rand() % 1000u) / 1000.0 * 2.0 - 1.0) * GOAL_SPREAD;
        double r = GOAL_NEAR + (double)(forest_rand() % 1000u) / 1000.0 * (GOAL_FAR - GOAL_NEAR);
        double x = g->x + cos(a) * r;
        double z = g->z + sin(a) * r;
        int ok = 1;

        if (x < -lim || x > lim || z < -lim || z > lim)
            continue;
        for (i = 0; i < nobs; i++) {
            double ox = (double)obs[i].x / 65536.0;
            double oz = (double)obs[i].z / 65536.0;
            double orr = (double)obs[i].r / 65536.0;
            double dx = x - ox;
            double dz = z - oz;
            if (sqrt(dx * dx + dz * dz) < orr + CAR_R + 0.40) {
                ok = 0;
                break;
            }
        }
        if (ok) {
            *gx = x;
            *gz = z;
            return 1;
        }
    }
    return 0;
}

static char g_state[512];
/*
 * 主件是 BPRT 时，落盘也必须按 BPRT 写回。mem_checkpoint 写的是 MCPK，
 * 拿它去盖 BPRT，权重段会被整段换掉——主件就是这么被写成老档的。
 */
static int g_bpt;
/*
 * 快照段 4 带回的词表副本（器官数据）：有了它，这份件自己就带着字面，
 * 不必依赖盘上的 txt。权重不在这里——两种权重都在段 1。
 */
static char (*g_vocab_org)[24];

/* 嘴环已删：这台不再有固定的 128 词发声器。说话要由模型自己给分数。 */
/* 无限思考环：开不开、每拍想几步。默认关，--think 打开。 */
static int g_think = 0;
static int g_lang;             /* 语言前向每拍在核里跑（--lang） */
static int g_hprobe;           /* 隐状态诊断口：打一次就退（--hprobe） */
static mem_u32 g_think_budget = 24;
/* 诊断用：把心情钉死在某个值上跑一段，看这一层到底管不管事。-1 为不干预。 */
static int g_force_mood = -1;
/* 动作头接管比例：0 全听 skill，1 全听动作头。 */
static double g_act_mix = 0.0;

/*
 * 增长：只长"能落盘的那一格"。
 *
 * 判据用撞树率。撞树是"看见了却没躲开"，是动作头容量不够唯一能直接看见的
 * 证据——别的信号（奖励多少、走得远近）都掺着林子这一趟的运气。一个窗口
 * （CAPW_WIN 拍）里撞够 CAPW_HIT 次，就加一位专家。
 *
 * 新专家从当前那位复制出来，加进去那一拍输出不变（函数保持），不是推倒重来；
 * 长完冷却 CAPW_COOL 拍，防着刚长一位又立刻再长。
 *
 * 为什么只加专家、不加基：专家表整张落在 <主件>.exps 里，长了几位就装回来
 * 几位，留得住；基的系数（act_uw / act_eua）不在任何器官文件里，加了重启就
 * 丢，那是长着玩。要加基得先扩器官格式，不在这里顺手做。
 */
#define CAPW_WIN    1200u
#define CAPW_HIT    6u
#define CAPW_COOL   6000u
#define CAPW_MAXEXP 16u

struct capw {
    mem_u32 on;     /* 1 才长；ACT_GROW=0 关掉 */
    mem_u32 win;    /* 一个窗口多少拍（ACT_GWIN 可改） */
    mem_u32 hit;    /* 窗口内撞够几次算"躲不开"（ACT_GHIT 可改） */
    mem_u32 from;   /* 本窗口起于哪一拍 */
    mem_u32 seen;   /* 上一窗口末尾的累计撞树数 */
    mem_u32 last;   /* 上一次增长发生在哪一拍 */
    mem_u32 grew;   /* 一共长了几位；0 表示还没长过 */
    mem_u32 quiet;  /* 到顶之后那句"先不再长"只报一次 */
};
static struct capw g_cw;

static void cap_tick(struct rig *g)
{
    mem_u32 now = g->steps;
    mem_u32 dh;
    mem_u32 e;

    if (!g_cw.on)
        return;
    /* 步数或撞树计数被复位过（--bench 每轮清一次）：本窗口作废，重挂。 */
    if (now < g_cw.from || g->hits < g_cw.seen) {
        g_cw.from = now;
        g_cw.seen = g->hits;
        return;
    }
    if (now - g_cw.from < g_cw.win)
        return;

    dh = g->hits - g_cw.seen;
    g_cw.seen = g->hits;
    g_cw.from = now;
    if (dh < g_cw.hit)
        return;
    if (g_cw.grew != 0u && now - g_cw.last < CAPW_COOL)
        return;

    e = act_experts();
    if (e >= CAPW_MAXEXP) {
        if (!g_cw.quiet) {
            g_cw.quiet = 1u;
            fprintf(stderr, "capw: 专家已到 %u 位，这一段仍撞 %u 次；先不再长\n",
                    e, dh);
        }
        return;
    }
    act_grow_to(e + 1u);
    if (act_experts() > e) {
        g_cw.last = now;
        g_cw.grew++;
        fprintf(stderr, "capw: %u 拍撞 %u 次 -> 专家 %u 长到 %u；"
                        "动作头 %u 个数，专家表 %u 个数\n",
                g_cw.win, dh, e, act_experts(),
                (unsigned)((mem_u32)act_width() * act_nin_of() + act_width()),
                (unsigned)(act_experts() * act_expert_rec()));
    }
}

/*
 * 器官指纹：把当前动作头的权值与偏置扫一遍卷成一个数，只读不改。
 *
 * 为什么要它：动作头的学习结果原来只能从"跑得好不好"间接猜，撞得少了也
 * 可能只是这一趟林子运气好。指纹前后一致，说明这一跑根本没动过器官；
 * 变了，才是真的更新过。宽度只从 act_nin_of / act_width 取，不另立常数。
 */
static unsigned int act_fp(void)
{
    mem_fx *w = act_w();
    mem_fx *b = act_b();
    mem_u32 nw = (mem_u32)act_width() * act_nin_of();
    mem_u32 i;
    unsigned int h = 2166136261u;

    if (!w || !b)
        return 0u;
    for (i = 0; i < nw; i++)
        h = (h ^ (unsigned int)w[i]) * 16777619u;
    for (i = 0; i < (mem_u32)act_width(); i++)
        h = (h ^ (unsigned int)b[i]) * 16777619u;
    return h;
}

/* 这一跑结过几次账、入口指纹是多少，出口处一起对。 */
static unsigned int act_fp_0;
static unsigned int act_cr_n;

/*
 * 记账探针：act_credit 原来只在 mix>0 时发，不看这一拍动作头到底上没上场
 * （turn 非零时下面整段混合被跳过，动作头那一份是空账）。这里把当时的
 * turn 和记账之后的指纹一起打出来，空账就当场看得见。
 */
static void act_credit_probe(mem_fx r, unsigned turn, const char *why)
{
    act_credit(r);
    act_cr_n++;
    if (act_cr_n <= 48u)
        fprintf(stderr, "actcrd: why=%s r=%.2f turn=%u mix=%.2f steps=%u fp=%08x\n",
                why, (double)r / 65536.0, (unsigned)turn, g_act_mix,
                act_steps(), act_fp());
}
/* 撞上就结束这一趟，不再按拍扣分。默认开：实测撞频率减半、到点与进度都涨。 */
static int g_epi = 1;
/* 上一拍的动作与速度。动作头原来只看当下，退半米就翻回油门。 */
static mem_fx g_prev_thr = 0;
static mem_fx g_prev_steer = 0;
static double g_prev_speed = 0.0;
/*
 * 停-打-走。
 *
 * 车被卡住时，现在只有技能层那一脚"躲不开就退"：退是撞出来的反应，
 * 不是决定。真的窄处挪车是三件事——先停住，再把方向打到要的角度，
 * 最后才决定往前还是往后。停下来是这里唯一能让轮子"白打"的时刻：
 * 速度为零时打满方向不花一分钱，起步那一下车头就已经偏过去了。
 *
 * 状态：0 正常，1 停住打轮，2 起步（前进或倒车）。
 */

static mem_u32 g_turn_fire;
static mem_u32 g_turn_prev;
static volatile sig_atomic_t g_stop;
static unsigned char *g_blob;
static size_t g_blob_cap;

static void on_stop(int sig)
{
    (void)sig;
    g_stop = 1;
}

static mem_u32 le32(const unsigned char *p)
{
    return (mem_u32)p[0] | ((mem_u32)p[1] << 8) |
           ((mem_u32)p[2] << 16) | ((mem_u32)p[3] << 24);
}

/* 在容器里找某个段的 payload 偏移与长度；找不到返回 0。
 * 头 96 字节、段表紧接着头，每段前带 {id, bytes}，段与段串着排。 */
static int seg_find(const unsigned char *p, mem_u32 n, mem_u32 id,
                    mem_u32 *off, mem_u32 *len)
{
    mem_u32 secs, at, i;

    if (n < 96u || le32(p) != 0x42505254u)
        return 0;
    secs = le32(p + 76u);        /* SEGN：头里第 20 格 */
    if (secs > 8u)
        return 0;
    at = 96u;
    for (i = 0; i < secs && at + 8u <= n; i++) {
        mem_u32 sid = le32(p + at);
        mem_u32 slen = le32(p + at + 4);

        if (at + 8u + slen > n)
            return 0;
        if (sid == id) {
            *off = at + 8u;
            *len = slen;
            return 1;
        }
        at += 8u + slen;
    }
    return 0;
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
    unsigned char *out;
    mem_u32 out_sz;

    if (g_state[0] == 0)
        return;
    /* 一套容器：BPRT 头 + 段表 + 六段。核网、权重段、状态、可塑性、
       词表、学习参数、思考环都在里面，写一次就全带走。 */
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

    /*
     * 段 1 是旧格式（MCPK）的写法：里面并排放着核网与权重段（GPU 训练器
     * 的）。盘上那份权重段可能刚被训练器推进过，核手里只有开机读进来的旧
     * 副本——整份重写会把 GPU 的进度按旧副本盖回去。所以落盘只覆盖核网块，
     * 权重段从盘上原样搬回来，CRC 下面统一重算。
     */
    {
        FILE *df = fopen(g_state, "rb");

        if (df) {
            unsigned char dh[56];
            mem_u32 ko = 0, kl = 0;

            if (fread(dh, 1u, sizeof dh, df) == sizeof dh &&
                le32(dh) == 0x4B50434Du && le32(dh + 32) == 1u &&
                le32(dh + 40) == 0x314B4257u &&
                seg_find(g_blob, n, 1u, &ko, &kl)) {
                mem_u32 dwb = le32(dh + 48);
                mem_u32 dlb = le32(dh + 52);
                mem_u32 wb = le32(g_blob + ko + 8);
                mem_u32 lb = le32(g_blob + ko + 12);

                if (dlb == lb && lb > 0u && 16u + wb + lb <= kl &&
                    fseek(df, (long)(56u + dwb), SEEK_SET) == 0 &&
                    fread(g_blob + ko + 16u + wb, 1u, (size_t)lb, df) == (size_t)lb) {
                    mem_u32 dsteps = le32(dh + 16);

                    if (dsteps > le32(g_blob + 16))
                        memcpy(g_blob + 16, &dsteps, 4);
                } else {
                    fprintf(stderr, "save: 段 1 的权重段对不上（盘上 %u+%u，核 %u+%u），"
                                    "这一次整份写\n", dwb, dlb, wb, lb);
                }
            }
            fclose(df);
        }
    }

    /*
     * 权重只有一份：段 1 里就是它，快照本身已经是完整的，
     * 不再去旧文件里捡段 4 拼回去。段 4 只留词汇表（见 mem_vocab 那一路），
     * 不参与这里的拼接。
     */
    out = g_blob;
    out_sz = n;

    /* 累计步数取各段里的最大值：两路都写这一格，取大才不会把对方的计数盖小。 */
    {
        mem_u32 core_steps = le32(g_blob + 16);  /* 核这一路刚写的 */
        mem_u32 head_steps = le32(out + 16);     /* 文件里原有的，可能来自语言 */
        mem_u32 lang_steps = 0;
        mem_u32 s4off = 0, s4len = 0;

        if (head_steps > core_steps)
            core_steps = head_steps;
        if (seg_find(out, out_sz, 4u, &s4off, &s4len) && s4len >= 8u &&
            le32(out + s4off) == 0x52525042u) {
            lang_steps = le32(out + s4off + 4);
        }
        if (lang_steps > core_steps)
            core_steps = lang_steps;
        memcpy(out + 16, &core_steps, 4);
    }
    {
        mem_u32 bytes = le32(out + 8);
        mem_u32 crc = mem_crc32(out + 32, bytes);
        memcpy(out + 20, &crc, 4);
    }

    /*
     * 写临时件再改名：训练器可能正在读这一份，直接 fopen("wb") 会把文件先
     * 截成 0 字节再慢慢写回去，读到中间就是一个残件。改名是原子动作，读侧
     * 只会看到"旧的完整件"或"新的完整件"。
     */
    {
        char tmp[600];

        snprintf(tmp, sizeof tmp, "%s.tmp", g_state);
        f = fopen(tmp, "wb");
        if (!f) {
            if (out != g_blob)
                free(out);
            return;
        }
        fwrite(out, 1u, out_sz, f);
        fclose(f);
        if (out != g_blob)
            free(out);
#ifdef _WIN32
        if (!MoveFileExA(tmp, g_state, MOVEFILE_REPLACE_EXISTING))
            fprintf(stderr, "save: 改名 %s 失败，旧件未换\n", g_state);
#else
        rename(tmp, g_state);
#endif
    }

sides_save:
    mem_side(side, sizeof side, g_state, MEM_SIDE_RIG);
    f = fopen(side, "w");
    if (!f)
        return;
    /* 走到哪、朝哪、还有多远的一段：这些都是"被打断的地方"，一起落下来，
       换二进制时接得上，不用从头再挑一次方向。 */
    fprintf(f, "%.6f %.6f %.6f %.6f %u %u %u %.0f %.0f %u %u %u %u %u\n", g->x,
            g->z, g->head, g->speed, g->steps, g->hits, g->outs,
            (double)g->roam.tx, (double)g->roam.tz, g->roam.have, g->roam.leg,
            g->roam.taps, g->roam.turns, g->rewards);
    fclose(f);

    /* 评分权重单独一份：它学的是"什么感觉配什么心情"，跟着车走，
       不塞进 v5 快照的二进制布局里，换版本不用迁移。 */
    mem_side(side, sizeof side, g_state, MEM_SIDE_W);
    f = fopen(side, "w");
    if (f) {
        const mem_i32 *w = mem_npc_w();
        unsigned int i;

        for (i = 0; i < MEM_NPC_COUNT * MEM_DRIVES; i++)
            fprintf(f, "%d%c", (int)w[i],
                    i + 1u < MEM_NPC_COUNT * MEM_DRIVES ? ' ' : '\n');
        fclose(f);
    }

    /* 动作头二十个参数，单独一份：它学的是"看见什么该怎么动"。 */
    mem_side(side, sizeof side, g_state, MEM_SIDE_ACT);
    f = fopen(side, "w");
    if (f) {
        mem_fx *w = act_w();
        mem_fx *b = act_b();
        mem_u32 nw = (mem_u32)act_width() * act_nin_of();
        mem_u32 ob = (mem_u32)act_width();
        unsigned int i;

        /*
         * 按当前宽度写，不按宏写。原来这里用 ACT_OUT*ACT_IN（34 个字），
         * 加宽到 768 之后学到的那些维度一个都没写出去——存的和学的不是
         * 同一张表。
         */
        for (i = 0; i < nw; i++)
            fprintf(f, "%d ", (int)w[i]);
        for (i = 0; i < ob; i++)
            fprintf(f, "%d%c", (int)b[i], i + 1u < ob ? ' ' : '\n');
        fclose(f);
    }

    /* 整张专家表：.act 只装得下当前那一个，增长出来的其余专家若不单独
       存，重启就退回一位——可增长性就断在这儿。 */
    mem_side(side, sizeof side, g_state, MEM_SIDE_EXPS);
    f = fopen(side, "w");
    if (f) {
        mem_u32 rec = act_expert_rec();
        mem_u32 cap = (mem_u32)act_experts() * rec + rec;
        mem_fx *tab = (mem_fx *)malloc(sizeof(mem_fx) * (size_t)cap);
        unsigned int i;

        fprintf(f, "%u\n", (unsigned int)act_experts());
        if (tab) {
            mem_u32 n = act_export(tab, cap);

            for (i = 0; i < n; i++)
                fprintf(f, "%d%c", (int)tab[i],
                        (rec != 0u && (i + 1u) % rec == 0u) ? '\n' : ' ');
            free(tab);
        }
        fclose(f);
    }

    /* 价值头：11 个权重 + 1 个偏置。单独一份，不塞进 .act——
       那边是全有或全无，多一个数旧权重就整个作废。 */
    mem_side(side, sizeof side, g_state, MEM_SIDE_V);
    f = fopen(side, "w");
    if (f) {
        mem_fx *vw = act_v();
        mem_u32 nv = act_nin_of();
        unsigned int i;

        for (i = 0; i < nv; i++)
            fprintf(f, "%d ", (int)vw[i]);
        fprintf(f, "%d\n", (int)*act_vbias());
        fclose(f);
    }
}

/*
 * 权重单元的生长。
 *
 * 原版在 fortuna 的 cognition.c 里：density 连续 60 s < 0.61，或读出 drift
 * 连续 30 s > 0.35，到 MEM_UNITS_MAX 就静默。那次"主干收成一个环"把它搬进
 * memoria_task.c 时丢了，只剩 ring.c 里 mem_grow_unit 本体没人调。
 *
 * 这里接回去，用的是同一个信号、同一个阈值：核每拍在 mem_report 里自己
 * 报 density（branch balance，0..1），低于 0.61 说明这条分支已经被一个
 * 视角占满、别的分支分不到份额——这时加一格去相关的孪生（mem_grow_unit
 * 复制 unit 0、子网顺序转一位、给 1% 份额），旧 unit 一个字不动，读出只是
 * 多一个看同一份权重的视角。drift 那条不接：现在 plasticity 的 drift 一直
 * 报 0（没人算它），拿它当判据等于永远不触发。
 *
 * 拍率设计是 10 拍/秒，所以 600 拍就是原版那 60 秒。到顶静默，长过之后
 * 冷却一段，别连着长。三个数在这里，要改只改这里。
 */
#define GROW_DENSITY_MIN 0.61f
#define GROW_HOLD 600u
#define GROW_COOL 4000u
/* 读数多久报一行。判据用 GROW_HOLD，读数只是看，两者分开。 */
#define GROW_READ 600u

static mem_u32 g_grow_run;    /* density 已经连续低了几拍 */
static mem_u32 g_grow_cool;   /* 还要冷却几拍 */
static mem_u32 g_grow_dbg;    /* 读数用的计数 */
static int g_grow_off;        /* --nogrow 关掉 */
static int g_grow_now;        /* --grow 起来先手动长一格 */

static void grow_watch(const struct rig *g)
{
    const struct mem_report *rep;
    double den;

    if (g_grow_off)
        return;
    if (mem_units() >= mem_units_max())
        return;
    if (g_grow_cool) {
        g_grow_cool--;
        return;
    }
    rep = mem_last_report();
    den = rep ? (double)rep->density / (double)MEM_FX_ONE : 1.0;
    /* 每 GROW_READ 拍报一次读数：判据离门槛多远，不用猜。 */
    if (++g_grow_dbg >= GROW_READ) {
        g_grow_dbg = 0u;
        fprintf(stderr, "grow: density %.4f（门槛 %.2f，units %u/%u）\n",
                den, (double)GROW_DENSITY_MIN, mem_units(), mem_units_max());
    }
    if (den >= (double)GROW_DENSITY_MIN) {
        g_grow_run = 0u;
        return;
    }
    if (++g_grow_run < GROW_HOLD) {
        /* 刚掉到阈值以下时打一行：判据到底会不会被走到，一眼能看出来。 */
        if (g_grow_run == 1u)
            fprintf(stderr, "grow: density 掉到 %.2f（门槛 %.2f），开始计拍\n",
                    den, (double)GROW_DENSITY_MIN);
        return;
    }
    g_grow_run = 0u;
    {
        int nu = mem_grow_unit();

        if (nu < 0) {
            /* 到顶了。原版到顶也静默，这里留一行日志，只在第一次报。 */
            if (!g_grow_cool)
                fprintf(stderr, "grow: 已到 %u 格上限，不再长\n",
                        mem_units_max());
            g_grow_cool = GROW_COOL;
            return;
        }
        g_grow_cool = GROW_COOL;
        fprintf(stderr, "grow: units -> %d（density 连续 %.0f 拍 < %.2f），"
                        "旧格权重不动\n", nu, (double)GROW_HOLD,
                (double)GROW_DENSITY_MIN);
        /* 长完立刻落盘：进程一退不能白长，这一格必须在主件里。 */
        state_save(g);
    }
}

static void lang_restore_trained(void);

/* 主件（BPRT）由 lang.c 装。state_load 在它上面，先给个原型。 */
int bp_set(const void *in, mem_u32 n);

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
    /*
     * 族名守卫：主件必须是 .state 结尾，旁注才派得出名字。传进来一个
     * 老式的 m12.rig 这类名字，主件还能读，但五份旁注会全部静默跳过——
     * 所以宁可先报一声，别让它以为是"新个体"。
     */
    if (!mem_is_main(g_state))
        fprintf(stderr, "weights: %s 不合族规范——主件必须以 .state 结尾，"
                        "旁注按 <主件>.<后缀> 派生\n", g_state);
    f = fopen(g_state, "rb");
    if (!f) {
        fprintf(stderr, "state: %s not there, starting from nothing\n", g_state);
        return;
    }
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    /*
     * 合并件里段 4 是语言专家（54 MB），核从不读它，所以尺寸上限只防病态
     * 文件，不再按“主件必须 4 MiB 以内”一刀切。核要的部分由 mem_restore
     * 按段号取，其余段原样留在盘上。
     */
    if (sz <= 0 || sz > 1024L * 1024 * 1024) {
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
    if (got != (size_t)sz) {
        fprintf(stderr, "state: %s 只读到 %ld/%ld B，按坏件丢下\n",
                g_state, (long)got, sz);
        return;
    }
    /*
     * 只前向这一件事必须在装权重之前定死：不建那 990 MB 梯度块
     * （driver 从不反向，建了只是白占内存），权重就位后建转置表。
     */
    {
        void bp_forward_init_std(void);

        bp_forward_init_std();
    }
    if (mem_restore(g_blob, (mem_u32)sz) != 0) {
        fprintf(stderr, "state: %s 不是 BPRT 容器，装不进来（先迁移再跑）\n",
                g_state);
        return;
    }
    /*
     * 段 1 = 子头 + 核网 + 权重段。核网上面已经装回核里；权重段是完整一份
     * 自己的容器，交 bp_set 自己验形状与 crc。一份权重，两个读它的人。
     */
    {
        mem_u32 so = 0, sl = 0;
        mem_u32 wb = mem_weights_bytes();

        if (seg_find(g_blob, sz, MEM_CKPT_SECTION_WEIGHTS, &so, &sl) &&
            sl > MEM_CKPT_WBLK_HEAD + wb) {
            const unsigned char *bpz = g_blob + so + MEM_CKPT_WBLK_HEAD + wb;
            mem_u32 bpn = sl - MEM_CKPT_WBLK_HEAD - wb;

            if (!bp_set(bpz, bpn)) {
                fprintf(stderr, "state: %s 段 1 里的权重段装不进来\n", g_state);
                return;
            }
            g_bpt = 1;
            fprintf(stderr, "state: %s 是主件（BPRT）%ld B，核网与权重都已装\n",
                    g_state, sz);
        } else {
            fprintf(stderr, "state: %s 段 1 里没有权重段\n", g_state);
            return;
        }
    }
    ri = mem_restore_last();
    {
        /*
         * 段 4 只放词汇表这种器官数据。读回来的这张表马上拷走：g_blob 后面
         * 还要被快照重写复用，不能留指针悬在它上面。
         */
        mem_u32 vn = 0;
        const void *vp = mem_vocab_restored(&vn);

        if (vp && vn == (mem_u32)BP_VOCAB * 24u) {
            g_vocab_org = (char (*)[24])malloc(vn);

            if (g_vocab_org) {
                memcpy(g_vocab_org, vp, vn);
                fprintf(stderr, "[driver] 段 4 词汇表：%ld 行字面从快照装回\n",
                        (long)BP_VOCAB);
            }
        }
    }
    fprintf(stderr, "state: restored %ld B, v%u -> v%u, %u migration(s), "
                    "carried status %u\n",
            sz, ri->version_in, ri->version_out, ri->migrations,
            ri->carried_status);
    fprintf(stderr, "state: %u units, %u wide, %u steps that moved weights, "
                    "habituation %.3f\n",
            mem_units(), mem_hid(), mem_plasticity_get()->hebb_steps,
            (double)mem_plasticity_get()->habituation / 65536.0);

sides:
    /*
     * 词表也是器官：新格式（BPRT）里它外放成 <主件>.vocab，段 4 那条只有
     * MCPK 旧容器才有。上面那段只在 mem_restore 走通时读段 4，BPRT 是
     * goto 到这里来的、根本没经过它——不在这里补一次，换格式就把词表
     * 静默丢了，后半程只能去 dist 下捡 txt。
     */
    if (!g_vocab_org) {
        char vpath[sizeof side];

        if (mem_vocab(vpath, sizeof vpath, g_state) == 0) {
            FILE *vf = fopen(vpath, "rb");

            if (vf) {
                long vn = (fseek(vf, 0, SEEK_END) == 0) ? ftell(vf) : -1;

                rewind(vf);
                if (vn == (long)BP_VOCAB * 24) {
                    char (*t)[24] = (char (*)[24])malloc((size_t)vn);

                    if (t && fread(t, 1u, (size_t)vn, vf) == (size_t)vn) {
                        g_vocab_org = t;
                        fprintf(stderr, "[driver] 词表器官：%ld 行字面从 %s 装回\n",
                                (long)BP_VOCAB, vpath);
                    } else {
                        free(t);
                    }
                } else if (vn > 0) {
                    /*
                     * 词表器官就是工具链那份 tokenizer.json（BPE 原文），不在这里
                     * 另存一张定长表：词表是"加密"的能力件，一份就够，多存一份
                     * 迟早两份对不上。行为侧要的是 id→词面，照旧从 vocab.txt 读。
                     */
                    fprintf(stderr,
                            "[driver] 词表器官 %s 是 %ld B（tokenizer.json）；"
                            "定长字面照旧从 vocab.txt 读，这里不另存\n",
                            vpath, vn);
                }
                fclose(vf);
            }
        }
    }
    mem_side(side, sizeof side, g_state, MEM_SIDE_RIG);
    f = fopen(side, "r");
    /*
     * .rig 只是"走到哪、朝哪、还剩多远"的一份位置快照。它缺了，位置从原点
     * 重挑一段就是；但动作头、评分权重、专家表、价值头是各自独立的器官，
     * 不该因为这一份不在就全部不读——原来这里一句 return，把后面四份整个
     * 挡在门外，等于"少一个位置文件，五个器官一起不装"。
     */
    if (!f) {
        fprintf(stderr, "state: 没有 %s，位置从原点重挑；其余器官照读\n", side);
    } else {
        if (fscanf(f, "%lf %lf %lf %lf %u %u %u", &g->x, &g->z, &g->head,
                   &g->speed, &g->steps, &g->hits, &g->outs) != 7) {
            fprintf(stderr, "state: %s unreadable, pose left at the origin\n", side);
        } else if (fscanf(f, "%lf %lf %u %u %u %u", &tx, &tz, &g->roam.have,
                          &g->roam.leg, &g->roam.taps, &g->roam.turns) == 6) {
            /* 老的一行只有七项：那时还没存目标，读不到就让它自己重新挑一段。 */
            g->roam.tx = (mem_fx)tx;
            g->roam.tz = (mem_fx)tz;
            /* 再往后一项是够到过几次：奖励是攒下来的东西，跟着人走。 */
            if (fscanf(f, "%u", &g->rewards) != 1)
                g->rewards = 0;
        }
        fclose(f);
    }

    /* 评分权重：读得到就接着学。读不到就留在原表上，不算错。 */
    mem_side(side, sizeof side, g_state, MEM_SIDE_W);
    f = fopen(side, "r");
    if (f) {
        mem_i32 *w = mem_npc_w();
        unsigned int i;

        for (i = 0; i < MEM_NPC_COUNT * MEM_DRIVES; i++) {
            int v;

            if (fscanf(f, "%d", &v) != 1)
                break;
            w[i] = (mem_i32)v;
        }
        fclose(f);
    }

    /*
     * 动作头：读得到就接着学，读不到就留在粗解上。
     *
     * 宽度先按形状表定下来再读。原来读的时候还停在宏上的旧宽度，判据永远
     * 只认三十六个参数，这一步之后再 act_set_in 加宽，等于"写的按新宽、
     * 读的按旧宽"，落盘就白落了。
     */
    act_set_in(ae_shape_h[AE_SR_DIM]);
    mem_side(side, sizeof side, g_state, MEM_SIDE_ACT);
    f = fopen(side, "r");
    if (f) {
        /*
         * 缓冲按当前宽度要地方，不按宏。原来这里是栈上三十六个数的数组，
         * 加宽到 768 之后一次只读得进三十六个——原件里明明有 1538 个数，
         * 判据看到的却是 36，全有或全无就永远走"全无"。
         */
        mem_u32 nin = act_nin_of();
        mem_u32 ob = (mem_u32)act_width();
        mem_u32 cap = ob * nin + ob;
        mem_fx *tmp = (mem_fx *)malloc(sizeof(mem_fx) * (size_t)cap);
        unsigned int got = 0;
        unsigned int i;
        int v;

        if (!tmp) {
            fclose(f);
            goto sides_exps;
        }
        for (i = 0; i < cap; i++) {
            if (fscanf(f, "%d", &v) != 1)
                break;
            tmp[i] = (mem_fx)v;
            got++;
        }
        /*
         * 两种落法，一条规则：
         *   数正好是当前宽度 —— 原样装；
         *   不是 —— 按"每行几个"反推旧宽度，旧块原位搬进前几位，新维清零。
         * 这就是函数保持。原来这里是三条硬编码的档（十六/十五/十一特征），
         * 每条自带步长，等于同一件事写了三遍；宽度一换到 768，三条全部对
         * 不上，整段丢弃——学过的权重就这么没了。八特征那档不搬：那时特征
         * 顺序与现在不同，硬套只会把偏置读成权重。
         */
        if (got == cap) {
            mem_fx *w = act_w();
            mem_fx *b = act_b();

            for (i = 0; i < ob * nin; i++)
                w[i] = tmp[i];
            for (i = 0; i < ob; i++)
                b[i] = tmp[ob * nin + i];
        } else if (got > ob) {
            mem_u32 on = (got - ob) / ob;   /* 旧档每行几个 */
            if (on >= 11u && on < nin && got == ob * on + ob) {
                mem_fx *w = act_w();
                mem_fx *b = act_b();
                mem_u32 nold = ob * on;     /* 旧档权重个数，连续排布 */
                mem_u32 row;
                mem_u32 col;

                /*
                 * 旧档照原样搬：整块连续落在前面几列上，不重新解释行。
                 *
                 * 为什么不是按行搬：原来加宽到 768 是 memcpy 旧块到新数组
                 * 同一偏移——三十四个数全落在第一行的列上，第二行整行零。
                 * 也就是说方向那一行从来没进过前向，那份"方向权重"从没被
                 * 验证过。按行搬等于凭空给它一条没学过、也没生效过的方向，
                 * 车会开始乱转。照原样搬，逐拍行为和改动前一致。
                 */
                for (col = 0; col < nin; col++)
                    w[col] = (col < nold) ? tmp[col] : 0;
                for (row = 1; row < ob; row++)
                    for (col = 0; col < nin; col++)
                        w[row * nin + col] = 0;
                for (row = 0; row < ob; row++)
                    b[row] = tmp[nold + row];
            }
        }
        free(tmp);
        fclose(f);
    }

sides_exps:

    /* 整张专家表：有就整表还原，没有就停在 .act 那一位上，不报错。 */
    mem_side(side, sizeof side, g_state, MEM_SIDE_EXPS);
    f = fopen(side, "r");
    if (f) {
        mem_fx *tab = NULL;
        mem_u32 n = 0;
        mem_u32 capn = 0;
        unsigned int decl = 0;
        int v2;

        (void)fscanf(f, "%u", &decl);
        while (fscanf(f, "%d", &v2) == 1) {
            if (n == capn) {
                mem_u32 nc = capn ? capn * 2u : 256u;
                mem_fx *np = (mem_fx *)realloc(tab, sizeof(mem_fx) * (size_t)nc);

                if (!np)
                    break;
                tab = np;
                capn = nc;
            }
            tab[n] = (mem_fx)v2;
            n++;
        }
        if (tab && n > 0u)
            act_import(tab, n);
        free(tab);
        fclose(f);
    }

    /* 价值头：十二个数。读不到就从零开始，几百拍就跟上来了。 */
    mem_side(side, sizeof side, g_state, MEM_SIDE_V);
    f = fopen(side, "r");
    if (f) {
        mem_u32 vn = act_nin_of();
        mem_fx *vtmp = (mem_fx *)malloc(sizeof(mem_fx) * (size_t)(vn + 1u));
        unsigned int vgot = 0;
        unsigned int vi;
        int vv;

        if (!vtmp) {
            fclose(f);
            goto sides_v_done;
        }
        for (vi = 0; vi < vn + 1u; vi++) {
            if (fscanf(f, "%d", &vv) != 1)
                break;
            vtmp[vi] = (mem_fx)vv;
            vgot++;
        }
        if (vgot == vn + 1u) {
            mem_fx *vw = act_v();
            mem_fx *vb = act_vbias();

            for (vi = 0; vi < vn; vi++)
                vw[vi] = vtmp[vi];
            *vb = vtmp[vn];
        } else if (vgot >= 12u && vgot < vn + 1u) {
            /*
             * 旧档：每行几个 = 总数减一个偏置。旧块原位搬进前几位、新维清零，
             * 和 .act 同一条规则。这里原来也是三条硬编码档（十六/十五/十一
             * 特征），宽度一换就全对不上。
             */
            mem_u32 von = vgot - 1u;

            if (von >= 11u) {
                mem_fx *vw = act_v();
                mem_fx *vb = act_vbias();

                for (vi = 0; vi < von; vi++)
                    vw[vi] = vtmp[vi];
                for (vi = von; vi < vn; vi++)
                    vw[vi] = 0;
                *vb = vtmp[von];
            }
        }
        free(vtmp);
        fclose(f);
    }

sides_v_done:
    /* 蹭树次数是这一场的读数，不是遗产：每次开机从 0 开始数。 */
    g->hits = 0;
    g->hit_ep = 0;
    g->run = 0;
    g->run_max = 0;
    g->touch = 0;
    g->pose.fx = (mem_fx)(cos(g->head) * 65536.0);
    g->pose.fz = (mem_fx)(sin(g->head) * 65536.0);
    g->pose.x = (mem_fx)(g->x * 65536.0);
    g->pose.z = (mem_fx)(g->z * 65536.0);
}

/* 快照里存下来的位置可能正好压在树上：先把车挪出重叠，别一开机就顶着走。
   推的是车，不是树：树林是这个世界的地基，树不该为了接住一台车让位。 */
static void settle(struct rig *g)
{
    unsigned int i;
    unsigned int guard;

    for (guard = 0; guard < 8u; guard++) {
        int moved = 0;

        for (i = 0; i < nobs; i++) {
            double ox = (double)obs[i].x / 65536.0;
            double oz = (double)obs[i].z / 65536.0;
            double orr = (double)obs[i].r / 65536.0;
            double dx = g->x - ox;
            double dz = g->z - oz;
            double d = sqrt(dx * dx + dz * dz);
            double need = orr + CAR_R + 0.30;

            if (d < need) {
                if (d < 1e-6) {
                    dx = 1.0;
                    dz = 0.0;
                    d = 1.0;
                }
                g->x = ox + dx / d * need;
                g->z = oz + dz / d * need;
                moved = 1;
            }
        }
        if (!moved)
            break;
    }

    g->x = clampd(g->x, -WORLD + 0.6, WORLD - 0.6);
    g->z = clampd(g->z, -WORLD + 0.6, WORLD - 0.6);
    g->pose.x = (mem_fx)(g->x * 65536.0);
    g->pose.z = (mem_fx)(g->z * 65536.0);
}

/*
 * 隐状态诊断口：用一段固定 token 跑一次前向，把末位隐状态逐维打出来。
 * 目的只有一个——和生态里同一份权重的参考实现逐维对，把尺度量出来，
 * 不靠手调。十七维各取中间档，换哪份权重都对得上。
 */
static void hprobe_run(void)
{
    unsigned short ctx[BP_CTX];
    const mem_fx *h;
    int j;

    for (j = 0; j < (int)BP_CTX; j++)
        ctx[j] = 0;
    /*
     * 用字节区的 id：1..256 是两边词表唯一逐字节相同的一段，中文扩充区
     * 只有我们有，拿它去对拍，比出来的是词表差异不是实现差异。
     */
    for (j = 0; j < ACT_IN; j++)
        ctx[1 + j] = (unsigned short)(33 + j);

    /* 先单字：n=1 时注意力只剩自己，能把 MLP/LN 那条路和注意力那半条分开。 */
    h = bp_forward_n(ctx, 1);
    fprintf(stderr, "hprobe n=1\n");
    for (j = 0; j < ATT_DIM; j++)
        fprintf(stderr, "h1 %d\n", (int)h[j]);

    h = bp_forward_n(ctx, 1 + ACT_IN);
    fprintf(stderr, "hprobe n=%d\n", 1 + ACT_IN);
    for (j = 0; j < ATT_DIM; j++)
        printf("%d\n", (int)h[j]);
    fflush(stdout);
}

static void rig_init(struct rig *g)
{
    memset(g, 0, sizeof *g);
    mem_init();
    mem_plasticity_set(1);
    roam_init(&g->roam);
    skill_avoid_init(&g->avoid);
    act_init();
    g->pose.fx = MEM_FX_ONE;
    g->pose.fz = 0;
    g->pose.x = 0;
    g->pose.z = 0;
    state_load(g);
    /* 器官进齐之后记一个基线：这一跑到底动没动，出口一比就知道。 */
    act_fp_0 = act_fp();
    fprintf(stderr, "actfp: init nin=%u out=%u experts=%u steps=%u cr=%u mix=%.2f fp=%08x\n",
            act_nin_of(), (mem_u32)act_width(), act_experts(), act_steps(),
            act_cr_n, g_act_mix, act_fp_0);
    if (g_hprobe) {
        hprobe_run();
        exit(0);
    }
    if (g_lang)
        lang_restore_trained();     /* 段 4 的训练成果要等主件读进来才装得上 */
    {
        /* 跑分用：专家数与宽度都可以强制拉开，不经过"能力不足"的判断。 */
        const char *ex = getenv("ACT_EXP");
        const char *un = getenv("ACT_UNIT");
        const char *gp = getenv("ACT_GAP");
        const char *ag = getenv("ACT_AUGN");
        const char *rt = getenv("ACT_ROUTE");
        const char *sh = getenv("ACT_SPLITH");

        if (rt)
            act_set_route((mem_u32)atoi(rt));
        if (sh)
            act_set_split_gate((mem_u32)atoi(sh),
                               getenv("ACT_SPLITC") ? (mem_u32)atoi(getenv("ACT_SPLITC")) : 4000u);
        if (getenv("ACT_SPLITF"))
            act_set_split_fail((mem_u32)atoi(getenv("ACT_SPLITF")));
        if (getenv("ACT_RECYCLE"))
            act_set_recycle((mem_u32)atoi(getenv("ACT_RECYCLE")));
        if (getenv("ACT_WIDTH"))
            act_set_width((mem_u32)atoi(getenv("ACT_WIDTH")));
        if (ex)
            act_grow_to((mem_u32)atoi(ex));
        if (un)
            act_set_units((mem_u32)atoi(un));
        if (gp)
            g_gap = atof(gp);
        if (ag)
            act_set_aug((mem_u32)atoi(ag));
        {
            const char *mt = getenv("ACT_META");

            if (mt)
                act_set_meta((mem_u32)atoi(mt));
        }
        {
            const char *ep = getenv("ACT_EPI");

            if (ep)
                g_epi = atoi(ep);
        }
        {
            /* 段末结算：开着才按"下一拍还值多少"结算，撞死那拍认零。 */
            const char *td = getenv("ACT_TD");

            if (td)
                act_set_td((mem_u32)atoi(td));
        }
        /*
         * 增长判据的开关：默认开（在线训练本来就该按不足长），ACT_GROW=0 关。
         * 窗口起点按当前步数挂，不从零起——读回来的旧个体不该一开机就长。
         */
        g_cw.on = getenv("ACT_GROW") ? (mem_u32)atoi(getenv("ACT_GROW")) : 1u;
        g_cw.win = getenv("ACT_GWIN") ? (mem_u32)atoi(getenv("ACT_GWIN")) : CAPW_WIN;
        g_cw.hit = getenv("ACT_GHIT") ? (mem_u32)atoi(getenv("ACT_GHIT")) : CAPW_HIT;
        if (g_cw.win == 0u)
            g_cw.win = CAPW_WIN;      /* 窗口为 0 会永远不判，退回缺省 */
        if (g_cw.hit == 0u)
            g_cw.hit = CAPW_HIT;
        g_cw.from = g->steps;
        g_cw.seen = g->hits;
    }
    settle(g);
    /* 存档里那个目标早就没意义了，开机踩第一步就重挑，别让它按旧目标顶上去。 */
    g->roam.have = 0;
    g->speed = 0;
    g->load = 0.18;
    g->was_rest = 0;
    g->rest_run = 0;
    g->rest_at = g->steps;

    g_turn_fire = 0;
    g_turn_prev = 0;
}

/* 一拍。位姿与动作留在 g 里。 */
static void rig_step(struct rig *g, struct mem_report *rep)
{
    struct mem_input in;
    const struct mem_npc *npc;
    mem_u32 hit = 0;
    mem_u32 before;
    mem_u32 mood;
    unsigned int i;

    memset(&in, 0, sizeof in);
    in.ch[0] = (mem_fx)((g->steps % 600) * 65536u / 600u);
    in.ch[2] = MEM_FX_ONE;
    in.ch[3] = MEM_FX_ONE;
    in.ch[4] = (mem_fx)45875;
    /*
     * 负荷按真实状态给，不再写死。跑起来这个核就是在出力，跑得越猛负荷
     * 越高、疲劳跟着涨；停下来了它就轻了，疲劳自己回落。休息因此不是
     * 装出来的动作，是负荷真的掉了。
     */
    {
        double want = 0.18 + 0.62 * (fabs(g->speed) / VMAX);
        double rate = want > g->load ? 0.06 : 0.012;

        /* 累得快，缓得慢：停下来那会儿身上的账还没走完。 */
        g->load += (want - g->load) * rate;
    }
    in.ch[6] = (mem_fx)(g->load * 65536.0);
    /*
     * 疼痛不走核。ch[9] 抬起来会被融合层读成"累"：峰值 0.70 时 rest 从
     * 2% 涨到 17%，而 rest 的时候车照样在跑，标签和动作又分家了。疼只给
     * 动作头——那才是真正决定动作的一层。核的怕，等它能分开"危险"和
     * "疲劳"再接。
     */
    in.ch[9] = (mem_fx)6554;
    /*
     * 进度也算到手边：每拍量一次到目标多远，近了给正的、远了给负的。
     * 奖励计数几秒才来一次，迹每天没有东西可学；进度每拍都有，这才是
     * 能让"怎么走"和"走得好不好"在同一拍里对上的东西。
     */
    {
        double dx = (double)g->roam.tx / 65536.0 - g->x;
        double dz = (double)g->roam.tz / 65536.0 - g->z;
        double d = sqrt(dx * dx + dz * dz);
        double dr = g->prev_dist > 0.0 ? (g->prev_dist - d) : 0.0;

        g->prev_dist = d;
        g->prog = clampd(dr * 2.0, -0.12, 0.12); /* 每拍走 0.1 m 算满分 */
    }
    /*
     * 偏置口原来写死 1.0，对核来说是条常量线，学不出东西。现在把"刚被奖励"
     * 和"这一拍在靠近"都叠上去：核这才第一次看见"刚才那一下是好"，
     * Hebbian 才有方向可偏。
     */
    in.ch[11] = MEM_FX_ONE + (mem_fx)(g->rw_pulse * (65536u / RW_PULSE) / 2u)
                + (mem_fx)(g->prog * 65536.0);
    if (g->rw_pulse)
        g->rw_pulse--;

    mem_step(&in, rep);
    /* 先结上一拍的账，再选这一拍的心情：奖励落在已经发生的那次选择上。 */
    if (g_force_mood < 0)
        mem_npc_credit(in.ch[11]);
    npc = mem_npc_step(rep->drives);
    g->mood = npc->mood;
    if (g_force_mood >= 0)
        g->mood = (mem_u32)g_force_mood;

    g->pose.fx = (mem_fx)(cos(g->head) * 65536.0);
    g->pose.fz = (mem_fx)(sin(g->head) * 65536.0);

    /* 先用当前目标算动作；再看这一步到没到，换了目标就重算。
       有人牵着时按"趋近"给油门：避障照样在技能层里躲，但方向听绳子的，
       不然它心里怕的时候会绕着自己的意思走，牵着也拉不动。 */
    before = g->roam.turns;
    mood = g->roam.lock ? MEM_NPC_SEEK : g->mood;
    skill_drive(&g->pose, 1, obs, nobs, g->roam.tx, g->roam.tz, mood, &g->avoid, &g->out);
    if (g->avoid.turn != 0u && g_turn_prev == 0u)
        g_turn_fire++;
    g_turn_prev = g->avoid.turn;
    /* 到点是事实，只报给 roam 换目标；减不减速不在这里定。 */
    roam_step(&g->roam, &g->pose, 1, mood, 0, g->out.arrived, BOUND);

    /*
     * 不设跑道：车爱怎么走怎么走，只在 roam 换目标那一刻，把这个随机目标
     * 挪到车够得着的地方。够到就有奖励，够不到也没人罚它。
     */
    if (g->roam.turns != before) {
        double nx;
        double nz;
        if (pick_goal(g, &nx, &nz)) {
            g->roam.tx = (mem_fx)(nx * 65536.0);
            g->roam.tz = (mem_fx)(nz * 65536.0);
        }
    }
    if (g->out.arrived && !g->was_arrived) {
        g->rewards++;
        g->rw_pulse = RW_PULSE;
        /* 这一拍真的加了扰动、也真的走到了，才让动作头记账。 */
        if (g_act_mix > 0.0) {
            act_credit_probe((mem_fx)16384, (unsigned)g->avoid.turn, "arrive"); /* 0.25 */
            act_note_outcome(1u);
        }
    }
    g->was_arrived = g->out.arrived;

    /*
     * 歇一次也算一分：和够到目标同一个计数器。但"歇住"要真歇住——连续 REST
     * 满 REST_HOLD 拍才记，记完冷却 REST_COOL 拍。原来只抓上升沿，mood 卡在
     * REST/SEEK 之间抖的时候每两拍记一次，同一段没走成能被记三十次。
     */
    if (g->mood == MEM_NPC_REST) {
        g->rest_run++;
        if (g->rest_run == REST_HOLD &&
            g->steps - g->rest_at >= REST_COOL) {
            g->rewards++;
            g->rw_pulse = RW_PULSE;
            g->rest_at = g->steps;
            if (g_act_mix > 0.0)
                act_credit_probe((mem_fx)16384, (unsigned)g->avoid.turn, "rest");
        }
    } else {
        g->rest_run = 0;
    }

    if (g->roam.turns != before)
        skill_drive(&g->pose, 1, obs, nobs, g->roam.tx, g->roam.tz,
                    g->roam.lock ? MEM_NPC_SEEK : g->mood, &g->avoid, &g->out);

    /*
     * 动作头。核看不见树、看不见目标方位——它那十六个通道讲的全是身体。
     * 所以这一层直接吃世界：目标在哪、多远，左正右三路净空，车多快，
     * 最近的树在左还是在右、还有多近。十一个特征进，油门与方向出。
     */
    if (g_act_mix > 0.0) {
        struct act_out ao;
        mem_fx feat[ACT_IN];
        double dx = (double)g->roam.tx / 65536.0 - g->x;
        double dz = (double)g->roam.tz / 65536.0 - g->z;
        double dist = sqrt(dx * dx + dz * dz);
        double rel = atan2(dz, dx) - g->head;
        double ch = cos(g->head);
        double sh = sin(g->head);
        double cl_l = ray_clear(g->x, g->z, cos(g->head - 0.5236), sin(g->head - 0.5236), CLEAR_REACH);
        double cl_r = ray_clear(g->x, g->z, cos(g->head + 0.5236), sin(g->head + 0.5236), CLEAR_REACH);
        /* 左右两路要看远一点：一米之内照不出"还来不来得及往那边让"。 */
        double tl_l = ray_clear(g->x, g->z, cos(g->head - 0.5236), sin(g->head - 0.5236), 2.5);
        double tl_r = ray_clear(g->x, g->z, cos(g->head + 0.5236), sin(g->head + 0.5236), 2.5);
        double nd = GOAL_FAR;
        double nlat = 0.0;
        unsigned int k;

        /* 最近的树，以及它偏在车身右边多少（右为正） */
        for (k = 0; k < nobs; k++) {
            double ox = (double)obs[k].x / 65536.0;
            double oz = (double)obs[k].z / 65536.0;
            double orr = (double)obs[k].r / 65536.0;
            double rx = ox - g->x;
            double rz = oz - g->z;
            double d = sqrt(rx * rx + rz * rz) - orr;

            if (d < nd) {
                nd = d;
                nlat = rx * (-sh) + rz * ch;
            }
        }
        if (nd < 0.0)
            nd = 0.0;

        feat[0] = (mem_fx)(sin(rel) * 65536.0);
        feat[1] = (mem_fx)(cos(rel) * 65536.0);
        feat[2] = (mem_fx)(clampd(dist / GOAL_FAR, 0.0, 1.0) * 65536.0);
        feat[3] = (mem_fx)(cl_l * 65536.0);
        /* 正前用 skill 算的扇形最近距离：单射线太窄，树缝里就归零卡死。 */
        feat[4] = g->out.front;
        feat[5] = (mem_fx)(cl_r * 65536.0);
        feat[6] = (mem_fx)(clampd(g->speed / VMAX, -1.0, 1.0) * 65536.0);
        feat[7] = (mem_fx)((double)g->mood / (double)(MEM_NPC_COUNT - 1) * 65536.0);
        feat[8] = MEM_FX_ONE;
        /* 近处的树才有方位可言，远处的只是噪声 */
        feat[9] = (mem_fx)(clampd(nd < 1.5 ? nlat / GOAL_FAR : 0.0, -1.0, 1.0) * 65536.0);
        feat[10] = (mem_fx)(clampd(1.0 - nd / GOAL_FAR, 0.0, 1.0) * 65536.0);
        /*
         * 记忆四路：上一拍的油门、方向、速度，以及连着贴住几拍。前面十一
         * 路全是"此刻"的样子，它不知道自己在退、刚撞过、还是正在转身。
         * 倒车退半米就翻油门、贴着树来回蹭，缺的就是这一段。
         */
        feat[11] = g_prev_thr;
        feat[12] = g_prev_steer;
        feat[13] = (mem_fx)(clampd(g_prev_speed / VMAX, -1.0, 1.0) * 65536.0);
        feat[14] = (mem_fx)(clampd((double)g->run / 20.0, 0.0, 1.0) * 65536.0);
        /*
         * 还有几拍撞上。前面所有净空都是"此刻有多空"，可它跑得快，两秒
         * 就拱进一米二——空的地方两拍后就不空了。这一路按时速把净空折算
         * 成时间：速度越快、前面越窄，这个数越接近 1。有了它，"减速"
         * 才第一次有账可算——不然每拍少挣零点零几，省下的那次撞看不出来。
         */
        {
            double fm = (double)g->out.front / 65536.0 * CLEAR_REACH;
            double step = (g->speed < 0.0 ? -g->speed : g->speed) * DT;
            double side = step * 0.8660254; /* 左右射线偏三十度，按投影算接近 */
            double dl, dr, ttc;

            ttc = step > 1e-6 ? fm / step : 40.0;
            if (ttc > 40.0)
                ttc = 40.0;
            feat[15] = (mem_fx)(clampd(1.0 - ttc / 40.0, 0.0, 1.0) * 65536.0);
            /*
             * 左边比右边更该躲。给左右各一路独立权重，学习规则只能分别学
             * 两个数，"左边近"和"右边近"的样本量相当，梯度方向相反就互相
             * 抵消，学不出"哪边更空"。直接把差值给它，一个权重就够了。
             * 正值为右更危险——该往左让，负值反之。
             */
            ttc = side > 1e-6 ? tl_l * 2.5 / side : 40.0;
            if (ttc > 40.0)
                ttc = 40.0;
            dl = 1.0 - ttc / 40.0;
            ttc = side > 1e-6 ? tl_r * 2.5 / side : 40.0;
            if (ttc > 40.0)
                ttc = 40.0;
            dr = 1.0 - ttc / 40.0;
            feat[16] = (mem_fx)(clampd(dr - dl, -1.0, 1.0) * 65536.0);
        }
        act_credit((mem_fx)(g->prog * 6554.0));
        /*
         * 世界的说法。十七维世界特征先量化成十七个 token，再交给同一份
         * 权重读成隐状态——语言与行为从此共用一个脑子，行为不再有自己
         * 那份卷积核。分档固定，在线与离线共用这一段，不另写第二套。
         */
        {
            unsigned short ctx[BP_CTX];
            const mem_fx *h;
            mem_fx hh[ATT_DIM];
            mem_u32 j;
            int n = 0, nlen;

            ctx[n++] = 0;                              /* 起句 */
            for (j = 0; j < ACT_IN; j++) {
                long b = ((long)feat[j] + 65536L) / 4096L; /* 每维三十二档 */
                if (b < 0)
                    b = 0;
                if (b > 31)
                    b = 31;
                ctx[n++] = (unsigned short)(257 + (int)j * 32 + (int)b);
            }
            nlen = n;
            while (n < BP_CTX)
                ctx[n++] = 0;

            act_set_in(ae_shape_h[AE_SR_DIM]);   /* 宽度只有一处来源：容器那张表 */
            h = bp_forward_n(ctx, nlen);
            /* 隐状态是 Q20，动作头吃 Q16.16；差十六倍，不折算就一路顶到边。 */
            for (j = 0; j < (mem_u32)ATT_DIM; j++)
                hh[j] = h[j] >> 4;
            act_step(hh, &ao);
            /* 临时观测：动作头到底上没上场，turn 那一拍是不是非零。前十二拍各一行。 */
            {
                static mem_u32 dbg = 0u;

                if (dbg < 12u) {
                    dbg++;
                    fprintf(stderr, "actdbg: turn=%u mix=%.2f ao=(%.3f,%.3f)\n",
                            (unsigned)g->avoid.turn, g_act_mix,
                            (double)ao.throttle / 65536.0,
                            (double)ao.steer / 65536.0);
                }
            }
        }
        /*
         * 摆正（停-打-走）在 skill 里定，不由这里覆盖：它属于"往哪走、
         * 敢不敢走"，就该由技能层按场景自己选。动作头只在它没接管时混。
         */
        if (g->avoid.turn == 0u) {
            mem_fx st = g->out.throttle;
            mem_fx at = (mem_fx)((1.0 - g_act_mix) * (double)st +
                                 g_act_mix * (double)ao.throttle);

            /*
             * 技能的安全边界，不是意图。前面 0.6 米内有东西时，动作头的油门
             * 不许超过技能给的那个；技能已经判定要退时，动作头不许反向
             * 前冲。边界之内怎么开仍然由它自己定——原来这里是纯线性混合，
             * 一 mix=1 就把避障整段丢掉，技能写得再对也撞。
             */
            if (g->out.front < (mem_fx)39322 && at > st)
                at = st;
            if (st < 0 && at > 0)
                at = st;

            g->out.throttle = at;
            g->out.steer = (mem_fx)((1.0 - g_act_mix) * (double)g->out.steer +
                                    g_act_mix * (double)ao.steer);
        }
    }


    /*
     * 速度不再只往上堆。原来只有油门积分、没有任何阻力，油门只要为正，
     * 不管多小都会一路加到上限：退避给 0.055 也照样滑到 3.0 m/s，于是
     * "想退避"的身体一直满速前进，标签和动作彻底分家。
     * 现在给两条阻力：随速度走的空气项，和接地滚阻。油门多大，最后就
     * 稳在哪个速度上，标签才和动作对得上。
     */
    {
        double dir = g->speed > 0.01 ? 1.0 : (g->speed < -0.01 ? -1.0 : 0.0);
        double acc = (double)g->out.throttle / 65536.0 * ACC
                     - DRAG * g->speed - ROLL * dir;
        double nv = g->speed + acc * DT;

        /* 阻力是耗能，不是动力：不许把车从静止推着走，也不许推过零。 */
        if (dir > 0 && nv < 0)
            nv = 0;
        if (dir < 0 && nv > 0)
            nv = 0;
        if (nv < 0.01 && nv > -0.01)
            nv = 0;
        g->speed = nv;
    }
    /* 倒车上限按 vrev_used：默认已经是满量程 VREV，留着这个开关是给对照实验的。 */
    g->speed = clampd(g->speed,
                      g->roam.lock ? -VREV : -vrev_used,
                      g->roam.lock ? 1.2 : VMAX);
    /* 牵着走时到了就停住等下一步：这是交互约定，不是内核在判断。 */
    if (g->roam.lock && g->out.arrived)
        g->speed = 0;
    if (g->out.blocked && g->speed > 0)
        g->speed *= 0.5;

    {
        /*
         * 倒车时车头也按舵的方向转。运动学里 dh = v/WB·tan δ，v 为负时
         * dh 自然反号：同一把舵，前进让车头往左、倒车让它往右。指令的
         * 语义就跟着翻，智能按"朝目标打"给的舵，一退就把车头推离目标，
         * 退完更偏，只好再退——倒不好车的根子在这。这里取 |v|，让
         * "往左打死就车头往左"对前进后退都一样。
         */
        double vs = g->speed < 0 ? -g->speed : g->speed;
        double dh = vs / WHEELBASE *
                    tan((double)g->out.steer / 65536.0 * STEER_MAX) * DT;
        if (!g_quiet && g->steps < 60)
            fprintf(stderr, "dh %u dh=%.5f steer=%.3f v=%.3f head=%.2f\n",
                    g->steps, dh, (double)g->out.steer / 65536.0, g->speed, g->head);
        g->head += dh;
    }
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
            double keep = 0.10;

            if (d > 1e-6) {
                double nx = dx / d;
                double nz = dz / d;
                double along = cos(g->head) * nx + sin(g->head) * nz;

                g->x += nx * push;
                g->z += nz * push;
                /*
                 * 擦过和撞正是两件事。速度是沿车头的一个标量，法向那部分
                 * 被树吃掉，切向那部分应该留下——车是非完整约束的，贴着
                 * 树面滑出去靠的就是它。原来一律乘 0.1，把切向也一起抹了，
                 * 车一碰就粘住，打死轮也起不来，弧线根本走不出来。
                 * along 是车头与接触法线的夹角余弦：1 是正对，0 是擦边。
                 */
                if (along < 0)
                    along = -along;
                keep = 0.10 + 0.85 * (1.0 - along);
            }
            g->speed *= keep;
            hit = 1;
            g->hits++;
            /* 撞一下也算负分：刚才它自己说的那串字，往反方向改。 */
            if (g_think)
                mem_think_reward(-1);
        }
    }

    /*
     * 疼：撞上那一拍给动作头一次负的，只抓上升沿——贴着树磨十拍是一件
     * 事，不该记十次。
     */
    if (hit) {
        if (!g->touch) {
            if (g_epi) {
                /*
                 * 撞上就结束这一趟。这一笔 -0.25（写 -1.0，被 act.c 的
                 * 优势封顶裁到 -0.25）是此刻的痛；撞之前那几拍由 TD 自己
                 * 追——下一状态价值归零，前面的路才真值钱。两个一起才既
                 * 有即时压力，又能把账摊回去。
                 */
                if (g_act_mix > 0.0) {
                    act_credit_probe((mem_fx)-65536, (unsigned)g->avoid.turn, "hit-epi"); /* -1.0，实际被裁到 -0.25 */
                    act_episode_end();
                    act_note_outcome(0u);
                }
                g->dead = 1;
            } else if (g_act_mix > 0.0) {
                act_credit_probe((mem_fx)-16384, (unsigned)g->avoid.turn, "hit"); /* -0.25：刚才那个动作不对 */
            }
        }
    }
    if (hit && !g->touch)
        g->hit_ep++;
    if (hit) {
        g->run++;
        if (g->run > g->run_max)
            g->run_max = g->run;
    } else {
        g->run = 0;
    }
    g->touch = hit;

    /* 这一拍实际发出去的动作，下一拍作为记忆输入。 */
    g_prev_thr = g->out.throttle;
    g_prev_steer = g->out.steer;
    g_prev_speed = g->speed;

    g->pose.x = (mem_fx)(g->x * 65536.0);
    g->pose.z = (mem_fx)(g->z * 65536.0);
    g->steps++;
    /* 每拍末尾过一遍增长判据：撞得多了就长一格，长完要落盘（sides_save 那一路）。 */
    cap_tick(g);

    /* 前 20 次避障打一行：石头在哪一侧、打多少方向、增益被压到多少。 */
    if (!g_quiet && (g->out.gain < MEM_FX_ONE || g->out.blocked) && g->avoid_prints < 20u) {
        g->avoid_prints++;
        fprintf(stderr, "avoid: mood=%s front=%.2f thr=%.2f steer=%.2f gain=%.2f rw=%u\n",
                mem_npc_mood_name(g->mood), (double)g->out.front,
                (double)g->out.throttle, (double)g->out.steer,
                (double)g->out.gain, g->rw_pulse);
    }
}

/*
 * 一趟撞死了，回起点重来。不给它"磨着继续开"的余地——那正是旧评分的
 * 病灶：撞树只是让速度乘个系数，车照样能蹭过去，于是它学会了蹭。
 * 现在从零开始，撞几次就有几条样本。
 */
static void reset_run(struct rig *g, double x0, double z0, double h0)
{
    double gx;
    double gz;

    g->x = x0;
    g->z = z0;
    g->head = h0;
    g->speed = 0.0;
    g->dead = 0;
    g->touch = 0;
    g->run = 0;
    g->rw_pulse = 0;
    memset(&g->avoid, 0, sizeof g->avoid);
    memset(&g->out, 0, sizeof g->out);
    g_prev_thr = 0;
    g_prev_steer = 0;
    g_prev_speed = 0.0;
    g->pose.x = (mem_fx)(x0 * 65536.0);
    g->pose.z = (mem_fx)(z0 * 65536.0);
    g->pose.fx = (mem_fx)(cos(h0) * 65536.0);
    g->pose.fz = (mem_fx)(sin(h0) * 65536.0);
    if (pick_goal(g, &gx, &gz)) {
        g->roam.tx = (mem_fx)(gx * 65536.0);
        g->roam.tz = (mem_fx)(gz * 65536.0);
    }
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
    place_forest();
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
    fprintf(stderr, "path %.1f m, hits %u, out of bounds %u, target turns %u, rewards %u\n",
            dist, g.hits, g.outs, g.roam.turns, g.rewards);
    for (i = 0; i < MEM_NPC_COUNT; i++)
        fprintf(stderr, "  %-6s %5.1f%%\n", mem_npc_mood_name(i),
                100.0 * count[i] / STEPS);
    return 0;
}

/* 高速跑：同一份核，不开服务、不睡，跑完落盘。用来"戴夹子跑几天"。 */
static int run_fast(unsigned int n)
{
    struct rig g;
    struct mem_report rep;
    unsigned int count[MEM_NPC_COUNT];
    unsigned int i;
    unsigned int back = 0;
    double dist = 0;
    double px;
    double pz;

    memset(count, 0, sizeof count);
    place_forest();
    rig_init(&g);
    px = g.x;
    pz = g.z;
    for (i = 0; i < n; i++) {
        rig_step(&g, &rep);
        count[g.mood]++;
        if (g.speed < -0.02)
            back++;
        dist += sqrt((g.x - px) * (g.x - px) + (g.z - pz) * (g.z - pz));
        px = g.x;
        pz = g.z;
    }
    state_save(&g);
    fprintf(stderr, "actfp: end steps=%u cr=%u fp=%08x%s\n", act_steps(), act_cr_n,
            act_fp(), act_fp() == act_fp_0 ? "" : " (changed)");
    fprintf(stderr, "fast: %u steps, %.0f s 倒车上限=%.2f\n", n, n * DT,
            vrev_used);
    fprintf(stderr, "fast: path %.1f m, hits %u, reverse %u (%.1f%%) , rewards %u, turn %u\n",
            dist, g.hits, back, 100.0 * back / (n ? n : 1u), g.rewards, g_turn_fire);
    for (i = 0; i < MEM_NPC_COUNT; i++)
        fprintf(stderr, "  %-6s %5.1f%%\n", mem_npc_mood_name(i),
                100.0 * count[i] / (n ? n : 1u));
    return 0;
}

/*
 * 跑分：把"跑得怎么样"变成一行数字。
 *
 * 每个种子一棵固定的林子、一条固定的目标流、一段固定的探索噪声；同一起点、
 * 同一份权重、同样拍数。种子之间只有世界不同，算法完全一样，所以种子间的
 * 离散度就是这套配置自身的抖动。改一行代码后拿中位数比，才知道是真的变好了
 * 还是在噪声里晃。
 *
 * 每跑完一个种子都重新 mem_init + state_load，把权重拉回磁盘上那一份：
 * 不这样做，第一个种子学完的权重会带进第二个种子，五个数就不是同一个起点了。
 * 跑完也不落盘——跑分只是看，不是训练。
 */
struct bench_row {
    unsigned seed;
    double path;
    double net;
    unsigned hits;
    unsigned hit_ep;
    unsigned run_max;
    unsigned outs;
    unsigned back;
    unsigned arrive;
    unsigned rest;
    unsigned rewards;
    double prog;
    double speed;
    unsigned life;
};

static void bench_print(const struct bench_row *r, unsigned steps)
{
    printf("%u,%u,%.1f,%.1f,%.3f,%u,%u,%.1f,%u,%u,%.1f,%u,%u,%u,%.2f,%.2f,%u\n",
           r->seed, steps, r->path, r->net,
           r->path > 1e-6 ? r->net / r->path : 0.0,
           r->hits, r->hit_ep, r->hits && r->hit_ep ? (double)r->hits / (double)r->hit_ep : 0.0,
           r->run_max, r->outs, 100.0 * (double)r->back / (double)(steps ? steps : 1u),
           r->arrive, r->rest, r->rewards, r->prog,
           (double)r->speed / (double)(steps ? steps : 1u), r->life);
}

static int run_bench(unsigned int seeds, unsigned int n)
{
    struct bench_row rows[32];
    unsigned int s;
    unsigned int i;
    double sum_path = 0, sum_net = 0, sum_eff = 0, sum_hits = 0, sum_outs = 0;
    double sum_rev = 0, sum_arr = 0, sum_rest = 0, sum_rw = 0, sum_prog = 0;
    double sum_ep = 0, sum_run = 0;
    double sum_spd = 0;
    double sum_life = 0;

    if (seeds == 0u)
        seeds = 5u;
    if (seeds > 32u)
        seeds = 32u;
    if (n == 0u)
        n = STEPS;

    printf("seed,steps,path_m,net_disp_m,path_eff,hits,hit_ep,hit_per_ep,"
           "run_max,outs,rev_pct,arrive,rest,rewards,prog_sum,avg_speed\n");

    for (s = 0; s < seeds; s++) {
        struct rig g;
        struct mem_report rep;
        struct bench_row *r = &rows[s];
        unsigned int mc[MEM_NPC_COUNT];
        double px, pz;
        unsigned prev_arr = 0;
        unsigned prev_rest = 0;

        memset(r, 0, sizeof *r);
        memset(mc, 0, sizeof mc);

        /* 每个种子一棵不同的林子；7919 只是随手挑的质数，把种子拉开。 */
        g_forest_seed = 20261205u + s * 7919u;
        place_forest();
        rig_init(&g);

        /*
         * 统一起点。存档里的位置是"上次被打断的地方"，跑分不能用它，
         * 否则每个种子的起跑线都不一样。方向也回零，车头一律朝 +x。
         */
        g.x = 0;
        g.z = 0;
        g.head = 0;
        g.speed = 0;
        g.pose.x = 0;
        g.pose.z = 0;
        g.pose.fx = MEM_FX_ONE;
        g.pose.fz = 0;
        g.roam.have = 0;
        g.roam.lock = 0;
        g.steps = 0;
        g.hits = 0;
        g.outs = 0;
        g.rewards = 0;
        g.was_arrived = 0;
        g.was_rest = 0;
        g.rest_run = 0;
        g.rest_at = 0;
        g.touch = 0;
        g.hit_ep = 0;
        g.run = 0;
        g.run_max = 0;
        g_prev_thr = 0;
        g_prev_steer = 0;
        g_prev_speed = 0.0;
        g.rw_pulse = 0;

        /* 探索噪声也换一条：否则五个种子其实是同一条噪声线上的五次采样。 */
        act_seed_set(20261205u + s * 104729u);

        px = g.x;
        pz = g.z;

        for (i = 0; i < n; i++) {
            if (g.dead) {
                /* 上一拍撞死了：回起点重开，这一拍本身不算行驶时间。 */
                reset_run(&g, 0.0, 0.0, 0.0);
                px = g.x;
                pz = g.z;
                continue;
            }
            rig_step(&g, &rep);
            mc[g.mood]++;
            r->prog += g.prog;
            if (g.speed < -0.02)
                r->back++;
            r->speed += g.speed < 0.0 ? -g.speed : g.speed;
            r->path += sqrt((g.x - px) * (g.x - px) + (g.z - pz) * (g.z - pz));
            px = g.x;
            pz = g.z;
            if (g.out.arrived && !prev_arr)
                r->arrive++;
            prev_arr = g.out.arrived;
            if (g.mood == MEM_NPC_REST && !prev_rest)
                r->rest++;
            prev_rest = (g.mood == MEM_NPC_REST) ? 1u : 0u;
        }

        r->seed = g_forest_seed;
        r->net = sqrt(g.x * g.x + g.z * g.z);
        r->hits = g.hits;
        r->life = n / (g.hit_ep + 1u);
        r->hit_ep = g.hit_ep;
        r->run_max = g.run_max;
        r->outs = g.outs;
        r->rewards = g.rewards;

        bench_print(r, n);
        fflush(stdout);

        fprintf(stderr, "bench seed %u: mood", g_forest_seed);
        for (i = 0; i < MEM_NPC_COUNT; i++)
            fprintf(stderr, " %s=%.0f%%", mem_npc_mood_name(i),
                    100.0 * (double)mc[i] / (double)(n ? n : 1u));
        fprintf(stderr, "\n");
        fprintf(stderr, "bench seed %u: experts %u units %u a %.2f %.2f %.2f %.2f\n",
                g_forest_seed, act_experts(), act_units(),
                (double)act_unit_a(0) / 65536.0, (double)act_unit_a(1) / 65536.0,
                (double)act_unit_a(2) / 65536.0, (double)act_unit_a(3) / 65536.0);
        {
            /* 跑分要验"长了能存住"：给个落点就把这一趟的权重写下去。 */
            const char *dump = getenv("ACT_DUMP");

            if (dump != NULL && dump[0] != 0) {
                char bak[512];
                unsigned int bi = 0;

                while (bi + 1u < sizeof bak && g_state[bi] != 0) {
                    bak[bi] = g_state[bi];
                    bi++;
                }
                bak[bi] = 0;
                snprintf(g_state, sizeof g_state, "%s", dump);
                state_save(&g);
                snprintf(g_state, sizeof g_state, "%s", bak);
            }
        }
        if (act_route_on()) {
            mem_u32 e;

            fprintf(stderr, "bench seed %u: route", g_forest_seed);
            for (e = 0; e < act_experts(); e++)
                fprintf(stderr, " %u:%u", e, act_route_cnt(e));
            fprintf(stderr, "\n");
        }

        sum_path += r->path;
        sum_net += r->net;
        sum_eff += r->path > 1e-6 ? r->net / r->path : 0.0;
        sum_hits += (double)r->hits;
        sum_ep += (double)r->hit_ep;
        sum_run += (double)r->run_max;
        sum_outs += (double)r->outs;
        sum_rev += 100.0 * (double)r->back / (double)(n ? n : 1u);
        sum_arr += (double)r->arrive;
        sum_rest += (double)r->rest;
        sum_rw += (double)r->rewards;
        sum_prog += r->prog;
        sum_spd += (double)r->speed / (double)(n ? n : 1u);
        sum_life += (double)r->life;
    }

    printf("mean,%u,%.1f,%.1f,%.3f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.2f,%.2f,%.1f\n",
           n, sum_path / seeds, sum_net / seeds, sum_eff / seeds,
           sum_hits / seeds, sum_ep / seeds,
           sum_ep > 0 ? sum_hits / sum_ep : 0.0, sum_run / seeds,
           sum_outs / seeds, sum_rev / seeds,
           sum_arr / seeds, sum_rest / seeds, sum_rw / seeds, sum_prog / seeds,
           sum_spd / seeds, sum_life / seeds);
    fflush(stdout);
    return 0;
}

/* 思考环说字用的那张表：词表前 1024 个可用词面。只当表交给 readout 挑字，
   不做任何排序、不算任何 n-gram——谁都不在这里替它决定说什么。 */
#define TH_WORD_MAX 1024
static char th_word_buf[TH_WORD_MAX][24];
static const char *th_word_tab[TH_WORD_MAX];
static mem_u32 th_word_n;
static unsigned short th_word_id[TH_WORD_MAX];
static short g_id2w[BP_VOCAB];
/* 整张词表的词面（50257 行），只给计分卡片查字号用；进思考环的还是那 1024 个。 */
static char (*g_vtext)[24];
/* 语言前向的窗：最近说过/听过的 64 个字号。词表里没有的字就空着。 */
static unsigned short g_lctx[64];

/* 权重前向的口，定义在 lang.c。核进程里只立前向要用的表。 */
void bp_forward_init(void);
int bp_forward_tick(const unsigned short *ctx);
mem_u32 bp_forward_sig(mem_fx *out, mem_u32 n);
mem_u32 bp_forward_top(mem_u32 *ids, mem_i64 *sc, mem_u32 k);

/* 段 4 的读写：格式就是 lang.c 里 bp_get 那一份。 */
int bp_set(const void *in, mem_u32 n);
mem_u32 bp_size(void);
mem_u32 bp_steps(void);

/*
 * 段 4 里存的是训练出来的整份权重。核进程只立了前向要用的表，
 * 从来没把它们填成训练结果——这里把段 4 装进去，否则前向跑的是随机初值。
 */
static void lang_restore_trained(void)
{
    mem_u32 off = 0, len = 0;

    /*
     * 主件是 BPRT：整份权重在 state_load 里已经由 bp_set 装进来了。段 1 的
     * WBK1 子头、段 4 的词汇表，都是 MCPK 旧容器的分段办法；拿它去 BPRT 上
     * 找，只会找不到，然后报一句"两段都没有可用的权重"——明明装着。
     * 换容器不该把"已装"变成误报，所以这里先认容器再谈分段。
     */
    if (g_bpt) {
        fprintf(stderr, "权重：主件是 BPRT，权重已随主件装好（步 %u）\n",
                (unsigned)bp_steps());
        return;
    }

    if (!g_blob || !g_blob_cap) {
        fprintf(stderr, "权重：主件没读进来，用现初始化的权重\n");
        return;
    }
    /*
     * 旧格式（MCPK）的权重归段 1：前面 16 字节是子头（魔数/版本/核网长度/权重段长度），
     * 核网之后紧跟权重段。段 4 不再放权重，它只留词汇表这种器官数据。
     */
    if (seg_find(g_blob, (mem_u32)g_blob_cap, 1u, &off, &len) && len >= 16u) {
        mem_u32 hdr[4];

        memcpy(hdr, g_blob + off, 16u);
        if (hdr[0] == 0x314B4257u && hdr[3] == bp_size() &&
            bp_size() > 0u && 16u + hdr[2] + hdr[3] <= len) {
            const unsigned char *w = g_blob + off + 16u + hdr[2];

            if (bp_set(w, hdr[3])) {
                fprintf(stderr, "权重：段 1 的权重段已装进 %u B，步 %u\n",
                        (unsigned)hdr[3], (unsigned)bp_steps());
                return;
            }
            fprintf(stderr, "权重：段 1 的权重段装不进（%u B），试段 4\n",
                    (unsigned)hdr[3]);
        } else if (hdr[0] == 0x314B4257u) {
            fprintf(stderr, "权重：段 1 的权重段是 %u B，这份二进制要 %u B，不装\n",
                    (unsigned)hdr[3], (unsigned)bp_size());
            return;
        }
    }
    if (!seg_find(g_blob, (mem_u32)g_blob_cap, 4u, &off, &len) || len < 8u) {
        fprintf(stderr, "权重：段 1 与段 4 都没有可用的权重，用现初始化的权重\n");
        return;
    }
    fprintf(stderr, "权重：段 4 有 %u B，这份二进制要 %u B\n",
            (unsigned)len, (unsigned)bp_size());
    if (len != bp_size()) {
        fprintf(stderr, "权重：段 4 与这份二进制不是同一套形状，不装（前向仍用初值）\n");
        return;
    }
    if (!bp_set(g_blob + off, len)) {
        fprintf(stderr, "权重：段 4 装不进（%u B，期望 %u），用现初始化的权重\n",
                (unsigned)len, (unsigned)bp_size());
        return;
    }
    fprintf(stderr, "权重：段 4 已装进 %u B，步 %u\n", (unsigned)len,
            (unsigned)bp_steps());
}

/*
 * 文法奖惩：开 --gram 时才立。文法数据（BNF + 词典）全在 grammar 目录下，
 * 引擎不认识任何汉字；核这边只拿到"这个字合不合"的判定，不碰文件。
 */
static int g_gram;
/* 刚说那串的逐字判定：1 合 / 2 破 / 0 破格后不判。一句到 100 字，表得装得下。 */
static unsigned char g_say_kind[128];   /* 一句到 100 字，判定表跟着放宽 */
static mem_u32 g_say_kn;
/* 判过的句子数 / 其中能收尾的句子数。卡上要一个"说完整的比例"——
   奖惩次数只会单调往上爬，看不出学没学到，这个比例才有上限。 */
static mem_u32 g_sent_n, g_fin_n;
/* --fresh：起来时把读出表清成零，甩掉此前被顶满的旧账。 */
static int g_fresh;

static int th_utf8_step(unsigned char c)
{
    if (c < 0x80)
        return 1;
    if ((c & 0xE0) == 0xC0)
        return 2;
    if ((c & 0xF0) == 0xE0)
        return 3;
    if ((c & 0xF8) == 0xF0)
        return 4;
    return 1;
}

/* 单个字在词典里允许的词类；不在词典里的字按 0 类算（会被判破格）。 */
static int gram_char_class(const char *one, int *cls, int cap)
{
    GlTok t[4];
    int n = gl_tokenize(one, t, 4);
    int i, j, c = 0;

    for (i = 0; i < n; i++)
        for (j = 0; j < t[i].ncls && c < cap; j++)
            cls[c++] = t[i].cls[j];
    return c;
}

/*
 * 逐字判一句。第一个破格之后不再判：那时允许集已经空了，再判会把同一处错
 * 反复罚好几次，表会被过度压。finish 回传"整句能不能收尾"。
 */
static void gram_judge(const char *s, unsigned char *kind, mem_u32 cap,
                       mem_u32 *got, int *finish)
{
    static GlTok tok[GL_MAXTOK];
    static int allow[GLC_NCLASS];
    static char pre[512];
    size_t off = 0;
    mem_u32 k = 0;
    int broken = 0, done = 0, ntok, nallow, i, a;

    *got = 0;
    *finish = 0;
    if (!g_gram || !s || !s[0])
        return;
    pre[0] = 0;
    while (s[off] && k < cap) {
        char one[8];
        int step = th_utf8_step((unsigned char)s[off]);
        int cls[8], nc, hit = 0;

        if (step > 7)
            step = 1;
        memcpy(one, s + off, (size_t)step);
        one[step] = 0;

        ntok = gl_tokenize(pre, tok, GL_MAXTOK);
        nallow = gl_parse(tok, ntok, allow, GLC_NCLASS, &done);
        nc = gram_char_class(one, cls, 8);
        for (i = 0; i < nc; i++)
            for (a = 0; a < nallow; a++)
                if (allow[a] == cls[i])
                    hit = 1;
        kind[k] = broken ? 0u : (hit ? 1u : 2u);
        if (!broken && !hit)
            broken = 1;
        if (off + (size_t)step < sizeof pre) {
            memcpy(pre, s, off + (size_t)step);
            pre[off + (size_t)step] = 0;
        }
        off += (size_t)step;
        k++;
    }
    *got = k;
    ntok = gl_tokenize(s, tok, GL_MAXTOK);
    gl_parse(tok, ntok, allow, GLC_NCLASS, &done);
    *finish = done;
}

/* GPT-2 那套"字节 → 字符"映射的逆表。词表里每行存的是映射后的字符，
   直接显示就是乱码；先逐字符还原成字节，再当 UTF-8 用。 */
static void think_byte_table(int *inv)
{
    int b, n = 0, i;

    for (i = 0; i < 512; i++)
        inv[i] = -1;
    for (b = 0; b < 256; b++) {
        int cp;

        /* 直映射：可见 ASCII 与 161..172 / 174..255 原样；其余顺次排到 256 之后。 */
        if ((b >= 33 && b <= 126) || (b >= 161 && b <= 172) || (b >= 174 && b <= 255))
            cp = b;
        else
            cp = 256 + n++;
        if (cp < 512)
            inv[cp] = b;
    }
}

/* 一个词面必须是完整的 UTF-8：BPE 里有很多只占半个字的碎片，
   说出来就是乱码，这种碎片不进口。 */
static int th_utf8_ok(const unsigned char *s, size_t n)
{
    size_t i = 0;

    while (i < n) {
        unsigned char c = s[i];
        int len, k;

        if (c < 0x80) { i++; continue; }
        else if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        else return 0;
        if (i + (size_t)len > n) return 0;
        for (k = 1; k < len; k++)
            if ((s[i + (size_t)k] & 0xC0) != 0x80)
                return 0;
        i += (size_t)len;
    }
    return 1;
}

static void think_load_words(void)
{
    static int inv[512];
    unsigned int i;
    FILE *f;
    char line[200];

    if (th_word_n)
        return;
    if (!g_vtext && g_vocab_org) {
        /* 快照自带字面：先铺上，txt 在也不覆盖它。 */
        g_vtext = (char (*)[24])malloc((size_t)BP_VOCAB * 24u);
        if (g_vtext)
            memcpy(g_vtext, g_vocab_org, (size_t)BP_VOCAB * 24u);
    }
    f = fopen("dist\\corpus\\bpe50257\\vocab.txt", "rb");
    if (!f) {
        fprintf(stderr, "思考环：打不开词表，先不说字\n");
        return;
    }
    think_byte_table(inv);
    for (i = 0; i < (unsigned int)BP_VOCAB; i++)
        g_id2w[i] = -1;
    if (!g_vtext)
        g_vtext = (char (*)[24])calloc((size_t)BP_VOCAB, 24);
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        unsigned char raw[24];
        size_t rn = 0;
        int ok = 1;
        long wid = -1;

        while (*p && *p != '\r' && *p != '\n')
            p++;
        *p = 0;
        /* 每行是"编号<TAB>词面"：编号记下来当字号，从 TAB 后面开始。 */
        {
            char *tab = strchr(line, '\t');

            if (tab) {
                wid = strtol(line, NULL, 10);
                p = tab + 1;
            } else
                p = line;
        }
        if (!*p)
            continue;
        /* 特殊件（<|endoftext|> 之类）不进口。 */
        if (p[0] == '<')
            continue;
        while (*p) {
            unsigned char c = (unsigned char)*p;
            unsigned int cp;
            int adv, k;

            if (c < 0x80) { cp = c; adv = 1; }
            else if ((c & 0xE0) == 0xC0) { cp = c & 0x1Fu; adv = 2; }
            else if ((c & 0xF0) == 0xE0) { cp = c & 0x0Fu; adv = 3; }
            else if ((c & 0xF8) == 0xF0) { cp = c & 0x07u; adv = 4; }
            else { ok = 0; break; }
            for (k = 1; k < adv; k++) {
                if ((p[k] & 0xC0) != 0x80) { ok = 0; break; }
                cp = (cp << 6) | (unsigned int)(p[k] & 0x3F);
            }
            if (!ok)
                break;
            if (cp >= 512u || inv[cp] < 0) { ok = 0; break; }
            if (rn + 1 >= sizeof raw) { ok = 0; break; }
            raw[rn++] = (unsigned char)inv[cp];
            p += adv;
        }
        if (!ok || !rn)
            continue;
        /* 只留能显示的：控制字符、引号、反斜杠都不要，空白开头也不要。 */
        for (size_t q = 0; q < rn; q++) {
            unsigned char c = raw[q];

            if (c < 0x20 || c == '"' || c == '\\')
                ok = 0;
        }
        if (!ok || raw[0] == ' ' || rn > 23)
            continue;
        if (!th_utf8_ok(raw, rn))
            continue;                       /* 半个字的碎片不进口 */
        if (wid >= 0 && wid < BP_VOCAB && g_vtext && !g_vocab_org) {
            memcpy(g_vtext[wid], raw, rn);
            g_vtext[wid][rn] = 0;
        }
        if (th_word_n >= TH_WORD_MAX)
            continue;                       /* 思考环只收前 1024 个；整表仍照填 */
        memcpy(th_word_buf[th_word_n], raw, rn);
        th_word_buf[th_word_n][rn] = 0;
        th_word_tab[th_word_n] = th_word_buf[th_word_n];
        th_word_id[th_word_n] = (unsigned short)(wid >= 0 ? wid : 0);
        if (wid >= 0 && wid < BP_VOCAB)
            g_id2w[wid] = (short)th_word_n;
        th_word_n++;
    }
    fclose(f);
    mem_think_vocab(th_word_tab, th_word_n);
    fprintf(stderr, "思考环：表 %u 个字\n", th_word_n);
    if (g_vtext)
        mem_vocab_set((const void *)g_vtext, (mem_u32)BP_VOCAB * 24u);
}

/* 一句话切成字，逐字查表；查到的推进语言前向的窗，查不到的跳过。 */
static void lang_push_text(const char *s)
{
    unsigned int i;

    if (!s || !th_word_n)
        return;
    for (i = 0; i < th_word_n; i++) {
        const char *w = th_word_tab[i];
        size_t l = strlen(w);

        if (l && strncmp(s, w, l) == 0) {
            memmove(g_lctx, g_lctx + 1, sizeof g_lctx - sizeof g_lctx[0]);
            g_lctx[63] = th_word_id[i];
            s += l;
            i = (unsigned int)-1;             /* 这个字吃掉了，从头再查 */
            if (!*s)
                break;
        }
    }
}

/* 说的话里有引号/反斜杠要转义：JSON 只认这一种写法。 */
static void json_text(const char *s)
{
    putchar('"');
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;

        if (c == '"' || c == '\\') { putchar('\\'); putchar(c); }
        else if (c >= 0x20) putchar(c);
    }
    putchar('"');
}

/* 人手牵一下：页面把拖动和奖励写成一行塞进 stdin，这里当场改状态。
   不是替核做决定，是给它一个外部事件——跟伸手把真车挪一下一样。
   不用 stdio：fgets 会把多行预读进自己的缓冲，之后 PeekNamedPipe 就永远
   看不到它们了。直接按字节读，自己切行。 */
static void handle_cmd(struct rig *g, const char *line)
{
    double x;
    double z;

    /* 嘴环删了，talk 这条也一并去掉：不再有拿固定词表往下排的发声器。 */
    if (strncmp(line, "talk ", 5) == 0) {
        printf("{\"type\":\"mouth_probe\",\"err\":\"嘴环已删\"}\n");
        fflush(stdout);
        return;
    }
    /* 有人问它一句：先把这句话里认得的词压进输入（听见的那一层），
       再让它多想一会儿，最后用它自己的读出把那句回答说出来。 */
    if (strncmp(line, "ask ", 4) == 0) {
        char said[512];

        mem_think_heard(line + 4);
        if (g_lang)
            lang_push_text(line + 4);     /* 问的这一句也进语言窗，前向照着它走 */
        mem_think_run(240);
        said[0] = 0;
        /* 答话长度也交给想法定：50 到 100 字，短句不收口。 */
        mem_think_say(said, sizeof said, MEM_THINK_SAY_MAX);
        printf("{\"type\":\"say\",\"kind\":\"dialog\",\"text\":");
        json_text(said);
        printf("}\n");
        fflush(stdout);
        return;
    }
    if (sscanf(line, "grab %lf %lf", &x, &z) == 2) {
        g->x = clampd(x, -WORLD, WORLD);
        g->z = clampd(z, -WORLD, WORLD);
        g->speed = 0;
        g->pose.x = (mem_fx)(g->x * 65536.0);
        g->pose.z = (mem_fx)(g->z * 65536.0);
        /* 位置被换过了，旧目标没意义，下一步重挑。 */
        g->roam.have = 0;
        return;
    }
    if (sscanf(line, "goal %lf %lf", &x, &z) == 2) {
        g->roam.tx = (mem_fx)(x * 65536.0);
        g->roam.tz = (mem_fx)(z * 65536.0);
        g->roam.have = 1;
        /* 牵住：目标由人定，roam 这一段不自己换。 */
        g->roam.lock = 1;
        return;
    }
    if (strncmp(line, "free", 4) == 0) {
        g->roam.lock = 0;
        g->roam.have = 0;
        return;
    }
    if (strncmp(line, "reward", 6) == 0) {
        g->rewards++;
        /* 人拍的那一下最算数：直接给它三十拍的余味。 */
        g->rw_pulse = RW_PULSE;
        /* 这一下也记在字上：它刚说的那串，往自己的想法方向推。 */
        if (g_think)
            mem_think_reward(1);
        return;
    }
}

/*
 * 指令走 UDP，不走 stdin。stdin 是别人给的管道，句柄在服务里经常拿不到，
 * 埋在句柄里调试比网络贵。一个 UDP 口谁都能发，页面、脚本、命令行都行。
 */
#ifdef _WIN32
static SOCKET g_cmd_sock = INVALID_SOCKET;

static void cmd_sock_open(void)
{
    WSADATA w;
    struct sockaddr_in a;
    u_long nonblock = 1;

    if (WSAStartup(MAKEWORD(2, 2), &w) != 0)
        return;
    g_cmd_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_cmd_sock == INVALID_SOCKET)
        return;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(8094);
    a.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(g_cmd_sock, (struct sockaddr *)&a, sizeof a) == SOCKET_ERROR) {
        closesocket(g_cmd_sock);
        g_cmd_sock = INVALID_SOCKET;
        return;
    }
    ioctlsocket(g_cmd_sock, FIONBIO, &nonblock);
}

static void drain_cmd_sock(struct rig *g)
{
    char buf[256];
    struct sockaddr_in from;
    int fl;
    int n;

    if (g_cmd_sock == INVALID_SOCKET)
        return;
    for (;;) {
        fl = (int)sizeof from;
        n = recvfrom(g_cmd_sock, buf, (int)sizeof buf - 1, 0,
                     (struct sockaddr *)&from, &fl);
        if (n <= 0)
            return;
        buf[n] = 0;
        while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
            buf[--n] = 0;
        if (n > 0)
            handle_cmd(g, buf);
    }
}
#else
static void cmd_sock_open(void) {}
static void drain_cmd_sock(struct rig *g) { (void)g; }
#endif

static int run_serve(void)
{
    struct rig g;
    struct mem_report rep;
    unsigned int i;

    place_forest();
    rig_init(&g);
    /*
     * 原版的手动口：内核那边是 SYS_MIND_GROW + shell "mind grow"。这里是
     * --grow：起来先长一格再照常跑，好验证"长出来的那一格确实带得走"。
     */
    if (g_grow_now) {
        int nu = mem_grow_unit();

        if (nu < 0)
            fprintf(stderr, "grow: 已到 %u 格上限，没长\n", mem_units_max());
        else {
            fprintf(stderr, "grow: 手动长到 %d 格，立刻落盘（写前 mem_units=%u）\n",
                    nu, mem_units());
            state_save(&g);
            fprintf(stderr, "grow: 落盘后 mem_units=%u\n", mem_units());
        }
    }
    cmd_sock_open();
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
        unsigned long long t_pace = NOW_MS();

        drain_cmd_sock(&g);
        rig_step(&g, &rep);
        /* 无限思考环：每一拍先喂世界，再让它往下想固定步数，永不停。
           想出来的 16 维存在环里，页面以后要它说话时直接从这儿取。 */
        if (g_think) {
            mem_fx w[MEM_THINK_WORLD];

            /* 权重这一拍的前向：整窗前向一次，把隐层签名接进思考的耳朵。
               它自己说的字、听见的字都进了这个 64 位窗。 */
            if (g_lang) {
                mem_fx sig[8];

                if (bp_forward_tick(g_lctx) && bp_forward_sig(sig, 8u) == 8u)
                    mem_think_lang(sig, 8u);
            }
            w[0] = (mem_fx)((mem_u32)g.mood & 7u) * (MEM_FX_ONE / 8);
            w[1] = (mem_fx)(g.speed * 65536.0);
            w[2] = g.out.throttle;
            w[3] = g.out.steer;
            w[4] = g.out.blocked ? MEM_FX_ONE : 0;
            w[5] = (mem_fx)(g.x * 20000.0);
            w[6] = (mem_fx)(g.z * 20000.0);
            w[7] = (mem_fx)(g.rewards & 0xFFFFu);
            mem_think_feed(w, MEM_THINK_WORLD);
            mem_think_run(g_think_budget);
            if (g.steps % 10u == 0u) {
                const mem_fx *th = mem_think_last();
                mem_u32 j;

                printf("{\"type\":\"think\",\"s\":%u,\"th\":[", mem_think_steps());
                for (j = 0; j < MEM_THINK_DIM; j++)
                    printf("%s%.4f", j ? "," : "", (double)th[j] / 65536.0);
                printf("]}\n");
            }
            /* 它想说的话：每 10 拍说一句，50 到 100 字。短于下限不算说完，
               文法那一端也不认。只进车头的思考框。 */
            if (g.steps % 10u == 0u) {
                char said[512];

                said[0] = 0;
                mem_think_say(said, sizeof said, MEM_THINK_SAY_MAX);
                g_say_kn = 0;
                if (g_gram && said[0]) {
                    int fin = 0;

                    gram_judge(said, g_say_kind, (mem_u32)sizeof g_say_kind, &g_say_kn, &fin);
                    /* 说完 = 文法能收尾 且 字数落在 50..100：短句不许混成"完整"。 */
                    if (fin && (g_say_kn < MEM_THINK_SAY_MIN || g_say_kn > MEM_THINK_SAY_MAX))
                        fin = 0;
                    mem_think_gram_reward(g_say_kind, g_say_kn, fin);
                    g_sent_n++;
                    if (fin)
                        g_fin_n++;
                }
                printf("{\"type\":\"thinktext\",\"s\":%u,\"text\":", mem_think_steps());
                json_text(said);
                printf("}\n");
                if (g_lang && said[0])
                    lang_push_text(said);        /* 说出来的字进语言窗，下一拍前向读得到 */
            }
            /* 计分卡片的数据：选字那张表（读出点积）这一拍的前五名，
               每条带上"最近一次奖励的方向"，正负累计一起给。 */
            if (g.steps % 10u == 0u) {
                mem_u32 idx[5];
                mem_i64 sc[5];
                mem_i32 mk[5];
                mem_u32 k = mem_think_top(idx, sc, mk, 5u);
                mem_u32 j, pos = 0, neg = 0, rp = 0, rn = 0;

                /* 一本总账：人为和文法改的是同一张读出表，合计给总数，
                   明细单列"人为"那一半；文法那半在下面的 gr 里。 */
                mem_think_reward_all(&pos, &neg);
                mem_think_reward_tally(&rp, &rn);
                printf("{\"type\":\"score\",\"s\":%u,\"pos\":%u,\"neg\":%u,"
                       "\"rp\":%u,\"rn\":%u,\"top\":[",
                       mem_think_steps(), pos, neg, rp, rn);
                for (j = 0; j < k; j++) {
                    int mv = (int)mk[j];
                    int ms = mv > 0 ? 1 : (mv < 0 ? -1 : 0);
                    int mo = (mv >= 2 || mv <= -2) ? 2 : (mv ? 1 : 0);

                    printf("%s{\"i\":%u,\"v\":%.3f,\"m\":%d,\"o\":%d,\"w\":",
                           j ? "," : "", idx[j],
                           (double)sc[j] * 1000.0 / 65536.0, ms, mo);
                    if (idx[j] < th_word_n && th_word_tab[idx[j]])
                        json_text(th_word_tab[idx[j]]);
                    else
                        printf("\"?\"");
                    printf("}");
                }
                printf("]");
                /* 刚说的那几个字：奖励动的就是这几行，正负方向一起给。 */
                {
                    mem_u32 si[8];
                    mem_i32 sm[8];
                    mem_u32 sn = mem_think_said(si, sm, 8u);

                    printf(",\"said\":[");
                    for (j = 0; j < sn; j++) {
                        int gk = (j < g_say_kn) ? (int)g_say_kind[j] : 0;
                        int sv = (int)sm[j];
                        int ss = sv > 0 ? 1 : (sv < 0 ? -1 : 0);
                        int so = (sv >= 2 || sv <= -2) ? 2 : (sv ? 1 : 0);

                        printf("%s{\"m\":%d,\"o\":%d,\"g\":%d,\"w\":", j ? "," : "",
                               ss, so, gk);
                        if (si[j] < th_word_n && th_word_tab[si[j]])
                            json_text(th_word_tab[si[j]]);
                        else
                            printf("\"?\"");
                        printf("}");
                    }
                    printf("]");
                }
                /* 文法那一路的累计：和人为奖励分开，卡片上单独一排。 */
                if (g_gram) {
                    mem_u32 gp = 0, gn = 0;

                    mem_think_gram_tally(&gp, &gn);
                    printf(",\"gr\":{\"p\":%u,\"n\":%u}", gp, gn);
                }
                /* 说完整的比例：奖惩次数只涨不落，看不出学没学到，这个比例有上限。 */
                if (g_gram)
                    printf(",\"fs\":%u,\"ft\":%u", g_fin_n, g_sent_n);
                /* 权重输出层的前五也一起带上：卡片下面那一排用它。 */
                if (g_lang) {
                    mem_u32 ids[5];
                    mem_i64 ls[5];
                    mem_u32 lk = bp_forward_top(ids, ls, 5u);

                    printf(",\"lang\":[");
                    for (j = 0; j < lk; j++) {
                        printf("%s{\"i\":%u,\"v\":%.2f,\"w\":", j ? "," : "",
                               ids[j], (double)ls[j] / 65536.0);
                        if (g_vtext && g_vtext[ids[j]][0])
                            json_text(g_vtext[ids[j]]);
                        else
                            printf("\"?\"");
                        printf("}");
                    }
                    printf("]");
                }
                printf("}\n");
            }
        }
        printf("{\"type\":\"pose\",\"t\":%.1f,\"x\":%.3f,\"z\":%.3f,\"h\":%.4f,"
               "\"v\":%.3f,\"mood\":\"%s\",\"thr\":%.3f,\"steer\":%.3f,"
               "\"blocked\":%u,\"arrived\":%u,\"tx\":%.2f,\"tz\":%.2f,"
               "\"hits\":%u,\"rw\":%u}\n",
               g.steps * DT, g.x, g.z, g.head, g.speed, mem_npc_mood_name(g.mood),
               (double)g.out.throttle, (double)g.out.steer, g.out.blocked,
               g.out.arrived, (double)g.roam.tx / 65536.0,
               (double)g.roam.tz / 65536.0, g.hits, g.rewards);
        fflush(stdout);
        /*
         * 撞死就重开一趟。serve 原来只把 dead 置位、没有任何一处处理它：
         * 车贴在树边停住，之后每拍几何接触都记一次 hits，outs 永远不涨——
         * 线上到点几乎为零就是这个。和 bench 一样回起点重挑目标。
         */
        if (g.dead)
            reset_run(&g, 0.0, 0.0, 0.0);
        grow_watch(&g);
        /* 每两秒把 mindset 和它换来的动作配在一起打一行：看标签和动作对不对得上。 */
        if (g.steps % 20u == 0u)
            fprintf(stderr, "tick mood=%s v=%.2f thr=%.2f steer=%.2f arr=%u rw=%u prog=%.3f credit=%u npcl=%u act=%u drift=%.4f\n",
                    mem_npc_mood_name(g.mood), g.speed,
                    (double)g.out.throttle, (double)g.out.steer,
                    g.out.arrived, g.rewards, g.prog, mem_credit_steps(),
                    mem_npc_credit_steps(), act_steps(),
                    (double)mem_plasticity_get()->drift / 65536.0);
        /* 每五秒落一次：杀进程不带商量，不能只指望退出那一拍。 */
        if (g.steps % 50u == 0u)
            state_save(&g);
        if (g_stop)
            break;
        /*
         * 节拍补足，而不是每拍固定再睡 100 ms。
         * 设计是 10 拍/秒：一拍该占 100 ms。原来无条件 Sleep(100)，于是
         * "算 88 ms + 睡 100 ms" 变成 188 ms 一拍，五拍/秒——主机越快越快不了。
         * 现在只补到 100 ms 为止；某拍真超过 100 ms 就不再睡，跑满算力。
         */
        {
            unsigned long long spent = NOW_MS() - t_pace;

            if (spent < 100ull)
                SLEEP_MS((int)(100ull - spent));
        }
    }
    state_save(&g);
    fprintf(stderr, "actfp: end steps=%u cr=%u fp=%08x%s\n", act_steps(), act_cr_n,
            act_fp(), act_fp() == act_fp_0 ? "" : " (changed)");
    fprintf(stderr, "state: saved on the way out\n");
    return 0;
}

int main(int argc, char **argv)
{
    int serve = 0;
    unsigned int fast = 0;
    unsigned int bench = 0;
    unsigned int bench_steps = 0;
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--serve") == 0) {
            serve = 1;
        } else if (strcmp(argv[i], "--bench") == 0 && i + 1 < argc) {
            /* 跑分：几个种子。世界、噪声、起点都按种子钉死，输出一行一个种子。 */
            bench = (unsigned int)strtoul(argv[++i], NULL, 10);
            g_quiet = 1;
        } else if (strcmp(argv[i], "--benchsteps") == 0 && i + 1 < argc) {
            bench_steps = (unsigned int)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--quiet") == 0) {
            g_quiet = 1;
        } else if (strcmp(argv[i], "--fast") == 0 && i + 1 < argc) {
            fast = (unsigned int)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--state") == 0 && i + 1 < argc) {
            snprintf(g_state, sizeof g_state, "%s", argv[++i]);
        } else if (strcmp(argv[i], "--nogrow") == 0) {
            g_grow_off = 1;
        } else if (strcmp(argv[i], "--grow") == 0) {
            g_grow_now = 1;
        } else if (strcmp(argv[i], "--no-bracket") == 0) {
            /* 摘夹子：倒车回到 VREV，跟没戴过一样。想对照就这一行。 */
            vrev_used = VREV;
        } else if (strcmp(argv[i], "--think") == 0) {
            /* 打开无限思考环；可选跟一个步数，默认每拍 24 步。 */
            g_think = 1;
            if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9')
                g_think_budget = (mem_u32)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--lang") == 0) {
            /* 权重每拍在核里跑一次完整前向：注意力整窗 + 卷积池 + 细切片 + 组合层。 */
            g_lang = 1;
        } else if (strcmp(argv[i], "--gram") == 0) {
            /* 文法奖惩：说的话逐字判"落在允许类 / 第一处破格"，奖惩打回读出表。
               数据文件固定在 grammar 下，不额外给参数。 */
            g_gram = 1;
        } else if (strcmp(argv[i], "--fresh") == 0) {
            /* 读出表从快照里带过来的若是被顶满的旧账，核起来时先清成零，
               用现在夹过的增益重学。只清这一张表，别的行当照旧。 */
            g_fresh = 1;
        } else if (strcmp(argv[i], "--mood") == 0 && i + 1 < argc) {
            /* 诊断：钉死心情，量这一层对行为的影响。 */
            g_force_mood = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--act") == 0 && i + 1 < argc) {
            /* 动作头接管比例，0..1。0 时不接管、也不学。 */
            g_act_mix = atof(argv[++i]);
            if (g_act_mix < 0.0)
                g_act_mix = 0.0;
            else if (g_act_mix > 1.0)
                g_act_mix = 1.0;
        } else if (strcmp(argv[i], "--hprobe") == 0) {
            g_hprobe = 1;
        } else if (strcmp(argv[i], "--actseed") == 0 && i + 1 < argc) {
            /* 诊断：换探索噪声序列，量两组配置的差别是不是随机波动。 */
            act_seed_set((mem_u32)strtoul(argv[++i], NULL, 10));
        }
    }
    /* 哪个二进制在跑，日志里要认得出，不然"换了没有"没法核对。 */
    fprintf(stderr, "build: %s %s\n", __DATE__, __TIME__);
    fprintf(stderr, "bracket: %s (vrev_used %.2f)\n",
            vrev_used < VREV ? "on" : "off", vrev_used);
    if (bench)
        return run_bench(bench, bench_steps);
    if (fast)
        return run_fast(fast);
    if (serve) {
        if (g_think)
            think_load_words();
        if (g_fresh) {
            mem_think_fresh();
            fprintf(stderr, "读出表：--fresh 清成零，用夹过的增益重学\n");
        }
        if (g_lang) {
            bp_forward_init();
            fprintf(stderr, "权重：前向开在核里（注意力 + 卷积池 + 细切片 + 组合层）\n");
        }
        if (g_gram) {
            if (gl_load("grammar\\zh.bnf", "grammar\\zh.auto;grammar\\zh.lex")) {
                fprintf(stderr, "文法：载入 %d 条词，奖惩按 合 +60（同字只领一次）/−600，收尾 +1800，"
                                "单次最多动 90（人 1500）\n",
                        gl_word_count());
            } else {
                fprintf(stderr, "文法：载入失败，奖惩关\n");
                g_gram = 0;
            }
        }
        return run_serve();
    }
    return run_csv();
}

