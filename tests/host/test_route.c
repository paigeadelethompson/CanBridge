/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

// Host tests for the pure routing/dedupe logic (src/route.c) with a fake
// two-node simulation of the bridge dispatch rules. No ESP-IDF required:
//   cmake -S tests/host -B /tmp/cb-host && cmake --build /tmp/cb-host
//   /tmp/cb-host/test_route

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "route.h"

static route_config_t dual(uint8_t ga, uint8_t gb, bool gateway)
{
    route_config_t cfg = {.bus_count = 2, .gateway = gateway};
    cfg.bus_enabled[0] = cfg.bus_enabled[1] = true;
    cfg.group[0] = ga;
    cfg.group[1] = gb;
    return cfg;
}

static void test_routing(void)
{
    route_config_t cfg = dual(1, 2, true);
    // A -> B + radio group A; B -> A + radio group B.
    assert(route_destinations(&cfg, 0, 0) == (CAN_DEST_BUS_B | CAN_DEST_RADIO));
    assert(route_destinations(&cfg, 1, 0) == (CAN_DEST_BUS_A | CAN_DEST_RADIO));
    // Radio group isolation: group 1 reaches A only, group 2 B only,
    // unknown group nowhere, group 0 nowhere. No gateway transit.
    assert(route_destinations(&cfg, CAN_SRC_RADIO, 1) == CAN_DEST_BUS_A);
    assert(route_destinations(&cfg, CAN_SRC_RADIO, 2) == CAN_DEST_BUS_B);
    assert(route_destinations(&cfg, CAN_SRC_RADIO, 9) == 0);
    assert(route_destinations(&cfg, CAN_SRC_RADIO, 0) == 0);

    // Shared group: radio delivers to both buses directly.
    cfg = dual(1, 1, true);
    assert(route_destinations(&cfg, CAN_SRC_RADIO, 1) == (CAN_DEST_BUS_A | CAN_DEST_BUS_B));

    // Gateway off: local frames go to radio only.
    cfg = dual(1, 2, false);
    assert(route_destinations(&cfg, 0, 0) == CAN_DEST_RADIO);

    // Radio off for a bus (group 0): gateway still forwards.
    cfg = dual(0, 2, true);
    assert(route_destinations(&cfg, 0, 0) == CAN_DEST_BUS_B);
    assert(route_destinations(&cfg, CAN_SRC_RADIO, 2) == CAN_DEST_BUS_B);

    // Bus B disabled: no gateway dest, no radio delivery to B.
    cfg = dual(1, 1, true);
    cfg.bus_enabled[1] = false;
    assert(route_destinations(&cfg, 0, 0) == CAN_DEST_RADIO);
    assert(route_destinations(&cfg, CAN_SRC_RADIO, 1) == CAN_DEST_BUS_A);
    assert(route_destinations(&cfg, 1, 0) == 0);

    // Single bus (S3): local -> radio, radio -> bus A. Unchanged legacy.
    route_config_t single = {.bus_count = 1, .gateway = true};
    single.bus_enabled[0] = true;
    single.group[0] = 1;
    assert(route_destinations(&single, 0, 0) == CAN_DEST_RADIO);
    assert(route_destinations(&single, CAN_SRC_RADIO, 1) == CAN_DEST_BUS_A);
    printf("routing ok\n");
}

static void test_origin_dedupe(void)
{
    route_origin_ring_t ring;
    route_origin_ring_init(&ring);
    const uint8_t mac[6] = {0x24, 0x6f, 0x28, 0xaa, 0xbb, 0xcc};
    const uint8_t mac2[6] = {0x24, 0x6f, 0x28, 0xaa, 0xbb, 0xdd};
    assert(!route_origin_seen(&ring, mac, 7));
    assert(route_origin_seen(&ring, mac, 7));   // exact duplicate
    assert(!route_origin_seen(&ring, mac, 8));  // next seq
    assert(!route_origin_seen(&ring, mac2, 7)); // other node, same seq
    printf("origin dedupe ok\n");
}

// Simulate bridge dispatch suppression for one node: returns 1 if the frame
// would be forwarded, 0 if suppressed as an echo.
typedef struct {
    route_suppress_t suppress;
} fake_node_t;

static int fake_dispatch(fake_node_t *node, const route_config_t *cfg, uint8_t src, uint8_t group,
                         const can_frame_t *frame, uint32_t now)
{
    uint32_t dest = route_destinations(cfg, src, group);
    uint8_t src_index = src == CAN_SRC_RADIO ? 2 : src;
    uint32_t hash = route_frame_hash(frame);
    if (route_suppress_match(&node->suppress, hash, src_index, now, 5)) {
        return 0;
    }
    route_suppress_record(&node->suppress, hash, src_index, now);
    for (int i = 0; i < 3; i++) {
        if (dest & (1u << i)) {
            route_suppress_record(&node->suppress, hash, (uint8_t)i, now);
        }
    }
    return 1;
}

static void test_suppression(void)
{
    route_config_t cfg = dual(1, 2, true);
    can_frame_t frame = {.id = 0x123, .dlc = 2, .data = {0xDE, 0xAD}};
    fake_node_t node;
    route_suppress_init(&node.suppress);

    // Frame on A forwards; the copy we put on B coming back in from B
    // (second dual node / tied buses) is suppressed; so is a radio echo
    // re-entering on A inside the window.
    assert(fake_dispatch(&node, &cfg, 0, 0, &frame, 1000) == 1);
    assert(fake_dispatch(&node, &cfg, 1, 0, &frame, 1002) == 0);
    assert(fake_dispatch(&node, &cfg, 0, 0, &frame, 1003) == 0);
    assert(fake_dispatch(&node, &cfg, CAN_SRC_RADIO, 1, &frame, 1004) == 0);
    // After the window it is a new frame again (periodic traffic survives
    // at periods longer than the window).
    assert(fake_dispatch(&node, &cfg, 0, 0, &frame, 1010) == 1);
    // A different frame inside the window is unaffected.
    can_frame_t other = {.id = 0x124, .dlc = 2, .data = {0xDE, 0xAD}};
    assert(fake_dispatch(&node, &cfg, 0, 0, &other, 1011) == 1);
    printf("suppression ok\n");
}

static void test_hash(void)
{
    can_frame_t a = {.id = 0x123, .dlc = 1, .data = {1}};
    can_frame_t b = {.id = 0x123, .dlc = 1, .data = {2}};
    can_frame_t c = {.id = 0x123, .dlc = 1, .extd = true, .data = {1}};
    assert(route_frame_hash(&a) != route_frame_hash(&b));
    assert(route_frame_hash(&a) != route_frame_hash(&c));
    assert(route_frame_hash(&a) == route_frame_hash(&a));
    printf("hash ok\n");
}

int main(void)
{
    test_routing();
    test_origin_dedupe();
    test_suppression();
    test_hash();
    printf("all host tests passed\n");
    return 0;
}
