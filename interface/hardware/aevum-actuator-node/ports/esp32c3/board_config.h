#ifndef AE_BOARD_ESP32C3_H
#define AE_BOARD_ESP32C3_H

/*
 * ESP32-C3 SuperMini 参考引脚表。只在这个 port 里出现引脚号；
 * 内核与 src/ 下的协议/车辆组件不依赖这些宏。
 *
 * 约束：13 个可用 GPIO 全部用满，GPIO2/8/9 是 strapping。
 * 编码器上电时须为高（10k 上拉到 3V3），否则可能进下载模式。
 */
#define AE_PIN_UART_RX      20
#define AE_PIN_UART_TX      21
#define AE_PIN_MOTOR_A_IN1  0
#define AE_PIN_MOTOR_A_IN2  1
#define AE_PIN_MOTOR_B_IN1  5
#define AE_PIN_MOTOR_B_IN2  6
#define AE_PIN_STBY         7
#define AE_PIN_SERVO        10
#define AE_PIN_ENC_A_A      2
#define AE_PIN_ENC_A_B      3
#define AE_PIN_ENC_B_A      8
#define AE_PIN_ENC_B_B      9
#define AE_PIN_VBAT_ADC     4

#define AE_ENC_INDEX_A      0
#define AE_ENC_INDEX_B      1

#endif
