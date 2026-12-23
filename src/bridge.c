/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

#include "bridge.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "can.h"
#include "config.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "leds.h"
#include "link.h"
#include "route.h"
#include "serial.h"

static const char *TAG = "bridge";

#define BRIDGE_BATCH_WAIT_MS 1

typedef struct {
    can_frame_t frame;
    uint8_t src_group; // radio batches: group to send in; local egress: unused
} queued_frame_t;

static QueueHandle_t s_can_tx_q[CAN_MAX_BUSES];
static QueueHandle_t s_radio_q[CAN_MAX_BUSES]; // per source bus, batch-homogeneous

static bridge_stats_t s_stats;
static route_config_t s_route_cfg;
static route_origin_ring_t s_origin_ring;
static route_suppress_t s_suppress;
static portMUX_TYPE s_suppress_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_dump;
static volatile uint8_t s_dump_mask = 0x7;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void bridge_reload_config(void)
{
    s_route_cfg.bus_count = CAN_BUS_COUNT;
    for (int i = 0; i < CAN_MAX_BUSES; i++) {
        s_route_cfg.bus_enabled[i] = i < CAN_BUS_COUNT && g_config.bus[i].enabled;
        s_route_cfg.group[i] = g_config.bus[i].group;
    }
    s_route_cfg.gateway = g_config.gateway;
}

// Drop-oldest enqueue: a bridge should bound latency, not preserve stale
// frames. Evictions are counted per egress.
static bool enqueue_drop_oldest(QueueHandle_t q, const queued_frame_t *item, uint32_t *drop_counter)
{
    if (xQueueSend(q, item, 0) == pdTRUE) {
        return true;
    }
    queued_frame_t evicted;
    if (xQueueReceive(q, &evicted, 0) == pdTRUE) {
        __atomic_fetch_add(drop_counter, 1, __ATOMIC_RELAXED);
        if (xQueueSend(q, item, 0) == pdTRUE) {
            return true;
        }
    }
    __atomic_fetch_add(drop_counter, 1, __ATOMIC_RELAXED);
    return false;
}

// Returns true if this ingress is an echo of a frame we already handled.
static bool suppression_check_and_record(uint32_t hash, uint8_t src_index, uint32_t dest_mask,
                                         uint32_t now)
{
    bool echo;
    portENTER_CRITICAL(&s_suppress_lock);
    echo = route_suppress_match(&s_suppress, hash, src_index, now,
                                CONFIG_CANBRIDGE_SUPPRESS_WINDOW_MS);
    if (!echo) {
        route_suppress_record(&s_suppress, hash, src_index, now);
        for (int i = 0; i < 3; i++) {
            if (dest_mask & (1u << i)) {
                route_suppress_record(&s_suppress, hash, (uint8_t)i, now);
            }
        }
    }
    portEXIT_CRITICAL(&s_suppress_lock);
    return echo;
}

static void dump_event(uint8_t dir, uint8_t bus, const uint8_t *origin, const can_frame_t *frame)
{
    if (!s_dump) {
        return;
    }
    uint8_t bit = dir == SERIAL_CAN_DIR_RADIO ? 0x4 : (uint8_t)(1u << bus);
    if (s_dump_mask & bit) {
        serial_event_can(dir, bus, origin, frame);
    }
}

static void dispatch(const can_frame_t *frame, uint8_t src, uint8_t radio_group,
                     const uint8_t *origin)
{
    uint32_t dest = route_destinations(&s_route_cfg, src, radio_group);
    uint8_t src_index = src == CAN_SRC_RADIO ? 2 : src;
    if (suppression_check_and_record(route_frame_hash(frame), src_index, dest, now_ms())) {
        __atomic_fetch_add(&s_stats.suppressed, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&s_stats.dedupe, 1, __ATOMIC_RELAXED);
        return;
    }
    if (src != CAN_SRC_RADIO) {
        dump_event(SERIAL_CAN_DIR_LOCAL, src, NULL, frame);
    } else {
        dump_event(SERIAL_CAN_DIR_RADIO, CAN_SRC_RADIO, origin, frame);
    }
    queued_frame_t item = {.frame = *frame, .src_group = 0};
    for (int bus = 0; bus < CAN_BUS_COUNT; bus++) {
        if (dest & CAN_DEST_BUS(bus)) {
            if (enqueue_drop_oldest(s_can_tx_q[bus], &item, &s_stats.bus_drop[bus])) {
                if (src != CAN_SRC_RADIO && src != bus) {
                    __atomic_fetch_add(&s_stats.gateway_fwd[src], 1, __ATOMIC_RELAXED);
                }
            } else {
                __atomic_fetch_add(&s_stats.dropped_local, 1, __ATOMIC_RELAXED);
            }
        }
    }
    if (dest & CAN_DEST_RADIO) {
        item.src_group = s_route_cfg.group[src];
        if (enqueue_drop_oldest(s_radio_q[src], &item, &s_stats.dropped_radio)) {
            __atomic_fetch_add(&s_stats.radio_fwd[src], 1, __ATOMIC_RELAXED);
        }
    }
}

