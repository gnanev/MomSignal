#include "protocol.h"

#include <stdbool.h>
#include <string.h>

#include "cJSON.h"
#include "esp_log.h"
#include "led.h"
#include "sound.h"
#include "wifi.h"

#define PROTOCOL_VERSION 1

static const char *TAG = "protocol";
static bool phone_ringing;

static void set_phone_ringing(bool ringing)
{
    phone_ringing = ringing;
    led_set_blinking(ringing);
    sound_set_enabled(ringing);
    ESP_LOGI(TAG, "Phone ringing %s", ringing ? "started" : "stopped");
}

static const char *wifi_state_name(wifi_connection_state_t state)
{
    switch (state) {
    case WIFI_CONNECTION_CONNECTING:
        return "connecting";
    case WIFI_CONNECTION_CONNECTED:
        return "connected";
    case WIFI_CONNECTION_DISCONNECTED:
    default:
        return "disconnected";
    }
}

static cJSON *create_status(void)
{
    char ssid[33] = "";
    wifi_connection_state_t state = wifi_get_connection_state();
    wifi_get_connected_ssid(ssid, sizeof(ssid));

    cJSON *status = cJSON_CreateObject();
    if (status == NULL) {
        return NULL;
    }

    cJSON_AddNumberToObject(status, "protocolVersion", PROTOCOL_VERSION);
    cJSON_AddStringToObject(status, "device", "MomSignal");
    cJSON_AddStringToObject(status, "wifiState", wifi_state_name(state));
    cJSON_AddBoolToObject(status, "phoneRinging", phone_ringing);
    if (state == WIFI_CONNECTION_CONNECTED) {
        cJSON_AddStringToObject(status, "ssid", ssid);
    } else {
        cJSON_AddNullToObject(status, "ssid");
    }
    return status;
}

static cJSON *create_response(const cJSON *id, bool success)
{
    cJSON *response = cJSON_CreateObject();
    if (response == NULL) {
        return NULL;
    }

    cJSON_AddStringToObject(response, "type", "response");
    if (id != NULL) {
        cJSON_AddItemToObject(response, "id", cJSON_Duplicate(id, true));
    } else {
        cJSON_AddNullToObject(response, "id");
    }
    cJSON_AddBoolToObject(response, "success", success);
    return response;
}

static char *print_and_delete(cJSON *document)
{
    if (document == NULL) {
        return NULL;
    }
    char *json = cJSON_PrintUnformatted(document);
    cJSON_Delete(document);
    return json;
}

static char *create_error(const cJSON *id, const char *message)
{
    cJSON *response = create_response(id, false);
    if (response != NULL) {
        cJSON_AddStringToObject(response, "error", message);
    }
    return print_and_delete(response);
}

char *protocol_create_status_json(void)
{
    return print_and_delete(create_status());
}

char *protocol_handle_message(const char *message, size_t length)
{
    if (message == NULL || length == 0) {
        return create_error(NULL, "empty message");
    }

    cJSON *request = cJSON_Parse(message);
    if (request == NULL) {
        return create_error(NULL, "invalid JSON");
    }

    const cJSON *id = cJSON_GetObjectItemCaseSensitive(request, "id");
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(request, "type");
    const cJSON *command = cJSON_GetObjectItemCaseSensitive(request, "command");

    if (!cJSON_IsString(type) || strcmp(type->valuestring, "command") != 0 ||
        !cJSON_IsString(command)) {
        char *error = create_error(id, "expected a command message");
        cJSON_Delete(request);
        return error;
    }

    cJSON *response = create_response(id, true);
    if (response == NULL) {
        cJSON_Delete(request);
        return NULL;
    }

    if (strcmp(command->valuestring, "ping") == 0) {
        cJSON *payload = cJSON_CreateObject();
        cJSON_AddStringToObject(payload, "message", "pong");
        cJSON_AddItemToObject(response, "payload", payload);
    } else if (strcmp(command->valuestring, "get_status") == 0) {
        cJSON *status = create_status();
        if (status == NULL) {
            cJSON_Delete(response);
            cJSON_Delete(request);
            return NULL;
        }
        cJSON_AddItemToObject(response, "payload", status);
    } else if (strcmp(command->valuestring, "phone_ringing_started") == 0 ||
               strcmp(command->valuestring, "phone_ringing_stopped") == 0) {
        set_phone_ringing(strcmp(command->valuestring,
                                 "phone_ringing_started") == 0);
        cJSON *payload = cJSON_CreateObject();
        if (payload == NULL) {
            cJSON_Delete(response);
            cJSON_Delete(request);
            return NULL;
        }
        cJSON_AddBoolToObject(payload, "phoneRinging", phone_ringing);
        cJSON_AddItemToObject(response, "payload", payload);
    } else {
        cJSON_Delete(response);
        char *error = create_error(id, "unknown command");
        cJSON_Delete(request);
        return error;
    }

    cJSON_Delete(request);
    return print_and_delete(response);
}

void protocol_reset_phone_state(void)
{
    if (phone_ringing) {
        set_phone_ringing(false);
    }
}

void protocol_free(char *message)
{
    cJSON_free(message);
}
