#ifndef FORTUNA_RT_PLATFORM_H
#define FORTUNA_RT_PLATFORM_H

/* 启动内核 RT 控制环线程（优先级 FORTUNA_RT_PRIORITY，100 Hz）。 */
void rt_control_start(void);

/* 在 100 Hz timer 中断入口记录到达时间，供 RT 夹具计算唤醒延迟。 */
void rt_platform_tick_stamp(void);

#endif
