#include <stdio.h>
#include <string.h>

#include "fd.h"
#include "tty.h"
#include "vfs.h"

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

static int failures;

static char ro_data[] = "ABCD";
static char rw_data[] = "WXYZ";

static int rw_write_cb(u32 inode, u32 offset, const void *buf, u32 len)
{
    (void)inode;
    (void)offset;
    (void)buf;
    (void)len;
    return 0;
}

static struct vfs_node ro_node = {
    "ro", ro_data, 4, 1, 0, 0, 0, 1
};
static struct vfs_node rw_node = {
    "rw", rw_data, 4, 2, 0, rw_write_cb, 0, 1
};
static int tty_writes;

static int name_eq(const char *a, const char *b)
{
    if (*a == '/')
        a++;
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

const struct vfs_node *vfs_lookup(const char *path)
{
    if (name_eq(path, "ro"))
        return &ro_node;
    if (name_eq(path, "rw"))
        return &rw_node;
    return 0;
}

int vfs_read_node(const struct vfs_node *node, u32 offset, void *buf, u32 len)
{
    u32 count;

    if (node == 0 || node->data == 0 || offset >= node->size)
        return 0;
    count = node->size - offset;
    if (count > len)
        count = len;
    for (u32 i = 0; i < count; i++)
        ((char *)buf)[i] = node->data[offset + i];
    return (int)count;
}

int vfs_write_node(const struct vfs_node *node, u32 offset, const void *buf,
                   u32 len)
{
    if (node == 0 || node->data == 0 || offset >= node->size ||
        len > node->size - offset)
        return -1;
    for (u32 i = 0; i < len; i++)
        ((char *)node->data)[offset + i] = ((const char *)buf)[i];
    return (int)len;
}

int tty_read_line(char *buf, u32 cap)
{
    if (cap < 2)
        return -1;
    buf[0] = 'T';
    buf[1] = 'T';
    return 2;
}

void uart_putc(char c)
{
    (void)c;
    tty_writes++;
}

void test_default_fds(void)
{
    char buf[4];

    fd_init();
    CHECK(fd_read(0, buf, 2) == 2);
    CHECK(buf[0] == 'T' && buf[1] == 'T');
    CHECK(fd_write(1, "A", 1) == 1);
    CHECK(fd_close(0) == 0);
    CHECK(fd_close(0) == -1);
    CHECK(fd_read(0, buf, 2) == -1);
}

void test_open_read(void)
{
    char buf[4];
    long fd;

    fd_init();
    fd = fd_open("/ro", FD_RDONLY);
    CHECK(fd == 3);
    CHECK(fd_open("/missing", FD_RDONLY) == -1);
    CHECK(fd_open("/ro", FD_WRONLY) == -1);
    CHECK(fd_seek(fd, 2) == 0);
    CHECK(fd_read(fd, buf, 2) == 2);
    CHECK(buf[0] == 'C' && buf[1] == 'D');
    CHECK(fd_read(fd, buf, 1) == 0);
    CHECK(fd_seek(fd, 99) == -1);
    CHECK(fd_write(fd, "x", 1) == -1);
    CHECK(fd_close(fd) == 0);
    CHECK(fd_close(fd) == -1);
    CHECK(fd_read(fd, buf, 1) == -1);
}

void test_open_write(void)
{
    long fd;

    fd_init();
    fd = fd_open("/rw", FD_WRONLY);
    CHECK(fd == 3);
    CHECK(fd_seek(fd, 1) == 0);
    CHECK(fd_write(fd, "XY", 2) == 2);
    CHECK(rw_data[0] == 'W' && rw_data[1] == 'X' && rw_data[2] == 'Y');
    CHECK(fd_write(fd, "Z", 1) == 1);
    CHECK(fd_write(fd, "Q", 1) == -1);
    CHECK(fd_close(fd) == 0);
}

void test_table_limit(void)
{
    long fd;
    long i;

    fd_init();
    for (i = 3; i < (long)FD_MAX; i++) {
        fd = fd_open("/ro", FD_RDONLY);
        CHECK(fd == i);
    }
    CHECK(fd_open("/ro", FD_RDONLY) == -1);
    CHECK(fd_close(3) == 0);
    CHECK(fd_open("/ro", FD_RDONLY) == 3);
}

int main(void)
{
    test_default_fds();
    test_open_read();
    test_open_write();
    test_table_limit();

    if (failures == 0)
        puts("fortuna fd tests: OK");
    return failures == 0 ? 0 : 1;
}
