/*
 * 板上那台机器的"外面这一层"，C 写。
 *
 * 它是 board.py 的 C 版本，但不再重写一遍世界：`#include "driver.c"` 把
 * driver 的 place_forest / pick_goal / skill_drive / roam_step 原样拿过来调，
 * **driver.c 一个字节不动**，PC 上那套训练（--serve / --bench）照旧能跑。
 *
 * 分工和 PC 上的 driver 是同一套，只把两件事换掉：
 *   - 心情：不在这里算，读板子 `s31: p` 那行的末二段；
 *   - 身体：不在这里积分，读板子报的关节 q，折成下一组关节再发回去。
 * 其余照旧：林子、目标、技能、到点、奖励，全在这一层。
 *
 * 关节口径（这台身体，写在 intent_to_joints 一处）：
 *   q0 = 里程表（米）   q1 = 前轮转角（弧度，±0.45）
 * 车头不直接是关节：车头按 bicycle 模型从"走过多少米 + 打了多少舵"折出来，
 * 所以车不动就转不了方向，走起来才画弧——这是车，不是方块。
 *
 * 用法：
 *   build\board.exe COM7
 *   node tools\drive\server.js 8090 --bridge --board COM7   （server.js 自己有这个分支）
 *
 * 串口那边只认内核给的这几条（见 src/kernel/fortuna/main.c 的串口一节）：
 *   joint <hex>...   各轴绝对目标，Q16.16
 *   reward / punish / free / status
 * 板子回的话：
 *   s31: p <count> [q t]... <mood> <hold>     20 Hz
 *   s31: mem st ... rw .. pun .. c .. g ..    1 s
 */
#define main driver_host_main
#include "driver.c"
#undef main

/* 轴的种类只有内核那份契约里那几个：这里用它，不在外面另抄一份。 */
#include "joint.h"

/* 这台身体的量级与量程。都属于"外面知道、内核不必知道"的那一类。 */
#define BOARD_TICK 0.010  /* 内核一拍 10 ms：步长按这个折 */
#define BOARD_VMAX 3.00   /* 与 driver.c 的 VMAX 同值：车还是那台车 */
#define BOARD_SLEW 4.00   /* 关节每拍能给多快：只做"不许瞬移"的安全上限，不当变速档用 */
#define BOARD_WMAX 1.00   /* 舵量 [-1,1]：满舵就是 STEER_MAX，与 driver.c 同一把舵 */
#define BOARD_SMAX 3000.0 /* 里程表量程 ±3000 m：它是计数器，不是位置，不能顶死 */
#define BOARD_DMAX STEER_MAX /* 前轮转角 ±0.45 rad，和 driver.c 同一把舵 */
#define BOARD_AXES 8      /* 位姿行最多认几根轴 */

#define BOARD_EMIT_HZ 50.0
#define BOARD_GOAL_DWELL 25u  /* 两次重挑目标之间至少隔几拍（10 Hz 下 ≈ 2.5 s） */
#define BOARD_SMOOTH 0.07 /* 秒：抹平 20 Hz 台阶，滞后约 70 ms */

/* driver 的 rig：世界、技能、位姿都装在里面。板子模式下只换心情与身体两处。 */
static struct rig g;

/* ---------------- 板子报进来的东西 ---------------- */
static HANDLE b_com = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION b_cs;

static unsigned int b_n;                  /* 板子现在有几根轴 */
static mem_fx b_q[BOARD_AXES];            /* 现在在哪（Q16.16） */
static mem_fx b_t[BOARD_AXES];            /* 关节层正要去哪 */
static char b_mood[16] = "idle";
static unsigned int b_hold;
static unsigned int b_seen;               /* 收到过一行 p */
static double b_rx_t;                     /* 最近一次 p 行的时刻 */
static mem_u32 b_credit, b_goal_taken;    /* 心跳里的 c / g，排障看 */
static mem_u32 b_rw_board, b_pun_board;   /* 板上自己记的 reward / punish 数 */

static unsigned int b_warned;             /* 已经说过"板子没被描述" */
static int g_debug;                       /* AEVUM_BOARD_DEBUG=1：每秒一行意图 */

/* ---------------- 时间 ---------------- */
static double now_s(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;

    if (f.QuadPart == 0)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}

/* ---------------- 串口 ---------------- */
static int b_open(const char *port)
{
    char path[64];
    DCB dcb;
    COMMTIMEOUTS to;

    snprintf(path, sizeof path, "\\\\.\\%s", port);
    b_com = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                        OPEN_EXISTING, 0, NULL);
    if (b_com == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "board: 打不开 %s（错误 %lu）\n", path, GetLastError());
        return 0;
    }
    memset(&dcb, 0, sizeof dcb);
    dcb.DCBlength = sizeof dcb;
    if (!GetCommState(b_com, &dcb)) {
        fprintf(stderr, "board: 读不到串口参数（错误 %lu）\n", GetLastError());
        return 0;
    }
    dcb.BaudRate = CBR_115200;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    dcb.fParity = FALSE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    /* 开串口这一下别把 DTR/RTS 拉到"正在复位"上：板子在跑就别动它。 */
    dcb.fDtrControl = DTR_CONTROL_DISABLE;
    dcb.fRtsControl = RTS_CONTROL_DISABLE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    if (!SetCommState(b_com, &dcb)) {
        fprintf(stderr, "board: 设不了串口参数（错误 %lu）\n", GetLastError());
        return 0;
    }
    to.ReadIntervalTimeout = 20;
    to.ReadTotalTimeoutMultiplier = 0;
    to.ReadTotalTimeoutConstant = 20;
    to.WriteTotalTimeoutMultiplier = 0;
    to.WriteTotalTimeoutConstant = 100;
    SetCommTimeouts(b_com, &to);
    PurgeComm(b_com, PURGE_RXCLEAR | PURGE_TXCLEAR);
    return 1;
}

