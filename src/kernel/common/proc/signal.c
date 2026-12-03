#include "signal.h"

static int sig_valid(proc_u32 number)
{
    return number != 0u && number <= PROC_SIG_MAX;
}

void proc_sig_init(struct proc_sig *sig)
{
    if (sig == 0)
        return;
    proc_mem_zero(sig, (proc_u32)sizeof(*sig));
}

void proc_sig_reset_handlers(struct proc_sig *sig)
{
    proc_u32 i;

    if (sig == 0)
        return;
    for (i = 0; i <= PROC_SIG_MAX; i++) {
        sig->handler[i] = PROC_SIG_DFL;
        sig->flags[i] = 0u;
    }
    sig->in_handler = 0u;
    sig->active_sig = 0u;
}

int proc_sig_send(struct proc_sig *sig, proc_u32 number)
{
    proc_u32 bit;

    if (sig == 0 || !sig_valid(number))
        return -1;
    bit = PROC_SIG_BIT(number);
    if (sig->handler[number] == PROC_SIG_IGN) {
        sig->pending &= ~bit;
        sig->last = number;
        return 0;
    }
    sig->pending |= bit;
    sig->last = number;
    return 0;
}

proc_u32 proc_sig_next(struct proc_sig *sig)
{
    proc_u32 number;

    if (sig == 0 || sig->pending == 0u)
        return 0u;
    for (number = 1u; number <= PROC_SIG_MAX; number++) {
        proc_u32 bit = PROC_SIG_BIT(number);

        if ((sig->pending & bit) == 0u)
            continue;
        sig->pending &= ~bit;
        sig->last = number;
        return number;
    }
    return 0u;
}

proc_u32 proc_sig_take(struct proc_sig *sig, proc_u32 set)
{
    proc_u32 number;

    if (sig == 0 || sig->pending == 0u || set == 0u)
        return 0u;
    for (number = 1u; number <= PROC_SIG_MAX; number++) {
        proc_u32 bit = PROC_SIG_BIT(number);

        if ((sig->pending & bit) == 0u || (set & bit) == 0u)
            continue;
        sig->pending &= ~bit;
        sig->last = number;
        return number;
    }
    return 0u;
}

proc_u32 proc_sig_peek(const struct proc_sig *sig)
{
    proc_u32 number;

    if (sig == 0 || sig->pending == 0u)
        return 0u;
    for (number = 1u; number <= PROC_SIG_MAX; number++) {
        if ((sig->pending & PROC_SIG_BIT(number)) != 0u)
            return number;
    }
    return 0u;
}

proc_u32 proc_sig_peek_unblocked(const struct proc_sig *sig)
{
    proc_u32 number;

    if (sig == 0 || sig->pending == 0u)
        return 0u;
    for (number = 1u; number <= PROC_SIG_MAX; number++) {
        proc_u32 bit = PROC_SIG_BIT(number);

        if ((sig->pending & bit) == 0u)
            continue;
        if (number != PROC_SIGKILL && (sig->blocked & bit) != 0u)
            continue;
        return number;
    }
    return 0u;
}

proc_u32 proc_sig_pending(const struct proc_sig *sig)
{
    return sig != 0 ? sig->pending : 0u;
}

proc_u32 proc_sig_last(const struct proc_sig *sig)
{
    return sig != 0 ? sig->last : 0u;
}

int proc_sig_clear(struct proc_sig *sig, proc_u32 number)
{
    if (sig == 0 || !sig_valid(number))
        return -1;
    sig->pending &= ~PROC_SIG_BIT(number);
    return 0;
}

proc_u32 proc_sig_mask(const struct proc_sig *sig)
{
    return sig != 0 ? sig->blocked : 0u;
}

