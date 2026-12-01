#include "pipe.h"

#include "types.h"

static struct pipe pipes[PIPE_MAX];

static void pipe_clear(struct pipe *p)
{
    u32 i;

    for (i = 0; i < PIPE_CAPACITY; i++)
        p->buf[i] = 0;
    p->head = 0;
    p->tail = 0;
    p->count = 0;
    p->readers = 0;
    p->writers = 0;
    p->used = 0;
    p->reserved = 0;
}

struct pipe *pipe_alloc(void)
{
    u32 i;

    for (i = 0; i < PIPE_MAX; i++) {
        if (pipes[i].used)
            continue;
        pipe_clear(&pipes[i]);
        pipes[i].used = 1;
        return &pipes[i];
    }
    return 0;
}

void pipe_acquire(struct pipe *p, u8 side)
{
    if (p == 0 || !p->used)
        return;
    if (side == PIPE_READ)
        p->readers++;
    else
        p->writers++;
}

void pipe_release(struct pipe *p, u8 side)
{
    if (p == 0 || !p->used)
        return;
    if (side == PIPE_READ) {
        if (p->readers != 0)
            p->readers--;
    } else {
        if (p->writers != 0)
            p->writers--;
    }
    if (p->readers == 0 && p->writers == 0)
        pipe_clear(p);
}

int pipe_read(struct pipe *p, void *buf, u32 len)
{
    u8 *dst = (u8 *)buf;
    u32 n = 0;

    if (p == 0 || !p->used || buf == 0)
        return -1;
    if (p->count == 0)
        return p->writers != 0 ? PIPE_WOULD_BLOCK : 0;
    if (len > p->count)
        len = p->count;

    while (n < len) {
        dst[n++] = p->buf[p->head];
        p->head = (p->head + 1u) % PIPE_CAPACITY;
        p->count--;
    }
    return (int)n;
}

int pipe_write(struct pipe *p, const void *buf, u32 len)
{
    const u8 *src = (const u8 *)buf;
    u32 n = 0;
    u32 space;

    if (p == 0 || !p->used || buf == 0)
        return -1;
    if (p->readers == 0)
        return PIPE_NO_READER;
    space = PIPE_CAPACITY - p->count;
    if (space == 0)
        return PIPE_WOULD_BLOCK;
    if (len > space)
        len = space;

    while (n < len) {
        p->buf[p->tail] = src[n++];
        p->tail = (p->tail + 1u) % PIPE_CAPACITY;
        p->count++;
    }
    return (int)n;
}

u32 pipe_live_count(void)
{
    u32 i;
    u32 count = 0;

    for (i = 0; i < PIPE_MAX; i++) {
        if (pipes[i].used)
            count++;
    }
    return count;
}
