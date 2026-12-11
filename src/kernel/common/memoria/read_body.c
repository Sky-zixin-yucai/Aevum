#include "read_body.h"

#include "score_mood.h"
#include "ring.h"

/*
 * 身体的全部逻辑就是一张收支表：扣、回、封顶、锁。
 *
 * 顺序有意如此——碰撞先落地，做功后结算，休息最后回血。碰撞必须最先生效，
 * 否则"撞了一下正好见底"的一步会先被休息补回来，看起来像没撞。
 */

static struct mem_body body;

void mem_body_init(void)
{
    body.energy = MEM_FX_ONE;
    body.damage = 0;
    body.cap = MEM_FX_ONE;
    body.effort = 0;
    body.steps = 0;
    body.hits = 0;
    body.collapses = 0;
    body.collapsed = 0;
}

const struct mem_body *mem_body_get(void)
{
    return &body;
}

const struct mem_body *mem_body_step(mem_fx effort, mem_fx impact)
{
    mem_fx cap;
    mem_fx drain;
    mem_fx gain;

    if (effort < 0)
        effort = 0;
    if (effort > MEM_FX_ONE)
        effort = MEM_FX_ONE;
    if (impact < 0)
        impact = 0;
    if (impact > MEM_FX_ONE)
        impact = MEM_FX_ONE;

    /* 锁住的时候身体不受理做功：调用方忘了停，也不会继续自伤。 */
    if (body.collapsed)
        effort = 0;

    body.steps++;
    body.effort = effort;

    /* 1. 碰撞。扣力气，留疤，疤不回退。 */
    if (impact > 0) {
        body.energy = mem_sub(body.energy,
                             mem_mul(impact, MEM_BODY_HIT_COST));
        body.damage = mem_add(body.damage,
                             mem_mul(impact, MEM_BODY_HIT_DAMAGE));
        if (body.damage > MEM_FX_ONE)
            body.damage = MEM_FX_ONE;
        body.hits++;
    }

    /* 2. 做功。damage 抬高单位消耗：同一件事，坏了的身体要多付一份。 */
    drain = mem_mul(effort, MEM_BODY_DRAIN);
    drain = mem_add(drain, mem_mul(drain, body.damage));
    body.energy = mem_sub(body.energy, drain);

    /* 3. 休息。只有真的停下来才回，走动与工作都不回；撞上的那一步也不算
     * 休息——身体在挨打时是绷紧的，不该一边流血一边回血。 */
    if (impact == 0 && effort < MEM_BODY_IDLE_EFFORT) {
        gain = mem_mul(mem_sub(MEM_FX_ONE, effort), MEM_BODY_REST);
        body.energy = mem_add(body.energy, gain);
    }

    /* 4. 封顶与钳位。 */
    cap = mem_sub(MEM_FX_ONE, mem_mul(body.damage, MEM_BODY_CAP_LOSS));
    if (body.energy > cap)
        body.energy = cap;
    if (body.energy < 0)
        body.energy = 0;
    body.cap = cap;

    /* 5. 见底就锁，回到水位才解锁。中间那一段是"缓过来的时间"。 */
    if (body.energy <= 0) {
        if (!body.collapsed)
            body.collapses++;
        body.collapsed = 1;
    } else if (body.collapsed && body.energy >= MEM_BODY_WAKE) {
        body.collapsed = 0;
    }

    return &body;
}

mem_fx mem_body_effort_for_mood(mem_u32 mood)
{
    switch (mood) {
    case MEM_NPC_REST:
        return 0;
    case MEM_NPC_IDLE:
        return 3277;      /* 0.05 */
    case MEM_NPC_SCAN:
        return 19661;     /* 0.30 */
    case MEM_NPC_SEEK:
        return 39322;     /* 0.60 */
    case MEM_NPC_WORK:
        return MEM_FX_ONE; /* 1.00 */
    case MEM_NPC_AVOID:
        return 52429;     /* 0.80：退避同样费劲，这是代价 */
    default:
        return 0;
    }
}

mem_u32 mem_body_gate(mem_u32 mood)
{
    if (body.collapsed)
        return MEM_NPC_REST;
    return mood;
}

mem_u32 mem_body_bytes(void)
{
    return MEM_BODY_BYTES;
}

mem_u32 mem_body_save(void *dst, mem_u32 cap)
{
    struct mem_body_head head;
    unsigned char *p = (unsigned char *)dst;
    mem_u32 bytes = (mem_u32)sizeof(struct mem_body);
    mem_u32 i;

    if (dst == 0 || cap < MEM_BODY_BYTES)
        return 0;

    head.magic = MEM_BODY_MAGIC;
    head.version = MEM_BODY_VERSION;
    head.bytes = bytes;
    head.crc = mem_crc32(&body, bytes);

    for (i = 0; i < (mem_u32)sizeof(head); i++)
        p[i] = ((const unsigned char *)&head)[i];
    for (i = 0; i < bytes; i++)
        p[sizeof(head) + i] = ((const unsigned char *)&body)[i];

    return MEM_BODY_BYTES;
}

int mem_body_restore(const void *src, mem_u32 len)
{
    struct mem_body_head head;
    const unsigned char *p = (const unsigned char *)src;
    mem_u32 i;

    if (src == 0 || len < MEM_BODY_BYTES)
        return -1;

    for (i = 0; i < (mem_u32)sizeof(head); i++)
        ((unsigned char *)&head)[i] = p[i];

    if (head.magic != MEM_BODY_MAGIC || head.version != MEM_BODY_VERSION ||
        head.bytes != (mem_u32)sizeof(struct mem_body))
        return -1;
    if (mem_crc32(p + sizeof(head), head.bytes) != head.crc)
        return -1;

    for (i = 0; i < head.bytes; i++)
        ((unsigned char *)&body)[i] = p[sizeof(head) + i];

    return 0;
}
