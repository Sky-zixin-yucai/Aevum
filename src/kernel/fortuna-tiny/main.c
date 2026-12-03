#include "board.h"
#include "config.h"
#include "error.h"
#include "fixed.h"
#include "path.h"
#include "process.h"
#include "task.h"
#include "timebase.h"
#include "trap.h"
#include "trig.h"
#include "rt_loop.h"

#define DEMO_STACK_SIZE 512u
#define RT_STACK_SIZE 768u
#define RT_PRIORITY 24u
#ifndef RT_BG_TASKS
#define RT_BG_TASKS 0
#endif
#define RT_BG_MAX 8

static uint8_t g_control_stack[DEMO_STACK_SIZE] __attribute__((aligned(16)));
static uint8_t g_telemetry_stack[DEMO_STACK_SIZE] __attribute__((aligned(16)));
static uint8_t g_idle_stack[DEMO_STACK_SIZE] __attribute__((aligned(16)));
static uint8_t g_rt_stack[RT_STACK_SIZE] __attribute__((aligned(16)));
static uint8_t g_bg_stacks[RT_BG_MAX][1024] __attribute__((aligned(16)));
static uint32_t g_rt_latency[RT_LOOP_DEFAULT_CYCLES];

static void rt_bg_task(void *arg)
{
    volatile uint32_t state = (uint32_t)arg + 1u;
    uint32_t i;

    for (;;) {
        for (i = 0; i < 1024u; i++)
            state = state * 1664525u + 1013904223u;
        __asm__ volatile("" : : "r"(state) : "memory");
    }
}

static void control_task(void *arg)
{
    bool on = false;

    (void)arg;
    for (;;) {
        on = !on;
        board_led_set(BOARD_LED_STATUS, on);
        timebase_delay_ms(20);
        task_yield();
    }
}

static void telemetry_task(void *arg)
{
    uint32_t loop = 0;

    (void)arg;
    for (;;) {
        if ((loop % 5u) == 0u) {
            uart_puts("  telemetry tick=");
            uart_put_u32(timebase_ms());
            uart_puts(" ms\n");
        }
        loop++;
        timebase_delay_ms(100);
        task_yield();
    }
}

static void rt_control_task(void *arg)
{
    rt_loop_result_t result;

    (void)arg;
    rt_loop_run(RT_LOOP_DEFAULT_CYCLES, 10000u, g_rt_latency,
                RT_LOOP_DEFAULT_CYCLES, &result);

    uart_puts("  rt        : max=");
    uart_put_u32(result.max_latency_us);
    uart_puts("us p50=");
    uart_put_u32(result.p50_latency_us);
    uart_puts("us p99=");
    uart_put_u32(result.p99_latency_us);
    uart_puts("us jitter=");
    uart_put_u32(result.max_jitter_us);
    uart_puts("us exec=");
    uart_put_u32(result.max_exec_us);
    uart_puts("us miss=");
    uart_put_u32(result.miss);
    uart_puts(" overrun=");
    uart_put_u32(result.overrun);
    uart_puts("\n");

    for (;;) {
        (void)task_sleep((task_id_t)sched_current(), 100u);
        (void)task_yield();
    }
}

static void idle_task(void *arg)
{
    bool on = false;

    (void)arg;
    for (;;) {
        on = !on;
        board_led_set(BOARD_LED_AUX, on);
        timebase_delay_ms(100);
        task_yield();
    }
}

static bool process_create_and_start(const char *name, task_entry_t entry,
                                     void *arg, task_priority_t priority,
                                     void *stack, size_t stack_size)
{
    return process_create(name, entry, arg, priority, stack, stack_size,
                          0u) >= 0;
}

