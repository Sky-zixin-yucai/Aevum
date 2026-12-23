#include "fixed.h"
#include "path.h"
#include "trig.h"
#include "drivers/uart.h"

#if defined(BOARD_ESP32S31)
/*
 * S31 线：单特权级、无分页、无 PLIC、无 virtio、无 PCIe。
 * 只留能真跑的部分（串口 + 几何动作层 + rdcycle 时基），其余子系统
 * 在启动时逐条声明 not present —— 不许静默少一块，否则接线时看不出
 * 到底是"没编进来"还是"编译错误被忽略"。
 */
#include "time_s31.h"
#include "wdt_s31.h"
#include "timg_s31.h"

/*
 * 动作层按契约直接复用共享实现：motion 只依赖 path/goal/fixed，joint 只依赖
 * geom_types，三个 .c 都不碰 sched/process/tty。所以 S31 不需要裁剪，
 * 也不需要先造调度器就能把控制环的负载跑起来。
 */
#include "joint.h"
#include "motion.h"

#include "gpio_s31.h"

/*
 * 行为核（memoria）。板上没有分片机、没有线程，所以不开 MEM_W_DYNAMIC：
 * 权重体落静态区（.bss），由链接脚本的 512 KB SRAM 装；语言网与思考环
 * 由 memoria_stub.c 答成"没有"。核跑在节拍循环里，每 10 拍一步。
 */
#include "ring.h"
#include "score_mood.h"

#ifndef FORTUNA_BUILD_STAMP
#define FORTUNA_BUILD_STAMP "unknown"
#endif
#else
#include "block_cache.h"
#include "drivers/plic.h"
#include "drivers/virtio_blk.h"
#include "drivers/virtio_net.h"
#include "fortunafs.h"
#include "memoria_task.h"
#include "net/a2dp.h"
#include "net/net.h"
#include "process.h"
#include "ramfs.h"
#include "rt_platform.h"
#include "sched.h"
#include "trap.h"
#include "trig.h"
#include "tty.h"
#include "vm.h"

extern char user_entry[];
extern char __user_start[];
extern char __user_end[];
#endif

#if !defined(BOARD_ESP32S31)

static void mount_block_device(void)
{
    int files;

    if (virtio_blk_init() != 0)
        return;

    block_cache_init();
    uart_puts("virtio-blk: base 0x");
    uart_put_hex(virtio_blk_base());
    uart_puts(" v");
    uart_put_u32(virtio_blk_version());
    uart_puts(" sectors ");
    uart_put_u32((u32)virtio_blk_capacity());
    uart_puts("\n");

    files = fortunafs_mount("disk");
    if (files < 0) {
        uart_puts("fortunafs: no valid image (");
        uart_put_u32((u32)(-files));
        uart_puts(")\n");
        return;
    }

    uart_puts("fortunafs: mounted /disk, files ");
    uart_put_u32((u32)files);
    uart_puts("\n");
}
#endif

/*
 * Boot smoke test for the shared geometry layer.  It is deliberately not a
 * vehicle command path: it proves that LINE/ARC and the 100 Hz path executor
 * are linked into the App kernel and produce the same Q16.16 results as the
 * x86 reference.  The shell/body layer will call these functions later.
 */
static void geometry_selftest(void)
{
    struct path_line_params line = {
        0, 0, FXONE * 3 / 10, 0, FXONE / 10, 0, 1000
    };
    struct path_arc_params arc = {
        0, 0, FXONE, 0, 0, 6554, 0, 0
    };
    struct path_status st;
    int i;

    if (!path_line_start(&line)) {
        uart_puts("geometry: LINE start FAIL\n");
        return;
    }
    for (i = 0; i < 400; i++) {
        path_step();
        path_status_get(&st);
        if (st.state == PATH_STATE_DONE) break;
    }
    uart_puts("geometry: LINE state=");
    uart_put_u32((u32)st.state);
    uart_puts(" len=");
    uart_put_u32((u32)st.length);
    uart_puts(" end=");
    uart_put_u32((u32)st.x);
    uart_puts("/");
    uart_put_u32((u32)st.z);
    uart_puts("\n");

    arc.sweep = fx_rad(DEG90);
    if (!path_arc_start(&arc)) {
        uart_puts("geometry: ARC start FAIL\n");
        return;
    }
    for (i = 0; i < 5000; i++) {
        path_step();
        path_status_get(&st);
        if (st.state == PATH_STATE_DONE) break;
    }
    uart_puts("geometry: ARC state=");
    uart_put_u32((u32)st.state);
    uart_puts(" len=");
    uart_put_u32((u32)st.length);
    uart_puts(" kappa=");
    uart_put_u32((u32)st.kappa);
    uart_puts("\n");
}

#if !defined(BOARD_ESP32S31)

static void bring_up_network(void)
{
    u8 mac[6];
    u32 i;

    if (net_init() != 0) {
        uart_puts("net: no virtio-net device\n");
        return;
    }
    net_mac(mac);
    uart_puts("net: base 0x");
    uart_put_hex(virtio_net_base());
    uart_puts(" v");
    uart_put_u32(virtio_net_version());
    uart_puts(" mac ");
    for (i = 0; i < 6u; i++) {
        uart_put_hex(mac[i]);
        if (i != 5u)
            uart_putc(':');
    }
    uart_puts(" ip 0x");
    uart_put_hex(net_local_ip());
    uart_puts("\n");
}

int main(void)
{
    struct process *shell;

    uart_puts("Fortuna S-mode boot\n");
    uart_puts("vm: ");
    uart_put_u32(VM_HEAP_SIZE >> 20);
    uart_puts(" MiB promised per shard, storage ");
    uart_put_u32(vm_frame_total());
    uart_puts(" x 4 KiB\n");
    geometry_selftest();

    process_system_init();
    sched_init();
    vm_init();
    trap_init();
    plic_init();
    tty_init();
    ramfs_init();
    mount_block_device();
    uart_puts("a2dp: clip ");
    if (a2dp_clip_packets() == 0u)
        uart_puts("absent\n");
    else {
        uart_put_u32(a2dp_clip_packets());
        uart_puts(" packets\n");
    }
    uart_enable_rx_irq();
    bring_up_network();

    shell = process_alloc();
    if (shell != 0)
        (void)tty_claim_controlling(shell->desc.sid, shell->desc.pgid);
    if (shell == 0 || process_set_state(shell, PROCESS_READY) != 0 ||
        vm_space_create_image(&shell->vm, shell->desc.slot,
                              (const void *)__user_start,
                              (u32)(__user_end - __user_start)) != 0 ||
        thread_create_user((u32)user_entry, VM_USER_TOP, 7, shell) == 0) {
        uart_puts("Fortuna: user shell create failed\n");
    }

    vm_enable();
    uart_puts("shell ready\n");
#ifndef FORTUNA_RENODE
    rt_control_start();
#endif
    memoria_task_start();
    timer_start();

    thread_exit();
}

#else /* BOARD_ESP32S31 */

/*
 * S31 启动路径。
 *
 * 这块芯片没有 S/U 模式，所以进程、分页、tty 作业控制这一整片不存在；
 * 也没有 PLIC/PCIe，virtio 与 xHCI 那一套无从谈起。这里的做法是：
 * 能跑的照跑（几何动作层 + 100 Hz 周期），不能跑的一条条点名。
 *
 * 不接任何在线模型：内核镜像里没有云端客户端，智能控制留在网关侧。
 */

static void s31_absent(const char *name)
{
    uart_puts("s31: ");
    uart_puts(name);
    uart_puts(" not present\n");
}

static void s31_report_absent(void)
{
    s31_absent("plic");
    s31_absent("virtio-blk/fortunafs");
    s31_absent("virtio-net");
    s31_absent("pci/xhci/usb-bt");
    s31_absent("a2dp");
    s31_absent("vm/user shell");
    s31_absent("tty job control");
}

