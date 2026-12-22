#ifndef FORTUNA_S31_WDT_H
#define FORTUNA_S31_WDT_H

#include "types.h"

/*
 * RTC(LP) 看门狗的唯一入口。
 *
 * 上板事实：不关它，内核在打印完开机横幅后约 1–2 秒被
 * rst:0x10 CHIP_LP_WDT_RESET 打断，100 Hz 循环走不到第二拍。
 */

/* 打印 DATE / CONFIG0 / WPROTECT，用于上板取证（关狗前后各打一次）。 */
void s31_rtc_wdt_report(void);

/* 关狗：解锁 -> 清 CONFIG0.BIT31 -> 回读确认。确认关闭返回 0，仍开着返回 -1。 */
s32 s31_rtc_wdt_disable(void);

/* 喂狗。只在关不掉时兜底，正常路径不应该走到这里。 */
void s31_rtc_wdt_feed(void);

#endif
