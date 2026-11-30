#ifndef FORTUNA_TTY_H
#define FORTUNA_TTY_H

#include "types.h"

void tty_init(void);
void tty_input(char c);
int tty_read_line(char *buf, u32 cap);

#endif
