#include "signal.h"
#include "table.h"

#include <stdio.h>

static int failures;

#define CHECK(cond) do { \
    if (!(cond)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        failures++; \
    } \
} while (0)

static void test_signal_bits(void)
{
    struct proc_sig s;

    proc_sig_init(&s);
    CHECK(proc_sig_pending(&s) == 0u);
    CHECK(proc_sig_send(&s, PROC_SIGTERM) == 0);
    CHECK(proc_sig_pending(&s) == (1u << (PROC_SIGTERM - 1u)));
    CHECK(proc_sig_send(&s, PROC_SIGKILL) == 0);
    CHECK(proc_sig_next(&s) == PROC_SIGKILL);
    CHECK(proc_sig_next(&s) == PROC_SIGTERM);
    CHECK(proc_sig_next(&s) == 0u);
    CHECK(proc_sig_last(&s) == PROC_SIGTERM);
    CHECK(proc_sig_send(&s, 0) == -1);
    CHECK(proc_sig_send(&s, PROC_SIG_MAX + 1u) == -1);
    CHECK(proc_sig_send(0, PROC_SIGTERM) == -1);
}

static void test_signal_take_and_peek(void)
{
    struct proc_sig s;

    proc_sig_init(&s);
    CHECK(proc_sig_send(&s, PROC_SIGTERM) == 0);
    CHECK(proc_sig_peek(&s) == PROC_SIGTERM);
    CHECK(proc_sig_peek_unblocked(&s) == PROC_SIGTERM);
    CHECK(proc_sig_take(&s, PROC_SIG_BIT(PROC_SIGTERM)) == PROC_SIGTERM);
    CHECK(proc_sig_pending(&s) == 0u);
    CHECK(proc_sig_send(&s, PROC_SIGTERM) == 0);
    CHECK(proc_sig_send(&s, PROC_SIGINT) == 0);
    CHECK(proc_sig_take(&s, PROC_SIG_BIT(PROC_SIGTERM)) == PROC_SIGTERM);
    CHECK(proc_sig_peek(&s) == PROC_SIGINT);
    CHECK(proc_sig_clear(&s, PROC_SIGINT) == 0);
    CHECK(proc_sig_clear(&s, 0) == -1);
    CHECK(proc_sig_pending(&s) == 0u);
}

static void test_signal_mask(void)
{
    struct proc_sig s;

    proc_sig_init(&s);
    CHECK(proc_sig_mask_set(&s, PROC_SIG_SETMASK, PROC_SIG_SET_MASK) == 0);
    CHECK(proc_sig_mask(&s) ==
          (PROC_SIG_SET_MASK & ~PROC_SIG_BIT(PROC_SIGKILL) &
           ~PROC_SIG_BIT(PROC_SIGSTOP)));
    CHECK(proc_sig_send(&s, PROC_SIGTERM) == 0);
    CHECK(proc_sig_peek_unblocked(&s) == 0u);
    CHECK(proc_sig_send(&s, PROC_SIGKILL) == 0);
    /* SIGKILL 不受屏蔽影响。 */
    CHECK(proc_sig_peek_unblocked(&s) == PROC_SIGKILL);
    CHECK(proc_sig_interrupt_pending(&s) == PROC_SIGKILL);
    CHECK(proc_sig_mask_set(&s, 3u, 0u) == -1);
    /* 屏蔽字处理器：KILL/STOP 位强制清零。 */
    CHECK(proc_sig_mask_set(&s, PROC_SIG_SETMASK,
                            PROC_SIG_BIT(PROC_SIGKILL) |
                            PROC_SIG_BIT(PROC_SIGSTOP)) == 0);
    CHECK(proc_sig_mask(&s) == 0u);
    CHECK(proc_sig_mask_set(&s, PROC_SIG_BLOCK, PROC_SIG_BIT(PROC_SIGINT)) == 0);
    CHECK(proc_sig_mask(&s) == PROC_SIG_BIT(PROC_SIGINT));
    CHECK(proc_sig_mask_set(&s, PROC_SIG_UNBLOCK, PROC_SIG_BIT(PROC_SIGINT)) == 0);
    CHECK(proc_sig_mask(&s) == 0u);
}

