/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

#include "link.h"

#include <string.h>

#include "config.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "link";

#define LINK_TYPE_BEACON 0
#define LINK_TYPE_FRAMES 1
#define LINK_BEACON_INTERVAL_MS 500
#define LINK_PEER_TIMEOUT_MS 5000
#define LINK_CHANNEL_SCAN_MS 400
#define LINK_CHANNEL_RESCAN_MS 10000

typedef struct __attribute__((packed)) {
    uint8_t magic[4]; // "CBRG"
    uint8_t version;
    uint8_t type;
    uint8_t group;
    uint8_t count;
    uint16_t seq;
    uint8_t origin[6];
} link_hdr_t;

typedef struct __attribute__((packed)) {
    uint32_t id;
    uint8_t flags; // bit0: extended id, bit1: RTR
    uint8_t dlc;
    uint8_t data[8];
} link_entry_t;

static const uint8_t s_bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static uint8_t s_own_mac[6];
static uint8_t s_group;
static uint8_t s_channel;
static char s_name[LINK_NAME_MAX];
static uint16_t s_seq;
static link_rx_cb_t s_rx_cb;
static link_peer_t s_peers[LINK_MAX_PEERS];
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile uint32_t s_tx_ok;
static volatile uint32_t s_tx_err;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void peer_touch(const uint8_t mac[6], const char *name, uint8_t count)
{
    portENTER_CRITICAL(&s_lock);
    link_peer_t *slot = NULL;
    link_peer_t *free_slot = NULL;
    for (int i = 0; i < LINK_MAX_PEERS; i++) {
        if (memcmp(s_peers[i].mac, mac, 6) == 0) {
            slot = &s_peers[i];
            break;
        }
        if (s_peers[i].last_seen_ms == 0 && !free_slot) {
            free_slot = &s_peers[i];
        }
    }
    if (!slot) {
        slot = free_slot;
    }
    if (slot) {
        memcpy(slot->mac, mac, 6);
        slot->last_seen_ms = now_ms() ? now_ms() : 1;
        slot->frames += count;
        if (name && name[0]) {
            strlcpy(slot->name, name, sizeof(slot->name));
        }
    }
    portEXIT_CRITICAL(&s_lock);
}

static void peer_prune(void)
{
    uint32_t now = now_ms();
    portENTER_CRITICAL(&s_lock);
    for (int i = 0; i < LINK_MAX_PEERS; i++) {
        if (s_peers[i].last_seen_ms && now - s_peers[i].last_seen_ms > LINK_PEER_TIMEOUT_MS) {
            memset(&s_peers[i], 0, sizeof(s_peers[i]));
        }
    }
    portEXIT_CRITICAL(&s_lock);
}

