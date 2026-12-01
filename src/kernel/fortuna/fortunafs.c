#include "fortunafs.h"

#include "block_cache.h"
#include "drivers/virtio_blk.h"
#include "vfs.h"

#define FFS_MAGIC 0x31534646u
#define FFS_VERSION 1u
#define FFS_BLOCK_SIZE 512u
#define FFS_INODE_SIZE 32u
#define FFS_INODES_PER_BLOCK 16u
#define FFS_DIR_ENTRY_SIZE 32u
#define FFS_NAME_MAX 24u
#define FFS_MODE_DIR 1u
#define FFS_MODE_FILE 2u
#define FFS_DIRECT_BLOCKS 4u
#define FFS_MAX_FILE_SIZE (FFS_DIRECT_BLOCKS * FFS_BLOCK_SIZE)

struct ffs_inode {
    u16 mode;
    u32 size;
    u32 blocks;
    u32 direct[FFS_DIRECT_BLOCKS];
};

static u8 sb_buf[FFS_BLOCK_SIZE] __attribute__((aligned(16)));
static u8 inode_buf[FFS_BLOCK_SIZE] __attribute__((aligned(16)));
static u8 dir_buf[FFS_BLOCK_SIZE] __attribute__((aligned(16)));
static u8 data_buf[FFS_BLOCK_SIZE] __attribute__((aligned(16)));

static u32 inode_start;
static u32 inode_count;
static u32 total_blocks;
static u32 data_start;
static u32 root_inode;
static int fs_mounted;

static u32 get32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) |
           ((u32)p[3] << 24);
}

static u16 get16(const u8 *p)
{
    return (u16)((u16)p[0] | ((u16)p[1] << 8));
}

static void put16(u8 *p, u16 value)
{
    p[0] = (u8)value;
    p[1] = (u8)(value >> 8);
}

static void put32(u8 *p, u32 value)
{
    p[0] = (u8)value;
    p[1] = (u8)(value >> 8);
    p[2] = (u8)(value >> 16);
    p[3] = (u8)(value >> 24);
}

static int save_inode(u32 ino, const struct ffs_inode *inode)
{
    u32 sector;
    u32 offset;
    u8 *p;
    u32 i;

    if (inode == 0 || ino >= inode_count)
        return -1;

    sector = inode_start + ino / FFS_INODES_PER_BLOCK;
    offset = (ino % FFS_INODES_PER_BLOCK) * FFS_INODE_SIZE;
    if (block_read(sector, inode_buf) != 0)
        return -2;

    p = inode_buf + offset;
    put16(p, inode->mode);
    put16(p + 2, 1);
    put32(p + 4, inode->size);
    put32(p + 8, inode->blocks);
    for (i = 0; i < FFS_DIRECT_BLOCKS; i++)
        put32(p + 12u + i * 4u, inode->direct[i]);
    if (block_write(sector, inode_buf) != 0)
        return -2;
    return 0;
}

static int load_inode(u32 ino, struct ffs_inode *out)
{
    u32 sector;
    u32 offset;
    const u8 *p;
    u32 i;

    if (out == 0 || ino >= inode_count)
        return -1;

    sector = inode_start + ino / FFS_INODES_PER_BLOCK;
    offset = (ino % FFS_INODES_PER_BLOCK) * FFS_INODE_SIZE;
    if (block_read(sector, inode_buf) != 0)
        return -2;

    p = inode_buf + offset;
    out->mode = get16(p);
    out->size = get32(p + 4);
    out->blocks = get32(p + 8);
    for (i = 0; i < FFS_DIRECT_BLOCKS; i++)
        out->direct[i] = get32(p + 12u + i * 4u);
    return 0;
}

static int inode_blocks_ok(const struct ffs_inode *inode)
{
    u32 i;
    u32 need;

    if (inode->size > FFS_MAX_FILE_SIZE || inode->blocks > FFS_DIRECT_BLOCKS)
        return 0;
    need = (inode->size + FFS_BLOCK_SIZE - 1u) / FFS_BLOCK_SIZE;
    if (need != inode->blocks)
        return 0;
    for (i = 0; i < inode->blocks; i++) {
        if (inode->direct[i] < data_start ||
            inode->direct[i] >= total_blocks)
            return 0;
    }
    return 1;
}

