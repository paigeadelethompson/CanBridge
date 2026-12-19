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
#include "esp_wifi.h"

static const char *TAG = "link";

#define LINK_TYPE_FRAMES 1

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
static uint16_t s_seq;
static link_rx_cb_t s_rx_cb;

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
    if (hdr->type != LINK_TYPE_FRAMES || hdr->count == 0 || hdr->count > LINK_MAX_BATCH) {
        return;
    }
    if (len < (int)(sizeof(link_hdr_t) + hdr->count * sizeof(link_entry_t))) {
        return;
    }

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

    // Only the bridge task calls this, so a static buffer is safe and stays
    // valid until the asynchronous send completes.
    static uint8_t buf[sizeof(link_hdr_t) + LINK_MAX_BATCH * sizeof(link_entry_t)];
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

esp_err_t link_init(void)
{
    s_group = g_config.group;
    s_channel = g_config.channel ? g_config.channel : 1;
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
    esp_wifi_set_channel(s_channel, WIFI_SECOND_CHAN_NONE);

    err = esp_now_init();
    if (err != ESP_OK) {
        return err;
    }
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

    ESP_LOGI(TAG, "broadcast link on channel %u", s_channel);
    return ESP_OK;
}

void link_set_rx_callback(link_rx_cb_t cb)
{
    s_rx_cb = cb;
}

esp_err_t link_set_channel(uint8_t channel)
{
    if (channel < 1 || channel > 13) {
        return ESP_ERR_INVALID_ARG;
    }
    s_channel = channel;
    return esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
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