int proc_sig_mask_set(struct proc_sig *sig, proc_u32 how, proc_u32 mask)
{
    proc_u32 bits;
    proc_u32 blocked;

    if (sig == 0 || how > PROC_SIG_SETMASK)
        return -1;
    bits = mask & PROC_SIG_SET_MASK;
    bits &= ~PROC_SIG_BIT(PROC_SIGKILL);
    bits &= ~PROC_SIG_BIT(PROC_SIGSTOP);
    blocked = sig->blocked;
    if (how == PROC_SIG_BLOCK)
        blocked |= bits;
    else if (how == PROC_SIG_UNBLOCK)
        blocked &= ~bits;
    else
        blocked = bits;
    blocked &= ~PROC_SIG_BIT(PROC_SIGKILL);
    blocked &= ~PROC_SIG_BIT(PROC_SIGSTOP);
    sig->blocked = blocked;
    return 0;
}

int proc_sig_set_handler(struct proc_sig *sig, proc_u32 number, proc_u32 handler,
                         proc_u32 flags)
{
    if (sig == 0 || !sig_valid(number))
        return -1;
    if (number == PROC_SIGKILL || number == PROC_SIGSTOP)
        return -1;
    sig->handler[number] = handler;
    sig->flags[number] = flags;
    if (handler == PROC_SIG_IGN)
        sig->pending &= ~PROC_SIG_BIT(number);
    return 0;
}

proc_u32 proc_sig_handler(const struct proc_sig *sig, proc_u32 number)
{
    if (sig == 0 || !sig_valid(number))
        return PROC_SIG_DFL;
    return sig->handler[number];
}

proc_u32 proc_sig_flags(const struct proc_sig *sig, proc_u32 number)
{
    if (sig == 0 || !sig_valid(number))
        return 0u;
    return sig->flags[number];
}

proc_u32 proc_sig_interrupt_pending(const struct proc_sig *sig)
{
    proc_u32 number;

    if (sig == 0)
        return 0u;
    if ((sig->pending & PROC_SIG_BIT(PROC_SIGKILL)) != 0u)
        return PROC_SIGKILL;
    if (sig->in_handler != 0u)
        return 0u;
    for (number = 1u; number <= PROC_SIG_MAX; number++) {
        proc_u32 bit = PROC_SIG_BIT(number);
        proc_u32 handler;

        if ((sig->pending & bit) == 0u || (sig->blocked & bit) != 0u)
            continue;
        handler = sig->handler[number];
        if (handler == PROC_SIG_IGN)
            continue;
        if ((number == PROC_SIGCHLD || number == PROC_SIGCONT) &&
            handler == PROC_SIG_DFL)
            continue;
        return number;
    }
    return 0u;
}

int proc_sig_fatal_default(proc_u32 number)
{
    return number == PROC_SIGKILL || number == PROC_SIGTERM ||
           number == PROC_SIGSEGV || number == PROC_SIGPIPE ||
           number == PROC_SIGQUIT;
}

int proc_sig_inherit(struct proc_sig *child, const struct proc_sig *parent)
{
    proc_u32 i;

    if (child == 0 || parent == 0)
        return -1;
    for (i = 0; i <= PROC_SIG_MAX; i++) {
        child->handler[i] = parent->handler[i];
        child->flags[i] = parent->flags[i];
    }
    child->blocked = parent->blocked;
    child->in_handler = 0u;
    child->active_sig = 0u;
    return 0;
}

int proc_sig_enter(struct proc_sig *sig, proc_u32 number)
{
    if (sig == 0 || !sig_valid(number) || sig->in_handler != 0u)
        return -1;
    sig->in_handler = 1u;
    sig->active_sig = (proc_u8)number;
    return 0;
}

int proc_sig_leave(struct proc_sig *sig)
{
    if (sig == 0 || sig->in_handler == 0u)
        return -1;
    sig->in_handler = 0u;
    sig->active_sig = 0u;
    return 0;
}

int proc_sig_in_handler(const struct proc_sig *sig)
{
    return sig != 0 && sig->in_handler != 0u;
}
