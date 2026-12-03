#include <stdio.h>

#include "process.h"

struct thread {
    u32 marker;
};

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

static void test_alloc_and_lookup(void)
{
    struct process *a;
    struct process *b;

    process_system_init();
    CHECK(process_count() == 0);
    CHECK(process_current() == 0);

    a = process_alloc();
    CHECK(a != 0);
    CHECK(a->desc.pid == 1);
    CHECK(a->desc.state == PROCESS_NEW);
    CHECK(a->blocks == 0);
    CHECK(a->desc.exit_code == 0);
    CHECK(a->desc.parent == 0);
    CHECK(a->waiting_child == 0);
    CHECK(a->vm.used == 0);
    CHECK(a->desc.slot == 0);
    CHECK(a->thread == 0);
    CHECK(a->fds.entries[0].used && a->fds.entries[0].readable);
    CHECK(a->fds.entries[1].used && a->fds.entries[1].writable);
    CHECK(a->fds.entries[2].used && a->fds.entries[2].writable);
    CHECK(a->fds.entries[3].used == 0);

    b = process_alloc();
    CHECK(b != 0);
    CHECK(b->desc.pid == 2);
    CHECK(b->desc.state == PROCESS_NEW);
    CHECK(b->desc.slot == 1);

    CHECK(process_find(1) == a);
    CHECK(process_find(2) == b);
    CHECK(process_find(0) == 0);
    CHECK(process_find(99) == 0);
    CHECK(process_at(0) == a);
    CHECK(process_at(1) == b);
    CHECK(process_at(99) == 0);
    CHECK(process_capacity() == FORTUNA_MAX_PROCESSES);
    CHECK(process_count() == 2);
}

static void test_state_machine(void)
{
    struct process *p;

    process_system_init();
    p = process_alloc();
    CHECK(p != 0);
    CHECK(process_set_current(p) == -1);
    CHECK(process_current() == 0);

    CHECK(process_set_state(p, PROCESS_READY) == 0);
    CHECK(p->desc.state == PROCESS_READY);
    CHECK(p->blocks == 0);
    CHECK(process_set_state(p, PROCESS_STOPPED) == 0);
    CHECK(p->desc.state == PROCESS_STOPPED);
    CHECK(process_set_state(p, PROCESS_RUNNING) == -1);
    CHECK(process_set_state(p, PROCESS_READY) == 0);
    CHECK(p->desc.state == PROCESS_READY);
    CHECK(process_set_state(p, PROCESS_BLOCKED) == -1);
    CHECK(p->blocks == 0);
    CHECK(process_set_state(p, PROCESS_ZOMBIE) == 0);
    CHECK(process_set_state(p, PROCESS_READY) == -1);
    CHECK(process_set_state(p, PROCESS_UNUSED) == -1);
    CHECK(process_set_state(0, PROCESS_READY) == -1);

    process_system_init();
    p = process_alloc();
    CHECK(process_set_state(p, PROCESS_READY) == 0);
    CHECK(process_set_current(p) == 0);
    CHECK(process_current() == p);
    CHECK(process_current_set_state(PROCESS_RUNNING) == 0);
    CHECK(p->desc.state == PROCESS_RUNNING);
    CHECK(process_current_set_state(PROCESS_READY) == 0);
    CHECK(p->desc.state == PROCESS_READY);
    CHECK(process_set_current(p) == 0);
    CHECK(process_current_set_state(PROCESS_RUNNING) == 0);
    CHECK(process_current_set_state(PROCESS_BLOCKED) == 0);
    CHECK(p->desc.state == PROCESS_BLOCKED);
    CHECK(p->blocks == 1);
    CHECK(process_current_set_state(PROCESS_READY) == 0);
    CHECK(p->desc.state == PROCESS_READY);
    CHECK(p->blocks == 1);
    CHECK(process_current_set_state(PROCESS_RUNNING) == 0);
    CHECK(process_current_set_state(PROCESS_BLOCKED) == 0);
    CHECK(p->blocks == 2);
    CHECK(process_current_set_state(PROCESS_READY) == 0);
    CHECK(process_current_set_state(PROCESS_ZOMBIE) == 0);
    CHECK(p->desc.state == PROCESS_ZOMBIE);
    CHECK(process_set_current(p) == -1);
    CHECK(process_current() == p);
    CHECK(process_release(p) == -1);

    CHECK(process_set_current(0) == 0);
    CHECK(process_current() == 0);
    CHECK(process_current_set_state(PROCESS_READY) == -1);
    CHECK(process_release(p) == 0);
    CHECK(p->desc.state == PROCESS_UNUSED);
    CHECK(process_find(p->desc.pid) == 0);
    CHECK(process_count() == 0);
}

