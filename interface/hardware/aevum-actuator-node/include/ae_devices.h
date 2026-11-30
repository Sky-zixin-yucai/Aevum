#ifndef AE_DEVICES_H
#define AE_DEVICES_H

#include <stdint.h>
#include "ae_hal.h"

struct ae_motor {
    const struct ae_hal *hal;
    int pin_fwd;
    int pin_rev;
    int16_t permille;
};

struct ae_servo {
    const struct ae_hal *hal;
    int pin;
    int center_us;
    int pulse_us;
};

struct ae_encoder {
    const struct ae_hal *hal;
    int index;
    int32_t last;
    int32_t total;
};

void ae_motor_init(struct ae_motor *m, const struct ae_hal *hal, int pin_fwd, int pin_rev);
void ae_motor_set(struct ae_motor *m, int16_t permille);
void ae_motor_stop(struct ae_motor *m);

void ae_servo_init(struct ae_servo *s, const struct ae_hal *hal, int pin, int center_us);
void ae_servo_set(struct ae_servo *s, int pulse_us);

void ae_encoder_init(struct ae_encoder *e, const struct ae_hal *hal, int index);
int32_t ae_encoder_read(struct ae_encoder *e);

#endif
