#ifndef AE_VEHICLE_H
#define AE_VEHICLE_H

#include <stdint.h>

enum ae_vehicle_kind {
    AE_VEHICLE_FRONT_STEER = 0, /* 后轴双电机同速，前轮舵机转向 */
    AE_VEHICLE_DIFF = 1         /* 双轮差速，无舵机 */
};

struct ae_vehicle_config {
    int kind;
    float wheelbase_m;
    float track_m;
    float max_speed_mps;
    float max_steer_deg;
    int servo_center_us;
    float servo_us_per_deg;
};

struct ae_path_state {
    uint32_t tick;
    int kind;
    int state;   /* 0 IDLE, 1 RUN, 2 DONE, 3 FAULT */
    int fault;   /* 0 NONE, 1 GEOM, 2 SPEED, 3 TIMEOUT */
    float s;
    float t;
    float x;
    float z;
    float dx;
    float dz;
    float kappa;
    float speed;
    float length;
};

struct ae_vehicle_cmd {
    int16_t motor_a_permille;
    int16_t motor_b_permille;
    int servo_us;
};

struct ae_vehicle {
    struct ae_vehicle_config cfg;
    struct ae_vehicle_cmd cmd;
};

void ae_vehicle_init(struct ae_vehicle *v, const struct ae_vehicle_config *cfg);
void ae_vehicle_center(struct ae_vehicle *v);

/* 返回 1 表示正在跟随，0 表示已停车/居中。 */
int ae_vehicle_update(struct ae_vehicle *v, const struct ae_path_state *path);

#endif
