#include "app/panel/panel.h"
#include "kernel/disk.h"
#include "kernel/flow.h"
#include "drivers/video/vga.h"
#include "drivers/video/vbe.h"
#include "lib/format.h"

/*
 * 一页，没有控件。框是字符画的，内容是识别结果。
 * 字模是 CP437，本页只输出 ASCII：中文会变成 UTF-8 多字节乱码。
 * 排版全部落在字符网格上：将来换成图形模式时，只要把"行列"换成"像素"，
 * 这一层的判断与数据都不动。
 */

#define ATTR_BG     0x1F   /* 白字蓝底 */
#define ATTR_FRAME  0x1E   /* 黄字蓝底 */
#define ATTR_LABEL  0x1B   /* 青字蓝底 */
#define ATTR_VALUE  0x1F
#define ATTR_WARN   0x1C   /* 红字蓝底 */
#define ATTR_OK     0x1A   /* 绿字蓝底 */
#define ATTR_SEL    0x70   /* 黑字白底，当前行 */

#define LIST_ROW0   3
#define DETAIL_ROW0 10

static int ndisk;
static int sel;
static const char *boot_msg;
static char bench_a[72];

static char *putd(char *p, u32 v)
{
    int n = fmt_dec(p, v);
    return p + n;
}

static char *puts_(char *p, const char *s)
{
    while (*s) *p++ = *s++;
    return p;
}

/* 一行读数：bench 64MiB 120ms 546MB/s 4370000win/s shard1024 miss1024 hit0 d8 */
static void bench_line(char *out, u32 mb, const struct flow_stat *f)
{
    char *p = out;

    p = puts_(p, "bench ");
    p = putd(p, mb);
    p = puts_(p, "MiB ");
    p = putd(p, f->ms);
    p = puts_(p, "ms ");
    p = putd(p, f->mb_s);
    p = puts_(p, "MB/s ");
    p = putd(p, f->win_s);
    p = puts_(p, "win/s shard");
    p = putd(p, f->shards);
    p = puts_(p, " miss");
    p = putd(p, f->misses);
    p = puts_(p, " hit");
    p = putd(p, f->hits);
    p = puts_(p, " d");
    p = putd(p, f->depth);
    *p = 0;
}

static int put_u32(char *b, u32 v)
{
    int n = fmt_dec(b, v);
    b[n] = 0;
    return n;
}

/* 小于 1 GB 用 MB，避免 1.44M 的启动盘显示成 0.0 GB。
 * 全程只走 u32：内核没链 libgcc，u64 除法会拉进 __udivdi3。
 * sectors 来自 LBA28，最大 2^28，乘 10 仍在 32 位内。 */
static void fmt_size(char *out, u32 sectors)
{
    u32 tenths;
    u32 div;
    const char *unit;
    char w[14], f[4];
    int i, n, m;

    if (sectors < 2097152u) { div = 2048u;    unit = "MB"; }
    else                    { div = 2097152u; unit = "GB"; }
    /* 先除后乘：934G 的盘有 19.5 亿扇区，直接 *10 会溢出 u32。 */
    tenths = (sectors / div) * 10u + ((sectors % div) * 10u) / div;

    n = fmt_dec(w, tenths / 10u); w[n] = 0;
    m = fmt_dec(f, tenths % 10u); f[m] = 0;

    i = 0;
    n = 0;
    while (w[n]) out[i++] = w[n++];
    out[i++] = '.';
    out[i++] = f[0];
    out[i++] = ' ';
    out[i++] = unit[0];
    out[i++] = unit[1];
    out[i] = 0;
}

static void field(int row, const char *label, const char *value, u8 attr)
{
    vga_text(3, row, label, ATTR_LABEL);
    vga_text(12, row, value, attr);
}

static void frame_init(const char *title)
{
    int r, c;

    vga_clear(ATTR_BG);

    vga_cell(0, 0, '\xDA', ATTR_FRAME);
    for (c = 1; c < VGA_COLS - 1; c++) vga_cell(c, 0, '\xC4', ATTR_FRAME);
    vga_cell(VGA_COLS - 1, 0, '\xBF', ATTR_FRAME);
    vga_text(3, 0, title, ATTR_FRAME);

    for (r = 1; r <= 20; r++) {
        vga_cell(0, r, '\xB3', ATTR_FRAME);
        vga_cell(VGA_COLS - 1, r, '\xB3', ATTR_FRAME);
    }

    vga_cell(0, 21, '\xC0', ATTR_FRAME);
    for (c = 1; c < VGA_COLS - 1; c++) vga_cell(c, 21, '\xC4', ATTR_FRAME);
    vga_cell(VGA_COLS - 1, 21, '\xD9', ATTR_FRAME);
}

