/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

#include "serial.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "bridge.h"
#include "can.h"
#include "config.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "link.h"

#define SERIAL_MAGIC0 0xCB
#define SERIAL_MAGIC1 0x52
#define SERIAL_MAX_PAYLOAD 256
#define SERIAL_TX_RING 8192
#define SERIAL_RX_CHUNK 128

static uint8_t s_tx_ring[SERIAL_TX_RING];
static size_t s_tx_head;
static size_t s_tx_tail;
static portMUX_TYPE s_tx_lock = portMUX_INITIALIZER_UNLOCKED;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static bool tx_ring_write(const uint8_t *data, size_t len)
{
    bool ok = false;
    portENTER_CRITICAL_ISR(&s_tx_lock);
    size_t used = (s_tx_head + SERIAL_TX_RING - s_tx_tail) % SERIAL_TX_RING;
    if (SERIAL_TX_RING - used - 1 >= len) {
        for (size_t i = 0; i < len; i++) {
            s_tx_ring[s_tx_head] = data[i];
            s_tx_head = (s_tx_head + 1) % SERIAL_TX_RING;
        }
        ok = true;
    }
    portEXIT_CRITICAL_ISR(&s_tx_lock);
    return ok;
}

static void send_frame(uint8_t type, const void *payload, size_t len)
{
    if (len > SERIAL_MAX_PAYLOAD) {
        return;
    }
    uint8_t buf[5 + SERIAL_MAX_PAYLOAD + 1];
    buf[0] = SERIAL_MAGIC0;
    buf[1] = SERIAL_MAGIC1;
    buf[2] = type;
    buf[3] = len & 0xFF;
    buf[4] = (len >> 8) & 0xFF;
    uint8_t checksum = type ^ buf[3] ^ buf[4];
    if (len && payload) {
        memcpy(&buf[5], payload, len);
        const uint8_t *p = payload;
        for (size_t i = 0; i < len; i++) {
            checksum ^= p[i];
        }
    }
    buf[5 + len] = checksum;
    tx_ring_write(buf, 5 + len + 1);
}

static void send_ack(uint8_t command, uint8_t status)
{
    uint8_t payload[2] = {command, status};
    send_frame(SERIAL_EVT_ACK, payload, sizeof(payload));
}

static void send_err_text(const char *text)
{
    send_frame(SERIAL_EVT_ERR, text, strlen(text));
}

static void encode_can(const twai_message_t *msg, uint8_t out[14])
{
    out[0] = msg->identifier & 0xFF;
    out[1] = (msg->identifier >> 8) & 0xFF;
    out[2] = (msg->identifier >> 16) & 0xFF;
    out[3] = (msg->identifier >> 24) & 0xFF;
    out[4] = (msg->extd ? 0x01 : 0) | (msg->rtr ? 0x02 : 0);
    out[5] = msg->data_length_code > 8 ? 8 : msg->data_length_code;
    memcpy(&out[6], msg->data, 8);
}

static void decode_can(const uint8_t in[14], twai_message_t *msg)
{
    memset(msg, 0, sizeof(*msg));
    msg->identifier = (uint32_t)in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16) |
                      ((uint32_t)in[3] << 24);
    msg->extd = in[4] & 0x01;
    msg->rtr = in[4] & 0x02;
    msg->data_length_code = in[5] > 8 ? 8 : in[5];
    memcpy(msg->data, &in[6], msg->data_length_code);
}

void serial_event_can(uint8_t dir, const uint8_t origin[6], const twai_message_t *msg)
{
    uint8_t payload[11 + 14];
    payload[0] = dir;
    uint32_t ms = now_ms();
    payload[1] = ms & 0xFF;
    payload[2] = (ms >> 8) & 0xFF;
    payload[3] = (ms >> 16) & 0xFF;
    payload[4] = (ms >> 24) & 0xFF;
    if (origin) {
        memcpy(&payload[5], origin, 6);
    } else {
        memset(&payload[5], 0, 6);
    }
    encode_can(msg, &payload[11]);
    send_frame(SERIAL_EVT_CAN, payload, sizeof(payload));
}

static int log_vprintf(const char *fmt, va_list args)
{
    char buf[160];
    int n = vsnprintf(buf, sizeof(buf), fmt, args);
    if (n > 0) {
        size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
        send_frame(SERIAL_EVT_LOG, buf, len);
    }
    return n;
}