static void b_send(const char *line)
{
    char buf[128];
    DWORD wr = 0;
    int k;

    if (b_com == INVALID_HANDLE_VALUE)
        return;
    k = snprintf(buf, sizeof buf, "%s\n", line);
    if (k <= 0)
        return;
    if (!WriteFile(b_com, buf, (DWORD)k, &wr, NULL))
        fprintf(stderr, "board: 写串口失败（错误 %lu）\n", GetLastError());
}

static mem_fx b_hex(const char *tok)
{
    return (mem_fx)(mem_u32)strtoul(tok, NULL, 16);
}

/* ---------------- 把这台身体说给内核听 ---------------- */
/*
 * 内核不知道自己管着几根轴、轴多长：bind 一包就是 joint.h 的线上格式
 * （轴数、保留字节、每根轴 24 字节：id/axis/flags/保留/home/min/max/
 * forward/turn，全小端）。这边只管把数写进去。
 */
static void b_put_u32(unsigned char *p, mem_u32 v)
{
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
    p[2] = (unsigned char)((v >> 16) & 0xffu);
    p[3] = (unsigned char)((v >> 24) & 0xffu);
}

static void b_fill_desc(unsigned char *d, unsigned char id, unsigned char axis,
                        mem_fx home, mem_fx min, mem_fx max, mem_fx fwd,
                        mem_fx turn)
{
    d[0] = id;
    d[1] = axis;
    d[2] = 0u;
    d[3] = 0u;
    b_put_u32(d + 4, (mem_u32)home);
    b_put_u32(d + 8, (mem_u32)min);
    b_put_u32(d + 12, (mem_u32)max);
    b_put_u32(d + 16, (mem_u32)fwd);
    b_put_u32(d + 20, (mem_u32)turn);
}

static void b_send_bind(void)
{
    unsigned char w[2u + 2u * 24u];
    char hex[2u * sizeof w + 2u];
    char line[2u * sizeof w + 16u];
    mem_fx slim = (mem_fx)(BOARD_SMAX * 65536.0);
    mem_fx dlim = (mem_fx)(BOARD_DMAX * 65536.0);
    mem_fx one = (mem_fx)65536;
    unsigned int i;
    unsigned int n = 0;

    w[0] = 2u;                 /* 两根轴 */
    w[1] = 0u;
    /* 轴 0：里程表，直线轴；走过 1 米 = q 变 1.0。可正可负（倒车也记数）。 */
    b_fill_desc(w + 2u, 0u, JOINT_AXIS_LINEAR, 0, -slim, slim, one, 0);
    /* 轴 1：前轮转角，转动轴；打 1 弧度 = q 变 1.0 */
    b_fill_desc(w + 2u + 24u, 1u, JOINT_AXIS_ROTARY, 0, -dlim, dlim, 0, one);

    for (i = 0; i < sizeof w; i++)
        n += (unsigned int)snprintf(hex + n, sizeof hex - n, "%02x", w[i]);
    hex[n] = 0;
    snprintf(line, sizeof line, "bind %s", hex);
    b_send(line);
    fprintf(stderr, "board: %s\n", line);
    fprintf(stderr, "board: bind 2 轴（里程 ±%.1f m、前轮转角 ±%.2f rad，轴距 %.3f m）\n",
            (double)BOARD_SMAX, (double)BOARD_DMAX, (double)WHEELBASE);
}

/* 每拍走多快：这台机器的速度，按同一口径报给内核。 */
static void b_send_slew(void)
{
    char line[32];
    mem_u32 per = (mem_u32)((double)BOARD_SLEW * BOARD_TICK * 65536.0);

    if (per == 0u)
        per = 1u;
    snprintf(line, sizeof line, "slew %x", per);
    b_send(line);
    fprintf(stderr, "board: slew %u/拍（%.3f m/s、%.3f rad/s）\n", per,
            (double)per / 65536.0 / BOARD_TICK,
            (double)per / 65536.0 / BOARD_TICK);
}