static void test_release_and_reuse(void)
{
    struct process *a;
    struct process *b;

    process_system_init();
    a = process_alloc();
    b = process_alloc();
    CHECK(a != 0);
    CHECK(b != 0);

    CHECK(process_set_state(a, PROCESS_READY) == 0);
    CHECK(process_set_current(a) == 0);
    CHECK(process_release(a) == -1);
    CHECK(process_release(a) == -1);

    CHECK(process_set_state(b, PROCESS_READY) == 0);
    CHECK(process_set_current(b) == 0);
    CHECK(process_release(a) == 0);
    CHECK(a->desc.state == PROCESS_UNUSED);
    CHECK(process_find(a->desc.pid) == 0);
    CHECK(process_count() == 1);

    CHECK(process_release(b) == -1);
    CHECK(process_set_current(0) == 0);
    CHECK(process_release(b) == 0);
    CHECK(process_count() == 0);

    a = process_alloc();
    CHECK(a != 0);
    CHECK(a->desc.slot == 0);
    CHECK(a->desc.pid == 3);
    CHECK(a->desc.state == PROCESS_NEW);
}

static void test_full_table(void)
{
    u32 i;
    struct process *p;

    process_system_init();
    for (i = 0; i < FORTUNA_MAX_PROCESSES; i++) {
        p = process_alloc();
        CHECK(p != 0);
        CHECK(p->desc.state == PROCESS_NEW);
        CHECK(p->desc.slot == i);
    }

    CHECK(process_count() == FORTUNA_MAX_PROCESSES);
    CHECK(process_alloc() == 0);

    for (i = 0; i < FORTUNA_MAX_PROCESSES; i++) {
        p = process_at(i);
        CHECK(p != 0);
        CHECK(p->desc.state != PROCESS_UNUSED);
        CHECK(process_release(p) == 0);
    }

    CHECK(process_count() == 0);
}

static void test_thread_binding(void)
{
    struct process *p;
    struct thread t;
    struct thread other;

    process_system_init();
    p = process_alloc();
    CHECK(p != 0);
    CHECK(process_bind_thread(p, 0) == -1);
    CHECK(process_set_state(p, PROCESS_READY) == 0);
    CHECK(process_bind_thread(p, &t) == 0);
    CHECK(p->thread == &t);
    CHECK(process_bind_thread(p, &other) == -1);
    CHECK(p->thread == &t);
    CHECK(process_release(p) == -1);
    CHECK(process_bind_thread(p, 0) == 0);
    CHECK(p->thread == 0);
    CHECK(process_release(p) == 0);
}

static void test_lineage_and_exit(void)
{
    struct process *parent;
    struct process *child;
    struct thread t;

    process_system_init();
    parent = process_alloc();
    child = process_alloc();
    CHECK(parent != 0 && child != 0);

    CHECK(process_set_parent(child, parent) == 0);
    CHECK(child->desc.parent == &parent->desc);
    CHECK(process_set_parent(child, 0) == -1);
    CHECK(process_set_exit_code(child, 7) == 0);
    CHECK(child->desc.exit_code == 7);
    CHECK(process_set_exit_code(0, 7) == -1);

    CHECK(process_set_state(parent, PROCESS_READY) == 0);
    CHECK(process_bind_thread(parent, &t) == 0);
    CHECK(process_set_state(parent, PROCESS_ZOMBIE) == 0);
    CHECK(process_bind_thread(parent, 0) == 0);
    CHECK(process_release(parent) == 0);

    CHECK(process_set_state(child, PROCESS_READY) == 0);
    CHECK(process_set_parent(child, parent) == -1);
    CHECK(process_release(child) == 0);
}

