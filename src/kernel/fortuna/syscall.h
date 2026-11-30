#ifndef FORTUNA_SYSCALL_H
#define FORTUNA_SYSCALL_H

#include "trap.h"

#define SYS_WRITE 1u
#define SYS_EXIT 2u

void syscall_dispatch(struct trap_frame *frame);

#endif
