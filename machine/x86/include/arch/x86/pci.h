#ifndef AEVUM_ARCH_X86_PCI_H
#define AEVUM_ARCH_X86_PCI_H

#include "kernel/types.h"

/*
 * 最小 PCI 配置空间访问（机制 #1：0xCF8/0xCFC）。
 * 只做枚举和 BAR 读取——目前只有 virtio-blk 需要。
 */

#define PCI_CONFIG_ADDR 0x0CF8
#define PCI_CONFIG_DATA 0x0CFC

#define PCI_VENDOR_VIRTIO 0x1AF4u

struct pci_addr {
    unsigned bus;
    unsigned slot;
    unsigned func;
};

u32  pci_read32(unsigned bus, unsigned slot, unsigned func, unsigned off);
void pci_write32(unsigned bus, unsigned slot, unsigned func, unsigned off, u32 value);
u16  pci_read16(unsigned bus, unsigned slot, unsigned func, unsigned off);
u8   pci_read8(unsigned bus, unsigned slot, unsigned func, unsigned off);

/* 在 bus 0 上找 vendor/device 匹配的设备；找到返回 0 并填 out。 */
int pci_find(u16 vendor, u16 device, struct pci_addr *out);

/* 读 BAR，只接受 I/O 空间 BAR（bit0 = 1），返回去掉低两位的端口基址；不是 I/O BAR 返回 0。 */
u16 pci_io_bar(struct pci_addr a, unsigned bar_index);

/* 读 BAR，只接受内存空间 BAR（bit0 = 0），返回按 16 字节对齐的物理基址；不是内存 BAR 返回 0。 */
u32 pci_mem_bar(struct pci_addr a, unsigned bar_index);

/* 只写 16 位配置寄存器（command 在 0x04，写 32 位会把 status 的写 1 清零位一起动到）。 */
void pci_write16(unsigned bus, unsigned slot, unsigned func, unsigned off, u16 value);

#endif
