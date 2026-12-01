#ifndef FORTUNA_TTY_H
#define FORTUNA_TTY_H

#include "types.h"

void tty_init(void);
void tty_input(char c);
int tty_read_line(char *buf, u32 cap);

/* F003.21：控制终端属于控制会话，控制会话记录前台进程组。 */
int tty_claim_controlling(u32 sid, u32 pgid);
u32 tty_foreground_pgrp(u32 sid);
int tty_set_foreground(u32 sid, u32 pgid);

#endif
