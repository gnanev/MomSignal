#include "sound.h"

#include <stdint.h>
#include <string.h>

#include "driver/dac_continuous.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led.h"
#include "nvs.h"

#define SOUND_MAX_VOLUME 10
#define SOUND_DEFAULT_VOLUME 10
#define SOUND_NVS_NAMESPACE "sound"
#define SOUND_NVS_VOLUME_KEY "volume"
#define SOUND_DMA_BUFFER_SIZE 256
#define SOUND_WRITE_BLOCK_SIZE (SOUND_DMA_BUFFER_SIZE * 4)
#define SOUND_WRITE_TIMEOUT_MS 100
#define SOUND_STOP_RAMP_BUFFERS 4

extern const uint8_t embedded_wav_start[]
    asm("_binary_ring_wav_start");
extern const uint8_t embedded_wav_end[]
    asm("_binary_ring_wav_end");

static const char *TAG = "sound";
static dac_continuous_handle_t dac_handle;
static TaskHandle_t playback_task_handle;
static const uint8_t *wav_samples;
static size_t wav_sample_count;
static uint32_t wav_sample_rate;
static volatile bool ringing_enabled;
static volatile uint8_t playback_volume = SOUND_DEFAULT_VOLUME;

static void load_saved_volume(void)
{
    nvs_handle_t nvs_handle;
    esp_err_t result = nvs_open(SOUND_NVS_NAMESPACE, NVS_READONLY,
                                &nvs_handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(TAG, "No saved volume; using default %u/10",
                 SOUND_DEFAULT_VOLUME);
        return;
    }
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Could not open volume storage: %s",
                 esp_err_to_name(result));
        return;
    }

    uint8_t saved_volume;
    result = nvs_get_u8(nvs_handle, SOUND_NVS_VOLUME_KEY, &saved_volume);
    nvs_close(nvs_handle);

    if (result == ESP_OK) {
        if (saved_volume <= SOUND_MAX_VOLUME) {
            playback_volume = saved_volume;
            ESP_LOGI(TAG, "Restored volume %u/10", saved_volume);
        } else {
            ESP_LOGW(TAG, "Ignoring out-of-range saved volume %u",
                     saved_volume);
        }
    } else if (result != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "Ignoring invalid saved volume: %s",
                 esp_err_to_name(result));
    }
}

static void save_volume(uint8_t volume)
{
    nvs_handle_t nvs_handle = 0;
    esp_err_t result = nvs_open(SOUND_NVS_NAMESPACE, NVS_READWRITE,
                                &nvs_handle);
    if (result == ESP_OK) {
        result = nvs_set_u8(nvs_handle, SOUND_NVS_VOLUME_KEY, volume);
    }
    if (result == ESP_OK) {
        result = nvs_commit(nvs_handle);
    }
    if (nvs_handle != 0) {
        nvs_close(nvs_handle);
    }

    if (result != ESP_OK) {
        ESP_LOGE(TAG, "Could not save volume: %s", esp_err_to_name(result));
    }
}

static uint16_t read_u16_le(const uint8_t *data)
{
    return (uint16_t)data[0] | ((uint16_t)data[1] << 8);
}

static uint32_t read_u32_le(const uint8_t *data)
{
    return (uint32_t)data[0] |
           ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) |
           ((uint32_t)data[3] << 24);
}