/*
 * joint 层留了一个弱钩子 joint_hw_write，这里给 S31 提供强实现。
 *
 * 关键取舍：钩子只写影子变量，不直接推 WS2812。因为钩子是在控制拍里被
 * 调用的，而推一帧 WS2812 要 30 us（2400 周期）并且必须关中断，
 * 放在拍内会把节拍质量直接毁掉（现在的整拍才 1287 周期）。
 * 所以拍内只记账，真正的输出放在节拍之外的空闲时间做。
 */
static volatile geom_i32 s31_joint_shadow[2];
static volatile u32 s31_joint_dirty;

/* 执行器侧记账：推了多少帧、最后一帧的 grb 与耗时，供心跳回显 */
static u32 s31_led_frames;
static u32 s31_led_grb;
static u32 s31_led_cyc;

void joint_hw_write(unsigned int id, geom_i32 q)
{
    if (id < 2u) {
        s31_joint_shadow[id] = q;
        s31_joint_dirty = 1u;
    }
}

/* q 是 Q16.16，量程 [-0x400000, 0x400000]，线性压到 0..255 给灯用 */
static u32 s31_q_to_level(geom_i32 q)
{
    geom_i32 span = 0x400000;
    u32 t;

    if (q < -span)
        q = -span;
    if (q > span)
        q = span;

    t = (u32)(q + span); /* 0 .. 0x800000 */
    return (t * 255u) / 0x800000u;
}

/* 一帧：绿=关节 0，红=关节 1。GRB 顺序是灯珠自己规定的 */
static u32 s31_show_joints(void)
{
    u32 grb;

    grb = (s31_q_to_level(s31_joint_shadow[0]) << 16) |
          (s31_q_to_level(s31_joint_shadow[1]) << 8);
    s31_ws2812_send(S31_WS2812_PIN, &grb, 1u);
    s31_joint_dirty = 0u;
    return grb;
}

/*
 * 100 Hz 控制节拍，由 TIMG0 T0 的 10 ms 周期中断驱动。
 *
 * 断点历史（都是实测）：
 * - 早先用 rdcycle 轮询排点，能跑但只是"自己给自己数拍"，不接硬时基；
 * - 中断打通后发现 TIMG_T0_ALARM_EN 是自清零位，触发一次硬件就清掉，
 *   表现为 irq 永远停在 1，所以中断里必须每次重新挂；
 * - 这颗核的 mie 不可写（写 1<<n 回读仍是 0），使能位在 CLIC 的内存映射里，
 *   且外部源要用 16 起步的 CPU 中断号（0..15 是核内部号段）。
 *
 * 现在中断体只做三件事：清中断、重挂 alarm、计数自增。控制环的每拍工作
 * 放在主循环里"等计数变化"，这样中断里不出 UART、时长可控，也方便以后
 * 把动作层搬进去。dt 打的是相邻两拍之间真实经过的周期数，直接反映抖动。
 */
#define S31_HEARTBEAT_TICKS 100u
/* 位姿行 20 Hz：每 5 拍一行。一行约 34 字符 = 3 ms，占 50 ms 的 6% */
#define S31_POSE_TICKS 5u
#define S31_CYC_PER_US (S31_CPU_HZ / 1000000u)

/*
 * 两台关节的声明式表（与 QEMU 线同一套结构体）：0 号是直线轴、1 号是转动轴。
 * forward/turn 是"每米/每弧度对应多少关节增量"的标定值，这里都取 1.0，
 * 只为了把 joint 层的换算路径真实跑起来，不代表任何实机标定。
 */
static const struct joint_desc s31_joint_table[2] = {
    {0u, JOINT_AXIS_LINEAR, 0u, 0u, 0, -0x400000, 0x400000, FXONE, 0},
    {1u, JOINT_AXIS_ROTARY, 0u, 0u, 0, -0x400000, 0x400000, 0, FXONE},
};

/*
 * 提交一个单参数目标。id 必须递增（motion 用它做 latest-wins 判重），
 * 这里由调用方自己数。
 */
static void s31_submit_goal(u32 id, unsigned char kind, unsigned char ptype,
                            geom_i32 value)
{
    struct goal g;
    unsigned int i;

    g.id = id;
    g.ttl_ms = 0;
    g.kind = kind;
    g.flags = GOAL_FLAG_NONE;
    g.count = 1u;
    for (i = 0; i < GOAL_MAX_PARAMS; i++) {
        g.params[i].type = 0u;
        g.params[i].len = 0u;
        g.params[i].value = 0;
    }
    g.params[0].type = ptype;
    g.params[0].len = 4u;
    g.params[0].value = value;

    (void)motion_submit(&g);

    /*
     * 动作层 → 关节层的桥。
     *
     * 这条桥原来只存在于 QEMU 线的网络意图路径里（joint_move/joint_turn 由
     * 控制协议侧调用），S31 没有网络，就没人调——实测关节值 q 全程是 0，
     * joint_hw_write 只在开机 home 那一次被调到（帧计数 f1 卡住不动）。
     * 一个目标发一次就够了：joint_move 只是把位移折算进 target，
     * 真正的连续运动由 joint_tick 每拍按 JOINT_SLEW 推 q 产生。
     */
    if (kind == GOAL_KIND_MOVE)
        (void)joint_move(value);
    else
        (void)joint_turn(value);
}

/*
 * 控制环负载：每拍走一遍动作层。
 *
 * 交替下发 "走 2 m" 和 "转 90 度"，一个目标做完立刻发下一个，让控制环
 * 一直处在真实几何推进当中——不是空转，也不是一次性的自测。
 * 每拍记录动作层自己花掉的周期数，和节拍抖动一起打出来：
 * 前者回答"算一次要多久"，后者回答"算的时候会不会把节拍挤歪"。
 */
/*
 * 行为核在板上的一拍。
 *
 * 与 QEMU 那条线同一个核、同一份公式，只换了喂法：那边是 fair 类线程喂
 * 线程表负载与链路状态；这里没有线程表、没有网，喂的是这台机器真正有的
 * 三个量——时间锯齿（0）、这一拍晚了多少（1）、偏置（11）。宁可真喂三个
 * 也不拿占位值凑满十八个：占位值会让核"记得"一个不存在的世界。
 */
#define MEM_S31_TICKS 10u    /* 时基 100 Hz，10 拍 = 10 Hz：与训练口径一致 */
#define MEM_S31_MINUTE 6000u /* 一分钟锯齿，跟 QEMU 那条线同一个周期 */
#define MEM_S31_NOMINAL 800000u /* 名义一拍 800000 周期 = 10 ms */

static struct mem_input s31_mem_in;
static struct mem_report s31_mem_rep;
static u32 s31_mem_steps;
static u32 s31_mem_cyc;         /* 最近一步的周期 */
static u32 s31_mem_cyc_min = 0xffffffffu;
static u32 s31_mem_cyc_max;

/* 行为层状态：先声明，串口行（下面）和交接格都要用 */
static u32 s31_mood_mood = 0xffu; /* 本拍心情（0xff = 还没选过） */
static u32 s31_mood_turns;
volatile u32 s31_goal_taken;      /* 中断真正执行了几个行为目标 */
static u32 s31_reward_pending;    /* 串口收到的 reward，下一拍结账 */
/*
 * 外部意图的闩：1 = 现在由外部攥着，行为层不许递目标。
 *
 * 第一版是"来了新目标就抢一次，之后交回行为层"，于是外部这条命令做完的那
 * 一刹，后台立刻按自己的心情挑下一个目标。人想把"先转向、再前进"两步连起来
 * 做，中间那一拍就会被后台插进去，两边的参照系都变了。现在只要外部没喊
 * free 就一直攥着；到位后不重复提交（动作层本来就停在目标上），不花算力。
 */
static u32 s31_isr_ext_hold;

/*
 * 任务点：行为层的靶子。
 *
 * 板上没有 atan2，也不需要——这台机器的两个关节本身就是极坐标（0 号轴是
 * 半径、1 号轴是方位），所以外面把世界点换成 (r, θ) 再发进来，板子只管
 * 两个减法和一个折角。有了它，行为层才第一次有"要去的地方"：距离和方位
 * 进 drives（ch2/3/4），心情决定使多大劲，靶子决定往哪边。
 *
 *   task <毫米> <毫度>   设靶（r, θ）
 *   free                撤靶，交回给行为层自己逛
 *   punish              罚上一拍的选择（负侧 credit）
 */