static void test_signal_handler(void)
{
    struct proc_sig s;

    proc_sig_init(&s);
    CHECK(proc_sig_handler(&s, PROC_SIGTERM) == PROC_SIG_DFL);
    CHECK(proc_sig_set_handler(&s, PROC_SIGKILL, PROC_SIG_IGN, 0u) == -1);
    CHECK(proc_sig_set_handler(&s, PROC_SIGSTOP, PROC_SIG_IGN, 0u) == -1);
    CHECK(proc_sig_set_handler(&s, 0, PROC_SIG_IGN, 0u) == -1);
    CHECK(proc_sig_set_handler(&s, PROC_SIGTERM, PROC_SIG_IGN, 0u) == 0);
    CHECK(proc_sig_send(&s, PROC_SIGTERM) == 0);
    /* SIG_IGN：生成期丢 pending。 */
    CHECK(proc_sig_pending(&s) == 0u);
    CHECK(proc_sig_last(&s) == PROC_SIGTERM);
    CHECK(proc_sig_set_handler(&s, PROC_SIGTERM, 0x81000200u, 1u) == 0);
    CHECK(proc_sig_handler(&s, PROC_SIGTERM) == 0x81000200u);
    CHECK(proc_sig_flags(&s, PROC_SIGTERM) == 1u);
    CHECK(proc_sig_send(&s, PROC_SIGTERM) == 0);
    CHECK(proc_sig_pending(&s) == PROC_SIG_BIT(PROC_SIGTERM));
}

static void test_signal_interrupt(void)
{
    struct proc_sig s;

    proc_sig_init(&s);
    /* SIGCHLD 默认动作不打断阻塞。 */
    CHECK(proc_sig_send(&s, PROC_SIGCHLD) == 0);
    CHECK(proc_sig_interrupt_pending(&s) == 0u);
    CHECK(proc_sig_clear(&s, PROC_SIGCHLD) == 0);
    CHECK(proc_sig_send(&s, PROC_SIGTERM) == 0);
    CHECK(proc_sig_interrupt_pending(&s) == PROC_SIGTERM);
    s.in_handler = 1u;
    CHECK(proc_sig_interrupt_pending(&s) == 0u);
    CHECK(proc_sig_send(&s, PROC_SIGKILL) == 0);
    CHECK(proc_sig_interrupt_pending(&s) == PROC_SIGKILL);
    CHECK(proc_sig_fatal_default(PROC_SIGKILL) != 0);
    CHECK(proc_sig_fatal_default(PROC_SIGTERM) != 0);
    CHECK(proc_sig_fatal_default(PROC_SIGINT) == 0);
}

static void test_signal_inherit(void)
{
    struct proc_sig parent;
    struct proc_sig child;

    proc_sig_init(&parent);
    CHECK(proc_sig_set_handler(&parent, PROC_SIGTERM, 0x81000200u, 1u) == 0);
    CHECK(proc_sig_mask_set(&parent, PROC_SIG_SETMASK,
                            PROC_SIG_BIT(PROC_SIGINT)) == 0);
    parent.in_handler = 1u;
    parent.active_sig = PROC_SIGTERM;
    proc_sig_init(&child);
    CHECK(proc_sig_inherit(&child, &parent) == 0);
    CHECK(proc_sig_handler(&child, PROC_SIGTERM) == 0x81000200u);
    CHECK(proc_sig_flags(&child, PROC_SIGTERM) == 1u);
    CHECK(proc_sig_mask(&child) == PROC_SIG_BIT(PROC_SIGINT));
    CHECK(child.in_handler == 0u);
    CHECK(child.active_sig == 0u);
    CHECK(proc_sig_inherit(0, &parent) == -1);
}

