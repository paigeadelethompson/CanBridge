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

// Binary framed protocol over UART0 (the CH343 USB-UART port), 115200 8N1.
//
// Frame: 0xCB 0x52 | type (1) | length (2, LE) | payload | checksum
// checksum = XOR of type, length bytes and payload.
//
// Host -> device commands:
//   0x01 SET_GROUP    u8            (bus A; legacy)
//   0x02 SET_BITRATE  u32 LE        (bus A, 0 = auto; legacy)
//   0x03 SET_CHANNEL  u8 (1..13)
//   0x04 reserved
//   0x05 GET_INFO     -
//   0x06 DUMP         u8 on/off [, u8 mask bit0 busA bit1 busB bit2 radio]
//   0x07 INJECT       CAN frame (14 bytes), u8 scope (0 = bus A only,
//                     1 = bus A + ESP-NOW group A; legacy)
//   0x08 STATS_RESET  -
//   0x09 REBOOT       -
//   0x0A SET_GROUP2   u8 bus, u8 group
//   0x0B SET_BITRATE2 u8 bus, u32 LE bitrate (0 = auto)
//   0x0C SET_GATEWAY  u8 on/off
//   0x0D INJECT2      CAN frame (14 bytes), u8 dest mask
//                     (bit0 bus A, bit1 bus B, bit2 radio group A)
//   0x0E SET_BUS_EN   u8 bus, u8 enabled (takes effect on reboot for bus B
//                     driver install; routing applies immediately)
// Device -> host events:
//   0x81 INFO         u8 kind + data (little endian):
//                      1 CONFIG: u8 groupA, u32 bitrateA, u8 channel, u8 mac[6]
//                      3 STATS:  9 x u32 counters, u8 canA state,
//                                u32 tx errors, u32 rx errors, u32 bus errors
//                      4 BUSES:  u8 bus_count, u8 gateway, then per bus:
//                                u8 group, u32 bitrate, u8 enabled, u8 state,
//                                u32 tx_err, u32 rx_err, u32 bus_err,
//                                u32 rx, u32 tx, u32 drop, u32 gateway_fwd,
//                                u32 radio_fwd; then u32 suppressed
//   0x82 ACK          u8 command, u8 status (0 = ok)
//   0x83 ERR          text
//   0x84 CAN          u8 direction, u32 uptime ms, u8 origin mac[6],
//                     CAN frame (14 bytes), u8 bus (0/1, 0xFF = radio).
//                     Trailing bus byte is length-discriminated: old hosts
//                     reading the first 25 bytes keep working.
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
#define SERIAL_CMD_SET_GROUP2 0x0A
#define SERIAL_CMD_SET_BITRATE2 0x0B
#define SERIAL_CMD_SET_GATEWAY 0x0C
#define SERIAL_CMD_INJECT2 0x0D
#define SERIAL_CMD_SET_BUS_EN 0x0E

#define SERIAL_INJECT_SCOPE_LOCAL 0
#define SERIAL_INJECT_SCOPE_ALL 1

#define SERIAL_EVT_INFO 0x81
#define SERIAL_EVT_ACK 0x82
#define SERIAL_EVT_ERR 0x83
#define SERIAL_EVT_CAN 0x84
#define SERIAL_EVT_LOG 0x85

#define SERIAL_INFO_CONFIG 1
#define SERIAL_INFO_STATS 3
#define SERIAL_INFO_BUSES 4

#define SERIAL_CAN_DIR_LOCAL 0
#define SERIAL_CAN_DIR_RADIO 1

esp_err_t serial_init(void);
void serial_start(void);

// Queue a CAN frame event for the host (non-blocking, dropped when full).
// origin is the bridging node's MAC for radio frames, NULL for local frames.
// bus is 0/1 for local frames, 0xFF for radio frames.
void serial_event_can(uint8_t dir, uint8_t bus, const uint8_t origin[6], const can_frame_t *frame);