static void test_state_names(void)
{
    CHECK(process_state_name(PROCESS_UNUSED)[0] == 'u');
    CHECK(process_state_name(PROCESS_NEW)[0] == 'n');
    CHECK(process_state_name(PROCESS_READY)[0] == 'r');
    CHECK(process_state_name(PROCESS_RUNNING)[0] == 'r');
    CHECK(process_state_name(PROCESS_BLOCKED)[0] == 'b');
    CHECK(process_state_name(PROCESS_ZOMBIE)[0] == 'z');
    CHECK(process_state_name(PROCESS_STOPPED)[0] == 's');
    CHECK(process_state_name((enum process_state)99)[0] == 'u');
}

static void test_signal_state(void)
{
    struct process *parent;
    struct process *child;
    struct process *other;

    process_system_init();
    parent = process_alloc();
    child = process_alloc();
    other = process_alloc();
    CHECK(parent != 0 && child != 0 && other != 0);
    CHECK(process_set_parent(child, parent) == 0);
    CHECK(parent->sig.pending == 0);
    CHECK(parent->sig.last == 0);

    CHECK(process_signal_can_send(parent, parent) == 1);
    CHECK(process_signal_can_send(parent, child) == 1);
    CHECK(process_signal_can_send(child, parent) == 0);
    CHECK(process_signal_can_send(parent, other) == 0);
    CHECK(process_signal_can_send(0, child) == 0);

    CHECK(process_signal_send(child, FORTUNA_SIGTERM) == 0);
    CHECK(process_signal_pending(child) == (1u << 14));
    CHECK(process_signal_last(child) == FORTUNA_SIGTERM);
    CHECK(process_signal_next(child) == FORTUNA_SIGTERM);
    CHECK(process_signal_pending(child) == 0);
    CHECK(process_signal_next(child) == 0);

    CHECK(process_signal_send(child, FORTUNA_SIGTERM) == 0);
    CHECK(process_signal_pending(child) == (1u << 14));
    CHECK(process_sigaction(child, FORTUNA_SIGTERM, FORTUNA_SIG_IGN) == 0);
    CHECK(process_signal_pending(child) == 0);
    CHECK(process_signal_send(child, FORTUNA_SIGTERM) == 0);
    CHECK(process_signal_pending(child) == 0);
    CHECK(process_sigaction(child, FORTUNA_SIGTERM, FORTUNA_SIG_DFL) == 0);
    CHECK(process_signal_send(child, FORTUNA_SIGTERM) == 0);
    CHECK(process_signal_pending(child) == (1u << 14));
    CHECK(process_signal_clear(child, FORTUNA_SIGTERM) == 0);

    CHECK(process_signal_send(child, FORTUNA_SIGINT) == 0);
    CHECK(process_signal_send(child, FORTUNA_SIGKILL) == 0);
    CHECK(process_signal_next(child) == FORTUNA_SIGINT);
    CHECK(process_signal_next(child) == FORTUNA_SIGKILL);
    CHECK(process_signal_pending(child) == 0);

    CHECK(process_signal_send(child, FORTUNA_SIGTERM) == 0);
    CHECK(process_signal_send(child, FORTUNA_SIGINT) == 0);
    CHECK(process_signal_take(child,
                              (PROC_SIG_BIT(FORTUNA_SIGINT)) |
                              (PROC_SIG_BIT(FORTUNA_SIGCHLD))) ==
          FORTUNA_SIGINT);
    CHECK(process_signal_pending(child) == (PROC_SIG_BIT(FORTUNA_SIGTERM)));
    CHECK(process_signal_take(child, PROC_SIG_BIT(FORTUNA_SIGINT)) == 0);
    CHECK(process_signal_take(child, 0) == 0);
    CHECK(process_signal_take(0, PROC_SIG_BIT(FORTUNA_SIGTERM)) == 0);
    CHECK(process_signal_take(child, PROC_SIG_BIT(FORTUNA_SIGTERM)) ==
          FORTUNA_SIGTERM);
    CHECK(process_signal_pending(child) == 0);

    CHECK(process_signal_send(child, 0) == -1);
    CHECK(process_signal_send(child, 32) == -1);
    CHECK(process_signal_send(0, FORTUNA_SIGTERM) == -1);
    CHECK(process_signal_send(child, FORTUNA_SIGTERM) == 0);
    CHECK(process_signal_clear(child, FORTUNA_SIGTERM) == 0);
    CHECK(process_signal_pending(child) == 0);
    CHECK(process_signal_clear(child, 32) == -1);

    CHECK(process_set_state(child, PROCESS_READY) == 0);
    CHECK(process_set_state(child, PROCESS_ZOMBIE) == 0);
    CHECK(process_signal_can_send(parent, child) == 0);
    CHECK(process_signal_send(child, FORTUNA_SIGTERM) == -1);
    CHECK(process_signal_take(child, PROC_SIG_BIT(FORTUNA_SIGTERM)) == 0);
}

