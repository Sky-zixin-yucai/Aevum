#include "host_port.h"

#include <string.h>

static int levels[64];
static int pwm[64];
static int servo[64];
static int32_t encoders[4];
static int adc[64];
static int estop_on;
static uint32_t now_value;
static char uart_text[128];
static uint32_t uart_len;

static void host_uart_write(const uint8_t *data, uint32_t len)
{
    uint32_t i;
    for (i = 0; i < len && uart_len + 1 < sizeof(uart_text); i++)
        uart_text[uart_len++] = (char)data[i];
    uart_text[uart_len] = '\0';
}

static int host_uart_read(uint8_t *data, uint32_t cap)
{
    (void)data;
    (void)cap;
    return 0;
}

static void host_gpio_write(int pin, int level)
{
    if (pin >= 0 && pin < 64) levels[pin] = level;
}

static void host_pwm_write(int pin, int permille)
{
    if (pin >= 0 && pin < 64) pwm[pin] = permille;
}

static void host_servo_write(int pin, int pulse_us)
{
    if (pin >= 0 && pin < 64) servo[pin] = pulse_us;
}

static int host_encoder_read(int index)
{
    return (index >= 0 && index < 4) ? encoders[index] : 0;
}

static int host_adc_read(int pin)
{
    return (pin >= 0 && pin < 64) ? adc[pin] : 0;
}

static uint32_t host_now_ms(void)
{
    return now_value;
}

static int host_estop_asserted(void)
{
    return estop_on;
}

struct ae_hal host_hal = {
    host_uart_write,
    host_uart_read,
    host_gpio_write,
    host_pwm_write,
    host_servo_write,
    host_encoder_read,
    host_adc_read,
    host_now_ms,
    host_estop_asserted
};

void host_port_reset(void)
{
    memset(levels, 0, sizeof(levels));
    memset(pwm, 0, sizeof(pwm));
    memset(servo, 0, sizeof(servo));
    memset(encoders, 0, sizeof(encoders));
    memset(adc, 0, sizeof(adc));
    estop_on = 0;
    now_value = 0;
    uart_len = 0;
    uart_text[0] = '\0';
}

void host_set_encoder(int index, int32_t value)
{
    if (index >= 0 && index < 4) encoders[index] = value;
}

void host_set_estop(int on)
{
    estop_on = on;
}

void host_set_now(uint32_t ms)
{
    now_value = ms;
}

uint32_t host_now(void)
{
    return now_value;
}

int host_pwm(int pin)
{
    return (pin >= 0 && pin < 64) ? pwm[pin] : 0;
}

int host_level(int pin)
{
    return (pin >= 0 && pin < 64) ? levels[pin] : 0;
}

int host_servo(int pin)
{
    return (pin >= 0 && pin < 64) ? servo[pin] : 0;
}

int host_adc(int pin)
{
    return (pin >= 0 && pin < 64) ? adc[pin] : 0;
}

const char *host_uart_text(void)
{
    return uart_text;
}
