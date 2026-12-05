#include "mem_npc.h"

#include "mem_math.h"
#include "mem_types.h"

/*
 * Fixed circuits.  These are the parts a trainer cannot improve: a body that
 * has run out of energy stops, and a body that is threatened withdraws.  They
 * read the drives at the rail, so they fire only when the core is already
 * telling the whole system it is in trouble.
 */
#define MEM_NPC_COLLAPSE 62259   /* fatigue >= 0.95 -> rest */
#define MEM_NPC_FLINCH 60293     /* caution >= 0.92 -> avoid */

/*
 * The selector.  A mood must be held for 30 steps (3 s at 10 Hz) before it can
 * lose, the incumbent carries a 0.06 bonus, and the scores read the drives
 * through a 0.8 s filter.  Together those three are what separate a stance from
 * a twitch: on an idle kernel the raw drives wander by a couple of hundredths
 * per second, which is enough to reorder two close moods on every step.
 */
#define MEM_NPC_MIN_DWELL 30u
#define MEM_NPC_STICK 3932       /* 0.06: enough to break ties, not to freeze */
#define MEM_NPC_MARGIN 1966      /* 0.03: a challenger must lead, not just tie */
#define MEM_NPC_IDLE_BIAS 1966   /* 0.03, so a calm core idles instead of tying */
#define MEM_NPC_SEEN_RATE 8192   /* 1/8 per step: ~0.8 s time constant */

/*
 * 疲劳不是开关。身体在累到崩溃之前会先想歇一会儿，所以休息不该只在
 * 0.95 的硬反射里才被承认。这一段把"开始累了"直接算成 rest 的分数：
 * 疲劳过了 TIRED 就线性加分，越累越想歇，还没到崩溃就已经值得停。
 * 低于 TIRED 时一分不给，所以不累的时候它照旧不会赖着不动。
 */
#define MEM_NPC_TIRED 41288      /* 0.63 */
#define MEM_NPC_TIRED_W 327680   /* 5.0: 累满时压过 seek 也压过 scan */

/* Attention gain per mood: what the mood does to sensing.  Bounded so the
 * loop action -> attention -> drives -> action cannot run away. */
static const mem_i32 npc_gain[MEM_NPC_COUNT] = {
    55706,  /* rest  0.85 */
    62259,  /* idle  0.95 */
    75366,  /* scan  1.15 */
    72090,  /* seek  1.10 */
    68813,  /* work  1.05 */
    65536   /* avoid 1.00 */
};

/* Scores in hundredths.  Columns follow the drive order in memoria.h:
 * arousal, fatigue, focus, curiosity, caution, social, energy, boredom. */
static const signed short npc_w[MEM_NPC_COUNT][MEM_DRIVES] = {
    {   0,  140,  -40,  -30,   10,  -40,  -60,   10 },  /* rest  */
    { -10,   20,  -30,  -20,    0,  -10,   10,   10 },  /* idle  */
    {  20,  -30,   10,   60,   20,   10,   10,   40 },  /* scan  */
    {  30,  -20,    0,  120,  -40,   30,   20,   40 },  /* seek  */
    {  10,  -30,  130,    0,    0,  -20,   30,  -60 },  /* work  */
    {  40,  -20,  -10,  -40,  140,  -40,    0,  -20 }   /* avoid */
};

static const char npc_names[][6] = {
    "rest", "idle", "scan", "seek", "work", "avoid"
};

static const char npc_verbs[][9] = {
    "rest", "wait", "look", "approach", "work", "withdraw"
};

static struct mem_npc npc;

/* 1/100 in Q16.16.  The table is in hundredths so a person can read it. */
#define NPC_W_SCALE 655

static mem_fx score_mood(unsigned int mood, const mem_fx drives[MEM_DRIVES])
{
    mem_i64 acc = 0;
    unsigned int d;

    for (d = 0; d < MEM_DRIVES; d++) {
        mem_fx dev = mem_sub(drives[d], 32768);
        mem_i32 w = (mem_i32)npc_w[mood][d] * NPC_W_SCALE;

        acc += mem_mul64(w, dev);
    }
    if (mood == MEM_NPC_IDLE)
        acc += MEM_NPC_IDLE_BIAS;
    if (mood == MEM_NPC_REST) {
        mem_fx t = mem_sub(drives[MEM_DRIVE_FATIGUE], MEM_NPC_TIRED);

        if (t > 0)
            acc += mem_mul(t, (mem_fx)MEM_NPC_TIRED_W);
    }
    return (mem_fx)mem_sat(acc);
}

