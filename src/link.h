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
#define LINK_MAX_PEERS 32
#define LINK_MAX_BATCH 16
#define LINK_NAME_MAX 16

typedef void (*link_rx_cb_t)(const uint8_t origin[6], uint16_t seq, const twai_message_t *msgs,
                             uint8_t count);

typedef struct {
    uint8_t mac[6];
    char name[LINK_NAME_MAX];
    uint32_t last_seen_ms;
    uint32_t frames;
} link_peer_t;

esp_err_t link_init(void);
void link_start(void);
esp_err_t link_send_frames(const twai_message_t *msgs, uint8_t count);
void link_set_rx_callback(link_rx_cb_t cb);
esp_err_t link_set_channel(uint8_t channel);
uint8_t link_get_channel(void);
esp_err_t link_set_group(uint8_t group);
uint8_t link_get_group(void);
void link_set_name(const char *name);
int link_get_peers(link_peer_t *out, int max);
uint32_t link_peer_count(void);
