#include "task.h"
#include "config.h"
#include "error.h"

extern void task_bootstrap(void);

#define MSTATUS_MPP_M (3u << 11)

static task_t g_tasks[CONFIG_TASK_MAX];
static uint8_t g_count;
static uint8_t g_next_id;
static int g_current = -1;
static int g_last_pick = -1;
static uint32_t g_ticks;

static bool task_is_runnable(const task_t *task)
{
    return task->state == TASK_READY;
}

static void task_context_init(task_t *task)
{
    trap_frame_t *frame;
    uint32_t *words;
    uint32_t i;

    /*
     * Leave the top 144 bytes of the task stack as the first trap frame.
     * mret enters task_bootstrap with a0=arg and a1=entry; task_bootstrap
     * jumps to entry and returns to task_return when entry returns.
     */
    frame = (trap_frame_t *)((uintptr_t)task->stack_top - TRAP_FRAME_BYTES);
    words = (uint32_t *)frame;
    for (i = 0; i < (TRAP_FRAME_BYTES / sizeof(uint32_t)); i++) {
        words[i] = 0u;
    }

    frame->x2 = (uint32_t)(uintptr_t)task->stack_top;
    frame->x10 = (uint32_t)(uintptr_t)task->arg;
    frame->x11 = (uint32_t)(uintptr_t)task->entry;
    frame->mepc = (uint32_t)(uintptr_t)task_bootstrap;
    frame->mstatus = MSTATUS_MPP_M;

    task->sp = frame;
}

void task_init(void)
{
    uint8_t i;

    for (i = 0; i < CONFIG_TASK_MAX; i++) {
        g_tasks[i].id = i;
        g_tasks[i].state = TASK_UNUSED;
        g_tasks[i].priority = 0;
        g_tasks[i].name = NULL;
        g_tasks[i].entry = NULL;
        g_tasks[i].arg = NULL;
        g_tasks[i].stack = NULL;
        g_tasks[i].stack_size = 0;
        g_tasks[i].stack_top = NULL;
        g_tasks[i].sp = NULL;
        g_tasks[i].wake_tick = 0;
    }

    g_count = 0;
    g_next_id = 0;
    g_current = -1;
    g_last_pick = -1;
    g_ticks = 0;
}

int task_create(const char *name, task_entry_t entry, void *arg,
                task_priority_t priority, void *stack, size_t stack_size)
{
    task_t *task;

    if (name == NULL || entry == NULL || stack == NULL) {
        return ERR_INVAL;
    }
    if (stack_size < CONFIG_TASK_STACK_MIN) {
        return ERR_INVAL;
    }
    if ((stack_size & 0xfu) != 0u) {
        return ERR_INVAL;
    }
    if (((uintptr_t)stack & 0xfu) != 0u) {
        return ERR_INVAL;
    }
    if (g_next_id >= CONFIG_TASK_MAX) {
        return ERR_NO_SPACE;
    }

    task = &g_tasks[g_next_id];
    task->id = g_next_id;
    task->state = TASK_CREATED;
    task->priority = priority;
    task->name = name;
    task->entry = entry;
    task->arg = arg;
    task->stack = stack;
    task->stack_size = stack_size;
    task->stack_top = (uint8_t *)stack + stack_size;
    task->sp = NULL;
    task->wake_tick = 0;

    task_context_init(task);

    g_next_id++;
    g_count++;
    return (int)task->id;
}

int task_start(task_id_t id)
{
    task_t *task = (task_t *)task_get(id);

    if (task == NULL) {
        return ERR_INVAL;
    }
    if (task->state != TASK_CREATED) {
        return ERR_NOT_READY;
    }
    task->state = TASK_READY;
    return ERR_OK;
}

int task_block(task_id_t id)
{
    task_t *task = (task_t *)task_get(id);

    if (task == NULL) {
        return ERR_INVAL;
    }
    if (task->state != TASK_READY && task->state != TASK_RUNNING) {
        return ERR_NOT_READY;
    }
    task->state = TASK_BLOCKED;
    task->wake_tick = 0;
    return ERR_OK;
}

int task_sleep(task_id_t id, uint32_t ticks)
{
    task_t *task = (task_t *)task_get(id);

    if (task == NULL) {
        return ERR_INVAL;
    }
    if (task->state != TASK_READY && task->state != TASK_RUNNING) {
        return ERR_NOT_READY;
    }
    if (ticks == 0u) {
        return ERR_INVAL;
    }

    task->state = TASK_SLEEPING;
    task->wake_tick = g_ticks + ticks;
    return ERR_OK;
}

