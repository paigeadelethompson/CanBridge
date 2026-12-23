/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

#include <inttypes.h>
#include <stdio.h>

#include "bridge.h"
#include "can.h"
#include "config.h"
#include "esp_log.h"
#include "leds.h"
#include "link.h"
#include "serial.h"

static const char *TAG = "main";

void app_main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);

    ESP_ERROR_CHECK(serial_init());
    ESP_LOGI(TAG, "CAN bridge starting");

    esp_err_t led_err = leds_init();
    if (led_err != ESP_OK) {
        ESP_LOGW(TAG, "LED init failed: %s", esp_err_to_name(led_err));
    }

    ESP_ERROR_CHECK(config_init());
    ESP_ERROR_CHECK(bridge_init());
    ESP_ERROR_CHECK(can_init_all());
    ESP_ERROR_CHECK(link_init());

    can_set_rx_callback(bridge_local_can_rx, NULL);
    link_set_rx_callback(bridge_radio_rx);

    can_start();
    serial_start();

    ESP_LOGI(TAG,
             "ready: buses=%d gateway=%d channel=%u busA bitrate=%" PRIu32 " group=%u "
             "busB bitrate=%" PRIu32 " group=%u",
             CAN_BUS_COUNT, g_config.gateway, link_get_channel(), can_get_bitrate_bus(0),
             g_config.bus[0].group, can_get_bitrate_bus(1), g_config.bus[1].group);

    leds_boot_animation();
    leds_start();
}
