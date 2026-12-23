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

// CAN backend abstraction. S3/C6 use the legacy handle-based TWAI driver
// (twai_*_v2, controller_id selects the controller); C5 uses the node API
// (esp_twai.h) in classic mode. Nothing outside can.c sees either API.

#define CAN_BUS_COUNT CONFIG_CANBRIDGE_BUS_COUNT

typedef void (*can_rx_cb_t)(uint8_t bus, const can_frame_t *frame, void *arg);

typedef struct {
    uint8_t state; // 0 stopped, 1 running, 2 bus-off, 3 recovering (legacy numbering kept)
    uint32_t tx_error_counter;
    uint32_t rx_error_counter;
    uint32_t bus_error_count;
    uint32_t dropped_rx; // backend RX queue full (node API ISR path)
} can_bus_status_t;

// Init every enabled bus from g_config (bitrate 0 = auto-detect per bus).
esp_err_t can_init_all(void);
// Restart one bus at a new bitrate (0 = auto-detect). Flushes nothing;
// bridge_flush_bus() is the caller's job before/after as appropriate.
esp_err_t can_restart_bus(uint8_t bus, uint32_t bitrate);
void can_set_rx_callback(can_rx_cb_t cb, void *arg);
bool can_transmit_bus(uint8_t bus, const can_frame_t *frame, uint32_t timeout_ms);
uint32_t can_get_bitrate_bus(uint8_t bus);
bool can_bus_enabled(uint8_t bus);
void can_start(void); // RX + monitor tasks, no core pinning (C5/C6 single-core)
void can_get_status_bus(uint8_t bus, can_bus_status_t *out);
