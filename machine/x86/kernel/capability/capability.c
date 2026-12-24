#include "kernel/capability.h"

void capability_get(struct aevum_capability *out)
{
    if (!out) return;

    out->version = AEVUM_CAP_VERSION;
    out->geometry = AEVUM_CAP_GEOM_LINE | AEVUM_CAP_GEOM_ARC;
    out->channels = 0;
    out->flags = AEVUM_CAP_FLAG_PATH | AEVUM_CAP_FLAG_BODY |
                 AEVUM_CAP_FLAG_RT | AEVUM_CAP_FLAG_ACK;
}
