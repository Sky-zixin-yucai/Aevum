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

static u32 get32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) |
           ((u32)p[3] << 24);
}

static u16 get16(const u8 *p)
{
    return (u16)((u16)p[0] | ((u16)p[1] << 8));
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

    if (len == 0)
        return 0;
    if (buf == 0)
        return -1;
    if (load_inode(ino, &inode) != 0 || inode.mode != FFS_MODE_FILE ||
        !inode_blocks_ok(&inode))
        return -1;
    if (offset > inode.size || len > inode.size - offset)
        return -1;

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
            data_buf[block_offset + i] = in[done + i];
        if (block_write(inode.direct[block_index], data_buf) != 0)
            return -1;
        done += chunk;
    }
    return (int)done;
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

int fortunafs_mount(const char *prefix)
{
    struct ffs_inode root;
    u32 root_ino;
    u32 inode_blocks;
    u32 offset;
    u32 mounted = 0;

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
                              write_file) != 0)
            return -4;
        mounted++;
    }

    return (int)mounted;
}