static void enter(unsigned int mood, unsigned int reflex)
{
    if (mood != npc.mood || reflex != npc.reflex)
        npc.turns++;
    npc.mood = (mem_u8)mood;
    npc.reflex = (mem_u8)reflex;
    npc.dwell = 0;
    npc.gain = npc_gain[mood];
}

void mem_npc_init(void)
{
    unsigned int i;

    npc.mood = MEM_NPC_IDLE;
    npc.reflex = 0;
    npc.dwell = 0;
    npc.turns = 0;
    npc.urgency = 0;
    npc.gain = npc_gain[MEM_NPC_IDLE];
    for (i = 0; i < MEM_NPC_COUNT; i++)
        npc.score[i] = 0;
    for (i = 0; i < MEM_DRIVES; i++)
        npc.seen[i] = 32768;
}

const struct mem_npc *mem_npc_step(const mem_fx drives[MEM_DRIVES])
{
    unsigned int best = 0;
    unsigned int i;
    mem_fx best_score = 0;
    mem_fx second_score = 0;
    int have_second = 0;

    /* 1. Fixed circuits first: they do not negotiate and they do not wait.
     * They read the raw drives: a reflex is the one thing that must not lag. */
    if (drives[MEM_DRIVE_FATIGUE] >= MEM_NPC_COLLAPSE) {
        enter(MEM_NPC_REST, 1);
        npc.urgency = MEM_FX_ONE;
        goto done;
    }
    if (drives[MEM_DRIVE_CAUTION] >= MEM_NPC_FLINCH) {
        enter(MEM_NPC_AVOID, 2);
        npc.urgency = MEM_FX_ONE;
        goto done;
    }

    /* 2. Smooth, then score.  The filter is what makes the choice a stance:
     * a single step's noise must not be able to reorder two close moods. */
    for (i = 0; i < MEM_DRIVES; i++) {
        mem_fx delta = mem_sub(drives[i], npc.seen[i]);

        npc.seen[i] = mem_add(npc.seen[i], mem_mul(delta, MEM_NPC_SEEN_RATE));
    }

    /* 3. Score every mood on the same vector; the incumbent carries the stick
     * bonus so ties resolve towards holding still. */
    for (i = 0; i < MEM_NPC_COUNT; i++) {
        mem_fx s = score_mood(i, npc.seen);

        if (i == npc.mood)
            s = mem_add(s, MEM_NPC_STICK);
        npc.score[i] = s;
        if (i == 0 || s > best_score) {
            best = i;
            best_score = s;
        }
    }

    /* 4. Runner up, for how decided the choice was. */
    for (i = 0; i < MEM_NPC_COUNT; i++) {
        if (i == best)
            continue;
        if (!have_second || npc.score[i] > second_score) {
            have_second = 1;
            second_score = npc.score[i];
        }
    }
    npc.urgency = mem_clamp(mem_sub(best_score, second_score), 0, MEM_FX_ONE);

    npc.reflex = 0;
    /* 5. Dwell gate: a mood can only be replaced after it has had its time,
     * and only by a challenger that leads it by a margin.  A tie is not a
     * decision; without the margin the core flips between two moods whose
     * scores differ by less than the noise they are computed from. */
    if (best != npc.mood && npc.dwell >= MEM_NPC_MIN_DWELL &&
        mem_sub(best_score, npc.score[npc.mood]) >= MEM_NPC_MARGIN)
        enter(best, 0);

done:
    if (npc.dwell < 0xFFFFFFFFu)
        npc.dwell++;
    return &npc;
}

const struct mem_npc *mem_npc_get(void)
{
    return &npc;
}

const char *mem_npc_mood_name(unsigned int mood)
{
    if (mood >= MEM_NPC_COUNT)
        return "?";
    return npc_names[mood];
}

const char *mem_npc_verb(unsigned int mood)
{
    if (mood >= MEM_NPC_COUNT)
        return "?";
    return npc_verbs[mood];
}
