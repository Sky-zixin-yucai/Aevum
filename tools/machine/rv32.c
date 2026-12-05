/*
 * RV32 机器本体：内存、CSR、三个设备、取指执行。
 *
 * 只实现 fortuna 实际用到的东西：RV32IMAC、S/U 两级、Sv32、UART、
 * CLINT 的 mtime/mtimecmp、PLIC 的寄存器窗口（中断不产生，因为 virtio
 * 还没接）。virtio 窗口读回全 1，让内核的探测自己失败并降级。
 */
#include "rv32.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SSTATUS_SIE 0x2u
#define SSTATUS_SPIE 0x20u
#define SSTATUS_SPP 0x100u

#define MIP_SSIP 0x2u
#define MIP_STIP 0x20u
#define MIP_SEIP 0x200u
#define MIP_MTIP 0x80u

#define CAUSE_ECALL_U 8u
#define CAUSE_ECALL_S 9u
#define CAUSE_LOAD_PAGE 13u
#define CAUSE_STORE_PAGE 15u
#define CAUSE_FETCH_PAGE 12u

#define ACC_FETCH 0
#define ACC_LOAD 1
#define ACC_STORE 2

static uint32_t csr_read(struct machine *m, uint32_t addr)
{
    switch (addr) {
    case 0x100: return m->mstatus; /* sstatus */
    case 0x104: return m->mie;     /* sie */
    case 0x105: return m->stvec;
    case 0x140: return m->sscratch;
    case 0x141: return m->sepc;
    case 0x142: return m->scause;
    case 0x143: return m->stval;
    case 0x144: return m->mip;     /* sip */
    case 0x180: return m->satp;
    case 0x300: return m->mstatus;
    case 0x302: return m->medeleg;
    case 0x303: return m->mideleg;
    case 0x304: return m->mie;
    case 0x305: return m->mtvec;
    case 0x306: return m->mcounteren;
    case 0x340: return m->mscratch;
    case 0x341: return m->mepc;
    case 0x342: return m->mcause;
    case 0x343: return m->mtval;
    case 0x344: return m->mip;
    case 0xc00: return (uint32_t)m->mtime;             /* cycle */
    case 0xc01: return (uint32_t)m->mtime;             /* time */
    case 0xc80: return 0;                              /* cycleh */
    case 0xc81: return (uint32_t)(m->mtime >> 32);     /* timeh */
    default: return 0;
    }
}

static void csr_write(struct machine *m, uint32_t addr, uint32_t v)
{
    switch (addr) {
    case 0x100: m->mstatus = v; break;
    case 0x104: m->mie = v; break;
    case 0x105: m->stvec = v; break;
    case 0x140: m->sscratch = v; break;
    case 0x141: m->sepc = v; break;
    case 0x142: m->scause = v; break;
    case 0x143: m->stval = v; break;
    case 0x144: m->mip = v; break;
    case 0x180:
        if (getenv("MCSR") && m->satp != v) {
            uint32_t mem = 0;
            memcpy(&mem, m->ram + (0x802df000u - MACHINE_RAM_BASE), 4);
            fprintf(stderr, "  [csr] satp 0x%08x -> 0x%08x (pc=0x%08x) mem@802df000=0x%08x\n",
                    m->satp, v, m->pc, mem);
        }
        m->satp = v;
        break;
    case 0x300: m->mstatus = v; break;
    case 0x302: m->medeleg = v; break;
    case 0x303: m->mideleg = v; break;
    case 0x304: m->mie = v; break;
    case 0x305: m->mtvec = v; break;
    case 0x306: m->mcounteren = v; break;
    case 0x340: m->mscratch = v; break;
    case 0x341: m->mepc = v; break;
    case 0x342: m->mcause = v; break;
    case 0x343: m->mtval = v; break;
    case 0x344: m->mip = v; break;
    default: break;
    }
}

void machine_init(struct machine *m)
{
    memset(m, 0, sizeof(*m));
    m->ram = (uint8_t *)calloc(1, MACHINE_RAM_SIZE);
    m->priv = PRIV_S;
    m->mtimecmp = ~0ull;
    m->mstatus = 0;
}

void machine_push_rx(struct machine *m, uint8_t c)
{
    uint32_t next = (m->rx_head + 1u) % MACHINE_RX_MAX;

    if (next == m->rx_tail)
        return;
    m->rx[m->rx_head] = c;
    m->rx_head = next;
}

int machine_rx_empty(const struct machine *m)
{
    return m->rx_head == m->rx_tail;
}

/* ------------------------------------------------------------------ */
/* 物理访存                                                            */
/* ------------------------------------------------------------------ */

static int in_ram(uint32_t addr)
{
    return addr >= MACHINE_RAM_BASE && addr - MACHINE_RAM_BASE < MACHINE_RAM_SIZE;
}

void (*machine_uart_hook)(uint8_t ch);

static void uart_out(struct machine *m, uint8_t ch)
{
    m->uart_writes++;
    if (machine_uart_hook)
        machine_uart_hook(ch);
    else
        fputc(ch, stdout);
}