static void test_signal_handler_state(void)
{
    struct process *parent;
    struct process *child;

    process_system_init();
    parent = process_alloc();
    child = process_alloc();
    CHECK(parent != 0 && child != 0);
    CHECK(process_sigaction(parent, FORTUNA_SIGINT, 0x81000100u) == 0);
    CHECK(process_signal_handler(parent, FORTUNA_SIGINT) == 0x81000100u);
    CHECK(process_sigaction(parent, FORTUNA_SIGKILL, 0x81000100u) == -1);
    CHECK(process_sigaction(parent, 19u, 0x81000100u) == -1);
    CHECK(process_sigaction(parent, 0, 0x81000100u) == -1);
    CHECK(process_sigaction(parent, 32u, 0x81000100u) == -1);
    CHECK(process_sigaction(parent, FORTUNA_SIGINT, 0x80000000u) == -1);
    CHECK(process_sigaction(parent, FORTUNA_SIGINT, VM_USER_CODE_BASE +
                            VM_USER_CODE_SIZE) == -1);
    CHECK(process_sigaction(parent, FORTUNA_SIGINT, 0x81000101u) == -1);
    CHECK(process_sigaction(parent, 31u, 0x81000300u) == 0);
    CHECK(process_signal_handler(parent, 31u) == 0x81000300u);
    CHECK(process_sigaction(parent, 32u, 0x81000300u) == -1);
    CHECK(process_signal_handler(0, FORTUNA_SIGINT) == FORTUNA_SIG_DFL);
    CHECK(process_signal_handler(parent, 32u) == FORTUNA_SIG_DFL);

    CHECK(process_sigaction(parent, FORTUNA_SIGTERM, 0x81000200u) == 0);
    CHECK(process_sigaction_flags(parent, FORTUNA_SIGTERM, 0x81000200u,
                                  FORTUNA_SA_RESTART) == 0);
    CHECK(process_signal_flags(parent, FORTUNA_SIGTERM) ==
          FORTUNA_SA_RESTART);
    CHECK(process_sigaction_flags(parent, FORTUNA_SIGINT, 0x81000100u,
                                  0x4u) == -1);
    CHECK(process_sigaction_flags(parent, FORTUNA_SIGINT, FORTUNA_SIG_DFL,
                                  FORTUNA_SA_RESTART) == 0);
    CHECK(process_signal_flags(parent, FORTUNA_SIGINT) == 0);
    CHECK(process_signal_flags(0, FORTUNA_SIGINT) == 0);
    CHECK(process_signal_inherit(child, parent) == 0);
    CHECK(process_signal_handler(child, FORTUNA_SIGINT) == FORTUNA_SIG_DFL);
    CHECK(process_signal_handler(child, FORTUNA_SIGTERM) == 0x81000200u);
    CHECK(process_signal_flags(child, FORTUNA_SIGTERM) == FORTUNA_SA_RESTART);
    CHECK(process_signal_in_handler(child) == 0);
    CHECK(process_signal_inherit(0, parent) == -1);

    CHECK(process_sigaction(child, FORTUNA_SIGCHLD, FORTUNA_SIG_DFL) == 0);
    CHECK(process_signal_send(child, FORTUNA_SIGCHLD) == 0);
    CHECK(process_signal_interrupt_pending(child) == 0);
    CHECK(process_sigaction(child, FORTUNA_SIGCHLD, 0x81000400u) == 0);
    CHECK(process_signal_interrupt_pending(child) == FORTUNA_SIGCHLD);
    CHECK(process_signal_mask_set(child, FORTUNA_SIG_BLOCK,
                                  PROC_SIG_BIT(FORTUNA_SIGCHLD)) == 0);
    CHECK(process_signal_interrupt_pending(child) == 0);
    CHECK(process_signal_mask_set(child, FORTUNA_SIG_SETMASK, 0) == 0);
    CHECK(process_signal_interrupt_pending(child) == FORTUNA_SIGCHLD);
    CHECK(process_signal_send(child, FORTUNA_SIGINT) == 0);
    CHECK(process_signal_interrupt_pending(child) == FORTUNA_SIGINT);
    CHECK(process_signal_clear(child, FORTUNA_SIGINT) == 0);
    CHECK(process_signal_clear(child, FORTUNA_SIGCHLD) == 0);

    CHECK(process_sigaction(child, FORTUNA_SIGCONT, FORTUNA_SIG_DFL) == 0);
    CHECK(process_signal_send(child, FORTUNA_SIGCONT) == 0);
    CHECK(process_signal_interrupt_pending(child) == 0);
    CHECK(process_signal_clear(child, FORTUNA_SIGCONT) == 0);
    CHECK(process_sigaction(child, FORTUNA_SIGCONT, 0x81000400u) == 0);
    CHECK(process_signal_send(child, FORTUNA_SIGCONT) == 0);
    CHECK(process_signal_interrupt_pending(child) == FORTUNA_SIGCONT);
    CHECK(process_signal_clear(child, FORTUNA_SIGCONT) == 0);
    CHECK(process_sigaction(child, FORTUNA_SIGSTOP, 0x81000400u) == -1);

    CHECK(process_signal_enter(child, FORTUNA_SIGINT) == 0);
    CHECK(process_signal_interrupt_pending(child) == 0);
    CHECK(process_signal_send(child, FORTUNA_SIGKILL) == 0);
    CHECK(process_signal_interrupt_pending(child) == FORTUNA_SIGKILL);
    CHECK(process_signal_clear(child, FORTUNA_SIGKILL) == 0);
    CHECK(process_signal_interrupt_pending(child) == 0);
    CHECK(process_signal_in_handler(child) == 1);
    CHECK(process_signal_enter(child, FORTUNA_SIGTERM) == -1);
    CHECK(process_signal_leave(child) == 0);
    CHECK(process_signal_in_handler(child) == 0);
    CHECK(process_signal_leave(child) == -1);
    CHECK(process_signal_clear(child, FORTUNA_SIGCHLD) == 0);
    CHECK(process_signal_clear(child, FORTUNA_SIGINT) == 0);

    process_syscall_restart_record(child, 0x81000100u, 7u);
    CHECK(process_syscall_restart_take(child, 0, 0) == 1);
    CHECK(process_syscall_restart_take(child, 0, 0) == 0);

    u32 restart_pc = 0;
    u32 restart_a0 = 0;
    process_syscall_restart_record(child, 0x81000120u, 9u);
    CHECK(process_syscall_restart_take(child, &restart_pc, &restart_a0) == 1);
    CHECK(restart_pc == 0x81000120u);
    CHECK(restart_a0 == 9u);
    process_syscall_restart_clear(child);
    CHECK(process_syscall_restart_take(child, &restart_pc, &restart_a0) == 0);

    CHECK(process_sigaction(parent, FORTUNA_SIGINT, FORTUNA_SIG_DFL) == 0);
    CHECK(process_signal_handler(parent, FORTUNA_SIGINT) == FORTUNA_SIG_DFL);
    CHECK(process_signal_reset(child) == 0);
    CHECK(process_signal_handler(child, FORTUNA_SIGTERM) == FORTUNA_SIG_DFL);
    CHECK(process_signal_reset(0) == -1);

    u32 alt_base = 1u;
    u32 alt_size = 1u;
    CHECK(process_signal_altstack_get(child, &alt_base, &alt_size) == 0);
    CHECK(alt_base == 0 && alt_size == 0);
    CHECK(process_signal_altstack_set(child, 0x81006400u, 0x400u) == 0);
    CHECK(process_signal_altstack_get(child, &alt_base, &alt_size) == 0);
    CHECK(alt_base == 0x81006400u && alt_size == 0x400u);
    CHECK(process_signal_altstack_set(child, 0x81006408u, 0x400u) == -1);
    CHECK(process_signal_altstack_set(child, 0x81006400u, 0x80u) == -1);
    CHECK(process_signal_altstack_set(child, 0x81006d00u, 0x400u) == -1);
    CHECK(process_signal_altstack_set(child, 0x81007000u, 0x400u) == -1);
    CHECK(process_signal_enter_alt(child, FORTUNA_SIGINT, 1) == 0);
    CHECK(process_signal_altstack_active(child) == 1);
    CHECK(process_signal_altstack_set(child, 0, 0) == -1);
    CHECK(process_signal_leave(child) == 0);
    CHECK(process_signal_altstack_active(child) == 0);
    CHECK(process_signal_altstack_set(child, 0, 0) == 0);
    CHECK(process_signal_altstack_get(child, &alt_base, &alt_size) == 0);
    CHECK(alt_base == 0 && alt_size == 0);

    CHECK(process_signal_altstack_set(parent, 0x81006400u, 0x400u) == 0);
    CHECK(process_signal_inherit(child, parent) == 0);
    CHECK(process_signal_altstack_get(child, &alt_base, &alt_size) == 0);
    CHECK(alt_base == 0x81006400u && alt_size == 0x400u);
    CHECK(process_signal_altstack_active(child) == 0);

    CHECK(process_signal_send(child, FORTUNA_SIGTERM) == 0);
    CHECK(process_signal_send(child, FORTUNA_SIGINT) == 0);
    CHECK(process_signal_peek(child) == FORTUNA_SIGINT);
    CHECK(process_signal_pending(child) == ((1u << 1) | (1u << 14)));
    CHECK(process_signal_next(child) == FORTUNA_SIGINT);
    CHECK(process_signal_peek(child) == FORTUNA_SIGTERM);
    CHECK(process_signal_next(child) == FORTUNA_SIGTERM);
    CHECK(process_signal_peek(child) == 0);
    CHECK(process_signal_peek(0) == 0);
}

