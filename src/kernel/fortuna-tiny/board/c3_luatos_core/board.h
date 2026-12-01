#ifndef FORTUNA_TINY_BOARD_H
#define FORTUNA_TINY_BOARD_H

#include "config.h"
#include "uart.h"

/*
 * LuatOS / AirM2M ESP32-C3 Core Board (21 x 51 mm, 4 MB flash).
 *
 * The board in hand is the version with a USB-UART bridge (CH343/CH340
 * family); USB-C connects to UART0, so the console works over the same cable
 * used for flashing.  If the board turns out to be the USB-direct version,
 * UART0 must be wired to an external USB-TTL adapter instead.
 *
 * Avoid as control pins unless the schematic says otherwise:
 *   GPIO2/8/9  - strapping / boot
 *   GPIO18/19  - native USB D-/D+
 *   GPIO11     - VDD_SPI by default; needs efuse to become GPIO
 *   PWB (pin 15) - grounding it disables the on-board 3.3 V LDO
 */
#define BOARD_UART0_TX_GPIO 21
#define BOARD_UART0_RX_GPIO 20

#define BOARD_LED_STATUS_GPIO 12
#define BOARD_LED_AUX_GPIO    13
#define BOARD_BOOT_GPIO       9
#define BOARD_PWB_GPIO        15

typedef enum {
    BOARD_LED_STATUS = 0,
    BOARD_LED_AUX = 1,
} board_led_t;

void board_init(void);
void board_led_set(board_led_t led, bool on);

#endif
