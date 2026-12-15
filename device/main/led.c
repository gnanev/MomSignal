#include "led.h"

#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define LED_OUTPUT_GPIO GPIO_NUM_25
#define LED_RING_FREQUENCY_HZ 5
#define LED_DISCONNECTED_FREQUENCY_HZ 1
#define LED_PWM_RESOLUTION LEDC_TIMER_10_BIT
#define LED_PWM_HALF_DUTY (1U << 9)
#define LED_BURST_PERIODS 10
#define LED_BURST_DURATION_MS (LED_BURST_PERIODS * 200)

static const char *TAG = "led";
static TaskHandle_t pattern_task_handle;
static volatile bool pattern_enabled;
static volatile bool wifi_connected;

static void set_led_duty(uint32_t duty)
{
    ESP_ERROR_CHECK(ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty));
    ESP_ERROR_CHECK(ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0));
}

static bool wait_while_enabled(TickType_t duration)
{
    TickType_t start = xTaskGetTickCount();

    while (pattern_enabled && wifi_connected) {
        TickType_t elapsed = xTaskGetTickCount() - start;
        if (elapsed >= duration) {
            return true;
        }
        ulTaskNotifyTake(pdTRUE, duration - elapsed);
    }
    return false;
}

static void led_pattern_task(void *argument)
{
    while (true) {
        if (!wifi_connected) {
            ESP_ERROR_CHECK(ledc_set_freq(
                LEDC_LOW_SPEED_MODE, LEDC_TIMER_0,
                LED_DISCONNECTED_FREQUENCY_HZ));
            set_led_duty(LED_PWM_HALF_DUTY);
            ESP_ERROR_CHECK(ledc_timer_rst(
                LEDC_LOW_SPEED_MODE, LEDC_TIMER_0));
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }

        set_led_duty(0);
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        if (!wifi_connected || !pattern_enabled) {
            set_led_duty(0);
            continue;
        }

        ESP_ERROR_CHECK(ledc_set_freq(
            LEDC_LOW_SPEED_MODE, LEDC_TIMER_0, LED_RING_FREQUENCY_HZ));
        set_led_duty(LED_PWM_HALF_DUTY);
        ESP_ERROR_CHECK(ledc_timer_rst(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0));
        wait_while_enabled(pdMS_TO_TICKS(LED_BURST_DURATION_MS));
        set_led_duty(0);
    }
}

void led_init(void)
{
    const ledc_timer_config_t timer_config = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LED_PWM_RESOLUTION,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = LED_DISCONNECTED_FREQUENCY_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer_config));

    const ledc_channel_config_t channel_config = {
        .gpio_num = LED_OUTPUT_GPIO,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
        .flags.output_invert = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&channel_config));

    BaseType_t task_created = xTaskCreate(led_pattern_task, "led_pattern", 2048,
                                          NULL, 5, &pattern_task_handle);
    ESP_ERROR_CHECK(task_created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);

    ESP_LOGI(TAG, "LED initialized off on GPIO %d", LED_OUTPUT_GPIO);
}

void led_set_wifi_connected(bool connected)
{
    wifi_connected = connected;
    if (pattern_task_handle != NULL) {
        xTaskNotifyGive(pattern_task_handle);
    }
    ESP_LOGI(TAG, "Wi-Fi status LED: %s",
             connected ? "connected" : "disconnected blinking");
}

void led_set_blinking(bool blinking)
{
    pattern_enabled = blinking;
    if (!blinking) {
        set_led_duty(0);
        if (pattern_task_handle != NULL) {
            xTaskNotifyGive(pattern_task_handle);
        }
    }
    ESP_LOGI(TAG, "LED pattern %s", blinking ? "armed" : "stopped");
}

void led_play_cycle(void)
{
    if (pattern_enabled && pattern_task_handle != NULL) {
        xTaskNotifyGive(pattern_task_handle);
    }
}
