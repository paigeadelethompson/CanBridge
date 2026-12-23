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

static void encode_can(const can_frame_t *frame, uint8_t out[14])
{
    out[0] = frame->id & 0xFF;
    out[1] = (frame->id >> 8) & 0xFF;
    out[2] = (frame->id >> 16) & 0xFF;
    out[3] = (frame->id >> 24) & 0xFF;
    out[4] = (frame->extd ? 0x01 : 0) | (frame->rtr ? 0x02 : 0);
    out[5] = frame->dlc > 8 ? 8 : frame->dlc;
    memcpy(&out[6], frame->data, 8);
}

static void decode_can(const uint8_t in[14], can_frame_t *frame)
{
    memset(frame, 0, sizeof(*frame));
    frame->id = (uint32_t)in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16) |
                ((uint32_t)in[3] << 24);
    frame->extd = in[4] & 0x01;
    frame->rtr = in[4] & 0x02;
    frame->dlc = in[5] > 8 ? 8 : in[5];
    memcpy(frame->data, &in[6], frame->dlc);
}

void serial_event_can(uint8_t dir, uint8_t bus, const uint8_t origin[6], const can_frame_t *frame)
{
    uint8_t payload[11 + 14 + 1];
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
    encode_can(frame, &payload[11]);
    payload[25] = bus;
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

static size_t put_u32(uint8_t *out, uint32_t value)
{
    out[0] = value & 0xFF;
    out[1] = (value >> 8) & 0xFF;
    out[2] = (value >> 16) & 0xFF;
    out[3] = (value >> 24) & 0xFF;
    return 4;
}

static void send_info(void)
{
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);

    // Each piece of information is its own event: the payload limit is 256
    // bytes and the peer list has no fixed length.
    uint8_t buf[64];
    size_t n = 0;

    buf[n++] = SERIAL_INFO_CONFIG;
    buf[n++] = g_config.bus[0].group;
    n += put_u32(&buf[n], can_get_bitrate_bus(0));
    buf[n++] = link_get_channel();
    memcpy(&buf[n], mac, 6);
    n += 6;
    send_frame(SERIAL_EVT_INFO, buf, n);

    bridge_stats_t st;
    bridge_get_stats(&st);
    can_bus_status_t can;
    can_get_status_bus(0, &can);

    n = 0;
    buf[n++] = SERIAL_INFO_STATS;
    const uint32_t counters[] = {
        st.local_rx,      st.radio_tx, st.radio_rx, st.can_tx,    st.dropped_local,
        st.dropped_radio, st.tx_fail,  st.dedupe,   st.send_fail,
    };
    for (size_t i = 0; i < sizeof(counters) / sizeof(counters[0]); i++) {
        n += put_u32(&buf[n], counters[i]);
    }
    buf[n++] = can.state;
    n += put_u32(&buf[n], can.tx_error_counter);
    n += put_u32(&buf[n], can.rx_error_counter);
    n += put_u32(&buf[n], can.bus_error_count);
    send_frame(SERIAL_EVT_INFO, buf, n);

    uint8_t bbuf[160];
    n = 0;
    bbuf[n++] = SERIAL_INFO_BUSES;
    bbuf[n++] = CAN_BUS_COUNT;
    bbuf[n++] = g_config.gateway ? 1 : 0;
    for (int bus = 0; bus < CAN_BUS_COUNT; bus++) {
        can_bus_status_t bs;
        can_get_status_bus((uint8_t)bus, &bs);
        bbuf[n++] = g_config.bus[bus].group;
        n += put_u32(&bbuf[n], can_get_bitrate_bus((uint8_t)bus));
        bbuf[n++] = g_config.bus[bus].enabled ? 1 : 0;
        bbuf[n++] = bs.state;
        n += put_u32(&bbuf[n], bs.tx_error_counter);
        n += put_u32(&bbuf[n], bs.rx_error_counter);
        n += put_u32(&bbuf[n], bs.bus_error_count);
        n += put_u32(&bbuf[n], st.bus_rx[bus]);
        n += put_u32(&bbuf[n], st.bus_tx[bus]);
        n += put_u32(&bbuf[n], st.bus_drop[bus]);
        n += put_u32(&bbuf[n], st.gateway_fwd[bus]);
        n += put_u32(&bbuf[n], st.radio_fwd[bus]);
    }
    n += put_u32(&bbuf[n], st.suppressed);
    send_frame(SERIAL_EVT_INFO, bbuf, n);
}