static void test_table_alloc(void)
{
    static struct proc_desc slots[4];
    struct proc_table t;
    struct proc_desc *a;
    struct proc_desc *b;

    proc_table_init(&t, slots, 4u, (proc_u32)sizeof(struct proc_desc));
    CHECK(proc_table_count(&t) == 0u);
    CHECK(proc_table_capacity(&t) == 4u);
    a = proc_table_alloc(&t);
    b = proc_table_alloc(&t);
    CHECK(a != 0 && b != 0 && a != b);
    CHECK(a->pid == 1u && b->pid == 2u);
    CHECK(a->pgid == 1u && a->sid == 1u);
    CHECK(a->state == PROC_STATE_NEW);
    CHECK(a->slot == 0u && b->slot == 1u);
    CHECK(proc_table_count(&t) == 2u);
    CHECK(proc_table_find(&t, 1u) == a);
    CHECK(proc_table_find(&t, 99u) == 0);
    CHECK(proc_table_at(&t, 1u) == b);
    CHECK(proc_table_at(&t, 4u) == 0);
    CHECK(proc_table_release(&t, a) == 0);
    CHECK(proc_table_count(&t) == 1u);
    CHECK(proc_table_find(&t, 1u) == 0);
    CHECK(proc_table_release(&t, a) == -1);
    /* 释放的槽优先复用，PID 单调递增。 */
    a = proc_table_alloc(&t);
    CHECK(a == &slots[0]);
    CHECK(a->pid == 3u);
    CHECK(proc_table_live(&t, 3u) != 0);
}

static void test_table_embedded(void)
{
    /* 描述符内嵌在更大的宿主结构里时，按下标必须仍然找对。 */
    struct host_slot {
        struct proc_desc desc;
        proc_u32 payload[3];
    };
    static struct host_slot hosts[3];
    struct proc_table t;
    struct proc_desc *a;
    struct proc_desc *c;

    proc_table_init(&t, &hosts[0].desc, 3u, (proc_u32)sizeof(struct host_slot));
    a = proc_table_alloc(&t);
    CHECK(proc_table_alloc(&t) != 0);
    c = proc_table_alloc(&t);
    CHECK(a == &hosts[0].desc);
    CHECK(c == &hosts[2].desc);
    CHECK(c->slot == 2u);
    CHECK(proc_table_at(&t, 2u) == &hosts[2].desc);
}

static void test_table_family(void)
{
    static struct proc_desc slots[6];
    struct proc_table t;
    struct proc_desc *init;
    struct proc_desc *shell;
    struct proc_desc *child;
    struct proc_desc *other;

    proc_table_init(&t, slots, 6u, (proc_u32)sizeof(struct proc_desc));
    init = proc_table_alloc(&t);
    shell = proc_table_alloc(&t);
    child = proc_table_alloc(&t);
    other = proc_table_alloc(&t);
    shell->parent = init;
    shell->ppid = init->pid;
    child->parent = shell;
    child->ppid = shell->pid;
    other->parent = init;
    other->ppid = init->pid;
    CHECK(proc_table_child(&t, shell->pid, 0u) == child);
    CHECK(proc_table_child(&t, shell->pid, child->pid) == child);
    CHECK(proc_table_child(&t, shell->pid, other->pid) == 0);
    CHECK(proc_table_child(&t, init->pid, 0u) == shell);

    /* 进程组/会话只统计活进程。 */
    child->pgid = shell->pgid;
    CHECK(proc_table_group_exists(&t, shell->pgid) != 0);
    CHECK(proc_table_group_in_session(&t, shell->pgid, shell->sid) != 0);
    CHECK(proc_table_group_in_session(&t, shell->pgid, 999u) == 0);
    CHECK(proc_table_session_exists(&t, shell->sid) != 0);
    child->state = PROC_STATE_ZOMBIE;
    other->pgid = shell->pgid;
    CHECK(proc_table_group_in_session(&t, shell->pgid, shell->sid) != 0);
    other->state = PROC_STATE_ZOMBIE;
    /* shell 自己还在组里。 */
    CHECK(proc_table_group_exists(&t, shell->pgid) != 0);
    shell->state = PROC_STATE_ZOMBIE;
    CHECK(proc_table_group_exists(&t, shell->pgid) == 0);
    shell->state = PROC_STATE_READY;

    /* 父进程退出，子进程改挂 init。 */
    child->state = PROC_STATE_READY;
    CHECK(proc_table_reparent(&t, shell, init) == 1);
    CHECK(child->parent == init);
    CHECK(child->ppid == init->pid);
}

