#ifndef AEVUM_COMMON_GEOM_TRIG_H
#define AEVUM_COMMON_GEOM_TRIG_H

#include "fixed.h"

/* Angle units are Q16.16 radians, same as arc2.a0/sweep. */
#define DEG90      5898240
#define DEG360     23592960
#define FX_180_PI  3754936

geom_i32 fx_sin_deg(geom_i32 deg);

static inline geom_i32 fx_sin(geom_i32 rad)
{
    return fx_sin_deg(fx_mul(rad, FX_180_PI));
}

static inline geom_i32 fx_cos(geom_i32 rad)
{
    return fx_sin_deg(fx_mul(rad, FX_180_PI) + DEG90);
}

static inline geom_i32 fx_deg(geom_i32 rad)
{
    return fx_mul(rad, FX_180_PI);
}

static inline geom_i32 fx_rad(geom_i32 deg)
{
    return fx_div(deg, FX_180_PI);
}

#endif
