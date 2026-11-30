#ifndef AE_HAL_H
#define AE_HAL_H

#include <stdint.h>

/*
 * 板级端口只实现这一组函数。内核、协议、车辆映射都不包含引脚号、
 * PWM 频率或舵机脉宽常量；换板子时只替换这个结构。
 */
struct ae_hal {
    void (*uart_write)(const uint8_t *data, uint32_t len);
    int  (*uart_read)(uint8_t *data, uint32_t cap); /* 返回读到的字节数，0 表示没有 */
    void (*gpio_write)(int pin, int level);
    void (*pwm_write)(int pin, int permille);       /* 0..1000，0 为低电平 */
    void (*servo_write)(int pin, int pulse_us);     /* 500..2500us */
    int  (*encoder_read)(int index);                /* 有符号计数；调用方做差分 */
    int  (*adc_read)(int pin);                      /* 原始 ADC 计数 */
    uint32_t (*now_ms)(void);
    int  (*estop_asserted)(void);                   /* 硬件急停反馈，可选 */
};

#endif
