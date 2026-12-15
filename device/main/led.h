#pragma once

#include <stdbool.h>

/** Initializes the GPIO 25 LED output in the off state. */
void led_init(void);

/** Selects disconnected blinking until Wi-Fi has an IP address. */
void led_set_wifi_connected(bool connected);

/** Arms or stops the LED pattern. */
void led_set_blinking(bool blinking);

/** Starts one cycle of ten 100 ms ON / 100 ms OFF periods when armed. */
void led_play_cycle(void);
