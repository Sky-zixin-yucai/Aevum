#include <stdio.h>
#include <string.h>

#include "fd.h"
#include "tty.h"
#include "vfs.h"

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            failures++;                                                     \
        }                                                                   \
    } while (0)

static int failures;

static char ro_data[] = "ABCD";
static char rw_data[] = "WXYZ";
static char append_data[16] = "AB";

static int rw_write_cb(u32 inode, u32 offset, const void *buf, u32 len)
{
    (void)inode;
    (void)offset;
    (void)buf;
    (void)len;
    return 0;
}

static int append_write_cb(u32 inode, u32 offset, const void *buf, u32 len)
{
    u32 i;

    (void)inode;
    if (offset + len > sizeof(append_data))
        return -1;
    for (i = 0; i < len; i++)
        append_data[offset + i] = ((const char *)buf)[i];
    return (int)len;
}

static struct vfs_node ro_node = {
    "ro", ro_data, 4, 1, 0, 0, 0, 1
};
static struct vfs_node rw_node = {
    "rw", rw_data, 4, 2, 0, rw_write_cb, 0, 1
};
static struct vfs_node append_node = {
    "ap", append_data, 2, 3, 0, append_write_cb, 0, 1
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
    if (name_eq(path, "ap"))
        return &append_node;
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

int vfs_append_node(const struct vfs_node *node, const void *buf, u32 len)
{
    int count;

    if (node == 0 || node->data == 0 || node->write == 0 ||
        node->size + len > sizeof(append_data))
        return -1;
    count = node->write(node->inode, node->size, buf, len);
    if (count > 0)
        ((struct vfs_node *)node)->size += (u32)count;
    return count;
}

int tty_read_line(char *buf, u32 cap)
{
    if (cap < 2)
        return -1;
    buf[0] = 'T';
    buf[1] = 'T';
    return 2;
}

void tty_write(const char *buf, u32 len)
{
    (void)buf;
    tty_writes += (int)len;
}

void uart_putc(char c)
{
    (void)c;
    tty_writes++;
}

void test_default_fds(void)
{
    struct fd_table table;
    char buf[4];

    fd_table_init(&table);
    CHECK(table.entries[0].used && table.entries[0].readable);
    CHECK(table.entries[0].type == FD_TYPE_TTY);
    CHECK(table.entries[1].used && table.entries[1].writable);
    CHECK(table.entries[2].used && table.entries[2].writable);
    CHECK(table.entries[3].used == 0);
    CHECK(fd_read(&table, 0, buf, 2) == 2);
    CHECK(buf[0] == 'T' && buf[1] == 'T');
    CHECK(fd_write(&table, 1, "A", 1) == 1);
    CHECK(fd_close(&table, 0) == 0);
    CHECK(fd_close(&table, 0) == -1);
    CHECK(fd_read(&table, 0, buf, 2) == -1);
}

void test_open_read(void)
{
    struct fd_table table;
    char buf[4];
    long fd;

    fd_table_init(&table);
    fd = fd_open(&table, "/ro", FD_RDONLY);
    CHECK(fd == 3);
    CHECK(fd_open(&table, "/missing", FD_RDONLY) == -1);
    CHECK(fd_open(&table, "/ro", FD_WRONLY) == -1);
    CHECK(fd_seek(&table, fd, 2) == 0);
    CHECK(fd_read(&table, fd, buf, 2) == 2);
    CHECK(buf[0] == 'C' && buf[1] == 'D');
    CHECK(fd_read(&table, fd, buf, 1) == 0);
    CHECK(fd_seek(&table, fd, 99) == -1);
    CHECK(fd_write(&table, fd, "x", 1) == -1);
    CHECK(fd_close(&table, fd) == 0);
    CHECK(fd_close(&table, fd) == -1);
    CHECK(fd_read(&table, fd, buf, 1) == -1);
}

void test_open_write(void)
{
    struct fd_table table;
    long fd;

    fd_table_init(&table);
    fd = fd_open(&table, "/rw", FD_WRONLY);
    CHECK(fd == 3);
    CHECK(fd_seek(&table, fd, 1) == 0);
    CHECK(fd_write(&table, fd, "XY", 2) == 2);
    CHECK(rw_data[0] == 'W' && rw_data[1] == 'X' && rw_data[2] == 'Y');
    CHECK(fd_write(&table, fd, "Z", 1) == 1);
    CHECK(fd_write(&table, fd, "Q", 1) == -1);
    CHECK(fd_close(&table, fd) == 0);
}

void test_open_append(void)
{
    struct fd_table table;
    char buf[2];
    long fd;

    fd_table_init(&table);
    CHECK(fd_open(&table, "/ro", FD_APPEND) == -1);
    CHECK(fd_open(&table, "/ap", 3u) == -1);
    fd = fd_open(&table, "/ap", FD_WRONLY | FD_APPEND);
    CHECK(fd == 3);
    CHECK(table.entries[fd].offset == 2);
    CHECK(fd_write(&table, fd, "CD", 2) == 2);
    CHECK(append_node.size == 4);
    CHECK(append_data[2] == 'C' && append_data[3] == 'D');
    CHECK(fd_write(&table, fd, "EF", 2) == 2);
    CHECK(append_node.size == 6);
    CHECK(append_data[4] == 'E' && append_data[5] == 'F');
    CHECK(fd_write(&table, fd, "GH", 2) == 2);
    CHECK(fd_write(&table, fd, "I", 1) == 1);
    CHECK(append_node.size == 9);
    CHECK(append_data[8] == 'I');
    CHECK(fd_close(&table, fd) == 0);

    fd = fd_open(&table, "/ap", FD_RDWR | FD_APPEND);
    CHECK(fd == 3);
    CHECK(table.entries[fd].offset == 9);
    CHECK(fd_read(&table, fd, buf, 1) == 0);
    CHECK(fd_close(&table, fd) == 0);

    fd = fd_open(&table, "/ap", FD_WRONLY | FD_APPEND);
    CHECK(fd == 3);
    CHECK(fd_dup2(&table, fd, 5) == 5);
    CHECK(table.entries[5].append);
    CHECK(fd_close(&table, fd) == 0);
    CHECK(fd_write(&table, 5, "J", 1) == 1);
    CHECK(append_node.size == 10);
    CHECK(append_data[9] == 'J');
    CHECK(fd_close(&table, 5) == 0);
}

void test_table_limit(void)
{
    struct fd_table table;
    long fd;
    long i;

    fd_table_init(&table);
    for (i = 3; i < (long)FD_MAX; i++) {
        fd = fd_open(&table, "/ro", FD_RDONLY);
        CHECK(fd == i);
    }
    CHECK(fd_open(&table, "/ro", FD_RDONLY) == -1);
    CHECK(fd_close(&table, 3) == 0);
    CHECK(fd_open(&table, "/ro", FD_RDONLY) == 3);
}

void test_tables_isolated(void)
{
    struct fd_table a;
    struct fd_table b;
    char buf[4];
    long fd_a;
    long fd_b;

    fd_table_init(&a);
    fd_table_init(&b);
    fd_a = fd_open(&a, "/ro", FD_RDONLY);
    fd_b = fd_open(&b, "/ro", FD_RDONLY);
    CHECK(fd_a == 3 && fd_b == 3);

    CHECK(fd_seek(&a, fd_a, 2) == 0);
    CHECK(fd_read(&a, fd_a, buf, 2) == 2);
    CHECK(buf[0] == 'C' && buf[1] == 'D');
    CHECK(fd_read(&b, fd_b, buf, 1) == 1);
    CHECK(buf[0] == 'A');

    CHECK(fd_close(&a, fd_a) == 0);
    CHECK(fd_read(&a, fd_a, buf, 1) == -1);
    CHECK(fd_read(&b, fd_b, buf, 1) == 1);
    CHECK(buf[0] == 'B');
    CHECK(fd_close(&b, fd_b) == 0);
}

void test_pipe_basic(void)
{
    struct fd_table table;
    int fds[2];
    char buf[8];

    fd_table_init(&table);
    CHECK(fd_pipe(&table, fds) == 0);
    CHECK(fds[0] == 3 && fds[1] == 4);
    CHECK(fd_read(&table, fds[0], buf, 1) == PIPE_WOULD_BLOCK);
    CHECK(fd_write(&table, fds[1], "hello", 5) == 5);
    CHECK(fd_read(&table, fds[0], buf, 5) == 5);
    CHECK(buf[0] == 'h' && buf[4] == 'o');
    CHECK(fd_read(&table, fds[0], buf, 1) == PIPE_WOULD_BLOCK);
    CHECK(fd_close(&table, fds[1]) == 0);
    CHECK(fd_read(&table, fds[0], buf, 1) == 0);
    CHECK(fd_close(&table, fds[0]) == 0);
}

void test_pipe_full(void)
{
    struct fd_table table;
    int fds[2];
    char fill[PIPE_CAPACITY];
    char buf[PIPE_CAPACITY];
    u32 i;

    for (i = 0; i < PIPE_CAPACITY; i++)
        fill[i] = (char)('A' + (i % 26u));

    fd_table_init(&table);
    CHECK(fd_pipe(&table, fds) == 0);
    CHECK(fd_write(&table, fds[1], fill, PIPE_CAPACITY) == (int)PIPE_CAPACITY);
    CHECK(fd_write(&table, fds[1], "x", 1) == PIPE_WOULD_BLOCK);
    CHECK(fd_read(&table, fds[0], buf, PIPE_CAPACITY) == (int)PIPE_CAPACITY);
    CHECK(buf[0] == 'A' && buf[PIPE_CAPACITY - 1u] == 'L');
    CHECK(fd_close(&table, fds[0]) == 0);
    CHECK(fd_write(&table, fds[1], "x", 1) == -32); /* EPIPE */
    CHECK(fd_close(&table, fds[1]) == 0);
}

void test_pipe_clone(void)
{
    struct fd_table table;
    struct fd_table copy;
    int fds[2];
    char buf[4];

    fd_table_init(&table);
    CHECK(fd_pipe(&table, fds) == 0);
    CHECK(fd_write(&table, fds[1], "AB", 2) == 2);

    fd_table_clone(&copy, &table);
    CHECK(fd_close(&table, fds[0]) == 0);
    CHECK(fd_close(&table, fds[1]) == 0);
    CHECK(fd_read(&copy, fds[0], buf, 2) == 2);
    CHECK(buf[0] == 'A' && buf[1] == 'B');
    CHECK(fd_read(&copy, fds[0], buf, 1) == PIPE_WOULD_BLOCK);
    CHECK(fd_close(&copy, fds[1]) == 0);
    CHECK(fd_read(&copy, fds[0], buf, 1) == 0);
    CHECK(fd_close(&copy, fds[0]) == 0);
}

void test_dup_and_dup2(void)
{
    struct fd_table table;
    int fds[2];
    char buf[4];

    fd_table_init(&table);
    CHECK(fd_pipe(&table, fds) == 0);
    CHECK(fd_dup(&table, fds[0]) == 5);
    CHECK(fd_write(&table, fds[1], "XY", 2) == 2);
    CHECK(fd_read(&table, 5, buf, 2) == 2);
    CHECK(buf[0] == 'X' && buf[1] == 'Y');

    CHECK(fd_dup2(&table, fds[0], 6) == 6);
    CHECK(fd_close(&table, fds[0]) == 0);
    CHECK(fd_write(&table, fds[1], "CD", 2) == 2);
    CHECK(fd_read(&table, 6, buf, 2) == 2);
    CHECK(buf[0] == 'C' && buf[1] == 'D');

    CHECK(fd_close(&table, fds[1]) == 0);
    CHECK(fd_close(&table, 6) == 0);
    CHECK(fd_close(&table, 5) == 0);
    CHECK(pipe_live_count() == 0);
}

void test_input_redirect(void)
{
    struct fd_table table;
    char buf[4];
    long saved;
    long fd;

    fd_table_init(&table);
    saved = fd_dup(&table, 0);
    CHECK(saved >= 0);
    fd = fd_open(&table, "/ro", FD_RDONLY);
    CHECK(fd >= 0);
    CHECK(fd_dup2(&table, fd, 0) == 0);
    CHECK(fd_close(&table, fd) == 0);
    CHECK(fd_read(&table, 0, buf, 2) == 2);
    CHECK(buf[0] == 'A' && buf[1] == 'B');
    CHECK(fd_read(&table, 0, buf, 1) == 1);
    CHECK(buf[0] == 'C');
    CHECK(fd_read(&table, 0, buf, 1) == 1);
    CHECK(buf[0] == 'D');
    CHECK(fd_read(&table, 0, buf, 1) == 0);
    CHECK(fd_dup2(&table, saved, 0) == 0);
    CHECK(fd_close(&table, saved) == 0);
    CHECK(fd_read(&table, 0, buf, 2) == 2);
    CHECK(buf[0] == 'T' && buf[1] == 'T');
}

void test_table_close(void)
{
    struct fd_table table;
    int fds[2];

    fd_table_init(&table);
    CHECK(fd_pipe(&table, fds) == 0);
    fd_table_close_all(&table);
    CHECK(pipe_live_count() == 0);
}

int main(void)
{
    test_default_fds();
    test_open_read();
    test_open_write();
    test_open_append();
    test_table_limit();
    test_tables_isolated();
    test_input_redirect();
    test_pipe_basic();
    test_pipe_full();
    test_pipe_clone();
    test_dup_and_dup2();
    test_table_close();

    if (failures == 0)
        puts("fortuna fd tests: OK");
    return failures == 0 ? 0 : 1;
}
