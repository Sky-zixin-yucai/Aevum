#ifndef FORTUNA_TINY_BOARD_H
#define FORTUNA_TINY_BOARD_H

#include "config.h"
#include "uart.h"

/*
 * ESP32-C3 SuperMini bring-up pin map.
 *
 * UART0 is the debug header, not the USB-C native USB pins.  The native USB
 * CDC/JTAG console is a separate driver and is not part of this first cut.
 */
#define BOARD_UART0_TX_GPIO 21
#define BOARD_UART0_RX_GPIO 20

void board_init(void);

#endif
