/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

#pragma once

#include "esp_err.h"

// On-board WS2812B RGB LED (the red LED next to it is a hard-wired power LED)
#define LED_RGB_GPIO 38

typedef enum {
    LED_ACTIVITY_CAN = 0,  // cyan flash: CAN bus activity
    LED_ACTIVITY_LINK = 1, // green flash: ESP-NOW activity
} led_activity_t;

esp_err_t leds_init(void);
void leds_set_rgb(uint8_t r, uint8_t g, uint8_t b);
void leds_boot_animation(void);

// Starts the activity task (boot animation should run first).
void leds_start(void);

// Non-blocking, safe to call from any task: requests an activity flash.
void leds_signal(led_activity_t activity);
