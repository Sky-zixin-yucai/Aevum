#include <stdio.h>
#include <string.h>

#include "fixed.h"
#include "motion.h"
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

    if (d < 0)
        d = -d;
    return d <= tol;
}

static struct goal make_goal(geom_u32 id, unsigned char kind)
{
    struct goal goal;

    memset(&goal, 0, sizeof(goal));
    goal.id = id;
    goal.kind = kind;
    return goal;
}

static void add_param(struct goal *goal, unsigned char type, geom_i32 value)
{
    goal->params[goal->count].type = type;
    goal->params[goal->count].len = 4;
    goal->params[goal->count].value = value;
    goal->count++;
}

static void run_until_done(int limit, struct motion_status *st)
{
    int i;

    for (i = 0; i < limit; i++) {
        motion_tick();
        motion_status_get(st);
        if (st->state == GOAL_STATE_DONE ||
            st->state == GOAL_STATE_REJECTED)
            break;
    }
}

static void test_move(void)
{
    struct goal goal = make_goal(1, GOAL_KIND_MOVE);
    struct motion_status st;

    add_param(&goal, GOAL_PARAM_DISTANCE, FXONE);
    motion_init();
    check(motion_submit(&goal) == 0, "move 1 m accepted");
    run_until_done(2000, &st);
    check(st.state == GOAL_STATE_DONE, "move 1 m done");
    check(near(st.x, FXONE, 64) && near(st.z, 0, 64),
          "move 1 m endpoint");
    check(near(st.yaw, 0, 2), "move keeps heading");
}

static void test_turn(void)
{
    struct goal goal = make_goal(1, GOAL_KIND_TURN);
    struct motion_status st;

    add_param(&goal, GOAL_PARAM_ANGLE, fx_rad(DEG90));
    motion_init();
    check(motion_submit(&goal) == 0, "left 90 accepted");
    run_until_done(3000, &st);
    check(st.state == GOAL_STATE_DONE, "left 90 done");
    check(near(st.x, FXONE / 2, 64) && near(st.z, FXONE / 2, 64),
          "left 90 endpoint");
    check(near(st.yaw, fx_rad(DEG90), 64), "left 90 heading");
    check(near(st.kappa, -2 * FXONE, 2), "left 90 curvature");
}

static void test_right_turn(void)
{
    struct goal goal = make_goal(1, GOAL_KIND_TURN);
    struct motion_status st;

    add_param(&goal, GOAL_PARAM_ANGLE, fx_rad(-DEG90));
    motion_init();
    check(motion_submit(&goal) == 0, "right 90 accepted");
    run_until_done(3000, &st);
    check(st.state == GOAL_STATE_DONE, "right 90 done");
    check(near(st.x, FXONE / 2, 64) && near(st.z, -FXONE / 2, 64),
          "right 90 endpoint");
    check(near(st.yaw, -fx_rad(DEG90), 64), "right 90 heading");
}

static void test_replace(void)
{
    struct goal first = make_goal(1, GOAL_KIND_MOVE);
    struct goal second = make_goal(2, GOAL_KIND_MOVE);
    struct motion_status st;
    int i;

    add_param(&first, GOAL_PARAM_DISTANCE, FXONE);
    add_param(&second, GOAL_PARAM_DISTANCE, FXONE / 2);

    motion_init();
    check(motion_submit(&first) == 0, "first 1 m accepted");
    for (i = 0; i < 100; i++)
        motion_tick();
    motion_status_get(&st);
    check(st.state == GOAL_STATE_RUN, "first move still running");
    check(near(st.x, FXONE * 3 / 10, 64), "first move reached 0.3 m");

    check(motion_submit(&second) == 0, "replacement 0.5 m accepted");
    run_until_done(2000, &st);
    check(st.state == GOAL_STATE_DONE, "replacement done");
    check(near(st.x, FXONE * 8 / 10, 64),
          "replacement starts from current pose");
}

static void test_append(void)
{
    struct goal first = make_goal(1, GOAL_KIND_MOVE);
    struct goal second = make_goal(2, GOAL_KIND_MOVE);
    struct motion_status st;

    add_param(&first, GOAL_PARAM_DISTANCE, FXONE / 2);
    add_param(&second, GOAL_PARAM_DISTANCE, FXONE / 2);
    second.flags = GOAL_FLAG_APPEND;

    motion_init();
    check(motion_submit(&first) == 0, "append first accepted");
    check(motion_submit(&second) == 0, "append second accepted");
    run_until_done(4000, &st);
    check(st.state == GOAL_STATE_DONE, "append sequence done");
    check(near(st.x, FXONE, 64), "append sequence endpoint");
}

static void test_stop(void)
{
    struct goal drive = make_goal(1, GOAL_KIND_DRIVE);
    struct goal stop = make_goal(2, GOAL_KIND_STOP);
    struct motion_status st;
    int i;

    motion_init();
    check(motion_submit(&drive) == 0, "drive accepted");
    for (i = 0; i < 50; i++)
        motion_tick();
    check(motion_submit(&stop) == 0, "stop accepted");
    motion_tick();
    motion_status_get(&st);
    check(st.state == GOAL_STATE_HOLD, "stop holds");
    check(st.speed == 0, "stop speed is zero");
    check(motion_submit(&stop) != 0, "stale stop id rejected");
}

int main(void)
{
    test_move();
    test_turn();
    test_right_turn();
    test_replace();
    test_append();
    test_stop();

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("all shared motion tests passed\n");
    return 0;
}
