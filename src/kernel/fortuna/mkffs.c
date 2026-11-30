#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define FFS_MAGIC 0x31534646u
#define FFS_VERSION 1u
#define FFS_BLOCK_SIZE 512u
#define FFS_INODE_SIZE 32u
#define FFS_INODES_PER_BLOCK 16u
#define FFS_DIR_ENTRY_SIZE 32u
#define FFS_NAME_MAX 24u
#define FFS_MODE_DIR 1u
#define FFS_MODE_FILE 2u
#define DISK_BLOCKS 2048u

static unsigned char image[DISK_BLOCKS * FFS_BLOCK_SIZE];

static void put32(unsigned char *p, uint32_t value)
{
    p[0] = (unsigned char)(value & 0xffu);
    p[1] = (unsigned char)((value >> 8) & 0xffu);
    p[2] = (unsigned char)((value >> 16) & 0xffu);
    p[3] = (unsigned char)((value >> 24) & 0xffu);
}

static void put16(unsigned char *p, uint16_t value)
{
    p[0] = (unsigned char)(value & 0xffu);
    p[1] = (unsigned char)((value >> 8) & 0xffu);
}

static void write_inode(unsigned char *table, uint32_t ino, uint16_t mode,
                        uint32_t size, uint32_t blocks, const uint32_t *direct)
{
    unsigned char *p = table + ino * FFS_INODE_SIZE;
    uint32_t i;

    put16(p, mode);
    put16(p + 2, 1);
    put32(p + 4, size);
    put32(p + 8, blocks);
    for (i = 0; i < 4u; i++)
        put32(p + 12u + i * 4u, direct[i]);
}

static uint32_t build_hello(unsigned char *buf, uint32_t cap)
{
    static const char *lines[] = {
        "Fortuna persistent hello\n",
        "This file is read from virtio-blk.\n",
        "It is not embedded in kernel .rodata.\n",
        "The filesystem maps it through inode 2.\n",
    };
    uint32_t n = 0;
    uint32_t i;

    for (i = 0; n < cap; i++) {
        const char *line = lines[i % (sizeof(lines) / sizeof(lines[0]))];
        uint32_t len = (uint32_t)strlen(line);

        if (n + len > cap)
            break;
        memcpy(buf + n, line, len);
        n += len;
    }
    return n;
}

static uint32_t build_long(unsigned char *buf, uint32_t cap)
{
    uint32_t n = 0;
    uint32_t i;

    for (i = 0; i < 100u; i++) {
        char line[64];
        int len = snprintf(line, sizeof(line),
                           "long file line %03u: block mapping works\n", i);

        if (len < 0 || (uint32_t)len > cap - n)
            break;
        memcpy(buf + n, line, (uint32_t)len);
        n += (uint32_t)len;
    }
    return n;
}

static uint32_t build_readme(unsigned char *buf, uint32_t cap)
{
    static const char *text =
        "FortunaFS v1 read-only image.\n"
        "superblock: sector 0\n"
        "inode table: sector 1\n"
        "root directory and file data: after that\n"
        "Files are read one 512-byte sector at a time.\n";
    uint32_t n = 0;
    uint32_t len = (uint32_t)strlen(text);

    while (n + len <= cap) {
        memcpy(buf + n, text, len);
        n += len;
    }
    return n;
}

static uint32_t build_scratch(unsigned char *buf, uint32_t cap)
{
    static const char *text = "scratch: initial\n";
    uint32_t len = (uint32_t)strlen(text);
    uint32_t n;

    memcpy(buf, text, len);
    for (n = len; n < cap; n++)
        buf[n] = ' ';
    return cap;
}

static void write_data(unsigned char *disk, uint32_t first_block,
                       const unsigned char *buf, uint32_t size)
{
    memcpy(disk + first_block * FFS_BLOCK_SIZE, buf, size);
}