static void handle_command(uint8_t type, const uint8_t *payload, uint16_t len)
{
    switch (type) {
    case SERIAL_CMD_SET_GROUP: {
        if (len < 1) {
            send_ack(type, 1);
            return;
        }
        g_config.bus[0].group = payload[0];
        bridge_reload_config();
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
        bridge_flush_bus(0);
        esp_err_t err = can_restart_bus(0, bitrate);
        if (err == ESP_OK) {
            g_config.bus[0].bitrate = bitrate;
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
    case SERIAL_CMD_GET_INFO:
        send_info();
        break;
    case SERIAL_CMD_DUMP:
        if (len < 1) {
            send_ack(type, 1);
            return;
        }
        bridge_set_dump(payload[0] != 0, len >= 2 ? payload[1] : 0x7);
        send_ack(type, 0);
        break;
    case SERIAL_CMD_INJECT: {
        if (len < 14) {
            send_ack(type, 1);
            return;
        }
        can_frame_t frame;
        decode_can(payload, &frame);
        uint32_t dest = CAN_DEST_BUS_A;
        if (len >= 15 && payload[14] == SERIAL_INJECT_SCOPE_ALL) {
            dest |= CAN_DEST_RADIO;
        }
        bool ok = bridge_inject(&frame, dest);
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
    case SERIAL_CMD_SET_GROUP2: {
        if (len < 2 || payload[0] >= CAN_BUS_COUNT) {
            send_ack(type, 1);
            return;
        }
        g_config.bus[payload[0]].group = payload[1];
        bridge_reload_config();
        config_save();
        send_ack(type, 0);
        break;
    }
    case SERIAL_CMD_SET_BITRATE2: {
        if (len < 5 || payload[0] >= CAN_BUS_COUNT) {
            send_ack(type, 1);
            return;
        }
        uint32_t bitrate = (uint32_t)payload[1] | ((uint32_t)payload[2] << 8) |
                           ((uint32_t)payload[3] << 16) | ((uint32_t)payload[4] << 24);
        bridge_flush_bus(payload[0]);
        esp_err_t err = can_restart_bus(payload[0], bitrate);
        if (err == ESP_OK) {
            g_config.bus[payload[0]].bitrate = bitrate;
            config_save();
        } else {
            send_err_text(esp_err_to_name(err));
        }
        send_ack(type, err == ESP_OK ? 0 : 1);
        break;
    }
    case SERIAL_CMD_SET_GATEWAY: {
        if (len < 1) {
            send_ack(type, 1);
            return;
        }
        g_config.gateway = payload[0] != 0;
        bridge_reload_config();
        config_save();
        send_ack(type, 0);
        break;
    }
    case SERIAL_CMD_INJECT2: {
        if (len < 15) {
            send_ack(type, 1);
            return;
        }
        can_frame_t frame;
        decode_can(payload, &frame);
        bool ok = bridge_inject(&frame, payload[14] & 0x7);
        send_ack(type, ok ? 0 : 1);
        break;
    }
    case SERIAL_CMD_SET_BUS_EN: {
        if (len < 2 || payload[0] >= CAN_BUS_COUNT) {
            send_ack(type, 1);
            return;
        }
        g_config.bus[payload[0]].enabled = payload[1] != 0;
        bridge_reload_config();
        config_save();
        send_ack(type, 0);
        break;
    }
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
    xTaskCreate(serial_task, "serial_rx", 4096, NULL, 8, NULL);
    xTaskCreate(serial_tx_task, "serial_tx", 4096, NULL, 7, NULL);
}
