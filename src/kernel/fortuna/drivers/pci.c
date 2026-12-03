#include "pci.h"

#define PCI_CONFIG_VENDOR 0x00u
#define PCI_CONFIG_COMMAND 0x04u
#define PCI_CONFIG_CLASS 0x08u
#define PCI_CONFIG_HEADER 0x0eu
#define PCI_CONFIG_BAR0 0x10u

#define PCI_COMMAND_MEMORY 0x0002u
#define PCI_COMMAND_MASTER 0x0004u

#define PCI_HEADER_TYPE_MASK 0x7fu
#define PCI_HEADER_TYPE_BRIDGE 0x01u

static u32 config_addr(u8 bus, u8 dev, u8 func, u8 offset)
{
    return PCI_ECAM_BASE + ((u32)bus << 20) + ((u32)dev << 15) +
           ((u32)func << 12) + (u32)offset;
}

u32 pci_read32(u8 bus, u8 dev, u8 func, u8 offset)
{
    return *(volatile u32 *)config_addr(bus, dev, func,
                                        (u8)(offset & 0xfcu));
}

u16 pci_read16(u8 bus, u8 dev, u8 func, u8 offset)
{
    u32 value = pci_read32(bus, dev, func, (u8)(offset & 0xfcu));
    return (u16)(value >> ((offset & 2u) * 8u));
}

void pci_write32(u8 bus, u8 dev, u8 func, u8 offset, u32 value)
{
    *(volatile u32 *)config_addr(bus, dev, func,
                                 (u8)(offset & 0xfcu)) = value;
}

void pci_write16(u8 bus, u8 dev, u8 func, u8 offset, u16 value)
{
    u32 addr = config_addr(bus, dev, func, (u8)(offset & 0xfcu));
    u32 shift = (offset & 2u) * 8u;
    u32 old = *(volatile u32 *)addr;

    old &= ~(0xffffu << shift);
    old |= (u32)value << shift;
    *(volatile u32 *)addr = old;
}

static int read_bar(struct pci_device *dev, u8 index)
{
    u8 offset = (u8)(PCI_CONFIG_BAR0 + index * 4u);
    u32 low = pci_read32(dev->bus, dev->dev, dev->func, offset);
    u32 base;

    if ((low & 1u) != 0u) {
        dev->bar[index] = low & ~0x3u;
        return 0; /* I/O BAR，当前不用 */
    }
    if (((low >> 1) & 3u) == 2u) {
        if (index >= 5u)
            return -1;
        base = low & ~0x0fu;
        dev->bar[index] = base;
        dev->bar[index + 1u] = 0;
        return 0;
    }
    dev->bar[index] = low & ~0x0fu;
    return 0;
}

int pci_find(u8 class_code, u8 subclass, u8 prog_if, struct pci_device *out)
{
    u32 dev_index;

    if (out == 0)
        return -1;

    for (dev_index = 0; dev_index < 32u; dev_index++) {
        u8 dev = (u8)dev_index;
        u32 id = pci_read32(0, dev, 0, PCI_CONFIG_VENDOR);
        u32 class_word;
        u8 header;
        u8 func;

        if ((id & 0xffffu) == 0xffffu)
            continue;
        header = (u8)(pci_read32(0, dev, 0, PCI_CONFIG_HEADER) >> 16);
        header &= PCI_HEADER_TYPE_MASK;
        for (func = 0; func < 8u; func++) {
            if (func != 0u && header != PCI_HEADER_TYPE_BRIDGE)
                break;
            id = pci_read32(0, dev, func, PCI_CONFIG_VENDOR);
            if ((id & 0xffffu) == 0xffffu)
                continue;
            class_word = pci_read32(0, dev, func, PCI_CONFIG_CLASS);
            if ((u8)(class_word >> 24) != class_code)
                continue;
            if ((u8)(class_word >> 16) != subclass)
                continue;
            if (prog_if != 0xffu && (u8)(class_word >> 8) != prog_if)
                continue;

            out->bus = 0;
            out->dev = dev;
            out->func = func;
            out->vendor = (u16)(id & 0xffffu);
            out->device = (u16)(id >> 16);
            out->class_code = (u8)(class_word >> 24);
            out->subclass = (u8)(class_word >> 16);
            out->prog_if = (u8)(class_word >> 8);
            out->irq = (u8)pci_read32(0, dev, func, 0x3c);
            for (u8 i = 0; i < 6u; i++)
                (void)read_bar(out, i);
            return 0;
        }
    }
    return -1;
}

int pci_enable_mmio(struct pci_device *dev)
{
    u16 command;

    if (dev == 0)
        return -1;
    command = pci_read16(dev->bus, dev->dev, dev->func,
                         PCI_CONFIG_COMMAND);
    command |= PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER;
    pci_write16(dev->bus, dev->dev, dev->func, PCI_CONFIG_COMMAND,
                command);
    return 0;
}

u32 pci_bar_base(const struct pci_device *dev, u8 index)
{
    if (dev == 0 || index >= 6u)
        return 0;
    return dev->bar[index];
}

/*
 * QEMU virt 没有给 PCIe 设备预分配 BAR，内核必须自己写。
 * 只处理 memory BAR；返回实际写入的基地址。
 */
int pci_assign_mmio_bar(struct pci_device *dev, u8 index, u32 base)
{
    u8 offset;
    u32 original;
    u32 mask;
    u32 size;
    u32 type;
    u32 high_original = 0;

    if (dev == 0 || index >= 6u)
        return -1;

    offset = (u8)(PCI_CONFIG_BAR0 + index * 4u);
    original = pci_read32(dev->bus, dev->dev, dev->func, offset);
    if ((original & 1u) != 0u)
        return -1;
    type = (original >> 1) & 3u;
    if (type == 1u)
        return -1; /* 32-bit memory BAR 下面的 reserved 类型 */

    pci_write32(dev->bus, dev->dev, dev->func, offset, 0xffffffffu);
    mask = pci_read32(dev->bus, dev->dev, dev->func, offset);
    pci_write32(dev->bus, dev->dev, dev->func, offset, original);

    if (type == 2u) {
        high_original = pci_read32(dev->bus, dev->dev, dev->func,
                                   (u8)(offset + 4u));
        pci_write32(dev->bus, dev->dev, dev->func, (u8)(offset + 4u),
                    0xffffffffu);
        (void)pci_read32(dev->bus, dev->dev, dev->func,
                         (u8)(offset + 4u));
        pci_write32(dev->bus, dev->dev, dev->func, (u8)(offset + 4u),
                    high_original);
    }

    if (mask == 0u || mask == 0xffffffffu)
        size = 0x10000u;
    else
        size = (~(mask & ~0x0fu)) + 1u;
    if (size < 0x1000u || (size & (size - 1u)) != 0u)
        size = 0x10000u;

    base &= ~(size - 1u);
    pci_write32(dev->bus, dev->dev, dev->func, offset,
                base | (original & 0x0fu));
    if (type == 2u)
        pci_write32(dev->bus, dev->dev, dev->func, (u8)(offset + 4u), 0u);
    dev->bar[index] = base;
    return (int)base;
}
