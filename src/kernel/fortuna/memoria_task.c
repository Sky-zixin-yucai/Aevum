/*
 * 行为核在 fortuna 里的一拍。
 *
 * 输入是内核自己的真值：时钟相位、线程负载、链路状态；输出是驱动向量。
 * 这一层不改调度、不碰设备，只证明核在内核里活着——它算得对、记得住，
 * 才是"升级代码保留权重"有落点的前提。
 *
 * 它是一个正经的后台进程：fair 类、有 pid、有一台自己的分片机，
 * 462 KiB 权重体住在那台分片机的堆里，而不是内核静态区。内核态执行，
 * 因为它只要地址空间，不需要 U 模式的隔离。
 */
#include "memoria_task.h"

#include "drivers/uart.h"
#include "memoria.h"
#include "process.h"
#include "sched.h"
#include "types.h"
#include "vm.h"

#define MEM_TASK_TICKS 10u      /* 时基 100 Hz，10 拍 = 10 Hz */
#define MEM_REPORT_EVERY 100u   /* 每 100 拍（10 秒）报一行 */
#define MEM_TASK_PRIORITY 8u    /* fair 类：RT 控制环之下的普通内核线程 */

#define MEM_MINUTE_TICKS 6000u  /* 一分钟的锯齿周期 */

static struct mem_report g_report;

static const char *const g_drive_name[MEM_DRIVES] = {
    "arousal", "fatigue", "focus", "curiosity",
    "caution", "social", "energy", "boredom"
};

static mem_fx mem_pct(u32 num, u32 den)
{
    if (den == 0u)
        return 0;
    return (mem_fx)(((mem_i64)num * MEM_FX_ONE) / (mem_i64)den);
}

/* 就绪与运行中的线程占容量的比例，当作"线程负载"。 */
static mem_fx mem_thread_load(void)
{
    u32 cap = sched_thread_capacity();
    u32 busy = 0;
    u32 i;

    for (i = 0; i < cap; i++) {
        u8 state = THREAD_UNUSED;

        if (sched_thread_info(i, 0, &state) == 0)
            continue;
        if (state == THREAD_READY || state == THREAD_RUNNING)
            busy++;
    }
    return mem_pct(busy, cap);
}

static void mem_input_fill(struct mem_input *in)
{
    u32 tick = sched_ticks();
    unsigned int i;

    for (i = 0; i < MEM_IN_EXT; i++)
        in->ch[i] = 0;

    /* 0 uptime：一分钟锯齿，给核一个走得动的时间感 */
    in->ch[0] = (mem_fx)(((mem_i64)(tick % MEM_MINUTE_TICKS) * MEM_FX_ONE) /
                         (mem_i64)MEM_MINUTE_TICKS);
    /* 2 link up：virtio-net 未接时是真 0，不是占位 */
    in->ch[2] = 0;
    /* 6/7 process/thread load：线程表的真实占用 */
    in->ch[6] = mem_thread_load();
    in->ch[7] = mem_thread_load();
    /* 11 bias */
    in->ch[11] = MEM_FX_ONE;
}

static void mem_report_print(void)
{
    const struct mem_plasticity *pl = mem_plasticity_get();
    unsigned int i;

    uart_puts("memoria: step=");
    uart_put_u32((u32)g_report.steps);
    uart_puts(" units=");
    uart_put_u32(mem_units());
    uart_puts("/");
    uart_put_u32(mem_units_max());
    uart_puts(" hid=");
    uart_put_u32(mem_hid());
    uart_puts("/");
    uart_put_u32(mem_hid_max());
    uart_puts(" hebb=");
    uart_put_u32(pl->hebb_steps);
    uart_puts(" habitual=");
    uart_put_u32((u32)(((mem_i64)pl->habituation * 100) >> MEM_FX_BITS));
    uart_puts("%\n");
    for (i = 0; i < MEM_DRIVES; i++) {
        uart_puts("  ");
        uart_puts(g_drive_name[i]);
        uart_puts("=");
        uart_put_u32((u32)(((mem_i64)g_report.drives[i] * 100) >> MEM_FX_BITS));
        uart_puts("%");
    }
    uart_puts("\n");
}

static void mem_task(void *arg)
{
    struct mem_input in;
    u32 beat = 0;

    (void)arg;
    mem_init();
    mem_plasticity_set(1u);

    uart_puts("memoria: dim=");
    uart_put_u32(MEM_DIM);
    uart_puts(" checkpoint=");
    uart_put_u32(mem_checkpoint_bytes());
    uart_puts("B\n");

    for (;;) {
        thread_sleep(MEM_TASK_TICKS);
        mem_input_fill(&in);
        mem_step(&in, &g_report);
        beat++;
        if (beat == 1u || (beat % MEM_REPORT_EVERY) == 0u)
            mem_report_print();
    }
}

void memoria_task_start(void)
{
    struct process *p = process_alloc();
    struct thread *t;

    if (p == 0 || process_set_state(p, PROCESS_READY) != 0 ||
        vm_space_create_image(&p->vm, p->desc.slot, 0, 0) != 0) {
        uart_puts("memoria: task 0\n");
        return;
    }

    /*
     * 权重体搬进这台分片机的堆：它住在承诺区里，第一次碰才按片兑现。
     * 机器在内核态访问自己的分片机，缺页走同一条许诺路径。
     */
    mem_attach((void *)VM_HEAP_BASE, VM_HEAP_SIZE);

    t = thread_create(mem_task, 0, MEM_TASK_PRIORITY);
    if (t == 0 || process_bind_thread(p, t) != 0) {
        uart_puts("memoria: task 0\n");
        return;
    }
    /* 双向绑定：调度器靠 thread->process 才知道该切哪台分片机。 */
    t->process = p;

    uart_puts("memoria: task 1 pid=");
    uart_put_u32(p->desc.pid);
    uart_puts(" shard=");
    uart_put_u32(p->desc.slot);
    uart_puts("\n");
}
