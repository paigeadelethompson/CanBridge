/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

#pragma once

#include "esp_err.h"

// WS2812B RGB LED GPIO from Kconfig (-1 = no LED, generic C5/C6 boards).
// S3 Waveshare board: GPIO38.
#include "sdkconfig.h"
#define LED_RGB_GPIO CONFIG_CANBRIDGE_LED_GPIO

typedef enum {
    LED_ACTIVITY_CAN_A = 0, // cyan flash: bus A activity
    LED_ACTIVITY_LINK = 1,  // green flash: ESP-NOW activity
    LED_ACTIVITY_CAN_B = 2, // magenta flash: bus B activity
    LED_ACTIVITY_FAULT = 3, // red: a bus is bus-off
} led_activity_t;

esp_err_t leds_init(void);
void leds_set_rgb(uint8_t r, uint8_t g, uint8_t b);
void leds_boot_animation(void);

// Starts the activity task (boot animation should run first).
void leds_start(void);

// Non-blocking, safe to call from any task: requests an activity flash.
void leds_signal(led_activity_t activity);
