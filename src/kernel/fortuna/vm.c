#include "vm.h"

#include "platform.h"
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
#define PTE_INDEX(va) (((va) >> 12) & 0x3ffu)
#define WINDOW_OF(va) (((va) >> 22) - (VM_USER_CODE_BASE >> 22))

/*
 * 内核页表只映射 S-mode 需要的东西：
 * - PLIC、UART；
 * - PLATFORM_RAM_BASE 起的内核大页（默认 4 页，16 MiB）。分片机存储与每台
 *   分片机的静态页都是编译期数组，BSS 已经越过第一个 4 MiB 大页，映射少了
 *   会在访问池尾时直接掉进无处理器的 S-mode page fault，表现为启动后静默卡住；
 * - 0x81000000 的引导镜像大页，启动时用来把 .user 拷进每进程页帧。
 * 用户进程页表使用独立的根页表和四张二级页表，用户代码/栈 VA 固定，
 * 堆是虚拟内存区，页由分片机存储在缺页时兑现。
 */

static u32 kernel_pt[1024] __attribute__((aligned(4096)));

static u32 space_roots[VM_SPACE_MAX][1024] __attribute__((aligned(4096)));
static u32 space_l1[VM_SPACE_MAX][VM_L1_COUNT][1024]
    __attribute__((aligned(4096)));
static u8 space_code[VM_SPACE_MAX][VM_USER_CODE_SIZE]
    __attribute__((aligned(4096)));
static u8 space_stack[VM_SPACE_MAX][4096] __attribute__((aligned(4096)));

/*
 * 分片机存储：位图 1 = 已交付。空了即 OOM，没有第二来源。
 *
 * 池本身不一定在 BSS 里。QEMU 的 DRAM 够，直接开静态数组；SRAM 只有
 * 512 KB 的板子放不下 4 MiB 池，改由平台给一段物理内存（S31 上是 PSRAM
 * 窗口），访问前必须先由平台建好映射。管理逻辑不区分这两种情况。
 */
#if PLATFORM_POOL_STATIC
static u8 frame_pool[VM_FRAME_COUNT][VM_FRAME_SIZE]
    __attribute__((aligned(4096)));
#define VM_FRAME_BASE ((u32)frame_pool)
#else
#define VM_FRAME_BASE (PLATFORM_POOL_BASE)
#endif
#define FRAME_PTR(i) ((u8 *)(VM_FRAME_BASE + (u32)(i) * VM_FRAME_SIZE))
#define FRAME_WORDS ((VM_FRAME_COUNT + 31u) / 32u)
static u32 frame_bits[FRAME_WORDS];

static u32 kernel_satp;

static u32 pte_megapage(u32 pa, u32 flags)
{
    return ((pa >> 12) << 10) | flags;
}

static u32 pte_page(u32 pa, u32 flags)
{
    return ((pa >> 12) << 10) | flags;
}

static u32 pte_addr(u32 pte)
{
    return (pte >> 10) << 12;
}

