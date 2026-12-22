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
static void s31_irq_loop(void)
{
    u32 ticks = 0;
    u32 last = s31_timg_irq_count();
    u64 prev = s31_cycles64();
    u32 dt_min = 0xffffffffu;
    u32 dt_max = 0;
    u32 goal_id = 0;
    u32 cost_min = 0xffffffffu;
    u32 cost_max = 0;

    motion_init();
    joint_init();
    (void)joint_bind(s31_joint_table, 2u);

    goal_id++;
    s31_submit_goal(goal_id, GOAL_KIND_MOVE, GOAL_PARAM_DISTANCE, FXONE * 2);

    for (;;) {
        u64 now;
        u32 c0;
        u32 dt;
        u32 cost;
        struct motion_status st;

        while (s31_timg_irq_count() == last)
            ;
        last = s31_timg_irq_count();

        now = s31_cycles64();
        dt = (u32)(now - prev); /* 名义 800000 周期 = 10 ms */
        prev = now;

        if (dt < dt_min)
            dt_min = dt;
        if (dt > dt_max)
            dt_max = dt;

        /* ---- 每拍的控制工作：动作层推进 + 关节目标换算 ---- */
        c0 = s31_cycles32();
        motion_tick();
        joint_tick();
        cost = s31_cycles32() - c0;

        if (cost < cost_min)
            cost_min = cost;
        if (cost > cost_max)
            cost_max = cost;

        motion_status_get(&st);
        if (st.state == GOAL_STATE_DONE || st.state == GOAL_STATE_REJECTED) {
            goal_id++;
            /*
             * 必须来回走：早先一直发"走 2 m / 转 90°"是单向累加，几十拍后
             * 关节就撞到限位，joint_tick 见 q 不再变化就不调钩子，
             * 于是灯永远停在最后一帧——看上去像"输出挂了"，其实是演示目标写错。
             * 现在按 +2m / +90° / -2m / -90° 循环，两个轴都在量程内往复，
             * 灯每拍都有变化。
             */
            switch (goal_id & 3u) {
            case 1u:
                s31_submit_goal(goal_id, GOAL_KIND_MOVE, GOAL_PARAM_DISTANCE,
                                FXONE * 2);
                break;
            case 2u:
                s31_submit_goal(goal_id, GOAL_KIND_TURN, GOAL_PARAM_ANGLE,
                                102943); /* pi/2 弧度 */
                break;
            case 3u:
                s31_submit_goal(goal_id, GOAL_KIND_MOVE, GOAL_PARAM_DISTANCE,
                                -FXONE * 2);
                break;
            default:
                s31_submit_goal(goal_id, GOAL_KIND_TURN, GOAL_PARAM_ANGLE,
                                -102943);
                break;
            }
        }

        ticks++;
        if ((ticks % S31_HEARTBEAT_TICKS) == 0u) {
            u32 imin = s31_irq_dt_min;
            u32 imax = s31_irq_dt_max;
            /*
             * 一拍只出一行。整行 ~104 字符在 115200 下要 9.0 ms，已经贴着
             * 10 ms 预算；两行挤在同一拍就是 13 ms（实测 dt 13041）。
             * 所以奇数拍打节拍行、偶数拍打执行器行，各占 9 ms 以内。
             */
            u32 beat = ticks / S31_HEARTBEAT_TICKS;

            s31_irq_dt_min = 0xffffffffu;
            s31_irq_dt_max = 0;

            if ((beat & 1u) != 0u) {
                uart_puts("s31: tick ");
                uart_put_u32(ticks);
                uart_puts(" ms ");
                uart_put_u32(s31_now_ms());
                uart_puts(" irq ");
                uart_put_u32(s31_timg_irq_count());
                uart_puts(" dt ");
                uart_put_u32(dt_min / S31_CYC_PER_US);
                uart_puts("..");
                uart_put_u32(dt_max / S31_CYC_PER_US);
                uart_puts(" irqcyc ");
                uart_put_u32(imin);
                uart_puts("..");
                uart_put_u32(imax);
                uart_puts(" cost ");
                uart_put_u32(cost_min);
                uart_puts("..");
                uart_put_u32(cost_max);
                uart_puts("\n");
            } else {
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

            dt_min = 0xffffffffu;
            dt_max = 0;
            cost_min = 0xffffffffu;
            cost_max = 0;

            /*
             * 输出放在节拍之外：一帧 115 us，在 10 ms 的空闲里不心疼。
             * 帧照推，回显交给下一拍的执行器行，这里不打字。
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
