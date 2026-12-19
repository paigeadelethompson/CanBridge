/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

#pragma once

#include <stdint.h>

#include "esp_err.h"

#define CONFIG_NAME_MAX 16

typedef struct {
    uint8_t group;    // bridge group: only nodes with the same group bridge together
    uint32_t bitrate; // CAN bitrate in bit/s, 0 = auto-detect
    uint8_t channel;  // Wi-Fi channel 1..13, 0 = auto
    char name[CONFIG_NAME_MAX];
} bridge_config_t;

extern bridge_config_t g_config;

esp_err_t config_init(void);
esp_err_t config_save(void);
void config_defaults(void);