static void test_signal_mask_state(void)
{
    struct process *parent;
    struct process *child;

    process_system_init();
    parent = process_alloc();
    child = process_alloc();
    CHECK(parent != 0 && child != 0);
    CHECK(process_signal_mask(parent) == 0);
    CHECK(process_signal_mask(0) == 0);
    CHECK(process_sigaction(parent, FORTUNA_SIGINT, FORTUNA_SIG_IGN) == 0);
    CHECK(process_signal_handler(parent, FORTUNA_SIGINT) == FORTUNA_SIG_IGN);
    CHECK(process_sigaction(parent, FORTUNA_SIGKILL, FORTUNA_SIG_IGN) == -1);
    CHECK(process_sigaction(parent, 19u, FORTUNA_SIG_IGN) == -1);
    CHECK(process_sigaction(parent, FORTUNA_SIGSEGV, FORTUNA_SIG_IGN) == -1);
    CHECK(process_sigaction(parent, FORTUNA_SIGSEGV, FORTUNA_SIG_DFL) == 0);

    CHECK(process_signal_mask_set(parent, FORTUNA_SIG_BLOCK,
                                 (PROC_SIG_BIT(FORTUNA_SIGINT)) |
                                 (PROC_SIG_BIT(FORTUNA_SIGKILL))) == 0);
    CHECK(process_signal_mask(parent) == (PROC_SIG_BIT(FORTUNA_SIGINT)));
    CHECK(process_signal_mask_set(child, FORTUNA_SIG_BLOCK,
                                 (PROC_SIG_BIT(FORTUNA_SIGINT))) == 0);
    CHECK(process_signal_send(child, FORTUNA_SIGINT) == 0);
    CHECK(process_signal_send(child, FORTUNA_SIGTERM) == 0);
    CHECK(process_signal_peek(child) == FORTUNA_SIGINT);
    CHECK(process_signal_peek_unblocked(child) == FORTUNA_SIGTERM);
    CHECK(process_signal_clear(child, FORTUNA_SIGINT) == 0);
    CHECK(process_signal_clear(child, FORTUNA_SIGTERM) == 0);

    CHECK(process_signal_send(child, FORTUNA_SIGTERM) == 0);
    CHECK(process_signal_send(child, FORTUNA_SIGKILL) == 0);
    CHECK(process_signal_peek_unblocked(child) == FORTUNA_SIGKILL);
    CHECK(process_signal_clear(child, FORTUNA_SIGTERM) == 0);
    CHECK(process_signal_clear(child, FORTUNA_SIGKILL) == 0);

    CHECK(process_signal_mask_set(parent, FORTUNA_SIG_SETMASK,
                                 (PROC_SIG_BIT(FORTUNA_SIGSTOP))) == 0);
    CHECK(process_signal_mask(parent) == 0);
    CHECK(process_signal_mask_set(parent, FORTUNA_SIG_BLOCK,
                                 (PROC_SIG_BIT(FORTUNA_SIGINT))) == 0);
    CHECK(process_signal_inherit(child, parent) == 0);
    CHECK(process_signal_mask(child) == (PROC_SIG_BIT(FORTUNA_SIGINT)));
    CHECK(process_signal_handler(child, FORTUNA_SIGINT) == FORTUNA_SIG_IGN);
    CHECK(process_signal_reset(child) == 0);
    CHECK(process_signal_handler(child, FORTUNA_SIGINT) == FORTUNA_SIG_DFL);
    CHECK(process_signal_mask(child) == (PROC_SIG_BIT(FORTUNA_SIGINT)));
    CHECK(process_signal_mask_set(child, FORTUNA_SIG_UNBLOCK,
                                 (PROC_SIG_BIT(FORTUNA_SIGINT))) == 0);
    CHECK(process_signal_mask(child) == 0);
    CHECK(process_signal_mask_set(child, 3u, 0) == -1);
    CHECK(process_signal_mask_set(0, FORTUNA_SIG_BLOCK, 0) == -1);
}