void bridge_local_can_rx(uint8_t bus, const can_frame_t *frame, void *arg)
{
    (void)arg;
    if (bus >= CAN_BUS_COUNT) {
        return;
    }
    __atomic_fetch_add(&s_stats.local_rx, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_stats.bus_rx[bus], 1, __ATOMIC_RELAXED);
    leds_signal(bus == 0 ? LED_ACTIVITY_CAN_A : LED_ACTIVITY_CAN_B);
    dispatch(frame, bus, 0, NULL);
}

void bridge_radio_rx(const uint8_t origin[6], uint16_t seq, uint8_t group, uint8_t src_bus,
                     const can_frame_t *frames, uint8_t count)
{
    (void)src_bus; // origin node's bus: dump/pcap identity only, not routing
    if (route_origin_seen(&s_origin_ring, origin, seq)) {
        __atomic_fetch_add(&s_stats.dedupe, 1, __ATOMIC_RELAXED);
        return;
    }
    for (int i = 0; i < count; i++) {
        __atomic_fetch_add(&s_stats.radio_rx, 1, __ATOMIC_RELAXED);
        leds_signal(LED_ACTIVITY_LINK);
        dispatch(&frames[i], CAN_SRC_RADIO, group, origin);
    }
}

bool bridge_inject(const can_frame_t *frame, uint32_t dest_mask)
{
    bool any = false;
    queued_frame_t item = {.frame = *frame, .src_group = 0};
    for (int bus = 0; bus < CAN_BUS_COUNT; bus++) {
        if ((dest_mask & CAN_DEST_BUS(bus)) && s_route_cfg.bus_enabled[bus]) {
            any |= enqueue_drop_oldest(s_can_tx_q[bus], &item, &s_stats.bus_drop[bus]);
        }
    }
    if (dest_mask & CAN_DEST_RADIO) {
        // Radio inject uses bus A's group (legacy --scope all semantics).
        if (s_route_cfg.group[0] != 0) {
            item.src_group = s_route_cfg.group[0];
            any |= enqueue_drop_oldest(s_radio_q[0], &item, &s_stats.dropped_radio);
        }
    }
    if (any) {
        leds_signal(LED_ACTIVITY_LINK);
    }
    return any;
}

void bridge_flush_bus(uint8_t bus)
{
    if (bus >= CAN_MAX_BUSES || !s_can_tx_q[bus]) {
        return;
    }
    queued_frame_t item;
    uint32_t flushed = 0;
    while (xQueueReceive(s_can_tx_q[bus], &item, 0) == pdTRUE) {
        flushed++;
    }
    if (flushed) {
        __atomic_fetch_add(&s_stats.bus_drop[bus], flushed, __ATOMIC_RELAXED);
        ESP_LOGI(TAG, "bus %u: flushed %" PRIu32 " queued frames", bus, flushed);
    }
}

static void bridge_radio_tx_task(void *arg)
{
    (void)arg;
    // One task for both source buses: link_send_frames has a static buffer
    // and a single sequence space, and batches stay homogeneous per bus.
    while (true) {
        bool sent_any = false;
        for (int bus = 0; bus < CAN_BUS_COUNT; bus++) {
            queued_frame_t first;
            if (xQueueReceive(s_radio_q[bus], &first, sent_any ? 0 : pdMS_TO_TICKS(2)) != pdTRUE) {
                continue;
            }
            can_frame_t batch[LINK_MAX_BATCH];
            batch[0] = first.frame;
            int n = 1;
            queued_frame_t item;
            while (n < LINK_MAX_BATCH &&
                   xQueueReceive(s_radio_q[bus], &item, pdMS_TO_TICKS(BRIDGE_BATCH_WAIT_MS)) ==
                       pdTRUE) {
                batch[n++] = item.frame;
            }
            if (link_send_frames(batch, (uint8_t)n, first.src_group, (uint8_t)bus) == ESP_OK) {
                __atomic_fetch_add(&s_stats.radio_tx, n, __ATOMIC_RELAXED);
                leds_signal(LED_ACTIVITY_LINK);
            } else {
                __atomic_fetch_add(&s_stats.send_fail, n, __ATOMIC_RELAXED);
            }
            sent_any = true;
        }
    }
}

