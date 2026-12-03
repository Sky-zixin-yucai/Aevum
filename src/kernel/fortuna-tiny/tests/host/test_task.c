#include <assert.h>
#include <stdio.h>

#include "config.h"
#include "error.h"
#include "task.h"
#include "trap.h"

static void task_entry(void *arg)
{
    (void)arg;
}

/* The real target defines this in arch/rv32m/context.S. */
void task_bootstrap(void)
{
}

static uint8_t stacks[4][CONFIG_TASK_STACK_MIN] __attribute__((aligned(16)));

int main(void)
{
    int a;
    int b;
    int c;
    int d;

    task_init();
    assert(task_count() == 0);

    a = task_create("control", task_entry, NULL, 24, stacks[0], sizeof(stacks[0]));
    b = task_create("telemetry", task_entry, NULL, 1, stacks[1], sizeof(stacks[1]));
    c = task_create("safety", task_entry, NULL, 25, stacks[2], sizeof(stacks[2]));
    assert(a == 0);
    assert(b == 1);
    assert(c == 2);
    assert(task_count() == 3);

    {
        const task_t *task = task_get((task_id_t)a);
        const trap_frame_t *frame;
        const trap_frame_t *next_frame;

        assert(task != NULL);
        assert(task->sp != NULL);
        frame = (const trap_frame_t *)task->sp;
        assert(((uintptr_t)frame & 0xfu) == 0u);
        assert(frame->x2 == (uint32_t)(uintptr_t)task->stack_top);
        assert(frame->x10 == 0u);
        assert(frame->x11 == (uint32_t)(uintptr_t)task_entry);
        assert(frame->mepc != 0u);
        assert(frame->mstatus == ((3u << 11) | (1u << 3)));

        /* Once this task is current, yielding must return its saved frame. */
        assert(task_start((task_id_t)a) == ERR_OK);
        next_frame = sched_yield_frame();
        assert(next_frame == frame);

        /* A second yield must point at the newest frame, not the initial one. */
        {
            trap_frame_t saved = {0};

            sched_note_frame(&saved);
            assert(task_get((task_id_t)a)->sp == &saved);
            sched_note_frame((trap_frame_t *)frame);
        }
    }

    assert(task_start((task_id_t)b) == ERR_OK);
    assert(task_start((task_id_t)c) == ERR_OK);

    /* Highest priority wins. */
    assert(sched_tick() == c);
    assert(sched_current() == c);
    assert(task_get((task_id_t)c)->state == TASK_RUNNING);

    /* Sleeping task is not runnable until its wake tick. */
    assert(task_sleep((task_id_t)c, 3) == ERR_OK);
    assert(task_get((task_id_t)c)->state == TASK_SLEEPING);
    assert(sched_tick() == a);
    assert(sched_tick() == a);
    assert(sched_tick() == c);
    assert(task_get((task_id_t)c)->state == TASK_RUNNING);
    assert(task_sleep((task_id_t)c, 0) == ERR_INVAL);

    /* Blocking the winner lets the next priority run. */
    assert(task_block((task_id_t)c) == ERR_OK);
    assert(sched_tick() == a);
    assert(task_get((task_id_t)c)->state == TASK_BLOCKED);

    /* Unblocking restores the higher-priority task. */
    assert(task_unblock((task_id_t)c) == ERR_OK);
    assert(sched_tick() == c);

    /* Two tasks at the same priority: round-robin after the first pick. */
    d = task_create("extra", task_entry, NULL, 25, stacks[3], sizeof(stacks[3]));
    assert(d == 3);
    assert(task_start((task_id_t)d) == ERR_OK);
    assert(task_block((task_id_t)c) == ERR_OK);
    assert(sched_tick() == d);
    assert(task_unblock((task_id_t)c) == ERR_OK);
    assert(sched_tick() == c);
    assert(sched_tick() == d);

    /* Exiting both priority-25 tasks leaves the priority-24 task runnable. */
    assert(task_exit((task_id_t)c) == ERR_OK);
    assert(task_exit((task_id_t)d) == ERR_OK);
    assert(sched_tick() == a);

    /* Repeated start is not allowed. */
    assert(task_start((task_id_t)a) == ERR_NOT_READY);

    printf("fortuna-tiny host task tests: OK\n");
    return 0;
}