/*
 * Keep the geometry layer reachable before the board drivers exist.  This is
 * a build-time and boot-time smoke test, not a motion command path: it proves
 * that LINE/ARC, fixed-point trig and the 100 Hz executor stay in the image
 * after --gc-sections.  The real control task will call path_step() later.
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
        uart_puts("  geometry  : LINE start FAIL\n");
        return;
    }
    for (i = 0; i < 400; i++) {
        path_step();
        path_status_get(&st);
        if (st.state == PATH_STATE_DONE) break;
    }
    uart_puts("  geometry  : LINE state=");
    uart_put_u32((uint32_t)st.state);
    uart_puts(" len=");
    uart_put_u32((uint32_t)st.length);
    uart_puts(" end=");
    uart_put_u32((uint32_t)st.x);
    uart_puts("/");
    uart_put_u32((uint32_t)st.z);
    uart_puts("\n");

    arc.sweep = fx_rad(DEG90);
    if (!path_arc_start(&arc)) {
        uart_puts("  geometry  : ARC start FAIL\n");
        return;
    }
    for (i = 0; i < 5000; i++) {
        path_step();
        path_status_get(&st);
        if (st.state == PATH_STATE_DONE) break;
    }
    uart_puts("  geometry  : ARC state=");
    uart_put_u32((uint32_t)st.state);
    uart_puts(" len=");
    uart_put_u32((uint32_t)st.length);
    uart_puts(" kappa=");
    uart_put_u32((uint32_t)st.kappa);
    uart_puts("\n");
}

int main(void)
{
    trap_init();
    timebase_init();
    board_init();
    task_init();
    process_system_init();

    uart_puts("\n");
    uart_puts("Fortuna Tiny / ");
    uart_puts(CONFIG_BOARD_NAME);
    uart_puts("\n");
    uart_puts("  mode      : M-mode, no MMU, no VFS\n");
    uart_puts("  cpu/apb   : ");
    uart_put_u32(CONFIG_CPU_HZ / 1000000u);
    uart_puts(" MHz / ");
    uart_put_u32(CONFIG_APB_HZ / 1000000u);
    uart_puts(" MHz\n");
    uart_puts("  tick      : ");
    uart_put_u32(CONFIG_TICK_HZ);
    uart_puts(" Hz preemptive, SYSTIMER ");
    uart_put_u32(CONFIG_SYSTIMER_HZ / 1000000u);
    uart_puts(" MHz, IRQ 1\n");
    uart_puts("  console   : UART0 GPIO");
    uart_put_u32(BOARD_UART0_TX_GPIO);
    uart_puts("/");
    uart_put_u32(BOARD_UART0_RX_GPIO);
    uart_puts(" @115200\n");
    uart_puts("  leds      : GPIO");
    uart_put_u32(BOARD_LED_STATUS_GPIO);
    uart_puts("/");
    uart_put_u32(BOARD_LED_AUX_GPIO);
    uart_puts(" active-high\n");
    uart_puts("  stage     : P0-3 preemptive 100 Hz tick + per-task stacks\n");
    uart_puts("  image     : tools/make-image.ps1 -> build/fortuna-tiny-image.bin\n");
    uart_puts("\n");

    geometry_selftest();
    uart_puts("\n");

    /*
     * Keep all three demo tasks at one priority so the same-priority
     * round-robin actually visits every task.  Higher-priority tasks would
     * starve the others until they blocked.
     */
    if (!process_create_and_start("control", control_task, NULL, 1,
                                  g_control_stack, sizeof(g_control_stack)) ||
        !process_create_and_start("telemetry", telemetry_task, NULL, 1,
                                  g_telemetry_stack, sizeof(g_telemetry_stack)) ||
        !process_create_and_start("idle", idle_task, NULL, 1,
                                  g_idle_stack, sizeof(g_idle_stack)) ||
        !process_create_and_start("rt", rt_control_task, NULL, RT_PRIORITY,
                                  g_rt_stack, sizeof(g_rt_stack))) {
        uart_puts("[fortuna-tiny] task setup failed\n");
        for (;;) {
            __asm__ volatile("wfi");
        }
    }

    {
        uint32_t bg;

        for (bg = 0; bg < RT_BG_TASKS && bg < RT_BG_MAX; bg++) {
            if (!process_create_and_start("bg", rt_bg_task,
                                          (void *)bg, 1,
                                          g_bg_stacks[bg],
                                          sizeof(g_bg_stacks[bg])))
                break;
        }
        uart_puts("  bg tasks  : ");
        uart_put_u32(bg);
        uart_puts("\n");
    }

    uart_puts("  tasks     : 4 core + background, 100 Hz preemptive tick\n");
    uart_puts("  scheduler : starting\n");

    timebase_start_tick();

    if (sched_start() != ERR_OK) {
        uart_puts("[fortuna-tiny] no runnable task\n");
    }

    for (;;) {
        __asm__ volatile("wfi");
    }
}
