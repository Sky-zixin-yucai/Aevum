#include "kernel/virtio_blk.h"
#include "arch/x86/pci.h"
#include "arch/x86/io.h"
#include "config/memory.h"

/*
 * virtio-blk over virtio-pci legacy。
 *
 * 与 Fortuna（RISC-V, virtio-mmio）的对应关系：
 *   MMIO 寄存器偏移  →  legacy PCI 的 I/O BAR 偏移（完全不同，见下）
 *   MMIO 队列 PFN    →  queue_pfn（同样以 4KB 页号为单位）
 *   MMIO STATUS      →  status 字节（ACK/DRIVER/DRIVER_OK，legacy 没有 FEATURES_OK）
 *   desc/avail/used  →  完全相同
 * 请求格式、状态字、单扇区粒度也完全相同。
 *
 * 队列放在 AEVUM_VIRTIO_VQ（0x16000）：内核恒等映射 0..4MB，指针即可当物理地址用；
 * 这个位置在 IDT（0x12000）、#PF 诊断页与 MMIO 页表页（0x13000..0x15FFF）之后、
 * 影子显存（0x20000）之前，空着，且必须是 4KB 对齐（legacy 用 PFN 索引）。
 *
 * 队列长度是设备给的，不是我们定的：virtio 0.9.5 legacy 规范里 QueueNum (0x0C)
 * 是只读寄存器，guest 写进去会被忽略。QEMU 的 virtio-blk 给 256，就必须按 256 摆环：
 *   desc  = base                      256 * 16 = 4096 字节
 *   avail = base + 16*num             2 + 2 + 2*num
 *   used  = base + ALIGN_UP(16*num + 4 + 2*num, 4096)
 * 按自己的固定 8 摆环、再按 8 去轮询 used->idx，会一辈子等不到设备写结果。
 */

#define VIRTIO_PCI_LEGACY_BLK 0x1001u
#define VIRTIO_PCI_SUBSYS_BLK 0x0002u

/* legacy virtio-pci 寄存器（I/O BAR 内偏移） */
#define R_HOST_FEATURES  0x00u
#define R_GUEST_FEATURES 0x04u
#define R_QUEUE_PFN      0x08u
#define R_QUEUE_NUM      0x0Cu   /* legacy: 只读，设备给多少就是多少 */
#define R_QUEUE_SEL      0x0Eu
#define R_QUEUE_NOTIFY   0x10u
#define R_STATUS         0x12u
#define R_ISR            0x13u
#define R_CONFIG         0x14u   /* blk: u64 capacity，单位 512B 扇区 */

/* 队列长度上限：QEMU 实际给 256，留一倍余量；超过就说明布局会撞到内核镜像，直接放弃。 */
#define VQ_MAX    512u
#define VQ_PHYS   AEVUM_VIRTIO_VQ

#define DESC_F_NEXT  1u
#define DESC_F_WRITE 2u

#define ST_ACK        1u
#define ST_DRIVER     2u
#define ST_DRIVER_OK  4u
#define ST_FAILED     0x80u

/* 一次请求最多轮询这么多次；单扇区在 QEMU 上是微秒级，这个上限足够宽松。 */
#define SPIN_LIMIT 50000000u

struct vq_desc {
    u64 addr;
    u32 len;
    u16 flags;
    u16 next;
};

struct blk_req_hdr {
    u32 type;       /* 0 = in（读盘），1 = out（写盘） */
    u32 reserved;
    u64 sector;
};

static struct blk_req_hdr req_hdr __attribute__((aligned(16)));
static u8 req_data[512] __attribute__((aligned(16)));
static volatile u8 req_status __attribute__((aligned(16)));

static u16 io_base;
static u16 vq_num;          /* 设备给的队列长度 */
static u32 vq_avail_off;
static u32 vq_used_off;
static u32 sea_pfn;         /* SeaBIOS 给这块盘设的队列页号，交棒前要还回去 */
static u64 capacity;
static u16 avail_idx;
static u16 used_seen;
static int ready;

/* 环上各结构都按运行时长度定位，所以用偏移访问而不是固定结构体。 */
static volatile u8 *const vq = (volatile u8 *)VQ_PHYS;

