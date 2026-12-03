#ifndef AEVUM_COMMON_PROC_TABLE_H
#define AEVUM_COMMON_PROC_TABLE_H

#include "proc_types.h"

/*
 * 静态进程表：槽位分配、PID 递增、父子查找、进程组/会话查询、状态机。
 *
 * 表本身不分配内存：slots 指向内核提供的槽数组，stride 是一个槽的字节数。
 * 内核把 proc_desc 作为宿主对象的第一个成员内嵌，因此
 * (struct host *)proc_table_at(...) 直接就是宿主指针，不需要额外映射表。
 * stride 让“描述符内嵌在更大的结构里”仍然能正确按下标寻址。
 */

void proc_table_init(struct proc_table *t, struct proc_desc *slots, proc_u32 cap,
                     proc_u32 stride);
struct proc_desc *proc_table_alloc(struct proc_table *t);
struct proc_desc *proc_table_find(struct proc_table *t, proc_u32 pid);
struct proc_desc *proc_table_at(struct proc_table *t, proc_u32 slot);
int proc_table_release(struct proc_table *t, struct proc_desc *d);
proc_u32 proc_table_count(const struct proc_table *t);
proc_u32 proc_table_capacity(const struct proc_table *t);
int proc_table_live(const struct proc_table *t, proc_u32 pid);

/* pid==0 表示“任意一个子进程”。 */
struct proc_desc *proc_table_child(struct proc_table *t, proc_u32 ppid, proc_u32 pid);

/*
 * wait 的可报告子进程选择：ZOMBIE 立即返回；否则按
 * WCONTINUED 事件、WUNTRACED 停止事件、第一个活着的子进程依次回退。
 * pid==0 表示任意直系子进程；first_out 返回第一个活着的子进程（可为 0），
 * 调用方用它判断“还有子进程，只是都不能报告”，从而决定阻塞还是 ECHILD。
 */
struct proc_desc *proc_table_wait_scan(struct proc_table *t, proc_u32 ppid,
                                       proc_u32 pid, proc_u32 options,
                                       struct proc_desc **first_out);

int proc_table_group_exists(struct proc_table *t, proc_u32 pgid);
int proc_table_group_in_session(struct proc_table *t, proc_u32 pgid, proc_u32 sid);
int proc_table_session_exists(struct proc_table *t, proc_u32 sid);
int proc_table_reparent(struct proc_table *t, struct proc_desc *from,
                        struct proc_desc *to);

int proc_state_transition_allowed(proc_u8 from, proc_u8 to);
const char *proc_state_name(proc_u8 state);

#endif
