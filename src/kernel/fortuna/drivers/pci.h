#ifndef FORTUNA_PCI_H
#define FORTUNA_PCI_H

#include "types.h"

/*
 * QEMU virt 的 PCIe ECAM 在 0x30000000，MMIO 窗口在 0x40000000。
 * 这里只做 bus 0 的同步配置空间访问，不接中断。
 */
#define PCI_ECAM_BASE 0x30000000u
#define PCI_MMIO_BASE 0x40000000u

struct pci_device {
    u8 bus;
    u8 dev;
    u8 func;
    u16 vendor;
    u16 device;
    u8 class_code;
    u8 subclass;
    u8 prog_if;
    u8 irq;
    u32 bar[6];
};

u32 pci_read32(u8 bus, u8 dev, u8 func, u8 offset);
u16 pci_read16(u8 bus, u8 dev, u8 func, u8 offset);
void pci_write32(u8 bus, u8 dev, u8 func, u8 offset, u32 value);
void pci_write16(u8 bus, u8 dev, u8 func, u8 offset, u16 value);

int pci_find(u8 class_code, u8 subclass, u8 prog_if, struct pci_device *out);
int pci_enable_mmio(struct pci_device *dev);
u32 pci_bar_base(const struct pci_device *dev, u8 index);
int pci_assign_mmio_bar(struct pci_device *dev, u8 index, u32 base);

#endif
