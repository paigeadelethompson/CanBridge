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

typedef struct {
    // Legacy aggregate counters (serial INFO kind 3, unchanged layout).
    uint32_t local_rx;
    uint32_t radio_tx;
    uint32_t radio_rx;
    uint32_t can_tx;
    uint32_t dropped_local;
    uint32_t dropped_radio;
    uint32_t tx_fail;
    uint32_t dedupe;
    uint32_t send_fail;
    // Per-bus / per-route (serial INFO kind 4).
    uint32_t bus_rx[CAN_MAX_BUSES];
    uint32_t bus_tx[CAN_MAX_BUSES];
    uint32_t bus_drop[CAN_MAX_BUSES];    // egress queue drop-oldest evictions + flush
    uint32_t gateway_fwd[CAN_MAX_BUSES]; // frames forwarded FROM this bus to the other
    uint32_t radio_fwd[CAN_MAX_BUSES];   // frames forwarded FROM this bus to radio
    uint32_t suppressed;                 // egress-suppression echo drops
} bridge_stats_t;

esp_err_t bridge_init(void);
void bridge_local_can_rx(uint8_t bus, const can_frame_t *frame, void *arg);
// group/src_bus come from the link v2 header; src_bus is informational
// (origin node's bus), routing uses group only.
void bridge_radio_rx(const uint8_t origin[6], uint16_t seq, uint8_t group, uint8_t src_bus,
                     const can_frame_t *frames, uint8_t count);
// Inject with explicit destination mask (CAN_DEST_*). Returns false if no
// destination accepted the frame.
bool bridge_inject(const can_frame_t *frame, uint32_t dest_mask);
// Drop queued frames for one bus egress (bitrate change / bus-off flush).
void bridge_flush_bus(uint8_t bus);
// Re-read groups/gateway/enabled from g_config after a config change.
void bridge_reload_config(void);
void bridge_get_stats(bridge_stats_t *out);
void bridge_reset_stats(void);
void bridge_set_dump(bool on, uint8_t mask); // mask bit0 busA, bit1 busB, bit2 radio
bool bridge_get_dump(void);
uint8_t bridge_get_dump_mask(void);
