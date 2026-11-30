#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "ae_node.h"
#include "ae_link.h"
#include "host_port.h"

static int make_path(uint8_t *out, int cap, int state, int fault,
                     float speed, float kappa, uint32_t tick)
{
    int32_t v[13];
    v[0] = (int32_t)tick;
    v[1] = 1; /* LINE */
    v[2] = state;
    v[3] = fault;
    v[4] = 0; v[5] = 0; v[6] = 0; v[7] = 0;
    v[8] = 65536; v[9] = 0;
    v[10] = (int32_t)(kappa * 65536.0f);
    v[11] = (int32_t)(speed * 65536.0f);
    v[12] = 0;
    return ae_link_build_frame(0x05, v, 13, out, cap);
}

static int make_ack(uint8_t *out, int cap, int cmd, int result, int state, int fault)
{
    int32_t v[4] = { cmd, result, state, fault };
    return ae_link_build_frame(0x07, v, 4, out, cap);
}

static void init_front(struct ae_node *node)
{
    struct ae_vehicle_config vc = {
        AE_VEHICLE_FRONT_STEER, 0.25f, 0.19f, 0.6f, 25.0f, 1500, 11.11f
    };
    struct ae_node_config nc = { 250 };
    struct ae_node_pins pins = { 0, 1, 5, 6, 7, 10, 0, 1 };
    ae_node_init(node, &host_hal, &vc, &nc, &pins);
}

static void feed_frame(struct ae_node *node, const uint8_t *buf, int n, uint32_t now)
{
    int i;
    for (i = 0; i < n; i++) ae_node_feed(node, &buf[i], 1, now);
}

static void test_link(void)
{
    struct ae_link link;
    struct ae_frame frame;
    uint8_t buf[80];
    int n = make_path(buf, sizeof(buf), 1, 0, 0.3f, 0.5f, 42);
    int i, got = 0;
    ae_link_init(&link);
    for (i = 0; i < n; i++) {
        int rc = ae_link_feed(&link, buf[i], &frame);
        if (rc == 1) {
            got = 1;
            assert(frame.type == 0x05 && frame.count == 13);
            assert(frame.value[2] == 1 && frame.value[3] == 0);
        }
    }
    assert(got == 1);
    buf[n - 1] ^= 0xFF;
    ae_link_init(&link);
    for (i = 0; i < n; i++) ae_link_feed(&link, buf[i], &frame);
    assert(link.crc_errors == 1);
}

static void test_front(void)
{
    struct ae_node node;
    uint8_t buf[80];
    int n;
    host_port_reset();
    init_front(&node);
    ae_node_send_query(&node);
    assert(strcmp(host_uart_text(), "?") == 0);

    n = make_path(buf, sizeof(buf), 1, 0, 0.3f, 0.5f, 10);
    feed_frame(&node, buf, n, 10);
    ae_node_tick(&node, 10);
    assert(node.out.active == 1);
    assert(node.out.motor_a_permille >= 495 && node.out.motor_a_permille <= 505);
    assert(node.out.motor_b_permille >= 495 && node.out.motor_b_permille <= 505);
    assert(node.out.servo_us >= 1550 && node.out.servo_us <= 1610);
    assert(host_level(7) == 1);
    assert(host_pwm(0) >= 495 && host_pwm(0) <= 505 && host_pwm(1) == 0);

    n = make_path(buf, sizeof(buf), 3, 1, 0.3f, 0.5f, 20);
    feed_frame(&node, buf, n, 20);
    ae_node_tick(&node, 20);
    assert(node.out.active == 0);
    assert(node.out.motor_a_permille == 0);
    assert(node.out.servo_us == 1500);
    assert(host_level(7) == 0);
}

static void test_timeout(void)
{
    struct ae_node node;
    uint8_t buf[80];
    int n;
    host_port_reset();
    init_front(&node);
    n = make_path(buf, sizeof(buf), 1, 0, 0.3f, 0.5f, 100);
    feed_frame(&node, buf, n, 100);
    ae_node_tick(&node, 100);
    assert(node.out.active == 1);
    ae_node_tick(&node, 400);
    assert(node.out.active == 0);
    assert(host_pwm(0) == 0);
    assert(host_level(7) == 0);
}

static void test_ack_reject(void)
{
    struct ae_node node;
    uint8_t path[80], ack[40];
    int n, m;
    host_port_reset();
    init_front(&node);
    n = make_path(path, sizeof(path), 1, 0, 0.3f, 0.5f, 0);
    feed_frame(&node, path, n, 0);
    ae_node_tick(&node, 0);
    assert(node.out.active == 1);

    m = make_ack(ack, sizeof(ack), 5, 1, 3, 1);
    feed_frame(&node, ack, m, 0);
    ae_node_tick(&node, 0);
    assert(node.out.active == 0);
    assert(node.out.rejects == 1);
    assert(host_pwm(0) == 0);
}

static void test_estop(void)
{
    struct ae_node node;
    uint8_t buf[80];
    int n;
    host_port_reset();
    init_front(&node);
    host_set_estop(1);
    ae_node_tick(&node, 0);
    assert(node.out.estop == 1);
    assert(host_level(7) == 0);

    host_set_estop(0);
    n = make_path(buf, sizeof(buf), 1, 0, 0.3f, 0.5f, 10);
    feed_frame(&node, buf, n, 10);
    ae_node_tick(&node, 10);
    assert(node.out.active == 0);
}

static void test_diff(void)
{
    struct ae_node node;
    struct ae_vehicle_config vc = {
        AE_VEHICLE_DIFF, 0.25f, 0.28f, 0.6f, 25.0f, 1500, 11.11f
    };
    struct ae_node_config nc = { 250 };
    struct ae_node_pins pins = { 0, 1, 5, 6, 7, 10, 0, 1 };
    uint8_t buf[80];
    int n;
    host_port_reset();
    ae_node_init(&node, &host_hal, &vc, &nc, &pins);
    n = make_path(buf, sizeof(buf), 1, 0, 0.3f, 0.5f, 0);
    feed_frame(&node, buf, n, 0);
    ae_node_tick(&node, 0);
    assert(node.out.active == 1);
    assert(node.out.servo_us == 1500);
    assert(node.out.motor_a_permille < node.out.motor_b_permille);
}

int main(void)
{
    test_link();
    test_front();
    test_timeout();
    test_ack_reject();
    test_estop();
    test_diff();
    puts("ae_node host tests: OK");
    return 0;
}
