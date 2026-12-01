#include <stdio.h>

#include "vfs.h"

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

static int failures;

static char data[] = "ABCD";

int main(void)
{
    const struct vfs_node *node;

    vfs_init();
    CHECK(vfs_register("/a", data, 4) == 0);
    node = vfs_lookup("/a");
    CHECK(node != 0);
    CHECK(node != 0 && node->size == 4);
    CHECK(vfs_lookup("a") == node);
    CHECK(vfs_lookup("/missing") == 0);

    CHECK(vfs_rename("/a", "/b") == 0);
    CHECK(vfs_lookup("/a") == 0);
    CHECK(vfs_lookup("/b") == node);
    CHECK(vfs_rename("/b", "/a") == 0);
    CHECK(vfs_rename("/a", "/a") == 0);
    CHECK(vfs_rename("/missing", "/x") == -1);
    CHECK(vfs_register("/c", data, 4) == 0);
    CHECK(vfs_rename("/a", "/c") == -1);
    CHECK(vfs_unregister("/c") == 0);

    CHECK(vfs_unregister("/a") == 0);
    CHECK(vfs_lookup("/a") == 0);
    CHECK(vfs_unregister("/a") == -1);
    CHECK(vfs_has_free_slot());

    CHECK(vfs_register("/a", data, 5) == 0);
    node = vfs_lookup("/a");
    CHECK(node != 0 && node->size == 5);
    CHECK(vfs_unregister("a") == 0);
    CHECK(vfs_lookup("/a") == 0);

    vfs_init();
    for (unsigned i = 0; i < VFS_MAX_NODES; i++) {
        char name[16];
        snprintf(name, sizeof(name), "/n%u", i);
        CHECK(vfs_register(name, data, (int)(i + 1)) == 0);
    }
    CHECK(!vfs_has_free_slot());
    CHECK(vfs_register("/overflow", data, 1) == -1);
    for (unsigned i = 0; i < VFS_MAX_NODES; i++) {
        char name[16];
        snprintf(name, sizeof(name), "/n%u", i);
        CHECK(vfs_unregister(name) == 0);
    }
    CHECK(vfs_has_free_slot());

    if (failures != 0) {
        fprintf(stderr, "fortuna vfs tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("fortuna vfs tests: OK\n");
    return 0;
}
