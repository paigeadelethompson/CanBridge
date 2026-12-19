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

// Transceiver wiring: CAN TX -> transceiver CTX/TXD, CAN RX <- transceiver CRX/RXD
#define CAN_TX_GPIO 4
#define CAN_RX_GPIO 5

typedef void (*can_rx_cb_t)(const twai_message_t *msg, void *arg);

// bitrate == 0: auto-detect
esp_err_t can_init(uint32_t bitrate);
esp_err_t can_restart(uint32_t bitrate);
void can_set_rx_callback(can_rx_cb_t cb, void *arg);
bool can_transmit(const twai_message_t *msg, uint32_t timeout_ms);
uint32_t can_get_bitrate(void);
void can_start(void);
void can_get_status(twai_status_info_t *out);
