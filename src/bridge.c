/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

#include "bridge.h"

#include <string.h>

#include "can.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "leds.h"
#include "link.h"
#include "serial.h"

static const char *TAG = "bridge";

#define BRIDGE_QUEUE_LEN 128
#define BRIDGE_BATCH_WAIT_MS 1
#define BRIDGE_CONTENT_WINDOW_MS 5
#define ORIGIN_RING_LEN 128
#define CONTENT_RING_LEN 64

typedef struct {
    uint32_t mac_hash;
    uint16_t seq;
} origin_key_t;

typedef struct {
    uint32_t hash;
    uint32_t ts;
} content_key_t;

static QueueHandle_t s_local_q;
static QueueHandle_t s_radio_q;

static bridge_stats_t s_stats;
static origin_key_t s_origin_ring[ORIGIN_RING_LEN];
static int s_origin_idx;
static content_key_t s_content_ring[CONTENT_RING_LEN];
static int s_content_idx;
static portMUX_TYPE s_content_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_dump;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static uint32_t mac_hash(const uint8_t mac[6])
{
    return ((uint32_t)mac[2] << 24) | ((uint32_t)mac[3] << 16) | ((uint32_t)mac[4] << 8) | mac[5];
}

static uint32_t frame_hash(const twai_message_t *msg)
{
    uint32_t h = 2166136261u ^ msg->identifier ^ ((uint32_t)msg->data_length_code << 24);
    h ^= msg->extd ? 1u : 0u;
    h ^= msg->rtr ? 2u : 0u;
    for (int i = 0; i < msg->data_length_code && i < 8; i++) {
        h ^= msg->data[i];
        h *= 16777619u;
    }
    return h;
}

// Exact duplicate detection for radio packets: (origin, seq) is unique.
static bool origin_seen(uint32_t mh, uint16_t seq)
{
    for (int i = 0; i < ORIGIN_RING_LEN; i++) {
        if (s_origin_ring[i].seq == seq && s_origin_ring[i].mac_hash == mh) {
            return true;
        }
    }
    s_origin_ring[s_origin_idx] = (origin_key_t){.mac_hash = mh, .seq = seq};
    s_origin_idx = (s_origin_idx + 1) % ORIGIN_RING_LEN;
    return false;
}

// Short-window duplicate detection for identical frames arriving twice
// (e.g. two bridge nodes on the same bus, or our own frame echoed back).
static bool content_seen(uint32_t hash, uint32_t now)
{
    bool seen = false;
    portENTER_CRITICAL(&s_content_lock);
    for (int i = 0; i < CONTENT_RING_LEN; i++) {
        if (s_content_ring[i].hash == hash &&
            now - s_content_ring[i].ts < BRIDGE_CONTENT_WINDOW_MS) {
            seen = true;
            break;
        }
    }
    if (!seen) {
        s_content_ring[s_content_idx] = (content_key_t){.hash = hash, .ts = now};
        s_content_idx = (s_content_idx + 1) % CONTENT_RING_LEN;
    }
    portEXIT_CRITICAL(&s_content_lock);
    return seen;
}

static void dump_enqueue(uint8_t dir, const uint8_t *origin, const twai_message_t *msg)
{
    if (s_dump) {
        serial_event_can(dir, origin, msg);
    }
}

void bridge_local_can_rx(const twai_message_t *msg, void *arg)
{
    __atomic_fetch_add(&s_stats.local_rx, 1, __ATOMIC_RELAXED);
    content_seen(frame_hash(msg), now_ms());
    leds_signal(LED_ACTIVITY_CAN);

    if (xQueueSend(s_local_q, msg, 0) != pdTRUE) {
        __atomic_fetch_add(&s_stats.dropped_local, 1, __ATOMIC_RELAXED);
    }
    dump_enqueue(SERIAL_CAN_DIR_LOCAL, NULL, msg);
}

