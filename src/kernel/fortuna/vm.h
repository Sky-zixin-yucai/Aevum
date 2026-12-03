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
 * F003.1：每个进程一份 Sv32 根页表和用户页帧。
 * root/l1/code/stack 都是静态物理页，按进程槽一一对应，不做堆分配。
 */
struct vm_space {
    u32 root_pa;
    u32 l1_pa;
    u32 code_pa;
    u32 stack_pa;
    u8 slot;
    u8 used;
    u16 reserved;
};

static inline void vm_space_reset(struct vm_space *space)
{
    space->root_pa = 0;
    space->l1_pa = 0;
    space->code_pa = 0;
    space->stack_pa = 0;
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

#endif