static const char *table_name(const struct disk_info *d)
{
    if (d->table == DISK_TABLE_GPT) return "GPT";
    if (d->table == DISK_TABLE_MBR) return "MBR";
    return "none";
}

static const char *kind_name(u8 kind, u8 type)
{
    switch (kind) {
    case DISK_KIND_ESP:   return "ESP";
    case DISK_KIND_LINUX: return "Linux";
    case DISK_KIND_LVM:   return "LVM";
    case DISK_KIND_RAID:  return "RAID";
    case DISK_KIND_SWAP:  return "swap";
    default:              break;
    }
    if (type == 0x07) return "NTFS";
    if (type == 0x0C || type == 0x0B) return "FAT32";
    return "other";
}

static int any_active(const struct disk_info *d)
{
    int i;
    for (i = 0; i < d->parts; i++) if (d->part[i].active) return 1;
    return 0;
}

void panel_enter(void)
{
    ndisk = disk_probe_all();
    if (sel >= ndisk) sel = 0;
    if (sel < 0) sel = 0;
    boot_msg = 0;
    bench_a[0] = 0;
}

/* 一行：> 0  QEMU HARDDISK            1.4 MB  MBR  1part */
static void draw_list_row(int row, int idx, const struct disk_info *d)
{
    char buf[64];
    char num[12];
    u8 attr = (idx == sel) ? ATTR_SEL : ATTR_VALUE;
    int i, p;

    for (i = 0; i < VGA_COLS; i++) vga_cell(i, row, ' ', attr);

    vga_cell(2, row, (idx == sel) ? '>' : ' ', attr);
    put_u32(num, (u32)idx);
    vga_text(4, row, num, attr);

    p = 0;
    while (d->model[p] && p < 25) { buf[p] = d->model[p]; p++; }
    while (p < 25) buf[p++] = ' ';
    buf[p] = 0;
    vga_text(7, row, buf, attr);

    fmt_size(buf, d->sectors);
    p = 0;
    while (buf[p] && p < 10) buf[p] = buf[p], p++;
    vga_text(33, row, buf, attr);
    vga_text(45, row, table_name(d), attr);

    put_u32(num, (u32)d->parts);
    vga_text(50, row, num, attr);
    vga_text(52, row, "part", attr);
}

