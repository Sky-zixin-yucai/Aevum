#ifndef AE_NODE_H
#define AE_NODE_H

#include <stdint.h>
#include "ae_hal.h"
#include "ae_link.h"
#include "ae_vehicle.h"
#include "ae_devices.h"

struct ae_node_config {
    uint32_t command_timeout_ms;
};

struct ae_node_pins {
    int motor_a_in1;
    int motor_a_in2;
    int motor_b_in1;
    int motor_b_in2;
    int stby;
    int servo;
    int encoder_a;
    int encoder_b;
};

struct ae_node_output {
    int16_t motor_a_permille;
    int16_t motor_b_permille;
    int servo_us;
    int active;
    int estop;
    int32_t encoder_a;
    int32_t encoder_b;
    uint32_t frames;
    uint32_t rejects;
};

struct ae_node {
    const struct ae_hal *hal;
    struct ae_link link;
    struct ae_vehicle vehicle;
    struct ae_motor motor_a;
    struct ae_motor motor_b;
    struct ae_servo servo;
    struct ae_encoder enc_a;
    struct ae_encoder enc_b;
    struct ae_path_state path;
    struct ae_node_config cfg;
    struct ae_node_pins pins;
    struct ae_node_output out;
    uint32_t last_status_ms;
    int have_status;
    int estop_latched;
};

void ae_node_init(struct ae_node *node, const struct ae_hal *hal,
                  const struct ae_vehicle_config *vehicle_cfg,
                  const struct ae_node_config *cfg,
                  const struct ae_node_pins *pins);

void ae_node_feed(struct ae_node *node, const uint8_t *data, uint32_t len, uint32_t now_ms);
void ae_node_tick(struct ae_node *node, uint32_t now_ms);
void ae_node_send_query(struct ae_node *node);
void ae_node_stop(struct ae_node *node);

#endif