static void test_reparent(void)
{
    struct process *init;
    struct process *parent;
    struct process *child;
    struct process *grand;

    process_system_init();
    init = process_alloc();
    parent = process_alloc();
    child = process_alloc();
    grand = process_alloc();
    CHECK(init != 0 && parent != 0 && child != 0 && grand != 0);
    CHECK(init->desc.pid == FORTUNA_INIT_PID);
    CHECK(process_set_parent(child, parent) == 0);
    CHECK(process_set_parent(grand, child) == 0);
    CHECK(process_parent_pid(child) == parent->desc.pid);
    CHECK(process_parent_pid(grand) == child->desc.pid);
    CHECK(process_parent_pid(parent) == FORTUNA_PID_NONE);
    CHECK(process_parent_pid(0) == FORTUNA_PID_NONE);

    CHECK(process_reparent_children(parent, init) == 1);
    CHECK(child->desc.parent == &init->desc);
    CHECK(process_parent_pid(child) == init->desc.pid);
    CHECK(grand->desc.parent == &child->desc);
    CHECK(process_reparent_children(parent, init) == 0);

    CHECK(process_reparent_orphans(child) == 1);
    CHECK(grand->desc.parent == &init->desc);
    CHECK(process_parent_pid(grand) == init->desc.pid);

    CHECK(process_reparent_children(parent, parent) == -1);
    CHECK(process_reparent_children(0, init) == -1);
    CHECK(process_reparent_children(parent, 0) == 0);

    CHECK(process_reparent_orphans(init) == 2);
    CHECK(child->desc.parent == 0);
    CHECK(grand->desc.parent == 0);
    CHECK(process_parent_pid(child) == FORTUNA_PID_NONE);
    CHECK(process_parent_pid(grand) == FORTUNA_PID_NONE);
}