static uint32_t dev_load32(struct machine *m, uint32_t addr, int *fault)
{
    if (addr >= MACHINE_CLINT_BASE && addr < MACHINE_CLINT_BASE + 0x10000u) {
        uint32_t off = addr - MACHINE_CLINT_BASE;
        if (off == 0x2000) return (uint32_t)m->mtime;
        if (off == 0x2004) return (uint32_t)(m->mtime >> 32);
        if (off == 0x4000) return (uint32_t)m->mtimecmp;
        if (off == 0x4004) return (uint32_t)(m->mtimecmp >> 32);
        return 0;
    }
    if (addr >= MACHINE_PLIC_BASE && addr < MACHINE_PLIC_BASE + 0x4000000u)
        return 0;
    if (addr >= MACHINE_VIRTIO_BASE && addr < MACHINE_VIRTIO_BASE + 0x8000u)
        return 0xffffffffu; /* 没有 virtio 设备 */
    if (addr >= 0x30000000u && addr < 0x40000000u)
        return 0; /* PCIe ECAM：没有总线，读全 0 */
    if (addr >= MACHINE_UART_BASE && addr < MACHINE_UART_BASE + 0x100u) {
        uint32_t off = addr - MACHINE_UART_BASE;
        if (off == 0x0) {
            if (m->rx_head != m->rx_tail) {
                uint8_t c = m->rx[m->rx_tail];
                m->rx_tail = (m->rx_tail + 1u) % MACHINE_RX_MAX;
                return c;
            }
            return 0;
        }
        if (off == 0x5)
            return (m->rx_head != m->rx_tail) ? 0x61u : 0x60u; /* LSR */
        return 0;
    }
    (void)m;
    *fault = 1;
    return 0;
}

static void dev_store(struct machine *m, uint32_t addr, uint32_t v, int size,
                      int *fault)
{
    if (addr >= MACHINE_CLINT_BASE && addr < MACHINE_CLINT_BASE + 0x10000u) {
        uint32_t off = addr - MACHINE_CLINT_BASE;
        if (off == 0x4000) {
            m->mtimecmp = (m->mtimecmp & 0xffffffff00000000ull) | v;
            m->mip &= ~MIP_MTIP;
            return;
        }
        if (off == 0x4004) {
            m->mtimecmp = (m->mtimecmp & 0xffffffffull) | ((uint64_t)v << 32);
            m->mip &= ~MIP_MTIP;
            return;
        }
        return;
    }
    if (addr >= MACHINE_PLIC_BASE && addr < MACHINE_PLIC_BASE + 0x4000000u)
        return;
    if (addr >= MACHINE_VIRTIO_BASE && addr < MACHINE_VIRTIO_BASE + 0x8000u)
        return;
    if (addr >= 0x30000000u && addr < 0x40000000u)
        return; /* PCIe ECAM */
    if (addr >= MACHINE_UART_BASE && addr < MACHINE_UART_BASE + 0x100u) {
        uint32_t off = addr - MACHINE_UART_BASE;
        if (off == 0x0 && size <= 1)
            uart_out(m, (uint8_t)v);
        return;
    }
    *fault = 1;
}

/* ------------------------------------------------------------------ */
/* Sv32 地址翻译                                                        */
/* ------------------------------------------------------------------ */

static uint32_t pa_load32(struct machine *m, uint32_t pa, int *fault)
{
    uint32_t v;

    if (pa < MACHINE_RAM_BASE || pa - MACHINE_RAM_BASE + 4u > MACHINE_RAM_SIZE) {
        *fault = 1;
        return 0;
    }
    memcpy(&v, m->ram + (pa - MACHINE_RAM_BASE), 4);
    return v;
}

static int translate(struct machine *m, uint32_t va, int acc, uint32_t *pa)
{
    uint32_t mode = m->satp >> 31;
    uint32_t root;
    uint32_t vpn1, vpn0, pte, ppn;
    int fault = 0;

    if (mode == 0 || m->priv == PRIV_M) {
        *pa = va;
        return 0;
    }

    root = (m->satp & 0x3fffffu) << 12;
    vpn1 = (va >> 22) & 0x3ffu;
    vpn0 = (va >> 12) & 0x3ffu;

    pte = pa_load32(m, root + vpn1 * 4u, &fault);
    if (fault || (pte & 1u) == 0)
        return -1;
    if ((pte & 0xeu) != 0) { /* 4 MiB 叶 */
        ppn = (pte >> 10) & 0x3fffffu;
        *pa = (ppn << 12) + (va & 0x3fffffu);
        return 0;
    }
    pte = pa_load32(m, (((pte >> 10) & 0x3fffffu) << 12) + vpn0 * 4u, &fault);
    if (fault || (pte & 1u) == 0)
        return -1;
    if ((pte & 0xeu) == 0)
        return -1;
    (void)acc;
    ppn = (pte >> 10) & 0x3fffffu;
    *pa = (ppn << 12) + (va & 0xfffu);
    return 0;
}

static int is_mmio(uint32_t addr)
{
    return (addr >= MACHINE_CLINT_BASE && addr < MACHINE_CLINT_BASE + 0x10000u) ||
           (addr >= MACHINE_PLIC_BASE && addr < MACHINE_PLIC_BASE + 0x4000000u) ||
           (addr >= MACHINE_UART_BASE && addr < MACHINE_UART_BASE + 0x100u) ||
           (addr >= MACHINE_VIRTIO_BASE && addr < MACHINE_VIRTIO_BASE + 0x8000u) ||
           (addr >= 0x30000000u && addr < 0x40000000u);
}

