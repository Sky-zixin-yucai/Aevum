#include "vm.h"

#include "types.h"

#define PTE_V (1u << 0)
#define PTE_R (1u << 1)
#define PTE_W (1u << 2)
#define PTE_X (1u << 3)
#define PTE_U (1u << 4)
#define PTE_A (1u << 6)
#define PTE_D (1u << 7)

#define PTE_S_RWX (PTE_V | PTE_R | PTE_W | PTE_X | PTE_A | PTE_D)
#define PTE_S_RW (PTE_V | PTE_R | PTE_W | PTE_A | PTE_D)
#define PTE_U_RX (PTE_V | PTE_R | PTE_X | PTE_U | PTE_A | PTE_D)
#define PTE_U_RW (PTE_V | PTE_R | PTE_W | PTE_U | PTE_A | PTE_D)

#define SATP_SV32 (1u << 31)
#define SSTATUS_SUM (1u << 18)

#define USER_ROOT_INDEX (VM_USER_CODE_BASE >> 22)
#define USER_CODE_PAGES (VM_USER_CODE_SIZE / 4096u)

/*
 * 内核页表只映射 S-mode 需要的东西：
 * - PLIC、UART；
 * - 0x80000000 起的 4 MiB 内核大页；
 * - 0x81000000 的引导镜像大页，启动时用来把 .user 拷进每进程页帧。
 * 用户进程页表使用独立的根页表和二级页表，用户代码/栈 VA 固定。
 */
static u32 kernel_pt[1024] __attribute__((aligned(4096)));

static u32 space_roots[VM_SPACE_MAX][1024] __attribute__((aligned(4096)));
static u32 space_l1[VM_SPACE_MAX][1024] __attribute__((aligned(4096)));
static u8 space_code[VM_SPACE_MAX][VM_USER_CODE_SIZE]
    __attribute__((aligned(4096)));
static u8 space_stack[VM_SPACE_MAX][4096] __attribute__((aligned(4096)));

static u32 kernel_satp;

static u32 pte_megapage(u32 pa, u32 flags)
{
    return ((pa >> 12) << 10) | flags;
}

static u32 pte_page(u32 pa, u32 flags)
{
    return ((pa >> 12) << 10) | flags;
}

static void memzero(void *ptr, u32 size)
{
    u8 *p = (u8 *)ptr;

    while (size != 0) {
        *p++ = 0;
        size--;
    }
}

static void memcopy(void *dst, const void *src, u32 size)
{
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;

    while (size != 0) {
        *d++ = *s++;
        size--;
    }
}

static void build_root(u32 *root, u32 *l1, u32 code_pa, u32 stack_pa)
{
    u32 i;

    for (i = 0; i < 1024u; i++) {
        root[i] = 0;
        l1[i] = 0;
    }

    root[0x0c000000u >> 22] = pte_megapage(0x0c000000u, PTE_S_RW);
    root[0x10000000u >> 22] = pte_megapage(0x10000000u, PTE_S_RW);
    root[0x80000000u >> 22] = pte_megapage(0x80000000u, PTE_S_RWX);
    root[VM_PCIE_ECAM_BASE >> 22] = pte_megapage(VM_PCIE_ECAM_BASE, PTE_S_RW);
    root[VM_PCIE_MMIO_BASE >> 22] = pte_megapage(VM_PCIE_MMIO_BASE, PTE_S_RW);
    root[USER_ROOT_INDEX] = pte_page((u32)l1, PTE_V);

    for (i = 0; i < USER_CODE_PAGES; i++)
        l1[i] = pte_page(code_pa + i * 4096u, PTE_U_RX);
    /*
     * F003.24：代码最后一页和栈之间留一页未映射 guard；栈向下越界
     * 会先触发 U-mode page fault，而不是覆盖代码页。
     */
    l1[USER_CODE_PAGES + 1] = pte_page(stack_pa, PTE_U_RW);
}

