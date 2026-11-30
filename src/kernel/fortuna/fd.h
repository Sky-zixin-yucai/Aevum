#ifndef FORTUNA_FD_H
#define FORTUNA_FD_H

#include "types.h"

struct vfs_node;

#define FD_MAX 8u

#define FD_RDONLY 0u
#define FD_WRONLY 1u
#define FD_RDWR 2u

enum {
    FD_TYPE_FREE = 0,
    FD_TYPE_VFS = 1,
    FD_TYPE_TTY = 2
};

struct fd_entry {
    const struct vfs_node *node;
    u32 offset;
    u8 used;
    u8 type;
    u8 readable;
    u8 writable;
};

struct fd_table {
    struct fd_entry entries[FD_MAX];
};

static inline void fd_entry_clear(struct fd_entry *entry)
{
    entry->node = 0;
    entry->offset = 0;
    entry->used = 0;
    entry->type = FD_TYPE_FREE;
    entry->readable = 0;
    entry->writable = 0;
}

static inline void fd_entry_set_tty(struct fd_entry *entry, int writable)
{
    entry->node = 0;
    entry->offset = 0;
    entry->used = 1;
    entry->type = FD_TYPE_TTY;
    entry->readable = (u8)!writable;
    entry->writable = (u8)writable;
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

static inline void fd_table_clone(struct fd_table *dst,
                                  const struct fd_table *src)
{
    u32 i;

    for (i = 0; i < FD_MAX; i++) {
        dst->entries[i].node = src->entries[i].node;
        dst->entries[i].offset = src->entries[i].offset;
        dst->entries[i].used = src->entries[i].used;
        dst->entries[i].type = src->entries[i].type;
        dst->entries[i].readable = src->entries[i].readable;
        dst->entries[i].writable = src->entries[i].writable;
    }
}

int fd_open(struct fd_table *table, const char *path, u32 flags);
int fd_close(struct fd_table *table, int fd);
int fd_read(struct fd_table *table, int fd, void *buf, u32 len);
int fd_write(struct fd_table *table, int fd, const void *buf, u32 len);
int fd_seek(struct fd_table *table, int fd, u32 offset);

#endif