uint32_t link_peer_count(void)
{
    uint32_t count = 0;
    uint32_t now = now_ms();
    portENTER_CRITICAL(&s_lock);
    for (int i = 0; i < LINK_MAX_PEERS; i++) {
        if (s_peers[i].last_seen_ms && now - s_peers[i].last_seen_ms <= LINK_PEER_TIMEOUT_MS) {
            count++;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return count;
}

int link_get_peers(link_peer_t *out, int max)
{
    int n = 0;
    uint32_t now = now_ms();
    portENTER_CRITICAL(&s_lock);
    for (int i = 0; i < LINK_MAX_PEERS && n < max; i++) {
        if (s_peers[i].last_seen_ms && now - s_peers[i].last_seen_ms <= LINK_PEER_TIMEOUT_MS) {
            out[n] = s_peers[i];
            out[n].last_seen_ms = now - s_peers[i].last_seen_ms;
            n++;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return n;
}

static void on_send(const esp_now_send_info_t *tx_info, esp_now_send_status_t status)
{
    if (status == ESP_NOW_SEND_SUCCESS) {
        s_tx_ok++;
    } else {
        s_tx_err++;
    }
}

static void on_recv(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (len < (int)sizeof(link_hdr_t)) {
        return;
    }
    const link_hdr_t *hdr = (const link_hdr_t *)data;
    if (hdr->magic[0] != 'C' || hdr->magic[1] != 'B' || hdr->magic[2] != 'R' ||
        hdr->magic[3] != 'G' || hdr->version != LINK_PROTO_VERSION || hdr->group != s_group) {
        return;
    }
    if (memcmp(hdr->origin, s_own_mac, 6) == 0) {
        return;
    }

    if (hdr->type == LINK_TYPE_BEACON) {
        char name[LINK_NAME_MAX] = {0};
        int name_len = len - (int)sizeof(link_hdr_t);
        if (name_len > 0) {
            if (name_len > LINK_NAME_MAX - 1) {
                name_len = LINK_NAME_MAX - 1;
            }
            memcpy(name, data + sizeof(link_hdr_t), name_len);
        }
        peer_touch(hdr->origin, name, 0);
        return;
    }

    if (hdr->type != LINK_TYPE_FRAMES || hdr->count == 0 || hdr->count > LINK_MAX_BATCH) {
        return;
    }
    if (len < (int)(sizeof(link_hdr_t) + hdr->count * sizeof(link_entry_t))) {
        return;
    }

    peer_touch(hdr->origin, NULL, hdr->count);

    twai_message_t msgs[LINK_MAX_BATCH];
    const link_entry_t *entry = (const link_entry_t *)(data + sizeof(link_hdr_t));
    for (int i = 0; i < hdr->count; i++) {
        memset(&msgs[i], 0, sizeof(msgs[i]));
        msgs[i].identifier = entry[i].id;
        msgs[i].extd = entry[i].flags & 0x01;
        msgs[i].rtr = entry[i].flags & 0x02;
        msgs[i].data_length_code = entry[i].dlc > 8 ? 8 : entry[i].dlc;
        memcpy(msgs[i].data, entry[i].data, msgs[i].data_length_code);
    }

    if (s_rx_cb) {
        s_rx_cb(hdr->origin, hdr->seq, msgs, hdr->count);
    }
}

esp_err_t link_send_frames(const twai_message_t *msgs, uint8_t count)
{
    if (count == 0 || count > LINK_MAX_BATCH) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t buf[sizeof(link_hdr_t) + LINK_MAX_BATCH * sizeof(link_entry_t)];
    link_hdr_t *hdr = (link_hdr_t *)buf;
    memcpy(hdr->magic, "CBRG", 4);
    hdr->version = LINK_PROTO_VERSION;
    hdr->type = LINK_TYPE_FRAMES;
    hdr->group = s_group;
    hdr->count = count;
    hdr->seq = ++s_seq;
    memcpy(hdr->origin, s_own_mac, 6);

    link_entry_t *entry = (link_entry_t *)(buf + sizeof(link_hdr_t));
    for (int i = 0; i < count; i++) {
        entry[i].id = msgs[i].identifier;
        entry[i].flags = (msgs[i].extd ? 0x01 : 0) | (msgs[i].rtr ? 0x02 : 0);
        entry[i].dlc = msgs[i].data_length_code;
        memcpy(entry[i].data, msgs[i].data, 8);
    }

    size_t len = sizeof(link_hdr_t) + count * sizeof(link_entry_t);
    return esp_now_send(s_bcast, buf, len) == ESP_OK ? ESP_OK : ESP_FAIL;
}

static void send_beacon(void)
{
    uint8_t buf[sizeof(link_hdr_t) + LINK_NAME_MAX];
    link_hdr_t *hdr = (link_hdr_t *)buf;
    memcpy(hdr->magic, "CBRG", 4);
    hdr->version = LINK_PROTO_VERSION;
    hdr->type = LINK_TYPE_BEACON;
    hdr->group = s_group;
    hdr->count = 0;
    hdr->seq = ++s_seq;
    memcpy(hdr->origin, s_own_mac, 6);

    size_t name_len = strlen(s_name);
    memcpy(buf + sizeof(link_hdr_t), s_name, name_len);
    esp_now_send(s_bcast, buf, sizeof(link_hdr_t) + name_len);
}

static uint8_t scan_channel(void)
{
    ESP_LOGI(TAG, "scanning for peers...");
    for (uint8_t ch = 1; ch <= 13; ch++) {
        esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
        send_beacon();
        int64_t end = esp_timer_get_time() + LINK_CHANNEL_SCAN_MS * 1000;
        while (esp_timer_get_time() < end) {
            if (link_peer_count() > 0) {
                ESP_LOGI(TAG, "found peers on channel %u", ch);
                return ch;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
    ESP_LOGI(TAG, "no peers found, staying on channel 1");
    return 1;
}

static void beacon_task(void *arg)
{
    uint32_t last_rescan = now_ms();
    while (true) {
        peer_prune();
        send_beacon();

        if (s_channel == 0 && link_peer_count() == 0 &&
            now_ms() - last_rescan > LINK_CHANNEL_RESCAN_MS) {
            uint8_t ch = scan_channel();
            esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
            last_rescan = now_ms();
        }

        vTaskDelay(pdMS_TO_TICKS(LINK_BEACON_INTERVAL_MS));
    }
}

esp_err_t link_init(void)
{
    s_group = g_config.group;
    s_channel = g_config.channel;
    strlcpy(s_name, g_config.name, sizeof(s_name));
    esp_read_mac(s_own_mac, ESP_MAC_WIFI_STA);

    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        return err;
    }
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_wifi_set_mode(WIFI_MODE_STA);
    err = esp_wifi_start();
    if (err != ESP_OK) {
        return err;
    }
    esp_wifi_set_ps(WIFI_PS_NONE);
    esp_wifi_set_channel(s_channel ? s_channel : 1, WIFI_SECOND_CHAN_NONE);

    err = esp_now_init();
    if (err != ESP_OK) {
        return err;
    }
    esp_now_register_send_cb(on_send);
    esp_now_register_recv_cb(on_recv);

    esp_now_peer_info_t peer = {
        .channel = 0,
        .ifidx = WIFI_IF_STA,
        .encrypt = false,
    };
    memcpy(peer.peer_addr, s_bcast, 6);
    err = esp_now_add_peer(&peer);
    if (err != ESP_OK) {
        return err;
    }

    if (s_channel == 0) {
        uint8_t ch = scan_channel();
        esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
    } else {
        ESP_LOGI(TAG, "using channel %u", s_channel);
    }
    return ESP_OK;
}

void link_start(void)
{
    xTaskCreatePinnedToCore(beacon_task, "link_beacon", 4096, NULL, 3, NULL, 0);
}

void link_set_rx_callback(link_rx_cb_t cb)
{
    s_rx_cb = cb;
}

esp_err_t link_set_channel(uint8_t channel)
{
    if (channel > 13) {
        return ESP_ERR_INVALID_ARG;
    }
    s_channel = channel;
    return esp_wifi_set_channel(channel ? channel : 1, WIFI_SECOND_CHAN_NONE);
}

uint8_t link_get_channel(void)
{
    uint8_t ch = 0;
    wifi_second_chan_t second;
    if (esp_wifi_get_channel(&ch, &second) != ESP_OK) {
        return s_channel;
    }
    return ch;
}

esp_err_t link_set_group(uint8_t group)
{
    s_group = group;
    return ESP_OK;
}

uint8_t link_get_group(void)
{
    return s_group;
}

void link_set_name(const char *name)
{
    strlcpy(s_name, name, sizeof(s_name));
}
