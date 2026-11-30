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

#define USER_CODE 0x81000000u
#define USER_STACK 0x81002000u

/*
 * Sv32 页表：
 * - 0x0c000000 / 0x10000000：PLIC、UART，S-mode 可访问。
 * - 0x80000000：内核 4 MiB 大页。
 * - 0x81000000：二级页表，两页用户代码和一页用户栈。
 * 其余内核用不到的地址不映射。
 */
static u32 root_pt[1024] __attribute__((aligned(4096)));
static u32 user_l1[1024] __attribute__((aligned(4096)));

static u32 pte_megapage(u32 pa, u32 flags)
{
    return ((pa >> 12) << 10) | flags;
}

static u32 pte_page(u32 pa, u32 flags)
{
    return ((pa >> 12) << 10) | flags;
}

void vm_init(void)
{
    u32 i;

    for (i = 0; i < 1024u; i++) {
        root_pt[i] = 0;
        user_l1[i] = 0;
    }

    root_pt[0x0c000000u >> 22] = pte_megapage(0x0c000000u, PTE_S_RW);
    root_pt[0x10000000u >> 22] = pte_megapage(0x10000000u, PTE_S_RW);
    root_pt[0x80000000u >> 22] = pte_megapage(0x80000000u, PTE_S_RWX);

    root_pt[0x81000000u >> 22] =
        ((u32)user_l1 >> 12) << 10 | PTE_V;
    user_l1[0] = pte_page(USER_CODE, PTE_U_RX);
    user_l1[1] = pte_page(USER_CODE + 0x1000u, PTE_U_RX);
    user_l1[2] = pte_page(USER_STACK, PTE_U_RW);
}

void vm_enable(void)
{
    u32 satp = SATP_SV32 | ((u32)root_pt >> 12);

    __asm__ volatile("csrw satp, %0" : : "r"(satp) : "memory");
    __asm__ volatile("sfence.vma zero, zero" : : : "memory");
    __asm__ volatile("csrs sstatus, %0" : : "r"(SSTATUS_SUM) : "memory");
}

void vm_user_code_writable(void)
{
    user_l1[0] = pte_page(USER_CODE, PTE_U_RW);
    __asm__ volatile("sfence.vma zero, zero" : : : "memory");
}

void vm_user_code_executable(void)
{
    user_l1[0] = pte_page(USER_CODE, PTE_U_RX);
    __asm__ volatile("sfence.vma zero, zero" : : : "memory");
    __asm__ volatile("fence.i" : : : "memory");
}