static bool load_embedded_wav(void)
{
    const uint8_t *end = embedded_wav_end;
    if ((size_t)(end - embedded_wav_start) < 12 ||
        memcmp(embedded_wav_start, "RIFF", 4) != 0 ||
        memcmp(embedded_wav_start + 8, "WAVE", 4) != 0) {
        return false;
    }

    const uint8_t *format = NULL;
    size_t format_size = 0;
    const uint8_t *audio_data = NULL;
    size_t audio_size = 0;

    const uint8_t *chunk = embedded_wav_start + 12;
    while ((size_t)(end - chunk) >= 8) {
        uint32_t chunk_size = read_u32_le(chunk + 4);
        const uint8_t *chunk_data = chunk + 8;
        if (chunk_size > (size_t)(end - chunk_data)) {
            return false;
        }

        if (memcmp(chunk, "fmt ", 4) == 0) {
            format = chunk_data;
            format_size = chunk_size;
        } else if (memcmp(chunk, "data", 4) == 0) {
            audio_data = chunk_data;
            audio_size = chunk_size;
        }

        size_t padded_size = chunk_size + (chunk_size & 1U);
        if (padded_size > (size_t)(end - chunk_data)) {
            break;
        }
        chunk = chunk_data + padded_size;
    }

    if (format == NULL || format_size < 16 || audio_data == NULL ||
        read_u16_le(format) != 1 ||
        read_u16_le(format + 2) != 1 ||
        read_u16_le(format + 14) != 8 ||
        audio_size == 0) {
        return false;
    }

    wav_sample_rate = read_u32_le(format + 4);
    if (wav_sample_rate == 0) {
        return false;
    }
    wav_samples = audio_data;
    wav_sample_count = audio_size;
    return true;
}

static void scale_samples(uint8_t *destination, const uint8_t *source,
                          size_t count, uint8_t volume)
{
    if (volume >= SOUND_MAX_VOLUME) {
        memcpy(destination, source, count);
        return;
    }

    for (size_t index = 0; index < count; ++index) {
        int16_t centered = (int16_t)source[index] - 128;
        destination[index] = (uint8_t)(128 +
            (centered * volume) / SOUND_MAX_VOLUME);
    }
}

static void open_dac(void)
{
    const dac_continuous_config_t config = {
        .chan_mask = DAC_CHANNEL_MASK_CH1,
        .desc_num = 4,
        .buf_size = SOUND_DMA_BUFFER_SIZE,
        .freq_hz = wav_sample_rate,
        .offset = 0,
        .clk_src = DAC_DIGI_CLK_SRC_DEFAULT,
        .chan_mode = DAC_CHANNEL_MODE_SIMUL,
    };

    ESP_ERROR_CHECK(dac_continuous_new_channels(&config, &dac_handle));
    ESP_ERROR_CHECK(dac_continuous_enable(dac_handle));
    ESP_LOGI(TAG, "DAC opened");
}

static void close_dac(void)
{
    if (dac_handle == NULL) {
        return;
    }

    ESP_LOGI(TAG, "Closing DAC");
    ESP_ERROR_CHECK(dac_continuous_disable(dac_handle));
    ESP_ERROR_CHECK(dac_continuous_del_channels(dac_handle));
    dac_handle = NULL;
    ESP_LOGI(TAG, "DAC closed; GPIO26 released");
}

static bool precharge_dac(uint8_t *buffer)
{
    for (size_t index = 0; index < SOUND_WRITE_BLOCK_SIZE; ++index) {
        buffer[index] = (uint8_t)(
            (128U * (uint32_t)(index + 1U)) / SOUND_WRITE_BLOCK_SIZE);
    }

    esp_err_t result = dac_continuous_write(
        dac_handle, buffer, SOUND_WRITE_BLOCK_SIZE, NULL,
        SOUND_WRITE_TIMEOUT_MS);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "DAC startup precharge failed: %s",
                 esp_err_to_name(result));
        return false;
    }
    return true;
}

static void ramp_dac_to_zero(uint8_t start_value, uint8_t *buffer)
{
    const size_t ramp_samples =
        SOUND_DMA_BUFFER_SIZE * SOUND_STOP_RAMP_BUFFERS;
    bool ramp_queued = true;

    for (size_t chunk = 0; chunk < SOUND_STOP_RAMP_BUFFERS; ++chunk) {
        for (size_t index = 0; index < SOUND_DMA_BUFFER_SIZE; ++index) {
            size_t step = chunk * SOUND_DMA_BUFFER_SIZE + index;
            buffer[index] = (uint8_t)(
                ((uint32_t)start_value * (ramp_samples - step - 1U)) /
                ramp_samples);
        }

        esp_err_t result = dac_continuous_write(
            dac_handle, buffer, SOUND_DMA_BUFFER_SIZE, NULL,
            SOUND_WRITE_TIMEOUT_MS);
        if (result != ESP_OK) {
            ESP_LOGW(TAG, "DAC shutdown ramp stopped: %s",
                     esp_err_to_name(result));
            ramp_queued = false;
            break;
        }
    }

    if (ramp_queued) {
        uint32_t drain_ms =
            (SOUND_DMA_BUFFER_SIZE * (SOUND_STOP_RAMP_BUFFERS + 1U) *
             1000U) / wav_sample_rate + 2U;
        vTaskDelay(pdMS_TO_TICKS(drain_ms));
    }
}

