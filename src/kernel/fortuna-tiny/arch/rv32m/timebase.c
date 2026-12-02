#include "timebase.h"
#include "config.h"

#define SYSTIMER_BASE 0x60023000u

#define SYSTIMER_CONF_REG        0x00u
#define SYSTIMER_UNIT0_VALUE_HI  0x40u
#define SYSTIMER_UNIT0_VALUE_LO  0x44u

#define SYSTIMER_REG(offset) \
    (*(volatile uint32_t *)(SYSTIMER_BASE + (offset)))

#define SYSTIMER_CLK_FO          (1u << 0)
#define SYSTIMER_UNIT0_WORK_EN   (1u << 30)
#define SYSTIMER_CLK_EN          (1u << 31)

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

void timebase_init(void)
{
    /*
     * UNIT0 is enabled by default after reset.  Force the register clock and
     * the counter on so a ROM or bootloader state cannot leave us with a dead
     * time base.  No comparator or interrupt is configured in this cut.
     */
    SYSTIMER_REG(SYSTIMER_CONF_REG) =
        SYSTIMER_CLK_EN | SYSTIMER_UNIT0_WORK_EN | SYSTIMER_CLK_FO;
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
