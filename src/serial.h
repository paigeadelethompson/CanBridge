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

// Binary framed protocol over UART0 (the CH343 USB-UART port), 115200 8N1.
//
// Frame: 0xCB 0x52 | type (1) | length (2, LE) | payload | checksum
// checksum = XOR of type, length bytes and payload.
//
// Host -> device commands:
//   0x01 SET_GROUP    u8
//   0x02 SET_BITRATE  u32 LE (0 = auto)
//   0x03 SET_CHANNEL  u8 (1..13)
//   0x04 reserved
//   0x05 GET_INFO     -
//   0x06 DUMP         u8 (0/1)
//   0x07 INJECT       CAN frame (14 bytes), u8 scope (0 = local bus only,
//                     1 = also forward over ESP-NOW to every bridge node)
//   0x08 STATS_RESET  -
//   0x09 REBOOT       -
// Device -> host events:
//   0x81 INFO         u8 kind + data (little endian):
//                      1 CONFIG: u8 group, u32 bitrate, u8 channel, u8 mac[6]
//                      3 STATS:  9 x u32 counters (local_rx, radio_tx, radio_rx,
//                                can_tx, dropped_local, dropped_radio, tx_fail,
//                                dedupe, send_fail), u8 can state,
//                                u32 tx errors, u32 rx errors, u32 bus errors
//   0x82 ACK          u8 command, u8 status (0 = ok)
//   0x83 ERR          text
//   0x84 CAN          u8 direction, u32 uptime ms, u8 origin mac[6], CAN frame (14 bytes)
//                     origin mac is all zero for frames from the local bus,
//                     otherwise the node that bridged the frame in
//   0x85 LOG          text
//
// CAN frame encoding (14 bytes): u32 id LE, u8 flags (bit0 extended, bit1 RTR),
// u8 dlc, u8 data[8].

#define SERIAL_CMD_SET_GROUP 0x01
#define SERIAL_CMD_SET_BITRATE 0x02
#define SERIAL_CMD_SET_CHANNEL 0x03
#define SERIAL_CMD_GET_INFO 0x05
#define SERIAL_CMD_DUMP 0x06
#define SERIAL_CMD_INJECT 0x07
#define SERIAL_CMD_STATS_RESET 0x08
#define SERIAL_CMD_REBOOT 0x09

#define SERIAL_INJECT_SCOPE_LOCAL 0
#define SERIAL_INJECT_SCOPE_ALL 1

#define SERIAL_EVT_INFO 0x81
#define SERIAL_EVT_ACK 0x82
#define SERIAL_EVT_ERR 0x83
#define SERIAL_EVT_CAN 0x84
#define SERIAL_EVT_LOG 0x85

#define SERIAL_INFO_CONFIG 1
#define SERIAL_INFO_STATS 3

#define SERIAL_CAN_DIR_LOCAL 0
#define SERIAL_CAN_DIR_RADIO 1

esp_err_t serial_init(void);
void serial_start(void);

// Queue a CAN frame event for the host (non-blocking, dropped when full).
// origin is the bridging node's MAC for radio frames, NULL for local frames.
void serial_event_can(uint8_t dir, const uint8_t origin[6], const twai_message_t *msg);