/* s31: p <count> [q t]... <mood> <hold> —— 有几根轴就报几对。 */
static void b_parse_pose(char *body)
{
    char *t;
    unsigned int n, i, hold = 0;
    mem_fx q[BOARD_AXES], tg[BOARD_AXES];
    char mood[16] = "idle";

    t = strtok(body, " ");            /* "p" */
    if (!t)
        return;
    t = strtok(NULL, " ");
    if (!t)
        return;
    n = (unsigned int)strtoul(t, NULL, 10);
    if (n > BOARD_AXES)                /* 不认识的形状，整行丢掉 */
        return;
    for (i = 0; i < n; i++) {
        t = strtok(NULL, " ");
        if (!t)
            return;
        q[i] = b_hex(t);
        t = strtok(NULL, " ");
        if (!t)
            return;
        tg[i] = b_hex(t);
    }
    t = strtok(NULL, " ");
    if (t) {
        snprintf(mood, sizeof mood, "%s", t);
    }
    t = strtok(NULL, " ");
    if (t)
        hold = (unsigned int)strtoul(t, NULL, 10);

    EnterCriticalSection(&b_cs);
    b_n = n;
    memcpy(b_q, q, sizeof q);
    memcpy(b_t, tg, sizeof tg);
    memcpy(b_mood, mood, sizeof b_mood);
    b_hold = hold;
    b_seen = 1;
    b_rx_t = now_s();
    LeaveCriticalSection(&b_cs);
}

/* s31: mem st … rw <n> … pun <n> … c <n> … g <n> … —— 只取四个数。 */
static void b_parse_mem(char *body)
{
    char *t;
    mem_u32 *slot = NULL;

    for (t = strtok(body, " "); t; t = strtok(NULL, " ")) {
        if (strcmp(t, "rw") == 0)
            slot = &b_rw_board;
        else if (strcmp(t, "pun") == 0)
            slot = &b_pun_board;
        else if (strcmp(t, "c") == 0)
            slot = &b_credit;
        else if (strcmp(t, "g") == 0)
            slot = &b_goal_taken;
        else if (slot) {
            *slot = (mem_u32)strtoul(t, NULL, 10);
            slot = NULL;
        }
    }
}

static void b_line(char *s)
{
    if (strncmp(s, "s31: ", 5) != 0)
        return;
    if (strncmp(s + 5, "p ", 2) == 0) {
        if (g_debug)
            fprintf(stderr, "board | %s\n", s);
        b_parse_pose(s + 5);
    }
    else if (strncmp(s + 5, "mem st ", 7) == 0)
        b_parse_mem(s + 5);
    else if (strncmp(s + 5, "rx ", 3) == 0)
        fprintf(stderr, "%s\n", s);   /* 它收到了什么，原样留一行痕 */
}

static DWORD WINAPI b_reader(LPVOID arg)
{
    char buf[512];
    char line[512];
    unsigned int used = 0;
    DWORD got = 0;
    DWORD i;

    (void)arg;
    for (;;) {
        if (!ReadFile(b_com, buf, sizeof buf, &got, NULL)) {
            fprintf(stderr, "board: 读串口失败（错误 %lu）\n", GetLastError());
            Sleep(200);
            continue;
        }
        for (i = 0; i < got; i++) {
            char c = buf[i];

            if (c == '\r')
                continue;
            if (c == '\n') {
                line[used] = 0;
                if (used)
                    b_line(line);
                used = 0;
            } else if (used + 1 < sizeof line) {
                line[used++] = c;
            }
        }
    }
    return 0;
}

/* ---------------- 世界 <- 关节 ---------------- */
/* 板子报的 q0/q1：走了多少米、打了多少舵。 */
static void b_pose_now(double *s, double *d, unsigned int *n, char *mood, unsigned int moodcap)
{
    EnterCriticalSection(&b_cs);
    *n = b_n;
    *s = b_n > 0 ? (double)b_q[0] / 65536.0 : 0.0;
    *d = b_n > 1 ? (double)b_q[1] / 65536.0 : 0.0;
    if (mood && moodcap)
        snprintf(mood, moodcap, "%s", b_mood);
    LeaveCriticalSection(&b_cs);
}

/* 板子报的心情名，只在调试行里露一面；动作选哪种心情由这边定。 */
static char b_mood_out[16] = "idle";

/*
 * 这台身体的形状，只写在这一处：
 *   q0 = 里程表（米），q1 = 前轮转角（弧度）。
 * 车头不在这两根轴上，它由"走过多少米 + 打了多少舵"折出来：
 *   dψ = |ds| / 轴距 · tan δ
 * 与 driver.c 在 PC 上用的那一行是同一个式子，所以板上的车和训练时的车
 * 是同一台车。站着不动，舵打死车头也不动；只有走起来才画弧。
 *
 * 进来的是"每秒走多少米 / 每秒转多少弧度"，那是 driver 自己算出来的意图
 * 速度（它已经过加减速与阻力），不是油门值——油门值和速度之间隔着 ACC，
 * 直接当速度用，车就只会挪毫米。
 */
