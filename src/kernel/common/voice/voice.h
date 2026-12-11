#ifndef AEVUM_COMMON_MEMORIA_MEM_VOICE_H
#define AEVUM_COMMON_MEMORIA_MEM_VOICE_H

#include "../memoria/score_mood.h"
#include "../memoria/base_types.h"

/*
 * When to speak.
 *
 * The mood layer already answers "what am I doing"; this answers "and would I
 * say it out loud".  The two rules that matter are the same ones that made the
 * mood selector behave: a line has to be earned (the mood must have held for a
 * few seconds, or a fixed circuit fired), and a line costs silence afterwards,
 * so the core does not narrate every wobble.
 *
 * There is no queue and no babbling: at most one candidate per step, and the
 * caller decides whether the device can take it.  If it cannot, nothing is
 * consumed — the next step offers the same line again.
 */
enum mem_voice_cue {
    MEM_VOICE_HELLO = 0,   /* link came up and the stream started */
    MEM_VOICE_LINK_SLOW,   /* link up, nothing streaming: an outage, not a mood */
    MEM_VOICE_TIRED,       /* rest */
    MEM_VOICE_LOOK_AROUND, /* scan */
    MEM_VOICE_ON_TASK,     /* work */
    MEM_VOICE_WITHDRAW,    /* avoid */
    MEM_VOICE_COUNT
};

struct mem_voice {
    mem_u32 gap;    /* steps of silence still owed before the next line */
    mem_u32 age;    /* steps the tracked mood has held */
    mem_u32 said;   /* lines dispatched since init */
    mem_u8 mood;    /* mood being tracked, 0xFF none */
    mem_u8 spoken;  /* mood last narrated, 0xFF none */
    mem_u8 cue;     /* cue last dispatched, 0xFF none */
    mem_u8 link_bad;/* the current outage has already been announced */
    mem_u32 bad_age;/* consecutive steps the link has been up with no stream */
};

#define MEM_VOICE_NONE 0xFFu
#define MEM_VOICE_GAP 60u      /* 6 s of silence between lines */
#define MEM_VOICE_HOLD 40u     /* a scored mood must hold 4 s before it speaks */
#define MEM_VOICE_BAD_HOLD 30u /* an outage must last 3 s before it is named */

void mem_voice_init(void);

/*
 * One step of the mouth.  Returns a cue id to say, or -1 for silence.  Nothing
 * is consumed here: call mem_voice_confirm() once the line actually started.
 * link_ok/audio_ok are the kernel's own truth (bt_state / bt_audio_state), not
 * a drive: an outage is a fact, and facts outrank moods.
 */
int mem_voice_step(const struct mem_npc *npc, int link_ok, int audio_ok);

/* A line started: pay the silence, remember what was said. */
void mem_voice_confirm(unsigned int cue);

const struct mem_voice *mem_voice_get(void);
const char *mem_voice_name(unsigned int cue);  /* "hello", "on_task", ... */

#endif