static geom_i32 s31_task_r;        /* Q16.16 米 */
static geom_i32 s31_task_th;       /* Q16.16 弧度 */
static u32 s31_task_on;
static u32 s31_task_arrived;       /* 到点只记一次账 */
static u32 s31_task_hits;          /* 板子自己记了几次到点 */
static u32 s31_punish_pending;
static u32 s31_punish_count;

/* 最近的树（桥按场地算好发下来）：r 为 0 表示视野里没有。
   可不是装饰——它进 drives（ch5 多近、ch6 正不正对），也进瞄准那一支。 */
static geom_i32 s31_obs_r;
static geom_i32 s31_obs_th;
static u32 s31_avoid_on;

/*
 * 钉住关节：`joint <毫米> <毫度>` 直接把两个关节的绝对目标写下去，
 * 不经过行为层、也不经过 motion。人想亲手摆这个身体时走这条——
 * 目标在前面、身体被固定成某个姿态，看它还准不准，就是这条路。
 */
static u32 s31_pin_on;
static geom_i32 s31_pin_target[2];

/* π 与 2π 的 Q16.16 值；角度差必须折回 ±π 再比，否则 359° 会被当成 -1° 的反面 */
#define S31_PI 205887
#define S31_TAU 411775

static geom_i32 s31_wrap_pi(geom_i32 a)
{
    while (a > S31_PI)
        a -= S31_TAU;
    while (a < -S31_PI)
        a += S31_TAU;
    return a;
}

static void s31_put_int(geom_i32 v)
{
    if (v < 0) {
        uart_puts("-");
        uart_put_u32((u32)(-v));
    } else {
        uart_put_u32((u32)v);
    }
}


static mem_fx s31_mem_pct(mem_fx v)
{
    /* 只做 32 位乘：v 顶到 4.0 时 262144*100 也才 2.6e7，不会溢出，
     * 也不会让链接器去找 __divdi3/__multi3（板上没有那份库）。 */
    return (mem_fx)((v * 100) >> MEM_FX_BITS);
}

static void s31_mem_fill(struct mem_input *in, u32 tick, u32 dt)
{
    long d;
    unsigned int i;

    for (i = 0; i < MEM_IN_EXT; i++)
        in->ch[i] = 0;

    /* 0 uptime：一分钟锯齿，给核一个走得动的时间感（与主线同一口径）。
     * 用 u32 算：6000 * 65536 = 393,216,000 装得下，不引 64 位除法。 */
    in->ch[0] = (mem_fx)(((u32)(tick % MEM_S31_MINUTE) * 65536u) / MEM_S31_MINUTE);

    /* 1 tick jitter：这一拍晚了多少，±10% 顶到 ±1。
     * 先夹到 ±80000 再把 80000 拆成 80*1000，全程 32 位。 */
    d = (long)dt - (long)MEM_S31_NOMINAL;
    if (d > 80000L)
        d = 80000L;
    if (d < -80000L)
        d = -80000L;
    in->ch[1] = (mem_fx)((d / 80L) * 65536L / 1000L);

    /* 11 bias：恒 1，核的默认驱动 */
    in->ch[11] = MEM_FX_ONE;

    /*
     * 2/3/4 是靶子，不是装饰：2 是还差多远（±2 m 折成 ±1），3/4 是目标方位的
     * 余弦/正弦。没有任务时这三路留 0——和以前一样不制造假世界，但一旦有靶，
     * 核的输入里就第一次出现了"世界"，心情才可能学成"该往哪边使劲"。
     */
    if (s31_task_on != 0u) {
        geom_i32 dr = s31_task_r - s31_joint_shadow[0];
        geom_i32 dth = s31_wrap_pi(s31_task_th - s31_joint_shadow[1]);

        if (dr > 2 * FXONE)
            dr = 2 * FXONE;
        if (dr < -2 * FXONE)
            dr = -2 * FXONE;
        in->ch[2] = (mem_fx)(dr / 2);
        in->ch[3] = (mem_fx)fx_cos(dth);
        in->ch[4] = (mem_fx)fx_sin(dth);
    }

    /*
     * 5/6 是树：5 是"多近"（1 m 以外为 0，贴脸为 1），6 是"正不正对"
     * （cos 方位差）。架子上的林地不再是画给人看的布景——离得近、又正对着，
     * 核的输入里就多一路压迫，它躲的时候是真看见了东西。
     */
    if (s31_obs_r > 0) {
        geom_i32 near = FXONE - s31_obs_r;

        if (near < 0)
            near = 0;
        if (near > FXONE)
            near = FXONE;
        in->ch[5] = (mem_fx)near;
        in->ch[6] = (mem_fx)fx_cos(s31_obs_th);
    }
}

static void s31_mem_tick(u32 tick, u32 dt)
{
    u32 c0;

    s31_mem_fill(&s31_mem_in, tick, dt);

    /*
     * 串口给的 reward 落成偏置脉冲：1.5 而不是 1.0。和主机侧 driver 同一个
     * 口径——核看见的是"刚才那一下是好"，Hebbian 才有方向可偏；恒 1 是一条
     * 常量线，学不出东西。
     */
    if (s31_reward_pending != 0u)
        s31_mem_in.ch[11] = MEM_FX_ONE + 32768;
    /* 罚是同一根线上的负向脉冲：0.5 让 over = -0.5，credit 走负侧 */
    else if (s31_punish_pending != 0u)
        s31_mem_in.ch[11] = MEM_FX_ONE - 32768;

    c0 = s31_cycles32();
    mem_step(&s31_mem_in, &s31_mem_rep);
    s31_mem_cyc = s31_cycles32() - c0;

    /*
     * 每拍都结账，且先结账再选心情——与 driver 同一顺序、同一口径。
     * 这里必须每拍调一次，不能只在收到 reward 时调：mem_npc_credit 内部的
     * 节流计数（MEM_NPC_EVENT_GAP=20 拍）是在"被调用的那一次"里递减的，
     * 只在有奖励时调，等于把节流窗口拉长到 20 个奖励，实测 4 次 reward
     * 只落账 1 次（c 恒 1）。平时 ch[11]=1.0，over=0，函数自己会早退。
     */
    mem_npc_credit(s31_mem_in.ch[11]);
    s31_reward_pending = 0u;
    s31_punish_pending = 0u;

    if (s31_mem_cyc < s31_mem_cyc_min)
        s31_mem_cyc_min = s31_mem_cyc;
    if (s31_mem_cyc > s31_mem_cyc_max)
        s31_mem_cyc_max = s31_mem_cyc;
    s31_mem_steps++;
}

static void s31_mem_report(void)
{
    uart_puts("s31: mem st ");
    uart_put_u32(s31_mem_steps);
    uart_puts(" cyc ");
    uart_put_u32(s31_mem_cyc_min);
    uart_puts("..");
    uart_put_u32(s31_mem_cyc_max);
    uart_puts(" u ");
    uart_put_u32(mem_units());
    uart_puts(" q ");
    uart_put_u32(s31_mem_pct(s31_mem_rep.q_mean));
    /* 密度换成心情：这一行现在要回答"它到底在干什么"，而不只是"算得多热"。 */
    uart_puts(" m ");
    uart_puts(mem_npc_mood_name(s31_mood_mood));
    uart_puts(" t ");
    uart_put_u32(s31_mood_turns);
    /* c 是行为层的奖励结算次数：串口 reward 有没有真落到权重上，看它 */
    uart_puts(" c ");
    uart_put_u32(mem_npc_credit_steps());
    uart_puts(" g ");
    uart_put_u32(s31_goal_taken);
    uart_puts(" ar ");
    uart_put_u32(s31_mem_pct(s31_mem_rep.drives[0]));
    uart_puts(" ca ");
    uart_put_u32(s31_mem_pct(s31_mem_rep.drives[4]));
    /* 靶子在不在、到了几次、罚了几次：这三个数回答"它有没有事干、干成没有" */
    uart_puts(" tk ");
    uart_put_u32(s31_task_on);
    uart_puts(" arr ");
    uart_put_u32(s31_task_hits);
    uart_puts(" pun ");
    uart_put_u32(s31_punish_count);
    /* 钉住没有：人把身体固定成某个姿态时，这个数是 1 */
    uart_puts(" pin ");
    uart_put_u32(s31_pin_on);
    uart_puts("\n");

    s31_mem_cyc_min = 0xffffffffu;
    s31_mem_cyc_max = 0;
}

