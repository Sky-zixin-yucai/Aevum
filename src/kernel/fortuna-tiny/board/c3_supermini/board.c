#include "board.h"

void board_init(void)
{
    /*
     * The C3 ROM leaves UART0 on GPIO20/21 at 115200 8N1 for its console.
     * uart_init() only makes that explicit; the GPIO matrix setup comes with
     * the real board bring-up once the SuperMini header is measured.
     */
    uart_init();
}
