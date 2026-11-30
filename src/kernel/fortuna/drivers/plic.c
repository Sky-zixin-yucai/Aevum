#include "plic.h"

#include "types.h"
#include "uart.h"

#define PLIC_BASE 0x0c000000u
#define PLIC_CONTEXT_S_MODE 1u
#define UART0_IRQ 10u

static volatile u32 *const plic_priority =
    (volatile u32 *)(PLIC_BASE + 0x0000u);
static volatile u32 *const plic_enable =
    (volatile u32 *)(PLIC_BASE + 0x2000u + 0x80u * PLIC_CONTEXT_S_MODE);
static volatile u32 *const plic_threshold =
    (volatile u32 *)(PLIC_BASE + 0x200000u + 0x1000u * PLIC_CONTEXT_S_MODE);
static volatile u32 *const plic_claim =
    (volatile u32 *)(PLIC_BASE + 0x200004u + 0x1000u * PLIC_CONTEXT_S_MODE);

void plic_init(void)
{
    plic_priority[UART0_IRQ] = 1u;
    *plic_enable = (1u << UART0_IRQ);
    *plic_threshold = 0u;
}

void plic_handle(void)
{
    u32 irq = *plic_claim;

    if (irq == UART0_IRQ)
        uart_handle_irq();
    if (irq != 0u)
        *plic_claim = irq;
}
