#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    WIFI_CONNECTION_DISCONNECTED,
    WIFI_CONNECTION_CONNECTING,
    WIFI_CONNECTION_CONNECTED,
} wifi_connection_state_t;

/** Initialize Wi-Fi and start connecting to saved credentials, if present. */
void wifi_init(void);

/** Scan for and list all visible access points, returning the result count. */
uint16_t wifi_scan(void);

/** Save and asynchronously connect to a zero-based entry from the latest scan. */
bool wifi_connect(uint16_t network_index, const char *password);

/** Cancel a connection attempt or disconnect the active connection. */
void wifi_disconnect(void);

/** Return the current Wi-Fi connection state. */
wifi_connection_state_t wifi_get_connection_state(void);

/** Copy the connected SSID into the supplied buffer. */
bool wifi_get_connected_ssid(char *ssid, size_t buffer_size);
