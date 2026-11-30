#include "vfs.h"

static struct vfs_node nodes[VFS_MAX_NODES];

static int name_eq(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

void vfs_init(void)
{
    u32 i;

    for (i = 0; i < VFS_MAX_NODES; i++)
        nodes[i].used = 0;
}

int vfs_register(const char *name, const char *data, u32 size)
{
    u32 i;
    u32 n;

    if (name == 0 || data == 0)
        return -1;

    if (name[0] == '/')
        name++;

    n = 0;
    while (name[n] != '\0') {
        if (n >= VFS_NAME_MAX - 1u)
            return -1;
        n++;
    }

    for (i = 0; i < VFS_MAX_NODES; i++) {
        if (!nodes[i].used)
            continue;
        if (name_eq(nodes[i].name, name))
            return -1;
    }

    for (i = 0; i < VFS_MAX_NODES; i++) {
        if (nodes[i].used)
            continue;
        nodes[i].name[n] = '\0';
        while (n != 0) {
            n--;
            nodes[i].name[n] = name[n];
        }
        nodes[i].data = data;
        nodes[i].size = size;
        nodes[i].used = 1;
        return 0;
    }

    return -1;
}

const struct vfs_node *vfs_lookup(const char *path)
{
    u32 i;

    if (path == 0)
        return 0;
    if (path[0] == '/')
        path++;

    for (i = 0; i < VFS_MAX_NODES; i++) {
        if (!nodes[i].used)
            continue;
        if (name_eq(nodes[i].name, path))
            return &nodes[i];
    }
    return 0;
}

const struct vfs_node *vfs_at(u32 index)
{
    if (index >= VFS_MAX_NODES)
        return 0;
    if (!nodes[index].used)
        return 0;
    return &nodes[index];
}

u32 vfs_capacity(void)
{
    return VFS_MAX_NODES;
}
