#ifndef AEVUM_COMMON_PROC_SIGNAL_H
#define AEVUM_COMMON_PROC_SIGNAL_H

#include "proc_types.h"

/*
 * 信号状态机：位图、最低信号号选择、屏蔽字归一化、SIG_IGN 丢弃、
 * 默认终止判定。只操作 struct proc_sig，不认识线程、地址空间和用户指针。
 *
 * 内核侧只保留策略：App 校验 handler 落在用户代码段；Tiny 只接受静态入口。
 */

void proc_sig_init(struct proc_sig *sig);
/* exec 语义：清 handler/flags，保留 blocked 和 pending 由调用方决定。 */
void proc_sig_reset_handlers(struct proc_sig *sig);

int proc_sig_send(struct proc_sig *sig, proc_u32 number);
proc_u32 proc_sig_next(struct proc_sig *sig);
proc_u32 proc_sig_take(struct proc_sig *sig, proc_u32 set);
proc_u32 proc_sig_peek(const struct proc_sig *sig);
proc_u32 proc_sig_peek_unblocked(const struct proc_sig *sig);
proc_u32 proc_sig_pending(const struct proc_sig *sig);
proc_u32 proc_sig_last(const struct proc_sig *sig);
int proc_sig_clear(struct proc_sig *sig, proc_u32 number);

proc_u32 proc_sig_mask(const struct proc_sig *sig);
int proc_sig_mask_set(struct proc_sig *sig, proc_u32 how, proc_u32 mask);

/* 只校验信号号；handler 是否合法由内核策略决定。 */
int proc_sig_set_handler(struct proc_sig *sig, proc_u32 number, proc_u32 handler,
                         proc_u32 flags);
proc_u32 proc_sig_handler(const struct proc_sig *sig, proc_u32 number);
proc_u32 proc_sig_flags(const struct proc_sig *sig, proc_u32 number);

/* 会打断阻塞系统调用的信号；SIGKILL 永远返回，handler 运行时不返回其他。 */
proc_u32 proc_sig_interrupt_pending(const struct proc_sig *sig);

/* 默认动作是终止的信号：KILL/TERM/SEGV/PIPE。 */
int proc_sig_fatal_default(proc_u32 number);

/* fork 继承：handler/flags/blocked 复制，in_handler/active_sig 清零。 */
int proc_sig_inherit(struct proc_sig *child, const struct proc_sig *parent);

/* handler 现场：进入后 in_handler=1，其他信号延迟；leave 清理两者。 */
int proc_sig_enter(struct proc_sig *sig, proc_u32 number);
int proc_sig_leave(struct proc_sig *sig);
int proc_sig_in_handler(const struct proc_sig *sig);

#endif