int task_unblock(task_id_t id)
{
    task_t *task = (task_t *)task_get(id);

    if (task == NULL) {
        return ERR_INVAL;
    }
    if (task->state != TASK_BLOCKED && task->state != TASK_SLEEPING) {
        return ERR_NOT_READY;
    }
    task->state = TASK_READY;
    task->wake_tick = 0;
    return ERR_OK;
}

int task_exit(task_id_t id)
{
    task_t *task = (task_t *)task_get(id);

    if (task == NULL) {
        return ERR_INVAL;
    }
    task->state = TASK_EXITED;
    task->wake_tick = 0;
    if (g_current == (int)id) {
        g_current = -1;
    }
    return ERR_OK;
}

int sched_pick(void)
{
    uint8_t i;
    uint8_t best_priority = 0;
    bool found = false;

    for (i = 0; i < g_next_id; i++) {
        const task_t *task = &g_tasks[i];

        if (!task_is_runnable(task)) {
            continue;
        }
        if (!found || task->priority > best_priority) {
            best_priority = task->priority;
            found = true;
        }
    }

    if (!found) {
        return -1;
    }

    /* Round-robin inside the highest-priority runnable set. */
    for (i = 1; i <= g_next_id; i++) {
        int idx = (g_last_pick + (int)i) % (int)g_next_id;

        if (idx < 0) {
            idx += (int)g_next_id;
        }
        if (g_tasks[idx].state == TASK_READY &&
            g_tasks[idx].priority == best_priority) {
            g_last_pick = idx;
            return idx;
        }
    }

    return -1;
}

static void task_wake_sleepers(void)
{
    uint8_t i;

    for (i = 0; i < g_next_id; i++) {
        task_t *task = &g_tasks[i];

        if (task->state == TASK_SLEEPING &&
            (int32_t)(g_ticks - task->wake_tick) >= 0) {
            task->state = TASK_READY;
            task->wake_tick = 0;
        }
    }
}

static int sched_switch(void)
{
    int next;

    if (g_current >= 0 && g_tasks[g_current].state == TASK_RUNNING) {
        g_tasks[g_current].state = TASK_READY;
    }

    next = sched_pick();
    if (next >= 0) {
        g_current = next;
        g_tasks[next].state = TASK_RUNNING;
    } else {
        g_current = -1;
    }

    return next;
}

int sched_tick(void)
{
    g_ticks++;
    task_wake_sleepers();
    return sched_switch();
}

int sched_current(void)
{
    return g_current;
}

uint32_t sched_ticks(void)
{
    return g_ticks;
}

int sched_start(void)
{
    if (sched_pick() < 0) {
        return ERR_NOT_READY;
    }

    /* Start with the first task in the highest-priority set, not the next. */
    g_last_pick = -1;
    task_yield();
    return ERR_OK;
}

int task_yield(void)
{
#ifdef __riscv
    __asm__ volatile("ecall" ::: "memory");
    return ERR_OK;
#else
    /* Host tests exercise the scheduler, not the trap path. */
    return ERR_NOT_READY;
#endif
}

trap_frame_t *sched_yield_frame(void)
{
    int next = sched_switch();

    if (next < 0) {
        return NULL;
    }
    return (trap_frame_t *)g_tasks[next].sp;
}

void sched_note_frame(trap_frame_t *frame)
{
    /*
     * trap_entry saves the interrupted context on the current task's stack.
     * Keep task->sp pointing at that newest frame, otherwise a task that
     * yields twice would resume from its initial frame after the first
     * switch.
     */
    if (g_current >= 0) {
        g_tasks[g_current].sp = frame;
    }
}

void task_exit_current(void)
{
    int id = sched_current();

    if (id >= 0) {
        (void)task_exit((task_id_t)id);
    }

    task_yield();
    for (;;) {
        __asm__ volatile("nop");
    }
}

const task_t *task_get(task_id_t id)
{
    if (id >= g_next_id) {
        return NULL;
    }
    return &g_tasks[id];
}

uint8_t task_count(void)
{
    return g_count;
}

const char *task_state_name(task_state_t state)
{
    switch (state) {
    case TASK_UNUSED:
        return "unused";
    case TASK_CREATED:
        return "created";
    case TASK_READY:
        return "ready";
    case TASK_RUNNING:
        return "running";
    case TASK_BLOCKED:
        return "blocked";
    case TASK_SLEEPING:
        return "sleeping";
    case TASK_EXITED:
        return "exited";
    default:
        return "?";
    }
}