uint8_t machine_load8(struct machine *m, uint32_t addr, int *fault)
{
    uint32_t pa;

    if (is_mmio(addr))
        return (uint8_t)dev_load32(m, addr, fault);
    if (translate(m, addr, ACC_LOAD, &pa) != 0 || !in_ram(pa)) {
        *fault = 1;
        return 0;
    }
    return m->ram[pa - MACHINE_RAM_BASE];
}

uint16_t machine_load16(struct machine *m, uint32_t addr, int *fault)
{
    uint32_t lo = machine_load8(m, addr, fault);
    uint32_t hi;

    if (*fault)
        return 0;
    hi = machine_load8(m, addr + 1, fault);
    return (uint16_t)(lo | (hi << 8));
}

uint32_t machine_load32(struct machine *m, uint32_t addr, int *fault)
{
    uint32_t pa;

    if (is_mmio(addr))
        return dev_load32(m, addr, fault);
    if (translate(m, addr, ACC_LOAD, &pa) != 0 || !in_ram(pa)) {
        *fault = 1;
        return 0;
    }
    {
        uint32_t v;
        memcpy(&v, m->ram + (pa - MACHINE_RAM_BASE), 4);
        return v;
    }
}

void machine_store8(struct machine *m, uint32_t addr, uint8_t v, int *fault)
{
    uint32_t pa;

    if (is_mmio(addr)) {
        dev_store(m, addr, v, 1, fault);
        return;
    }
    if (translate(m, addr, ACC_STORE, &pa) != 0 || !in_ram(pa)) {
        *fault = 1;
        return;
    }
    m->ram[pa - MACHINE_RAM_BASE] = v;
}

void machine_store16(struct machine *m, uint32_t addr, uint16_t v, int *fault)
{
    machine_store8(m, addr, (uint8_t)(v & 0xff), fault);
    if (!*fault)
        machine_store8(m, addr + 1, (uint8_t)(v >> 8), fault);
}

void machine_store32(struct machine *m, uint32_t addr, uint32_t v, int *fault)
{
    uint32_t pa;

    if (is_mmio(addr)) {
        dev_store(m, addr, v, 4, fault);
        return;
    }
    if (translate(m, addr, ACC_STORE, &pa) != 0 || !in_ram(pa)) {
        *fault = 1;
        return;
    }
    memcpy(m->ram + (pa - MACHINE_RAM_BASE), &v, 4);
}

/* ------------------------------------------------------------------ */
/* ELF 加载                                                            */
/* ------------------------------------------------------------------ */

int machine_load_elf(struct machine *m, const char *path)
{
    FILE *f = fopen(path, "rb");
    uint8_t eh[52];
    uint32_t phoff, entry;
    uint16_t phentsize, phnum;
    uint32_t i;

    if (f == 0) {
        fprintf(stderr, "machine: cannot open %s\n", path);
        return -1;
    }
    if (fread(eh, 1, sizeof(eh), f) != sizeof(eh) || eh[0] != 0x7f ||
        eh[1] != 'E' || eh[2] != 'L' || eh[3] != 'F') {
        fprintf(stderr, "machine: %s is not an ELF\n", path);
        fclose(f);
        return -1;
    }
    if (eh[4] != 1) {
        fprintf(stderr, "machine: only ELF32 is supported\n");
        fclose(f);
        return -1;
    }
    memcpy(&entry, eh + 24, 4);
    memcpy(&phoff, eh + 28, 4);
    memcpy(&phentsize, eh + 42, 2);
    memcpy(&phnum, eh + 44, 2);

    for (i = 0; i < phnum; i++) {
        uint8_t ph[32];
        uint32_t type, off, paddr, filesz, memsz;

        if (fseek(f, (long)(phoff + i * phentsize), SEEK_SET) != 0)
            break;
        if (fread(ph, 1, sizeof(ph), f) != sizeof(ph))
            break;
        memcpy(&type, ph + 0, 4);
        memcpy(&off, ph + 4, 4);
        memcpy(&paddr, ph + 12, 4);
        memcpy(&filesz, ph + 16, 4);
        memcpy(&memsz, ph + 20, 4);

        if (type != 1 || memsz == 0)
            continue;
        if (getenv("MLOAD"))
            fprintf(stderr, "  load ph%u off=0x%x paddr=0x%08x filesz=0x%x memsz=0x%x\n",
                    (unsigned)i, off, paddr, filesz, memsz);
        if (paddr < MACHINE_RAM_BASE ||
            paddr - MACHINE_RAM_BASE >= MACHINE_RAM_SIZE) {
            fprintf(stderr, "machine: segment at 0x%08x is outside RAM\n", paddr);
            fclose(f);
            return -1;
        }
        if (filesz) {
            if (fseek(f, (long)off, SEEK_SET) != 0)
                break;
            if (fread(m->ram + (paddr - MACHINE_RAM_BASE), 1, filesz, f) != filesz) {
                fprintf(stderr, "machine: short read on segment\n");
                fclose(f);
                return -1;
            }
        }
        if (memsz > filesz)
            memset(m->ram + (paddr - MACHINE_RAM_BASE) + filesz, 0, memsz - filesz);
    }

    fclose(f);
    m->pc = entry;
    fprintf(stderr, "machine: entry 0x%08x\n", entry);
    return 0;
}

/* ------------------------------------------------------------------ */
/* trap                                                                */
/* ------------------------------------------------------------------ */

unsigned long long g_traps;

