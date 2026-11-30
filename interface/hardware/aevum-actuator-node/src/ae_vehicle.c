#include "ae_vehicle.h"

static float clampf(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int16_t to_permille(float speed, float max_speed)
{
    float p;
    if (max_speed <= 0.0f) return 0;
    p = speed / max_speed * 1000.0f;
    if (p > 1000.0f) p = 1000.0f;
    if (p < -1000.0f) p = -1000.0f;
    return (int16_t)p;
}

void ae_vehicle_init(struct ae_vehicle *v, const struct ae_vehicle_config *cfg)
{
    v->cfg = *cfg;
    ae_vehicle_center(v);
}

void ae_vehicle_center(struct ae_vehicle *v)
{
    v->cmd.motor_a_permille = 0;
    v->cmd.motor_b_permille = 0;
    v->cmd.servo_us = v->cfg.servo_center_us;
}

int ae_vehicle_update(struct ae_vehicle *v, const struct ae_path_state *path)
{
    float speed;
    float steer_deg;
    float yaw;
    float diff;

    if (!path || path->state != 1 || path->fault != 0) {
        ae_vehicle_center(v);
        return 0;
    }

    speed = clampf(path->speed, -v->cfg.max_speed_mps, v->cfg.max_speed_mps);
    if (v->cfg.kind == AE_VEHICLE_FRONT_STEER) {
        /* kappa 是 1/m；小转角近似 steer = atan(kappa * wheelbase)。 */
        steer_deg = path->kappa * v->cfg.wheelbase_m * 57.2957795f;
        steer_deg = clampf(steer_deg, -v->cfg.max_steer_deg, v->cfg.max_steer_deg);
        v->cmd.motor_a_permille = to_permille(speed, v->cfg.max_speed_mps);
        v->cmd.motor_b_permille = v->cmd.motor_a_permille;
        v->cmd.servo_us = v->cfg.servo_center_us +
                          (int)(steer_deg * v->cfg.servo_us_per_deg);
    } else {
        /* 差速：yaw_rate = v * kappa，左右轮速差 = yaw_rate * track / 2。 */
        yaw = speed * path->kappa;
        diff = yaw * v->cfg.track_m * 0.5f;
        v->cmd.motor_a_permille = to_permille(speed - diff, v->cfg.max_speed_mps);
        v->cmd.motor_b_permille = to_permille(speed + diff, v->cfg.max_speed_mps);
        v->cmd.servo_us = v->cfg.servo_center_us;
    }
    return 1;
}
