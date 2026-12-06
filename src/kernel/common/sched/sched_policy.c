#include "sched_policy.h"

static sched_entity_t *policy_entity(const sched_policy_t *policy, sched_u8 id)
{
    if (id >= policy->count)
        return 0;
    return policy->entities[id];
}

static int entity_index(const sched_policy_t *policy,
                        const sched_entity_t *entity)
{
    sched_u8 i;

    if (!entity || !policy)
        return -1;
    for (i = 0; i < policy->count; i++) {
        if (policy->entities[i] == entity)
            return (int)i;
    }
    return -1;
}

static sched_u32 entity_weight(const sched_entity_t *entity)
{
    sched_u32 w;

    if (!entity)
        return 1u;
    /*
     * 每 4 级优先级翻一倍权重：0..3→1、4..7→2、8..11→4、12..15→8、
     * 16..19→16、20..23→32。用户态优先级只有 0..23，按 3 位分组的话
     * 0..7 全落在同一档，setpriority 就观察不到差别。RT 实体不记 fair
     * 账，这个权重对它们没有意义。
     */
    w = 1u << (entity->priority >> 2);
    return w ? w : 1u;
}

static void rt_remove(sched_policy_t *policy, sched_entity_t *entity)
{
    sched_u8 prev;
    sched_u8 next;
    sched_u8 prio;

    if (!entity || !entity->rt_queued)
        return;
    prev = entity->rt_prev;
    next = entity->rt_next;
    prio = entity->rt_prio;
    if (prio >= SCHED_POLICY_PRIO_LEVELS)
        prio = 0;

    if (prev != SCHED_POLICY_NONE) {
        sched_entity_t *p = policy_entity(policy, prev);
        if (p)
            p->rt_next = next;
    } else {
        policy->rt_head[prio] = next;
    }
    if (next != SCHED_POLICY_NONE) {
        sched_entity_t *n = policy_entity(policy, next);
        if (n)
            n->rt_prev = prev;
    } else {
        policy->rt_tail[prio] = prev;
    }
    if (policy->rt_head[prio] == SCHED_POLICY_NONE)
        policy->rt_mask &= ~(1u << prio);

    entity->rt_prev = SCHED_POLICY_NONE;
    entity->rt_next = SCHED_POLICY_NONE;
    entity->rt_queued = 0;
}

static void rt_insert(sched_policy_t *policy, sched_entity_t *entity)
{
    sched_u8 prio;
    sched_u8 idx;

    if (!entity || entity->rt_queued || !entity->rt ||
        entity->idle || entity->state != SCHED_POLICY_READY)
        return;
    prio = entity->priority;
    if (prio >= SCHED_POLICY_PRIO_LEVELS)
        prio = SCHED_POLICY_PRIO_LEVELS - 1u;
    idx = (sched_u8)entity_index(policy, entity);
    if (idx == SCHED_POLICY_NONE)
        return;

    entity->rt_prio = prio;
    entity->rt_prev = policy->rt_tail[prio];
    entity->rt_next = SCHED_POLICY_NONE;
    if (policy->rt_tail[prio] != SCHED_POLICY_NONE) {
        sched_entity_t *tail = policy_entity(policy, policy->rt_tail[prio]);
        if (tail)
            tail->rt_next = idx;
    } else {
        policy->rt_head[prio] = idx;
    }
    policy->rt_tail[prio] = idx;
    policy->rt_mask |= (1u << prio);
    entity->rt_queued = 1;
}

static int fair_before(const sched_policy_t *policy, sched_u8 a, sched_u8 b)
{
    sched_entity_t *ta = policy_entity(policy, a);
    sched_entity_t *tb = policy_entity(policy, b);

    if (!ta || !tb)
        return 0;
    if (ta->vruntime != tb->vruntime)
        return ta->vruntime < tb->vruntime;
    return a < b;
}