static void trap_to_s(struct machine *m, uint32_t cause, uint32_t tval,
                      uint32_t epc)
{
    static int trap_log = -1;
    uint32_t status = m->mstatus;

    /* 中断风暴排查用：MTRAP=1 才打，默认静默。 */
    if (trap_log < 0)
        trap_log = getenv("MTRAP") != NULL;
    if (trap_log)
        fprintf(stderr, "[trap] cause=0x%08x tval=0x%08x epc=0x%08x stvec=0x%08x\n",
                cause, tval, epc, m->stvec);

    m->sepc = epc;
    m->scause = cause;
    m->stval = tval;
    status &= ~(SSTATUS_SPIE | SSTATUS_SPP);
    if (status & SSTATUS_SIE)
        status |= SSTATUS_SPIE;
    if (m->priv == PRIV_S)
        status |= SSTATUS_SPP;
    status &= ~SSTATUS_SIE;
    m->mstatus = status;
    m->priv = PRIV_S;
    m->pc = m->stvec & ~3u;
}

static void trap_mem_fault(struct machine *m, uint32_t addr, int acc)
{
    uint32_t cause = (acc == ACC_STORE) ? CAUSE_STORE_PAGE
                    : (acc == ACC_FETCH) ? CAUSE_FETCH_PAGE
                                         : CAUSE_LOAD_PAGE;
    trap_to_s(m, cause, addr, m->pc);
}

/* ------------------------------------------------------------------ */
/* 执行                                                                */
/* ------------------------------------------------------------------ */
static uint32_t xr(struct machine *m, uint32_t i)
{
    return i ? m->x[i] : 0u;
}

static void xw(struct machine *m, uint32_t i, uint32_t v)
{
    if (i)
        m->x[i] = v;
}

static int32_t sext(uint32_t v, int bits)
{
    uint32_t mask = 1u << (bits - 1);
    v &= (bits == 32) ? 0xffffffffu : ((1u << bits) - 1u);
    return (int32_t)((v ^ mask) - mask);
}

/* 拼 32 位指令的字段，避免手写位序出错。 */
static uint32_t enc_i(uint32_t op, uint32_t rd, uint32_t f3, uint32_t rs1, int32_t imm)
{
    return op | (rd << 7) | (f3 << 12) | (rs1 << 15) | (((uint32_t)imm & 0xfffu) << 20);
}

static uint32_t enc_s(uint32_t f3, uint32_t rs1, uint32_t rs2, int32_t imm)
{
    uint32_t u = (uint32_t)imm;
    return 0x23u | (f3 << 12) | (rs1 << 15) | (rs2 << 20) |
           ((u & 0x1fu) << 7) | (((u >> 5) & 0x7fu) << 25);
}

static uint32_t enc_b(uint32_t f3, uint32_t rs1, uint32_t rs2, int32_t imm)
{
    uint32_t u = (uint32_t)imm;
    return 0x63u | (f3 << 12) | (rs1 << 15) | (rs2 << 20) |
           (((u >> 11) & 1u) << 7) | (((u >> 1) & 0xfu) << 8) |
           (((u >> 5) & 0x3fu) << 25) | (((u >> 12) & 1u) << 31);
}

static uint32_t enc_j(uint32_t rd, int32_t imm)
{
    uint32_t u = (uint32_t)imm;
    return 0x6fu | (rd << 7) | (((u >> 20) & 1u) << 31) |
           (((u >> 1) & 0x3ffu) << 21) | (((u >> 11) & 1u) << 20) |
           (((u >> 12) & 0xffu) << 12);
}

static uint32_t enc_u(uint32_t op, uint32_t rd, int32_t imm)
{
    return op | (rd << 7) | ((uint32_t)imm & 0xfffff000u);
}

/*
 * 压缩指令按 RVC 规范取出立即数，再展开成等价 32 位指令。
 * 立即数的位序是这张表里最容易写错的地方，全部按手册逐位拼。
 */