static void send_info(void)
{
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);

    char text[768];
    int n = snprintf(text, sizeof(text),
                     "name=%s\n"
                     "group=%u\n"
                     "bitrate=%" PRIu32 "\n"
                     "channel=%u\n"
                     "mac=%02x:%02x:%02x:%02x:%02x:%02x\n"
                     "peers=%" PRIu32 "\n",
                     g_config.name, link_get_group(), can_get_bitrate(), link_get_channel(), mac[0],
                     mac[1], mac[2], mac[3], mac[4], mac[5], link_peer_count());

    link_peer_t peers[LINK_MAX_PEERS];
    int peer_count = link_get_peers(peers, LINK_MAX_PEERS);
    for (int i = 0; i < peer_count && n < (int)sizeof(text) - 96; i++) {
        n += snprintf(text + n, sizeof(text) - n,
                      "peer=%02x:%02x:%02x:%02x:%02x:%02x name=%s age_ms=%" PRIu32
                      " frames=%" PRIu32 "\n",
                      peers[i].mac[0], peers[i].mac[1], peers[i].mac[2], peers[i].mac[3],
                      peers[i].mac[4], peers[i].mac[5], peers[i].name[0] ? peers[i].name : "-",
                      peers[i].last_seen_ms, peers[i].frames);
    }

    bridge_stats_t st;
    bridge_get_stats(&st);
    if (n < (int)sizeof(text) - 200) {
        n += snprintf(text + n, sizeof(text) - n,
                      "stats=local_rx:%" PRIu32 " radio_tx:%" PRIu32 " radio_rx:%" PRIu32
                      " can_tx:%" PRIu32 " dropped_local:%" PRIu32 " dropped_radio:%" PRIu32
                      " tx_fail:%" PRIu32 " dedupe:%" PRIu32 " send_fail:%" PRIu32 "\n",
                      st.local_rx, st.radio_tx, st.radio_rx, st.can_tx, st.dropped_local,
                      st.dropped_radio, st.tx_fail, st.dedupe, st.send_fail);
    }

    twai_status_info_t can;
    can_get_status(&can);
    if (n < (int)sizeof(text) - 96) {
        snprintf(text + n, sizeof(text) - n,
                 "can_state=%d tx_err=%" PRIu32 " rx_err=%" PRIu32 " bus_err=%" PRIu32 "\n",
                 (int)can.state, can.tx_error_counter, can.rx_error_counter, can.bus_error_count);
    }

    send_frame(SERIAL_EVT_INFO, text, strlen(text));
}

static void handle_command(uint8_t type, const uint8_t *payload, uint16_t len)
{
    switch (type) {
    case SERIAL_CMD_SET_GROUP: {
        if (len < 1) {
            send_ack(type, 1);
            return;
        }
        g_config.group = payload[0];
        link_set_group(payload[0]);
        config_save();
        send_ack(type, 0);
        break;
    }
    case SERIAL_CMD_SET_BITRATE: {
        if (len < 4) {
            send_ack(type, 1);
            return;
        }
        uint32_t bitrate = (uint32_t)payload[0] | ((uint32_t)payload[1] << 8) |
                           ((uint32_t)payload[2] << 16) | ((uint32_t)payload[3] << 24);
        esp_err_t err = can_restart(bitrate);
        if (err == ESP_OK) {
            g_config.bitrate = bitrate;
            config_save();
        } else {
            send_err_text(esp_err_to_name(err));
        }
        send_ack(type, err == ESP_OK ? 0 : 1);
        break;
    }
    case SERIAL_CMD_SET_CHANNEL: {
        if (len < 1) {
            send_ack(type, 1);
            return;
        }
        esp_err_t err = link_set_channel(payload[0]);
        if (err == ESP_OK) {
            g_config.channel = payload[0];
            config_save();
        } else {
            send_err_text(esp_err_to_name(err));
        }
        send_ack(type, err == ESP_OK ? 0 : 1);
        break;
    }
    case SERIAL_CMD_SET_NAME: {
        size_t n = len < sizeof(g_config.name) - 1 ? len : sizeof(g_config.name) - 1;
        memcpy(g_config.name, payload, n);
        g_config.name[n] = '\0';
        link_set_name(g_config.name);
        config_save();
        send_ack(type, 0);
        break;
    }
    case SERIAL_CMD_GET_INFO:
        send_info();
        break;
    case SERIAL_CMD_DUMP:
        if (len < 1) {
            send_ack(type, 1);
            return;
        }
        bridge_set_dump(payload[0] != 0);
        send_ack(type, 0);
        break;
    case SERIAL_CMD_INJECT: {
        if (len < 14) {
            send_ack(type, 1);
            return;
        }
        twai_message_t msg;
        decode_can(payload, &msg);
        bool ok = can_transmit(&msg, 10);
        send_ack(type, ok ? 0 : 1);
        break;
    }
    case SERIAL_CMD_STATS_RESET:
        bridge_reset_stats();
        send_ack(type, 0);
        break;
    case SERIAL_CMD_REBOOT:
        send_ack(type, 0);
        vTaskDelay(pdMS_TO_TICKS(50));
        esp_restart();
        break;
    default:
        send_ack(type, 1);
        break;
    }
}

