#include "kernel/disk.h"
#include "kernel/virtio_blk.h"
#include "drivers/video/vga.h"

/*
 * 交棒（chainload）：把选中盘的引导扇区交给 BIOS 读进来再跳过去执行。
 *
 * 这是内核最后一条自主指令。跳出去之后 CPU、内存、屏幕都归盘上系统，
 * 我们的页面会被它的图形模式盖掉——本来就应该这样：这一页是启动台，
 * 不是虚拟机的框。所以这里不做任何"回来"的打算，成功即不返回。
 *
 * 不自己读盘的原因：盘上引导程序用 DL 认盘，几何必须与 BIOS 一致。
 * 走 BIOS int13 能保证"我看到的就是它看到的"。
 *
 * 两个必须放在关分页之后做的事（踩过）：
 *   1. 把跳板拷到 0x800 —— 内核页表里低地址那页不是恒等映射，
 *      分页开着的时候写 0x800 并没有落到物理 0x800，跳过去只能吃到 0 字节。
 *   2. 写 DL 槽 0x600 —— 同理。
 */

#define TRAMPOLINE_ADDR 0x0800u    /* chain16.bin 的装载地址，与 org 相同 */
#define DL_SLOT         0x0600u    /* 跳板从这取目标盘号 */
#define PROBE_FLAG      0x0610u    /* 非 0 表示跳板要自己按 MBR 内容认盘 */
#define CUR_TRY_SLOT    0x0620u    /* 跳板探测时的当前盘号暂存 */
#define MBR_COPY_ADDR   0x6000u    /* 目标盘 0 扇区副本，供跳板比对 */
#define MBR_READ_BUF    0x6200u    /* 跳板逐盘读入 0 扇区的缓冲 */
#define TRAMPOLINE_MAX  0x400u
#define GDT16_ADDR      0x0A00u    /* 跳板自带的 GDT，第 17 项是 code16 */

extern const unsigned char _binary_chain16_bin_start[];
extern const unsigned char _binary_chain16_bin_end[];

/* 放在内核数据段：物理地址与虚拟地址一致，关分页后仍能读到。 */
volatile u8 g_boot_dl;

/* 读出来的 0 扇区先落在这里，再逐字节搬到 MBR_COPY_ADDR。 */
static u8 mbr_copy[512];

static void hex8(char *p, u8 v)
{
    const char *h = "0123456789ABCDEF";
    p[0] = h[(v >> 4) & 0x0F];
    p[1] = h[v & 0x0F];
}

int disk_boot(int idx)
{
    const struct disk_info *d = disk_get(idx);
    const unsigned char *src;
    unsigned char *dst;
    u32 size;
    u8 dl = 0;
    struct { u16 limit; u32 base; } __attribute__((packed)) gdtr;
    char line[48];

    if (!d || !d->present) return -1;
    if (d->table != DISK_TABLE_MBR) return -2;   /* GPT 要 UEFI，这里只有 Legacy */

    /* IDE 顺序即 BIOS 盘号顺序：主通道从盘 = 0x81，依此类推。
     * virtio 盘没有"S 顺序"可言：SeaBIOS 给它哪个号取决于枚举次序，
     * 所以把它的 0 扇区拷到 0x6000，让跳板在实模式里按内容比对认盘。 */
    if (d->src == DISK_SRC_VIRTIO) {
        u32 i;
        if (virtio_blk_read(0, mbr_copy) != 0) return -5;
        for (i = 0; i < 512u; i++) ((u8 *)MBR_COPY_ADDR)[i] = mbr_copy[i];
        *(volatile u8 *)PROBE_FLAG = 1;
        g_boot_dl = 0;
        /* MBR 读完了，把 virtqueue 还给 SeaBIOS：跳板里要靠它的 int13 才读得动这块盘。 */
        virtio_blk_handback();
    } else {
        *(volatile u8 *)PROBE_FLAG = 0;
        dl = (u8)(0x80 + d->channel * 2 + d->slave);
        g_boot_dl = dl;
    }

    src = _binary_chain16_bin_start;
    size = (u32)(_binary_chain16_bin_end - _binary_chain16_bin_start);
    if (size == 0 || size > TRAMPOLINE_MAX) return -3;
    dst = (unsigned char *)TRAMPOLINE_ADDR;

    /* 让用户看见"最后一眼"：盘号先落屏再跳。 */
    {
        int n = 0;
        if (((volatile u8 *)PROBE_FLAG)[0]) {
            const char *m = "handoff: probing BIOS drive for virtio disk";
            while (m[n]) { line[n] = m[n]; n++; }
        } else {
            const char *m = "handoff: BIOS drive 0x";
            while (m[n]) { line[n] = m[n]; n++; }
            hex8(line + n, g_boot_dl); n += 2;
        }
        line[n] = 0;
        vga_text(2, 22, line, 0x1F);
        vga_flush();
    }

    /* 从这一段起不再返回：关分页 -> 拷跳板 -> 写 DL 槽 -> 切 16 位段跳进去。
     * 选择子必须正好是 0x80——清 PE 时 CPU 把 CS base 重算成 0x80<<4 = 0x800，
     * 与跳板装载地址相同，地址才连贯。limit 覆盖到第 17 项（0..16）。 */
    gdtr.limit = 0x87;
    gdtr.base = GDT16_ADDR;

    __asm__ __volatile__(
        "cli\n\t"
        "lgdt %0\n\t"
        "mov %%cr0, %%eax\n\t"
        "and $0x7FFFFFFF, %%eax\n\t"
        "mov %%eax, %%cr0\n\t"
        "movb g_boot_dl, %%al\n\t"
        "movb %%al, 0x600\n\t"
        "cld\n\t"
        "rep movsb\n\t"
        "ljmp $0x80, $0\n\t"
        :
        : "m"(gdtr), "S"(src), "D"(dst), "c"(size)
        : "eax", "memory");

    return -4;   /* 只有 ljmp 失败才到这里 */
}
