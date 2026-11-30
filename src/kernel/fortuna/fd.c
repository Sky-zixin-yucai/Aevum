#include "fd.h"

#include "drivers/uart.h"
#include "tty.h"
#include "vfs.h"

enum {
    FD_TYPE_FREE = 0,
    FD_TYPE_VFS = 1,
    FD_TYPE_TTY = 2
};

struct file {
    const struct vfs_node *node;
    u32 offset;
    u8 used;
    u8 type;
    u8 readable;
    u8 writable;
};

static struct file files[FD_MAX];

static void file_clear(struct file *file)
{
    file->node = 0;
    file->offset = 0;
    file->used = 0;
    file->type = FD_TYPE_FREE;
    file->readable = 0;
    file->writable = 0;
}

static void file_set_tty(struct file *file, int writable)
{
    file->node = 0;
    file->offset = 0;
    file->used = 1;
    file->type = FD_TYPE_TTY;
    file->readable = (u8)!writable;
    file->writable = (u8)writable;
}

void fd_init(void)
{
    u32 i;

    for (i = 0; i < FD_MAX; i++)
        file_clear(&files[i]);
    file_set_tty(&files[0], 0);
    file_set_tty(&files[1], 1);
    file_set_tty(&files[2], 1);
}

static struct file *file_at(int fd)
{
    if (fd < 0 || (u32)fd >= FD_MAX || !files[fd].used)
        return 0;
    return &files[fd];
}

int fd_open(const char *path, u32 flags)
{
    const struct vfs_node *node;
    struct file *file;
    u32 i;

    if (path == 0 || path[0] == '\0' || flags > FD_RDWR)
        return -1;
    node = vfs_lookup(path);
    if (node == 0)
        return -1;
    if ((flags == FD_WRONLY || flags == FD_RDWR) && node->write == 0)
        return -1;

    for (i = 0; i < FD_MAX; i++) {
        if (files[i].used)
            continue;
        file = &files[i];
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

int fd_close(int fd)
{
    struct file *file = file_at(fd);

    if (file == 0)
        return -1;
    file_clear(file);
    return 0;
}

int fd_read(int fd, void *buf, u32 len)
{
    struct file *file = file_at(fd);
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

int fd_write(int fd, const void *buf, u32 len)
{
    struct file *file = file_at(fd);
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

int fd_seek(int fd, u32 offset)
{
    struct file *file = file_at(fd);

    if (file == 0 || file->type != FD_TYPE_VFS || file->node == 0)
        return -1;
    if (offset > file->node->size)
        return -1;
    file->offset = offset;
    return 0;
}