/*
 * 位姿行：给外面那层"桥"看的，20 Hz。
 *
 * 板上没有世界坐标，也没有里程计，只有两个关节：0 是直线轴（Q16.16 米），
 * 1 是转动轴（Q16.16 弧度）。这两个量在极坐标里正好是"半径 + 方位"，外面拿
 * r·cosθ / r·sinθ 就落成平面上的一个点——世界那侧由文件提供，板子只管自己
 * 的关节，不去假装知道树在哪。
 *
 * 行里带两组：q 是现在在哪，t 是关节层正要去哪（joint_status 里的 target）。
 * 有 t 页面才画得出"它想去哪"——行为层自己挑的目标也在里面，不用另开一条口子。
 *
 * 20 Hz 是按行为核的节拍定的：核一步 40 ms，位姿再快也只是同一拍的复读。
 * 最后一位是闩：1 表示现在由外部攥着，0 表示行为层自己在选目标。
 */
static void s31_pose_line(void)
{
    struct joint_status js;

    joint_status_get(&js);
    uart_puts("s31: p ");
    uart_put_hex((u32)js.q[0]);
    uart_puts(" ");
    uart_put_hex((u32)js.q[1]);
    uart_puts(" ");
    uart_put_hex((u32)js.target[0]);
    uart_puts(" ");
    uart_put_hex((u32)js.target[1]);
    uart_puts(" ");
    uart_puts(mem_npc_mood_name(s31_mood_mood));
    uart_puts(" ");
    uart_put_u32(s31_isr_ext_hold);
    uart_puts("\n");
}

/*
 * ---------------- 串口：外部意图进来 ----------------
 *
 * 背景：板上原来只能自己说了算（行为层出目标），外面一个字都进不来 ——
 * UART 只有发送。现在补接收，但分工要守规矩：
 *
 *   中断里只搬字节，不解析、不打印。原因很实际：行为核一步占住后台 40 ms，
 *   40 ms 在 115200 下是 460 个字符，FIFO 只有 128 字节，等主循环去取就晚了。
 *   中断每 10 ms 取一次，一次最多 128 字节（128 字节/10 ms = 11520 字符/秒，
 *   正好压住线路速率 115200/10，FIFO 追得上），存进 256 字节环。
 *
 *   解析在主循环：那里可以打印、可以慢，说错的行整行丢掉，不算命令。
 *
 * 一行一条，'\n' 结束，全整数（板上没有 FPU，口径也该是整数口径）：
 *   move <毫米>    走多远，负数是反向
 *   turn <毫度>    转多少，负数是反向
 *   reward         给上一拍的选择记一分（行为层权重 + 核的偏置脉冲）
 *   free           清掉外部目标，交还给行为层自己选
 *   status         打一行串口寄存器，确认接收路径还是活的
 */
#define S31_RX_RING 256u
#define S31_RX_RING_MASK (S31_RX_RING - 1u)
/*
 * 一次进中断最多搬多少字节。115200 8N1 的线路速率是 11520 字节/秒，
 * 10 ms 一拍最多到 115 个，所以上限必须 ≥ 115，否则突发就把硬件 FIFO
 * （128 字节）撑爆——第一版取 32，等于只接得住 3.2 kB/s，实测 200 字节
 * 突发就丢成碎片。128 个字节在中断里约 2.5k 周期（30 µs），只有正在收
 * 数据时才有这笔开销。
 */
#define S31_RX_DRAIN_MAX 128u

static volatile unsigned char s31_rx_ring[S31_RX_RING];
static volatile u32 s31_rx_head; /* 中断写 */
static volatile u32 s31_rx_tail; /* 后台写 */
volatile u32 s31_rx_drops;
volatile u32 s31_rx_lines;   /* 完整行数 */
volatile u32 s31_rx_cmds;    /* 认得并执行的命令数 */
volatile u32 s31_rewards;    /* reward 次数 */

/* 外部目标：与行为层用同一套交接方式，中断优先取外部 */
static volatile u32 s31_ext_seq;
static volatile unsigned char s31_ext_kind;
static volatile geom_i32 s31_ext_value;
static u32 s31_isr_ext_seq;

static char s31_rx_line[32];
static u32 s31_rx_len;
static u32 s31_rx_discard; /* 超长行：从溢出到换行整段丢掉，别把尾巴当命令 */

/* 中断侧：把 FIFO 里的字节搬进环，最多 32 个，不解析不打印 */
void s31_irq_rx(void)
{
    u32 n = 0;
    int c;

    while (n < S31_RX_DRAIN_MAX) {
        u32 next;

        c = uart_getc();
        if (c < 0)
            break;
        next = (s31_rx_head + 1u) & S31_RX_RING_MASK;
        if (next == s31_rx_tail) {
            /* 环满：丢新字节并记账。丢一条命令好过在中断里等 */
            s31_rx_drops++;
            break;
        }
        s31_rx_ring[s31_rx_head] = (unsigned char)c;
        s31_rx_head = next;
        n++;
    }
}

static int s31_rx_pop(void)
{
    int c;

    if (s31_rx_tail == s31_rx_head)
        return -1;
    c = (int)s31_rx_ring[s31_rx_tail];
    s31_rx_tail = (s31_rx_tail + 1u) & S31_RX_RING_MASK;
    return c;
}

static int s31_starts(const char *s, const char *p)
{
    while (*p != '\0') {
        if (*s != *p)
            return 0;
        s++;
        p++;
    }
    return 1;
}

/* 十六进制 32 位（位姿行就是这么打的）：关掉文本接口时，外面按同一口径写字 */
static geom_u32 s31_parse_hex32(const char **ps)
{
    const char *s = *ps;
    geom_u32 v = 0;

    for (;;) {
        u32 d;

        if (*s >= '0' && *s <= '9')
            d = (u32)(*s - '0');
        else if (*s >= 'a' && *s <= 'f')
            d = (u32)(*s - 'a' + 10);
        else if (*s >= 'A' && *s <= 'F')
            d = (u32)(*s - 'A' + 10);
        else
            break;
        v = (v << 4) | d;
        s++;
    }
    *ps = s;
    return v;
}

static int s31_parse_i32(const char **ps, geom_i32 *out)
{
    const char *s = *ps;
    long v = 0;
    int neg = 0;
    int any = 0;

    while (*s == ' ')
        s++;
    if (*s == '-') {
        neg = 1;
        s++;
    }
    while (*s >= '0' && *s <= '9') {
        if (v < 100000000L)
            v = v * 10L + (long)(*s - '0');
        s++;
        any = 1;
    }
    if (!any)
        return 0;
    *out = (geom_i32)(neg ? -v : v);
    *ps = s;
    return 1;
}

/* 毫米 → Q16.16 米；先夹到 ±20 m，32 位乘法才不会溢出 */
static geom_i32 s31_mm_to_fx(geom_i32 mm)
{
    if (mm > 20000)
        mm = 20000;
    if (mm < -20000)
        mm = -20000;
    return (geom_i32)(((long)mm * 65536L) / 1000L);
}

/* 毫度 → Q16.16 弧度：1 毫度 ≈ 1.1438e-3 rad，取 1144/1000（误差 0.02%） */
static geom_i32 s31_mdeg_to_fx(geom_i32 md)
{
    return (geom_i32)(((long)md * 1144L) / 1000L);
}