static void test_table_wait_scan(void)
{
    static struct proc_desc slots[6];
    struct proc_table t;
    struct proc_desc *parent;
    struct proc_desc *live;
    struct proc_desc *stopped;
    struct proc_desc *resumed;
    struct proc_desc *first = 0;

    proc_table_init(&t, slots, 6u, (proc_u32)sizeof(struct proc_desc));
    parent = proc_table_alloc(&t);
    live = proc_table_alloc(&t);
    stopped = proc_table_alloc(&t);
    resumed = proc_table_alloc(&t);
    live->parent = parent;
    live->ppid = parent->pid;
    stopped->parent = parent;
    stopped->ppid = parent->pid;
    resumed->parent = parent;
    resumed->ppid = parent->pid;

    resumed->continued = 1u;
    stopped->state = PROC_STATE_STOPPED;
    stopped->stop_sig = PROC_SIGSTOP;

    /* 没有可报告事件时回退到第一个活着的子进程，供调用方阻塞。 */
    CHECK(proc_table_wait_scan(&t, parent->pid, 0u, 0u, &first) == live);
    CHECK(first == live);

    /* 恢复事件优先于停止事件，且只在 WCONTINUED 时报告。 */
    CHECK(proc_table_wait_scan(&t, parent->pid, 0u, PROC_WAIT_WUNTRACED,
                               &first) == stopped);
    CHECK(proc_table_wait_scan(&t, parent->pid, 0u, PROC_WAIT_WCONTINUED,
                               &first) == resumed);
    CHECK(proc_table_wait_scan(&t, parent->pid, 0u,
                               PROC_WAIT_WUNTRACED | PROC_WAIT_WCONTINUED,
                               &first) == resumed);

    /* 指定 PID 只看该子进程；非子进程返回 0 且 first 为空。 */
    CHECK(proc_table_wait_scan(&t, parent->pid, stopped->pid, 0u, &first) ==
          stopped);
    CHECK(proc_table_wait_scan(&t, parent->pid, 999u, 0u, &first) == 0);
    CHECK(first == 0);

    /* stop_sig 为 0 的 STOPPED 不能被 WUNTRACED 报告，回退到第一个活子进程。 */
    stopped->stop_sig = 0u;
    CHECK(proc_table_wait_scan(&t, parent->pid, 0u, PROC_WAIT_WUNTRACED,
                               &first) == live);

    /* ZOMBIE 无论选项都立即返回。 */
    live->state = PROC_STATE_ZOMBIE;
    CHECK(proc_table_wait_scan(&t, parent->pid, 0u, PROC_WAIT_WCONTINUED,
                               &first) == live);
    CHECK(first == live);
}

static void test_exit_status(void)
{
    proc_u32 status = PROC_EXIT_STATUS(PROC_SIGKILL);

    CHECK(PROC_EXIT_IS_SIGNAL(status) != 0);
    CHECK(PROC_EXIT_SIGNAL(status) == PROC_SIGKILL);
    CHECK(PROC_EXIT_IS_SIGNAL(7u) == 0);
    CHECK(PROC_EXIT_CODE(7u) == 7u);
    CHECK(PROC_EXIT_STATUS(0u) == PROC_EXIT_SIGNAL_FLAG);
}

static void test_state_machine(void)
{
    CHECK(proc_state_transition_allowed(PROC_STATE_NEW, PROC_STATE_READY) != 0);
    CHECK(proc_state_transition_allowed(PROC_STATE_NEW, PROC_STATE_RUNNING) == 0);
    CHECK(proc_state_transition_allowed(PROC_STATE_READY, PROC_STATE_STOPPED) != 0);
    CHECK(proc_state_transition_allowed(PROC_STATE_RUNNING, PROC_STATE_BLOCKED) != 0);
    CHECK(proc_state_transition_allowed(PROC_STATE_BLOCKED, PROC_STATE_STOPPED) != 0);
    CHECK(proc_state_transition_allowed(PROC_STATE_STOPPED, PROC_STATE_RUNNING) == 0);
    CHECK(proc_state_transition_allowed(PROC_STATE_ZOMBIE, PROC_STATE_READY) == 0);
    CHECK(proc_state_name(PROC_STATE_BLOCKED)[0] == 'b');
    CHECK(proc_state_name(PROC_STATE_ZOMBIE)[0] == 'z');
    CHECK(proc_state_name(200u)[0] == 'u');
}

int main(void)
{
    test_signal_bits();
    test_signal_take_and_peek();
    test_signal_mask();
    test_signal_handler();
    test_signal_interrupt();
    test_signal_inherit();
    test_table_alloc();
    test_table_embedded();
    test_table_family();
    test_table_wait_scan();
    test_exit_status();
    test_state_machine();

    if (failures != 0) {
        printf("common proc tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("common proc tests: OK\n");
    return 0;
}