void vm_init(void)
{
    u32 i;

    for (i = 0; i < 1024u; i++)
        kernel_pt[i] = 0;

    kernel_pt[0x0c000000u >> 22] = pte_megapage(0x0c000000u, PTE_S_RW);
    kernel_pt[0x10000000u >> 22] = pte_megapage(0x10000000u, PTE_S_RW);
    kernel_pt[0x80000000u >> 22] = pte_megapage(0x80000000u, PTE_S_RWX);
    kernel_pt[VM_PCIE_ECAM_BASE >> 22] =
        pte_megapage(VM_PCIE_ECAM_BASE, PTE_S_RW);
    kernel_pt[VM_PCIE_MMIO_BASE >> 22] =
        pte_megapage(VM_PCIE_MMIO_BASE, PTE_S_RW);
    kernel_pt[USER_ROOT_INDEX] = pte_megapage(VM_USER_CODE_BASE, PTE_S_RWX);

    kernel_satp = SATP_SV32 | ((u32)kernel_pt >> 12);
}

void vm_enable(void)
{
    __asm__ volatile("csrw satp, %0" : : "r"(kernel_satp) : "memory");
    __asm__ volatile("sfence.vma zero, zero" : : : "memory");
    __asm__ volatile("csrs sstatus, %0" : : "r"(SSTATUS_SUM) : "memory");
}

int vm_space_create_image(struct vm_space *space, u8 slot,
                          const void *src, u32 size)
{
    if (space == 0 || src == 0 || slot >= VM_SPACE_MAX ||
        size > VM_USER_CODE_SIZE)
        return -1;

    memzero(space_code[slot], VM_USER_CODE_SIZE);
    memzero(space_stack[slot], 4096u);
    if (size != 0)
        memcopy(space_code[slot], src, size);

    build_root(space_roots[slot], space_l1[slot],
               (u32)space_code[slot], (u32)space_stack[slot]);

    space->root_pa = (u32)space_roots[slot];
    space->l1_pa = (u32)space_l1[slot];
    space->code_pa = (u32)space_code[slot];
    space->stack_pa = (u32)space_stack[slot];
    space->slot = slot;
    space->used = 1;
    space->reserved = 0;
    return 0;
}

int vm_space_clone(struct vm_space *dst, const struct vm_space *src, u8 slot)
{
    if (dst == 0 || src == 0 || !src->used || slot >= VM_SPACE_MAX ||
        src->code_pa == 0 || src->stack_pa == 0)
        return -1;

    memcopy(space_code[slot], (const void *)src->code_pa,
            VM_USER_CODE_SIZE);
    memcopy(space_stack[slot], (const void *)src->stack_pa, 4096u);

    build_root(space_roots[slot], space_l1[slot],
               (u32)space_code[slot], (u32)space_stack[slot]);

    dst->root_pa = (u32)space_roots[slot];
    dst->l1_pa = (u32)space_l1[slot];
    dst->code_pa = (u32)space_code[slot];
    dst->stack_pa = (u32)space_stack[slot];
    dst->slot = slot;
    dst->used = 1;
    dst->reserved = 0;
    return 0;
}

void vm_space_free(struct vm_space *space)
{
    if (space == 0)
        return;
    vm_space_reset(space);
}

void vm_space_activate(const struct vm_space *space)
{
    u32 satp = kernel_satp;

    if (space != 0 && space->used)
        satp = SATP_SV32 | (space->root_pa >> 12);
    __asm__ volatile("csrw satp, %0" : : "r"(satp) : "memory");
    __asm__ volatile("sfence.vma zero, zero" : : : "memory");
}

int vm_space_code_writable(struct vm_space *space)
{
    if (space == 0 || !space->used || space->slot >= VM_SPACE_MAX)
        return -1;
    space_l1[space->slot][0] = pte_page(space->code_pa, PTE_U_RW);
    __asm__ volatile("sfence.vma zero, zero" : : : "memory");
    return 0;
}

int vm_space_code_executable(struct vm_space *space)
{
    if (space == 0 || !space->used || space->slot >= VM_SPACE_MAX)
        return -1;
    space_l1[space->slot][0] = pte_page(space->code_pa, PTE_U_RX);
    __asm__ volatile("sfence.vma zero, zero" : : : "memory");
    __asm__ volatile("fence.i" : : : "memory");
    return 0;
}