static void fair_swap(sched_policy_t *policy, sched_u8 a, sched_u8 b)
{
    sched_u8 ta = policy->fair_heap[a];
    sched_u8 tb = policy->fair_heap[b];
    sched_entity_t *ea = policy_entity(policy, ta);
    sched_entity_t *eb = policy_entity(policy, tb);

    policy->fair_heap[a] = tb;
    policy->fair_pos[tb] = a;
    policy->fair_heap[b] = ta;
    policy->fair_pos[ta] = b;
    if (ea)
        ea->fair_pos = a;
    if (eb)
        eb->fair_pos = b;
}

static void fair_sift_up(sched_policy_t *policy, sched_u8 pos)
{
    while (pos > 0) {
        sched_u8 parent = (sched_u8)((pos - 1u) / 2u);

        if (!fair_before(policy, policy->fair_heap[pos],
                         policy->fair_heap[parent]))
            break;
        fair_swap(policy, pos, parent);
        pos = parent;
    }
}

static void fair_sift_down(sched_policy_t *policy, sched_u8 pos)
{
    for (;;) {
        sched_u8 left = (sched_u8)(pos * 2u + 1u);
        sched_u8 right = (sched_u8)(pos * 2u + 2u);
        sched_u8 best = pos;

        if (left < policy->fair_n &&
            fair_before(policy, policy->fair_heap[left],
                        policy->fair_heap[best]))
            best = left;
        if (right < policy->fair_n &&
            fair_before(policy, policy->fair_heap[right],
                        policy->fair_heap[best]))
            best = right;
        if (best == pos)
            break;
        fair_swap(policy, pos, best);
        pos = best;
    }
}

static void fair_remove_idx(sched_policy_t *policy, sched_u8 idx)
{
    sched_u8 pos;
    sched_u8 last;
    sched_u8 moved;
    sched_entity_t *entity;

    if (idx >= policy->count)
        return;
    entity = policy_entity(policy, idx);
    pos = policy->fair_pos[idx];
    if (pos == SCHED_POLICY_NONE || pos >= policy->fair_n) {
        policy->fair_pos[idx] = SCHED_POLICY_NONE;
        if (entity)
            entity->fair_pos = SCHED_POLICY_NONE;
        return;
    }

    last = (sched_u8)(policy->fair_n - 1u);
    policy->fair_n = last;
    if (pos != last) {
        moved = policy->fair_heap[last];
        policy->fair_heap[pos] = moved;
        policy->fair_pos[moved] = pos;
        if (pos > 0 &&
            fair_before(policy, moved,
                        policy->fair_heap[(sched_u8)((pos - 1u) / 2u)]))
            fair_sift_up(policy, pos);
        else
            fair_sift_down(policy, pos);
    }
    policy->fair_pos[idx] = SCHED_POLICY_NONE;
    if (entity)
        entity->fair_pos = SCHED_POLICY_NONE;
}

static void fair_insert(sched_policy_t *policy, sched_entity_t *entity)
{
    sched_u8 idx;
    sched_u8 pos;

    if (!entity || entity->rt || entity->idle ||
        entity->state != SCHED_POLICY_READY)
        return;
    idx = (sched_u8)entity_index(policy, entity);
    if (idx == SCHED_POLICY_NONE || policy->fair_n >= policy->count)
        return;
    if (policy->fair_pos[idx] != SCHED_POLICY_NONE &&
        policy->fair_pos[idx] < policy->fair_n)
        return;

    pos = policy->fair_n++;
    policy->fair_heap[pos] = idx;
    policy->fair_pos[idx] = pos;
    entity->fair_pos = pos;
    fair_sift_up(policy, pos);
}

static sched_entity_t *fair_pop_min(sched_policy_t *policy)
{
    while (policy->fair_n != 0) {
        sched_u8 idx = policy->fair_heap[0];
        sched_entity_t *entity = policy_entity(policy, idx);

        fair_remove_idx(policy, idx);
        if (entity && entity->state == SCHED_POLICY_READY &&
            !entity->rt && !entity->idle)
            return entity;
    }
    return 0;
}

