#ifndef AEVUM_COMMON_GEOM_LINE_H
#define AEVUM_COMMON_GEOM_LINE_H

#include "geom_types.h"

/*
 * 1D bounded line in the plane.  There is no speed, time, curvature or
 * vehicle heading here; t is normalized arc length, not elapsed time.
 * Coordinates and t are Q16.16, and t is valid only in [0, FXONE].
 */
struct line2 {
    geom_i32 x0;
    geom_i32 z0;
    geom_i32 x1;
    geom_i32 z1;
};

geom_i64 line2_len_sq(const struct line2 *l);
geom_i32 line2_length(const struct line2 *l);
int line2_point(const struct line2 *l, geom_i32 t, geom_i32 *x, geom_i32 *z);
int line2_project(const struct line2 *l, geom_i32 px, geom_i32 pz,
                  geom_i32 *t);

#endif