static void s31_rx_run(const char *line)
{
    const char *s = line;
    geom_i32 v;

    if (s31_starts(s, "move")) {
        s += 4;
        if (!s31_parse_i32(&s, &v))
            return;
        s31_ext_kind = GOAL_KIND_MOVE;
        s31_ext_value = s31_mm_to_fx(v);
        s31_ext_seq++;
        s31_rx_cmds++;
    } else if (s31_starts(s, "turn")) {
        s += 4;
        if (!s31_parse_i32(&s, &v))
            return;
        s31_ext_kind = GOAL_KIND_TURN;
        s31_ext_value = s31_mdeg_to_fx(v);
        s31_ext_seq++;
        s31_rx_cmds++;
    } else if (s31_starts(s, "reward")) {
        s31_reward_pending = 1u;
        s31_rewards++;
        s31_rx_cmds++;
    } else if (s31_starts(s, "punish")) {
        s31_punish_pending = 1u;
        s31_punish_count++;
        s31_rx_cmds++;
    } else if (s31_starts(s, "task")) {
        geom_i32 r;
        geom_i32 th;

        s += 4;
        if (!s31_parse_i32(&s, &r))
            return;
        if (!s31_parse_i32(&s, &th))
            return;
        /* 量程之外的点不是命令错误，是它去不了：夹到限位内，别再骗它 */
        if (r > 3900)
            r = 3900;
        if (r < -3900)
            r = -3900;
        s31_task_r = s31_mm_to_fx(r);
        s31_task_th = s31_mdeg_to_fx(th);
        s31_task_on = 1u;
        s31_task_arrived = 0u;
        s31_rx_cmds++;
    } else if (s31_starts(s, "obs")) {
        geom_i32 r;
        geom_i32 th;

        s += 3;
        if (!s31_parse_i32(&s, &r))
            return;
        if (!s31_parse_i32(&s, &th))
            return;
        /* 板子上没有雷达：树是桥按场地算出来"喂"进来的。0 表示视野里没有树，
           负值当没有——它不该因为一条坏线去躲一片不存在的林子。 */
        if (r <= 0) {
            s31_obs_r = 0;
            s31_obs_th = 0;
        } else {
            if (r > 6000)
                r = 6000;
            s31_obs_r = s31_mm_to_fx(r);
            s31_obs_th = s31_wrap_pi(s31_mdeg_to_fx(th));
        }
        s31_rx_cmds++;
    } else if (s31_starts(s, "joint")) {
        /*
         * 对外最小编程接口。内核不认识这台机器的形状——半径、方位、正反手、
         * 哪个轴接哪个电机，全是外面算的；内核只收一组关节的绝对目标
         * （Q16.16 十六进制，和位姿行同一口径），按绑定表钳位后写下去，
         * 并且记住"外部现在攥着关节"。所以这里没有极坐标、没有量程常数，
         * 换一台机器也不用改这行代码。
         */
        const char *p = s + 5;
        geom_i32 t[2];
        unsigned int k = 0;

        while (k < 2u) {
            while (*p == ' ')
                p++;
            if (*p == '\0')
                break;
            t[k] = (geom_i32)s31_parse_hex32(&p);
            k++;
        }
        if (k != 2u)
            return;
        s31_pin_target[0] = t[0];
        s31_pin_target[1] = t[1];
        s31_pin_on = 1u;
        /* 攥着方向盘：行为层的目标不再下发，靶子也撤掉，
           否则它一边被钉着一边还在往靶子那儿使劲。 */
        s31_isr_ext_hold = 1u;
        s31_task_on = 0u;
        s31_task_arrived = 0u;
        s31_rx_cmds++;
    } else if (s31_starts(s, "free")) {
        /* 把外部序号抬到中断已取的位置，并且松手，行为层立刻接回去 */
        s31_isr_ext_seq = s31_ext_seq;
        s31_isr_ext_hold = 0u;
        s31_pin_on = 0u;
        s31_task_on = 0u;
        s31_task_arrived = 0u;
        s31_rx_cmds++;
    } else if (s31_starts(s, "status")) {
        uart_puts("s31: uart st ");
        uart_put_hex(uart_rx_status());
        uart_puts(" cfg0 ");
        uart_put_hex(uart_reg_read(0x20u));
        uart_puts(" cfg1 ");
        uart_put_hex(uart_reg_read(0x24u));
        uart_puts(" mem ");
        uart_put_hex(uart_reg_read(0x38u));
        uart_puts(" rxst ");
        uart_put_hex(uart_reg_read(0x40u));
        uart_puts(" ln ");
        uart_put_u32(s31_rx_lines);
        uart_puts(" cmd ");
        uart_put_u32(s31_rx_cmds);
        uart_puts(" drop ");
        uart_put_u32(s31_rx_drops);
        uart_puts(" hold ");
        uart_put_u32(s31_isr_ext_hold);
        uart_puts(" \n");
        s31_rx_cmds++;
    }
}

/* 后台：拼行 + 解析。认得也好不认得也好都回显一行，串口是唯一现场。 */
static void s31_rx_poll(void)
{
    int c;

    while ((c = s31_rx_pop()) >= 0) {
        if (c == '\r')
            continue;
        if (c == '\n') {
            if (s31_rx_discard != 0u) {
                /* 这一行的前半截已经因为超长丢掉了，尾巴也不许当命令 */
                s31_rx_discard = 0u;
                s31_rx_len = 0;
            } else if (s31_rx_len != 0u) {
                s31_rx_line[s31_rx_len] = '\0';
                s31_rx_lines++;
                s31_rx_run(s31_rx_line);
                uart_puts("s31: rx ");
                uart_puts(s31_rx_line);
                uart_puts("\n");
                s31_rx_len = 0;
            }
        } else if (s31_rx_len + 1u < sizeof(s31_rx_line)) {
            s31_rx_line[s31_rx_len++] = (char)c;
        } else {
            s31_rx_discard = 1u;
            s31_rx_len = 0;
        }
    }
}

/*
 * ---------------- 行为 → 目标 的交接 ----------------
 *
 * 板上原来目标来自中断里写死的 +2 m / +90° / -2 m / -90° 轮转：那只是把
 * motion/joint 这条换算路径跑通的自测，不是行为。现在改由行为层出目标。
 *
 * 分工不能混：中断是唯一的目标提交者（主循环写 goal 会被中断读到半截结构），
 * 行为核一步 40 ms 又只能留在后台。所以中间放一个单写单读的交接格：
 * 后台把"我想做什么"连序号一起写上，中断在目标做完的那一刻取走并清序号。
 * 读的时候若序号变了（后台正在改），这一份作废，下一拍再取——宁可晚 10 ms，
 * 也不要让中断看见半截值。
 */
static volatile u32 s31_bg_seq;             /* 后台每选出一个目标就 +1 */
static volatile unsigned char s31_bg_kind;
static volatile geom_i32 s31_bg_value;
static u32 s31_isr_seq;                     /* 中断侧已取到的序号 */

/*
 * 心情 → 目标。没有世界坐标、没有里程计，所以这里只在关节空间里出题：
 * 直线轴在 ±2 m 之内来回，转动轴在 ±90° 之内来回，撞到边界就换向。
 * 幅度按核给的 gain（0.85..1.15）缩放，这样"注意力"在硬件上是看得见的。
 *
 * 六个心情对应六种动作，方向不是硬编码的极性，而是"此刻身体在哪"算出来的：
 *   seek  往前探 0.6 m      work  稳着走 0.3 m     scan  左右看 ±45°
 *   idle  小幅转 ±15°       avoid 反向退 ±60°      rest  不出目标，站着
 */
