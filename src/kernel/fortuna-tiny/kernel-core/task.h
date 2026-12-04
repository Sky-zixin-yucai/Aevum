#ifndef FORTUNA_TINY_TASK_H
#define FORTUNA_TINY_TASK_H

#include "trap.h"
#include "types.h"
#include "sched_policy.h"

typedef uint8_t task_id_t;
typedef uint8_t task_priority_t;

typedef void (*task_entry_t)(void *arg);

typedef enum {
    TASK_UNUSED = 0,
    TASK_CREATED,
    TASK_READY,
    TASK_RUNNING,
    TASK_BLOCKED,
    TASK_SLEEPING,
    TASK_EXITED,
} task_state_t;

typedef struct {
    task_id_t id;
    task_state_t state;
    task_priority_t priority;
    const char *name;
    task_entry_t entry;
    void *arg;
    uint32_t pid;

    void *stack;
    size_t stack_size;
    void *stack_top;
    void *sp;

    uint32_t wake_tick;
    sched_entity_t entity;
} task_t;

void task_init(void);

int task_create(const char *name, task_entry_t entry, void *arg,
                task_priority_t priority, void *stack, size_t stack_size);

int task_start(task_id_t id);
int task_block(task_id_t id);
int task_unblock(task_id_t id);
int task_sleep(task_id_t id, uint32_t ticks);
int task_exit(task_id_t id);

int sched_pick(void);
int sched_tick(void);
int sched_current(void);
uint32_t sched_ticks(void);

int sched_start(void);
int task_yield(void);
trap_frame_t *sched_yield_frame(void);
trap_frame_t *sched_tick_frame(void);
void sched_note_frame(trap_frame_t *frame);
void task_exit_current(void);

const task_t *task_get(task_id_t id);
task_t *task_get_mut(task_id_t id);
int task_set_pid(task_id_t id, uint32_t pid);
uint8_t task_count(void);
const char *task_state_name(task_state_t state);

#endif
