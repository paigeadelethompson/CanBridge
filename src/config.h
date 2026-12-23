/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "can_frame.h"
#include "esp_err.h"
#include "sdkconfig.h"

typedef struct {
    uint8_t group;    // ESP-NOW group for this bus, 0 = radio off
    uint32_t bitrate; // bit/s, 0 = auto-detect
    bool enabled;
} can_bus_config_t;

typedef struct {
    can_bus_config_t bus[CAN_MAX_BUSES];
    bool gateway;    // forward bus A <-> bus B
    uint8_t channel; // Wi-Fi channel 1..13 (2.4 GHz, one radio)
    // Legacy mirrors of bus A, kept so old code paths / downgrade NVS work.
    uint8_t group;
    uint32_t bitrate;
} bridge_config_t;

extern bridge_config_t g_config;

esp_err_t config_init(void);
esp_err_t config_save(void);
void config_defaults(void);
// Refresh legacy group/bitrate mirrors from bus A.
void config_sync_legacy(void);
