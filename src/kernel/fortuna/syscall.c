#include "syscall.h"

#include "drivers/uart.h"
#include "sched.h"
#include "tty.h"
#include "types.h"
#include "vfs.h"

#define USER_BASE 0x81000000u
#define USER_END 0x81002000u

static int user_range_ok(u32 ptr, u32 len)
{
    u32 end = ptr + len;

    if (end < ptr)
        return 0;
    return ptr >= USER_BASE && end <= USER_END;
}

static int user_string_ok(u32 ptr)
{
    u32 i;

    if (ptr < USER_BASE || ptr >= USER_END)
        return 0;
    for (i = 0; ptr + i < USER_END && i < 256u; i++) {
        if (((volatile u8 *)ptr)[i] == 0)
            return 1;
    }
    return 0;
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

static void sys_read(struct trap_frame *frame)
{
    u32 ptr = frame->regs[9];
    u32 cap = frame->regs[10];
    int n;

    if (cap == 0 || !user_range_ok(ptr, cap)) {
        frame->regs[9] = (u32)-1;
        return;
    }

    n = tty_read_line((char *)ptr, cap);
    frame->regs[9] = (u32)n;
}

static void sys_vfs_info(struct trap_frame *frame)
{
    u32 index = frame->regs[9];
    u32 name = frame->regs[10];
    u32 cap = frame->regs[11];
    const struct vfs_node *node = vfs_at(index);
    u32 i;
    u32 n = 0;

    if (node == 0 || cap == 0 || !user_range_ok(name, cap)) {
        frame->regs[9] = (u32)-1;
        return;
    }

    while (node->name[n] != '\0' && n + 1u < cap)
        n++;
    for (i = 0; i < n; i++)
        ((volatile u8 *)name)[i] = (u8)node->name[i];
    ((volatile u8 *)name)[n] = '\0';
    frame->regs[9] = node->size;
}

static void sys_vfs_open(struct trap_frame *frame)
{
    u32 path = frame->regs[9];
    const struct vfs_node *node;
    u32 i;

    if (!user_string_ok(path)) {
        frame->regs[9] = (u32)-1;
        return;
    }

    node = vfs_lookup((const char *)path);
    if (node == 0) {
        frame->regs[9] = (u32)-1;
        return;
    }

    for (i = 0; i < vfs_capacity(); i++) {
        if (vfs_at(i) == node) {
            frame->regs[9] = i;
            return;
        }
    }
    frame->regs[9] = (u32)-1;
}

static void sys_vfs_read(struct trap_frame *frame)
{
    u32 index = frame->regs[9];
    u32 ptr = frame->regs[10];
    u32 cap = frame->regs[11];
    const struct vfs_node *node = vfs_at(index);
    u32 count;
    u32 i;

    if (node == 0 || !user_range_ok(ptr, cap)) {
        frame->regs[9] = (u32)-1;
        return;
    }

    count = node->size;
    if (count > cap)
        count = cap;
    for (i = 0; i < count; i++)
        ((volatile u8 *)ptr)[i] = (u8)node->data[i];
    frame->regs[9] = count;
}

static void sys_thread_stat(struct trap_frame *frame)
{
    u32 index = frame->regs[9];
    u8 priority;
    u8 state;

    if (!sched_thread_info(index, &priority, &state)) {
        frame->regs[9] = (u32)-1;
        return;
    }
    frame->regs[9] = ((u32)priority << 8) | state;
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
    case SYS_READ:
        sys_read(frame);
        break;
    case SYS_VFS_COUNT:
        frame->regs[9] = vfs_capacity();
        break;
    case SYS_VFS_INFO:
        sys_vfs_info(frame);
        break;
    case SYS_VFS_OPEN:
        sys_vfs_open(frame);
        break;
    case SYS_VFS_READ:
        sys_vfs_read(frame);
        break;
    case SYS_TICKS:
        frame->regs[9] = sched_ticks();
        break;
    case SYS_THREAD_COUNT:
        frame->regs[9] = sched_thread_capacity();
        break;
    case SYS_THREAD_STAT:
        sys_thread_stat(frame);
        break;
    default:
        frame->regs[9] = (u32)-1;
        break;
    }
}
