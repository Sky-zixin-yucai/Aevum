#include "table.h"

static struct proc_desc *desc_at(const struct proc_table *t, proc_u32 index)
{
    proc_u32 stride = t->stride != 0u ? t->stride : (proc_u32)sizeof(struct proc_desc);

    return (struct proc_desc *)((proc_u8 *)t->slots + index * stride);
}

static int desc_used(const struct proc_desc *d)
{
    return d->state != PROC_STATE_UNUSED;
}

static int desc_alive(const struct proc_desc *d)
{
    return d->state != PROC_STATE_UNUSED && d->state != PROC_STATE_ZOMBIE;
}

void proc_table_init(struct proc_table *t, struct proc_desc *slots, proc_u32 cap,
                     proc_u32 stride)
{
    proc_u32 i;

    if (t == 0 || slots == 0 || cap == 0u)
        return;
    t->slots = slots;
    t->cap = cap;
    t->count = 0u;
    t->next_pid = 1u;
    t->stride = stride != 0u ? stride : (proc_u32)sizeof(struct proc_desc);
    for (i = 0; i < cap; i++)
        desc_at(t, i)->slot = (proc_u8)i;
}

struct proc_desc *proc_table_alloc(struct proc_table *t)
{
    struct proc_desc *d;
    proc_u32 i;

    if (t == 0 || t->slots == 0 || t->count >= t->cap)
        return 0;
    for (i = 0; i < t->cap; i++) {
        d = desc_at(t, i);
        if (desc_used(d))
            continue;
        proc_mem_zero(d, (proc_u32)sizeof(*d));
        d->slot = (proc_u8)i;
        d->state = PROC_STATE_NEW;
        if (t->next_pid == 0u)
            t->next_pid = 1u;
        d->pid = t->next_pid++;
        d->pgid = d->pid;
        d->sid = d->pid;
        t->count++;
        return d;
    }
    return 0;
}

struct proc_desc *proc_table_find(struct proc_table *t, proc_u32 pid)
{
    proc_u32 i;

    if (t == 0 || t->slots == 0 || pid == 0u)
        return 0;
    for (i = 0; i < t->cap; i++) {
        struct proc_desc *d = desc_at(t, i);

        if (desc_used(d) && d->pid == pid)
            return d;
    }
    return 0;
}

struct proc_desc *proc_table_at(struct proc_table *t, proc_u32 slot)
{
    if (t == 0 || t->slots == 0 || slot >= t->cap)
        return 0;
    return desc_at(t, slot);
}

int proc_table_release(struct proc_table *t, struct proc_desc *d)
{
    if (t == 0 || d == 0 || !desc_used(d))
        return -1;
    d->state = PROC_STATE_UNUSED;
    d->pid = 0u;
    d->ppid = 0u;
    d->parent = 0;
    if (t->count != 0u)
        t->count--;
    return 0;
}

proc_u32 proc_table_count(const struct proc_table *t)
{
    return t != 0 ? t->count : 0u;
}

proc_u32 proc_table_capacity(const struct proc_table *t)
{
    return t != 0 ? t->cap : 0u;
}

int proc_table_live(const struct proc_table *t, proc_u32 pid)
{
    proc_u32 i;

    if (t == 0 || t->slots == 0 || pid == 0u)
        return 0;
    for (i = 0; i < t->cap; i++) {
        if (desc_alive(desc_at(t, i)) && desc_at(t, i)->pid == pid)
            return 1;
    }
    return 0;
}

struct proc_desc *proc_table_wait_scan(struct proc_table *t, proc_u32 ppid,
                                       proc_u32 pid, proc_u32 options,
                                       struct proc_desc **first_out)
{
    struct proc_desc *first = 0;
    struct proc_desc *stopped = 0;
    struct proc_desc *continued = 0;
    proc_u32 i;

    if (first_out != 0)
        *first_out = 0;
    if (t == 0 || t->slots == 0)
        return 0;

    for (i = 0; i < t->cap; i++) {
        struct proc_desc *d = desc_at(t, i);

        if (!desc_used(d) || d->ppid != ppid)
            continue;
        if (pid != 0u && d->pid != pid)
            continue;
        if (d->state == PROC_STATE_ZOMBIE) {
            if (first_out != 0)
                *first_out = d;
            return d;
        }
        if (first == 0)
            first = d;
        if (continued == 0 && d->continued != 0u &&
            (options & PROC_WAIT_WCONTINUED) != 0u)
            continued = d;
        if (stopped == 0 && d->state == PROC_STATE_STOPPED &&
            d->stop_sig != 0u && (options & PROC_WAIT_WUNTRACED) != 0u)
            stopped = d;
    }

