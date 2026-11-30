#include "drivers/plic.h"
#include "drivers/uart.h"
#include "drivers/virtio_blk.h"
#include "ramfs.h"
#include "sched.h"
#include "trap.h"
#include "tty.h"
#include "vm.h"

extern char user_entry[];
extern char __user_stack_top[];

static u8 block_sector[512];

static void probe_block_device(void)
{
    u32 i;

    if (virtio_blk_init() != 0)
        return;

    uart_puts("virtio-blk: base 0x");
    uart_put_hex(virtio_blk_base());
    uart_puts(" v");
    uart_put_u32(virtio_blk_version());
    uart_puts(" sectors ");
    uart_put_u32((u32)virtio_blk_capacity());
    uart_puts("\n");

    if (virtio_blk_read(0, block_sector) != 0) {
        uart_puts("virtio-blk: sector 0 read failed\n");
        return;
    }
    uart_puts("virtio-blk: sector 0: ");
    for (i = 0; i < 32u && block_sector[i] != '\0' &&
                block_sector[i] != '\n'; i++)
        uart_putc((char)block_sector[i]);
    uart_puts("\n");
}

int main(void)
{
    uart_puts("Fortuna S-mode boot\n");

    sched_init();
    vm_init();
    trap_init();
    plic_init();
    tty_init();
    ramfs_init();
    probe_block_device();
    uart_enable_rx_irq();

    if (thread_create_user((u32)user_entry, (u32)__user_stack_top, 7) == 0) {
        uart_puts("Fortuna: user shell create failed\n");
    }

    vm_enable();
    uart_puts("shell ready\n");
    timer_start();

    thread_exit();
}
