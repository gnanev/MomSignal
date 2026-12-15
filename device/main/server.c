#include "server.h"

#include <stdlib.h>
#include <string.h>

#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "mdns.h"
#include "protocol.h"
#include "wifi.h"

#define SERVER_PORT 80
#define MAX_WEBSOCKET_MESSAGE_SIZE 1024

static const char *TAG = "server";
static httpd_handle_t http_server;
static int websocket_socket = -1;

static void client_connection_closed(httpd_handle_t server, int socket)
{
    if (socket == websocket_socket) {
        websocket_socket = -1;
        protocol_reset_phone_state();
        ESP_LOGI(TAG, "WebSocket client disconnected");
    }
}

static esp_err_t send_json(httpd_req_t *request, const char *json)
{
    if (json == NULL) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Could not create response");
    }

    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, json);
}

static esp_err_t status_handler(httpd_req_t *request)
{
    char *json = protocol_create_status_json();
    esp_err_t result = send_json(request, json);
    protocol_free(json);
    return result;
}

static esp_err_t websocket_handler(httpd_req_t *request)
{
    if (request->method == HTTP_GET) {
        websocket_socket = httpd_req_to_sockfd(request);
        ESP_LOGI(TAG, "WebSocket client connected");
        return ESP_OK;
    }

    httpd_ws_frame_t frame = {0};
    esp_err_t result = httpd_ws_recv_frame(request, &frame, 0);
    if (result != ESP_OK) {
        return result;
    }

    if (frame.type != HTTPD_WS_TYPE_TEXT) {
        ESP_LOGW(TAG, "Ignoring non-text WebSocket frame");
        return ESP_OK;
    }
    if (frame.len > MAX_WEBSOCKET_MESSAGE_SIZE) {
        ESP_LOGW(TAG, "WebSocket message is too large: %u bytes", (unsigned)frame.len);
        return ESP_ERR_INVALID_SIZE;
    }

    char *payload = calloc(frame.len + 1, 1);
    if (payload == NULL) {
        return ESP_ERR_NO_MEM;
    }

    frame.payload = (uint8_t *)payload;
    result = httpd_ws_recv_frame(request, &frame, frame.len);
    if (result != ESP_OK) {
        free(payload);
        return result;
    }

    char *response = protocol_handle_message(payload, frame.len);
    free(payload);
    if (response == NULL) {
        return ESP_ERR_NO_MEM;
    }

    httpd_ws_frame_t response_frame = {
        .type = HTTPD_WS_TYPE_TEXT,
        .payload = (uint8_t *)response,
        .len = strlen(response),
    };
    result = httpd_ws_send_frame(request, &response_frame);
    protocol_free(response);
    return result;
}

static esp_err_t start_http_server(void)
{
    if (http_server != NULL) {
        return ESP_OK;
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = SERVER_PORT;
    config.max_open_sockets = 4;
    config.lru_purge_enable = true;
    config.stack_size = 6144;
    config.close_fn = client_connection_closed;

    esp_err_t result = httpd_start(&http_server, &config);
    if (result != ESP_OK) {
        http_server = NULL;
        ESP_LOGE(TAG, "Could not start HTTP server: %s", esp_err_to_name(result));
        return result;
    }

    const httpd_uri_t status_uri = {
        .uri = "/api/v1/status",
        .method = HTTP_GET,
        .handler = status_handler,
    };
    const httpd_uri_t websocket_uri = {
        .uri = "/ws",
        .method = HTTP_GET,
        .handler = websocket_handler,
        .is_websocket = true,
    };

    result = httpd_register_uri_handler(http_server, &status_uri);
    if (result == ESP_OK) {
        result = httpd_register_uri_handler(http_server, &websocket_uri);
    }
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "Could not register server endpoints: %s", esp_err_to_name(result));
        httpd_stop(http_server);
        http_server = NULL;
        return result;
    }

    ESP_LOGI(TAG, "Server ready: http://momsignal.local:%d/api/v1/status", SERVER_PORT);
    ESP_LOGI(TAG, "WebSocket ready: ws://momsignal.local:%d/ws", SERVER_PORT);
    return ESP_OK;
}

static void stop_http_server(void)
{
    if (http_server == NULL) {
        return;
    }

    httpd_stop(http_server);
    http_server = NULL;
    websocket_socket = -1;
    protocol_reset_phone_state();
    ESP_LOGI(TAG, "Server stopped");
}

static void network_event_handler(void *arg, esp_event_base_t event_base,
                                  int32_t event_id, void *event_data)
{
    if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        start_http_server();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        stop_http_server();
    }
}

void server_init(void)
{
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                               network_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
                                               network_event_handler, NULL));

    esp_err_t result = mdns_init();
    if (result == ESP_OK) {
        ESP_ERROR_CHECK(mdns_hostname_set("momsignal"));
        ESP_ERROR_CHECK(mdns_instance_name_set("MomSignal ESP32"));
        ESP_ERROR_CHECK(mdns_service_add("MomSignal API", "_momsignal", "_tcp",
                                         SERVER_PORT, NULL, 0));
    } else {
        ESP_LOGW(TAG, "mDNS initialization failed: %s", esp_err_to_name(result));
    }

    if (wifi_get_connection_state() == WIFI_CONNECTION_CONNECTED) {
        start_http_server();
    }
}
