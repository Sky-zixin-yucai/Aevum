#include "user/lib.h"

void user_entry(void) __attribute__((section(".user_entry"), noreturn));

void user_entry(void)
{
    user_puts("exec: U-mode program from ramfs\n");
    user_exit(0);
    for (;;)
        ;
}
