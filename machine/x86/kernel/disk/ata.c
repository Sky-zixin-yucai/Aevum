#include "kernel/disk.h"
#include "kernel/virtio_blk.h"
#include "arch/x86/io.h"

/*
 * ATA PIO 只读探测。
 *
 * 为什么走 PIO 而不是 DMA/AHCI：这里只需要读前几百个扇区，PIO 不用建描述符表、
 * 不碰 IRQ，几行端口读写就能跑；QEMU 的 IDE 通道完全支持。真机上要更快再换。
 *
 * 边界：只读（0x20 READ SECTORS），不写、不 IDENTIFY 之外的命令、不做 LBA48。
 * 超过 128GB 的盘按 LBA28 会截断，这里只用它读分区表与分区头，够用。
 */

#define ATA_PRIMARY    0x1F0
#define ATA_SECONDARY  0x170

#define ATA_REG_DATA   0
#define ATA_REG_ERR    1
#define ATA_REG_COUNT  2
#define ATA_REG_LBA0   3
#define ATA_REG_LBA1   4
#define ATA_REG_LBA2   5
#define ATA_REG_DEV    6
#define ATA_REG_CMD    7

#define ST_ERR   0x01
#define ST_DRQ   0x08
#define ST_DF    0x20
#define ST_DRDY  0x40
#define ST_BSY   0x80

static u8  sec_buf[512];
static u16 id_buf[256];
static u8  cur_slave;
static u16 cur_io;
static u8  cur_wide;   /* 当前盘支持 LBA48 */
static u8  cur_src;    /* 当前盘的来源：DISK_SRC_ATA / DISK_SRC_VIRTIO */

static int mem_eq(const u8 *a, const char *b, int n)
{
    int i;
    for (i = 0; i < n; i++)
        if ((char)a[i] != b[i]) return 0;
    return 1;
}

static u32 le32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static u32 le64_lo(const u8 *p)
{
    return le32(p);
}

static void ata_pause(u16 io)
{
    int i;
    for (i = 0; i < 4; i++) (void)port_inb(io + ATA_REG_CMD);
}

/* 等 BSY 落下并且等到 want 位；bad 位一出现就算失败。 */
static int ata_wait(u16 io, u8 want, u32 spins)
{
    u8 st;
    while (spins--) {
        st = port_inb(io + ATA_REG_CMD);
        if (st & (ST_ERR | ST_DF)) return -1;
        if (!(st & ST_BSY) && (st & want)) return 0;
    }
    return -2;
}

static int ata_select(u16 io, u8 slave)
{
    port_outb(io + ATA_REG_DEV, (u8)(0xA0 | (slave ? 0x10 : 0x00)));
    ata_pause(io);
    return ata_wait(io, ST_DRDY, 200000);
}

static int ata_identify(u16 io, u8 slave)
{
    if (ata_select(io, slave)) return -1;
    port_outb(io + ATA_REG_COUNT, 0);
    port_outb(io + ATA_REG_LBA0, 0);
    port_outb(io + ATA_REG_LBA1, 0);
    port_outb(io + ATA_REG_LBA2, 0);
    port_outb(io + ATA_REG_CMD, 0xEC);
    if (ata_wait(io, ST_DRQ, 1000000)) return -2;
    port_insw(io + ATA_REG_DATA, id_buf, 256);
    return 0;
}

/* 读一个扇区。42 亿以上扇区（2TiB 以上）直接失败，不去猜。
 * 盘报支持 LBA48 就走 0x24（READ SECTORS EXT），否则退回 0x20。
 * 扩展分区的 EBR、大容量盘的分区起点常常在 128GiB 之后，没有 48 位读就摸不到。 */
static int ata_read_sector(u16 io, u8 slave, u32 lba)
{
    if (ata_select(io, slave)) return -1;

    if (cur_wide) {
        port_outb(io + ATA_REG_COUNT, 0);
        port_outb(io + ATA_REG_LBA0, (u8)((lba >> 24) & 0xFF));
        port_outb(io + ATA_REG_LBA1, 0);
        port_outb(io + ATA_REG_LBA2, 0);
        port_outb(io + ATA_REG_COUNT, 1);
        port_outb(io + ATA_REG_LBA0, (u8)(lba & 0xFF));
        port_outb(io + ATA_REG_LBA1, (u8)((lba >> 8) & 0xFF));
        port_outb(io + ATA_REG_LBA2, (u8)((lba >> 16) & 0xFF));
        port_outb(io + ATA_REG_DEV, (u8)(0x40 | (slave ? 0x10 : 0)));
        port_outb(io + ATA_REG_CMD, 0x24);
    } else {
        if (lba > 0x0FFFFFFFu) return -3;
        port_outb(io + ATA_REG_COUNT, 1);
        port_outb(io + ATA_REG_LBA0, (u8)(lba & 0xFF));
        port_outb(io + ATA_REG_LBA1, (u8)((lba >> 8) & 0xFF));
        port_outb(io + ATA_REG_LBA2, (u8)((lba >> 16) & 0xFF));
        port_outb(io + ATA_REG_DEV, (u8)(0xE0 | (slave ? 0x10 : 0) | ((lba >> 24) & 0x0F)));
        port_outb(io + ATA_REG_CMD, 0x20);
    }
    if (ata_wait(io, ST_DRQ, 2000000)) return -2;
    port_insw(io + ATA_REG_DATA, (u16 *)sec_buf, 256);
    return 0;
}

