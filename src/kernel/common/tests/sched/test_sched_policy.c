#include "sched_policy.h"

#include <stdio.h>

static int failures;

#define CHECK(cond) do { \
    if (!(cond)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        failures++; \
    } \
} while (0)

static void reset(sched_policy_t *policy, sched_entity_t *entities,
                  sched_entity_t **ptrs, sched_u8 count)
{
    sched_u8 i;

    for (i = 0; i < count; i++) {
        entities[i].priority = 0;
        entities[i].rt = 0;
        entities[i].idle = 0;
        ptrs[i] = &entities[i];
    }
    sched_policy_init(policy, ptrs, count);
}

static void test_rt_preempts_fair(void)
{
    sched_policy_t policy;
    sched_entity_t e[4];
    sched_entity_t *p[4];

    reset(&policy, e, p, 4);
    e[0].priority = 1;
    sched_policy_new(&policy, &e[0]);
    sched_policy_make_ready(&policy, &e[0]);
    e[1].priority = 0;
    e[1].rt = 1;
    sched_policy_new(&policy, &e[1]);
    sched_policy_make_ready(&policy, &e[1]);

    CHECK(sched_policy_peek(&policy) == &e[1]);
    CHECK(sched_policy_pick(&policy) == &e[1]);
    sched_policy_make_running(&policy, &e[1]);
    CHECK(sched_policy_audit(&policy) == 0);
}

static void test_rt_highest_priority_first(void)
{
    sched_policy_t policy;
    sched_entity_t e[4];
    sched_entity_t *p[4];

    reset(&policy, e, p, 4);
    e[0].priority = 2;
    e[0].rt = 1;
    sched_policy_new(&policy, &e[0]);
    sched_policy_make_ready(&policy, &e[0]);
    e[1].priority = 5;
    e[1].rt = 1;
    sched_policy_new(&policy, &e[1]);
    sched_policy_make_ready(&policy, &e[1]);

    CHECK(sched_policy_pick(&policy) == &e[1]);
    CHECK(sched_policy_pick(&policy) == &e[0]);
}

static void test_rt_fifo_same_priority(void)
{
    sched_policy_t policy;
    sched_entity_t e[4];
    sched_entity_t *p[4];

    reset(&policy, e, p, 4);
    e[0].priority = 3;
    e[0].rt = 1;
    sched_policy_new(&policy, &e[0]);
    sched_policy_make_ready(&policy, &e[0]);
    e[1].priority = 3;
    e[1].rt = 1;
    sched_policy_new(&policy, &e[1]);
    sched_policy_make_ready(&policy, &e[1]);

    CHECK(sched_policy_pick(&policy) == &e[0]);
    CHECK(sched_policy_pick(&policy) == &e[1]);
}

static void test_fair_round_robin(void)
{
    sched_policy_t policy;
    sched_entity_t e[4];
    sched_entity_t *p[4];
    sched_entity_t *first;
    sched_entity_t *second;

    reset(&policy, e, p, 4);
    e[0].priority = 1;
    e[1].priority = 1;
    sched_policy_new(&policy, &e[0]);
    sched_policy_new(&policy, &e[1]);
    sched_policy_make_ready(&policy, &e[0]);
    sched_policy_make_ready(&policy, &e[1]);

    first = sched_policy_pick(&policy);
    CHECK(first != 0);
    sched_policy_make_running(&policy, first);
    sched_policy_account(&policy, first);
    sched_policy_make_ready(&policy, first);

    second = sched_policy_pick(&policy);
    CHECK(second != 0);
    CHECK(second != first);
    sched_policy_make_running(&policy, second);
}

static void test_idle_fallback(void)
{
    sched_policy_t policy;
    sched_entity_t e[4];
    sched_entity_t *p[4];

    reset(&policy, e, p, 4);
    sched_policy_new(&policy, &e[2]);
    sched_policy_set_idle(&e[2], 1);
    sched_policy_make_ready(&policy, &e[2]);

    CHECK(sched_policy_pick(&policy) == &e[2]);
    CHECK(sched_policy_audit(&policy) == 0);
}

static void test_block_wake(void)
{
    sched_policy_t policy;
    sched_entity_t e[4];
    sched_entity_t *p[4];

    reset(&policy, e, p, 4);
    e[0].priority = 1;
    sched_policy_new(&policy, &e[0]);
    sched_policy_make_ready(&policy, &e[0]);
    CHECK(sched_policy_pick(&policy) == &e[0]);

    sched_policy_remove(&policy, &e[0]);
    CHECK(sched_policy_pick(&policy) == 0);
    sched_policy_make_ready(&policy, &e[0]);
    CHECK(sched_policy_pick(&policy) == &e[0]);
    CHECK(sched_policy_audit(&policy) == 0);
}

int main(void)
{
    test_rt_preempts_fair();
    test_rt_highest_priority_first();
    test_rt_fifo_same_priority();
    test_fair_round_robin();
    test_idle_fallback();
    test_block_wake();
    if (failures != 0) {
        /* freestanding host test: exit code is the only signal */
        return 1;
    }
    return 0;
}
