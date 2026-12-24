#include "drivers/video/vbe.h"
#include "drivers/video/vga.h"
#include "arch/x86/io.h"
#include "arch/x86/pci.h"
#include "arch/x86/interrupt.h"
#include "kernel/task.h"
#include "config/memory.h"

/*
 * QEMU stdvga（PCI 1234:1111）的 Bochs DISPI 接口 + 线性帧缓冲。
 *
 * 只有两条通路：
 *   1) 端口 0x1CE/0x1CF 设分辨率、色深、虚拟宽高；
 *   2) PCI BAR0 拿显存物理基址，1024 条 PTE 直接映射 4MB。
 *
 * 不用 VBE BIOS 调用（int10 4F02）——那要回实模式，而且拿不到 1280x800
 * 这种非标准模式。DISPI 的数字是任意值。
 */

#define DISPI_INDEX   0x1CE
#define DISPI_DATA    0x1CF

#define DISPI_ID      0
#define DISPI_XRES    1
#define DISPI_YRES    2
#define DISPI_BPP     3
#define DISPI_ENABLE  4
#define DISPI_VIRT_W  6
#define DISPI_VIRT_H  7
#define DISPI_XOFF    8
#define DISPI_YOFF    9

#define DISPI_ENABLED 0x0001u
#define DISPI_LFB     0x0040u

#define VBE_W         1280u
#define VBE_H         800u
#define VBE_CELL_W    16
#define VBE_CELL_H    32
#define VBE_PAGES     ((VBE_W * VBE_H * 4u + 0xFFFu) / 0x1000u)   /* 1000 */

#define PCI_VENDOR_QEMU  0x1234u
#define PCI_DEVICE_STDGA 0x1111u

static u8  font[AEVUM_VBE_FONT_BYTES];
static u16 shown[VGA_CELLS];
static u32 *lfb;
static int  ready;
static int  full;
static u32  drawn;
static u32  last_drawn;

/* 标准 CGA 16 色（0x00RRGGBB）。属性高 4 位是背景，其中 bit3 是闪烁位，
 * 这里当背景色 bit 忽略，不实现闪烁。 */
static const u32 palette[16] = {
    0x000000u, 0x0000AAu, 0x00AA00u, 0x00AAAAu,
    0xAA0000u, 0xAA00AAu, 0xAA5500u, 0xAAAAAAu,
    0x555555u, 0x5555FFu, 0x55FF55u, 0x55FFFFu,
    0xFF5555u, 0xFF55FFu, 0xFFFF55u, 0xFFFFFFu
};

static void dispi_write(u16 index, u16 value)
{
    port_outw(DISPI_INDEX, index);
    port_outw(DISPI_DATA, value);
}

static u16 dispi_read(u16 index)
{
    port_outw(DISPI_INDEX, index);
    return port_inw(DISPI_DATA);
}

static void flush_tlb(void)
{
    __asm__ __volatile__("mov %%cr3, %%eax\n\tmov %%eax, %%cr3" ::: "eax", "memory");
}

/*
 * 显存必须按 write-combining 映射：PCI BAR 的每一次非合并写都是一次 MMIO
 * 退出（WHPX/TCG 下量级是微秒），逐像素 u32 写会把一帧拖到秒级。
 * PAT MSR 默认没有 WC 项，得自己写：entry4 = WC，PTE 置 bit7 选中它，
 * CPU 就能把整条 cache line 合成一次总线写。
 */
#define IA32_PAT 0x277u

static void wrmsr(u32 idx, u64 val)
{
    __asm__ __volatile__("wrmsr"
                         :: "c"(idx), "a"((u32)val), "d"((u32)(val >> 32)));
}

#define PAT_WC_BITS \
    (0x06ull | (0x04ull << 8) | (0x07ull << 16) | (0x00ull << 24) | \
     (0x01ull << 32) | (0x04ull << 40) | (0x07ull << 48) | (0x00ull << 56))

#define PTE_PRESENT_RW 0x003u
#define PTE_PAT_WC     0x080u   /* 4KB 页的 PAT 位：配合 entry4 选 WC */

/* 一格 16x32：8x16 字模按 2x2 放大，前景/背景各一个 32 位色。 */
static void draw_cell(int col, int row, u16 cell)
{
    u8 ch = (u8)(cell & 0xFFu);
    u8 attr = (u8)(cell >> 8);
    u64 fg = (u64)palette[attr & 0x0Fu];
    u64 bg = (u64)palette[(attr >> 4) & 0x07u];
    const u8 *glyph = font + (u32)ch * 16u;
    u64 *dst = (u64 *)(lfb + (u32)row * VBE_CELL_H * VBE_W + (u32)col * VBE_CELL_W);
    int gy, gx, rep;

    fg |= fg << 32;   /* 一次写 8 字节 = 相邻两个像素，省一半 store */
    bg |= bg << 32;

    for (gy = 0; gy < 16; gy++) {
        u8 bits = glyph[gy];
        for (rep = 0; rep < 2; rep++) {
            u64 *p = dst;
            for (gx = 0; gx < 8; gx++)
                *p++ = (bits & (0x80u >> gx)) ? fg : bg;
            dst += VBE_W / 2;
        }
    }
}

