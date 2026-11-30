#include "ae_hal_esp32c3.h"
#include "board_config.h"

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/uart.h"
#include "driver/pulse_cnt.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_timer.h"

#define AE_MOTOR_PWM_FREQ 20000
#define AE_MOTOR_PWM_BITS LEDC_TIMER_10_BIT
#define AE_SERVO_FREQ 50
#define AE_SERVO_BITS LEDC_TIMER_14_BIT

static const int motor_pins[4] = {
    AE_PIN_MOTOR_A_IN1, AE_PIN_MOTOR_A_IN2,
    AE_PIN_MOTOR_B_IN1, AE_PIN_MOTOR_B_IN2
};
static const ledc_channel_t motor_channels[4] = {
    LEDC_CHANNEL_0, LEDC_CHANNEL_1, LEDC_CHANNEL_2, LEDC_CHANNEL_3
};
static const ledc_channel_t servo_channel = LEDC_CHANNEL_4;

static pcnt_unit_handle_t enc_units[2];
static adc_oneshot_unit_handle_t adc_unit;

static void uart_write_bytes_local(const uint8_t *data, uint32_t len)
{
    uart_write_bytes(UART_NUM_0, (const char *)data, len);
}

static int uart_read_local(uint8_t *data, uint32_t cap)
{
    int n = uart_read_bytes(UART_NUM_0, data, cap, 0);
    return n > 0 ? n : 0;
}

static void gpio_write_local(int pin, int level)
{
    gpio_set_level((gpio_num_t)pin, level ? 1 : 0);
}

static void pwm_write_local(int pin, int permille)
{
    int i;
    uint32_t duty;
    for (i = 0; i < 4; i++) {
        if (pin == motor_pins[i]) {
            duty = (uint32_t)(permille < 0 ? 0 : permille) * 1023u / 1000u;
            ledc_set_duty(LEDC_LOW_SPEED_MODE, motor_channels[i], duty);
            ledc_update_duty(LEDC_LOW_SPEED_MODE, motor_channels[i]);
            return;
        }
    }
}

static void servo_write_local(int pin, int pulse_us)
{
    uint32_t duty;
    if (pin != AE_PIN_SERVO) return;
    duty = (uint32_t)pulse_us * 16383u / 20000u;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, servo_channel, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, servo_channel);
}

static int encoder_read_local(int index)
{
    int16_t count = 0;
    if (index < 0 || index > 1) return 0;
    if (pcnt_unit_get_count(enc_units[index], &count) != ESP_OK) return 0;
    return count;
}

static int adc_read_local(int pin)
{
    int raw = 0;
    if (pin != AE_PIN_VBAT_ADC) return 0;
    if (adc_oneshot_read(adc_unit, ADC_CHANNEL_4, &raw) != ESP_OK) return 0;
    return raw;
}

static uint32_t now_ms_local(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static int estop_local(void)
{
    /* 参考接线把急停做在 VM/STBY 的硬件回路里，固件不额外读 GPIO。 */
    return 0;
}

static const struct ae_hal hal = {
    uart_write_bytes_local,
    uart_read_local,
    gpio_write_local,
    pwm_write_local,
    servo_write_local,
    encoder_read_local,
    adc_read_local,
    now_ms_local,
    estop_local
};

static void init_motor_pwm(void)
{
    int i;
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = AE_MOTOR_PWM_BITS,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = AE_MOTOR_PWM_FREQ,
        .clk_cfg = LEDC_AUTO_CLK
    };
    ledc_timer_config(&timer);
    for (i = 0; i < 4; i++) {
        ledc_channel_config_t ch = {
            .gpio_num = motor_pins[i],
            .speed_mode = LEDC_LOW_SPEED_MODE,
            .channel = motor_channels[i],
            .intr_type = LEDC_INTR_DISABLE,
            .timer_sel = LEDC_TIMER_0,
            .duty = 0,
            .hpoint = 0
        };
        ledc_channel_config(&ch);
    }
}

static void init_servo_pwm(void)
{
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = AE_SERVO_BITS,
        .timer_num = LEDC_TIMER_1,
        .freq_hz = AE_SERVO_FREQ,
        .clk_cfg = LEDC_AUTO_CLK
    };
    ledc_timer_config(&timer);
    ledc_channel_config_t ch = {
        .gpio_num = AE_PIN_SERVO,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = servo_channel,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_1,
        .duty = (uint32_t)1500 * 16383u / 20000u,
        .hpoint = 0
    };
    ledc_channel_config(&ch);
}

static void init_gpio(void)
{
    gpio_config_t out = {
        .pin_bit_mask = 1ULL << AE_PIN_STBY,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&out);
    gpio_set_level(AE_PIN_STBY, 0);
}

static void init_uart(void)
{
    uart_config_t cfg = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT
    };
    uart_driver_install(UART_NUM_0, 256, 256, 0, NULL, 0);
    uart_param_config(UART_NUM_0, &cfg);
    uart_set_pin(UART_NUM_0, AE_PIN_UART_TX, AE_PIN_UART_RX,
                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
}

static void init_pcnt(int index, int pin_a, int pin_b)
{
    pcnt_unit_config_t unit_cfg = {
        .high_limit = 32767,
        .low_limit = -32768
    };
    pcnt_chan_config_t chan_cfg = {
        .edge_gpio_num = pin_a,
        .level_gpio_num = pin_b
    };
    pcnt_channel_handle_t chan = NULL;

    pcnt_new_unit(&unit_cfg, &enc_units[index]);
    pcnt_new_channel(enc_units[index], &chan_cfg, &chan);
    pcnt_channel_set_edge_action(chan, PCNT_CHANNEL_EDGE_ACTION_DECREASE,
                                 PCNT_CHANNEL_EDGE_ACTION_INCREASE);
    pcnt_channel_set_level_action(chan, PCNT_CHANNEL_LEVEL_ACTION_KEEP,
                                  PCNT_CHANNEL_LEVEL_ACTION_INVERSE);
    pcnt_unit_enable(enc_units[index]);
    pcnt_unit_clear_count(enc_units[index]);
    pcnt_unit_start(enc_units[index]);
}

static void init_adc(void)
{
    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = ADC_UNIT_1
    };
    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12
    };
    adc_oneshot_new_unit(&unit_cfg, &adc_unit);
    adc_oneshot_config_channel(adc_unit, ADC_CHANNEL_4, &chan_cfg);
}

void ae_hal_esp32c3_init(void)
{
    init_gpio();
    init_motor_pwm();
    init_servo_pwm();
    init_uart();
    init_pcnt(AE_ENC_INDEX_A, AE_PIN_ENC_A_A, AE_PIN_ENC_A_B);
    init_pcnt(AE_ENC_INDEX_B, AE_PIN_ENC_B_A, AE_PIN_ENC_B_B);
    init_adc();
}

const struct ae_hal *ae_hal_esp32c3(void)
{
    return &hal;
}
