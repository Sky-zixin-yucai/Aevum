#include "lib.h"

#define ALT_BASE 0x81005000u
#define ALT_SIZE 0x800u
#define ALT_MARK 0x41545354u   /* "ATST" */
#define NORMAL_MARK 0x4e4f524du /* "NORM" */

static void fail(const char *msg) __attribute__((noreturn));

static void fail(const char *msg)
{
    user_puts(msg);
    user_exit(1);
    for (;;)
        ;
}

static void on_sigint(long sig, struct user_sigframe *frame)
{
    u32 f = (u32)frame;

    if (sig != SIGINT)
        fail("altstack: wrong signal FAIL\n");
    if (f >= ALT_BASE && f + sizeof(*frame) <= ALT_BASE + ALT_SIZE) {
        user_puts("altstack: handler on alt\n");
        frame->regs[9] = ALT_MARK;
    } else {
        user_puts("altstack: handler normal\n");
        frame->regs[9] = NORMAL_MARK;
    }
    user_sigreturn(frame);
}

void user_entry(void) __attribute__((section(".user_entry"), noreturn));

void user_entry(void)
{
    u32 old[2];
    long ret;

    user_puts("altstack: start\n");

    old[0] = 0xdeadbeefu;
    old[1] = 0xdeadbeefu;
    if (user_sigaltstack(0, 0, old) != 0 ||
        old[0] != 0 || old[1] != 0)
        fail("altstack: initial query FAIL\n");

    if (user_sigaltstack(ALT_BASE, ALT_SIZE, old) != 0 ||
        old[0] != 0 || old[1] != 0)
        fail("altstack: set FAIL\n");
    user_puts("altstack: config PASS\n");

    if (user_sigaction_flags(SIGINT, on_sigint, SA_ONSTACK) != 0)
        fail("altstack: sigaction FAIL\n");

    ret = user_kill(user_getpid(), SIGINT);
    if ((u32)ret != ALT_MARK)
        fail("altstack: alt path FAIL\n");
    user_puts("altstack: alt PASS\n");

    old[0] = 0;
    old[1] = 0;
    if (user_sigaltstack(0, 0, old) != 0 ||
        old[0] != ALT_BASE || old[1] != ALT_SIZE)
        fail("altstack: disable FAIL\n");

    ret = user_kill(user_getpid(), SIGINT);
    if ((u32)ret != NORMAL_MARK)
        fail("altstack: fallback FAIL\n");
    user_puts("altstack: fallback PASS\n");
    user_puts("altstack: PASS\n");
    user_exit(0);
    for (;;)
        ;
}
