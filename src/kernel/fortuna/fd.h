#ifndef FORTUNA_FD_H
#define FORTUNA_FD_H

#include "pipe.h"
#include "types.h"

struct vfs_node;

#define FD_MAX 8u

#define FD_RDONLY 0u
#define FD_WRONLY 1u
#define FD_RDWR 2u
#define FD_APPEND 4u

enum {
    FD_TYPE_FREE = 0,
    FD_TYPE_VFS = 1,
    FD_TYPE_TTY = 2,
    FD_TYPE_PIPE = 3
};

struct fd_entry {
    const struct vfs_node *node;
    struct pipe *pipe;
    u32 offset;
    u8 used;
    u8 type;
    u8 readable;
    u8 writable;
    u8 side;
    u8 append;
    u8 reserved[2];
};

struct fd_table {
    struct fd_entry entries[FD_MAX];
};

static inline void fd_entry_clear(struct fd_entry *entry)
{
    entry->node = 0;
    entry->pipe = 0;
    entry->offset = 0;
    entry->used = 0;
    entry->type = FD_TYPE_FREE;
    entry->readable = 0;
    entry->writable = 0;
    entry->side = 0;
    entry->append = 0;
    entry->reserved[0] = 0;
    entry->reserved[1] = 0;
}

static inline void fd_entry_set_tty(struct fd_entry *entry, int writable)
{
    entry->node = 0;
    entry->pipe = 0;
    entry->offset = 0;
    entry->used = 1;
    entry->type = FD_TYPE_TTY;
    entry->readable = (u8)!writable;
    entry->writable = (u8)writable;
    entry->side = 0;
    entry->append = 0;
    entry->reserved[0] = 0;
    entry->reserved[1] = 0;
}

static inline void fd_entry_release(struct fd_entry *entry)
{
    if (entry->used && entry->type == FD_TYPE_PIPE && entry->pipe != 0)
        pipe_release(entry->pipe, entry->side);
    fd_entry_clear(entry);
}

static inline void fd_table_init(struct fd_table *table)
{
    u32 i;

    for (i = 0; i < FD_MAX; i++)
        fd_entry_clear(&table->entries[i]);
    fd_entry_set_tty(&table->entries[0], 0);
    fd_entry_set_tty(&table->entries[1], 1);
    fd_entry_set_tty(&table->entries[2], 1);
}

static inline void fd_table_close_all(struct fd_table *table)
{
    u32 i;

    for (i = 0; i < FD_MAX; i++)
        fd_entry_release(&table->entries[i]);
}

static inline void fd_table_clone(struct fd_table *dst,
                                  const struct fd_table *src)
{
    u32 i;

    for (i = 0; i < FD_MAX; i++) {
        const struct fd_entry *from = &src->entries[i];
        struct fd_entry *to = &dst->entries[i];

        to->node = from->node;
        to->pipe = from->pipe;
        to->offset = from->offset;
        to->used = from->used;
        to->type = from->type;
        to->readable = from->readable;
        to->writable = from->writable;
        to->side = from->side;
        to->append = from->append;
        to->reserved[0] = 0;
        to->reserved[1] = 0;
        if (from->used && from->type == FD_TYPE_PIPE && from->pipe != 0)
            pipe_acquire(from->pipe, from->side);
    }
}

int fd_open(struct fd_table *table, const char *path, u32 flags);
int fd_close(struct fd_table *table, int fd);
int fd_read(struct fd_table *table, int fd, void *buf, u32 len);
int fd_write(struct fd_table *table, int fd, const void *buf, u32 len);
int fd_seek(struct fd_table *table, int fd, u32 offset);
int fd_pipe(struct fd_table *table, int fds[2]);
int fd_dup(struct fd_table *table, int fd);
int fd_dup2(struct fd_table *table, int fd, int newfd);
int fd_is_tty(const struct fd_table *table, int fd);
/* 取 fd 背后的 pipe，非 pipe fd 返回 0；用于事件等待登记对象。 */
struct pipe *fd_pipe_ptr(const struct fd_table *table, int fd);

#endif
