/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/twai.h"
#include "esp_err.h"

typedef struct {
    uint32_t local_rx; // frames read from the local CAN bus
    uint32_t radio_tx; // frames sent over ESP-NOW
    uint32_t radio_rx; // frames received over ESP-NOW
    uint32_t can_tx;   // frames written to the local CAN bus
    uint32_t dropped_local;
    uint32_t dropped_radio;
    uint32_t tx_fail;
    uint32_t dedupe;
    uint32_t send_fail;
} bridge_stats_t;

esp_err_t bridge_init(void);
void bridge_local_can_rx(const twai_message_t *msg, void *arg);
void bridge_radio_rx(const uint8_t origin[6], uint16_t seq, const twai_message_t *msgs,
                     uint8_t count);
// Put a locally generated frame on the ESP-NOW side as well (inject --scope all).
void bridge_forward_to_radio(const twai_message_t *msg);
void bridge_get_stats(bridge_stats_t *out);
void bridge_reset_stats(void);
void bridge_set_dump(bool on);
bool bridge_get_dump(void);
