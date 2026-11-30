#include "ae_devices.h"

#include <stdlib.h>

void ae_motor_init(struct ae_motor *m, const struct ae_hal *hal, int pin_fwd, int pin_rev)
{
    m->hal = hal;
    m->pin_fwd = pin_fwd;
    m->pin_rev = pin_rev;
    m->permille = 0;
    ae_motor_stop(m);
}

void ae_motor_set(struct ae_motor *m, int16_t permille)
{
    int mag;

    if (permille > 1000) permille = 1000;
    if (permille < -1000) permille = -1000;
    m->permille = permille;
    if (!m->hal || !m->hal->pwm_write) return;

    mag = permille < 0 ? -permille : permille;
    if (permille >= 0) {
        m->hal->pwm_write(m->pin_fwd, mag);
        m->hal->pwm_write(m->pin_rev, 0);
    } else {
        m->hal->pwm_write(m->pin_fwd, 0);
        m->hal->pwm_write(m->pin_rev, mag);
    }
}

void ae_motor_stop(struct ae_motor *m)
{
    ae_motor_set(m, 0);
}

void ae_servo_init(struct ae_servo *s, const struct ae_hal *hal, int pin, int center_us)
{
    s->hal = hal;
    s->pin = pin;
    s->center_us = center_us;
    s->pulse_us = center_us;
    ae_servo_set(s, center_us);
}

void ae_servo_set(struct ae_servo *s, int pulse_us)
{
    if (pulse_us < 500) pulse_us = 500;
    if (pulse_us > 2500) pulse_us = 2500;
    s->pulse_us = pulse_us;
    if (s->hal && s->hal->servo_write) s->hal->servo_write(s->pin, pulse_us);
}

void ae_encoder_init(struct ae_encoder *e, const struct ae_hal *hal, int index)
{
    e->hal = hal;
    e->index = index;
    e->last = 0;
    e->total = 0;
}

int32_t ae_encoder_read(struct ae_encoder *e)
{
    int32_t raw;
    int32_t delta;

    if (!e->hal || !e->hal->encoder_read) return 0;
    raw = e->hal->encoder_read(e->index);
    delta = raw - e->last;
    e->last = raw;
    e->total += delta;
    return delta;
}
