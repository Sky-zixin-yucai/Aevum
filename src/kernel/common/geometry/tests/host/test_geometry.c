#include <stdio.h>

#include "fixed.h"
#include "path.h"
#include "trig.h"

static int failures;

static void check(int cond, const char *what)
{
    if (!cond) {
        printf("FAIL: %s\n", what);
        failures++;
    } else {
        printf("ok:   %s\n", what);
    }
}

static int near(geom_i32 a, geom_i32 b, geom_i32 tol)
{
    geom_i32 d = a - b;

    if (d < 0) d = -d;
    return d <= tol;
}

static void test_line(void)
{
    struct line2 straight = {0, 0, 0, 10 * FXONE};
    struct line2 diagonal = {0, 0, 3 * FXONE, 4 * FXONE};
    struct line2 degenerate = {7 * FXONE, 9 * FXONE, 7 * FXONE, 9 * FXONE};
    geom_i32 x = 0, z = 0, t = 0;

    check(line2_length(&straight) == 10 * FXONE, "straight length = 10 m");
    check(line2_point(&straight, FXONE / 2, &x, &z) == 1 &&
          x == 0 && z == 5 * FXONE, "straight midpoint = (0, 5)");
    check(line2_point(&straight, -1, &x, &z) == 0, "t < 0 rejected");
    check(line2_point(&straight, FXONE + 1, &x, &z) == 0, "t > 1 rejected");

    check(line2_project(&straight, FXONE, 5 * FXONE, &t) == 1 &&
          t == FXONE / 2, "projection t = 0.5");
    check(line2_project(&straight, 0, -FXONE, &t) == 0 && t < 0,
          "projection behind start is outside");
    check(line2_project(&straight, 0, 10 * FXONE + 1, &t) == 0 && t > FXONE,
          "projection beyond end is outside");

    check(line2_length(&diagonal) == 5 * FXONE, "3-4-5 length = 5 m");
    check(line2_point(&diagonal, FXONE / 2, &x, &z) == 1 &&
          x == 3 * FXONE / 2 && z == 2 * FXONE,
          "3-4-5 midpoint = (1.5, 2)");

    check(line2_length(&degenerate) == 0, "degenerate length = 0");
    check(line2_point(&degenerate, FXONE / 2, &x, &z) == 0,
          "degenerate point rejected");
    check(line2_project(&degenerate, 0, 0, &t) == -1,
          "degenerate projection rejected");
}

static void test_arc(void)
{
    geom_i32 quarter = fx_rad(DEG90);
    geom_i32 full = fx_rad(DEG360);
    struct arc2 ccw = {0, 0, FXONE, 0, quarter};
    struct arc2 cw = {0, 0, FXONE, 0, -quarter};
    struct arc2 bad_r = {0, 0, 0, 0, quarter};
    struct arc2 bad_sweep = {0, 0, FXONE, 0, 0};
    geom_i32 x = 0, z = 0, dx = 0, dz = 0;
    struct arc2 whole = {0, 0, FXONE, 0, full};

    check(near(arc2_length(&ccw), 102943, 3), "quarter arc length = pi/2 m");
    check(arc2_point(&ccw, FXONE / 2, &x, &z) == 1 &&
          near(x, 46341, 3) && near(z, 46341, 3),
          "quarter midpoint = (sqrt2/2, sqrt2/2)");
    check(arc2_point(&ccw, FXONE, &x, &z) == 1 &&
          near(x, 0, 2) && near(z, FXONE, 2),
          "quarter endpoint = (0, 1)");
    check(arc2_tangent(&ccw, 0, &dx, &dz) == 1 &&
          near(dx, 0, 2) && near(dz, FXONE, 2),
          "CCW start tangent = +z");
    check(arc2_tangent(&ccw, FXONE, &dx, &dz) == 1 &&
          near(dx, -FXONE, 2) && near(dz, 0, 2),
          "CCW end tangent = -x");
    check(arc2_curvature(&ccw) == -FXONE, "CCW curvature = -1/r");

    check(arc2_point(&cw, FXONE, &x, &z) == 1 &&
          near(x, 0, 2) && near(z, -FXONE, 2),
          "CW quarter endpoint = (0, -1)");
    check(arc2_tangent(&cw, 0, &dx, &dz) == 1 &&
          near(dx, 0, 2) && near(dz, -FXONE, 2),
          "CW start tangent = -z");
    check(arc2_curvature(&cw) == FXONE, "CW curvature = +1/r");

    check(arc2_length(&bad_r) == 0, "zero radius has zero length");
    check(arc2_point(&bad_r, FXONE / 2, &x, &z) == 0,
          "zero radius point rejected");
    check(arc2_tangent(&bad_r, FXONE / 2, &dx, &dz) == 0,
          "zero radius tangent rejected");
    check(arc2_length(&bad_sweep) == 0, "zero sweep has zero length");
    check(arc2_point(&bad_sweep, FXONE / 2, &x, &z) == 0,
          "zero sweep point rejected");
    check(near(arc2_length(&whole), 411775, 4), "full circle length = 2*pi m");
}

