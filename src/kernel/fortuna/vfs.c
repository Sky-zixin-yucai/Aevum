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

static int add_node(const char *name, const char *data, u32 size, u32 inode,
                    vfs_read_fn read, vfs_write_fn write,
                    vfs_truncate_fn truncate)
{
    u32 i;
    u32 n;

    if (name == 0 || (data == 0 && read == 0))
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
        nodes[i].inode = inode;
        nodes[i].read = read;
        nodes[i].write = write;
        nodes[i].truncate = truncate;
        nodes[i].used = 1;
        return 0;
    }

    return -1;
}

int vfs_register(const char *name, const char *data, u32 size)
{
    return add_node(name, data, size, 0, 0, 0, 0);
}

int vfs_register_file(const char *name, u32 size, u32 inode, vfs_read_fn read,
                      vfs_write_fn write, vfs_truncate_fn truncate)
{
    return add_node(name, 0, size, inode, read, write, truncate);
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

int vfs_read_node(const struct vfs_node *node, u32 offset, void *buf, u32 len)
{
    u32 count;
    u32 i;

    if (node == 0 || !node->used)
        return -1;
    if (len == 0)
        return 0;
    if (buf == 0)
        return -1;
    if (offset >= node->size)
        return 0;

    count = node->size - offset;
    if (count > len)
        count = len;

    if (node->data != 0) {
        for (i = 0; i < count; i++)
            ((u8 *)buf)[i] = (u8)node->data[offset + i];
        return (int)count;
    }

    if (node->read == 0)
        return -1;
    return node->read(node->inode, offset, buf, count);
}

int vfs_write_node(const struct vfs_node *node, u32 offset, const void *buf,
                   u32 len)
{
    if (node == 0 || !node->used)
        return -1;
    if (len == 0)
        return 0;
    if (buf == 0)
        return -1;
    if (node->write == 0 || offset > node->size ||
        len > node->size - offset)
        return -1;
    return node->write(node->inode, offset, buf, len);
}

int vfs_append_node(const struct vfs_node *node, const void *buf, u32 len)
{
    int count;

    if (node == 0 || !node->used)
        return -1;
    if (len == 0)
        return 0;
    if (buf == 0 || node->write == 0)
        return -1;
    count = node->write(node->inode, node->size, buf, len);
    if (count > 0)
        ((struct vfs_node *)node)->size += (u32)count;
    return count;
}

int vfs_truncate_node(const struct vfs_node *node, u32 size)
{
    if (node == 0 || !node->used)
        return -1;
    if (node->truncate == 0 || size > node->size)
        return -1;
    return node->truncate(node->inode, size);
}

int vfs_set_size(u32 index, u32 size)
{
    if (index >= VFS_MAX_NODES || !nodes[index].used ||
        nodes[index].write == 0)
        return -1;
    nodes[index].size = size;
    return 0;
}

int vfs_unregister(const char *path)
{
    u32 i;

    if (path == 0)
        return -1;
    if (path[0] == '/')
        path++;
    for (i = 0; i < VFS_MAX_NODES; i++) {
        if (!nodes[i].used || !name_eq(nodes[i].name, path))
            continue;
        nodes[i].used = 0;
        nodes[i].name[0] = '\0';
        nodes[i].data = 0;
        nodes[i].size = 0;
        nodes[i].inode = 0;
        nodes[i].read = 0;
        nodes[i].write = 0;
        nodes[i].truncate = 0;
        return 0;
    }
    return -1;
}

int vfs_rename(const char *old_path, const char *new_path)
{
    u32 old_index = VFS_MAX_NODES;
    u32 i;
    u32 n = 0;

    if (old_path == 0 || new_path == 0)
        return -1;
    if (old_path[0] == '/')
        old_path++;
    if (new_path[0] == '/')
        new_path++;
    if (old_path[0] == '\0' || new_path[0] == '\0')
        return -1;
    while (new_path[n] != '\0') {
        if (n >= VFS_NAME_MAX - 1u)
            return -1;
        n++;
    }

    for (i = 0; i < VFS_MAX_NODES; i++) {
        if (nodes[i].used && name_eq(nodes[i].name, old_path)) {
            old_index = i;
            break;
        }
    }
    if (old_index == VFS_MAX_NODES)
        return -1;

    for (i = 0; i < VFS_MAX_NODES; i++) {
        if (!nodes[i].used || !name_eq(nodes[i].name, new_path))
            continue;
        return i == old_index ? 0 : -1;
    }

    for (i = 0; i < n; i++)
        nodes[old_index].name[i] = new_path[i];
    nodes[old_index].name[n] = '\0';
    return 0;
}

u32 vfs_capacity(void)
{
    return VFS_MAX_NODES;
}

int vfs_has_free_slot(void)
{
    u32 i;

    for (i = 0; i < VFS_MAX_NODES; i++) {
        if (!nodes[i].used)
            return 1;
    }
    return 0;
}