static void test_process_groups(void)
{
    struct process *init;
    struct process *parent;
    struct process *a;
    struct process *b;
    struct process *c;

    process_system_init();
    init = process_alloc();
    parent = process_alloc();
    a = process_alloc();
    b = process_alloc();
    c = process_alloc();
    CHECK(init != 0 && parent != 0 && a != 0 && b != 0 && c != 0);

    /* fork 后的子进程继承父组和会话，而不是 process_alloc 的自开组。 */
    CHECK(init->desc.pgid == FORTUNA_INIT_PID && init->desc.sid == FORTUNA_INIT_PID);
    parent->desc.pgid = init->desc.pgid;
    parent->desc.sid = init->desc.sid;
    a->desc.pgid = init->desc.pgid;
    a->desc.sid = init->desc.sid;
    b->desc.pgid = init->desc.pgid;
    b->desc.sid = init->desc.sid;
    c->desc.pgid = init->desc.pgid;
    c->desc.sid = init->desc.sid;
    CHECK(process_set_parent(a, parent) == 0);
    CHECK(process_set_parent(b, parent) == 0);
    CHECK(process_set_parent(c, parent) == 0);
    CHECK(process_set_state(parent, PROCESS_READY) == 0);
    CHECK(process_set_state(a, PROCESS_READY) == 0);
    CHECK(process_set_state(b, PROCESS_READY) == 0);
    CHECK(process_set_state(c, PROCESS_READY) == 0);

    CHECK(process_getpgid(a) == FORTUNA_INIT_PID);
    CHECK(process_getsid(a) == FORTUNA_INIT_PID);
    CHECK(process_group_exists(init->desc.pgid) == 1);
    CHECK(process_session_exists(init->desc.sid) == 1);

    CHECK(process_setpgid(a, a->desc.pid) == 0);
    CHECK(process_getpgid(a) == a->desc.pid);
    CHECK(process_setpgid(b, a->desc.pid) == 0);
    CHECK(process_getpgid(b) == a->desc.pid);
    CHECK(process_group_exists(a->desc.pid) == 1);
    CHECK(process_setpgid(b, 999u) == -1);
    CHECK(process_setpgid(init, init->desc.pid) == -1);

    CHECK(process_setsid(c) == 0);
    CHECK(process_getsid(c) == c->desc.pid);
    CHECK(process_getpgid(c) == c->desc.pid);
    CHECK(process_group_in_session(init->desc.pgid, init->desc.sid) == 1);
    CHECK(process_group_in_session(a->desc.pid, init->desc.sid) == 1);
    CHECK(process_group_in_session(c->desc.pid, c->desc.sid) == 1);
    CHECK(process_group_in_session(a->desc.pid, c->desc.sid) == 0);
    CHECK(process_group_in_session(c->desc.pid, init->desc.sid) == 0);
    CHECK(process_group_in_session(999u, init->desc.sid) == 0);
    CHECK(process_setpgid(c, init->desc.pgid) == -1);
    CHECK(process_setpgid(b, c->desc.pid) == -1);

    CHECK(process_signal_can_send_group(parent, a) == 1);
    CHECK(process_signal_can_send_group(a, b) == 1);
    CHECK(process_signal_can_send_group(c, a) == 0);
    CHECK(process_signal_can_send_group(parent, c) == 0);
    CHECK(process_signal_can_send_group(parent, 0) == 0);
    CHECK(process_signal_can_send(parent, a) == 1);
    CHECK(process_signal_can_send(a, parent) == 0);
    CHECK(process_getpgid(0) == 0);
    CHECK(process_getsid(0) == 0);
    CHECK(process_setpgid(0, 1) == -1);
    CHECK(process_setsid(0) == -1);

    /* 组长退出后组仍由成员 B 存在，父进程可加入该组。 */
    CHECK(process_set_state(a, PROCESS_ZOMBIE) == 0);
    CHECK(process_group_exists(a->desc.pid) == 1);
    CHECK(process_setpgid(parent, a->desc.pid) == 0);
    CHECK(process_getpgid(parent) == a->desc.pid);
}

int main(void)
{
    test_alloc_and_lookup();
    test_state_machine();
    test_release_and_reuse();
    test_full_table();
    test_thread_binding();
    test_lineage_and_exit();
    test_signal_state();
    test_signal_handler_state();
    test_signal_mask_state();
    test_reparent();
    test_process_groups();
    test_state_names();

    if (failures != 0) {
        fprintf(stderr, "fortuna process tests: %d failure(s)\n", failures);
        return 1;
    }

    printf("fortuna process tests: OK\n");
    return 0;
}