static int find_free_inode(void)
{
    struct ffs_inode inode;
    u32 ino;
    u32 i;

    for (ino = 1; ino < inode_count; ino++) {
        if (ino == root_inode)
            continue;
        if (load_inode(ino, &inode) != 0)
            return -1;
        if (inode.mode != 0 || inode.size != 0 || inode.blocks != 0)
            continue;
        for (i = 0; i < FFS_DIRECT_BLOCKS; i++) {
            if (inode.direct[i] != 0)
                break;
        }
        if (i == FFS_DIRECT_BLOCKS)
            return (int)ino;
    }
    return -1;
}

static int block_in_use(u32 block)
{
    struct ffs_inode inode;
    u32 ino;

    for (ino = 0; ino < inode_count; ino++) {
        u32 i;

        if (load_inode(ino, &inode) != 0)
            return 1;
        for (i = 0; i < FFS_DIRECT_BLOCKS; i++) {
            if (inode.direct[i] == block)
                return 1;
        }
    }
    return 0;
}

static int alloc_blocks(u32 *out, u32 count)
{
    u32 found = 0;
    u32 block;

    if (out == 0)
        return -1;
    for (block = data_start; block < total_blocks && found < count; block++) {
        u32 i;

        if (block_in_use(block))
            continue;
        for (i = 0; i < found; i++) {
            if (out[i] == block)
                break;
        }
        if (i != found)
            continue;
        out[found] = block;
        found++;
    }
    return found == count ? 0 : -1;
}

static int read_file(u32 ino, u32 offset, void *buf, u32 len)
{
    struct ffs_inode inode;
    u8 *out = (u8 *)buf;
    u32 done = 0;

    if (buf == 0)
        return -1;
    if (load_inode(ino, &inode) != 0 || inode.mode != FFS_MODE_FILE ||
        !inode_blocks_ok(&inode))
        return -1;
    if (offset >= inode.size)
        return 0;
    if (len > inode.size - offset)
        len = inode.size - offset;

    while (done < len) {
        u32 pos = offset + done;
        u32 block_index = pos / FFS_BLOCK_SIZE;
        u32 block_offset = pos % FFS_BLOCK_SIZE;
        u32 chunk = FFS_BLOCK_SIZE - block_offset;
        u32 i;

        if (block_index >= inode.blocks)
            return -1;
        if (chunk > len - done)
            chunk = len - done;
        if (block_read(inode.direct[block_index], data_buf) != 0)
            return -1;
        for (i = 0; i < chunk; i++)
            out[done + i] = data_buf[block_offset + i];
        done += chunk;
    }
    return (int)done;
}

static int write_file(u32 ino, u32 offset, const void *buf, u32 len)
{
    struct ffs_inode inode;
    const u8 *in = (const u8 *)buf;
    u32 done = 0;
    u32 old_blocks;
    u32 new_size;
    u32 needed;
    int extend;

    if (len == 0)
        return 0;
    if (buf == 0)
        return -1;
    if (load_inode(ino, &inode) != 0 || inode.mode != FFS_MODE_FILE ||
        !inode_blocks_ok(&inode))
        return -1;
    if (offset > inode.size)
        return -1;
    if (offset < inode.size && len > inode.size - offset)
        return -1;
    if (len > FFS_MAX_FILE_SIZE - offset)
        return -1;

    extend = offset == inode.size;
    old_blocks = inode.blocks;
    new_size = extend ? offset + len : inode.size;
    needed = (new_size + FFS_BLOCK_SIZE - 1u) / FFS_BLOCK_SIZE;
    if (needed > FFS_DIRECT_BLOCKS)
        return -1;

    if (needed > old_blocks) {
        if (alloc_blocks(&inode.direct[old_blocks], needed - old_blocks) != 0)
            return -1;
    }
    inode.blocks = needed;

    while (done < len) {
        u32 pos = offset + done;
        u32 block_index = pos / FFS_BLOCK_SIZE;
        u32 block_offset = pos % FFS_BLOCK_SIZE;
        u32 chunk = FFS_BLOCK_SIZE - block_offset;
        u32 i;

        if (block_index >= inode.blocks)
            return -1;
        if (chunk > len - done)
            chunk = len - done;

        if (extend && block_index >= old_blocks) {
            for (i = 0; i < FFS_BLOCK_SIZE; i++)
                data_buf[i] = 0;
        } else {
            if (block_read(inode.direct[block_index], data_buf) != 0)
                return -1;
        }
        for (i = 0; i < chunk; i++)
            data_buf[block_offset + i] = in[done + i];
        if (extend && done + chunk == len) {
            for (i = block_offset + chunk; i < FFS_BLOCK_SIZE; i++)
                data_buf[i] = 0;
        }
        if (block_write(inode.direct[block_index], data_buf) != 0)
            return -1;
        done += chunk;
    }

    if (extend) {
        inode.size = new_size;
        if (save_inode(ino, &inode) != 0)
            return -1;
    }
    return (int)done;
}