static void playback_task(void *argument)
{
    uint8_t output_buffer[SOUND_WRITE_BLOCK_SIZE];
    uint8_t last_output = 128;

    while (true) {
        while (!ringing_enabled) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        }

        open_dac();
        if (!precharge_dac(output_buffer)) {
            close_dac();
            continue;
        }
        last_output = 128;
        size_t position = 0;

        while (ringing_enabled) {
            uint8_t volume = playback_volume;
            size_t block_offset = 0;
            bool cycle_start = false;

            while (block_offset < sizeof(output_buffer)) {
                if (position == 0) {
                    cycle_start = true;
                }

                size_t source_remaining = wav_sample_count - position;
                size_t block_remaining = sizeof(output_buffer) - block_offset;
                size_t count = source_remaining < block_remaining
                                   ? source_remaining
                                   : block_remaining;
                scale_samples(output_buffer + block_offset,
                              wav_samples + position, count, volume);
                block_offset += count;
                position += count;
                if (position == wav_sample_count) {
                    position = 0;
                }
            }

            last_output = output_buffer[sizeof(output_buffer) - 1];

            esp_err_t write_result = dac_continuous_write(
                dac_handle, output_buffer, sizeof(output_buffer), NULL,
                SOUND_WRITE_TIMEOUT_MS);
            if (write_result == ESP_ERR_TIMEOUT) {
                ESP_LOGW(TAG,
                         "DAC write timed out; retrying without closing DAC");
                continue;
            }
            ESP_ERROR_CHECK(write_result);

            if (cycle_start) {
                led_play_cycle();
            }
        }

        /* Ringing stopped: now shut down the DAC exactly once. */
        ramp_dac_to_zero(last_output, output_buffer);
        ESP_LOGI(TAG, "Closing DAC...");
        close_dac();
        last_output = 128;
    }
}

void sound_init(void)
{
    load_saved_volume();
    ESP_ERROR_CHECK(load_embedded_wav() ? ESP_OK : ESP_ERR_INVALID_ARG);

    BaseType_t task_created = xTaskCreate(playback_task, "sound_playback", 3072,
                                          NULL, 5, &playback_task_handle);
    ESP_ERROR_CHECK(task_created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);

    ESP_LOGI(TAG, "Embedded WAV ready: %lu Hz, %u ms, volume %u/10",
             (unsigned long)wav_sample_rate,
             (unsigned)((wav_sample_count * 1000U) / wav_sample_rate),
             playback_volume);
    ESP_LOGI(TAG, "DAC idle: unallocated; GPIO26 untouched");
}

void sound_set_enabled(bool enabled)
{
    ringing_enabled = enabled;
    if (playback_task_handle != NULL) {
        xTaskNotifyGive(playback_task_handle);
    }
    ESP_LOGI(TAG, "Ringing sound %s", enabled ? "started" : "stopped");
}

void sound_set_volume(uint8_t volume)
{
    if (volume > SOUND_MAX_VOLUME) {
        volume = SOUND_MAX_VOLUME;
    }
    playback_volume = volume;
    save_volume(volume);
    if (playback_task_handle != NULL) {
        xTaskNotifyGive(playback_task_handle);
    }
    ESP_LOGI(TAG, "Volume set to %u/10", volume);
}

uint8_t sound_get_volume(void)
{
    return playback_volume;
}
