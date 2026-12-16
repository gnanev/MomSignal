/*
 * SPDX-FileCopyrightText: 2010-2022 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led.h"
#include "nvs_flash.h"
#include "server.h"
#include "sound.h"
#include "wifi.h"

static void init_nvs(void)
{
    esp_err_t result = nvs_flash_init();
    if (result == ESP_ERR_NVS_NO_FREE_PAGES ||
        result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        result = nvs_flash_init();
    }
    ESP_ERROR_CHECK(result);
}

static bool read_line(char *buffer, size_t buffer_size, bool echo,
                      bool stop_on_connection_change,
                      wifi_connection_state_t expected_state)
{
    static bool skip_line_feed;
    size_t length = 0;

    while (true) {
        if (stop_on_connection_change &&
            wifi_get_connection_state() != expected_state) {
            buffer[0] = '\0';
            printf("\n");
            return false;
        }

        int character = getchar();
        if (character == EOF) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        if (skip_line_feed && character == '\n') {
            skip_line_feed = false;
            continue;
        }
        skip_line_feed = false;

        if (character == '\r' || character == '\n') {
            skip_line_feed = character == '\r';
            buffer[length] = '\0';
            printf("\n");
            return true;
        }

        if ((character == '\b' || character == 0x7f) && length > 0) {
            --length;
            if (echo) {
                printf("\b \b");
                fflush(stdout);
            }
            continue;
        }

        if (character >= 0x20 && character <= 0x7e && length + 1 < buffer_size) {
            buffer[length++] = (char)character;
            if (echo) {
                putchar(character);
                fflush(stdout);
            }
        }
    }
}

static void connect_to_network(void)
{
    char index_text[8];
    char password[65];

    wifi_disconnect();
    uint16_t network_count = wifi_scan();

    if (network_count == 0) {
        return;
    }

    printf("Network number: ");
    fflush(stdout);
    read_line(index_text, sizeof(index_text), true, false,
              WIFI_CONNECTION_DISCONNECTED);

    char *end;
    long network_number = strtol(index_text, &end, 10);
    if (index_text[0] == '\0' || *end != '\0' ||
        network_number < 1 || network_number > network_count) {
        printf("Invalid network number. Enter a value from 1 to %u.\n", network_count);
        return;
    }

    printf("Password (leave empty for an open network): ");
    fflush(stdout);
    read_line(password, sizeof(password), true, false,
              WIFI_CONNECTION_DISCONNECTED);

    wifi_connect((uint16_t)(network_number - 1), password);
}

static void set_sound_volume(void)
{
    char volume_text[8];
    printf("Volume (0-10, current %u): ", sound_get_volume());
    fflush(stdout);
    read_line(volume_text, sizeof(volume_text), true, false,
              WIFI_CONNECTION_DISCONNECTED);

    char *end;
    long volume = strtol(volume_text, &end, 10);
    if (volume_text[0] == '\0' || *end != '\0' || volume < 0 || volume > 10) {
        printf("Invalid volume. Enter a value from 0 to 10.\n");
        return;
    }

    sound_set_volume((uint8_t)volume);
}

void app_main(void)
{
    char selection[8];
    init_nvs();
    led_init();
    sound_init();
    wifi_init();
    server_init();

    while (true) {
        char connected_ssid[33];
        wifi_connection_state_t connection_state = wifi_get_connection_state();

        printf("\n=== Main menu ===\n");
        if (connection_state == WIFI_CONNECTION_CONNECTED &&
            wifi_get_connected_ssid(connected_ssid, sizeof(connected_ssid))) {
            printf("Status: Connected to %s\n", connected_ssid);
        } else if (connection_state == WIFI_CONNECTION_CONNECTING) {
            printf("Status: Connecting...\n");
        } else {
            printf("Status: Disconnected\n");
        }

        printf("1. Scan\n"
               "2. Connect\n");
        if (connection_state != WIFI_CONNECTION_DISCONNECTED) {
            printf("3. Disconnect\n");
        }
        printf("4. Volume (current: %u/10)\n", sound_get_volume());
        printf("Select an option: ");
        fflush(stdout);

        if (!read_line(selection, sizeof(selection), true, true, connection_state)) {
            continue;
        }

        if (strcmp(selection, "1") == 0) {
            wifi_scan();
        } else if (strcmp(selection, "2") == 0) {
            connect_to_network();
        } else if (strcmp(selection, "3") == 0 &&
                   connection_state != WIFI_CONNECTION_DISCONNECTED) {
            wifi_disconnect();
        } else if (strcmp(selection, "4") == 0) {
            set_sound_volume();
        } else {
            printf("Invalid option.\n");
        }
    }
}