static int truncate_file(u32 ino, u32 size)
{
    struct ffs_inode inode;
    u32 needed;
    u32 i;

    if (load_inode(ino, &inode) != 0 || inode.mode != FFS_MODE_FILE ||
        !inode_blocks_ok(&inode))
        return -1;
    if (size > inode.size)
        return -1;
    if (size == inode.size)
        return 0;

    needed = (size + FFS_BLOCK_SIZE - 1u) / FFS_BLOCK_SIZE;
    inode.size = size;
    inode.blocks = needed;
    for (i = needed; i < FFS_DIRECT_BLOCKS; i++)
        inode.direct[i] = 0;
    if (save_inode(ino, &inode) != 0)
        return -1;
    return 0;
}

static int build_path(const char *prefix, const char *name, char *out)
{
    u32 n = 0;
    u32 i = 0;

    if (prefix == 0 || name == 0 || out == 0)
        return -1;
    if (prefix[0] == '/')
        prefix++;

    while (prefix[n] != '\0') {
        if (n >= VFS_NAME_MAX - 1u)
            return -1;
        out[n] = prefix[n];
        n++;
    }
    while (n != 0 && out[n - 1u] == '/')
        n--;
    if (n != 0) {
        if (n >= VFS_NAME_MAX - 1u)
            return -1;
        out[n++] = '/';
    }
    while (name[i] != '\0') {
        if (n + i >= VFS_NAME_MAX - 1u)
            return -1;
        out[n + i] = name[i];
        i++;
    }
    out[n + i] = '\0';
    return (int)(n + i);
}

static int parse_disk_name(const char *path, char *name)
{
    const char *p = path;
    u32 n = 0;

    if (path == 0 || name == 0)
        return -1;
    if (*p == '/')
        p++;
    if (p[0] != 'd' || p[1] != 'i' || p[2] != 's' || p[3] != 'k' ||
        p[4] != '/')
        return -1;
    p += 5;
    while (p[n] != '\0') {
        if (p[n] == '/' || n >= FFS_NAME_MAX - 1u)
            return -1;
        name[n] = p[n];
        n++;
    }
    if (n == 0)
        return -1;
    name[n] = '\0';
    return 0;
}

static int dir_has_name(const u8 *entry, const char *name, u32 name_len)
{
    u32 i;

    if (get16(entry + 4) != (u16)name_len)
        return 0;
    for (i = 0; i < name_len; i++) {
        if (entry[8u + i] != (u8)name[i])
            return 0;
    }
    return 1;
}

