#ifndef FORTUNA_TINY_TIMEBASE_H
#define FORTUNA_TINY_TIMEBASE_H

#include "types.h"

/*
 * C3 SYSTIMER time base.
 *
 * The C3 SYSTIMER counts at an average 16 MHz (40 MHz XTAL divided by 2.5).
 * UNIT0 free-runs for timekeeping; COMP0/TARGET0 is routed through the
 * interrupt matrix to CPU interrupt 1 and generates the 100 Hz scheduler
 * tick.
 */

void timebase_init(void);

/* 启动 100 Hz 比较器中断；必须晚于 trap_init() 和 task_init()。 */
void timebase_start_tick(void);

/* 定时器中断服务里调用：清 SYSTIMER/CPU 中断并装下一拍目标。 */
void timebase_ack_tick(void);

/* Low 32 bits of the 52-bit counter.  Wraps every ~268 s at 16 MHz. */
uint32_t timebase_ticks(void);

/* Milliseconds derived from the low 32 bits.  Also wraps every ~268 s. */
uint32_t timebase_ms(void);

void timebase_delay_us(uint32_t us);
void timebase_delay_ms(uint32_t ms);

#endif
