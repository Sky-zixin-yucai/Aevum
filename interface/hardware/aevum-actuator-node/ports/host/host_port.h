#ifndef HOST_PORT_H
#define HOST_PORT_H

#include <stdint.h>
#include "ae_hal.h"

extern struct ae_hal host_hal;

void host_port_reset(void);
void host_set_encoder(int index, int32_t value);
void host_set_estop(int on);
void host_set_now(uint32_t ms);
uint32_t host_now(void);

int host_pwm(int pin);
int host_level(int pin);
int host_servo(int pin);
int host_adc(int pin);
const char *host_uart_text(void);

#endif
