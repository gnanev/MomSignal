#include "wifi.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led.h"
#include "nvs_flash.h"

#define WIFI_MAXIMUM_RETRIES 5

static const char *TAG = "wifi";
static volatile wifi_connection_state_t connection_state = WIFI_CONNECTION_DISCONNECTED;
static volatile bool connection_in_progress;
static int retry_count;
static char connected_ssid[33];
static wifi_ap_record_t *scan_results;
static uint16_t scan_result_count;

static const char *auth_mode_name(wifi_auth_mode_t auth_mode)
{
    switch (auth_mode) {
    case WIFI_AUTH_OPEN:
        return "open";
    case WIFI_AUTH_WEP:
        return "WEP";
    case WIFI_AUTH_WPA_PSK:
        return "WPA";
    case WIFI_AUTH_WPA2_PSK:
        return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK:
        return "WPA/WPA2";
    case WIFI_AUTH_WPA2_ENTERPRISE:
        return "WPA2 Enterprise";
    case WIFI_AUTH_WPA3_PSK:
        return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK:
        return "WPA2/WPA3";
    default:
        return "unknown";
    }
}

static void init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        connection_state = WIFI_CONNECTION_DISCONNECTED;
        connected_ssid[0] = '\0';
        led_set_wifi_connected(false);

        if (connection_in_progress && retry_count < WIFI_MAXIMUM_RETRIES) {
            ++retry_count;
            connection_state = WIFI_CONNECTION_CONNECTING;
            ESP_LOGW(TAG, "Connection failed; retrying (%d/%d)",
                     retry_count, WIFI_MAXIMUM_RETRIES);
            if (esp_wifi_connect() != ESP_OK) {
                connection_in_progress = false;
                connection_state = WIFI_CONNECTION_DISCONNECTED;
            }
        } else if (connection_in_progress) {
            connection_in_progress = false;
            ESP_LOGE(TAG, "Could not connect after %d retries", WIFI_MAXIMUM_RETRIES);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = event_data;
        wifi_ap_record_t access_point = {0};

        if (esp_wifi_sta_get_ap_info(&access_point) == ESP_OK) {
            memcpy(connected_ssid, access_point.ssid, sizeof(access_point.ssid));
            connected_ssid[sizeof(access_point.ssid)] = '\0';
        }

        connection_in_progress = false;
        connection_state = WIFI_CONNECTION_CONNECTED;
        led_set_wifi_connected(true);
        ESP_LOGI(TAG, "Connected to \"%s\"; IP address: " IPSTR,
                 connected_ssid, IP2STR(&event->ip_info.ip));
    }
}

static bool start_connection(const uint8_t *ssid, size_t ssid_length)
{
    retry_count = 0;
    connected_ssid[0] = '\0';
    connection_in_progress = true;
    connection_state = WIFI_CONNECTION_CONNECTING;
    ESP_LOGI(TAG, "Connecting to \"%.*s\"...", (int)ssid_length, ssid);

    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        connection_in_progress = false;
        connection_state = WIFI_CONNECTION_DISCONNECTED;
        ESP_LOGE(TAG, "Could not start connection: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

void wifi_init(void)
{
    led_set_wifi_connected(false);
    init_nvs();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    esp_netif_t *station = esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(station == NULL ? ESP_ERR_NO_MEM : ESP_OK);

    wifi_init_config_t wifi_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi_config));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_FLASH));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
                                               wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                               wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    wifi_config_t saved_config = {0};
    ESP_ERROR_CHECK(esp_wifi_get_config(WIFI_IF_STA, &saved_config));
    size_t saved_ssid_length = strnlen((const char *)saved_config.sta.ssid,
                                       sizeof(saved_config.sta.ssid));
    if (saved_ssid_length > 0) {
        saved_config.sta.bssid_set = false;
        saved_config.sta.channel = 0;
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &saved_config));
        ESP_LOGI(TAG, "Saved Wi-Fi network found");
        start_connection(saved_config.sta.ssid, saved_ssid_length);
    } else {
        ESP_LOGI(TAG, "No saved Wi-Fi network");
    }
}

