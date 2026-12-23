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

// Pure routing / dedupe logic: no ESP-IDF, no FreeRTOS. Host-tested in
// tests/host. bridge.c owns queues and tasks and calls into here.

typedef struct {
    uint8_t bus_count; // 1 or 2
    bool bus_enabled[CAN_MAX_BUSES];
    uint8_t group[CAN_MAX_BUSES]; // 0 = radio disabled for that bus
    bool gateway;                 // forward bus A <-> bus B locally
} route_config_t;

// Where a frame goes, computed once at ingress. No transitive forwarding:
// a radio frame is delivered only to local buses in its group and is never
// carried across the gateway into the other group (group isolation), and a
// local frame goes to the other bus (gateway) plus its own radio group.
uint32_t route_destinations(const route_config_t *cfg, uint8_t src, uint8_t radio_group);

uint32_t route_frame_hash(const can_frame_t *frame);

// Exact duplicate detection for radio packets: (origin, seq) is unique.
#define ROUTE_ORIGIN_RING_LEN 128
typedef struct {
    uint32_t mac_hash[ROUTE_ORIGIN_RING_LEN];
    uint16_t seq[ROUTE_ORIGIN_RING_LEN];
    int idx;
} route_origin_ring_t;

void route_origin_ring_init(route_origin_ring_t *ring);
// Returns true if already seen (and does not record again); otherwise records.
bool route_origin_seen(route_origin_ring_t *ring, const uint8_t origin[6], uint16_t seq);

// Directional egress suppression. Classic CAN carries no provenance, so when
// two dual-bus nodes bridge the same A/B pair (or A and B are tied together)
// a frame we forwarded onto bus X can be received back from X. Recording
// (hash, egress) on transmit and matching on ingress from that same egress
// inside a short window drops the echo without eating the original.
// Fundamental limit: an identical legitimate periodic frame inside the
// window is also eaten. There is no way to do better on a classic CAN wire.
#define ROUTE_SUPPRESS_RING_LEN 128
typedef struct {
    uint32_t hash[ROUTE_SUPPRESS_RING_LEN];
    uint8_t egress[ROUTE_SUPPRESS_RING_LEN]; // CAN_DEST_* bit value's index: 0,1,2
    uint32_t ts_ms[ROUTE_SUPPRESS_RING_LEN];
    int idx;
} route_suppress_t;

void route_suppress_init(route_suppress_t *s);
void route_suppress_record(route_suppress_t *s, uint32_t hash, uint8_t egress, uint32_t now_ms);
bool route_suppress_match(route_suppress_t *s, uint32_t hash, uint8_t ingress, uint32_t now_ms,
                          uint32_t window_ms);