static void intent_to_joints(double s0, double d0, double v, double w,
                             double *qs, double *qd)
{
    double s;
    double d;
    double k;

    if (v > BOARD_VMAX)
        v = BOARD_VMAX;
    if (v < -BOARD_VMAX)
        v = -BOARD_VMAX;
    if (w > 1.0)
        w = 1.0;
    if (w < -1.0)
        w = -1.0;

    s = s0 + v * DT;

    if (s > BOARD_SMAX)
        s = BOARD_SMAX;
    if (s < -BOARD_SMAX)
        s = -BOARD_SMAX;

    /*
     * 意图里的转向是"舵打到底的几分之几"，和 driver.c 一样：它直接乘
     * STEER_MAX 变成前轮转角，车头转多快由 bicycle 式子按速度折出来。
     * 这里千万别把它当成"每秒转多少弧度"再折一次：速度一高，那把舵
     * 只能折出很小的角速度，车就只会画大圈，永远追不上跟前的目标。
     */
    d = w * BOARD_DMAX;
    if (d > BOARD_DMAX)
        d = BOARD_DMAX;
    if (d < -BOARD_DMAX)
        d = -BOARD_DMAX;
    /* 舵也是一步步打的，不是瞬移：2 rad/s 上限，看起来才像在转方向盘。 */
    k = 2.0 * DT;
    if (d > d0 + k)
        d = d0 + k;
    if (d < d0 - k)
        d = d0 - k;

    *qs = s;
    *qd = d;
}

static void b_send_joints(double s, double d)
{
    char line[96];
    mem_u32 q0 = (mem_u32)(mem_fx)(s * 65536.0);
    mem_u32 q1 = (mem_u32)(mem_fx)(d * 65536.0);

    snprintf(line, sizeof line, "joint %08x %08x", q0, q1);
    b_send(line);
}

/* ---------------- 给页面听 ---------------- */
static double b_disp[5];    /* 抹平后的 x z h tx tz */
static int b_disp_on;
static double b_emit_t;
static double b_lastx, b_lastz;
static double b_speed;

static double wrapd(double a)
{
    while (a >= PI)
        a -= 2.0 * PI;
    while (a < -PI)
        a += 2.0 * PI;
    return a;
}

/*
 * 车身位姿：不是从关节直接读出来的，是从关节积出来的。
 * 关节只给"走了多少米"和"打了多少舵"，车头与位置由 bicycle 模型折——
 * 这就是这台车的行为：不打方向不会拐，站着不动打方向也不会拐。
 */
static double b_cx, b_cz, b_ch;
static double b_s_prev, b_d_prev;
static int b_car_on;
static double b_v;      /* 当前车速，m/s：由油门经 ACC/DRAG/ROLL 折出来 */
static double b_ts = 0.0, b_td = 0.0;   /* 上一次发给关节的目标（里程、舵角） */
static int b_t_on;

/*
 * bind 会把每根轴拉回 home（jq = home = 0），板子记住的里程与舵角就此清零。
 * 这边的位姿是从 q 的增量积出来的，收到这次"清零"必须一起归位，否则那一下
 * 会被当成倒着开了几十米——实测能把车瞬间甩到 40 m 外。
 */
static void b_car_reset(void)
{
    b_cx = 0.0;
    b_cz = 0.0;
    b_ch = 0.0;
    b_s_prev = 0.0;
    b_d_prev = 0.0;
    b_ts = 0.0;
    b_td = 0.0;
    b_car_on = 0;
    b_t_on = 0;
    b_v = 0.0;
    g.x = 0.0;
    g.z = 0.0;
    g.head = 0.0;
}

/*
 * 油门 → 速度：与 driver.c 主循环里逐拍积分的那三行是同一份算式。
 * 加速度是 ACC，阻力是随速度的一次项加接地滚阻，所以松油门会自然滑行，
 * 不会瞬间停；倒车限 VREV。车上看到的速度，就还是训练时的速度。
 */
static double b_speed_cmd(double thr, double vnow)
{
    double dir = vnow > 0.01 ? 1.0 : (vnow < -0.01 ? -1.0 : 0.0);
    double acc = thr * (double)ACC - (double)DRAG * vnow - (double)ROLL * dir;
    double nv = vnow + acc * (double)DT;

    if (dir > 0.0 && nv < 0.0)
        nv = 0.0;
    if (dir < 0.0 && nv > 0.0)
        nv = 0.0;
    if (nv < 0.01 && nv > -0.01)
        nv = 0.0;
    if (nv > (double)VMAX)
        nv = (double)VMAX;
    if (nv < -(double)VREV)
        nv = -(double)VREV;
    return nv;
}

static void b_car_update(double s, double d)
{
    double ds;
    double dm;
    double dpsi;

    if (!b_car_on) {
        b_s_prev = s;
        b_d_prev = d;
        b_car_on = 1;
        return;
    }
    ds = s - b_s_prev;
    /*
     * 一拍里跳了超过半米，那不是开出来的，是账被清了（bind 把轴拉回 home，
     * 或者串口断了一下只剩旧回声）。这种跳只当重新对账，不当位移——否则
     * 车会被那一下甩到十几米外，然后一直算"出界"。
     */
    if (ds > 0.9 || ds < -0.9) {
        b_s_prev = s;
        b_d_prev = d;
        return;
    }
    dm = 0.5 * (d + b_d_prev);
    /* 与 driver.c 同一行：dh = |v|/L·tanδ，倒车时车头也按舵的方向转。 */
    dpsi = fabs(ds) / (double)WHEELBASE * tan(dm);
    b_ch = wrapd(b_ch + dpsi);
    b_cx += ds * cos(b_ch - 0.5 * dpsi);
    b_cz += ds * sin(b_ch - 0.5 * dpsi);
    b_s_prev = s;
    b_d_prev = d;
}

