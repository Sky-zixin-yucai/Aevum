#include "arch/x86/pci.h"
#include "arch/x86/io.h"

/*
 * PCI 配置空间（机制 #1）。
 *
 * 只为 virtio-blk 服务：扫 bus 0 上 32 个 slot × 8 个 func，
 * 找 vendor 0x1AF4 的块设备，读它的 I/O BAR。
 * 不做 capability 链解析、不做 bridge 遍历——QEMU 的 pc 机器上
 * virtio-blk-pci 就在 bus 0 的根总线上，够用。
 */

static u32 cfg_addr(unsigned bus, unsigned slot, unsigned func, unsigned off)
{
    return 0x80000000u
         | ((u32)(bus & 0xFFu) << 16)
         | ((u32)(slot & 0x1Fu) << 11)
         | ((u32)(func & 0x07u) << 8)
         | ((u32)off & 0xFCu);
}

u32 pci_read32(unsigned bus, unsigned slot, unsigned func, unsigned off)
{
    port_outl(PCI_CONFIG_ADDR, cfg_addr(bus, slot, func, off));
    return port_inl(PCI_CONFIG_DATA);
}

void pci_write32(unsigned bus, unsigned slot, unsigned func, unsigned off, u32 value)
{
    port_outl(PCI_CONFIG_ADDR, cfg_addr(bus, slot, func, off));
    port_outl(PCI_CONFIG_DATA, value);
}

u16 pci_read16(unsigned bus, unsigned slot, unsigned func, unsigned off)
{
    u32 v = pci_read32(bus, slot, func, off & 0xFCu);
    return (u16)((v >> (((u32)off & 2u) * 8u)) & 0xFFFFu);
}

u8 pci_read8(unsigned bus, unsigned slot, unsigned func, unsigned off)
{
    u32 v = pci_read32(bus, slot, func, off & 0xFCu);
    return (u8)((v >> (((u32)off & 3u) * 8u)) & 0xFFu);
}

/* 只写 16 位：0x04 是 command，紧邻的 0x06 status 多位是写 1 清零，
 * 用 32 位写会把 status 一起冲掉，所以按字写。 */
void pci_write16(unsigned bus, unsigned slot, unsigned func, unsigned off, u16 value)
{
    u32 v = pci_read32(bus, slot, func, off & 0xFCu);
    u32 shift = ((u32)off & 2u) * 8u;
    v &= ~(0xFFFFu << shift);
    v |= (u32)value << shift;
    pci_write32(bus, slot, func, off & 0xFCu, v);
}

int pci_find(u16 vendor, u16 device, struct pci_addr *out)
{
    unsigned bus, slot, func;

    for (bus = 0; bus < 2u; bus++) {
        for (slot = 0; slot < 32u; slot++) {
            /* func 0 的 vendor 读出来是 0xFFFF 说明这个 slot 空的，不必扫 func 1-7 */
            u32 id0 = pci_read32(bus, slot, 0, 0x00);
            if ((id0 & 0xFFFFu) == 0xFFFFu)
                continue;
            for (func = 0; func < 8u; func++) {
                u32 id = pci_read32(bus, slot, func, 0x00);
                if ((id & 0xFFFFu) != (u32)vendor)
                    continue;
                if (((id >> 16) & 0xFFFFu) != (u32)device)
                    continue;
                out->bus = bus;
                out->slot = slot;
                out->func = func;
                return 0;
            }
        }
    }
    return -1;
}

u16 pci_io_bar(struct pci_addr a, unsigned bar_index)
{
    u32 bar;

    if (bar_index > 5u)
        return 0;
    bar = pci_read32(a.bus, a.slot, a.func, 0x10u + bar_index * 4u);
    if (bar == 0 || (bar & 1u) == 0)   /* 0 或不是 I/O 空间 */
        return 0;
    return (u16)(bar & 0xFFFCu);
}

/* 内存 BAR：bit0 = 0。QEMU stdvga 的 BAR0 是 16MB 显存，64 位 BAR（bit2=1）
 * 只取低 32 位——本机缓冲都在 4GB 以下，够用。 */
u32 pci_mem_bar(struct pci_addr a, unsigned bar_index)
{
    u32 bar;

    if (bar_index > 5u)
        return 0;
    bar = pci_read32(a.bus, a.slot, a.func, 0x10u + bar_index * 4u);
    if (bar == 0 || (bar & 1u) != 0)
        return 0;
    return bar & 0xFFFFFFF0u;
}
