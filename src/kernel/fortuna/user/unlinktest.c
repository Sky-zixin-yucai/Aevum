#include "lib.h"

#define PATH "/disk/unlink.txt"
#define PATH_A "/disk/unlink_a.txt"
#define PATH_B "/disk/unlink_b.txt"

static void fail(const char *msg) __attribute__((noreturn));

static void fail(const char *msg)
{
    user_puts(msg);
    user_exit(1);
    for (;;)
        ;
}

void user_entry(void) __attribute__((section(".user_entry"), noreturn));

void user_entry(void)
{
    char buf[4];
    long fd;

    user_puts("unlinktest: start\n");

    if (user_vfs_remove("/disk") == 0 || user_vfs_remove("/README") == 0 ||
        user_vfs_remove("/disk/missing") == 0)
        fail("unlinktest: invalid remove FAIL\n");

    if (user_vfs_create(PATH_A) != 0 || user_vfs_create(PATH_B) != 0)
        fail("unlinktest: pair create FAIL\n");
    fd = user_open(PATH_A, FD_WRONLY | FD_APPEND);
    if (fd < 0 || user_fd_write(fd, "AAAA", 4) != 4)
        fail("unlinktest: pair write A FAIL\n");
    (void)user_close(fd);
    fd = user_open(PATH_B, FD_WRONLY | FD_APPEND);
    if (fd < 0 || user_fd_write(fd, "BBBB", 4) != 4)
        fail("unlinktest: pair write B FAIL\n");
    (void)user_close(fd);

    if (user_vfs_remove(PATH_A) != 0)
        fail("unlinktest: pair remove A FAIL\n");
    if (user_open(PATH_A, FD_RDONLY) >= 0)
        fail("unlinktest: pair A still visible FAIL\n");
    fd = user_open(PATH_B, FD_RDONLY);
    if (fd < 0)
        fail("unlinktest: pair B lost FAIL\n");
    if (user_fd_read(fd, buf, 4) != 4 || buf[0] != 'B' || buf[1] != 'B' ||
        buf[2] != 'B' || buf[3] != 'B')
        fail("unlinktest: pair B content FAIL\n");
    (void)user_close(fd);
    if (user_vfs_remove(PATH_B) != 0)
        fail("unlinktest: pair remove B FAIL\n");
    if (user_open(PATH_B, FD_RDONLY) >= 0)
        fail("unlinktest: pair B still visible FAIL\n");
    user_puts("unlinktest: pair PASS\n");

    if (user_vfs_create(PATH) != 0)
        fail("unlinktest: create FAIL\n");
    fd = user_open(PATH, FD_WRONLY | FD_APPEND);
    if (fd < 0)
        fail("unlinktest: open FAIL\n");
    if (user_fd_write(fd, "ABCD", 4) != 4)
        fail("unlinktest: write FAIL\n");
    (void)user_close(fd);
    if (user_vfs_remove(PATH) != 0)
        fail("unlinktest: remove FAIL\n");
    if (user_open(PATH, FD_RDONLY) >= 0)
        fail("unlinktest: still visible FAIL\n");
    user_puts("unlinktest: remove PASS\n");

    if (user_vfs_create(PATH) != 0)
        fail("unlinktest: recreate FAIL\n");
    fd = user_open(PATH, FD_RDONLY);
    if (fd < 0)
        fail("unlinktest: reopen FAIL\n");
    (void)user_close(fd);
    if (user_vfs_remove(PATH) != 0)
        fail("unlinktest: second remove FAIL\n");
    if (user_open(PATH, FD_RDONLY) >= 0)
        fail("unlinktest: second still visible FAIL\n");
    user_puts("unlinktest: finish PASS\n");
    user_exit(0);
    for (;;)
        ;
}
