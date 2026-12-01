#ifndef FORTUNA_VFS_H
#define FORTUNA_VFS_H

#include "types.h"

#define VFS_MAX_NODES 22u
#define VFS_NAME_MAX 24u

typedef int (*vfs_read_fn)(u32 inode, u32 offset, void *buf, u32 len);
typedef int (*vfs_write_fn)(u32 inode, u32 offset, const void *buf, u32 len);
typedef int (*vfs_truncate_fn)(u32 inode, u32 size);

struct vfs_node {
    char name[VFS_NAME_MAX];
    const char *data;
    u32 size;
    u32 inode;
    vfs_read_fn read;
    vfs_write_fn write;
    vfs_truncate_fn truncate;
    u8 used;
};

void vfs_init(void);
int vfs_register(const char *name, const char *data, u32 size);
int vfs_register_file(const char *name, u32 size, u32 inode, vfs_read_fn read,
                      vfs_write_fn write, vfs_truncate_fn truncate);
const struct vfs_node *vfs_lookup(const char *path);
const struct vfs_node *vfs_at(u32 index);
int vfs_read_node(const struct vfs_node *node, u32 offset, void *buf, u32 len);
int vfs_write_node(const struct vfs_node *node, u32 offset, const void *buf,
                   u32 len);
int vfs_append_node(const struct vfs_node *node, const void *buf, u32 len);
int vfs_truncate_node(const struct vfs_node *node, u32 size);
int vfs_set_size(u32 index, u32 size);
int vfs_unregister(const char *path);
int vfs_rename(const char *old_path, const char *new_path);
u32 vfs_capacity(void);
int vfs_has_free_slot(void);

#endif
