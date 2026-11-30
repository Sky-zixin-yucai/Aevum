#ifndef FORTUNA_VFS_H
#define FORTUNA_VFS_H

#include "types.h"

#define VFS_MAX_NODES 8u
#define VFS_NAME_MAX 24u

struct vfs_node {
    char name[VFS_NAME_MAX];
    const char *data;
    u32 size;
    u8 used;
};

void vfs_init(void);
int vfs_register(const char *name, const char *data, u32 size);
const struct vfs_node *vfs_lookup(const char *path);
const struct vfs_node *vfs_at(u32 index);
u32 vfs_capacity(void);

#endif
