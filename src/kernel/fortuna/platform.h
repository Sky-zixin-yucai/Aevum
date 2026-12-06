#ifndef FORTUNA_PLATFORM_H
#define FORTUNA_PLATFORM_H

/*
 * 平台常量：内核里与具体板子绑定的地址都从这里取。
 *
 * 现在只有 QEMU virt 一个实现。换板时新增 platform_<board>.h，在下面加
 * 一个分支，由构建传 -DBOARD_<board>；驱动和 vm.c 不用改。链接脚本是例外：
 * 内存布局不同的板子（比如 flash XIP + SRAM）本来就该有自己的 linker.ld。
 */

#if defined(BOARD_ESP32S31)
#include "platform_esp32s31.h"
#else
#include "platform_qemu_virt.h"
#endif

#endif
