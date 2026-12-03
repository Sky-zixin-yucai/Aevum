#include "timebase.h"
#include "config.h"

#define SYSTIMER_BASE 0x60023000u
#define INTERRUPT_CORE0_BASE 0x600C2000u

#define SYSTIMER_CONF_REG        0x00u
#define SYSTIMER_TARGET0_HI      0x1Cu
#define SYSTIMER_TARGET0_LO      0x20u
#define SYSTIMER_TARGET0_CONF    0x34u
#define SYSTIMER_UNIT0_VALUE_HI  0x40u
#define SYSTIMER_UNIT0_VALUE_LO  0x44u
#define SYSTIMER_COMP0_LOAD      0x50u
#define SYSTIMER_INT_ENA         0x64u
#define SYSTIMER_INT_CLR         0x6Cu

#define INTERRUPT_CORE0_SYSTIMER_TARGET0_MAP 0x094u
#define INTERRUPT_CORE0_CPU_INT_ENABLE       0x104u
#define INTERRUPT_CORE0_CPU_INT_TYPE         0x108u
#define INTERRUPT_CORE0_CPU_INT_CLEAR        0x10Cu
#define INTERRUPT_CORE0_CPU_INT_PRI_1        0x118u
#define INTERRUPT_CORE0_CPU_INT_THRESH       0x194u

#define SYSTIMER_REG(offset) \
    (*(volatile uint32_t *)(SYSTIMER_BASE + (offset)))
#define INTERRUPT_REG(offset) \
    (*(volatile uint32_t *)(INTERRUPT_CORE0_BASE + (offset)))

#define SYSTIMER_CLK_FO          (1u << 0)
#define SYSTIMER_TARGET0_WORK_EN (1u << 24)
#define SYSTIMER_UNIT0_WORK_EN   (1u << 30)
#define SYSTIMER_CLK_EN          (1u << 31)

#define TIMER_CPU_INTERRUPT 1u

static volatile uint64_t g_next_target;

static uint64_t systimer_read(void)
{
    uint32_t hi;
    uint32_t lo;
    uint32_t hi_again;

    /*
     * The 52-bit value is split across two registers.  Re-read the high half
     * until it is stable so a carry between the two reads cannot produce a
     * torn value.
     */
    do {
        hi = SYSTIMER_REG(SYSTIMER_UNIT0_VALUE_HI);
        lo = SYSTIMER_REG(SYSTIMER_UNIT0_VALUE_LO);
        hi_again = SYSTIMER_REG(SYSTIMER_UNIT0_VALUE_HI);
    } while (hi != hi_again);

    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static void systimer_program_target(uint64_t target)
{
    SYSTIMER_REG(SYSTIMER_CONF_REG) &= ~SYSTIMER_TARGET0_WORK_EN;
    SYSTIMER_REG(SYSTIMER_TARGET0_HI) = (uint32_t)(target >> 32);
    SYSTIMER_REG(SYSTIMER_TARGET0_LO) = (uint32_t)target;
    SYSTIMER_REG(SYSTIMER_COMP0_LOAD) = 1u;
    SYSTIMER_REG(SYSTIMER_CONF_REG) |= SYSTIMER_TARGET0_WORK_EN;
}

void timebase_init(void)
{
    /*
     * UNIT0 is enabled by default after reset.  Force the register clock and
     * the counter on so a ROM or bootloader state cannot leave us with a dead
     * time base.  COMP0 is programmed later by timebase_start_tick().
     */
    SYSTIMER_REG(SYSTIMER_CONF_REG) =
        SYSTIMER_CLK_EN | SYSTIMER_UNIT0_WORK_EN | SYSTIMER_CLK_FO;
}

void timebase_start_tick(void)
{
    /*
     * Route SYSTIMER_TARGET0 (external source 37) to CPU interrupt 1.
     * The C3 interrupt controller maps one source to one CPU interrupt;
     * interrupt 1 is free after reset in this bare-metal image.
     */
    INTERRUPT_REG(INTERRUPT_CORE0_SYSTIMER_TARGET0_MAP) =
        TIMER_CPU_INTERRUPT;
    INTERRUPT_REG(INTERRUPT_CORE0_CPU_INT_PRI_1) = 1u;
    INTERRUPT_REG(INTERRUPT_CORE0_CPU_INT_THRESH) = 0u;
    INTERRUPT_REG(INTERRUPT_CORE0_CPU_INT_TYPE) |= (1u << TIMER_CPU_INTERRUPT);
    INTERRUPT_REG(INTERRUPT_CORE0_CPU_INT_CLEAR) = (1u << TIMER_CPU_INTERRUPT);
    INTERRUPT_REG(INTERRUPT_CORE0_CPU_INT_ENABLE) |= (1u << TIMER_CPU_INTERRUPT);

    SYSTIMER_REG(SYSTIMER_INT_CLR) = 1u;
    SYSTIMER_REG(SYSTIMER_INT_ENA) |= 1u;

    g_next_target = systimer_read() + CONFIG_TICK_TICKS;
    systimer_program_target(g_next_target);

    __asm__ volatile("csrs mstatus, %0" : : "r"(1u << 3) : "memory");
}

void timebase_ack_tick(void)
{
    uint64_t now;

    SYSTIMER_REG(SYSTIMER_INT_CLR) = 1u;
    INTERRUPT_REG(INTERRUPT_CORE0_CPU_INT_CLEAR) = (1u << TIMER_CPU_INTERRUPT);

    g_next_target += CONFIG_TICK_TICKS;
    now = systimer_read();
    if ((int64_t)(g_next_target - now) <= 0)
        g_next_target = now + CONFIG_TICK_TICKS;
    systimer_program_target(g_next_target);
}

uint32_t timebase_ticks(void)
{
    return (uint32_t)systimer_read();
}

uint32_t timebase_ms(void)
{
    return timebase_ticks() / (CONFIG_SYSTIMER_HZ / 1000u);
}

void timebase_delay_us(uint32_t us)
{
    uint32_t start = timebase_ticks();
    uint32_t wait = us * (CONFIG_SYSTIMER_HZ / 1000000u);

    while ((uint32_t)(timebase_ticks() - start) < wait) {
        __asm__ volatile("nop");
    }
}

void timebase_delay_ms(uint32_t ms)
{
    uint32_t start = timebase_ticks();
    uint32_t wait = ms * (CONFIG_SYSTIMER_HZ / 1000u);

    while ((uint32_t)(timebase_ticks() - start) < wait) {
        __asm__ volatile("nop");
    }
}