static void b_emit(double now)
{
    double s[5];
    double dt, k;
    double qs, qd;
    char mood[16];
    unsigned int n;

    b_pose_now(&qs, &qd, &n, mood, sizeof mood);
    s[0] = b_cx;
    s[1] = b_cz;
    s[2] = b_ch;
    /*
     * 页面把 tx/tz 当"那个光圈"画出来，所以这里必须是目标本身。
     * 之前填的是前轴坐标，光圈就一直压在车身前面——看起来像目标长在
     * 车底下，实际是发错字段。
     */
    s[3] = (double)g.roam.tx / 65536.0;
    s[4] = (double)g.roam.tz / 65536.0;

    if (!b_disp_on) {
        memcpy(b_disp, s, sizeof s);
        b_lastx = s[0];
        b_lastz = s[1];
        b_emit_t = now;
        b_disp_on = 1;
    } else {
        dt = now - b_emit_t;
        if (dt < 1e-3)
            dt = 1e-3;
        k = 1.0 - exp(-dt / BOARD_SMOOTH);
        b_disp[0] += (s[0] - b_disp[0]) * k;
        b_disp[1] += (s[1] - b_disp[1]) * k;
        b_disp[2] += wrapd(s[2] - b_disp[2]) * k;
        /* 光圈不平滑：新目标一挑出来就得在原地亮起，滑过去等于画一条假轨迹。 */
        b_disp[3] = s[3];
        b_disp[4] = s[4];
        {
            /* 页面那句 speed 报的是车真正的速度：就是这一拍发给关节的车速，
               不从 20 Hz 台阶里量，也不封顶 2——封了，3 m/s 的车看着只有 2。 */
            b_speed = b_v < 0.0 ? -b_v : b_v;
        }
        b_lastx = b_disp[0];
        b_lastz = b_disp[1];
        b_emit_t = now;
    }

    printf("{\"type\":\"pose\",\"t\":%.1f,\"x\":%.3f,\"z\":%.3f,\"h\":%.4f,"
           "\"v\":%.3f,\"mood\":\"%s\",\"hits\":%u,\"rw\":%u,"
           "\"tx\":%.2f,\"tz\":%.2f}\n",
           fmod(now, 10000.0), b_disp[0], b_disp[1], b_disp[2], b_speed,
           b_mood_out, g.hits, g.rewards + b_rw_board,
           b_disp[3], b_disp[4]);
    fflush(stdout);
}

/* ---------------- 页面来的命令（UDP 8094，和 driver 同一个口） ---------------- */
static void b_cmd(const char *line)
{
    double x, z;

    if (sscanf(line, "goal %lf %lf", &x, &z) == 2 ||
        sscanf(line, "grab %lf %lf", &x, &z) == 2) {
        /*
         * 页面那边的 goal 不接。训练的目标永远由这边按原方式就地随机挑：
         * 车头前 2.0–6.5 m 的扇面里、不压树、不出场。接了页面那个点，
         * 目标就会跑到十几米外，车一路追着一个看不见的点，也不是训练。
         */
        (void)x;
        (void)z;
        return;
    }
    if (strncmp(line, "free", 4) == 0) {
        g.roam.lock = 0;
        g.roam.have = 0;
        b_send("free");
        return;
    }
    if (strncmp(line, "reward", 6) == 0) {
        g.rewards++;
        b_send("reward");       /* 这一下也要进板子上那个核的偏置口 */
        return;
    }
    if (strncmp(line, "punish", 6) == 0) {
        b_send("punish");
        return;
    }
    if (strncmp(line, "move", 4) == 0 || strncmp(line, "turn", 4) == 0 ||
        strncmp(line, "status", 6) == 0) {
        b_send(line);           /* 调试直通：内核认的命令原样下去 */
        return;
    }
    fprintf(stderr, "board: 不认的命令 %s\n", line);
}

static SOCKET g_udp = INVALID_SOCKET;

static void b_udp_open(void)
{
    WSADATA w;
    struct sockaddr_in a;
    u_long nonblock = 1;

    if (WSAStartup(MAKEWORD(2, 2), &w) != 0)
        return;
    g_udp = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_udp == INVALID_SOCKET)
        return;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(8094);
    a.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(g_udp, (struct sockaddr *)&a, sizeof a) == SOCKET_ERROR) {
        closesocket(g_udp);
        g_udp = INVALID_SOCKET;
        return;
    }
    ioctlsocket(g_udp, FIONBIO, &nonblock);
}

static void b_udp_drain(void)
{
    char buf[256];
    struct sockaddr_in from;
    int fl, n;

    if (g_udp == INVALID_SOCKET)
        return;
    for (;;) {
        fl = (int)sizeof from;
        n = recvfrom(g_udp, buf, (int)sizeof buf - 1, 0, (struct sockaddr *)&from, &fl);
        if (n <= 0)
            return;
        buf[n] = 0;
        while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
            buf[--n] = 0;
        if (n > 0)
            b_cmd(buf);
    }
}

