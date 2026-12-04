#ifndef FORTUNA_TINY_RT_PLATFORM_H
#define FORTUNA_TINY_RT_PLATFORM_H

/* 在 100 Hz SYSTIMER 中断入口记录到达时间，供 RT 夹具计算唤醒延迟。 */
void rt_platform_tick_stamp(void);

#endif