static uint32_t expand_c(struct machine *m, uint16_t c)
{
    uint32_t q = c & 3u;
    uint32_t f3 = (c >> 13) & 7u;
    uint32_t rd = (c >> 7) & 0x1fu;
    uint32_t rs2 = (c >> 2) & 0x1fu;
    uint32_t rdp = 8u + ((c >> 2) & 7u);
    uint32_t rs1p = 8u + ((c >> 7) & 7u);

    (void)m;

    if (q == 0) {
        switch (f3) {
        case 0: { /* c.addi4spn: imm[9:6]=c[10:7], imm[5:4]=c[12:11], imm[3]=c[5], imm[2]=c[6] */
            uint32_t imm = (((uint32_t)c >> 7) & 0xfu) << 6;
            imm |= (((uint32_t)c >> 11) & 3u) << 4;
            imm |= (((uint32_t)c >> 5) & 1u) << 3;
            imm |= (((uint32_t)c >> 6) & 1u) << 2;
            if (imm == 0)
                return 0;
            return enc_i(0x13u, rdp, 0u, 2u, (int32_t)imm);
        }
        case 2: { /* c.lw: imm[5:3]=c[12:10], imm[2]=c[6], imm[6]=c[5] */
            uint32_t imm = (((uint32_t)c >> 10) & 7u) << 3;
            imm |= (((uint32_t)c >> 6) & 1u) << 2;
            imm |= (((uint32_t)c >> 5) & 1u) << 6;
            return enc_i(0x03u, rdp, 2u, rs1p, (int32_t)imm);
        }
        case 6: { /* c.sw */
            uint32_t imm = (((uint32_t)c >> 10) & 7u) << 3;
            imm |= (((uint32_t)c >> 6) & 1u) << 2;
            imm |= (((uint32_t)c >> 5) & 1u) << 6;
            return enc_s(2u, rs1p, rdp, (int32_t)imm);
        }
        default:
            return 0;
        }
    }

    if (q == 1) {
        int32_t imm6 = sext((((uint32_t)c >> 12) & 1u) << 5 | (((uint32_t)c >> 2) & 0x1fu), 6);
        switch (f3) {
        case 0: /* c.addi / c.nop */
            return enc_i(0x13u, rd, 0u, rd, imm6);
        case 1: { /* c.jal：CJ 立即数，链接寄存器 x1 */
            uint32_t imm = (((uint32_t)c >> 12) & 1u) << 11;
            imm |= (((uint32_t)c >> 11) & 1u) << 4;
            imm |= (((uint32_t)c >> 9) & 3u) << 8;
            imm |= (((uint32_t)c >> 8) & 1u) << 10;
            imm |= (((uint32_t)c >> 7) & 1u) << 6;
            imm |= (((uint32_t)c >> 6) & 1u) << 7;
            imm |= (((uint32_t)c >> 3) & 7u) << 1;
            imm |= (((uint32_t)c >> 2) & 1u) << 5;
            return enc_j(1u, sext(imm, 12));
        }
        case 2: /* c.li */
            return enc_i(0x13u, rd, 0u, 0u, imm6);
        case 3: { /* c.lui / c.addi16sp */
            if (rd == 2) {
                uint32_t imm = (((uint32_t)c >> 12) & 1u) << 9;
                imm |= (((uint32_t)c >> 6) & 1u) << 4;
                imm |= (((uint32_t)c >> 5) & 1u) << 6;
                imm |= (((uint32_t)c >> 3) & 3u) << 7;
                imm |= (((uint32_t)c >> 2) & 1u) << 5;
                return enc_i(0x13u, 2u, 0u, 2u, sext(imm, 10));
            }
            return enc_u(0x37u, rd, imm6 << 12);
        }
        case 4: { /* 算术 */
            uint32_t f2 = ((uint32_t)c >> 10) & 3u;
            uint32_t shamt = (((uint32_t)c >> 2) & 0x1fu) |
                             ((((uint32_t)c >> 12) & 1u) << 5);
            if (f2 == 0u || f2 == 1u) { /* c.srli / c.srai */
                uint32_t v = enc_i(0x13u, rs1p, 5u, rs1p, (int32_t)shamt);
                if (f2 == 1u)
                    v |= 0x40000000u;
                return v;
            }
            if (f2 == 2u) /* c.andi */
                return enc_i(0x13u, rs1p, 7u, rs1p, imm6);
            {
                uint32_t bit12 = ((uint32_t)c >> 12) & 1u;
                uint32_t f2b = ((uint32_t)c >> 5) & 3u;
                uint32_t rs2p = 8u + (((uint32_t)c >> 2) & 7u);
                uint32_t rs2w = rs1p; /* CA 格式：rd==rs1 */
                if (bit12 == 0u) {
                    if (f2b == 0u) return 0x33u | (rs1p << 7) | (rs2w << 15) | (rs2p << 20) | (0x20u << 25);
                    if (f2b == 1u) return 0x33u | (rs1p << 7) | (rs2w << 15) | (rs2p << 20) | (4u << 12);
                    if (f2b == 2u) return 0x33u | (rs1p << 7) | (rs2w << 15) | (rs2p << 20) | (6u << 12);
                    return 0x33u | (rs1p << 7) | (rs2w << 15) | (rs2p << 20) | (7u << 12);
                }
                if (f2b == 0u) return 0x3bu | (rs1p << 7) | (rs2w << 15) | (rs2p << 20) | (0x20u << 25);
                if (f2b == 1u) return 0x3bu | (rs1p << 7) | (rs2w << 15) | (rs2p << 20);
                if (f2b == 2u) return 0x33u | (rs1p << 7) | (rs2w << 15) | (rs2p << 20) | (6u << 12);
                return 0x33u | (rs1p << 7) | (rs2w << 15) | (rs2p << 20) | (7u << 12);
            }
        }
        case 5: { /* c.j */
            uint32_t imm = (((uint32_t)c >> 12) & 1u) << 11;
            imm |= (((uint32_t)c >> 11) & 1u) << 4;
            imm |= (((uint32_t)c >> 9) & 3u) << 8;
            imm |= (((uint32_t)c >> 8) & 1u) << 10;
            imm |= (((uint32_t)c >> 7) & 1u) << 6;
            imm |= (((uint32_t)c >> 6) & 1u) << 7;
            imm |= (((uint32_t)c >> 3) & 7u) << 1;
            imm |= (((uint32_t)c >> 2) & 1u) << 5;
            return enc_j(0u, sext(imm, 12));
        }
        case 6: { /* c.beqz */
            uint32_t imm = (((uint32_t)c >> 12) & 1u) << 8;
            imm |= (((uint32_t)c >> 10) & 3u) << 3;
            imm |= (((uint32_t)c >> 5) & 3u) << 6;
            imm |= (((uint32_t)c >> 3) & 3u) << 1;
            imm |= (((uint32_t)c >> 2) & 1u) << 5;
            return enc_b(0u, rs1p, 0u, sext(imm, 9));
        }
        case 7: { /* c.bnez */
            uint32_t imm = (((uint32_t)c >> 12) & 1u) << 8;
            imm |= (((uint32_t)c >> 10) & 3u) << 3;
            imm |= (((uint32_t)c >> 5) & 3u) << 6;
            imm |= (((uint32_t)c >> 3) & 3u) << 1;
            imm |= (((uint32_t)c >> 2) & 1u) << 5;
            return enc_b(1u, rs1p, 0u, sext(imm, 9));
        }
        default:
            return 0;
        }
    }

    if (q == 2) {
        switch (f3) {
        case 0: { /* c.slli */
            uint32_t shamt = (((uint32_t)c >> 2) & 0x1fu) |
                             ((((uint32_t)c >> 12) & 1u) << 5);
            return enc_i(0x13u, rd, 1u, rd, (int32_t)shamt);
        }
        case 2: { /* c.lwsp: imm[5]=c[12], imm[4:2]=c[6:4], imm[7:6]=c[3:2] */
            uint32_t imm = (((uint32_t)c >> 12) & 1u) << 5;
            imm |= (((uint32_t)c >> 4) & 7u) << 2;
            imm |= (((uint32_t)c >> 2) & 3u) << 6;
            if (rd == 0)
                return 0;
            return enc_i(0x03u, rd, 2u, 2u, (int32_t)imm);
        }
        case 4: {
            uint32_t bit12 = ((uint32_t)c >> 12) & 1u;
            if (bit12 == 0u) {
                if (rs2 == 0u)
                    return enc_i(0x67u, 0u, 0u, rd, 0); /* c.jr */
                return 0x33u | (rd << 7) | (rs2 << 20); /* c.mv: add rd, x0, rs2 */
            }
            if (rs2 == 0u)
                return enc_i(0x67u, 1u, 0u, rd, 0); /* c.jalr */
            return 0x33u | (rd << 7) | (rd << 15) | (rs2 << 20); /* c.add */
        }
        case 6: { /* c.swsp: imm[5:2]=c[12:9], imm[7:6]=c[8:7] */
            uint32_t imm = (((uint32_t)c >> 9) & 0xfu) << 2;
            imm |= (((uint32_t)c >> 7) & 3u) << 6;
            return enc_s(2u, 2u, rs2, (int32_t)imm);
        }
        default:
            return 0;
        }
    }

    return 0;
}
static int exec(struct machine *m, uint32_t inst, int len)
{
    uint32_t pc_now = m->pc;
    uint32_t opcode = inst & 0x7fu;
    uint32_t rd = (inst >> 7) & 0x1fu;
    uint32_t f3 = (inst >> 12) & 7u;
    uint32_t rs1 = (inst >> 15) & 0x1fu;
    uint32_t rs2 = (inst >> 20) & 0x1fu;
    uint32_t f7 = (inst >> 25) & 0x7fu;
    int fault = 0;

    m->pc = pc_now + (uint32_t)len;

    switch (opcode) {
    case 0x37: /* lui */
        xw(m, rd, inst & 0xfffff000u);
        break;
    case 0x17: /* auipc */
        xw(m, rd, pc_now + (inst & 0xfffff000u));
        break;
    case 0x6f: { /* jal */
        int32_t imm = sext((((inst >> 31) & 1u) << 20) | (((inst >> 12) & 0xffu) << 12) |
                           (((inst >> 20) & 1u) << 11) | (((inst >> 21) & 0x3ffu) << 1), 21);
        xw(m, rd, m->pc);
        m->pc = pc_now + (uint32_t)imm;
        break;
    }
    case 0x67: { /* jalr */
        int32_t imm = sext(inst >> 20, 12);
        uint32_t target = (xr(m, rs1) + (uint32_t)imm) & ~1u;
        xw(m, rd, m->pc);
        m->pc = target;
        break;
    }
    case 0x63: { /* branch */
        int32_t imm = sext((((inst >> 31) & 1u) << 12) | (((inst >> 7) & 1u) << 11) |
                           (((inst >> 25) & 0x3fu) << 5) | (((inst >> 8) & 0xfu) << 1), 13);
        uint32_t a = xr(m, rs1), b = xr(m, rs2);
        int take = 0;
        switch (f3) {
        case 0: take = a == b; break;
        case 1: take = a != b; break;
        case 4: take = (int32_t)a < (int32_t)b; break;
        case 5: take = (int32_t)a >= (int32_t)b; break;
        case 6: take = a < b; break;
        case 7: take = a >= b; break;
        default: break;
        }
        if (take)
            m->pc = pc_now + (uint32_t)imm;
        break;
    }
    case 0x03: { /* load */
        int32_t imm = sext(inst >> 20, 12);
        uint32_t addr = xr(m, rs1) + (uint32_t)imm;
        uint32_t v = 0;
        if (f3 == 0) { v = (uint32_t)(int32_t)(int8_t)machine_load8(m, addr, &fault); }
        else if (f3 == 1) { v = (uint32_t)(int32_t)(int16_t)machine_load16(m, addr, &fault); }
        else if (f3 == 2) { v = machine_load32(m, addr, &fault); }
        else if (f3 == 4) { v = machine_load8(m, addr, &fault); }
        else if (f3 == 5) { v = machine_load16(m, addr, &fault); }
        else { fault = 1; }
        if (fault) { m->pc = pc_now; trap_mem_fault(m, addr, ACC_LOAD); return 0; }
        xw(m, rd, v);
        break;
    }
    case 0x23: { /* store */
        int32_t imm = sext(((inst >> 25) << 5) | ((inst >> 7) & 0x1fu), 12);
        uint32_t addr = xr(m, rs1) + (uint32_t)imm;
        uint32_t v = xr(m, rs2);
        if (f3 == 0) machine_store8(m, addr, (uint8_t)v, &fault);
        else if (f3 == 1) machine_store16(m, addr, (uint16_t)v, &fault);
        else if (f3 == 2) machine_store32(m, addr, v, &fault);
        else fault = 1;
        if (fault) { m->pc = pc_now; trap_mem_fault(m, addr, ACC_STORE); return 0; }
        break;
    }
    case 0x13: { /* op-imm */
        uint32_t a = xr(m, rs1);
        int32_t imm = sext(inst >> 20, 12);
        uint32_t shamt = (inst >> 20) & 0x1fu;
        uint32_t v = 0;
        switch (f3) {
        case 0: v = a + (uint32_t)imm; break;
        case 1: v = a << shamt; break;
        case 2: v = ((int32_t)a < (int32_t)imm) ? 1u : 0u; break;
        case 3: v = (a < (uint32_t)imm) ? 1u : 0u; break;
        case 4: v = a ^ (uint32_t)imm; break;
        case 5: {
            uint32_t sh = (inst >> 20) & 0x1fu;
            if (inst & 0x40000000u)
                v = (uint32_t)((int32_t)a >> sh); /* srai */
            else
                v = a >> sh;                     /* srli */
            break;
        }
        case 6: v = a | (uint32_t)imm; break;
        case 7: v = a & (uint32_t)imm; break;
        }
        xw(m, rd, v);
        break;
    }
    case 0x33: { /* op */
        uint32_t a = xr(m, rs1), b = xr(m, rs2);
        uint32_t v = 0;
        if (f7 == 0x01u) { /* M */
            switch (f3) {
            case 0: v = (uint32_t)((int64_t)(int32_t)a * (int64_t)(int32_t)b); break;
            case 1: v = (uint32_t)(((int64_t)(int32_t)a * (int64_t)(int32_t)b) >> 32); break;
            case 2: v = (uint32_t)(((int64_t)(int32_t)a * (int64_t)b) >> 32); break;
            case 3: v = (uint32_t)(((uint64_t)a * (uint64_t)b) >> 32); break;
            case 4: v = (b == 0) ? 0xffffffffu : (uint32_t)((b == 0xffffffffu && a == 0x80000000u) ? a : (uint32_t)((int32_t)a / (int32_t)b)); break;
            case 5: v = (b == 0) ? 0xffffffffu : a / b; break;
            case 6: v = (b == 0) ? a : (uint32_t)((b == 0xffffffffu && a == 0x80000000u) ? 0u : (uint32_t)((int32_t)a % (int32_t)b)); break;
            case 7: v = (b == 0) ? a : a % b; break;
            }
        } else if (f7 == 0x20u) {
            v = (f3 == 0) ? (a - b) : ((uint32_t)((int32_t)a >> (b & 0x1f)));
        } else {
            switch (f3) {
            case 0: v = a + b; break;
            case 1: v = a << (b & 0x1f); break;
            case 2: v = ((int32_t)a < (int32_t)b) ? 1u : 0u; break;
            case 3: v = (a < b) ? 1u : 0u; break;
            case 4: v = a ^ b; break;
            case 5: v = a >> (b & 0x1f); break;
            case 6: v = a | b; break;
            case 7: v = a & b; break;
            }
        }
        xw(m, rd, v);
        break;
    }
    case 0x0f: /* fence */
        break;
    case 0x73: { /* system */
        uint32_t csr = inst >> 20;
        uint32_t a = xr(m, rs1);
        uint32_t old;
        if (f3 == 0) {
            if (inst == 0x00000073u) { /* ecall */
                if (m->priv == PRIV_S && (a == 0x54494d45u || m->x[17] == 0x54494d45u)) {
                    /* set_timer(deadline)：a0 = 低 32 位，a1 = 高 32 位。 */
                    uint64_t t = ((uint64_t)m->x[10]) | ((uint64_t)m->x[11] << 32);
                    m->mtimecmp = t;
                    m->mip &= ~MIP_MTIP;
                    m->x[10] = 0;
                } else if (m->priv == PRIV_S) {
                    m->x[10] = 0;
                } else {
                    trap_to_s(m, CAUSE_ECALL_U, 0, pc_now);
                }
            } else if (inst == 0x00100073u) { /* ebreak */
                trap_to_s(m, 3, pc_now, pc_now);
            } else if (inst == 0x10200073u) { /* sret */
                uint32_t status = m->mstatus;
                m->priv = (status & SSTATUS_SPP) ? PRIV_S : PRIV_U;
                if (status & SSTATUS_SPIE)
                    status |= SSTATUS_SIE;
                else
                    status &= ~SSTATUS_SIE;
                status |= SSTATUS_SPIE;
                status &= ~SSTATUS_SPP;
                m->mstatus = status;
                m->pc = m->sepc;
            } else if (inst == 0x10500073u) { /* wfi */
                /* 直接往后走，不在时钟上等。 */
            }
        } else {
            old = csr_read(m, csr);
            switch (f3) {
            case 1: csr_write(m, csr, a); break;
            case 2: if (rs1) csr_write(m, csr, old | a); break;
            case 3: if (rs1) csr_write(m, csr, old & ~a); break;
            case 5: csr_write(m, csr, a); break;
            case 6: if (rs1) csr_write(m, csr, old | a); break;
            case 7: if (rs1) csr_write(m, csr, old & ~a); break;
            default: break;
            }
            xw(m, rd, old);
        }
        break;
    }
    case 0x2f: { /* atomic */
        uint32_t addr = xr(m, rs1);
        uint32_t v = 0;
        uint32_t f5 = f7 >> 2;
        if (f3 == 2) {
            uint32_t old;
            if (f5 == 0x02u) { /* lr.w */
                old = machine_load32(m, addr, &fault);
                if (fault) { m->pc = pc_now; trap_mem_fault(m, addr, ACC_LOAD); return 0; }
                xw(m, rd, old);
                break;
            }
            if (f5 == 0x03u) { /* sc.w */
                machine_store32(m, addr, xr(m, rs2), &fault);
                if (fault) { m->pc = pc_now; trap_mem_fault(m, addr, ACC_STORE); return 0; }
                xw(m, rd, 0);
                break;
            }
            /* 单核：读改写一次做完 */
            {
                uint32_t src = xr(m, rs2);
                uint32_t old = machine_load32(m, addr, &fault);
                if (fault) { m->pc = pc_now; trap_mem_fault(m, addr, ACC_LOAD); return 0; }
                switch (f5) {
                case 0x00: v = src; break;                 /* amoadd */
                case 0x01: v = old ^ src; break;           /* amoswap 用 0x01? 见下 */
                case 0x04: v = old ^ src; break;           /* amoxor */
                case 0x08: v = old | src; break;           /* amoor */
                case 0x0c: v = old & src; break;           /* amoand */
                case 0x10: v = ((int32_t)old < (int32_t)src) ? old : src; break;
                case 0x14: v = ((int32_t)old > (int32_t)src) ? old : src; break;
                case 0x18: v = (old < src) ? old : src; break;
                case 0x1c: v = (old > src) ? old : src; break;
                default: v = src; break;
                }
                machine_store32(m, addr, v, &fault);
                xw(m, rd, old);
            }
        }
        break;
    }
    default:
        fprintf(stderr, "machine: unknown opcode 0x%08x at 0x%08x\n", inst,
                pc_now);
        m->halt = 1;
        return -1;
    }
    return 0;
}

