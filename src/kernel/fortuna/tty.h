#ifndef FORTUNA_TTY_H
#define FORTUNA_TTY_H

#include "types.h"
#include "termios.h"

struct process;

void tty_init(void);
void tty_input(char c);
void tty_break(void);
void tty_write(const char *buf, u32 len);
int tty_read_line(char *buf, u32 cap);
int tty_ioctl(struct process *p, unsigned int request, void *arg);

/* F003.21：控制终端属于控制会话，控制会话记录前台进程组。 */
int tty_claim_controlling(u32 sid, u32 pgid);
u32 tty_foreground_pgrp(u32 sid);
int tty_set_foreground(u32 sid, u32 pgid);

/*
 * F003.25：后台进程组读写控制终端时投递作业控制信号。
 * 返回 0 表示可以继续；-1 表示已投递 SIGTTIN/SIGTTOU。
 */
int tty_process_is_foreground(const struct process *p);
int tty_check_read(struct process *p);
int tty_check_write(struct process *p);

#endif
