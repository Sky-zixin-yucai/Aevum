#include "fd.h"

#include "drivers/uart.h"
#include "tty.h"
#include "vfs.h"

static struct fd_entry *file_at(struct fd_table *table, int fd)
{
    if (table == 0 || fd < 0 || (u32)fd >= FD_MAX)
        return 0;
    if (!table->entries[fd].used)
        return 0;
    return &table->entries[fd];
}

static struct fd_entry *free_at(struct fd_table *table)
{
    u32 i;

    for (i = 0; i < FD_MAX; i++) {
        if (!table->entries[i].used)
            return &table->entries[i];
    }
    return 0;
}

static void entry_copy(struct fd_entry *dst, const struct fd_entry *src)
{
    dst->node = src->node;
    dst->pipe = src->pipe;
    dst->offset = src->offset;
    dst->used = src->used;
    dst->type = src->type;
    dst->readable = src->readable;
    dst->writable = src->writable;
    dst->side = src->side;
    dst->append = src->append;
    if (src->used && src->type == FD_TYPE_PIPE && src->pipe != 0)
        pipe_acquire(src->pipe, src->side);
}

int fd_open(struct fd_table *table, const char *path, u32 flags)
{
    const struct vfs_node *node;
    struct fd_entry *file;
    u32 mode = flags & 3u;
    u32 i;

    if (table == 0 || path == 0 || path[0] == '\0' ||
        mode > FD_RDWR || (flags & ~(3u | FD_APPEND)) != 0 ||
        ((flags & FD_APPEND) && mode == FD_RDONLY))
        return -1;
    node = vfs_lookup(path);
    if (node == 0)
        return -1;
    if ((mode == FD_WRONLY || mode == FD_RDWR) && node->write == 0)
        return -1;

    for (i = 0; i < FD_MAX; i++) {
        if (table->entries[i].used)
            continue;
        file = &table->entries[i];
        file->node = node;
        file->offset = (flags & FD_APPEND) ? node->size : 0;
        file->used = 1;
        file->type = FD_TYPE_VFS;
        file->readable = (u8)(mode != FD_WRONLY);
        file->writable = (u8)(mode != FD_RDONLY);
        file->append = (u8)((flags & FD_APPEND) != 0);
        return (int)i;
    }
    return -1;
}

int fd_close(struct fd_table *table, int fd)
{
    struct fd_entry *file = file_at(table, fd);

    if (file == 0)
        return -1;
    fd_entry_release(file);
    return 0;
}

int fd_read(struct fd_table *table, int fd, void *buf, u32 len)
{
    struct fd_entry *file = file_at(table, fd);
    int count;

    if (file == 0 || !file->readable || buf == 0)
        return -1;
    if (len == 0)
        return 0;
    if (file->type == FD_TYPE_TTY)
        return tty_read_line((char *)buf, len);
    if (file->type == FD_TYPE_PIPE)
        return pipe_read(file->pipe, buf, len);
    if (file->type != FD_TYPE_VFS || file->node == 0)
        return -1;

    count = vfs_read_node(file->node, file->offset, buf, len);
    if (count > 0)
        file->offset += (u32)count;
    return count;
}

int fd_write(struct fd_table *table, int fd, const void *buf, u32 len)
{
    struct fd_entry *file = file_at(table, fd);
    int count;

    if (file == 0 || !file->writable || buf == 0)
        return -1;
    if (len == 0)
        return 0;
    if (file->type == FD_TYPE_TTY) {
        tty_write((const char *)buf, len);
        return (int)len;
    }
    if (file->type == FD_TYPE_PIPE)
        return pipe_write(file->pipe, buf, len);
    if (file->type != FD_TYPE_VFS || file->node == 0)
        return -1;

    if (file->append) {
        count = vfs_append_node(file->node, buf, len);
        if (count > 0)
            file->offset = file->node->size;
        return count;
    }
    count = vfs_write_node(file->node, file->offset, buf, len);
    if (count > 0)
        file->offset += (u32)count;
    return count;
}

int fd_seek(struct fd_table *table, int fd, u32 offset)
{
    struct fd_entry *file = file_at(table, fd);

    if (file == 0 || file->type != FD_TYPE_VFS || file->node == 0)
        return -1;
    if (offset > file->node->size)
        return -1;
    file->offset = offset;
    return 0;
}

int fd_is_tty(const struct fd_table *table, int fd)
{
    if (table == 0 || fd < 0 || (u32)fd >= FD_MAX)
        return 0;
    return table->entries[fd].used && table->entries[fd].type == FD_TYPE_TTY;
}

struct pipe *fd_pipe_ptr(const struct fd_table *table, int fd)
{
    if (table == 0 || fd < 0 || (u32)fd >= FD_MAX)
        return 0;
    if (!table->entries[fd].used || table->entries[fd].type != FD_TYPE_PIPE)
        return 0;
    return table->entries[fd].pipe;
}

int fd_pipe(struct fd_table *table, int fds[2])
{
    struct fd_entry *read_end;
    struct fd_entry *write_end;
    struct pipe *p;
    u32 i;

    if (table == 0 || fds == 0)
        return -1;

    read_end = 0;
    write_end = 0;
    for (i = 0; i < FD_MAX; i++) {
        if (table->entries[i].used)
            continue;
        if (read_end == 0)
            read_end = &table->entries[i];
        else {
            write_end = &table->entries[i];
            break;
        }
    }
    if (read_end == 0 || write_end == 0)
        return -1;

    p = pipe_alloc();
    if (p == 0)
        return -1;

    fd_entry_clear(read_end);
    read_end->pipe = p;
    read_end->used = 1;
    read_end->type = FD_TYPE_PIPE;
    read_end->readable = 1;
    read_end->side = PIPE_READ;
    pipe_acquire(p, PIPE_READ);

    fd_entry_clear(write_end);
    write_end->pipe = p;
    write_end->used = 1;
    write_end->type = FD_TYPE_PIPE;
    write_end->writable = 1;
    write_end->side = PIPE_WRITE;
    pipe_acquire(p, PIPE_WRITE);

    fds[0] = (int)(read_end - table->entries);
    fds[1] = (int)(write_end - table->entries);
    return 0;
}

int fd_dup(struct fd_table *table, int fd)
{
    struct fd_entry *file = file_at(table, fd);
    struct fd_entry *slot;

    if (file == 0)
        return -1;
    slot = free_at(table);
    if (slot == 0)
        return -1;
    entry_copy(slot, file);
    return (int)(slot - table->entries);
}

int fd_dup2(struct fd_table *table, int fd, int newfd)
{
    struct fd_entry *file = file_at(table, fd);
    struct fd_entry *target;

    if (file == 0 || newfd < 0 || (u32)newfd >= FD_MAX)
        return -1;
    if (fd == newfd)
        return newfd;

    target = &table->entries[newfd];
    if (target->used)
        fd_entry_release(target);
    entry_copy(target, file);
    return newfd;
}