int main(int argc, char **argv)
{
    unsigned char *sb = image;
    unsigned char *inode_table = image + FFS_BLOCK_SIZE;
    unsigned char hello[1024];
    unsigned char long_file[1536];
    unsigned char readme[512];
    unsigned char scratch[128];
    uint32_t hello_size;
    uint32_t long_size;
    uint32_t readme_size;
    uint32_t scratch_size;
    uint32_t root_block = 2;
    uint32_t hello_block;
    uint32_t long_block;
    uint32_t readme_block;
    uint32_t scratch_block;
    uint32_t hello_blocks;
    uint32_t long_blocks;
    uint32_t readme_blocks;
    uint32_t scratch_blocks;
    uint32_t direct[4];
    unsigned char *dir;
    FILE *file;

    if (argc != 2) {
        fprintf(stderr, "usage: mkffs <disk.img>\n");
        return 1;
    }

    memset(image, 0, sizeof(image));
    hello_size = build_hello(hello, sizeof(hello));
    long_size = build_long(long_file, sizeof(long_file));
    readme_size = build_readme(readme, sizeof(readme));
    scratch_size = build_scratch(scratch, sizeof(scratch));
    if (hello_size == 0 || long_size == 0 || readme_size == 0 ||
        scratch_size == 0) {
        fprintf(stderr, "mkffs: empty content\n");
        return 1;
    }

    hello_blocks = (hello_size + FFS_BLOCK_SIZE - 1u) / FFS_BLOCK_SIZE;
    long_blocks = (long_size + FFS_BLOCK_SIZE - 1u) / FFS_BLOCK_SIZE;
    readme_blocks = (readme_size + FFS_BLOCK_SIZE - 1u) / FFS_BLOCK_SIZE;
    scratch_blocks = (scratch_size + FFS_BLOCK_SIZE - 1u) / FFS_BLOCK_SIZE;
    hello_block = root_block + 1u;
    long_block = hello_block + hello_blocks;
    readme_block = long_block + long_blocks;
    scratch_block = readme_block + readme_blocks;
    if (scratch_block + scratch_blocks > DISK_BLOCKS) {
        fprintf(stderr, "mkffs: content does not fit\n");
        return 1;
    }

    put32(sb, FFS_MAGIC);
    put32(sb + 4, FFS_VERSION);
    put32(sb + 8, FFS_BLOCK_SIZE);
    put32(sb + 12, DISK_BLOCKS);
    put32(sb + 16, 1);
    put32(sb + 20, 1);
    put32(sb + 24, FFS_INODES_PER_BLOCK);
    put32(sb + 28, 1);
    put32(sb + 32, root_block);

    direct[0] = root_block;
    direct[1] = 0;
    direct[2] = 0;
    direct[3] = 0;
    write_inode(inode_table, 1, FFS_MODE_DIR, 4u * FFS_DIR_ENTRY_SIZE, 1,
                direct);

    direct[0] = hello_block;
    direct[1] = hello_blocks > 1u ? hello_block + 1u : 0;
    direct[2] = 0;
    direct[3] = 0;
    write_inode(inode_table, 2, FFS_MODE_FILE, hello_size, hello_blocks, direct);

    direct[0] = long_block;
    direct[1] = long_blocks > 1u ? long_block + 1u : 0;
    direct[2] = long_blocks > 2u ? long_block + 2u : 0;
    direct[3] = 0;
    write_inode(inode_table, 3, FFS_MODE_FILE, long_size, long_blocks, direct);

    direct[0] = readme_block;
    direct[1] = readme_blocks > 1u ? readme_block + 1u : 0;
    direct[2] = 0;
    direct[3] = 0;
    write_inode(inode_table, 4, FFS_MODE_FILE, readme_size, readme_blocks,
                direct);

    direct[0] = scratch_block;
    direct[1] = 0;
    direct[2] = 0;
    direct[3] = 0;
    write_inode(inode_table, 5, FFS_MODE_FILE, scratch_size, scratch_blocks,
                direct);

    dir = image + root_block * FFS_BLOCK_SIZE;
    put32(dir, 2);
    put16(dir + 4, (uint16_t)strlen("hello.txt"));
    memcpy(dir + 8, "hello.txt", strlen("hello.txt"));
    put32(dir + FFS_DIR_ENTRY_SIZE, 3);
    put16(dir + FFS_DIR_ENTRY_SIZE + 4, (uint16_t)strlen("long.txt"));
    memcpy(dir + FFS_DIR_ENTRY_SIZE + 8, "long.txt", strlen("long.txt"));
    put32(dir + 2u * FFS_DIR_ENTRY_SIZE, 4);
    put16(dir + 2u * FFS_DIR_ENTRY_SIZE + 4, (uint16_t)strlen("README"));
    memcpy(dir + 2u * FFS_DIR_ENTRY_SIZE + 8, "README", strlen("README"));
    put32(dir + 3u * FFS_DIR_ENTRY_SIZE, 5);
    put16(dir + 3u * FFS_DIR_ENTRY_SIZE + 4, (uint16_t)strlen("scratch.txt"));
    memcpy(dir + 3u * FFS_DIR_ENTRY_SIZE + 8, "scratch.txt",
           strlen("scratch.txt"));

    write_data(image, hello_block, hello, hello_size);
    write_data(image, long_block, long_file, long_size);
    write_data(image, readme_block, readme, readme_size);
    write_data(image, scratch_block, scratch, scratch_size);

    file = fopen(argv[1], "wb");
    if (file == NULL) {
        fprintf(stderr, "mkffs: cannot open %s\n", argv[1]);
        return 1;
    }
    if (fwrite(image, sizeof(image), 1, file) != 1) {
        fprintf(stderr, "mkffs: write failed\n");
        fclose(file);
        return 1;
    }
    fclose(file);
    return 0;
}