static void s31_mood_pick(void)
{
    const struct mem_npc *npc;
    geom_i32 base;
    geom_i32 lim;
    geom_i32 value;
    geom_i32 dr = 0;
    geom_i32 dth = 0;
    unsigned char kind;

    npc = mem_npc_step(s31_mem_rep.drives);
    s31_mood_mood = npc->mood;
    s31_mood_turns = npc->turns;

    /*
     * 到点判定放在板上：靶子本来就在这儿，几何也在，没必要再绕一圈回 PC 问
     * "到了没有"。到点由板子自己记一分（reward 脉冲走同一条 credit），
     * 于是一个人不必一直盯着屏幕点——他只要负责"说去哪"。
     */
    if (s31_task_on != 0u) {
        dr = s31_task_r - s31_joint_shadow[0];
        dth = s31_wrap_pi(s31_task_th - s31_joint_shadow[1]);
        /* 到点口径：0.25 m、10°。原来的 3 cm/1.7° 是"数学上到了"，可它是按
           0.15~0.6 m 一步走的机器，实测会停在差 32 mm 的地方不动——程序认为
           没到、人看着就在点上。圈画多大就算多大，别让两个数各说各的。 */
        if (s31_task_arrived == 0u && dr < 16384 && dr > -16384 &&
            dth < 11438 && dth > -11438) {
            s31_task_arrived = 1u;
            s31_task_hits++;
            s31_reward_pending = 1u;
            /* 这行是证据行，负数必须带号：早先按无符号打，-29 mm 打成了
               4294967267，看着像天文数字 */
            uart_puts("s31: arrived r ");
            s31_put_int((geom_i32)((dr * 1000) >> 16));
            uart_puts("mm th ");
            s31_put_int((geom_i32)((dth * 57296) >> 16));
            uart_puts("mdeg arr ");
            uart_put_u32(s31_task_hits);
            uart_puts("\n");
            return;    /* 到了就站住，别再自己走开 */
        }
        if (s31_task_arrived != 0u)
            return;    /* 靶子还在、已经到位：站着等新命令 */
    }

    switch (npc->mood) {
    case MEM_NPC_REST:
        /* 力竭时没人叫它就真休息；有人指了地方还是得去，只是慢。
           原来这里直接 return，实测表现是"点了目的地它一动不动"——
           在页面上那就是没接上，不叫休息。 */
        if (s31_task_on == 0u)
            return;
        kind = GOAL_KIND_MOVE;
        base = 9830; /* 0.15 m：一半的步子 */
        break;
    case MEM_NPC_SEEK:
        kind = GOAL_KIND_MOVE;
        base = 39322; /* 0.6 m */
        break;
    case MEM_NPC_WORK:
        kind = GOAL_KIND_MOVE;
        base = 19661; /* 0.3 m */
        break;
    case MEM_NPC_SCAN:
        kind = GOAL_KIND_TURN;
        base = 51471; /* pi/4 */
        break;
    case MEM_NPC_AVOID:
        kind = GOAL_KIND_TURN;
        base = 68555; /* pi/3，取反向 */
        break;
    case MEM_NPC_IDLE:
        kind = GOAL_KIND_TURN;
        base = 10294; /* pi/12 */
        break;
    default:
        return;
    }

    if (s31_task_on != 0u) {
        /*
         * 有靶子：方向由靶子说了算，心情只决定这一步迈多大、敢不敢迈。
         * 方位差先修，修到 ±20° 之内再往前——两个轴一起发会互相顶掉，
         * 而且这台机器转向是绕中心转的，先转再走才落得准。
         * 距离已经够近但方位还差着（3°..20° 这一段）也必须转：只看 20° 的话，
         * 半径到位、方位差 3° 时会既不走也不转，站着卡死（实测 r=2.236、
         * 方位差 3.3°，v 恒 0）。
         */
        if (s31_obs_r > 0 && s31_obs_r < 58982 &&
            s31_obs_th < 46604 && s31_obs_th > -46604) {
            /* 树就在前面 0.9 m 内：这一步先绕，靶子等它过去。
               往树的另一侧掉头 45°，下一拍方位差变了就不再触发，不会抖。 */
            if (s31_avoid_on == 0u) {
                uart_puts("s31: go around tree r ");
                s31_put_int((geom_i32)((s31_obs_r * 1000) >> 16));
                uart_puts("mm th ");
                s31_put_int((geom_i32)((s31_obs_th * 57296) >> 16));
                uart_puts("mdeg\n");
                s31_avoid_on = 1u;
            }
            kind = GOAL_KIND_TURN;
            value = (s31_obs_th > 0) ? -51471 : 51471;
        } else if (dth > 22874 || dth < -22874 || (dr < 3266 && dr > -3266)) {
            s31_avoid_on = 0u;
            kind = GOAL_KIND_TURN;
            value = dth;
            if (value > 68555)
                value = 68555;
            if (value < -68555)
                value = -68555;
            if (npc->mood == MEM_NPC_AVOID)
                value = -value;   /* 怕的时候反着躲，靶子也拉不回来 */
        } else {
            geom_i32 cap = (npc->mood == MEM_NPC_SEEK) ? 39322 : 19661;

            s31_avoid_on = 0u;
            kind = GOAL_KIND_MOVE;
            value = dr;
            if (value > cap)
                value = cap;
            if (value < -cap)
                value = -cap;
        }
    } else if (kind == GOAL_KIND_MOVE) {
        /* 没有靶子时才是老样子：在量程里来回，撞到边界换向。
           原来这里写的是 ±2 m，比机器的 4 m 量程小一半——外部命令把它带到
           2.15 m 之后，它下一步就只能往回走，表现为原地来回蹭。改成贴着量程。 */
        lim = 0x3E8000;   /* 3.9 m，离 4 m 的夹取还有余量 */
        if (s31_joint_shadow[0] >= lim)
            value = -base;
        else if (s31_joint_shadow[0] <= -lim)
            value = base;
        else
            value = (npc->mood == MEM_NPC_AVOID) ? -base : base;
    } else {
        lim = 102943; /* pi/2 */
        if (s31_joint_shadow[1] >= lim)
            value = -base;
        else if (s31_joint_shadow[1] <= -lim)
            value = base;
        else if (npc->mood == MEM_NPC_AVOID)
            value = -base;
        else
            value = ((npc->turns & 1u) != 0u) ? -base : base;
    }

    /* gain 是 Q16.16，乘法走 M 扩展的 mulh，不引 libgcc */
    value = (geom_i32)(((geom_i64)value * (geom_i64)npc->gain) >> 16);

    s31_bg_kind = kind;
    s31_bg_value = value;
    s31_bg_seq++;   /* 最后一步才公布：前面写的值此时一并可见 */
}

/*
 * ---------------- 中断侧控制环（硬实时） ----------------
 *
 * 这一段由 trap_m.S 在 TIMG0 T0 中断里 `call` 进来，每 10 ms 一次。它只做
 * 三件事：推进动作层、换算关节、发下一个目标。**不许打印、不许等串口、
 * 不许关中断、不许调行为核**——一旦这里慢了，节拍就没了，而节拍是这台
 * 机器唯一硬的东西。
 *
 * 主循环里剩的都是"后台"：行为核一步 40 ms、一行串口 9 ms、WS2812 一帧
 * 115 us。它们慢只会让后台自己慢，中断到点照进，这就是 S31 上的优先级
 * 分配方式：不靠调度器，靠"谁在中断里"。
 */
volatile u32 s31_ctl_ticks;              /* 已推进的控制拍数 */
volatile u32 s31_ctl_dt;                 /* 最近一拍的周期（cycle） */
volatile u32 s31_ctl_dt_min = 0xffffffffu;
volatile u32 s31_ctl_dt_max;
volatile u32 s31_ctl_cyc_min = 0xffffffffu; /* 一拍控制工作本身花多少 */
volatile u32 s31_ctl_cyc_max;

static u32 s31_ctl_prev;
static u32 s31_ctl_goal;

/*
 * 门闩：中断在 s31_timg_t0_irq_start() 里就打开了，比 motion_init/joint_init
 * 早。开门之前中断只记时间，不许进控制——第一版没这道门，上电第一条中断
 * 就拿空关节表调 joint_tick，当场 load access fault（实测 mepc 0x2f000278、
 * mtval 0x23，然后板子静默）。
 */
volatile u32 s31_ctl_ready;