/* ---------------- 一拍：外面算意图，折成关节发下去 ---------------- */
static unsigned long b_steps;   /* b_step 被调了多少次，用来核对它到底跑在几赫兹 */
static unsigned long b_pick_at; /* 上次重挑目标是第几拍 */
static double b_gx, b_gz;       /* 真正在追的那个光圈（外面自己记账，不受内核改写） */
static int b_g_have;

/*
 * 撞没撞：车身不是一个点，是一个 1 米长、半米多宽的壳子。
 * 只用圆心那一个 0.42 m 的圆去比，车头或车尾压进树里也判不出来——
 * 屏幕上看着明明啃进树干，hits 却不加。这里沿车轴取后轴、中心、前轴
 * 三点，各带 0.30 m 半宽，拼成一个胶囊，和车模的实际轮廓对得上。
 * 顶到林场边界也算撞，不然车会开出树线。
 */
#define B_HALF_W 0.30   /* 车半宽 */
#define B_HALF_L 0.35   /* 车轴前后各 0.35 m */
static double b_pen;    /* 这一拍被树干挡掉的深度，>0 就是撞上了 */

/* 最近一棵树还剩多少净空，负数就是已经压进去了。 */
static double b_clear(void)
{
    unsigned int i;
    unsigned int p;
    double best = 1e9;

    for (p = 0; p < 3u; p++) {
        double off = (p == 0) ? -B_HALF_L : (p == 2 ? B_HALF_L : 0.0);
        double px = b_cx + off * cos(b_ch);
        double pz = b_cz + off * sin(b_ch);

        for (i = 0; i < nobs; i++) {
            double ox = (double)obs[i].x / 65536.0;
            double oz = (double)obs[i].z / 65536.0;
            double orr = (double)obs[i].r / 65536.0;
            double dx = px - ox;
            double dz = pz - oz;
            double gap = sqrt(dx * dx + dz * dz) - (orr + B_HALF_W);

            if (gap < best)
                best = gap;
        }
    }
    return best;
}

static unsigned int b_hit(void)
{
    if (b_cx > WORLD || b_cx < -WORLD || b_cz > WORLD || b_cz < -WORLD)
        return 1u;
    if (nobs == 0u)
        return 0u;
    /* 压进去就被推出来了，所以问"这一拍压过没有"，而不是问现在还在不在里面。 */
    return b_pen > 0.0 ? 1u : 0u;
}

/*
 * 树是实的：车壳子压进树干多少，就沿法线把它推回多少。
 * 这不是"决定"车往哪走，是约束——像地面挡住轮子那样，不许穿过去。
 * 推出去以后车自然沿着树干滑，方向盘怎么打它就怎么绕，不用替它选动作。
 * 返回这一拍压进去的深度（0 表示没碰到）。
 */
static double b_push_out(void)
{
    unsigned int i;
    unsigned int p;
    double deepest = 0.0;
    double nx = 0.0, nz = 0.0;

    b_pen = 0.0;
    if (nobs == 0u)
        return 0.0;

    for (p = 0; p < 3u; p++) {
        double off = (p == 0) ? -B_HALF_L : (p == 2 ? B_HALF_L : 0.0);
        double px = b_cx + off * cos(b_ch);
        double pz = b_cz + off * sin(b_ch);

        for (i = 0; i < nobs; i++) {
            double ox = (double)obs[i].x / 65536.0;
            double oz = (double)obs[i].z / 65536.0;
            double orr = (double)obs[i].r / 65536.0;
            double dx = px - ox;
            double dz = pz - oz;
            double dist = sqrt(dx * dx + dz * dz);
            double pen = (orr + B_HALF_W) - dist;

            if (pen > deepest) {
                deepest = pen;
                if (dist > 1e-6) {
                    nx = dx / dist;
                    nz = dz / dist;
                } else {
                    nx = cos(b_ch);
                    nz = sin(b_ch);
                }
            }
        }
    }

    if (deepest > 0.0) {
        b_cx += nx * (deepest + 0.005);
        b_cz += nz * (deepest + 0.005);
        b_pen = deepest;
    }
    return deepest;
}
static unsigned int b_was_arrived;

