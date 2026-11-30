#include "syscall.h"

#include "drivers/uart.h"
#include "sched.h"
#include "types.h"

#define USER_BASE 0x81000000u
#define USER_END 0x81002000u

static int user_range_ok(u32 ptr, u32 len)
{
    u32 end = ptr + len;

    if (end < ptr)
        return 0;
    return ptr >= USER_BASE && end <= USER_END;
}

static void sys_write(struct trap_frame *frame)
{
    u32 ptr = frame->regs[9];
    u32 len = frame->regs[10];
    u32 i;

    if (!user_range_ok(ptr, len)) {
        frame->regs[9] = (u32)-1;
        return;
    }

    for (i = 0; i < len; i++)
        uart_putc((char)((volatile u8 *)ptr)[i]);

    frame->regs[9] = len;
}

void syscall_dispatch(struct trap_frame *frame)
{
    u32 number = frame->regs[16]; /* a7 = x17 */

    switch (number) {
    case SYS_WRITE:
        sys_write(frame);
        break;
    case SYS_EXIT:
        sched_exit_current();
        break;
    default:
        frame->regs[9] = (u32)-1;
        break;
    }
}