void bridge_radio_rx(const uint8_t origin[6], uint16_t seq, const twai_message_t *msgs,
                     uint8_t count)
{
    if (origin_seen(mac_hash(origin), seq)) {
        __atomic_fetch_add(&s_stats.dedupe, 1, __ATOMIC_RELAXED);
        return;
    }

    uint32_t now = now_ms();
    for (int i = 0; i < count; i++) {
        if (content_seen(frame_hash(&msgs[i]), now)) {
            __atomic_fetch_add(&s_stats.dedupe, 1, __ATOMIC_RELAXED);
            continue;
        }
        __atomic_fetch_add(&s_stats.radio_rx, 1, __ATOMIC_RELAXED);
        leds_signal(LED_ACTIVITY_LINK);
        if (xQueueSend(s_radio_q, &msgs[i], 0) != pdTRUE) {
            __atomic_fetch_add(&s_stats.dropped_radio, 1, __ATOMIC_RELAXED);
        }
        dump_enqueue(SERIAL_CAN_DIR_RADIO, origin, &msgs[i]);
    }
}

static void bridge_tx_task(void *arg)
{
    twai_message_t batch[LINK_MAX_BATCH];
    while (true) {
        if (xQueueReceive(s_local_q, &batch[0], portMAX_DELAY) != pdTRUE) {
            continue;
        }
        int n = 1;
        while (n < LINK_MAX_BATCH &&
               xQueueReceive(s_local_q, &batch[n], pdMS_TO_TICKS(BRIDGE_BATCH_WAIT_MS)) == pdTRUE) {
            n++;
        }

        if (link_send_frames(batch, (uint8_t)n) == ESP_OK) {
            __atomic_fetch_add(&s_stats.radio_tx, n, __ATOMIC_RELAXED);
            leds_signal(LED_ACTIVITY_LINK);
        } else {
            __atomic_fetch_add(&s_stats.send_fail, n, __ATOMIC_RELAXED);
        }
    }
}

static void bridge_can_tx_task(void *arg)
{
    twai_message_t msg;
    while (true) {
        if (xQueueReceive(s_radio_q, &msg, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (can_transmit(&msg, 10)) {
            __atomic_fetch_add(&s_stats.can_tx, 1, __ATOMIC_RELAXED);
        } else {
            __atomic_fetch_add(&s_stats.tx_fail, 1, __ATOMIC_RELAXED);
        }
    }
}

void bridge_forward_to_radio(const twai_message_t *msg)
{
    if (xQueueSend(s_local_q, msg, 0) != pdTRUE) {
        __atomic_fetch_add(&s_stats.dropped_local, 1, __ATOMIC_RELAXED);
        return;
    }
    leds_signal(LED_ACTIVITY_LINK);
}

esp_err_t bridge_init(void)
{
    s_local_q = xQueueCreate(BRIDGE_QUEUE_LEN, sizeof(twai_message_t));
    s_radio_q = xQueueCreate(BRIDGE_QUEUE_LEN, sizeof(twai_message_t));
    if (!s_local_q || !s_radio_q) {
        return ESP_ERR_NO_MEM;
    }

    xTaskCreatePinnedToCore(bridge_tx_task, "bridge_tx", 4096, NULL, 9, NULL, 1);
    xTaskCreatePinnedToCore(bridge_can_tx_task, "bridge_can", 4096, NULL, 9, NULL, 1);
    ESP_LOGI(TAG, "bridge core ready");
    return ESP_OK;
}

void bridge_get_stats(bridge_stats_t *out)
{
    out->local_rx = __atomic_load_n(&s_stats.local_rx, __ATOMIC_RELAXED);
    out->radio_tx = __atomic_load_n(&s_stats.radio_tx, __ATOMIC_RELAXED);
    out->radio_rx = __atomic_load_n(&s_stats.radio_rx, __ATOMIC_RELAXED);
    out->can_tx = __atomic_load_n(&s_stats.can_tx, __ATOMIC_RELAXED);
    out->dropped_local = __atomic_load_n(&s_stats.dropped_local, __ATOMIC_RELAXED);
    out->dropped_radio = __atomic_load_n(&s_stats.dropped_radio, __ATOMIC_RELAXED);
    out->tx_fail = __atomic_load_n(&s_stats.tx_fail, __ATOMIC_RELAXED);
    out->dedupe = __atomic_load_n(&s_stats.dedupe, __ATOMIC_RELAXED);
    out->send_fail = __atomic_load_n(&s_stats.send_fail, __ATOMIC_RELAXED);
}

void bridge_reset_stats(void)
{
    memset(&s_stats, 0, sizeof(s_stats));
}

void bridge_set_dump(bool on)
{
    s_dump = on;
}

bool bridge_get_dump(void)
{
    return s_dump;
}