static void refresh_min(sched_policy_t *policy)
{
    sched_u64 min = 0;
    int found = 0;
    sched_u8 i;

    for (i = 0; i < policy->count; i++) {
        sched_entity_t *entity = policy->entities[i];

        if (!entity || entity->idle)
            continue;
        if (entity->state != SCHED_POLICY_READY &&
            entity->state != SCHED_POLICY_RUNNING)
            continue;
        if (!found || entity->vruntime < min) {
            min = entity->vruntime;
            found = 1;
        }
    }
    if (found && min > policy->min_vruntime)
        policy->min_vruntime = min;
}

void sched_policy_init(sched_policy_t *policy, sched_entity_t **entities,
                       sched_u8 count)
{
    sched_u8 i;

    if (!policy)
        return;
    policy->count = 0;
    policy->rt_mask = 0;
    policy->fair_n = 0;
    policy->min_vruntime = 0;
    for (i = 0; i < SCHED_POLICY_PRIO_LEVELS; i++) {
        policy->rt_head[i] = SCHED_POLICY_NONE;
        policy->rt_tail[i] = SCHED_POLICY_NONE;
    }
    for (i = 0; i < SCHED_POLICY_MAX; i++) {
        policy->entities[i] = 0;
        policy->fair_heap[i] = 0;
        policy->fair_pos[i] = SCHED_POLICY_NONE;
    }
    if (count > SCHED_POLICY_MAX)
        count = SCHED_POLICY_MAX;
    for (i = 0; i < count; i++) {
        sched_entity_t *entity = entities ? entities[i] : 0;

        policy->entities[i] = entity;
        if (!entity)
            continue;
        entity->id = i;
        entity->priority = 0;
        entity->rt = 0;
        entity->idle = 0;
        entity->state = SCHED_POLICY_INACTIVE;
        entity->rt_prev = SCHED_POLICY_NONE;
        entity->rt_next = SCHED_POLICY_NONE;
        entity->rt_prio = 0;
        entity->rt_queued = 0;
        entity->fair_pos = SCHED_POLICY_NONE;
        entity->vruntime = 0;
    }
    policy->count = count;
}

void sched_policy_set_idle(sched_entity_t *entity, int idle)
{
    if (entity)
        entity->idle = idle ? 1u : 0u;
}

void sched_policy_set_rt(sched_entity_t *entity, int rt)
{
    if (entity)
        entity->rt = rt ? 1u : 0u;
}

void sched_policy_new(sched_policy_t *policy, sched_entity_t *entity)
{
    if (!policy || !entity)
        return;
    sched_policy_remove(policy, entity);
    refresh_min(policy);
    entity->vruntime = policy->min_vruntime;
    entity->fair_pos = SCHED_POLICY_NONE;
    entity->rt_prev = SCHED_POLICY_NONE;
    entity->rt_next = SCHED_POLICY_NONE;
    entity->rt_queued = 0;
    entity->state = SCHED_POLICY_INACTIVE;
}

void sched_policy_make_ready(sched_policy_t *policy, sched_entity_t *entity)
{
    if (!policy || !entity)
        return;
    sched_policy_remove(policy, entity);
    entity->state = SCHED_POLICY_READY;
    if (entity->idle)
        return;
    if (entity->rt)
        rt_insert(policy, entity);
    else
        fair_insert(policy, entity);
}

void sched_policy_make_running(sched_policy_t *policy, sched_entity_t *entity)
{
    if (!policy || !entity)
        return;
    sched_policy_remove(policy, entity);
    entity->state = SCHED_POLICY_RUNNING;
}

void sched_policy_remove(sched_policy_t *policy, sched_entity_t *entity)
{
    int idx;

    if (!policy || !entity)
        return;
    rt_remove(policy, entity);
    idx = entity_index(policy, entity);
    if (idx >= 0)
        fair_remove_idx(policy, (sched_u8)idx);
    entity->state = SCHED_POLICY_INACTIVE;
}