static void b_step(void)
{
    double qs, qd;
    double v, w;
    char mood[16];
    unsigned int n;
    unsigned int hit;
    unsigned int hit_rise;
    mem_u32 mid;
    mem_u32 before;

    b_steps++;

    b_pose_now(&qs, &qd, &n, mood, sizeof mood);

    if (n < 2) {
        /* 板子还没被描述成"这台身体"：不发关节，免得把一条注定的靶打下去。
           这不是故障，是内核在等它的机器被说明。 */
        if (!b_warned) {
            fprintf(stderr, "board: 位姿只报 %u 根轴，先不动（内核还没有这台身体的描述）\n", n);
            b_warned = 1;
        }
        return;
    }
    b_warned = 0;

    /*
     * 车身位姿由关节积出来：走了多少米、打了多少舵，折成车头与位置。
     * 走完再解一次穿透：树干是实的，压进去多少就沿法线推回来，车会贴着
     * 树干滑、不会穿过去。之前只判不推，屏幕上就是直接碾过整棵树。
     */
    b_car_update(qs, qd);
    b_push_out();
    /*
     * 顶到林场边界就弹回来，和 driver.c 里那三行一样：位置夹住、速度反
     * 三分之一。不弹，车一出界线就在外面打转，目标也再也挑不出来。
     */
    if (b_cx > WORLD || b_cx < -WORLD || b_cz > WORLD || b_cz < -WORLD) {
        if (b_cx > WORLD)
            b_cx = WORLD;
        if (b_cx < -WORLD)
            b_cx = -WORLD;
        if (b_cz > WORLD)
            b_cz = WORLD;
        if (b_cz < -WORLD)
            b_cz = -WORLD;
        b_v *= -0.3;
        b_ts = qs;
        b_td = qd;
    }
    g.x = b_cx;
    g.z = b_cz;
    g.head = b_ch;
    g.pose.x = (mem_fx)(g.x * 65536.0);
    g.pose.z = (mem_fx)(g.z * 65536.0);
    g.pose.fx = (mem_fx)(cos(b_ch) * 65536.0);
    g.pose.fz = (mem_fx)(sin(b_ch) * 65536.0);

    /*
     * 这一拍什么心情，由这边定，不由板子定：板子那颗核的输入只有时间，
     * 它说什么都不该替这台身体选动作。有人牵着就趋近，眼前有东西要让就
     * 退避，其余照常干活。
     */
    mid = g.roam.lock ? MEM_NPC_SEEK
                      : (g.avoid.turn != 0u ? MEM_NPC_AVOID : MEM_NPC_WORK);
    g.mood = mid;
    snprintf(b_mood_out, sizeof b_mood_out, "%s", mem_npc_mood_name(mid));

    /*
     * 撞没撞，得由这边判：PC 上那一句在 driver.c 的运动积分里，板子这条线
     * 没走那段积分，所以碰撞、计分、换目标全得在这儿接回来。只抓上升沿，
     * 贴着树磨十拍是一件事，不是十次。
     */
    hit = b_hit();
    hit_rise = (hit && !g.touch) ? 1u : 0u;
    if (hit_rise) {
        g.hits++;
        g.hit_ep++;
        b_send("punish");        /* 疼：这一下要进板子那颗核的惩罚口 */
    }
    g.touch = hit;

    before = g.roam.turns;
    skill_drive(&g.pose, 1, obs, nobs, g.roam.tx, g.roam.tz,
                g.roam.lock ? MEM_NPC_SEEK : mid, &g.avoid, &g.out);
    /*
     * 到点和撞都只报"发生的那一拍"，不报电平。报电平的话，车贴着树磨一秒
     * 就是十次换目标，到了点的那一秒也是十次——目标看着就一直在乱跳。
     */
    roam_step(&g.roam, &g.pose, 1, g.roam.lock ? MEM_NPC_SEEK : mid, hit_rise,
              (g.out.arrived && !b_was_arrived) ? 1u : 0u, BOUND);

    /*
     * 光圈只有一个来源：下面这次 pick_goal。roam_step 自己也会写 tx/tz
     * （换心情、到点、走满一段都写一次），那是内核层的默认去处，粒度和
     * 心情抖动一样快——照它画，光圈就是每秒跳一下。所以这里把它的写法
     * 统一盖掉，外面另有一份 b_gx/b_gz 记着真正在追的那个点。
     */
    if (!b_g_have || (g.roam.turns != before && b_steps - b_pick_at >= BOARD_GOAL_DWELL)) {
        double nx, nz;

        if (pick_goal(&g, &nx, &nz)) {
            b_gx = nx;
            b_gz = nz;
            b_g_have = 1;
            b_pick_at = b_steps;
        }
    }
    if (b_g_have) {
        g.roam.tx = (mem_fx)(b_gx * 65536.0);
        g.roam.tz = (mem_fx)(b_gz * 65536.0);
        g.roam.have = 1;
    }

    /* 到点是外面判的：判到了报一声，也让板子那个核吃一口奖励。 */
    if (g.out.arrived && !b_was_arrived) {
        g.rewards++;
        b_send("reward");
    }
    b_was_arrived = g.out.arrived;

    /* 牵着且到了：站住，别再往前顶。 */
    if (g.roam.lock && g.out.arrived) {
        b_ts = qs;
        b_td = qd;
        b_send_joints(qs, qd);
        return;
    }

    /*
     * 油门不能直接当速度：油门和速度之间隔着 ACC/DRAG/ROLL 那一层，
     * 训练时车就是这么加速的，板上直接乘 VMAX 等于换了一台车。
     * 这里照 driver.c 同一个式子把油门折成速度，板上的车才是训练那台。
     */
    b_v = b_speed_cmd((double)g.out.throttle / 65536.0, b_v);
    v = b_v;
    w = (double)g.out.steer / 65536.0;   /* 舵量 [-1,1]，不是角速度 */

    if (g_debug) {
        static double dbg_t;
        double t = (double)GetTickCount64() / 1000.0;

        if (t - dbg_t > 1.0) {
            static unsigned int dbg_n;
            static double dbg_t0;

            if (dbg_t0 == 0.0)
                dbg_t0 = t;
            dbg_n++;
            dbg_t = t;
            fprintf(stderr,
                    "board: n %u t %.1f hz %.2f s %.3f d %.3f tg %.3f x %.2f z %.2f h %.2f "
                    "tx %.2f tz %.2f dd %.2f clr %.2f hit %u rw %u thr %.3f v %.3f w %.3f "
                    "arr %d turn %u mood %s\n",
                    dbg_n, t - dbg_t0, (double)b_steps / (t - dbg_t0), qs, qd, b_ts,
                    b_cx, b_cz, b_ch,
                    (double)g.roam.tx / 65536.0, (double)g.roam.tz / 65536.0,
                    hypot((double)g.roam.tx / 65536.0 - b_cx,
                          (double)g.roam.tz / 65536.0 - b_cz),
                    b_clear(), g.hits, g.rewards,
                    (double)g.out.throttle / 65536.0, v, w,
                    (int)g.out.arrived, g.avoid.turn, mood);
        }
    }

    /*
     * 目标从"上一次发下去的目标"往前推，不从板子报回来的 q 往前推。
     * 报回来的 q 有 20 Hz 采样与串口延迟，是"已经走过的"，拿它当基点，
     * 每一步加满一拍的位移，实际只走到一半——车看着就慢半拍。
     * 位姿仍然只用 q（那是真走到了哪儿），目标用自己这份账。
     */
    if (!b_t_on) {
        b_ts = qs;
        b_td = qd;
        b_t_on = 1;
    }
    intent_to_joints(b_ts, b_td, v, w, &b_ts, &b_td);

    /* 撞上这一拍不收油门：退让是技能层的决定，把目标夹死在脚下，车就再也动不了。 */

    /*
     * 目标不许自己跑掉：板子要是卡一下，目标仍按时间往前推，就会攒出一段
     * "空头里程"，等板子缓过来车会自己往前冲。超出一整拍满速该走的距离
     * （VMAX·DT ≈ 0.30 m）就拉回来。这个宽度必须大于一拍的位移，否则它
     * 本身就成了限速：0.08 m 那一版实测把车按在 0.4 m/s，油门再大也跑不动。
     */
    if (b_ts - qs > 0.35)
        b_ts = qs + 0.35;
    if (qs - b_ts > 0.35)
        b_ts = qs - 0.35;

    b_send_joints(b_ts, b_td);
}

