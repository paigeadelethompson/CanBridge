/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

#include "can.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "leds.h"
#include "soc/soc_caps.h"

#if defined(CONFIG_IDF_TARGET_ESP32C5)
#define CAN_BACKEND_NODE 1
#include "esp_twai.h"
#include "esp_twai_onchip.h"
#else
#define CAN_BACKEND_NODE 0
#include "driver/twai.h"
#endif

static const char *TAG = "can";

_Static_assert(CAN_BUS_COUNT >= 1 && CAN_BUS_COUNT <= CAN_MAX_BUSES, "bus count range");
#if defined(SOC_TWAI_CONTROLLER_NUM)
_Static_assert(CAN_BUS_COUNT <= SOC_TWAI_CONTROLLER_NUM,
               "CANBRIDGE_BUS_COUNT exceeds TWAI controllers on this chip");
#endif

#define CAN_RX_QUEUE_LEN 64
#define CAN_NODE_TX_POOL 16

typedef struct {
    uint8_t index;
    int tx_gpio;
    int rx_gpio;
    bool enabled;
    bool installed;
    bool listen_only;
    uint32_t bitrate;
    QueueHandle_t rx_q;
    volatile uint32_t dropped_rx;
    volatile bool paused; // autodetect/restart owns the driver
#if CAN_BACKEND_NODE
    twai_node_handle_t node;
    // Node API TX is pointer-based: frame + buffer must stay valid until
    // on_tx_done. Pool slots are claimed atomically, freed in the callback.
    struct {
        twai_frame_t frame;
        uint8_t data[8];
    } tx_pool[CAN_NODE_TX_POOL];
    volatile uint32_t tx_pool_used; // bitmap
#else
    twai_handle_t handle;
#endif
} can_bus_t;

static can_bus_t s_buses[CAN_MAX_BUSES];
static can_rx_cb_t s_rx_cb;
static void *s_rx_arg;
static bool s_started;

static const int s_tx_gpios[CAN_MAX_BUSES] = {
    CONFIG_CANBRIDGE_BUS_A_TX_GPIO,
#if CAN_BUS_COUNT > 1
    CONFIG_CANBRIDGE_BUS_B_TX_GPIO,
#else
    -1,
#endif
};
static const int s_rx_gpios[CAN_MAX_BUSES] = {
    CONFIG_CANBRIDGE_BUS_A_RX_GPIO,
#if CAN_BUS_COUNT > 1
    CONFIG_CANBRIDGE_BUS_B_RX_GPIO,
#else
    -1,
#endif
};

bool can_bus_enabled(uint8_t bus)
{
    return bus < CAN_BUS_COUNT && s_buses[bus].enabled;
}

uint32_t can_get_bitrate_bus(uint8_t bus)
{
    return bus < CAN_MAX_BUSES ? s_buses[bus].bitrate : 0;
}

void can_set_rx_callback(can_rx_cb_t cb, void *arg)
{
    s_rx_cb = cb;
    s_rx_arg = arg;
}

#if !CAN_BACKEND_NODE
// 20 time quanta per bit, sample point at 80%: works for any rate where the
// 80 MHz APB clock divides evenly, e.g. 100k/125k/250k/500k/800k/1M.
// C6 additionally requires an even BRP; the auto-detect rates all qualify.
static bool timing_for_bitrate(uint32_t bitrate, twai_timing_config_t *out)
{
    const uint32_t ntq = 20;
    if (bitrate == 0 || (80000000ULL % ((uint64_t)bitrate * ntq)) != 0) {
        return false;
    }
    uint32_t brp = (uint32_t)(80000000ULL / ((uint64_t)bitrate * ntq));
    if (brp < 1 || brp > 1024) {
        return false;
    }
#if defined(CONFIG_IDF_TARGET_ESP32C6)
    if (brp % 2 != 0 || brp < 2) {
        return false;
    }
#endif
    *out = (twai_timing_config_t){
        .brp = brp,
        .tseg_1 = 15,
        .tseg_2 = 4,
        .sjw = 3,
        .triple_sampling = false,
    };
    return true;
}
#endif

