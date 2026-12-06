#ifndef FORTUNA_VM_H
#define FORTUNA_VM_H

#include "types.h"

#define VM_USER_CODE_BASE 0x81000000u
/* F003.26：用户代码页；终端完整实现后 shell 超过五页，扩到六页。 */
#define VM_USER_CODE_SIZE 0x6000u
#define VM_USER_CODE_END (VM_USER_CODE_BASE + VM_USER_CODE_SIZE)
#define VM_USER_GUARD_BASE VM_USER_CODE_END
#define VM_USER_GUARD_SIZE 0x1000u
#define VM_USER_STACK_BASE (VM_USER_GUARD_BASE + VM_USER_GUARD_SIZE)
#define VM_USER_TOP (VM_USER_STACK_BASE + 0x1000u)
#define VM_SPACE_MAX 16u

/* QEMU virt PCIe：ECAM 256 MiB，MMIO 窗口 1 GiB。 */
#define VM_PCIE_ECAM_BASE 0x30000000u
#define VM_PCIE_MMIO_BASE 0x40000000u

/*
 * 片：分片机存储的最小可交付单位。
 *
 * 内核没有堆分配器，所以存储是编译期定长的一块静态内存，位图管空闲。
 * 虚拟内存可以远大于它——地址空间许给分片机，物理内存只按片兑现。
 * 存储空了就是空了，调用方必须处理，不假装还有内存。
 */
#define VM_FRAME_SIZE 4096u
#ifndef VM_FRAME_COUNT
#define VM_FRAME_COUNT 1024u                    /* 4 MiB 可交付 */
#endif
#define VM_FRAME_BYTES (VM_FRAME_SIZE * VM_FRAME_COUNT)

/*
 * 虚拟内存窗口：0x81008000 起 16 MiB，覆盖 4 个 4 MiB 窗口。
 * 代码段与栈仍在窗口 0（0x81000000），堆从窗口 0 的尾部接下去。
 */
#define VM_HEAP_BASE VM_USER_TOP
#define VM_HEAP_END 0x82000000u
#define VM_HEAP_SIZE (VM_HEAP_END - VM_HEAP_BASE)
#define VM_L1_COUNT 4u
#define VM_AREA_MAX 4u

#define VM_PROT_READ 1u
#define VM_PROT_WRITE 2u

/* 虚拟内存的一段：只记账，不建页表。fault 时才向分片机存储要片。 */
struct vm_area {
    u32 base;
    u32 size;
    u32 prot;
    u32 used;
};

/*
 * 一台分片机：一份 Sv32 根页表、四张二级页表，以及自己的虚拟内存表。
 * root/l1 仍是静态物理页，按分片机槽对应；代码与栈仍是静态页，
 * 只有虚拟内存区里的页才来自分片机存储。
 */
struct vm_space {
    u32 root_pa;
    u32 l1_pa[VM_L1_COUNT];
    u32 code_pa;
    u32 stack_pa;
    struct vm_area area[VM_AREA_MAX];
    u8 slot;
    u8 used;
    u16 reserved;
};

static inline void vm_space_reset(struct vm_space *space)
{
    unsigned int i;

    space->root_pa = 0;
    for (i = 0; i < VM_L1_COUNT; i++)
        space->l1_pa[i] = 0;
    space->code_pa = 0;
    space->stack_pa = 0;
    for (i = 0; i < VM_AREA_MAX; i++) {
        space->area[i].base = 0;
        space->area[i].size = 0;
        space->area[i].prot = 0;
        space->area[i].used = 0;
    }
    space->slot = 0;
    space->used = 0;
    space->reserved = 0;
}

void vm_init(void);
void vm_enable(void);
int vm_space_create_image(struct vm_space *space, u8 slot,
                          const void *src, u32 size);
int vm_space_clone(struct vm_space *dst, const struct vm_space *src, u8 slot);
void vm_space_free(struct vm_space *space);
void vm_space_activate(const struct vm_space *space);
int vm_space_code_writable(struct vm_space *space);
int vm_space_code_executable(struct vm_space *space);

/*
 * 虚拟内存：许下一段地址。只在表里记一笔，页表不动，物理页不占。
 * 失败返回 -1（表满或越界）。
 */
int vm_reserve(struct vm_space *space, u32 va, u32 size, u32 prot);

/*
 * 分片机交付：一次访问的地址落在虚拟内存里，就取一片、填页表、返回 0
 * （调用方重新执行那条指令）；落在虚拟内存外或权限不符返回 -1，缺页仍按
 * 故障处理。
 */
int vm_fault(struct vm_space *space, u32 va, int write);

u32 vm_frame_total(void);
u32 vm_frame_used(void);
u32 vm_committed(const struct vm_space *space);

#endif
