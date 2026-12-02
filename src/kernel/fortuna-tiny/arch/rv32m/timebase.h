#ifndef FORTUNA_TINY_TIMEBASE_H
#define FORTUNA_TINY_TIMEBASE_H

#include "types.h"

/*
 * C3 SYSTIMER time base.
 *
 * The C3 SYSTIMER counts at an average 16 MHz (40 MHz XTAL divided by 2.5).
 * This first cut polls UNIT0; it does not program a comparator or route an
 * interrupt yet.  The 100 Hz scheduler tick is therefore a software tick, not
 * a preemptive timer interrupt.
 */

void timebase_init(void);

/* Low 32 bits of the 52-bit counter.  Wraps every ~268 s at 16 MHz. */
uint32_t timebase_ticks(void);

/* Milliseconds derived from the low 32 bits.  Also wraps every ~268 s. */
uint32_t timebase_ms(void);

void timebase_delay_us(uint32_t us);
void timebase_delay_ms(uint32_t ms);

#endif
