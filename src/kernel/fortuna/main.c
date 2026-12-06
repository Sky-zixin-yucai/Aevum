#include "block_cache.h"
#include "drivers/plic.h"
#include "drivers/uart.h"
#include "drivers/virtio_blk.h"
#include "drivers/virtio_net.h"
#include "fixed.h"
#include "fortunafs.h"
#include "memoria_task.h"
#include "net/a2dp.h"
#include "net/net.h"
#include "path.h"
#include "process.h"
#include "ramfs.h"
#include "rt_platform.h"
#include "sched.h"
#include "trap.h"
#include "trig.h"
#include "tty.h"
#include "vm.h"

extern char user_entry[];
extern char __user_start[];
extern char __user_end[];

static void mount_block_device(void)
{
    int files;

    if (virtio_blk_init() != 0)
        return;

    block_cache_init();
    uart_puts("virtio-blk: base 0x");
    uart_put_hex(virtio_blk_base());
    uart_puts(" v");
    uart_put_u32(virtio_blk_version());
    uart_puts(" sectors ");
    uart_put_u32((u32)virtio_blk_capacity());
    uart_puts("\n");

    files = fortunafs_mount("disk");
    if (files < 0) {
        uart_puts("fortunafs: no valid image (");
        uart_put_u32((u32)(-files));
        uart_puts(")\n");
        return;
    }

    uart_puts("fortunafs: mounted /disk, files ");
    uart_put_u32((u32)files);
    uart_puts("\n");
}

/*
 * Boot smoke test for the shared geometry layer.  It is deliberately not a
 * vehicle command path: it proves that LINE/ARC and the 100 Hz path executor
 * are linked into the App kernel and produce the same Q16.16 results as the
 * x86 reference.  The shell/body layer will call these functions later.
 */
static void geometry_selftest(void)
{
    struct path_line_params line = {
        0, 0, FXONE * 3 / 10, 0, FXONE / 10, 0, 1000
    };
    struct path_arc_params arc = {
        0, 0, FXONE, 0, 0, 6554, 0, 0
    };
    struct path_status st;
    int i;

    if (!path_line_start(&line)) {
        uart_puts("geometry: LINE start FAIL\n");
        return;
    }
    for (i = 0; i < 400; i++) {
        path_step();
        path_status_get(&st);
        if (st.state == PATH_STATE_DONE) break;
    }
    uart_puts("geometry: LINE state=");
    uart_put_u32((u32)st.state);
    uart_puts(" len=");
    uart_put_u32((u32)st.length);
    uart_puts(" end=");
    uart_put_u32((u32)st.x);
    uart_puts("/");
    uart_put_u32((u32)st.z);
    uart_puts("\n");

    arc.sweep = fx_rad(DEG90);
    if (!path_arc_start(&arc)) {
        uart_puts("geometry: ARC start FAIL\n");
        return;
    }
    for (i = 0; i < 5000; i++) {
        path_step();
        path_status_get(&st);
        if (st.state == PATH_STATE_DONE) break;
    }
    uart_puts("geometry: ARC state=");
    uart_put_u32((u32)st.state);
    uart_puts(" len=");
    uart_put_u32((u32)st.length);
    uart_puts(" kappa=");
    uart_put_u32((u32)st.kappa);
    uart_puts("\n");
}

static void bring_up_network(void)
{
    u8 mac[6];
    u32 i;

    if (net_init() != 0) {
        uart_puts("net: no virtio-net device\n");
        return;
    }
    net_mac(mac);
    uart_puts("net: base 0x");
    uart_put_hex(virtio_net_base());
    uart_puts(" v");
    uart_put_u32(virtio_net_version());
    uart_puts(" mac ");
    for (i = 0; i < 6u; i++) {
        uart_put_hex(mac[i]);
        if (i != 5u)
            uart_putc(':');
    }
    uart_puts(" ip 0x");
    uart_put_hex(net_local_ip());
    uart_puts("\n");
}

int main(void)
{
    struct process *shell;

    uart_puts("Fortuna S-mode boot\n");
    uart_puts("vm: ");
    uart_put_u32(VM_HEAP_SIZE >> 20);
    uart_puts(" MiB promised per shard, storage ");
    uart_put_u32(vm_frame_total());
    uart_puts(" x 4 KiB\n");
    geometry_selftest();

    process_system_init();
    sched_init();
    vm_init();
    trap_init();
    plic_init();
    tty_init();
    ramfs_init();
    mount_block_device();
    uart_puts("a2dp: clip ");
    if (a2dp_clip_packets() == 0u)
        uart_puts("absent\n");
    else {
        uart_put_u32(a2dp_clip_packets());
        uart_puts(" packets\n");
    }
    uart_enable_rx_irq();
    bring_up_network();

    shell = process_alloc();
    if (shell != 0)
        (void)tty_claim_controlling(shell->desc.sid, shell->desc.pgid);
    if (shell == 0 || process_set_state(shell, PROCESS_READY) != 0 ||
        vm_space_create_image(&shell->vm, shell->desc.slot,
                              (const void *)__user_start,
                              (u32)(__user_end - __user_start)) != 0 ||
        thread_create_user((u32)user_entry, VM_USER_TOP, 7, shell) == 0) {
        uart_puts("Fortuna: user shell create failed\n");
    }

    vm_enable();
    uart_puts("shell ready\n");
#ifndef FORTUNA_RENODE
    rt_control_start();
#endif
    memoria_task_start();
    timer_start();

    thread_exit();
}
