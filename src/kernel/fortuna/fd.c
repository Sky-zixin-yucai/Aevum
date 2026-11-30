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

int fd_open(struct fd_table *table, const char *path, u32 flags)
{
    const struct vfs_node *node;
    struct fd_entry *file;
    u32 i;

    if (table == 0 || path == 0 || path[0] == '\0' || flags > FD_RDWR)
        return -1;
    node = vfs_lookup(path);
    if (node == 0)
        return -1;
    if ((flags == FD_WRONLY || flags == FD_RDWR) && node->write == 0)
        return -1;

    for (i = 0; i < FD_MAX; i++) {
        if (table->entries[i].used)
            continue;
        file = &table->entries[i];
        file->node = node;
        file->offset = 0;
        file->used = 1;
        file->type = FD_TYPE_VFS;
        file->readable = (u8)(flags != FD_WRONLY);
        file->writable = (u8)(flags != FD_RDONLY);
        return (int)i;
    }
    return -1;
}

int fd_close(struct fd_table *table, int fd)
{
    struct fd_entry *file = file_at(table, fd);

    if (file == 0)
        return -1;
    fd_entry_clear(file);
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
    u32 i;

    if (file == 0 || !file->writable || buf == 0)
        return -1;
    if (len == 0)
        return 0;
    if (file->type == FD_TYPE_TTY) {
        for (i = 0; i < len; i++)
            uart_putc(((const char *)buf)[i]);
        return (int)len;
    }
    if (file->type != FD_TYPE_VFS || file->node == 0)
        return -1;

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
