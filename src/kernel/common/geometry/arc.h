#ifndef AEVUM_COMMON_GEOM_ARC_H
#define AEVUM_COMMON_GEOM_ARC_H

#include "geom_types.h"

/*
 * 1D bounded circular arc in the plane.  Angles and coordinates are Q16.16;
 * a0/sweep are radians and sweep is signed.  Center + radius + start angle +
 * signed sweep, without speed, time or vehicle semantics.  t is normalized
 * arc length, not time.
 */
struct arc2 {
    geom_i32 cx;
    geom_i32 cz;
    geom_i32 r;
    geom_i32 a0;
    geom_i32 sweep;
};

geom_i32 arc2_length(const struct arc2 *a);
int arc2_point(const struct arc2 *a, geom_i32 t, geom_i32 *x, geom_i32 *z);
int arc2_tangent(const struct arc2 *a, geom_i32 t, geom_i32 *dx, geom_i32 *dz);
geom_i32 arc2_curvature(const struct arc2 *a);

#endif