static void test_path_line(void)
{
    struct path_line_params p;
    struct path_status st;
    geom_i32 last_x;
    int i;

    p.x0 = 0;
    p.z0 = 0;
    p.x1 = FXONE * 3 / 10;   /* 0.30 m */
    p.z1 = 0;
    p.speed = FXONE / 10;    /* 0.10 m/s */
    p.tol = FXONE / 100;
    p.timeout = 1000;

    check(path_line_start(&p) == 1, "line path accepted");
    path_status_get(&st);
    check(st.state == PATH_STATE_RUN && st.s == 0 && st.x == 0 && st.z == 0,
          "line path starts at p0");

    last_x = 0;
    for (i = 0; i < 400 && st.state == PATH_STATE_RUN; i++) {
        path_step();
        path_status_get(&st);
        if (st.x < last_x) {
            check(0, "x must not go backwards on a forward line");
            break;
        }
        last_x = st.x;
    }

    check(st.state == PATH_STATE_DONE, "line path stops after finite distance");
    check(st.s == st.length, "line path s clamps to length");
    check(st.t == FXONE, "line path t reaches 1");
    check(st.x == p.x1 && st.z == p.z1, "line path endpoint reached exactly");
    check(st.dx == FXONE && st.dz == 0, "line path tangent is +x");

    path_step();
    path_status_get(&st);
    check(st.state == PATH_STATE_DONE && st.s == st.length,
          "done line does not advance further");

    p.x1 = p.x0;
    p.z1 = p.z0;
    check(path_line_start(&p) == 0, "degenerate line rejected");
    path_status_get(&st);
    check(st.state == PATH_STATE_FAULT && st.fault == PATH_FAULT_GEOM,
          "degenerate line reports geometry fault");

    p.x1 = FXONE;
    p.z1 = 0;
    p.speed = PATH_MAX_SPEED + 1;
    p.timeout = 1000;
    check(path_line_start(&p) == 0, "speed above limit rejected");
    path_status_get(&st);
    check(st.state == PATH_STATE_FAULT && st.fault == PATH_FAULT_SPEED,
          "speed fault reported");

    p.speed = FXONE / 100;   /* 0.01 m/s */
    p.timeout = 5;
    check(path_line_start(&p) == 1, "slow line accepted");
    for (i = 0; i < 6; i++) path_step();
    path_status_get(&st);
    check(st.state == PATH_STATE_FAULT && st.fault == PATH_FAULT_TIMEOUT,
          "timeout fault reported");
}

static void test_path_arc(void)
{
    struct path_arc_params p;
    struct path_status st;
    geom_i32 v[8];
    int i;

    p.cx = 0;
    p.cz = 0;
    p.r = FXONE;
    p.a0 = 0;
    p.sweep = fx_rad(DEG90);
    p.speed = 6554;   /* 0.1 m/s */
    p.tol = 655;
    p.timeout = 0;

    check(path_arc_start(&p) == 1, "quarter arc path accepted");
    check(path_has_status() == 1, "arc path reports status");
    path_status_get(&st);
    check(st.kind == PATH_KIND_ARC, "path kind is ARC");
    check(st.state == PATH_STATE_RUN, "arc path starts running");
    check(st.length == 102943, "arc path length is pi/2 m");
    check(near(st.x, FXONE, 2) && near(st.z, 0, 2),
          "arc path starts at (1, 0)");
    check(near(st.dx, 0, 2) && near(st.dz, FXONE, 2),
          "arc start tangent is +z");
    check(st.kappa == -FXONE, "arc path curvature is -1/r");

    for (i = 0; i < 5000 && st.state == PATH_STATE_RUN; i++) {
        path_step();
        path_status_get(&st);
    }
    check(st.state == PATH_STATE_DONE, "arc path reaches DONE");
    check(st.s == st.length, "arc path s clamps to length");
    check(st.t == FXONE, "arc path t reaches 1");
    check(near(st.x, 0, 2) && near(st.z, FXONE, 2),
          "arc endpoint is (0, 1)");
    check(near(st.dx, -FXONE, 2) && near(st.dz, 0, 2),
          "arc end tangent is -x");

    p.r = 0;
    check(path_arc_start(&p) == 0, "zero radius rejected");
    path_status_get(&st);
    check(st.state == PATH_STATE_FAULT && st.fault == PATH_FAULT_GEOM,
          "zero radius reports geometry fault");

    p.r = FXONE;
    p.sweep = 0;
    check(path_arc_start(&p) == 0, "zero sweep rejected");

    p.sweep = fx_rad(-DEG90);
    p.speed = PATH_MAX_SPEED + 1;
    check(path_arc_start(&p) == 0, "overspeed rejected");
    path_status_get(&st);
    check(st.fault == PATH_FAULT_SPEED, "overspeed reports speed fault");

    p.speed = 6554;
    p.timeout = 1;
    check(path_arc_start(&p) == 1, "tiny timeout accepted");
    path_step();
    path_status_get(&st);
    check(st.state == PATH_STATE_FAULT && st.fault == PATH_FAULT_TIMEOUT,
          "timeout reports timeout fault");

    v[0] = 0; v[1] = 0; v[2] = FXONE; v[3] = 0;
    v[4] = fx_rad(-DEG90); v[5] = 6554; v[6] = 655; v[7] = 0;
    check(path_start(PATH_KIND_ARC, v, 8) == 1,
          "generic ARC entry accepts raw fields");
    path_status_get(&st);
    check(st.kappa == FXONE, "clockwise arc curvature is +1/r");
}

int main(void)
{
    test_line();
    test_arc();
    test_path_line();
    test_path_arc();

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("all shared geometry tests passed\n");
    return 0;
}
