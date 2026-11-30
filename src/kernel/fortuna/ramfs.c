#include "ramfs.h"

#include "vfs.h"

static const char motd[] =
    "Fortuna RV32\n"
    "P3.1 read-only ramfs\n";

static const char readme[] =
    "This image has no block device yet.\n"
    "Files live in kernel .rodata via ramfs.\n";

static const char hello[] =
    "hello from ramfs\n";

void ramfs_init(void)
{
    vfs_init();
    vfs_register("/motd", motd, sizeof(motd) - 1u);
    vfs_register("/README", readme, sizeof(readme) - 1u);
    vfs_register("/hello.txt", hello, sizeof(hello) - 1u);
}
