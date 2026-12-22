#ifndef FORTUNA_PLATFORM_ESP32S31_H
#define FORTUNA_PLATFORM_ESP32S31_H

/*
 * ESP32-S31-Function-CoreBoard-1
 * 板载 ESP32-S31-WROOM-3，16 MB flash + 16 MB PSRAM。
 *
 * 地址来源，逐条可查：
 *   - ESP32-S31 TRM Pre-release v0.2（2026.11.18）表 5.3-1 地址映射（P314）
 *   - 同文档表 5.3-2 模块/外设地址映射（P319–P323）
 *   - 中断号取自 ESP-IDF master 的 soc/esp32s31/include/soc/soc.h
 * 不从 S3/P4 类推任何地址。
 *
 * 本文件只落常量，不替换驱动。PLIC 在 S31 上不存在，所以这里故意
 * 不定义 PLATFORM_PLIC_*：驱动误用会在编译期失败，而不是安静地读写
 * 一段无意义地址。
 */

/* ---------- 片内内存 ---------- */

/* HP SRAM，512 KB，指令与数据共用，HP/LP 两个核都能访问。 */
#define PLATFORM_RAM_BASE 0x2F000000u
#define PLATFORM_RAM_SIZE 0x00080000u
#define PLATFORM_RAM_TOP 0x2F080000u

/* LP SRAM，32 KB，深睡不掉电。 */
#define PLATFORM_LP_RAM_BASE 0x2E000000u
#define PLATFORM_LP_RAM_SIZE 0x00008000u

/* ROM，320 KB，只读，经 4 KB ROM-Cache 访问。 */
#define PLATFORM_ROM_BASE 0x2F800000u
#define PLATFORM_ROM_SIZE 0x00050000u

/*
 * 内核直接映射的 RAM 大页数，每页 4 MiB。
 *
 * 整块 HP SRAM 只有 512 KB，连一页 4 MiB 都填不满；给 1 会连带映射
 * 0x2F080000 以上的保留区。这个常量在 QEMU 上是够用的粗映射，在 S31 上
 * 只是让 vm_init 能起步，P3.3 换成按 4 KB 精映射后它应当消失。
 */
#define PLATFORM_KERNEL_MAP_PAGES 1u

/*
 * 页池不占 BSS。整块 HP SRAM 只有 512 KB，装不下 4 MiB 池，所以池直接
 * 落在 PSRAM 的 cache 窗口里；P3.3 把这段映射建好之后才能碰。
 * 这段内存不存在于 C 数组里，靠 vm.c 的 FRAME_PTR 按帧号索引。
 */
#define PLATFORM_POOL_STATIC 0
#define PLATFORM_POOL_BASE 0x50000000u

/* ---------- 外部存储器 ---------- */

/* 经 cache 的窗口：flash 256 MB，外接 RAM 64 MB。 */
#define PLATFORM_FLASH_CACHED_BASE 0x40000000u
#define PLATFORM_PSRAM_CACHED_BASE 0x50000000u

/* 绕过 cache 的直连窗口，TRM 明确说慢，只用于调试。 */
#define PLATFORM_FLASH_DIRECT_BASE 0xA0000000u
#define PLATFORM_PSRAM_DIRECT_BASE 0xC0000000u

/* 地址空间给满 64 MB；本板封了 16 MB，实际可用量取决于固件侧探测。 */
#define PLATFORM_PSRAM_SPACE_SIZE 0x04000000u

/* ---------- 外设基址 ---------- */

#define PLATFORM_UART0_BASE 0x2038A000u
#define PLATFORM_UART1_BASE 0x2038B000u
#define PLATFORM_UART2_BASE 0x2038C000u
#define PLATFORM_UART3_BASE 0x2038D000u
#define PLATFORM_LP_UART_BASE 0x20810000u

#define PLATFORM_GPIO_MATRIX_BASE 0x20583000u
#define PLATFORM_IO_MUX_BASE 0x20582000u

#define PLATFORM_TIMG0_BASE 0x20580000u
#define PLATFORM_TIMG1_BASE 0x20581000u
#define PLATFORM_SYSTIMER_BASE 0x20399000u

/* 中断矩阵，替代 QEMU 的 PLIC；寄存器布局在 TRM 里尚未发布。 */
#define PLATFORM_INTR_BASE 0x20585000u