void s31_irq_control(void)
{
    u32 now;
    u32 cost;
    u32 dt;
    struct motion_status st;

    now = s31_cycles32();

    if (s31_ctl_ready == 0u) {
        s31_ctl_prev = now;
        s31_ctl_dt = MEM_S31_NOMINAL;
        return;
    }

    dt = (s31_ctl_prev == 0u) ? MEM_S31_NOMINAL : (now - s31_ctl_prev);
    s31_ctl_prev = now;
    s31_ctl_dt = dt;
    if (dt < s31_ctl_dt_min)
        s31_ctl_dt_min = dt;
    if (dt > s31_ctl_dt_max)
        s31_ctl_dt_max = dt;

    cost = now;
    if (s31_pin_on != 0u) {
        /* 钉住：两个关节的绝对目标每拍重写一次，motion 不跑——否则它会把
           我们刚写的目标当成它的旧目标再往前推一步。 */
        joint_set_targets(s31_pin_target, 2u);
    } else {
        motion_tick();
    }
    joint_tick();
    cost = s31_cycles32() - cost;

    if (cost < s31_ctl_cyc_min)
        s31_ctl_cyc_min = cost;
    if (cost > s31_ctl_cyc_max)
        s31_ctl_cyc_max = cost;

    /*
     * 目标循环也放中断里：主循环若还在写 goal，中断正好在 motion_status_get
     * 上，就会读到写了一半的结构。谁写谁负责，所以只有中断写。
     */
    motion_status_get(&st);
    /*
     * IDLE 也要算"空闲"：开机时动作层就是这个状态，只等 DONE 的话第一目标
     * 永远发不出去（实测 g 恒 0、q 恒 0、mv 恒 0）。
     */
    if (s31_pin_on == 0u && (st.state == GOAL_STATE_IDLE || st.state == GOAL_STATE_DONE ||
                             st.state == GOAL_STATE_REJECTED)) {
        u32 seq = s31_ext_seq;

        /* 外部意图优先：人牵着的时候，行为层不许抢方向盘 */
        if (seq != s31_isr_ext_seq) {
            unsigned char kind = s31_ext_kind;
            geom_i32 value = s31_ext_value;

            if (seq == s31_ext_seq) {
                s31_isr_ext_seq = seq;
                s31_isr_ext_hold = 1u;   /* 攥住，等 free 再松 */
                s31_ctl_goal++;
                s31_submit_goal(s31_ctl_goal, kind,
                                (kind == GOAL_KIND_MOVE) ? GOAL_PARAM_DISTANCE
                                                         : GOAL_PARAM_ANGLE,
                                value);
                s31_goal_taken++;
            }
        } else if (s31_isr_ext_hold == 0u) {
            seq = s31_bg_seq;

            if (seq != s31_isr_seq) {
                unsigned char kind = s31_bg_kind;
                geom_i32 value = s31_bg_value;

                /* 取的过程中后台又改过：这一份作废，下一拍再取 */
                if (seq == s31_bg_seq) {
                    s31_isr_seq = seq;
                    s31_ctl_goal++;
                    s31_submit_goal(s31_ctl_goal, kind,
                                    (kind == GOAL_KIND_MOVE) ? GOAL_PARAM_DISTANCE
                                                             : GOAL_PARAM_ANGLE,
                                    value);
                    s31_goal_taken++;
                }
            }
        }
    }

    s31_ctl_ticks++;

    /* 收字节只搬不解析：后台 40 ms 一步的间隙里，FIFO 只有 128 字节可撑 */
    s31_irq_rx();
}

static void s31_irq_loop(void)
{
    u32 seen = 0;
    u32 ticks;
    u32 next_mem = 0;   /* 首步立即起势，之后每 MEM_S31_TICKS 拍一步 */
    u32 next_pose = 0;  /* 位姿先从 0 起，开机就有一行可看 */
    u32 last_beat = 0;

    motion_init();
    joint_init();
    (void)joint_bind(s31_joint_table, 2u);
    /* 0.005 Q16.16 每拍 = 0.5 m/s、28.6°/s：默认的 0.1 相当于 10 m/s，
       在页面上是瞬移，看不清"它正在走过去"，人也来不及判断这一步好不好。 */
    joint_set_slew(327);

    /*
     * 表绑好、状态清好之后才开门：从这一刻起，每 10 ms 的中断自己推进控制。
     */
    s31_ctl_prev = s31_cycles32();
    s31_ctl_ready = 1u;

    /*
     * 行为核起势：权重体在 .bss 里（静态 462 KiB），mem_init 把它写成
     * 确定性初值，可塑性打开——不打开就只会算不会长。
     */
    mem_init();
    mem_plasticity_set(1u);
    mem_npc_init(); /* 行为层：drives → 心情的选择器，初值确定性 */
    uart_puts("s31: mem init dim ");
    uart_put_u32(MEM_DIM);
    uart_puts(" w ");
    uart_put_u32((u32)sizeof(struct mem_weights));
    uart_puts("B ckpt ");
    uart_put_u32(mem_checkpoint_bytes());
    uart_puts("B\n");

    /*
     * 开机微基准：连跑 5 步。循环里那 3.2 M 周期若真是 mem_step 自己花的，
     * 这里也该是同一个数；若小得多，那 40 ms 就来自别处（中断、打印、
     * 或我对 cycles32 的理解有误），必须当场撇清。
     */
    {
        u32 b0;
        u32 b1;
        u32 k;

        s31_mem_fill(&s31_mem_in, 0u, MEM_S31_NOMINAL);
        b0 = s31_cycles32();
        for (k = 0; k < 5u; k++)
            mem_step(&s31_mem_in, &s31_mem_rep);
        b1 = s31_cycles32();
        uart_puts("s31: mem bench 5x ");
        uart_put_u32(b1 - b0);
        uart_puts(" cyc, per-step ");
        uart_put_u32((b1 - b0) / 5u);
        uart_puts(" cyc\n");
    }

    /*
     * 串口寄存器快照。S31 的 LSR 读不到状态，接收只能落在 STATUS(0x1C) 的
     * rxfifo_cnt 上；开机先打一行原始值，确认位定义时不用再猜。
     */
    uart_puts("s31: uart st ");
    uart_put_hex(uart_rx_status());
    uart_puts(" cfg0 ");
    uart_put_hex(uart_reg_read(0x20u));
    uart_puts(" cfg1 ");
    uart_put_hex(uart_reg_read(0x24u));
    uart_puts(" mem ");
    uart_put_hex(uart_reg_read(0x38u));
    uart_puts(" rxst ");
    uart_put_hex(uart_reg_read(0x40u));
    uart_puts("\n");
    uart_puts("s31: rx ready (move/turn/reward/punish/task/joint/free/status)\n");

    for (;;) {
        u32 beat;
        u32 cmin;
        u32 cmax;
        u32 dmin;
        u32 dmax;

        /*
         * 控制环已经在中断里推进了：这里只等"拍数变了"，再干后台的活。
         * 等待期间什么都不做，被 mem_step 或打印拖住多久，节拍照样准。
         *
         * 注意拍数可能一次跳好几格（行为核一步 40 ms = 4 拍），所以下面
         * 两处排程都用"上次之后"而不是"拍号取模"——取模在跳拍时会把整格
         * 错过，实测表现为心跳行忽然不出现。
         */
        seen = s31_ctl_ticks;
        while (s31_ctl_ticks == seen)
            ;
        ticks = s31_ctl_ticks;

        if ((s32)(ticks - next_mem) >= 0) {
            s31_mem_tick(ticks, s31_ctl_dt);
            /* 行为层紧跟在核后面读这一拍的 drives：心情是"对已经发生的那一
             * 拍"的判断，先结算再选下一步，和主机侧 driver 同一个顺序。 */
            s31_mood_pick();
            next_mem = ticks + MEM_S31_TICKS;
        }

        /* 串口命令：每拍都取一次，拼行与解析都在后台，不进中断 */
        s31_rx_poll();

        /*
         * 位姿行不跟 1 秒的心跳走：画面要 20 Hz，外面那层桥靠它算世界坐标。
         * 排程同样用"上次之后"——行为核一步占 4 拍，取模会把整格错过。
         */
        if ((s32)(ticks - next_pose) >= 0) {
            s31_pose_line();
            next_pose = ticks + S31_POSE_TICKS;
        }

        beat = ticks / S31_HEARTBEAT_TICKS;
        if (beat == last_beat)
            continue;
        last_beat = beat;

        /*
         * 一拍只出一行：整行约 90 字符在 115200 下要 8 ms。行为核行、
         * 节拍行、执行器行三种轮流占位。
         */
        cmin = s31_ctl_cyc_min;
        cmax = s31_ctl_cyc_max;
        dmin = s31_ctl_dt_min;
        dmax = s31_ctl_dt_max;
        s31_ctl_cyc_min = 0xffffffffu;
        s31_ctl_cyc_max = 0;
        s31_ctl_dt_min = 0xffffffffu;
        s31_ctl_dt_max = 0;

        if ((beat % 5u) == 0u) {
            s31_mem_report();
        } else if ((beat & 1u) != 0u) {
            u32 imin = s31_irq_dt_min;
            u32 imax = s31_irq_dt_max;

            s31_irq_dt_min = 0xffffffffu;
            s31_irq_dt_max = 0;

            uart_puts("s31: tick ");
            uart_put_u32(ticks);
            uart_puts(" ms ");
            uart_put_u32(s31_now_ms());
            uart_puts(" irqcyc ");
            uart_put_u32(imin);
            uart_puts("..");
            uart_put_u32(imax);
            uart_puts(" ctl ");
            uart_put_u32(dmin);
            uart_puts("..");
            uart_put_u32(dmax);
            uart_puts(" cyc ");
            uart_put_u32(cmin);
            uart_puts("..");
            uart_put_u32(cmax);
            uart_puts("\n");
        } else {
            struct motion_status st;

            motion_status_get(&st);
            uart_puts("s31: led f");
            uart_put_u32(s31_led_frames);
            uart_puts(" grb ");
            uart_put_hex(s31_led_grb);
            uart_puts(" frame ");
            uart_put_u32(s31_led_cyc);
            uart_puts(" q ");
            uart_put_hex((u32)s31_joint_shadow[0]);
            uart_puts("/");
            uart_put_hex((u32)s31_joint_shadow[1]);
            uart_puts(" mv ");
            uart_put_u32(st.state);
            uart_puts("\n");
        }

        /*
         * 输出放在节拍之外：一帧 115 us。帧照推，回显交给下一拍的
         * 执行器行，这里不打字。
         */
        if (s31_joint_dirty != 0u) {
            u32 lc0 = s31_cycles32();

            s31_led_grb = s31_show_joints();
            /* 必须在返回后立刻取：放进打印里会把串口时间也算进帧长 */
            s31_led_cyc = s31_cycles32() - lc0;
            s31_led_frames++;
        }
    }
}