static int name_equal(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int create_file(const char *path)
{
    char name[FFS_NAME_MAX];
    char vpath[VFS_NAME_MAX];
    struct ffs_inode root;
    struct ffs_inode inode;
    u32 name_len;
    u32 offset;
    u32 i;
    int ino;

    if (!fs_mounted || parse_disk_name(path, name) != 0)
        return -1;
    if (build_path("disk", name, vpath) < 0 || vfs_lookup(vpath) != 0 ||
        !vfs_has_free_slot())
        return -1;

    if (load_inode(root_inode, &root) != 0 || root.mode != FFS_MODE_DIR ||
        root.blocks != 1 || root.direct[0] < data_start ||
        root.direct[0] >= total_blocks)
        return -1;
    if (root.size > FFS_BLOCK_SIZE - FFS_DIR_ENTRY_SIZE)
        return -1;
    if (block_read(root.direct[0], dir_buf) != 0)
        return -2;

    name_len = 0;
    while (name[name_len] != '\0')
        name_len++;
    for (offset = 0; offset < root.size; offset += FFS_DIR_ENTRY_SIZE) {
        if (get32(dir_buf + offset) != 0 &&
            dir_has_name(dir_buf + offset, name, name_len))
            return -1;
    }

    ino = find_free_inode();
    if (ino < 0)
        return -1;

    inode.mode = FFS_MODE_FILE;
    inode.size = 0;
    inode.blocks = 0;
    for (i = 0; i < FFS_DIRECT_BLOCKS; i++)
        inode.direct[i] = 0;
    if (save_inode((u32)ino, &inode) != 0)
        return -2;

    put32(dir_buf + root.size, (u32)ino);
    put16(dir_buf + root.size + 4u, (u16)name_len);
    for (i = 0; i < name_len; i++)
        dir_buf[root.size + 8u + i] = (u8)name[i];
    if (block_write(root.direct[0], dir_buf) != 0)
        return -2;

    root.size += FFS_DIR_ENTRY_SIZE;
    if (save_inode(root_inode, &root) != 0)
        return -2;

    if (vfs_register_file(vpath, 0, (u32)ino, read_file, write_file,
                          truncate_file) != 0)
        return -4;
    return 0;
}

static int rename_file(const char *old_path, const char *new_path)
{
    char old_name[FFS_NAME_MAX];
    char new_name[FFS_NAME_MAX];
    char old_vpath[VFS_NAME_MAX];
    char new_vpath[VFS_NAME_MAX];
    struct ffs_inode root;
    struct ffs_inode inode;
    const struct vfs_node *vn;
    u32 old_len = 0;
    u32 new_len = 0;
    u32 offset = 0;
    u32 ino = 0;
    u32 i;

    if (!fs_mounted || parse_disk_name(old_path, old_name) != 0 ||
        parse_disk_name(new_path, new_name) != 0)
        return -1;
    if (build_path("disk", old_name, old_vpath) < 0 ||
        build_path("disk", new_name, new_vpath) < 0)
        return -1;
    vn = vfs_lookup(old_vpath);
    if (vn == 0 || vn->write == 0)
        return -1;
    if (name_equal(old_name, new_name))
        return 0;
    if (vfs_lookup(new_vpath) != 0)
        return -1;

    while (old_name[old_len] != '\0')
        old_len++;
    while (new_name[new_len] != '\0')
        new_len++;

    if (load_inode(root_inode, &root) != 0 || root.mode != FFS_MODE_DIR ||
        root.blocks != 1 || root.direct[0] < data_start ||
        root.direct[0] >= total_blocks ||
        root.size > FFS_BLOCK_SIZE ||
        root.size % FFS_DIR_ENTRY_SIZE != 0)
        return -1;
    if (block_read(root.direct[0], dir_buf) != 0)
        return -2;

    for (offset = 0; offset < root.size; offset += FFS_DIR_ENTRY_SIZE) {
        if (get32(dir_buf + offset) != 0 &&
            dir_has_name(dir_buf + offset, old_name, old_len)) {
            ino = get32(dir_buf + offset);
            break;
        }
    }
    if (ino == 0 || ino >= inode_count)
        return -1;
    if (load_inode(ino, &inode) != 0 || inode.mode != FFS_MODE_FILE ||
        inode.blocks > FFS_DIRECT_BLOCKS)
        return -1;
    for (i = 0; i < root.size; i += FFS_DIR_ENTRY_SIZE) {
        if (get32(dir_buf + i) != 0 &&
            dir_has_name(dir_buf + i, new_name, new_len))
            return -1;
    }

    if (vfs_rename(old_vpath, new_vpath) != 0)
        return -1;
    for (i = 0; i < FFS_NAME_MAX; i++)
        dir_buf[offset + 8u + i] = 0;
    put16(dir_buf + offset + 4u, (u16)new_len);
    for (i = 0; i < new_len; i++)
        dir_buf[offset + 8u + i] = (u8)new_name[i];
    if (block_write(root.direct[0], dir_buf) != 0) {
        (void)vfs_rename(new_vpath, old_vpath);
        return -2;
    }
    return 0;
}

static int remove_file(const char *path)
{
    char name[FFS_NAME_MAX];
    char vpath[VFS_NAME_MAX];
    struct ffs_inode root;
    struct ffs_inode inode;
    const struct vfs_node *vn;
    u32 name_len;
    u32 offset;
    u32 ino = 0;
    u32 i;
    u32 j;

    if (!fs_mounted || parse_disk_name(path, name) != 0)
        return -1;
    if (build_path("disk", name, vpath) < 0)
        return -1;
    vn = vfs_lookup(vpath);
    if (vn == 0 || vn->write == 0)
        return -1;

    if (load_inode(root_inode, &root) != 0 || root.mode != FFS_MODE_DIR ||
        root.blocks != 1 || root.direct[0] < data_start ||
        root.direct[0] >= total_blocks ||
        root.size > FFS_BLOCK_SIZE ||
        root.size % FFS_DIR_ENTRY_SIZE != 0)
        return -1;
    if (block_read(root.direct[0], dir_buf) != 0)
        return -2;

    name_len = 0;
    while (name[name_len] != '\0')
        name_len++;
    for (offset = 0; offset < root.size; offset += FFS_DIR_ENTRY_SIZE) {
        if (get32(dir_buf + offset) != 0 &&
            dir_has_name(dir_buf + offset, name, name_len)) {
            ino = get32(dir_buf + offset);
            break;
        }
    }
    if (ino == 0 || ino >= inode_count)
        return -1;
    if (load_inode(ino, &inode) != 0 || inode.mode != FFS_MODE_FILE ||
        inode.blocks > FFS_DIRECT_BLOCKS)
        return -1;

    for (i = offset; i + FFS_DIR_ENTRY_SIZE < root.size; i++) {
        for (j = 0; j < FFS_DIR_ENTRY_SIZE; j++)
            dir_buf[i + j] = dir_buf[i + FFS_DIR_ENTRY_SIZE + j];
    }
    for (j = 0; j < FFS_DIR_ENTRY_SIZE; j++)
        dir_buf[root.size - FFS_DIR_ENTRY_SIZE + j] = 0;
    root.size -= FFS_DIR_ENTRY_SIZE;
    if (block_write(root.direct[0], dir_buf) != 0 ||
        save_inode(root_inode, &root) != 0)
        return -2;

    inode.mode = 0;
    inode.size = 0;
    inode.blocks = 0;
    for (i = 0; i < FFS_DIRECT_BLOCKS; i++)
        inode.direct[i] = 0;
    if (save_inode(ino, &inode) != 0)
        return -2;

    return vfs_unregister(vpath);
}

int fortunafs_remove(const char *path)
{
    return remove_file(path);
}

int fortunafs_rename(const char *old_path, const char *new_path)
{
    return rename_file(old_path, new_path);
}

int fortunafs_create(const char *path)
{
    return create_file(path);
}

int fortunafs_mount(const char *prefix)
{
    struct ffs_inode root;
    u32 root_ino;
    u32 inode_blocks;
    u32 offset;
    u32 mounted = 0;

    root_inode = 0;
    fs_mounted = 0;
    if (prefix == 0)
        return -1;
    if (block_read(0, sb_buf) != 0)
        return -2;

    if (get32(sb_buf) != FFS_MAGIC || get32(sb_buf + 4) != FFS_VERSION ||
        get32(sb_buf + 8) != FFS_BLOCK_SIZE)
        return -1;

    total_blocks = get32(sb_buf + 12);
    inode_start = get32(sb_buf + 16);
    inode_blocks = get32(sb_buf + 20);
    inode_count = get32(sb_buf + 24);
    root_ino = get32(sb_buf + 28);
    data_start = get32(sb_buf + 32);

    if (total_blocks == 0 || total_blocks > (u32)virtio_blk_capacity() ||
        inode_start == 0 || inode_blocks == 0 ||
        inode_count == 0 || inode_count > inode_blocks * FFS_INODES_PER_BLOCK ||
        inode_start + inode_blocks > total_blocks ||
        data_start < inode_start + inode_blocks || data_start >= total_blocks ||
        root_ino >= inode_count)
        return -1;

    root_inode = root_ino;
    if (load_inode(root_ino, &root) != 0 || root.mode != FFS_MODE_DIR ||
        root.size > FFS_BLOCK_SIZE || root.size % FFS_DIR_ENTRY_SIZE != 0 ||
        root.blocks != 1 || root.direct[0] < data_start ||
        root.direct[0] >= total_blocks)
        return -3;
    if (block_read(root.direct[0], dir_buf) != 0)
        return -2;

    for (offset = 0; offset < root.size; offset += FFS_DIR_ENTRY_SIZE) {
        u32 ino = get32(dir_buf + offset);
        u32 name_len = get16(dir_buf + offset + 4u);
        char name[FFS_NAME_MAX];
        char path[VFS_NAME_MAX];
        struct ffs_inode inode;
        u32 i;

        if (ino == 0)
            continue;
        if (name_len == 0 || name_len >= FFS_NAME_MAX)
            return -3;
        for (i = 0; i < name_len; i++)
            name[i] = (char)dir_buf[offset + 8u + i];
        name[name_len] = '\0';

        if (load_inode(ino, &inode) != 0 || inode.mode != FFS_MODE_FILE ||
            !inode_blocks_ok(&inode))
            return -3;
        if (build_path(prefix, name, path) < 0)
            return -3;
        if (vfs_register_file(path, inode.size, ino, read_file,
                              write_file, truncate_file) != 0)
            return -4;
        mounted++;
    }

    fs_mounted = 1;
    return (int)mounted;
}
