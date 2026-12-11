#include "read_lex.h"

#include "project_math.h"

/* Flat char arrays: a `const char *[]` lands in a relocated section. */
static const char names[MEM_LEX_COUNT][8] = {
    "blocked", "arrived", "hungry", "tired", "moving"
};

static struct mem_lex ml;

static int is_event(unsigned int t)
{
    return t == MEM_LEX_BLOCKED || t == MEM_LEX_ARRIVED;
}

/* v 低于 a/b/c 时分别是 1/2/3 档。 */
static mem_u8 band_low(mem_fx v, mem_fx a, mem_fx b, mem_fx c)
{
    if (v < c)
        return 3;
    if (v < b)
        return 2;
    if (v < a)
        return 1;
    return 0;
}

static mem_u8 band_high(mem_fx v, mem_fx a, mem_fx b, mem_fx c)
{
    if (v > c)
        return 3;
    if (v > b)
        return 2;
    if (v > a)
        return 1;
    return 0;
}

static mem_u8 max_u8(mem_u8 a, mem_u8 b)
{
    return a > b ? a : b;
}

void mem_lex_init(void)
{
    unsigned int i;

    ml.steps = 0;
    ml.said = 0;
    ml.last_hits = 0;
    ml.pend_hits = 0;
    ml.gap = 0;
    ml.pend = 0;
    ml.cue = MEM_LEX_NONE;
    for (i = 0; i < MEM_LEX_COUNT; i++) {
        ml.hold[i] = 0;
        ml.quiet[i] = MEM_LEX_QUIET;
        ml.level[i] = 0;
        ml.spoken[i] = 0;
    }
}

int mem_lex_step_at(const struct mem_report *rep, const struct mem_body *body,
                    const struct mem_lex_world *w)
{
    mem_u8 lv[MEM_LEX_COUNT];
    unsigned int i;

    if (ml.steps < 0xFFFFFFFFu)
        ml.steps++;
    if (ml.gap)
        ml.gap--;

    /* 事件先锁存：外部报了的事，在真的说出去之前一直算数。设备这一拍
     * 忙、这句话没说成，下一拍还得补上，不能吞。 */
    if (w != 0) {
        if (w->posed && w->arrived)
            ml.pend |= (mem_u8)(1u << MEM_LEX_ARRIVED);
        /* 外部说撞了，还得身体认账：自己没有这条碰撞记录，就不算。 */
        if (w->hit && body != 0 && body->hits > ml.last_hits) {
            ml.pend |= (mem_u8)(1u << MEM_LEX_BLOCKED);
            ml.pend_hits = body->hits;
        }
    }

    for (i = 0; i < MEM_LEX_COUNT; i++)
        lv[i] = 0;

    /* 饿：energy 低。 */
    if (rep != 0)
        lv[MEM_LEX_HUNGRY] = band_low(rep->drives[MEM_DRIVE_ENERGY],
                                      MEM_LEX_HUNGRY_1, MEM_LEX_HUNGRY_2,
                                      MEM_LEX_HUNGRY_3);

    /* 累：fatigue 高，或身上剩的力气相对上限太少，或已经力竭。三条取
     * 强者——一个是驱动层的判断，两个是身体自己的账。力竭单独算一档：
     * 那是"垮了"，不是"有点累"，值得单独说一次。 */
    if (rep != 0)
        lv[MEM_LEX_TIRED] = band_high(rep->drives[MEM_DRIVE_FATIGUE],
                                      MEM_LEX_TIRED_1, MEM_LEX_TIRED_2,
                                      MEM_LEX_TIRED_3);
    if (body != 0) {
        mem_u8 lv_body = 0;

        if (body->collapsed)
            lv_body = 3;
        else if (body->cap > 0 &&
                 mem_div(body->energy, body->cap) < MEM_LEX_LOW_1)
            lv_body = 1;
        lv[MEM_LEX_TIRED] = max_u8(lv[MEM_LEX_TIRED], lv_body);
    }

    /* 走：位姿可信，且位移真的在发生。没有位姿就闭嘴。 */
    if (w != 0 && w->posed)
        lv[MEM_LEX_MOVING] = band_low(w->speed, MEM_LEX_MOVE_1, MEM_LEX_MOVE_2,
                                      MEM_LEX_MOVE_3);

    /* 事件词元的档位就是"还有没有没说出去"。 */
    if (ml.pend & (1u << MEM_LEX_BLOCKED))
        lv[MEM_LEX_BLOCKED] = 1;
    if (ml.pend & (1u << MEM_LEX_ARRIVED))
        lv[MEM_LEX_ARRIVED] = 1;

    for (i = 0; i < MEM_LEX_COUNT; i++) {
        ml.level[i] = lv[i];
        if (lv[i] == 0) {
            ml.hold[i] = 0;
            if (ml.quiet[i] < 0xFFFFFFFFu)
                ml.quiet[i]++;
            /* 不成立要够久才算一次真的结束。阈值边上抖一下不算：身体的
             * 苏醒水位与档位线若只差一点点，这条迟滞就是防卡带的那道。 */
            if (ml.quiet[i] >= MEM_LEX_QUIET)
                ml.spoken[i] = 0;
        } else {
            ml.quiet[i] = 0;
            if (ml.hold[i] < 0xFFFFFFFFu)
                ml.hold[i]++;
        }
    }

    /* 按优先级挑一个。同一档只说一次；掉一档才准再说。 */
    for (i = 0; i < MEM_LEX_COUNT; i++) {
        if (lv[i] == 0)
            continue;
        if (is_event(i)) {
            if (ml.spoken[i] == 0)
                return (int)i;
            continue;
        }
        if (ml.hold[i] < MEM_LEX_HOLD)
            continue;
        if (ml.gap)
            continue;
        if (ml.level[i] <= ml.spoken[i])
            continue;
        return (int)i;
    }
    return -1;
}

int mem_lex_step(const struct mem_lex_world *w)
{
    return mem_lex_step_at(mem_last_report(), mem_body_get(), w);
}

void mem_lex_confirm(unsigned int token)
{
    if (token >= MEM_LEX_COUNT)
        return;
    ml.gap = MEM_LEX_GAP;
    ml.said++;
    ml.cue = (mem_u8)token;
    if (is_event(token)) {
        ml.spoken[token] = 1;
        ml.pend &= (mem_u8)~(1u << token);
        if (token == MEM_LEX_BLOCKED)
            ml.last_hits = ml.pend_hits;
    } else {
        ml.spoken[token] = ml.level[token];
    }
}

const struct mem_lex *mem_lex_get(void)
{
    return &ml;
}

mem_u8 mem_lex_level(unsigned int token)
{
    if (token >= MEM_LEX_COUNT)
        return 0;
    return ml.level[token];
}

const char *mem_lex_name(unsigned int token)
{
    if (token >= MEM_LEX_COUNT)
        return "?";
    return names[token];
}