static void bridge_can_tx_task(void *arg)
{
    uint8_t bus = (uint8_t)(uintptr_t)arg;
    queued_frame_t item;
    while (true) {
        if (xQueueReceive(s_can_tx_q[bus], &item, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (can_transmit_bus(bus, &item.frame, 10)) {
            __atomic_fetch_add(&s_stats.can_tx, 1, __ATOMIC_RELAXED);
            __atomic_fetch_add(&s_stats.bus_tx[bus], 1, __ATOMIC_RELAXED);
        } else {
            __atomic_fetch_add(&s_stats.tx_fail, 1, __ATOMIC_RELAXED);
        }
    }
}

esp_err_t bridge_init(void)
{
    bridge_reload_config();
    route_origin_ring_init(&s_origin_ring);
    route_suppress_init(&s_suppress);
    for (int bus = 0; bus < CAN_MAX_BUSES; bus++) {
        s_can_tx_q[bus] = xQueueCreate(CONFIG_CANBRIDGE_QUEUE_LEN, sizeof(queued_frame_t));
        s_radio_q[bus] = xQueueCreate(CONFIG_CANBRIDGE_QUEUE_LEN, sizeof(queued_frame_t));
        if (!s_can_tx_q[bus] || !s_radio_q[bus]) {
            return ESP_ERR_NO_MEM;
        }
    }
    // No core pinning: C5/C6 are single-core.
    xTaskCreate(bridge_radio_tx_task, "bridge_tx", 4096, NULL, 9, NULL);
    for (int bus = 0; bus < CAN_BUS_COUNT; bus++) {
        char name[12];
        snprintf(name, sizeof(name), "bridge_c%d", bus);
        xTaskCreate(bridge_can_tx_task, name, 4096, (void *)(uintptr_t)bus, 9, NULL);
    }
    ESP_LOGI(TAG, "bridge core ready: buses=%d gateway=%d", CAN_BUS_COUNT, s_route_cfg.gateway);
    return ESP_OK;
}

void bridge_get_stats(bridge_stats_t *out)
{
#define LOAD(field) out->field = __atomic_load_n(&s_stats.field, __ATOMIC_RELAXED)
    LOAD(local_rx);
    LOAD(radio_tx);
    LOAD(radio_rx);
    LOAD(can_tx);
    LOAD(dropped_local);
    LOAD(dropped_radio);
    LOAD(tx_fail);
    LOAD(dedupe);
    LOAD(send_fail);
    LOAD(suppressed);
#undef LOAD
    for (int i = 0; i < CAN_MAX_BUSES; i++) {
        out->bus_rx[i] = __atomic_load_n(&s_stats.bus_rx[i], __ATOMIC_RELAXED);
        out->bus_tx[i] = __atomic_load_n(&s_stats.bus_tx[i], __ATOMIC_RELAXED);
        out->bus_drop[i] = __atomic_load_n(&s_stats.bus_drop[i], __ATOMIC_RELAXED);
        out->gateway_fwd[i] = __atomic_load_n(&s_stats.gateway_fwd[i], __ATOMIC_RELAXED);
        out->radio_fwd[i] = __atomic_load_n(&s_stats.radio_fwd[i], __ATOMIC_RELAXED);
    }
}

void bridge_reset_stats(void)
{
    memset(&s_stats, 0, sizeof(s_stats));
}

void bridge_set_dump(bool on, uint8_t mask)
{
    s_dump = on;
    s_dump_mask = mask ? mask : 0x7;
}

bool bridge_get_dump(void)
{
    return s_dump;
}

uint8_t bridge_get_dump_mask(void)
{
    return s_dump_mask;
}