static void map_kernel(u32 *root)
{
    u32 i;

    for (i = 0; i < PLATFORM_KERNEL_MAP_PAGES; i++) {
        u32 base = PLATFORM_RAM_BASE + i * 0x400000u;

        root[base >> 22] = pte_megapage(base, PTE_S_RWX);
    }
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

static int pa_in_pool(u32 pa)
{
    return pa >= VM_FRAME_BASE && pa < VM_FRAME_BASE + VM_FRAME_BYTES;
}

static int frame_alloc(u32 *pa)
{
    u32 i;

    for (i = 0; i < VM_FRAME_COUNT; i++) {
        u32 bit = 1u << (i & 31u);

        if ((frame_bits[i >> 5] & bit) != 0)
            continue;
        frame_bits[i >> 5] |= bit;
        memzero(FRAME_PTR(i), VM_FRAME_SIZE);
        *pa = (u32)FRAME_PTR(i);
        return 0;
    }
    return -1;
}

static void frame_free(u32 pa)
{
    u32 i;

    if (!pa_in_pool(pa))
        return;
    i = (pa - VM_FRAME_BASE) / VM_FRAME_SIZE;
    frame_bits[i >> 5] &= ~(1u << (i & 31u));
}

static void svma(void)
{
    __asm__ volatile("sfence.vma zero, zero" : : : "memory");
}

static void build_root(u32 *root, u32 l1[VM_L1_COUNT][1024],
                       u32 code_pa, u32 stack_pa)
{
    u32 i;

    for (i = 0; i < 1024u; i++)
        root[i] = 0;
    for (i = 0; i < VM_L1_COUNT; i++) {
        u32 j;

        for (j = 0; j < 1024u; j++)
            l1[i][j] = 0;
        root[USER_ROOT_INDEX + i] = pte_page((u32)l1[i], PTE_V);
    }

    root[PLATFORM_PLIC_BASE >> 22] = pte_megapage(PLATFORM_PLIC_BASE, PTE_S_RW);
    root[PLATFORM_UART_BASE >> 22] = pte_megapage(PLATFORM_UART_BASE, PTE_S_RW);
    map_kernel(root);
    root[VM_PCIE_ECAM_BASE >> 22] = pte_megapage(VM_PCIE_ECAM_BASE, PTE_S_RW);
    root[VM_PCIE_MMIO_BASE >> 22] = pte_megapage(VM_PCIE_MMIO_BASE, PTE_S_RW);

    for (i = 0; i < USER_CODE_PAGES; i++)
        l1[0][i] = pte_page(code_pa + i * 4096u, PTE_U_RX);
    /*
     * F003.24：代码最后一页和栈之间留一页未映射 guard；栈向下越界
     * 会先触发 U-mode page fault，而不是覆盖代码页。
     */
    l1[0][USER_CODE_PAGES + 1] = pte_page(stack_pa, PTE_U_RW);
}

void vm_init(void)
{
    u32 i;

    for (i = 0; i < 1024u; i++)
        kernel_pt[i] = 0;

    kernel_pt[PLATFORM_PLIC_BASE >> 22] =
        pte_megapage(PLATFORM_PLIC_BASE, PTE_S_RW);
    kernel_pt[PLATFORM_UART_BASE >> 22] =
        pte_megapage(PLATFORM_UART_BASE, PTE_S_RW);
    map_kernel(kernel_pt);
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
    svma();
    __asm__ volatile("csrs sstatus, %0" : : "r"(SSTATUS_SUM) : "memory");
}

int vm_space_create_image(struct vm_space *space, u8 slot,
                          const void *src, u32 size)
{
    if (space == 0 || slot >= VM_SPACE_MAX ||
        size > VM_USER_CODE_SIZE || (src == 0 && size != 0))
        return -1;

    memzero(space_code[slot], VM_USER_CODE_SIZE);
    memzero(space_stack[slot], 4096u);
    if (size != 0)
        memcopy(space_code[slot], src, size);

    build_root(space_roots[slot], space_l1[slot],
               (u32)space_code[slot], (u32)space_stack[slot]);

    space->root_pa = (u32)space_roots[slot];
    space->code_pa = (u32)space_code[slot];
    space->stack_pa = (u32)space_stack[slot];
    space->slot = slot;
    space->used = 1;
    space->reserved = 0;

    {
        unsigned int i;

        for (i = 0; i < VM_L1_COUNT; i++)
            space->l1_pa[i] = (u32)space_l1[slot][i];
        for (i = 0; i < VM_AREA_MAX; i++) {
            space->area[i].base = 0;
            space->area[i].size = 0;
            space->area[i].prot = 0;
            space->area[i].used = 0;
        }
    }

    /* 每台分片机默认许下整段堆的虚拟内存，物理一个字节都不占。 */
    (void)vm_reserve(space, VM_HEAP_BASE, VM_HEAP_SIZE,
                     VM_PROT_READ | VM_PROT_WRITE);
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
    dst->code_pa = (u32)space_code[slot];
    dst->stack_pa = (u32)space_stack[slot];
    dst->slot = slot;
    dst->used = 1;
    dst->reserved = 0;

    {
        unsigned int i;

        for (i = 0; i < VM_L1_COUNT; i++)
            dst->l1_pa[i] = (u32)space_l1[slot][i];
        /* 虚拟内存照抄：fork 出来的分片机继承同样的地址空间形状。 */
        for (i = 0; i < VM_AREA_MAX; i++)
            dst->area[i] = src->area[i];

        /*
         * 父进程已经兑现的页要真的复制：fork 的语义是子进程拿到同样的
         * 内容，不是同一片零页。还没兑现的部分继续留在虚拟内存里。
         */
        for (i = 0; i < VM_L1_COUNT; i++) {
            const u32 *pl1 = (const u32 *)src->l1_pa[i];
            u32 *cl1 = space_l1[slot][i];
            u32 k;

            for (k = 0; k < 1024u; k++) {
                u32 pa;

                if ((pl1[k] & PTE_V) == 0 || !pa_in_pool(pte_addr(pl1[k])))
                    continue;
                if (frame_alloc(&pa) != 0) {
                    vm_space_free(dst);   /* 池空：把这次已经拿到的片还回去 */
                    return -1;
                }
                memcopy((void *)pa, (const void *)pte_addr(pl1[k]),
                        VM_FRAME_SIZE);
                cl1[k] = pte_page(pa, pl1[k] & 0x3ffu);
            }
        }
    }
    return 0;
}

void vm_space_free(struct vm_space *space)
{
    unsigned int w;
    u32 i;

    if (space == 0)
        return;

    /* 只回收分片机存储里的片；代码与栈是静态页，不归存储管。 */
    if (space->used && space->slot < VM_SPACE_MAX) {
        for (w = 0; w < VM_L1_COUNT; w++) {
            u32 *l1 = space_l1[space->slot][w];

            for (i = 0; i < 1024u; i++) {
                if ((l1[i] & PTE_V) != 0 && pa_in_pool(pte_addr(l1[i])))
                    frame_free(pte_addr(l1[i]));
            }
        }
    }
    vm_space_reset(space);
}

void vm_space_activate(const struct vm_space *space)
{
    u32 satp = kernel_satp;

    if (space != 0 && space->used)
        satp = SATP_SV32 | (space->root_pa >> 12);
    __asm__ volatile("csrw satp, %0" : : "r"(satp) : "memory");
    svma();
}

int vm_space_code_writable(struct vm_space *space)
{
    if (space == 0 || !space->used || space->slot >= VM_SPACE_MAX)
        return -1;
    space_l1[space->slot][0][0] = pte_page(space->code_pa, PTE_U_RW);
    svma();
    return 0;
}

int vm_space_code_executable(struct vm_space *space)
{
    if (space == 0 || !space->used || space->slot >= VM_SPACE_MAX)
        return -1;
    space_l1[space->slot][0][0] = pte_page(space->code_pa, PTE_U_RX);
    svma();
    __asm__ volatile("fence.i" : : : "memory");
    return 0;
}

int vm_reserve(struct vm_space *space, u32 va, u32 size, u32 prot)
{
    unsigned int i;

    if (space == 0 || !space->used || size == 0)
        return -1;
    if (va < VM_HEAP_BASE || va >= VM_HEAP_END || size > VM_HEAP_END - va)
        return -1;
    if (va % VM_FRAME_SIZE != 0)
        return -1;

    for (i = 0; i < VM_AREA_MAX; i++) {
        if (!space->area[i].used) {
            space->area[i].base = va;
            space->area[i].size = size;
            space->area[i].prot = prot;
            space->area[i].used = 1;
            return 0;
        }
    }
    return -1;
}

int vm_fault(struct vm_space *space, u32 va, int write)
{
    unsigned int i;
    u32 window;
    u32 idx;
    u32 pa = 0;
    u32 *l1;

    if (space == 0 || !space->used)
        return -1;

    for (i = 0; i < VM_AREA_MAX; i++) {
        const struct vm_area *a = &space->area[i];

        if (!a->used)
            continue;
        if (va >= a->base && va < a->base + a->size) {
            if (write && (a->prot & VM_PROT_WRITE) == 0)
                return -1;
            goto promised;
        }
    }
    return -1;

promised:
    window = WINDOW_OF(va);
    if (window >= VM_L1_COUNT || space->l1_pa[window] == 0)
        return -1;

    l1 = (u32 *)space->l1_pa[window];
    idx = PTE_INDEX(va);
    if ((l1[idx] & PTE_V) != 0)
        return 0;                   /* 已经被别的访问兑现过 */

    if (frame_alloc(&pa) != 0)
        return -1;                  /* 池空：这是真的没有内存了 */

    l1[idx] = pte_page(pa, PTE_U_RW);
    svma();
    return 0;
}

u32 vm_frame_total(void)
{
    return VM_FRAME_COUNT;
}

u32 vm_frame_used(void)
{
    u32 i;
    u32 n = 0;

    for (i = 0; i < VM_FRAME_COUNT; i++) {
        if ((frame_bits[i >> 5] & (1u << (i & 31u))) != 0)
            n++;
    }
    return n;
}

u32 vm_committed(const struct vm_space *space)
{
    unsigned int w;
    u32 i;
    u32 n = 0;

    if (space == 0 || !space->used)
        return 0;
    for (w = 0; w < VM_L1_COUNT; w++) {
        const u32 *l1 = (const u32 *)space->l1_pa[w];

        if (l1 == 0)
            continue;
        for (i = 0; i < 1024u; i++) {
            if ((l1[i] & PTE_V) != 0 && pa_in_pool(pte_addr(l1[i])))
                n++;
        }
    }
    return n * VM_FRAME_SIZE;
}