/*
 * 开机扫灯：绿、红两路一起从 0 爬到 255 再回 0，24 步、每步 60 ms。
 *
 * 串口只能证明"帧已经发出去了"，灯珠有没有收到、锁存对不对、这颗是不是
 * WS2812，只有眼睛能证。所以开机先做一次渐变，人看一眼就知道执行器通没通。
 */
static void s31_led_sweep(void)
{
    u32 step;
    u32 fmin = 0xffffffffu;
    u32 fmax = 0;

    for (step = 0; step < 24u; step++) {
        u32 level;
        u32 grb;
        u32 lc0;
        u32 lc1;

        level = (step < 12u) ? (step * 255u) / 11u : ((23u - step) * 255u) / 11u;
        grb = (level << 16) | (level << 8);

        lc0 = s31_cycles32();
        s31_ws2812_send(S31_WS2812_PIN, &grb, 1u);
        lc1 = s31_cycles32();

        if ((lc1 - lc0) < fmin)
            fmin = lc1 - lc0;
        if ((lc1 - lc0) > fmax)
            fmax = lc1 - lc0;

        s31_busy_wait_us(60000u);
    }

    uart_puts("s31: led sweep 24 step frame ");
    uart_put_u32(fmin);
    uart_puts("..");
    uart_put_u32(fmax);
    uart_puts(" cyc\n");
}

int main(void)
{
    /*
     * 开机第一个动作：关 RTC(LP) 看门狗。
     *
     * ROM 与二阶段 bootloader 会把这只狗武装着交给应用，IDF 应用靠自己的
     * 启动代码关掉它；我们直接接管入口，没人关，于是约 1 秒后吃到
     * rst:0x10 CHIP_LP_WDT_RESET —— 日志看着正常，然后整片重来。
     * 关断前后各打一次寄存器快照，让"关掉没有"成为可见证据而不是推断。
     */
    s31_rtc_wdt_report();
    if (s31_rtc_wdt_disable() == 0)
        uart_puts("s31: rtc_wdt disabled\n");
    else
        uart_puts("s31: rtc_wdt still enabled (write protected?)\n");
    s31_rtc_wdt_report();

    /*
     * TIMG0 T0 周期中断：分频 40 -> 1 MHz（源是 40 MHz XTAL，字段即除数），
     * 比较值 500000 -> 0.5 秒一次。先把"中断真能进、还能返回"做实，
     * 再谈拿它驱动 100 Hz 控制环。
     */
    s31_timg_t0_irq_start(40u, 10000u, 16u);
    uart_puts("s31: timg0 t0 irq armed, 10 ms period, cpu int 16\n");
    uart_puts("s31: mie=");
    uart_put_hex(s31_csr_mie());
    uart_puts(" mstatus=");
    uart_put_hex(s31_csr_mstatus());
    uart_puts("\n");
    uart_puts("s31: clic cfg=");
    uart_put_hex(s31_clic_cfg());
    uart_puts(" info=");
    uart_put_hex(s31_clic_info());
    uart_puts(" thresh=");
    uart_put_hex(s31_clic_thresh());
    uart_puts(" i16=");
    uart_put_hex(s31_clic_int_ctrl(16u));
    uart_puts("\n");

    uart_puts("\nfortuna s31 ");
    uart_puts(FORTUNA_BUILD_STAMP);
    uart_puts("\n");
    uart_puts("mode: M only, single privilege level\n");

    geometry_selftest();
    s31_report_absent();

    /*
     * 引脚路径自证：把 WS2812 数据线配成 GPIO 输出后，写 1 读回 1、
     * 写 0 读回 0。这一步不依赖任何外部器件——如果读回来的值不跟着变，
     * 说明 MCU_SEL/FUN_IE/ENABLE 里有一步没生效，后面推灯全是空谈。
     */
    s31_gpio_out_init(S31_WS2812_PIN);
    s31_gpio_set(S31_WS2812_PIN, 1);
    {
        u32 hi = s31_gpio_get(S31_WS2812_PIN);

        s31_gpio_set(S31_WS2812_PIN, 0);
        uart_puts("s31: gpio60 out hi=");
        uart_put_u32(hi);
        uart_puts(" lo=");
        uart_put_u32(s31_gpio_get(S31_WS2812_PIN));
        uart_puts("\n");
    }

    uart_puts("s31: 100 Hz control tick from TIMG0 T0 irq (10 ms), loop consumes ticks\n");

    /*
     * 基线自证：单次 GPIO 写、单灯帧各要多少周期。
     * 这两个数是后面每次改动的对照组——换编译器、改优化等级、动 gpio_s31.c，
     * 都会在这两行里露头。之前"帧 2.7 ms"的假象就是这两行拆出来的：
     * 写一次 22 周期（正常）、复位 6413 周期（正常），问题不在驱动在测法。
     */
    {
        u32 t0;
        u32 t1;
        u32 i;
        u32 frame = 0x00007fu;

        t0 = s31_cycles32();
        for (i = 0; i < 1000u; i++)
            s31_gpio_set(S31_WS2812_PIN, (int)(i & 1u));
        t1 = s31_cycles32();
        uart_puts("s31: baseline gpio_set = ");
        uart_put_u32((t1 - t0) / 1000u);
        uart_puts(" cyc/write\n");

        t0 = s31_cycles32();
        s31_ws2812_send(S31_WS2812_PIN, &frame, 1u);
        t1 = s31_cycles32();
        uart_puts("s31: baseline ws2812 1led = ");
        uart_put_u32(t1 - t0);
        uart_puts(" cyc, ");
        uart_put_u32((t1 - t0 - 6400u) / 24u);
        uart_puts(" cyc/bit\n");
    }

    /* 扫一遍灯：这一步是给人眼看的，串口只能记录它花了多少周期 */
    s31_led_sweep();

    s31_irq_loop();
    return 0;
}

#endif /* BOARD_ESP32S31 */
