#include "line.h"
#include "fixed.h"

geom_i64 line2_len_sq(const struct line2 *l)
{
    geom_i64 dx, dz;

    if (!l) return 0;
    dx = (geom_i64)l->x1 - (geom_i64)l->x0;
    dz = (geom_i64)l->z1 - (geom_i64)l->z0;
    return dx * dx + dz * dz;
}

geom_i32 line2_length(const struct line2 *l)
{
    geom_i64 len_sq;

    if (!l) return 0;
    len_sq = line2_len_sq(l);
    if (len_sq <= 0) return 0;
    return (geom_i32)isqrt64((geom_u64)len_sq);
}

int line2_point(const struct line2 *l, geom_i32 t, geom_i32 *x, geom_i32 *z)
{
    geom_i32 dx, dz;

    if (!l || !x || !z) return 0;
    if (t < 0 || t > FXONE) return 0;
    if (line2_len_sq(l) == 0) return 0;

    dx = l->x1 - l->x0;
    dz = l->z1 - l->z0;
    *x = l->x0 + fx_mul(t, dx);
    *z = l->z0 + fx_mul(t, dz);
    return 1;
}

int line2_project(const struct line2 *l, geom_i32 px, geom_i32 pz,
                  geom_i32 *t)
{
    geom_i64 dx, dz, dot, den;
    geom_i64 tq;

    if (!l || !t) return -1;
    dx = (geom_i64)l->x1 - (geom_i64)l->x0;
    dz = (geom_i64)l->z1 - (geom_i64)l->z0;
    den = dx * dx + dz * dz;
    if (den == 0) return -1;

    dot = dx * ((geom_i64)px - (geom_i64)l->x0) +
          dz * ((geom_i64)pz - (geom_i64)l->z0);
    tq = geom_div64(dot * FXONE, den);
    /* Integer division truncates toward zero: nudge the outside endpoints. */
    if (dot < 0 && tq >= 0) tq = -1;
    if (dot > den && tq <= FXONE) tq = FXONE + 1;
    *t = (geom_i32)tq;
    return (tq >= 0 && tq <= FXONE) ? 1 : 0;
}