static esp_err_t bus_install(can_bus_t *bus, bool listen_only, uint32_t bitrate);
static void bus_uninstall(can_bus_t *bus);

static uint32_t autodetect_bitrate(can_bus_t *bus)
{
    static const uint32_t rates[] = {1000000, 500000, 250000, 125000, 100000};
    uint32_t best = 500000;
    int best_score = 0;

    bus->paused = true;
    if (s_started) {
        vTaskDelay(pdMS_TO_TICKS(250)); // let the RX task leave the driver
    }
    ESP_LOGI(TAG, "bus %u: auto-detecting CAN bitrate...", bus->index);
    for (size_t i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
        uint32_t rate = rates[i];
        if (bus_install(bus, true, rate) != ESP_OK) {
            continue;
        }
        // Drain anything stale, then count for 400 ms.
        can_frame_t frame;
        while (xQueueReceive(bus->rx_q, &frame, 0) == pdTRUE) {
        }
        int frames = 0;
        int64_t end = esp_timer_get_time() + 400000;
        while (esp_timer_get_time() < end) {
#if CAN_BACKEND_NODE
            if (xQueueReceive(bus->rx_q, &frame, pdMS_TO_TICKS(50)) == pdTRUE) {
                frames++;
            }
#else
            twai_message_t msg;
            if (twai_receive_v2(bus->handle, &msg, pdMS_TO_TICKS(50)) == ESP_OK) {
                frames++;
            }
#endif
        }
        can_bus_status_t status;
        can_get_status_bus(bus->index, &status);
        int errors = (int)status.bus_error_count;
        bus_uninstall(bus);

        int score = frames * 100 - errors;
        ESP_LOGI(TAG, "  bus %u %" PRIu32 " bit/s: %d frames, %d bus errors", bus->index, rate,
                 frames, errors);
        if (frames > 0 && score > best_score) {
            best_score = score;
            best = rate;
        }
    }
    ESP_LOGI(TAG, "bus %u: using %" PRIu32 " bit/s", bus->index, best);
    bus->paused = false;
    return best;
}

#if CAN_BACKEND_NODE
static bool node_rx_cb(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata,
                       void *user_ctx)
{
    (void)edata;
    can_bus_t *bus = user_ctx;
    uint8_t buf[64];
    twai_frame_t rx = {.buffer = buf, .buffer_len = sizeof(buf)};
    if (twai_node_receive_from_isr(handle, &rx) != ESP_OK) {
        return false;
    }
    // Classic only: FD frames and >8 byte payloads are dropped, counted.
    if (rx.header.fdf || rx.header.dlc > 8) {
        __atomic_fetch_add(&bus->dropped_rx, 1, __ATOMIC_RELAXED);
        return false;
    }
    can_frame_t frame = {
        .id = rx.header.id,
        .extd = rx.header.ide,
        .rtr = rx.header.rtr,
        .dlc = rx.header.dlc,
    };
    memcpy(frame.data, buf, frame.dlc);
    BaseType_t woken = pdFALSE;
    if (xQueueSendFromISR(bus->rx_q, &frame, &woken) != pdTRUE) {
        __atomic_fetch_add(&bus->dropped_rx, 1, __ATOMIC_RELAXED);
    }
    return woken == pdTRUE;
}

static bool node_tx_done_cb(twai_node_handle_t handle, const twai_tx_done_event_data_t *edata,
                            void *user_ctx)
{
    (void)handle;
    can_bus_t *bus = user_ctx;
    if (edata && edata->done_tx_frame) {
        for (int i = 0; i < CAN_NODE_TX_POOL; i++) {
            if (&bus->tx_pool[i].frame == edata->done_tx_frame) {
                __atomic_fetch_and(&bus->tx_pool_used, ~(1u << i), __ATOMIC_RELAXED);
                break;
            }
        }
    }
    return false;
}