static void serial_task(void *arg)
{
    uint8_t buf[SERIAL_MAX_PAYLOAD + 8];
    size_t buf_len = 0;
    uint8_t chunk[SERIAL_RX_CHUNK];

    while (true) {
        int n = uart_read_bytes(UART_NUM_0, chunk, sizeof(chunk), pdMS_TO_TICKS(20));
        if (n > 0) {
            if (buf_len + n > sizeof(buf)) {
                buf_len = 0; // overflow: resync
            }
            memcpy(buf + buf_len, chunk, n);
            buf_len += n;
        }

        size_t pos = 0;
        while (buf_len - pos >= 5) {
            if (buf[pos] != SERIAL_MAGIC0 || buf[pos + 1] != SERIAL_MAGIC1) {
                pos++;
                continue;
            }
            uint16_t len = (uint16_t)buf[pos + 3] | ((uint16_t)buf[pos + 4] << 8);
            if (len > SERIAL_MAX_PAYLOAD) {
                pos++;
                continue;
            }
            if (buf_len - pos < (size_t)(5 + len + 1)) {
                break;
            }
            uint8_t checksum = buf[pos + 2] ^ buf[pos + 3] ^ buf[pos + 4];
            for (size_t i = 0; i < len; i++) {
                checksum ^= buf[pos + 5 + i];
            }
            if (checksum != buf[pos + 5 + len]) {
                pos++;
                continue;
            }
            handle_command(buf[pos + 2], &buf[pos + 5], len);
            pos += 5 + len + 1;
        }

        if (pos > 0) {
            memmove(buf, buf + pos, buf_len - pos);
            buf_len -= pos;
        }
    }
}

static void serial_tx_task(void *arg)
{
    uint8_t chunk[256];
    while (true) {
        size_t n = 0;
        portENTER_CRITICAL(&s_tx_lock);
        size_t avail = (s_tx_head + SERIAL_TX_RING - s_tx_tail) % SERIAL_TX_RING;
        n = avail < sizeof(chunk) ? avail : sizeof(chunk);
        for (size_t i = 0; i < n; i++) {
            chunk[i] = s_tx_ring[s_tx_tail];
            s_tx_tail = (s_tx_tail + 1) % SERIAL_TX_RING;
        }
        portEXIT_CRITICAL(&s_tx_lock);

        if (n) {
            uart_write_bytes(UART_NUM_0, chunk, n);
        } else {
            vTaskDelay(pdMS_TO_TICKS(2));
        }
    }
}

esp_err_t serial_init(void)
{
    uart_config_t cfg = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t err = uart_driver_install(UART_NUM_0, 4096, 4096, 0, NULL, 0);
    if (err != ESP_OK) {
        return err;
    }
    err = uart_param_config(UART_NUM_0, &cfg);
    if (err != ESP_OK) {
        return err;
    }
    uart_set_pin(UART_NUM_0, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE,
                 UART_PIN_NO_CHANGE);

    esp_log_set_vprintf(log_vprintf);
    return ESP_OK;
}

void serial_start(void)
{
    xTaskCreatePinnedToCore(serial_task, "serial_rx", 4096, NULL, 8, NULL, 0);
    xTaskCreatePinnedToCore(serial_tx_task, "serial_tx", 4096, NULL, 7, NULL, 0);
}
