#include "ae_node.h"

#include <string.h>

static float q16(int32_t v)
{
    return (float)v / 65536.0f;
}

static void clear_output(struct ae_node *node)
{
    node->out.motor_a_permille = 0;
    node->out.motor_b_permille = 0;
    node->out.servo_us = node->servo.center_us;
    node->out.active = 0;
}

void ae_node_init(struct ae_node *node, const struct ae_hal *hal,
                  const struct ae_vehicle_config *vehicle_cfg,
                  const struct ae_node_config *cfg,
                  const struct ae_node_pins *pins)
{
    memset(node, 0, sizeof(*node));
    node->hal = hal;
    node->cfg = *cfg;
    node->pins = *pins;
    ae_link_init(&node->link);
    ae_vehicle_init(&node->vehicle, vehicle_cfg);
    ae_motor_init(&node->motor_a, hal, pins->motor_a_in1, pins->motor_a_in2);
    ae_motor_init(&node->motor_b, hal, pins->motor_b_in1, pins->motor_b_in2);
    ae_servo_init(&node->servo, hal, pins->servo, vehicle_cfg->servo_center_us);
    ae_encoder_init(&node->enc_a, hal, pins->encoder_a);
    ae_encoder_init(&node->enc_b, hal, pins->encoder_b);
    if (hal && hal->gpio_write) hal->gpio_write(pins->stby, 1);
    clear_output(node);
}

void ae_node_stop(struct ae_node *node)
{
    if (node->hal && node->hal->gpio_write) node->hal->gpio_write(node->pins.stby, 0);
    ae_motor_stop(&node->motor_a);
    ae_motor_stop(&node->motor_b);
    ae_servo_set(&node->servo, node->servo.center_us);
    clear_output(node);
}

void ae_node_send_query(struct ae_node *node)
{
    static const uint8_t q = '?';
    if (node->hal && node->hal->uart_write) node->hal->uart_write(&q, 1);
}

static void apply_path(struct ae_node *node, const struct ae_frame *f)
{
    if (f->count != 13) return;
    node->path.tick = (uint32_t)f->value[0];
    node->path.kind = f->value[1];
    node->path.state = f->value[2];
    node->path.fault = f->value[3];
    node->path.s = q16(f->value[4]);
    node->path.t = q16(f->value[5]);
    node->path.x = q16(f->value[6]);
    node->path.z = q16(f->value[7]);
    node->path.dx = q16(f->value[8]);
    node->path.dz = q16(f->value[9]);
    node->path.kappa = q16(f->value[10]);
    node->path.speed = q16(f->value[11]);
    node->path.length = q16(f->value[12]);
    node->have_status = 1;
    node->out.active = (node->path.state == 1 && node->path.fault == 0);
}

static void apply_ack(struct ae_node *node, const struct ae_frame *f)
{
    if (f->count != 4) return;
    if (f->value[1] != 0) {
        node->out.rejects++;
        /* 路径、机体、关节任一拒绝都先停车；CAPS/全量帧不改变安全状态。 */
        if (f->value[0] == 1 || f->value[0] == 2 || f->value[0] == 5)
            node->out.active = 0;
    }
}

static void apply_frame(struct ae_node *node, const struct ae_frame *f)
{
    if (f->type == 0x05) apply_path(node, f);
    else if (f->type == 0x07) apply_ack(node, f);
    /* 0x06 CAPS、0x03 机体状态先只校验帧，不参与执行器安全状态。 */
}

void ae_node_feed(struct ae_node *node, const uint8_t *data, uint32_t len, uint32_t now_ms)
{
    struct ae_frame frame;
    uint32_t i;
    int rc;

    if (!data) return;
    for (i = 0; i < len; i++) {
        rc = ae_link_feed(&node->link, data[i], &frame);
        if (rc == 1) {
            node->out.frames = node->link.frames;
            apply_frame(node, &frame);
            if (frame.type == 0x05 && frame.count == 13)
                node->last_status_ms = now_ms;
        }
    }
}

void ae_node_tick(struct ae_node *node, uint32_t now_ms)
{
    int active;

    ae_encoder_read(&node->enc_a);
    ae_encoder_read(&node->enc_b);
    node->out.encoder_a = node->enc_a.total;
    node->out.encoder_b = node->enc_b.total;

    if (node->estop_latched ||
        (node->hal && node->hal->estop_asserted && node->hal->estop_asserted())) {
        node->estop_latched = 1;
        node->out.estop = 1;
        ae_node_stop(node);
        return;
    }

    if (!node->have_status ||
        (uint32_t)(now_ms - node->last_status_ms) > node->cfg.command_timeout_ms) {
        ae_node_stop(node);
        return;
    }

    if (!node->out.active) {
        ae_node_stop(node);
        return;
    }

    active = ae_vehicle_update(&node->vehicle, &node->path);
    if (!active) {
        ae_node_stop(node);
        return;
    }

    if (node->hal && node->hal->gpio_write) node->hal->gpio_write(node->pins.stby, 1);
    ae_motor_set(&node->motor_a, node->vehicle.cmd.motor_a_permille);
    ae_motor_set(&node->motor_b, node->vehicle.cmd.motor_b_permille);
    ae_servo_set(&node->servo, node->vehicle.cmd.servo_us);
    node->out.motor_a_permille = node->vehicle.cmd.motor_a_permille;
    node->out.motor_b_permille = node->vehicle.cmd.motor_b_permille;
    node->out.servo_us = node->vehicle.cmd.servo_us;
    node->out.active = 1;
}
