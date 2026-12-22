#include "wdt_s31.h"

#include "platform.h"
#include "drivers/uart.h"

/*
 * RTC(LP) 看门狗的关断。
 *
 * 为什么必须由内核自己做：ROM 与二阶段 bootloader 会把这只狗武装起来交给
 * 应用，IDF 应用靠自己的启动代码把它关掉。我们直接接管应用入口，没人关，
 * 于是约 1 秒后吃到 rst:0x10 CHIP_LP_WDT_RESET——串口上表现为"开机日志
 * 正常、然后整片重来"，很容易误判成硬件复位或栈炸。
 *
 * 寄存器地址与位段见 platform_esp32s31.h 的 RTC_WDT 段，来源是 bootloader
 * 反汇编 + ESP-IDF master 的 esp32s31 寄存器头。写保护钥匙沿用该系列
 * 惯例值 0x50D83AA1：复位后本来就没上锁，这里先写一遍只是把状态定死，
 * 免得将来 bootloader 版本变了行为漂移。
 */

#define S31_RTC_WDT_EN 0x80000000u
#define S31_RTC_WDT_WKEY 0x50D83AA1u

static u32 wdt_read(u32 reg)
{
    return *(volatile u32 *)reg;
}

static void wdt_write(u32 reg, u32 value)
{
    *(volatile u32 *)reg = value;
}

void s31_rtc_wdt_report(void)
{
    uart_puts("s31: rtc_wdt date=");
    uart_put_hex(wdt_read(PLATFORM_RTC_WDT_DATE));
    uart_puts(" config0=");
    uart_put_hex(wdt_read(PLATFORM_RTC_WDT_CONFIG0));
    uart_puts(" wprotect=");
    uart_put_hex(wdt_read(PLATFORM_RTC_WDT_WPROTECT));
    uart_puts("\n");
}

s32 s31_rtc_wdt_disable(void)
{
    u32 config0;

    wdt_write(PLATFORM_RTC_WDT_WPROTECT, S31_RTC_WDT_WKEY);

    config0 = wdt_read(PLATFORM_RTC_WDT_CONFIG0);
    wdt_write(PLATFORM_RTC_WDT_CONFIG0, config0 & ~S31_RTC_WDT_EN);
    wdt_write(PLATFORM_RTC_WDT_INT_CLR, S31_RTC_WDT_EN);

    config0 = wdt_read(PLATFORM_RTC_WDT_CONFIG0);
    return (config0 & S31_RTC_WDT_EN) != 0u ? -1 : 0;
}

void s31_rtc_wdt_feed(void)
{
    wdt_write(PLATFORM_RTC_WDT_FEED, S31_RTC_WDT_EN);
}