sched_entity_t *sched_policy_pick(sched_policy_t *policy)
{
    sched_u8 i;

    if (!policy)
        return 0;
    refresh_min(policy);

    while (policy->rt_mask != 0) {
        sched_u8 prio = 31u;
        sched_u8 id;
        sched_entity_t *entity;

        while (prio > 0 && (policy->rt_mask & (1u << prio)) == 0)
            prio--;
        if ((policy->rt_mask & (1u << prio)) == 0)
            break;
        id = policy->rt_head[prio];
        if (id == SCHED_POLICY_NONE) {
            policy->rt_mask &= ~(1u << prio);
            continue;
        }
        entity = policy_entity(policy, id);
        rt_remove(policy, entity);
        if (entity && entity->state == SCHED_POLICY_READY &&
            entity->rt && !entity->idle)
            return entity;
    }

    {
        sched_entity_t *fair = fair_pop_min(policy);
        if (fair)
            return fair;
    }

    for (i = 0; i < policy->count; i++) {
        sched_entity_t *entity = policy->entities[i];
        if (entity && entity->idle &&
            entity->state == SCHED_POLICY_READY)
            return entity;
    }
    return 0;
}

void sched_policy_account(sched_policy_t *policy, sched_entity_t *entity)
{
    sched_u32 weight;

    (void)policy;
    if (!entity || entity->rt || entity->idle)
        return;
    if (entity->state != SCHED_POLICY_RUNNING)
        return;
    weight = entity_weight(entity);
    entity->vruntime += SCHED_POLICY_WEIGHT_QUANTUM / weight;
}

sched_entity_t *sched_policy_peek(const sched_policy_t *policy)
{
    sched_u8 i;

    if (!policy)
        return 0;
    for (i = SCHED_POLICY_PRIO_LEVELS; i > 0; i--) {
        sched_u8 prio = (sched_u8)(i - 1u);
        sched_u8 id;
        sched_entity_t *entity;

        if ((policy->rt_mask & (1u << prio)) == 0)
            continue;
        id = policy->rt_head[prio];
        if (id == SCHED_POLICY_NONE || id >= policy->count)
            continue;
        entity = policy->entities[id];
        if (entity && entity->state == SCHED_POLICY_READY &&
            entity->rt && !entity->idle)
            return entity;
    }
    if (policy->fair_n != 0) {
        sched_u8 id = policy->fair_heap[0];
        sched_entity_t *entity;

        if (id < policy->count)
            entity = policy->entities[id];
        else
            entity = 0;
        if (entity && entity->state == SCHED_POLICY_READY &&
            !entity->rt && !entity->idle)
            return entity;
    }
    for (i = 0; i < policy->count; i++) {
        sched_entity_t *entity = policy->entities[i];

        if (entity && entity->idle &&
            entity->state == SCHED_POLICY_READY)
            return entity;
    }
    return 0;
}

sched_u32 sched_policy_audit(const sched_policy_t *policy)
{
    sched_u8 i;
    sched_u8 rt_count = 0;
    sched_u8 fair_count = 0;

    if (!policy)
        return 1u;
    if (policy->fair_n > policy->count)
        return 2u;
    for (i = 0; i < policy->count; i++) {
        const sched_entity_t *entity = policy->entities[i];

        if (!entity)
            return 3u;
        if (entity->rt_queued) {
            if (entity->state != SCHED_POLICY_READY || !entity->rt ||
                entity->idle)
                return 4u;
            if (entity->rt_prio >= SCHED_POLICY_PRIO_LEVELS)
                return 5u;
            if ((policy->rt_mask & (1u << entity->rt_prio)) == 0)
                return 6u;
            rt_count++;
        } else if (entity->state == SCHED_POLICY_READY && entity->rt &&
                   !entity->idle) {
            return 7u;
        }
        if (entity->fair_pos != SCHED_POLICY_NONE) {
            if (entity->fair_pos >= policy->fair_n)
                return 8u;
            if (policy->fair_heap[entity->fair_pos] != i)
                return 9u;
            if (entity->state != SCHED_POLICY_READY || entity->rt ||
                entity->idle)
                return 10u;
            fair_count++;
        }
    }
    if (fair_count != policy->fair_n)
        return 11u;
    (void)rt_count;
    return 0;
}
