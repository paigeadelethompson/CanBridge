idf_component_register(SRCS "main.c" "config.c" "can.c" "link.c" "bridge.c" "route.c"
                            "serial.c" "leds.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES driver esp_driver_twai esp_driver_uart esp_driver_rmt
                                     esp_wifi esp_netif esp_event nvs_flash esp_timer)