void panel_frame(void)
{
    char buf[64];
    char num[16];
    int r, i;
    const struct disk_info *d;
    const char *verdict;
    u8 vattr;

    frame_init(" AEVUM - STARTUP PANEL ");

    if (ndisk == 0) {
        field(3, "disk", "not found on ATA or virtio bus", ATTR_WARN);
        field(5, "hint", "attach one: -drive format=raw,file=<img>", ATTR_VALUE);
        vga_text(2, 23, " R rescan   D back ", ATTR_FRAME);
        return;
    }

    vga_text(3, 1, "disk", ATTR_LABEL);
    vga_text(8, 1, "model", ATTR_LABEL);
    vga_text(33, 1, "size", ATTR_LABEL);
    vga_text(45, 1, "table", ATTR_LABEL);
    vga_text(51, 1, "parts", ATTR_LABEL);

    for (i = 0; i < ndisk && i < DISK_MAX; i++) {
        const struct disk_info *e = disk_get(i);
        if (!e) break;
        draw_list_row(LIST_ROW0 + i, i, e);
    }

    for (i = 1; i < VGA_COLS - 1; i++) vga_cell(i, DETAIL_ROW0 - 1, '\xC4', ATTR_FRAME);

    d = disk_get(sel);
    if (!d) {
        vga_text(2, 23, " D  back to arm demo     R  rescan ", ATTR_FRAME);
        return;
    }

    field(DETAIL_ROW0 + 0, "model", d->model, ATTR_VALUE);

    fmt_size(buf, d->sectors);
    vga_text(12, DETAIL_ROW0 + 1, buf, ATTR_VALUE);
    put_u32(num, d->sectors);
    vga_text(23, DETAIL_ROW0 + 1, num, ATTR_VALUE);
    vga_text(34, DETAIL_ROW0 + 1, "sectors", ATTR_LABEL);
    vga_text(45, DETAIL_ROW0 + 1, (d->src == DISK_SRC_VIRTIO) ? "virtio-blk"
             : (d->slave ? "ATA slave" : "ATA master"), ATTR_VALUE);
    if (d->lba48) vga_text(45, DETAIL_ROW0 + 3, "LBA48 read", ATTR_OK);

    field(DETAIL_ROW0 + 2, "table", table_name(d), ATTR_VALUE);

    if (d->has_esp)        vga_text(24, DETAIL_ROW0 + 2, "ESP", ATTR_OK);
    else if (any_active(d)) vga_text(24, DETAIL_ROW0 + 2, "active", ATTR_OK);
    else if (d->has_iso)    vga_text(24, DETAIL_ROW0 + 2, "ISO9660", ATTR_OK);
    else                    vga_text(24, DETAIL_ROW0 + 2, "no boot flag", ATTR_WARN);

    vga_text(3, DETAIL_ROW0 + 4, "part", ATTR_LABEL);
    vga_text(9, DETAIL_ROW0 + 4, "size", ATTR_LABEL);
    vga_text(20, DETAIL_ROW0 + 4, "filesystem", ATTR_LABEL);
    vga_text(32, DETAIL_ROW0 + 4, "type", ATTR_LABEL);
    vga_text(43, DETAIL_ROW0 + 4, "flags", ATTR_LABEL);

    for (i = 0; i < d->parts && i < 5; i++) {
        r = DETAIL_ROW0 + 5 + i;
        put_u32(num, (u32)(i + 1));
        vga_text(3, r, num, ATTR_VALUE);
        fmt_size(buf, d->part[i].sectors);
        vga_text(9, r, buf, ATTR_VALUE);
        vga_text(20, r, d->part[i].fs, ATTR_VALUE);
        vga_text(32, r, kind_name(d->part[i].kind, d->part[i].type), ATTR_VALUE);
        if (d->part[i].active) vga_text(43, r, "*ACTIVE", ATTR_OK);
    }

    if (d->has_esp)          { verdict = "ESP found -> boot via UEFI";          vattr = ATTR_OK; }
    else if (any_active(d))  { verdict = "active flag -> boot via Legacy BIOS";  vattr = ATTR_OK; }
    else if (d->has_iso)     { verdict = "ISO payload -> carries own loader";    vattr = ATTR_OK; }
    else                     { verdict = "no boot flag -> probably not bootable"; vattr = ATTR_WARN; }
    field(20, "verdict", verdict, vattr);

    if (bench_a[0]) vga_text(2, 22, bench_a, ATTR_VALUE);
    if (boot_msg) vga_text(2, 22, boot_msg, ATTR_WARN);
    vga_text(2, 23, " ENTER boot  B bench  V vbe  UP/DN select  R rescan  D back ", ATTR_FRAME);}

int panel_key(unsigned char k)
{
    if (k == 0x1C) {          /* Enter：把这块盘交给 BIOS 引导 */
        int rc = disk_boot(sel);
        /* 成功不返回。只有失败才走这里。 */
        switch (rc) {
        case -1: boot_msg = "handoff failed: no disk at that slot"; break;
        case -2: boot_msg = "handoff denied: GPT disk needs UEFI, this is Legacy"; break;
        case -3: boot_msg = "handoff failed: trampoline image bad"; break;
        case -5: boot_msg = "handoff failed: cannot read disk MBR for drive probe"; break;
        default: boot_msg = "handoff failed: far jump returned"; break;
        }
        return 1;
    }
    if (k == 0x13) {          /* R */
        panel_enter();
        return 1;
    }
    if (k == 0x30) {          /* B：分片机顺序读 64 MiB，给出 MB/s 与窗/秒 */
        int rc = flow_bench(64u);

        if (rc == 0) {
            bench_line(bench_a, 64u, flow_stats());
            boot_msg = 0;
        } else if (rc == -2) {
            boot_msg = "bench: virtio disk not ready";
        } else {
            boot_msg = "bench: read failed";
        }
        return 1;
    }
    if (k == 0x2F) {          /* V：显存通路自证，整屏填充 MB/s + 整屏重画格/秒 */
        char *p = bench_a;

        vbe_bench();
        p = puts_(p, "vbe fill ");   p = putd(p, vbe_fill_mb_s());
        p = puts_(p, "MB/s  full "); p = putd(p, vbe_full_cells_s());
        p = puts_(p, "cells/s  ");   p = putd(p, vbe_last_drawn());
        p = puts_(p, "drawn");
        *p = 0;
        boot_msg = 0;
        return 1;
    }
    if (k == 0x48 || k == 0x4B) {   /* Up / Left */
        if (ndisk > 0) sel = (sel + ndisk - 1) % ndisk;
        return 1;
    }
    if (k == 0x50 || k == 0x4D) {   /* Down / Right */
        if (ndisk > 0) sel = (sel + 1) % ndisk;
        return 1;
    }
    return 0;
}