int vbe_init(void)
{
    struct pci_addr vga;
    u32 base, i, pde;
    u16 id;

    if (ready)
        return 0;

    id = dispi_read(DISPI_ID);
    if ((id & 0xFFF0u) != 0xB0C0u)
        return -1;

    if (pci_find(PCI_VENDOR_QEMU, PCI_DEVICE_STDGA, &vga) != 0)
        return -1;

    base = pci_mem_bar(vga, 0);
    if (!base)
        return -1;

    /* 显存译码可能被 BIOS 关掉：打开 command[1] = memory space。 */
    {
        u16 cmd = pci_read16(vga.bus, vga.slot, vga.func, 0x04);
        if (!(cmd & 0x0002u))
            pci_write16(vga.bus, vga.slot, vga.func, 0x04, (u16)(cmd | 0x0002u));
    }

    /* 先关后设再开：改分辨率时 DISPI 要求先 disabled。 */
    dispi_write(DISPI_ENABLE, 0);
    dispi_write(DISPI_XRES, VBE_W);
    dispi_write(DISPI_YRES, VBE_H);
    dispi_write(DISPI_BPP, 32);
    dispi_write(DISPI_VIRT_W, VBE_W);
    dispi_write(DISPI_VIRT_H, VBE_H);
    dispi_write(DISPI_XOFF, 0);
    dispi_write(DISPI_YOFF, 0);
    dispi_write(DISPI_ENABLE, DISPI_ENABLED | DISPI_LFB);

    if (dispi_read(DISPI_XRES) != VBE_W || dispi_read(DISPI_YRES) != VBE_H ||
        dispi_read(DISPI_BPP) != 32 || !(dispi_read(DISPI_ENABLE) & DISPI_ENABLED))
        return -1;

    /* 显存窗口：一个 4MB PDE（1000 页），页表页 0x1B000，按 WC 映射。 */
    wrmsr(IA32_PAT, PAT_WC_BITS);
    pde = base >> 22;
    {
        u32 *pd = (u32 *)AEVUM_KERNEL_PD;
        u32 *pt = (u32 *)AEVUM_VBE_PT;
        for (i = 0; i < VBE_PAGES; i++)
            pt[i] = (base + i * 0x1000u) | PTE_PRESENT_RW | PTE_PAT_WC;
        pd[pde] = AEVUM_VBE_PT | 0x3u;
        flush_tlb();
    }

    lfb = (u32 *)base;

    /* 字模从 boot 留的 0x1000 拷进 BSS：之后 0x1000 归还 BIOS，随时可被复写。 */
    {
        const u8 *src = (const u8 *)AEVUM_VBE_FONT_BUF;
        for (i = 0; i < AEVUM_VBE_FONT_BYTES; i++)
            font[i] = src[i];
    }

    full = 1;
    drawn = 0;
    ready = 1;
    return 0;
}

int vbe_active(void)
{
    return ready;
}

void vbe_present(const u16 *cells)
{
    int i, col, row;

    if (!ready)
        return;

    drawn = 0;
    for (i = 0; i < VGA_CELLS; i++) {
        u16 cell = cells[i];
        if (!full && cell == shown[i])
            continue;
        shown[i] = cell;
        col = i % VGA_COLS;
        row = i / VGA_COLS;
        draw_cell(col, row, cell);
        drawn++;
    }
    full = 0;
    last_drawn = drawn;
}

u32 vbe_width(void)  { return VBE_W; }
u32 vbe_height(void) { return VBE_H; }
u32 vbe_last_drawn(void) { return last_drawn; }

static u32 fill_mb_s;
static u32 full_cells_s;

/* 10ms 精度（PIT 100Hz）足够分辨“毫秒级/秒级”这两种量级。 */
static u32 elapsed_ms(u32 t0)
{
    u32 t1 = task_tick_total();
    u32 hz = interrupt_tick_hz();
    if (!hz) return 0;
    return ((t1 - t0) * 1000u) / hz;
}

void vbe_bench(void)
{
    u32 t0, ms, i, passes = 400u;  /* 400 屏 = 1.6GB，PIT 10ms 量化下仍够准 */
    u64 *p = (u64 *)lfb;
    u32 qwords = (VBE_W * VBE_H) / 2u;   /* 一屏 8 字节单元数 */

    if (!ready) return;

    t0 = task_tick_total();
    for (i = 0; i < passes; i++) {
        u32 k;
        for (k = 0; k < qwords; k++) p[k] = 0x00202020u | (0x00202020ull << 32);
    }
    ms = elapsed_ms(t0);
    fill_mb_s = ms ? ((VBE_W * VBE_H * 4u * passes) / 1000u) / ms : 0;

    /* 整屏重画 40 次：逐格画 80x25 格，测的是"每格一次成型"的真实代价。 */
    t0 = task_tick_total();
    for (i = 0; i < 40u; i++) {
        int c;
        for (c = 0; c < VGA_CELLS; c++)
            draw_cell(c % VGA_COLS, c / VGA_COLS, shown[c]);
    }
    ms = elapsed_ms(t0);
    full_cells_s = ms ? (40u * VGA_CELLS * 1000u) / ms : 0;
}

u32 vbe_fill_mb_s(void)    { return fill_mb_s; }
u32 vbe_full_cells_s(void) { return full_cells_s; }
