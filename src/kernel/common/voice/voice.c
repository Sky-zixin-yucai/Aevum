#include "voice.h"

#include "../memoria/project_math.h"
#include "../memoria/base_types.h"

/* Flat char arrays, not a pointer table: a `const char *[]` lands in a
 * relocated section and the user side has already been bitten by that. */
static const char names[MEM_VOICE_COUNT][12] = {
    "hello", "link_slow", "tired", "look_around", "on_task", "withdraw"
};

static struct mem_voice mv;

void mem_voice_init(void)
{
    mv.gap = 0;
    mv.age = 0;
    mv.said = 0;
    mv.mood = MEM_VOICE_NONE;
    mv.spoken = MEM_VOICE_NONE;
    mv.cue = MEM_VOICE_NONE;
    mv.link_bad = 0;
    mv.bad_age = 0;
}

int mem_voice_step(const struct mem_npc *npc, int link_ok, int audio_ok)
{
    int cue = -1;

    if (mv.gap)
        mv.gap--;
    if (npc->mood != mv.mood) {
        mv.mood = npc->mood;
        mv.age = 0;
    } else if (mv.age < 0xFFFFFFFFu) {
        mv.age++;
    }

    /* Recovery re-arms the outage line, so a link that flaps twice is
     * reported twice — but a link that stays broken is reported once. */
    if (audio_ok) {
        mv.link_bad = 0;
        mv.bad_age = 0;
    } else if (link_ok && mv.bad_age < 0xFFFFFFFFu) {
        mv.bad_age++;
    } else if (!link_ok) {
        mv.bad_age = 0;
    }

    /* 1. Link up but nothing streaming is a fault, and a fault is worth a
     * sentence the first time it happens.  Facts outrank the politeness gap:
     * an outage that comes back is new information, not chatter.
     *
     * But it has to survive three seconds first: every connect spends a few
     * hundred milliseconds with the ACL up and the media channel still being
     * negotiated, and the first version called that an outage — the headset
     * then opened with "link unstable" on a perfectly good link. */
    if (link_ok && !audio_ok && !mv.link_bad && mv.bad_age >= MEM_VOICE_BAD_HOLD)
        return MEM_VOICE_LINK_SLOW;

    if (mv.gap)
        return -1;

    /* 2. A scored mood speaks only after it has settled, and only once per
     * episode: a mood that persists is not news. */
    if (npc->mood != mv.spoken && (npc->reflex || mv.age >= MEM_VOICE_HOLD)) {
        switch (npc->mood) {
        case MEM_NPC_REST:
            cue = MEM_VOICE_TIRED;
            break;
        case MEM_NPC_SCAN:
            cue = MEM_VOICE_LOOK_AROUND;
            break;
        case MEM_NPC_WORK:
            cue = MEM_VOICE_ON_TASK;
            break;
        case MEM_NPC_AVOID:
            cue = MEM_VOICE_WITHDRAW;
            break;
        default:
            break; /* idle and seek say nothing: silence is a behaviour */
        }
    }
    return cue;
}

void mem_voice_confirm(unsigned int cue)
{
    if (cue >= MEM_VOICE_COUNT)
        return;
    mv.gap = MEM_VOICE_GAP;
    mv.said++;
    mv.cue = (mem_u8)cue;
    if (cue == MEM_VOICE_LINK_SLOW)
        mv.link_bad = 1;
    else if (cue >= MEM_VOICE_TIRED)
        mv.spoken = mv.mood;
}

const struct mem_voice *mem_voice_get(void)
{
    return &mv;
}

const char *mem_voice_name(unsigned int cue)
{
    if (cue >= MEM_VOICE_COUNT)
        return "?";
    return names[cue];
}