#define PLATFORM_CACHE_BASE 0x20000000u
#define PLATFORM_HP_SYSREG_BASE 0x20586000u
#define PLATFORM_HP_CLKRST_BASE 0x20587000u
#define PLATFORM_PMU_BASE 0x20704000u
#define PLATFORM_FLASH_MSPI_BASE 0x20500000u
#define PLATFORM_PSRAM_MSPI_BASE 0x20502000u
#define PLATFORM_USB_OTG_BASE 0x20300000u
#define PLATFORM_USB_SERIAL_JTAG_BASE 0x20391000u

/* ---------- 中断 ---------- */

/*
 * UART0 的 CPU 中断号。S31 没有 PLIC，各外设通过中断矩阵把源直接
 * 路由成 CPU 中断号；这个值来自 soc.h 的 ETS_UART0_INUM。
 */
#define PLATFORM_UART_BASE PLATFORM_UART0_BASE
#define PLATFORM_UART_IRQ 5u

/*
 * TRM v0.2 明确未发布的章节，逐条记下来，不在代码里猜：
 *
 *   1. High-Performance CPU（Release Status 11%，正文无此章）
 *      M/S 模式、Sv32、PMP、CSR 均无寄存器级描述。datasheet 写了支持
 *      Sv32 两级页表，但 medeleg/mideleg/mcounteren 的实际行为只有上板能测。
 *      这是 P3 唯一的硬阻塞点。
 *   2. Interrupt Matrix（33%）：只有基址 0x20585000，没有寄存器定义。
 *   3. System Timer（91%）：只有基址 0x20399000，没有寄存器定义；
 *      退路是 Ch7 的 TIMG（54 位计数，已发布）做 tick。
 *   4. Reset and Clock（88%）、GPIO Matrix and IO MUX（89%）：
 *      引脚复用与时钟门控细节缺失，UART0 上 GPIO58/59 要等这两章。
 *   5. Direct Boot 只给了 magic 0xAEDB041D（6.2.2），镜像头的字段布局
 *      要照 ESP-IDF 源码确认。
 *
 * 另一处结构性差异：S31 没有 PCIe。Fortuna 现有的 PCIe ECAM + xHCI
 * 那条路在这块板上不存在，USB 走 2.0 OTG 与 USB Serial/JTAG。
 */

/* ---------- RTC(LP) 看门狗 ---------- */

/*
 * 上电后由 ROM 与二阶段 bootloader 武装，IDF 应用在启动早期把它关掉；
 * 不管它就会在约 1–2 秒后复位（rst:0x10 CHIP_LP_WDT_RESET），频率与
 * "中断有没有开"无关。
 *
 * 基址依据（本机取证）：bootloader 反汇编 lui a5,0x20801 后把该页地址
 * 当 wdt_hal 结构体首字传参，并直接读写页内 0x0 / 0x2c / 0x30。
 * 偏移依据：ESP-IDF master
 * components/soc/esp32s31/register/soc/rtc_wdt_reg.h
 *   CONFIG0=0x00 (BIT31=WDT_EN)  FEED=0x14 (BIT31)
 *   WPROTECT=0x18  INT_ENA=0x2c  INT_CLR=0x30  DATE=0x3fc
 * 这套寄存器与 esp32s3 的 RTC_CNTL_WDT 不是同一套，偏移也不同。
 */
#define PLATFORM_RTC_WDT_BASE 0x20801000u
#define PLATFORM_RTC_WDT_CONFIG0 (PLATFORM_RTC_WDT_BASE + 0x00u)
#define PLATFORM_RTC_WDT_FEED (PLATFORM_RTC_WDT_BASE + 0x14u)
#define PLATFORM_RTC_WDT_WPROTECT (PLATFORM_RTC_WDT_BASE + 0x18u)
#define PLATFORM_RTC_WDT_INT_ENA (PLATFORM_RTC_WDT_BASE + 0x2cu)
#define PLATFORM_RTC_WDT_INT_CLR (PLATFORM_RTC_WDT_BASE + 0x30u)
#define PLATFORM_RTC_WDT_DATE (PLATFORM_RTC_WDT_BASE + 0x3fcu)

#endif