static esp_err_t bus_install(can_bus_t *bus, bool listen_only, uint32_t bitrate)
{
    twai_onchip_node_config_t cfg = {
        .io_cfg.tx = bus->tx_gpio,
        .io_cfg.rx = bus->rx_gpio,
        .bit_timing.bitrate = bitrate,
        .bit_timing.sp_permill = 800,
        .tx_queue_depth = CAN_NODE_TX_POOL,
        .flags.enable_listen_only = listen_only,
    };
    esp_err_t err = twai_new_node_onchip(&cfg, &bus->node);
    if (err != ESP_OK) {
        return err;
    }
    twai_event_callbacks_t cbs = {
        .on_rx_done = node_rx_cb,
        .on_tx_done = node_tx_done_cb,
    };
    err = twai_node_register_event_callbacks(bus->node, &cbs, bus);
    if (err == ESP_OK) {
        err = twai_node_enable(bus->node);
    }
    if (err != ESP_OK) {
        twai_node_delete(bus->node);
        bus->node = NULL;
        return err;
    }
    bus->installed = true;
    bus->listen_only = listen_only;
    bus->bitrate = bitrate;
    return ESP_OK;
}

static void bus_uninstall(can_bus_t *bus)
{
    if (!bus->installed) {
        return;
    }
    twai_node_disable(bus->node);
    twai_node_delete(bus->node);
    bus->node = NULL;
    bus->installed = false;
    bus->tx_pool_used = 0;
}

