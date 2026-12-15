idf_component_register(SRCS "sound.c" "mom_signal.c" "wifi.c" "server.c" "protocol.c" "led.c"
                    INCLUDE_DIRS ""
                    REQUIRES esp_driver_dac esp_driver_gpio esp_driver_ledc esp_event esp_http_server esp_netif esp_wifi json mdns nvs_flash
                    EMBED_FILES "assets/ring.wav")
