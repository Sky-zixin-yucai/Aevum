#include "ae_node.h"
#include "ae_hal_esp32c3.h"
#include "board_config.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static struct ae_node node;

void app_main(void)
{
    struct ae_vehicle_config vehicle = {
        AE_VEHICLE_FRONT_STEER, 0.25f, 0.19f, 0.6f, 25.0f, 1500, 11.11f
    };
    struct ae_node_config cfg = { 250 };
    struct ae_node_pins pins = {
        AE_PIN_MOTOR_A_IN1, AE_PIN_MOTOR_A_IN2,
        AE_PIN_MOTOR_B_IN1, AE_PIN_MOTOR_B_IN2,
        AE_PIN_STBY, AE_PIN_SERVO,
        AE_ENC_INDEX_A, AE_ENC_INDEX_B
    };

    ae_hal_esp32c3_init();
    ae_node_init(&node, ae_hal_esp32c3(), &vehicle, &cfg, &pins);
    ae_node_send_query(&node);

    while (1) {
        uint8_t buf[64];
        int n = ae_hal_esp32c3()->uart_read(buf, sizeof(buf));
        uint32_t now = ae_hal_esp32c3()->now_ms();
        if (n > 0) ae_node_feed(&node, buf, (uint32_t)n, now);
        ae_node_tick(&node, now);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
