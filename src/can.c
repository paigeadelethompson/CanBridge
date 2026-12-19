/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

#include "can.h"

#include <inttypes.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "can";

static can_rx_cb_t s_rx_cb;
static void *s_rx_arg;
static uint32_t s_bitrate;

// 20 time quanta per bit, sample point at 80%: works for any rate where the
// 80 MHz APB clock divides evenly, e.g. 100k/125k/250k/500k/800k/1M.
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
    *out = (twai_timing_config_t){
        .brp = brp,
        .tseg_1 = 15,
        .tseg_2 = 4,
        .sjw = 3,
        .triple_sampling = false,
    };
    return true;
}

static esp_err_t install_driver(twai_mode_t mode, uint32_t bitrate)
{
    twai_timing_config_t timing;
    if (!timing_for_bitrate(bitrate, &timing)) {
        return ESP_ERR_INVALID_ARG;
    }

    twai_general_config_t general = TWAI_GENERAL_CONFIG_DEFAULT(CAN_TX_GPIO, CAN_RX_GPIO, mode);
    general.rx_queue_len = 32;
    general.tx_queue_len = 16;
    twai_filter_config_t filter = TWAI_FILTER_CONFIG_ACCEPT_ALL();

    esp_err_t err = twai_driver_install(&general, &timing, &filter);
    if (err == ESP_OK) {
        err = twai_start();
    }
    return err;
}

static uint32_t autodetect_bitrate(void)
{
    static const uint32_t rates[] = {1000000, 500000, 250000, 125000, 100000};
    uint32_t best = 500000;
    int best_score = 0;

    ESP_LOGI(TAG, "auto-detecting CAN bitrate...");
    for (size_t i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
        uint32_t rate = rates[i];
        if (install_driver(TWAI_MODE_LISTEN_ONLY, rate) != ESP_OK) {
            continue;
        }

        int frames = 0;
        int64_t end = esp_timer_get_time() + 400000; // 400 ms
        while (esp_timer_get_time() < end) {
            twai_message_t msg;
            if (twai_receive(&msg, pdMS_TO_TICKS(50)) == ESP_OK) {
                frames++;
            }
        }

        twai_status_info_t status;
        int errors = 0;
        if (twai_get_status_info(&status) == ESP_OK) {
            errors = (int)status.bus_error_count;
        }

        twai_stop();
        twai_driver_uninstall();

        int score = frames * 100 - errors;
        ESP_LOGI(TAG, "  %" PRIu32 " bit/s: %d frames, %d bus errors", rate, frames, errors);
        if (frames > 0 && score > best_score) {
            best_score = score;
            best = rate;
        }
    }

    ESP_LOGI(TAG, "using %" PRIu32 " bit/s", best);
    return best;
}

esp_err_t can_init(uint32_t bitrate)
{
    if (bitrate == 0) {
        bitrate = autodetect_bitrate();
    }
    esp_err_t err = install_driver(TWAI_MODE_NORMAL, bitrate);
    if (err == ESP_OK) {
        s_bitrate = bitrate;
    }
    return err;
}

esp_err_t can_restart(uint32_t bitrate)
{
    twai_stop();
    twai_driver_uninstall();

    if (bitrate == 0) {
        bitrate = autodetect_bitrate();
    }
    esp_err_t err = install_driver(TWAI_MODE_NORMAL, bitrate);
    if (err == ESP_OK) {
        s_bitrate = bitrate;
    }
    return err;
}

void can_set_rx_callback(can_rx_cb_t cb, void *arg)
{
    s_rx_cb = cb;
    s_rx_arg = arg;
}

bool can_transmit(const twai_message_t *msg, uint32_t timeout_ms)
{
    return twai_transmit(msg, pdMS_TO_TICKS(timeout_ms)) == ESP_OK;
}

uint32_t can_get_bitrate(void)
{
    return s_bitrate;
}

void can_get_status(twai_status_info_t *out)
{
    if (twai_get_status_info(out) != ESP_OK) {
        memset(out, 0, sizeof(*out));
    }
}

static void can_rx_task(void *arg)
{
    twai_message_t msg;
    while (true) {
        esp_err_t err = twai_receive(&msg, pdMS_TO_TICKS(200));
        if (err == ESP_OK) {
            if (s_rx_cb) {
                s_rx_cb(&msg, s_rx_arg);
            }
        } else if (err != ESP_ERR_TIMEOUT) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

static void can_monitor_task(void *arg)
{
    while (true) {
        twai_status_info_t status;
        if (twai_get_status_info(&status) == ESP_OK) {
            if (status.state == TWAI_STATE_BUS_OFF) {
                ESP_LOGW(TAG, "bus-off, starting recovery");
                twai_initiate_recovery();
            } else if (status.state == TWAI_STATE_STOPPED) {
                twai_start();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void can_start(void)
{
    xTaskCreatePinnedToCore(can_rx_task, "can_rx", 4096, NULL, 10, NULL, 1);
    xTaskCreatePinnedToCore(can_monitor_task, "can_mon", 3072, NULL, 4, NULL, 0);
}
