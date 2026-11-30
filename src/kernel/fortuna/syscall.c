#include "syscall.h"

#include "block_cache.h"
#include "drivers/uart.h"
#include "sched.h"
#include "tty.h"
#include "types.h"
#include "vfs.h"
#include "vm.h"

#define USER_BASE 0x81000000u
#define USER_END 0x81003000u
#define USER_CODE 0x81000000u
#define USER_CODE_PAGE 4096u
#define USER_EXEC_HEADER 4u
#define USER_EXEC_ENTRY (USER_CODE + USER_EXEC_HEADER)
#define SSTATUS_SPIE (1u << 5)
#define SSTATUS_SUM (1u << 18)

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
    u32 offset = frame->regs[10];
    u32 ptr = frame->regs[11];
    u32 cap = frame->regs[12];
    const struct vfs_node *node = vfs_at(index);
    int count;

    if (node == 0 || !user_range_ok(ptr, cap)) {
        frame->regs[9] = (u32)-1;
        return;
    }

    count = vfs_read_node(node, offset, (void *)ptr, cap);
    frame->regs[9] = (u32)count;
}

static void sys_vfs_write(struct trap_frame *frame)
{
    u32 index = frame->regs[9];
    u32 offset = frame->regs[10];
    u32 ptr = frame->regs[11];
    u32 len = frame->regs[12];
    const struct vfs_node *node = vfs_at(index);
    int count;

    if (node == 0 || !user_range_ok(ptr, len)) {
        frame->regs[9] = (u32)-1;
        return;
    }

    count = vfs_write_node(node, offset, (const void *)ptr, len);
    frame->regs[9] = (u32)count;
}

static void sys_block_stat(struct trap_frame *frame)
{
    u32 which = frame->regs[9];

    switch (which) {
    case 0:
        frame->regs[9] = block_cache_hits();
        break;
    case 1:
        frame->regs[9] = block_cache_misses();
        break;
    case 2:
        frame->regs[9] = block_cache_writes();
        break;
    default:
        frame->regs[9] = (u32)-1;
        break;
    }
}

static void sys_exec(struct trap_frame *frame)
{
    u32 path = frame->regs[9];
    const struct vfs_node *node;
    u8 *code = (u8 *)USER_CODE;
    static u8 image[USER_CODE_PAGE];
    int count;
    u32 i;

    if (!user_string_ok(path)) {
        frame->regs[9] = (u32)-1;
        return;
    }

    node = vfs_lookup((const char *)path);
    if (node == 0 || node->size <= USER_EXEC_HEADER ||
        node->size > USER_CODE_PAGE) {
        frame->regs[9] = (u32)-1;
        return;
    }

    count = vfs_read_node(node, 0, image, node->size);
    if (count != (int)node->size) {
        frame->regs[9] = (u32)-1;
        return;
    }
    if (image[0] != 'F' || image[1] != 'E' ||
        image[2] != 'X' || image[3] != 'E') {
        frame->regs[9] = (u32)-1;
        return;
    }

    vm_user_code_writable();
    for (i = 0; i < USER_CODE_PAGE; i++)
        code[i] = 0;
    for (i = USER_EXEC_HEADER; i < node->size; i++)
        code[i] = image[i];
    vm_user_code_executable();

    for (i = 0; i < sizeof(frame->regs) / sizeof(frame->regs[0]); i++)
        frame->regs[i] = 0;
    frame->sepc = USER_EXEC_ENTRY;
    frame->sstatus = SSTATUS_SPIE | SSTATUS_SUM;
}

static void sys_thread_stat(struct trap_frame *frame){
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
    case SYS_VFS_WRITE:
        sys_vfs_write(frame);
        break;
    case SYS_BLOCK_STAT:
        sys_block_stat(frame);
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
    case SYS_EXEC:
        sys_exec(frame);
        break;
    default:
        frame->regs[9] = (u32)-1;
        break;
    }
}