int main(int argc, char **argv)
{
    const char *port = "COM7";
    double period, next_step, next_emit;
    int selftest = 0;
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--selftest") == 0) {
            selftest = 1;      /* 不碰串口：喂两行位姿，看解出来、吐出去对不对 */
            continue;
        }
        if (!strncmp(argv[i], "-", 1))
            continue;
        port = argv[i];
    }

    memset(&g, 0, sizeof g);
    InitializeCriticalSection(&b_cs);
    g_debug = getenv("AEVUM_BOARD_DEBUG") != NULL;
    place_forest();
    roam_init(&g.roam);
    skill_avoid_init(&g.avoid);
    g.roam.have = 0;

    /* 场地只说一次：和 PC 上训练看的是同一片林子——同一段代码撒出来的。
       先报场地再开串口：串口不在，页面至少还有树，看得出是"没核"还是"没场地"。 */
    printf("{\"type\":\"world\",\"half\":%.1f,\"obs\":[", WORLD);
    for (i = 0; i < (int)nobs; i++)
        printf("%s[%.2f,%.2f,%.2f]", i ? "," : "",
               (double)obs[i].x / 65536.0, (double)obs[i].z / 65536.0,
               (double)obs[i].r / 65536.0);
    printf("]}\n");
    fflush(stdout);
    fprintf(stderr, "board: %s 115200，%u 棵树，半场 %.1f m\n", port, nobs, WORLD);

    if (selftest) {
        /* 不给硬件也能验的三件：这包 bind 长什么样、位姿行怎么解、帧怎么吐。 */
        char l1[] = "s31: p 2 0001999a 0001999a 00000000 00000000 seek 0";
        char l2[] = "s31: p 2 0001b333 0001b333 00000000 00000000 seek 0";

        b_send_slew();
        b_send_bind();
        b_line(l1);
        b_emit(now_s());
        b_emit(now_s() + 0.3);
        b_line(l2);
        b_emit(now_s() + 0.6);
        return 0;
    }

    if (!b_open(port))
        return 1;
    b_udp_open();
    CreateThread(NULL, 0, b_reader, NULL, 0, NULL);

    /* 先把它是什么说清楚：内核不认识这台机器，得由这边报一遍。 */
    Sleep(300);
    b_send_slew();
    b_send_bind();
    b_car_reset();      /* bind 把轴拉回 home，位姿与里程账跟着归零 */

    period = 1.0 / BOARD_EMIT_HZ;
    next_emit = now_s();
    next_step = next_emit;

    for (;;) {
        double now = now_s();

        b_udp_drain();
        if (now >= next_step) {
            b_step();
            next_step = now + DT;
        }
        if (now >= next_emit) {
            if (b_seen)
                b_emit(now);
            next_emit = now + period;
        }
        Sleep(2);
    }
    return 0;
}
