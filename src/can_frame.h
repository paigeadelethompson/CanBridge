/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

// Classic CAN frame, independent of any TWAI driver API. This is the only
// frame representation outside the CAN backend (can.c) and the wire formats.
typedef struct {
    uint32_t id;
    bool extd;
    bool rtr;
    uint8_t dlc; // 0..8
    uint8_t data[8];
} can_frame_t;

// Source / destination identities. Buses are 0 (A) and 1 (B).
#define CAN_SRC_BUS_A 0
#define CAN_SRC_BUS_B 1
#define CAN_SRC_RADIO 0xFF
#define CAN_SRC_INJECT 0xFE

// Destination mask bits returned by route_destinations().
#define CAN_DEST_BUS_A (1u << 0)
#define CAN_DEST_BUS_B (1u << 1)
#define CAN_DEST_RADIO (1u << 2)
#define CAN_DEST_BUS(bus) (1u << (bus))

#define CAN_MAX_BUSES 2