#define DESC_AT(i)    ((volatile struct vq_desc *)(vq + (u32)(i) * 16u))
#define AVAIL_RING(i) (*(volatile u16 *)(vq + vq_avail_off + 4u + (u32)(i) * 2u))
#define AVAIL_IDX     (*(volatile u16 *)(vq + vq_avail_off + 2u))
#define USED_IDX      (*(volatile u16 *)(vq + vq_used_off + 2u))

static void zero_queue(void)
{
    volatile u8 *p = vq;
    u32 i;
    u32 total = vq_used_off + 4u + 8u * (u32)vq_num;
    for (i = 0; i < total; i++)
        p[i] = 0;
}

static int set_status(u8 status)
{
    port_outb((u16)(io_base + R_STATUS), status);
    return (port_inb((u16)(io_base + R_STATUS)) & status) == status ? 0 : -1;
}

int virtio_blk_init(void)
{
    struct pci_addr a;
    u16 io, qmax;
    u32 cmdst, lo, hi;

    ready = 0;
    io_base = 0;
    vq_num = 0;
    capacity = 0;
    avail_idx = 0;
    used_seen = 0;

    if (pci_find(PCI_VENDOR_VIRTIO, VIRTIO_PCI_LEGACY_BLK, &a) != 0)
        return -1;
    /* 同一个 vendor/device 也用于 virtio-net/balloon 等，靠 subsystem id 区分是块设备 */
    if (pci_read16(a.bus, a.slot, a.func, 0x2Eu) != VIRTIO_PCI_SUBSYS_BLK)
        return -1;

    io = pci_io_bar(a, 0);
    if (io == 0)
        return -1;
    io_base = io;

    /* 打开 I/O 空间译码。status 高 16 位是 W1C，写回读到的值不影响。 */
    cmdst = pci_read32(a.bus, a.slot, a.func, 0x04u);
    pci_write32(a.bus, a.slot, a.func, 0x04u, cmdst | 0x0001u);

    /* 动手前先记下 SeaBIOS 给这块盘设的队列页号。
     * SeaBIOS 在 POST 阶段就枚举了这块盘并挂好了自己的 vring，它的 int13 靠那个环认结果。
     * 内核 reset 设备后这个页号会被清掉、换成我们的 0x30000，SeaBIOS 再读就只能死等
     * 它自己那个环（实测卡在 BIOS ROM 里出不来）。交棒前用 virtio_blk_handback() 还回去。 */
    port_outw((u16)(io_base + R_QUEUE_SEL), 0u);
    sea_pfn = port_inl((u16)(io_base + R_QUEUE_PFN));

    if (set_status(0) != 0)
        goto fail;
    if (set_status(ST_ACK) != 0)
        goto fail;
    if (set_status(ST_ACK | ST_DRIVER) != 0)
        goto fail;

    /* legacy 不需要协商 VERSION_1；把自己要的特性全部置零，等价于只要求最基础语义。 */
    (void)port_inl((u16)(io_base + R_HOST_FEATURES));
    port_outl((u16)(io_base + R_GUEST_FEATURES), 0u);

    port_outw((u16)(io_base + R_QUEUE_SEL), 0u);
    qmax = port_inw((u16)(io_base + R_QUEUE_NUM));
    if (qmax == 0u || qmax > VQ_MAX)
        goto fail;
    vq_num = qmax;

    /* 按设备给的长度摆环，used 必须落在 4KB 边界上。 */
    vq_avail_off = (u32)vq_num * 16u;
    vq_used_off = (vq_avail_off + 4u + 2u * (u32)vq_num + 4095u) & ~4095u;

    zero_queue();
    port_outl((u16)(io_base + R_QUEUE_PFN), VQ_PHYS >> 12);

    if (set_status(ST_ACK | ST_DRIVER | ST_DRIVER_OK) != 0)
        goto fail;

    lo = port_inl((u16)(io_base + R_CONFIG));
    hi = port_inl((u16)(io_base + R_CONFIG + 4u));
    capacity = ((u64)hi << 32) | (u64)lo;

    ready = 1;
    return 0;

fail:
    port_outb((u16)(io_base + R_STATUS), ST_FAILED);
    io_base = 0;
    return -1;
}