bool can_transmit_bus(uint8_t bus_idx, const can_frame_t *frame, uint32_t timeout_ms)
{
    if (bus_idx >= CAN_BUS_COUNT) {
        return false;
    }
    can_bus_t *bus = &s_buses[bus_idx];
    if (!bus->installed || bus->listen_only) {
        return false;
    }
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (true) {
        for (int i = 0; i < CAN_NODE_TX_POOL; i++) {
            uint32_t bit = 1u << i;
            if (!(__atomic_fetch_or(&bus->tx_pool_used, bit, __ATOMIC_RELAXED) & bit)) {
                memcpy(bus->tx_pool[i].data, frame->data, 8);
                bus->tx_pool[i].frame = (twai_frame_t){
                    .header.id = frame->id,
                    .header.ide = frame->extd,
                    .header.rtr = frame->rtr,
                    .header.dlc = frame->dlc,
                    .buffer = bus->tx_pool[i].data,
                    .buffer_len = frame->dlc,
                };
                esp_err_t err =
                    twai_node_transmit(bus->node, &bus->tx_pool[i].frame, (int)timeout_ms);
                if (err != ESP_OK) {
                    __atomic_fetch_and(&bus->tx_pool_used, ~bit, __ATOMIC_RELAXED);
                    return false;
                }
                return true;
            }
        }
        if (esp_timer_get_time() >= deadline) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

void can_get_status_bus(uint8_t bus_idx, can_bus_status_t *out)
{
    memset(out, 0, sizeof(*out));
    if (bus_idx >= CAN_MAX_BUSES) {
        return;
    }
    can_bus_t *bus = &s_buses[bus_idx];
    out->dropped_rx = bus->dropped_rx;
    if (!bus->installed) {
        out->state = 0;
        return;
    }
    twai_node_status_t status;
    twai_node_record_t record;
    if (twai_node_get_info(bus->node, &status, &record) == ESP_OK) {
        // Map node error state onto the legacy numbering serial expects:
        // 1 running, 2 bus-off. Warning/passive still count as running.
        out->state = (status.state == TWAI_ERROR_BUS_OFF) ? 2 : 1;
        out->tx_error_counter = status.tx_error_count;
        out->rx_error_counter = status.rx_error_count;
        out->bus_error_count = record.bus_err_num;
    }
}

static void bus_monitor_once(can_bus_t *bus)
{
    if (!bus->installed) {
        return;
    }
    twai_node_status_t status;
    if (twai_node_get_info(bus->node, &status, NULL) == ESP_OK &&
        status.state == TWAI_ERROR_BUS_OFF) {
        ESP_LOGW(TAG, "bus %u bus-off, starting recovery", bus->index);
        leds_signal(LED_ACTIVITY_FAULT);
        twai_node_recover(bus->node);
    }
}
#else
static esp_err_t bus_install(can_bus_t *bus, bool listen_only, uint32_t bitrate)
{
    twai_timing_config_t timing;
    if (!timing_for_bitrate(bitrate, &timing)) {
        return ESP_ERR_INVALID_ARG;
    }
    twai_general_config_t general = TWAI_GENERAL_CONFIG_DEFAULT(
        bus->tx_gpio, bus->rx_gpio, listen_only ? TWAI_MODE_LISTEN_ONLY : TWAI_MODE_NORMAL);
    general.controller_id = bus->index;
    general.rx_queue_len = 32;
    general.tx_queue_len = 16;
    twai_filter_config_t filter = TWAI_FILTER_CONFIG_ACCEPT_ALL();

    esp_err_t err = twai_driver_install_v2(&general, &timing, &filter, &bus->handle);
    if (err == ESP_OK) {
        err = twai_start_v2(bus->handle);
    }
    if (err != ESP_OK) {
        if (bus->handle) {
            twai_driver_uninstall_v2(bus->handle);
            bus->handle = NULL;
        }
        return err;
    }
    bus->installed = true;
    bus->listen_only = listen_only;
    bus->bitrate = bitrate;
    return ESP_OK;
}

static void bus_uninstall(can_bus_t *bus)
{
    if (!bus->installed) {
        return;
    }
    twai_stop_v2(bus->handle);
    twai_driver_uninstall_v2(bus->handle);
    bus->handle = NULL;
    bus->installed = false;
}

bool can_transmit_bus(uint8_t bus_idx, const can_frame_t *frame, uint32_t timeout_ms)
{
    if (bus_idx >= CAN_BUS_COUNT) {
        return false;
    }
    can_bus_t *bus = &s_buses[bus_idx];
    if (!bus->installed || bus->listen_only) {
        return false;
    }
    twai_message_t msg = {
        .identifier = frame->id,
        .extd = frame->extd,
        .rtr = frame->rtr,
        .data_length_code = frame->dlc,
    };
    memcpy(msg.data, frame->data, 8);
    return twai_transmit_v2(bus->handle, &msg, pdMS_TO_TICKS(timeout_ms)) == ESP_OK;
}

void can_get_status_bus(uint8_t bus_idx, can_bus_status_t *out)
{
    memset(out, 0, sizeof(*out));
    if (bus_idx >= CAN_MAX_BUSES) {
        return;
    }
    can_bus_t *bus = &s_buses[bus_idx];
    out->dropped_rx = bus->dropped_rx;
    if (!bus->installed) {
        return;
    }
    twai_status_info_t status;
    if (twai_get_status_info_v2(bus->handle, &status) == ESP_OK) {
        out->state = (uint8_t)status.state;
        out->tx_error_counter = status.tx_error_counter;
        out->rx_error_counter = status.rx_error_counter;
        out->bus_error_count = status.bus_error_count;
    }
}

static void bus_monitor_once(can_bus_t *bus)
{
    if (!bus->installed) {
        return;
    }
    twai_status_info_t status;
    if (twai_get_status_info_v2(bus->handle, &status) == ESP_OK) {
        if (status.state == TWAI_STATE_BUS_OFF) {
            ESP_LOGW(TAG, "bus %u bus-off, starting recovery", bus->index);
            leds_signal(LED_ACTIVITY_FAULT);
            twai_initiate_recovery_v2(bus->handle);
        } else if (status.state == TWAI_STATE_STOPPED) {
            twai_start_v2(bus->handle);
        }
    }
}

static void legacy_rx_pump(can_bus_t *bus)
{
    // Blocking receive in the bus RX task; forwards into rx_q so autodetect
    // and normal operation share one path with the node backend.
    twai_message_t msg;
    esp_err_t err = twai_receive_v2(bus->handle, &msg, pdMS_TO_TICKS(200));
    if (err == ESP_OK) {
        can_frame_t frame = {
            .id = msg.identifier,
            .extd = msg.extd,
            .rtr = msg.rtr,
            .dlc = msg.data_length_code > 8 ? 8 : msg.data_length_code,
        };
        memcpy(frame.data, msg.data, 8);
        if (xQueueSend(bus->rx_q, &frame, 0) != pdTRUE) {
            __atomic_fetch_add(&bus->dropped_rx, 1, __ATOMIC_RELAXED);
        }
    } else if (err != ESP_ERR_TIMEOUT) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
#endif

esp_err_t can_restart_bus(uint8_t bus_idx, uint32_t bitrate)
{
    if (bus_idx >= CAN_BUS_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    can_bus_t *bus = &s_buses[bus_idx];
    bus->paused = true;
    if (s_started) {
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    bus_uninstall(bus);
    if (!bus->enabled) {
        bus->paused = false;
        return ESP_ERR_INVALID_STATE;
    }
    if (bitrate == 0) {
        bitrate = autodetect_bitrate(bus);
    }
    esp_err_t err = bus_install(bus, false, bitrate);
    bus->paused = false;
    return err;
}

esp_err_t can_init_all(void)
{
    esp_err_t first_err = ESP_OK;
    for (int i = 0; i < CAN_MAX_BUSES; i++) {
        can_bus_t *bus = &s_buses[i];
        bus->index = (uint8_t)i;
        bus->tx_gpio = s_tx_gpios[i];
        bus->rx_gpio = s_rx_gpios[i];
        bus->enabled = i < CAN_BUS_COUNT && g_config.bus[i].enabled;
        if (!bus->rx_q) {
            bus->rx_q = xQueueCreate(CAN_RX_QUEUE_LEN, sizeof(can_frame_t));
            if (!bus->rx_q) {
                return ESP_ERR_NO_MEM;
            }
        }
        if (!bus->enabled) {
            continue;
        }
        uint32_t bitrate = g_config.bus[i].bitrate;
        if (bitrate == 0) {
            bitrate = autodetect_bitrate(bus);
        }
        esp_err_t err = bus_install(bus, false, bitrate);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "bus %d install failed: %s", i, esp_err_to_name(err));
            if (first_err == ESP_OK) {
                first_err = err;
            }
        } else {
            ESP_LOGI(TAG, "bus %d ready: tx=%d rx=%d bitrate=%" PRIu32, i, bus->tx_gpio,
                     bus->rx_gpio, bitrate);
        }
    }
    return first_err;
}

static void can_rx_task(void *arg)
{
    can_bus_t *bus = arg;
    while (true) {
        if (bus->paused) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
#if !CAN_BACKEND_NODE
        if (bus->installed) {
            // Pump driver -> rx_q without blocking the dispatch below for
            // long: legacy_rx_pump waits up to 200 ms when idle, which is
            // fine because frames dispatch on the next loop iteration and
            // the queue holds bursts. When frames are flowing, receive
            // returns immediately.
            legacy_rx_pump(bus);
        } else {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
#endif
        can_frame_t frame;
        while (xQueueReceive(bus->rx_q, &frame, CAN_BACKEND_NODE ? pdMS_TO_TICKS(200) : 0) ==
               pdTRUE) {
            if (s_rx_cb && !bus->listen_only) {
                s_rx_cb(bus->index, &frame, s_rx_arg);
            }
        }
#if CAN_BACKEND_NODE
        if (!bus->installed) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
#endif
    }
}

static void can_monitor_task(void *arg)
{
    (void)arg;
    while (true) {
        for (int i = 0; i < CAN_BUS_COUNT; i++) {
            bus_monitor_once(&s_buses[i]);
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void can_start(void)
{
    if (s_started) {
        return;
    }
    s_started = true;
    // No core pinning: C5/C6 are single-core, S3 does not need it.
    for (int i = 0; i < CAN_BUS_COUNT; i++) {
        char name[12];
        snprintf(name, sizeof(name), "can_rx_%d", i);
        xTaskCreate(can_rx_task, name, 4096, &s_buses[i], 10, NULL);
    }
    xTaskCreate(can_monitor_task, "can_mon", 3072, NULL, 4, NULL);
}
