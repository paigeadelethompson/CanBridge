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

// Link protocol v2 (flag day: v1 nodes do not interoperate). Header adds
// src_bus + flags to v1; entries are still 14-byte classic frames.
#define LINK_PROTO_VERSION 2
#define LINK_MAX_BATCH 16
#define LINK_FLAG_GATEWAY_FWD 0x01 // reserved: set when a future transit mode forwards

typedef void (*link_rx_cb_t)(const uint8_t origin[6], uint16_t seq, uint8_t group, uint8_t src_bus,
                             const can_frame_t *frames, uint8_t count);

esp_err_t link_init(void);
// group 0 = do not send. src_bus tags the origin bus for dump/pcap identity.
esp_err_t link_send_frames(const can_frame_t *frames, uint8_t count, uint8_t group,
                           uint8_t src_bus);
void link_set_rx_callback(link_rx_cb_t cb);
esp_err_t link_set_channel(uint8_t channel);
uint8_t link_get_channel(void);