int machine_run(struct machine *m, uint64_t max_steps)
{
    uint64_t steps;
    static long trace = -1;

    if (trace < 0) {
        const char *t = getenv("MTRACE");
        trace = t ? strtol(t, 0, 0) : 0;
    }

    for (steps = 0; steps < max_steps && !m->halt; steps++) {
        uint32_t half;
        int fault = 0;

        m->mtime++;

        /* 定时器：mtimecmp 到了就同时挂 MTIP 与 STIP，S 模式看 STIP。 */
        if (m->mtime >= m->mtimecmp) {
            m->mip |= MIP_MTIP | MIP_STIP;
            m->mtimecmp = ~0ull;
        }
        /*
         * S 模式中断。SSIP 排第一：内核自己 csrs sip 之后进 wfi 等调度
         * 回来，这一位不处理就会永远停在 wfi 自旋里。
         */
        if ((m->mstatus & SSTATUS_SIE) && !m->halt) {
            uint32_t pending = m->mip & m->mie;

            if (pending & MIP_SSIP) {
                m->mip &= ~MIP_SSIP;
                trap_to_s(m, 0x80000001u, 0, m->pc);
            } else if (pending & MIP_STIP) {
                m->mip &= ~MIP_STIP;
                trap_to_s(m, 0x80000005u, 0, m->pc);
            } else if (pending & MIP_SEIP) {
                m->mip &= ~MIP_SEIP;
                trap_to_s(m, 0x80000009u, 0, m->pc);
            }
        }

        half = machine_load16(m, m->pc, &fault);
        if (fault) {
            trap_mem_fault(m, m->pc, ACC_FETCH);
            continue;
        }
        if (trace && m->pc >= (uint32_t)trace)
            fprintf(stderr, "%08llx pc=%08x h=%04x a0=%08x a1=%08x a2=%08x x23=%08x\n",
                    (unsigned long long)steps, m->pc, half, m->x[10], m->x[11],
                    m->x[12], m->x[23]);
        if ((half & 3u) != 3u) {
            uint32_t wide = expand_c(m, (uint16_t)half);
            if (trace && m->pc >= (uint32_t)trace)
                fprintf(stderr, "                wide=%08x\n", wide);
            if (wide == 0) {
                fprintf(stderr, "machine: bad compressed 0x%04x at 0x%08x\n", half,
                        m->pc);
                m->halt = 1;
                break;
            }
            if (exec(m, wide, 2) != 0)
                break;
        } else {
            uint32_t inst = half | ((uint32_t)machine_load16(m, m->pc + 2, &fault) << 16);
            if (fault) {
                trap_mem_fault(m, m->pc, ACC_FETCH);
                continue;
            }
            if (exec(m, inst, 4) != 0)
                break;
        }
    }

    fflush(stdout);
    return m->halt ? -1 : 0;
}
