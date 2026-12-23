/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

#include "route.h"

#include <string.h>

uint32_t route_destinations(const route_config_t *cfg, uint8_t src, uint8_t radio_group)
{
    uint32_t dest = 0;
    if (src == CAN_SRC_RADIO) {
        if (radio_group == 0) {
            return 0;
        }
        for (int bus = 0; bus < cfg->bus_count && bus < CAN_MAX_BUSES; bus++) {
            if (cfg->bus_enabled[bus] && cfg->group[bus] == radio_group) {
                dest |= CAN_DEST_BUS(bus);
            }
        }
        return dest;
    }
    if (src >= CAN_MAX_BUSES || src >= cfg->bus_count || !cfg->bus_enabled[src]) {
        return 0;
    }
    if (cfg->gateway && cfg->bus_count == 2) {
        int other = 1 - src;
        if (cfg->bus_enabled[other]) {
            dest |= CAN_DEST_BUS(other);
        }
    }
    if (cfg->group[src] != 0) {
        dest |= CAN_DEST_RADIO;
    }
    return dest;
}

uint32_t route_frame_hash(const can_frame_t *frame)
{
    uint32_t h = 2166136261u ^ frame->id ^ ((uint32_t)frame->dlc << 24);
    h ^= frame->extd ? 1u : 0u;
    h ^= frame->rtr ? 2u : 0u;
    for (int i = 0; i < frame->dlc && i < 8; i++) {
        h ^= frame->data[i];
        h *= 16777619u;
    }
    return h;
}

static uint32_t mac_hash(const uint8_t mac[6])
{
    return ((uint32_t)mac[2] << 24) | ((uint32_t)mac[3] << 16) | ((uint32_t)mac[4] << 8) | mac[5];
}

void route_origin_ring_init(route_origin_ring_t *ring)
{
    memset(ring, 0, sizeof(*ring));
    // seq 0 with hash 0 is a valid key; mark slots empty via idx walk in
    // route_origin_seen by starting all seq to 0xFFFF is wrong for seq wrap,
    // so instead callers accept that a first (hash=0,seq=0) packet looks
    // like a duplicate. Origin MACs with zero low 32 bits do not occur in
    // practice (Espressif OUIs are nonzero in mac[2]).
}

bool route_origin_seen(route_origin_ring_t *ring, const uint8_t origin[6], uint16_t seq)
{
    uint32_t mh = mac_hash(origin);
    for (int i = 0; i < ROUTE_ORIGIN_RING_LEN; i++) {
        if (ring->seq[i] == seq && ring->mac_hash[i] == mh) {
            return true;
        }
    }
    ring->mac_hash[ring->idx] = mh;
    ring->seq[ring->idx] = seq;
    ring->idx = (ring->idx + 1) % ROUTE_ORIGIN_RING_LEN;
    return false;
}

void route_suppress_init(route_suppress_t *s)
{
    memset(s, 0, sizeof(*s));
    for (int i = 0; i < ROUTE_SUPPRESS_RING_LEN; i++) {
        s->egress[i] = 0xFF;
    }
}

void route_suppress_record(route_suppress_t *s, uint32_t hash, uint8_t egress, uint32_t now_ms)
{
    s->hash[s->idx] = hash;
    s->egress[s->idx] = egress;
    s->ts_ms[s->idx] = now_ms;
    s->idx = (s->idx + 1) % ROUTE_SUPPRESS_RING_LEN;
}

bool route_suppress_match(route_suppress_t *s, uint32_t hash, uint8_t ingress, uint32_t now_ms,
                          uint32_t window_ms)
{
    for (int i = 0; i < ROUTE_SUPPRESS_RING_LEN; i++) {
        if (s->egress[i] == ingress && s->hash[i] == hash && now_ms - s->ts_ms[i] < window_ms) {
            return true;
        }
    }
    return false;
}
