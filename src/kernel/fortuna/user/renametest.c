#include "lib.h"

#define PATH_A "/disk/rename_a.txt"
#define PATH_B "/disk/rename_b.txt"
#define PATH_C "/disk/rename_c.txt"
#define PATH_KEEP "/disk/rename_keep.txt"
#define PATH_FINAL "/disk/rename_final.txt"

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
    char buf[6];
    long fd;

    user_puts("renametest: start\n");

    (void)user_vfs_remove(PATH_A);
    (void)user_vfs_remove(PATH_B);
    (void)user_vfs_remove(PATH_C);
    (void)user_vfs_remove(PATH_KEEP);
    (void)user_vfs_remove(PATH_FINAL);

    if (user_vfs_rename("/disk", "/disk/x") == 0 ||
        user_vfs_rename("/README", "/disk/x") == 0 ||
        user_vfs_rename("/README", "/README") == 0 ||
        user_vfs_rename("/disk/missing", "/disk/x") == 0)
        fail("renametest: invalid rename FAIL\n");

    if (user_vfs_create(PATH_A) != 0)
        fail("renametest: create FAIL\n");
    fd = user_open(PATH_A, FD_WRONLY | FD_APPEND);
    if (fd < 0 || user_fd_write(fd, "AAAA", 4) != 4)
        fail("renametest: write FAIL\n");
    (void)user_close(fd);

    if (user_vfs_rename(PATH_A, PATH_B) != 0)
        fail("renametest: rename FAIL\n");
    if (user_open(PATH_A, FD_RDONLY) >= 0)
        fail("renametest: old still visible FAIL\n");
    fd = user_open(PATH_B, FD_RDONLY);
    if (fd < 0)
        fail("renametest: new lost FAIL\n");
    if (user_fd_read(fd, buf, 4) != 4 || buf[0] != 'A' || buf[1] != 'A' ||
        buf[2] != 'A' || buf[3] != 'A')
        fail("renametest: content FAIL\n");
    (void)user_close(fd);

    fd = user_open(PATH_B, FD_WRONLY | FD_APPEND);
    if (fd < 0 || user_fd_write(fd, "BB", 2) != 2)
        fail("renametest: append FAIL\n");
    (void)user_close(fd);
    if (user_vfs_rename(PATH_B, PATH_B) != 0)
        fail("renametest: same name FAIL\n");

    if (user_vfs_create(PATH_C) != 0)
        fail("renametest: slot FAIL\n");
    if (user_vfs_rename(PATH_B, PATH_C) == 0)
        fail("renametest: overwrite FAIL\n");
    fd = user_open(PATH_B, FD_RDONLY);
    if (fd < 0 || user_fd_read(fd, buf, 6) != 6 || buf[0] != 'A' ||
        buf[1] != 'A' || buf[2] != 'A' || buf[3] != 'A' || buf[4] != 'B' ||
        buf[5] != 'B')
        fail("renametest: source after overwrite FAIL\n");
    (void)user_close(fd);
    if (user_vfs_remove(PATH_C) != 0)
        fail("renametest: cleanup target FAIL\n");

    if (user_vfs_rename(PATH_B, PATH_C) != 0)
        fail("renametest: second rename FAIL\n");
    if (user_open(PATH_B, FD_RDONLY) >= 0)
        fail("renametest: second old visible FAIL\n");
    fd = user_open(PATH_C, FD_RDONLY);
    if (fd < 0 || user_fd_read(fd, buf, 6) != 6 || buf[0] != 'A' ||
        buf[1] != 'A' || buf[2] != 'A' || buf[3] != 'A' || buf[4] != 'B' ||
        buf[5] != 'B')
        fail("renametest: second content FAIL\n");
    (void)user_close(fd);
    if (user_vfs_remove(PATH_C) != 0)
        fail("renametest: cleanup FAIL\n");
    user_puts("renametest: pair PASS\n");

    if (user_vfs_create(PATH_KEEP) != 0)
        fail("renametest: keep create FAIL\n");
    fd = user_open(PATH_KEEP, FD_WRONLY | FD_APPEND);
    if (fd < 0 || user_fd_write(fd, "KEEP", 4) != 4)
        fail("renametest: keep write FAIL\n");
    (void)user_close(fd);
    if (user_vfs_rename(PATH_KEEP, PATH_FINAL) != 0)
        fail("renametest: keep rename FAIL\n");
    if (user_open(PATH_KEEP, FD_RDONLY) >= 0)
        fail("renametest: keep old visible FAIL\n");
    fd = user_open(PATH_FINAL, FD_RDONLY);
    if (fd < 0 || user_fd_read(fd, buf, 4) != 4 || buf[0] != 'K' ||
        buf[1] != 'E' || buf[2] != 'E' || buf[3] != 'P')
        fail("renametest: keep content FAIL\n");
    (void)user_close(fd);
    user_puts("renametest: persist PASS\n");

    user_puts("renametest: finish PASS\n");
    user_exit(0);
    for (;;)
        ;
}