/* 一个请求：头 16B（只读）→ 数据 512B（读时设备写，写时设备读）→ 状态 1B（设备写）。 */
static int blk_request(u32 sector, int write)
{
    u32 spins;
    u16 slot;

    if (!ready)
        return -1;

    req_hdr.type = write ? 1u : 0u;
    req_hdr.reserved = 0;
    req_hdr.sector = (u64)sector;
    req_status = 0xFF;

    DESC_AT(0)->addr = (u64)(u32)&req_hdr;
    DESC_AT(0)->len = 16u;
    DESC_AT(0)->flags = DESC_F_NEXT;
    DESC_AT(0)->next = 1u;

    DESC_AT(1)->addr = (u64)(u32)req_data;
    DESC_AT(1)->len = 512u;
    DESC_AT(1)->flags = (u16)(DESC_F_NEXT | (write ? 0u : DESC_F_WRITE));
    DESC_AT(1)->next = 2u;

    DESC_AT(2)->addr = (u64)(u32)&req_status;
    DESC_AT(2)->len = 1u;
    DESC_AT(2)->flags = DESC_F_WRITE;
    DESC_AT(2)->next = 0u;

    slot = (u16)(avail_idx % vq_num);
    AVAIL_RING(slot) = 0;      /* 头永远是 desc[0] */
    __sync_synchronize();
    avail_idx++;
    AVAIL_IDX = avail_idx;
    __sync_synchronize();

    port_outw((u16)(io_base + R_QUEUE_NOTIFY), 0u);

    for (spins = 0; spins < SPIN_LIMIT; spins++) {
        if (USED_IDX != used_seen)
            break;
    }
    if (USED_IDX == used_seen) {
        return -2;
    }
    used_seen++;

    /* legacy 用 ISR 读清中断；不读的话中断线会一直挂着。 */
    port_outb((u16)(io_base + R_ISR), port_inb((u16)(io_base + R_ISR)));

    if (req_status != 0)
        return -3;
    return 0;
}

int virtio_blk_read(u32 sector, void *buf)
{
    u32 i;
    int result;

    if (buf == 0)
        return -1;
    result = blk_request(sector, 0);
    if (result != 0)
        return result;

    for (i = 0; i < 512u; i++)
        ((u8 *)buf)[i] = req_data[i];
    return 0;
}

int virtio_blk_write(u32 sector, const void *buf)
{
    u32 i;

    if (buf == 0)
        return -1;
    for (i = 0; i < 512u; i++)
        req_data[i] = ((const u8 *)buf)[i];
    return blk_request(sector, 1);
}

u64 virtio_blk_capacity(void)
{
    return capacity;
}

int virtio_blk_ready(void)
{
    return ready;
}

u16 virtio_blk_io(void)
{
    return io_base;
}

/*
 * 交棒专用：把队列还给 SeaBIOS。
 *
 * 内核把设备的 queue_pfn 换成了自己的 0x30000，SeaBIOS 的 int13 认的是它在 POST 时
 * 挂好的那个环。不还回去，SeaBIOS 发出请求后设备把结果写进我们的环，
 * 它就在自己的环上原地等——实测卡死在 BIOS ROM（EIP 0xec506）。
 *
 * 还法就是把 reset 前记下的页号写回去。SeaBIOS 的 vring 内容一直躺在它自己的内存里，
 * 内核只清了自己那块 0x30000，没碰过它，所以写回页号就能接着用。
 */
void virtio_blk_handback(void)
{
    if (io_base == 0 || sea_pfn == 0u)
        return;
    (void)set_status(0);
    port_outw((u16)(io_base + R_QUEUE_SEL), 0u);
    port_outl((u16)(io_base + R_QUEUE_PFN), sea_pfn);
    (void)set_status(ST_ACK | ST_DRIVER | ST_DRIVER_OK);
    ready = 0;      /* 之后内核不再用这块盘，交出去就不再收回 */
}