    if (first_out != 0)
        *first_out = first;
    /* 恢复事件先于后续停止事件；stop_sig 由内核在一次 WUNTRACED 报告后清零。 */
    if (continued != 0)
        return continued;
    if (stopped != 0)
        return stopped;
    return first;
}

struct proc_desc *proc_table_child(struct proc_table *t, proc_u32 ppid, proc_u32 pid)
{
    proc_u32 i;

    if (t == 0 || t->slots == 0)
        return 0;
    for (i = 0; i < t->cap; i++) {
        struct proc_desc *d = desc_at(t, i);

        if (!desc_used(d) || d->ppid != ppid)
            continue;
        if (pid != 0u && d->pid != pid)
            continue;
        return d;
    }
    return 0;
}

int proc_table_group_exists(struct proc_table *t, proc_u32 pgid)
{
    proc_u32 i;

    if (t == 0 || t->slots == 0 || pgid == 0u)
        return 0;
    for (i = 0; i < t->cap; i++) {
        struct proc_desc *d = desc_at(t, i);

        if (desc_alive(d) && d->pgid == pgid)
            return 1;
    }
    return 0;
}

int proc_table_group_in_session(struct proc_table *t, proc_u32 pgid, proc_u32 sid)
{
    proc_u32 i;

    if (t == 0 || t->slots == 0 || pgid == 0u)
        return 0;
    for (i = 0; i < t->cap; i++) {
        struct proc_desc *d = desc_at(t, i);

        if (desc_alive(d) && d->pgid == pgid && d->sid == sid)
            return 1;
    }
    return 0;
}

int proc_table_session_exists(struct proc_table *t, proc_u32 sid)
{
    proc_u32 i;

    if (t == 0 || t->slots == 0 || sid == 0u)
        return 0;
    for (i = 0; i < t->cap; i++) {
        struct proc_desc *d = desc_at(t, i);

        if (desc_alive(d) && d->sid == sid)
            return 1;
    }
    return 0;
}

int proc_table_reparent(struct proc_table *t, struct proc_desc *from,
                        struct proc_desc *to)
{
    proc_u32 i;
    proc_u32 ppid = to != 0 ? to->pid : 1u;
    int moved = 0;

    if (t == 0 || t->slots == 0)
        return -1;
    for (i = 0; i < t->cap; i++) {
        struct proc_desc *d = desc_at(t, i);

        if (!desc_used(d) || d->parent != from)
            continue;
        d->parent = to;
        d->ppid = ppid;
        moved++;
    }
    return moved;
}

int proc_state_transition_allowed(proc_u8 from, proc_u8 to)
{
    switch (from) {
    case PROC_STATE_NEW:
        return to == PROC_STATE_READY;
    case PROC_STATE_READY:
        return to == PROC_STATE_RUNNING || to == PROC_STATE_STOPPED ||
               to == PROC_STATE_ZOMBIE;
    case PROC_STATE_RUNNING:
        return to == PROC_STATE_READY || to == PROC_STATE_BLOCKED ||
               to == PROC_STATE_STOPPED || to == PROC_STATE_ZOMBIE;
    case PROC_STATE_BLOCKED:
        return to == PROC_STATE_READY || to == PROC_STATE_STOPPED ||
               to == PROC_STATE_ZOMBIE;
    case PROC_STATE_STOPPED:
        return to == PROC_STATE_READY || to == PROC_STATE_ZOMBIE;
    default:
        return 0;
    }
}

const char *proc_state_name(proc_u8 state)
{
    switch (state) {
    case PROC_STATE_UNUSED:
        return "unused";
    case PROC_STATE_NEW:
        return "new";
    case PROC_STATE_READY:
        return "ready";
    case PROC_STATE_RUNNING:
        return "running";
    case PROC_STATE_BLOCKED:
        return "blocked";
    case PROC_STATE_ZOMBIE:
        return "zombie";
    case PROC_STATE_STOPPED:
        return "stopped";
    default:
        return "unknown";
    }
}
