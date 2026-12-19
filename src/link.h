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

#define LINK_PROTO_VERSION 1
#define LINK_MAX_BATCH 16

typedef void (*link_rx_cb_t)(const uint8_t origin[6], uint16_t seq, const twai_message_t *msgs,
                             uint8_t count);

esp_err_t link_init(void);
esp_err_t link_send_frames(const twai_message_t *msgs, uint8_t count);
void link_set_rx_callback(link_rx_cb_t cb);
esp_err_t link_set_channel(uint8_t channel);
uint8_t link_get_channel(void);
esp_err_t link_set_group(uint8_t group);
uint8_t link_get_group(void);