uint16_t wifi_scan(void)
{
    const wifi_scan_config_t scan_config = {
        .ssid = NULL,
        .bssid = NULL,
        .channel = 0,
        .show_hidden = true,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };

    free(scan_results);
    scan_results = NULL;
    scan_result_count = 0;

    ESP_LOGI(TAG, "Scanning for Wi-Fi networks...");
    esp_err_t err = esp_wifi_scan_start(&scan_config, true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Scan failed: %s", esp_err_to_name(err));
        return 0;
    }

    uint16_t network_count = 0;
    ESP_ERROR_CHECK(esp_wifi_scan_get_ap_num(&network_count));
    if (network_count == 0) {
        ESP_LOGI(TAG, "No Wi-Fi networks found");
        return 0;
    }

    scan_results = calloc(network_count, sizeof(*scan_results));
    if (scan_results == NULL) {
        ESP_LOGE(TAG, "Not enough memory to store %" PRIu16 " scan results", network_count);
        return 0;
    }

    uint16_t records_to_read = network_count;
    err = esp_wifi_scan_get_ap_records(&records_to_read, scan_results);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not read scan results: %s", esp_err_to_name(err));
        free(scan_results);
        scan_results = NULL;
        return 0;
    }

    scan_result_count = records_to_read;
    ESP_LOGI(TAG, "Found %" PRIu16 " Wi-Fi network(s):", records_to_read);
    for (uint16_t i = 0; i < records_to_read; ++i) {
        const wifi_ap_record_t *network = &scan_results[i];
        char ssid[sizeof(network->ssid) + 1];
        memcpy(ssid, network->ssid, sizeof(network->ssid));
        ssid[sizeof(network->ssid)] = '\0';

        ESP_LOGI(TAG,
                 "%2" PRIu16 ". %-32s RSSI: %4d dBm  Channel: %2u  Security: %-15s "
                 "BSSID: %02x:%02x:%02x:%02x:%02x:%02x",
                 i + 1,
                 ssid[0] == '\0' ? "<hidden>" : ssid,
                 network->rssi,
                 network->primary,
                 auth_mode_name(network->authmode),
                 network->bssid[0], network->bssid[1], network->bssid[2],
                 network->bssid[3], network->bssid[4], network->bssid[5]);
    }
    return scan_result_count;
}

bool wifi_connect(uint16_t network_index, const char *password)
{
    if (network_index >= scan_result_count) {
        ESP_LOGE(TAG, "Invalid network index");
        return false;
    }

    const wifi_ap_record_t *network = &scan_results[network_index];
    size_t ssid_length = strnlen((const char *)network->ssid, sizeof(network->ssid));
    size_t password_length = strlen(password);
    if (ssid_length == 0) {
        ESP_LOGE(TAG, "Cannot connect to a network with a hidden SSID");
        return false;
    }
    if (password_length > sizeof(((wifi_config_t *)0)->sta.password)) {
        ESP_LOGE(TAG, "Password is too long");
        return false;
    }

    wifi_config_t wifi_config = {0};
    memcpy(wifi_config.sta.ssid, network->ssid, ssid_length);
    memcpy(wifi_config.sta.password, password, password_length);
    wifi_config.sta.pmf_cfg.capable = true;
    wifi_config.sta.pmf_cfg.required = false;

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not save Wi-Fi credentials: %s", esp_err_to_name(err));
        return false;
    }

    ESP_LOGI(TAG, "Saved network %" PRIu16 " and its password", network_index + 1);
    return start_connection(network->ssid, ssid_length);
}

void wifi_disconnect(void)
{
    bool was_active = connection_state != WIFI_CONNECTION_DISCONNECTED;
    connection_in_progress = false;
    retry_count = 0;

    esp_err_t err = esp_wifi_disconnect();
    if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_CONNECT) {
        ESP_LOGW(TAG, "Disconnect returned: %s", esp_err_to_name(err));
    }

    connection_state = WIFI_CONNECTION_DISCONNECTED;
    connected_ssid[0] = '\0';
    led_set_wifi_connected(false);
    if (was_active) {
        ESP_LOGI(TAG, "Wi-Fi disconnected");
    }
    vTaskDelay(pdMS_TO_TICKS(100));
}

wifi_connection_state_t wifi_get_connection_state(void)
{
    return connection_state;
}

bool wifi_get_connected_ssid(char *ssid, size_t buffer_size)
{
    if (connection_state != WIFI_CONNECTION_CONNECTED ||
        ssid == NULL || buffer_size == 0 || connected_ssid[0] == '\0') {
        return false;
    }

    size_t length = strnlen(connected_ssid, sizeof(connected_ssid));
    if (length >= buffer_size) {
        length = buffer_size - 1;
    }
    memcpy(ssid, connected_ssid, length);
    ssid[length] = '\0';
    return true;
}
