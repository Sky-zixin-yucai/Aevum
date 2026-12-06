#include "plic.h"

#include "platform.h"
#include "types.h"
#include "uart.h"

static volatile u32 *const plic_priority =
    (volatile u32 *)(PLATFORM_PLIC_BASE + 0x0000u);
static volatile u32 *const plic_enable =
    (volatile u32 *)(PLATFORM_PLIC_BASE + 0x2000u +
                     0x80u * PLATFORM_PLIC_CONTEXT);
static volatile u32 *const plic_threshold =
    (volatile u32 *)(PLATFORM_PLIC_BASE + 0x200000u +
                     0x1000u * PLATFORM_PLIC_CONTEXT);
static volatile u32 *const plic_claim =
    (volatile u32 *)(PLATFORM_PLIC_BASE + 0x200004u +
                     0x1000u * PLATFORM_PLIC_CONTEXT);

void plic_init(void)
{
    plic_priority[PLATFORM_UART_IRQ] = 1u;
    *plic_enable = (1u << PLATFORM_UART_IRQ);
    *plic_threshold = 0u;
}

void plic_handle(void)
{
    u32 irq = *plic_claim;

    if (irq == PLATFORM_UART_IRQ)
        uart_handle_irq();
    if (irq != 0u)
        *plic_claim = irq;
}