static void copy_str(char *dst, const char *src, int max)
{
    int i = 0;
    while (i < max - 1 && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

/* 当前盘的统一读取入口。
 * 分区解析、文件系统签名识别都不关心盘挂在哪条总线上，
 * 只把"第几个扇区"交给这里，由 cur_src 决定落到 ATA PIO 还是 virtio 队列。 */
static int blk_read(u32 lba)
{
    if (cur_src == DISK_SRC_VIRTIO)
        return virtio_blk_read(lba, sec_buf);
    return ata_read_sector(cur_io, cur_slave, lba);
}

static const char *fs_of_part(u32 lba)
{
    if (blk_read(lba) == 0) {
        if (mem_eq(sec_buf + 3, "NTFS    ", 8)) return "NTFS";
        if (mem_eq(sec_buf + 3, "EXFAT   ", 8)) return "exFAT";
        if (mem_eq(sec_buf + 0x52, "FAT32", 5)) return "FAT32";
        if (mem_eq(sec_buf + 0x36, "FAT", 3)) return "FAT";
        if (mem_eq(sec_buf, "XFSB", 4)) return "XFS";
    }
    /* swap：魔数 "SWAPSPACE2" 在 4096 字节页的最后 10 字节，
     * 即第 8 个扇区(lba+7)的偏移 502。 */
    if (blk_read(lba + 7) == 0) {
        if (mem_eq(sec_buf + 502, "SWAPSPACE2", 10)) return "swap";
    }
    /* ext2/3/4：超级块在分区起始 +1024，magic 0xEF53 在 +56 */
    if (blk_read(lba + 2) == 0) {
        if (sec_buf[0x38] == 0x53 && sec_buf[0x39] == 0xEF) return "ext2/3/4";
    }
    /* ISO9660：卷描述符在第 16 扇区，偏移 1 是 "CD001" */
    if (blk_read(lba + 16) == 0) {
        if (mem_eq(sec_buf + 1, "CD001", 5)) return "ISO9660";
    }
    return "unknown";
}

static u8 mbr_kind(u8 type)
{
    if (type == 0xEF) return DISK_KIND_ESP;
    if (type == 0x83) return DISK_KIND_LINUX;
    if (type == 0x8E) return DISK_KIND_LVM;
    if (type == 0xFD) return DISK_KIND_RAID;
    if (type == 0x82) return DISK_KIND_SWAP;
    return DISK_KIND_OTHER;
}

static u8 guid_kind(const u8 *g)
{
    /* ESP  C12A7328-F81F-11D2-BA4B-00A0C93EC93B */
    static const u8 esp[16] = {
        0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
        0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B
    };
    /* Linux filesystem 0FC63DAF-8483-4772-8E79-3D69D8477DE4 */
    static const u8 lx[16] = {
        0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47,
        0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4
    };
    /* Linux LVM E6D6D379-F507-44C2-A23C-238F2A3DF928 */
    static const u8 lvm[16] = {
        0x79, 0xD3, 0xD6, 0xE6, 0x07, 0xF5, 0xC2, 0x44,
        0xA2, 0x3C, 0x23, 0x8F, 0x28, 0x3D, 0xF9, 0x28
    };
    int i, all_zero = 1;

    for (i = 0; i < 16; i++) if (g[i]) { all_zero = 0; break; }
    if (all_zero) return DISK_KIND_UNKNOWN;

    for (i = 0; i < 16; i++) if (g[i] != esp[i]) break;
    if (i == 16) return DISK_KIND_ESP;
    for (i = 0; i < 16; i++) if (g[i] != lx[i]) break;
    if (i == 16) return DISK_KIND_LINUX;
    for (i = 0; i < 16; i++) if (g[i] != lvm[i]) break;
    if (i == 16) return DISK_KIND_LVM;
    return DISK_KIND_OTHER;
}

/* 扩展分区：主表里 0x05/0x0F/0x85 只是一层壳，真正的逻辑分区挂在 EBR 链上。
 * 第一个 EBR 的首表项相对"扩展分区起点"，后续 EBR 的首表项相对"该 EBR 自己"，
 * 下一跳则一律相对扩展分区起点。 */
static void parse_ext(struct disk_info *d, u32 ext_lba)
{
    u32 ebr = ext_lba;
    int n;

    for (n = 0; n < 8 && d->parts < DISK_MAX_PARTS; n++) {
        const u8 *e;
        u32 base, rel;

        if (blk_read(ebr)) return;
        e = sec_buf + 446;
        if (e[4] == 0) return;              /* 链断 */

        base = (n == 0) ? ext_lba : ebr;
        rel = le32(e + 8);
        d->part[d->parts].type = e[4];
        d->part[d->parts].active = (e[0] == 0x80) ? 1 : 0;
        d->part[d->parts].lba = base + rel;
        d->part[d->parts].sectors = le32(e + 12);
        d->part[d->parts].kind = mbr_kind(e[4]);
        d->parts++;

        e += 16;                            /* 第二项指向下一个 EBR */
        if (e[4] == 0) return;
        ebr = ext_lba + le32(e + 8);
    }
}

static void parse_mbr(struct disk_info *d)
{
    int i;
    int gpt_hint = 0;
    u32 ext = 0;

    for (i = 0; i < 4; i++) {
        const u8 *e = sec_buf + 446 + 16 * i;
        if (e[4] == 0xEE) gpt_hint = 1;
    }

    if (gpt_hint && blk_read(1) == 0 &&
        mem_eq(sec_buf, "EFI PART", 8)) {
        u32 ent_lba = le32(sec_buf + 72);
        u32 ent_lo  = le32(sec_buf + 80);
        u32 ent_sz  = le32(sec_buf + 84);
        u32 can = (u32)DISK_MAX_PARTS;
        u32 i2;
        u32 loaded = 0xFFFFFFFFu;

        if (ent_sz < 128) ent_sz = 128;
        if (can > ent_lo) can = ent_lo;

        d->table = DISK_TABLE_GPT;
        for (i2 = 0; i2 < can; i2++) {
            u32 off = i2 * ent_sz;          /* 表项在表里的字节偏移 */
            u32 sec = ent_lba + off / 512u; /* 落在哪一扇区 */
            const u8 *e;
            u8 kind;

            if (sec != loaded) {
                if (ata_read_sector(cur_io, cur_slave, sec)) break;
                loaded = sec;
            }
            e = sec_buf + (off % 512u);
            kind = guid_kind(e);
            if (kind == DISK_KIND_UNKNOWN) continue;
            d->part[d->parts].kind = kind;
            d->part[d->parts].lba = le64_lo(e + 32);
            d->part[d->parts].sectors = le64_lo(e + 40) - le64_lo(e + 32) + 1;
            d->part[d->parts].type = 0;
            d->part[d->parts].active = 0;
            d->parts++;
        }
        return;
    }

    d->table = DISK_TABLE_MBR;
    for (i = 0; i < 4; i++) {
        const u8 *e = sec_buf + 446 + 16 * i;
        if (e[4] == 0) continue;
        if (e[4] == 0x05 || e[4] == 0x0F || e[4] == 0x85) {
            ext = le32(e + 8);      /* 容器本身不算分区，先把链走完再说 */
            continue;
        }
        if (d->parts >= DISK_MAX_PARTS) break;
        d->part[d->parts].type = e[4];
        d->part[d->parts].active = (e[0] == 0x80) ? 1 : 0;
        d->part[d->parts].lba = le32(e + 8);
        d->part[d->parts].sectors = le32(e + 12);
        d->part[d->parts].kind = mbr_kind(e[4]);
        d->parts++;
    }

    if (ext) parse_ext(d, ext);
}

static struct disk_info disks[DISK_MAX];
static int disk_n;

static int probe_one(u16 io, int ch, int sl, struct disk_info *d)
{
    int i;

    d->present = 0;
    d->table = 0;
    d->parts = 0;
    d->has_esp = 0;
    d->has_iso = 0;
    d->sectors = 0;
    d->model[0] = 0;
    d->src = DISK_SRC_ATA;
    d->channel = ch;
    d->slave = sl;

    if (ata_identify(io, (u8)sl)) return -1;
    cur_src = DISK_SRC_ATA;
    cur_slave = (u8)sl;
    cur_io = io;
    d->present = 1;

    /* IDENTIFY 的型号是每字两字节反序，按字节拼回来。 */
    {
        int p = 0;
        for (i = 27; i <= 46; i++) {
            char a = (char)(id_buf[i] >> 8);
            char b = (char)(id_buf[i] & 0xFF);
            if (a) d->model[p++] = a;
            if (b) d->model[p++] = b;
            if (p >= 40) break;
        }
        while (p > 0 && d->model[p - 1] == ' ') p--;
        d->model[p] = 0;
    }
    /* 83 字 bit10 = 支持 LBA48；100..103 字才是完整容量。
     * 支持时读扇区也走 0x24，所以 128GiB 之后的 EBR、分区起点都摸得到。 */
    d->lba48 = (id_buf[83] & 0x0400) ? 1 : 0;
    cur_wide = (u8)d->lba48;
    d->sectors = (u32)id_buf[60] | ((u32)id_buf[61] << 16);
    if (d->lba48) {
        u32 lo = (u32)id_buf[100] | ((u32)id_buf[101] << 16);
        u32 hi = (u32)id_buf[102] | ((u32)id_buf[103] << 16);
        if (hi == 0 && lo != 0) d->sectors = lo;
        else if (lo != 0 || hi != 0) d->sectors = 0xFFFFFFFFu;   /* >2TiB，只报上限 */
    }

    if (blk_read(0)) return -2;
    if (sec_buf[510] != 0x55 || sec_buf[511] != 0xAA) return -3;

    parse_mbr(d);

    for (i = 0; i < d->parts; i++) {
        const char *fs = fs_of_part(d->part[i].lba);
        copy_str(d->part[i].fs, fs, 12);
        if (d->part[i].kind == DISK_KIND_ESP) d->has_esp = 1;
        if (mem_eq((const u8 *)fs, "ISO9660", 7)) d->has_iso = 1;
    }

    /* 整盘本身就是 ISO 载体时，第 16 扇区同样有卷描述符。 */
    if (!d->has_iso && blk_read(16) == 0 && mem_eq(sec_buf + 1, "CD001", 5))
        d->has_iso = 1;

    return 0;
}

/* virtio-blk 盘：容量来自 device config，没有 IDENTIFY 字符串，
 * 型号直接标 VIRTIO BLK，页面上能一眼和 QEMU HARDDISK 区分。
 * 分区解析与 ATA 盘完全共用——cur_src 切到 VIRTIO 后 blk_read 自动分派，
 * 所以 GPT/EBR 链、ext/swap/ISO 签名识别这些逻辑不会再写第二份。 */
static int probe_virtio(struct disk_info *d)
{
    u64 cap;
    int i;

    d->present = 0;
    d->table = 0;
    d->parts = 0;
    d->has_esp = 0;
    d->has_iso = 0;
    d->sectors = 0;
    d->model[0] = 0;
    d->src = DISK_SRC_VIRTIO;
    d->channel = 0;
    d->slave = 0;
    d->lba48 = 1;

    if (virtio_blk_init() != 0)
        return -1;

    cur_src = DISK_SRC_VIRTIO;
    cur_io = 0;
    cur_slave = 0;
    cur_wide = 1;

    cap = virtio_blk_capacity();
    d->present = 1;
    d->sectors = (cap > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (u32)cap;
    copy_str(d->model, "VIRTIO BLK", 41);

    if (blk_read(0)) return -2;
    if (sec_buf[510] != 0x55 || sec_buf[511] != 0xAA) return -3;

    parse_mbr(d);

    for (i = 0; i < d->parts; i++) {
        const char *fs = fs_of_part(d->part[i].lba);
        copy_str(d->part[i].fs, fs, 12);
        if (d->part[i].kind == DISK_KIND_ESP) d->has_esp = 1;
        if (mem_eq((const u8 *)fs, "ISO9660", 7)) d->has_iso = 1;
    }
    if (!d->has_iso && blk_read(16) == 0 && mem_eq(sec_buf + 1, "CD001", 5))
        d->has_iso = 1;

    return 0;
}

int disk_probe_all(void)
{
    static const u16 io_try[3] = { ATA_PRIMARY, ATA_PRIMARY, ATA_SECONDARY };
    static const u8  sl_try[3] = { 0, 1, 0 };
    int k;

    disk_n = 0;
    for (k = 0; k < 3 && disk_n < DISK_MAX; k++) {
        if (probe_one(io_try[k], (k == 2) ? 1 : 0, sl_try[k], &disks[disk_n]) == 0)
            disk_n++;
    }
    /* virtio 排在 ATA 之后：SeaBIOS 也是先枚举 ATA 再枚举 PCI 块设备，
     * 页面顺序因此和 BIOS 盘号顺序一致，交棒时少一层猜测。 */
    if (disk_n < DISK_MAX && probe_virtio(&disks[disk_n]) == 0)
        disk_n++;
    return disk_n;
}

const struct disk_info *disk_get(int i)
{
    if (i < 0 || i >= disk_n) return 0;
    return &disks[i];
}
