/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

#include "leds.h"

#include <stdbool.h>
#include <stdint.h>

#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// WS2812B bit timing at 10 MHz RMT resolution (1 tick = 0.1 us):
//   0 bit: 0.4 us high / 0.8 us low   1 bit: 0.8 us high / 0.4 us low
#define LED_T0H 4
#define LED_T0L 8
#define LED_T1H 8
#define LED_T1L 4

static rmt_channel_handle_t s_chan;
static rmt_encoder_handle_t s_encoder;
static volatile uint32_t s_activity;

esp_err_t leds_init(void)
{
    if (LED_RGB_GPIO < 0) {
        return ESP_OK; // no LED on this board; all LED calls no-op
    }
    rmt_tx_channel_config_t cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .gpio_num = LED_RGB_GPIO,
        .mem_block_symbols = 64,
        .resolution_hz = 10 * 1000 * 1000,
        .trans_queue_depth = 4,
    };
    esp_err_t err = rmt_new_tx_channel(&cfg, &s_chan);
    if (err != ESP_OK) {
        return err;
    }

    rmt_copy_encoder_config_t encoder_cfg = {};
    err = rmt_new_copy_encoder(&encoder_cfg, &s_encoder);
    if (err != ESP_OK) {
        return err;
    }
    return rmt_enable(s_chan);
}

void leds_set_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    if (!s_chan || !s_encoder) {
        return;
    }

    // WS2812B expects GRB order, MSB first
    uint32_t grb = ((uint32_t)g << 16) | ((uint32_t)r << 8) | b;
    rmt_symbol_word_t symbols[25];
    for (int i = 0; i < 24; i++) {
        bool one = (grb >> (23 - i)) & 1u;
        symbols[i] = (rmt_symbol_word_t){
            .level0 = 1,
            .duration0 = one ? LED_T1H : LED_T0H,
            .level1 = 0,
            .duration1 = one ? LED_T1L : LED_T0L,
        };
    }
    // line low for > 50 us so the LED latches the frame
    symbols[24] = (rmt_symbol_word_t){
        .level0 = 0,
        .duration0 = 600,
        .level1 = 0,
        .duration1 = 600,
    };

    rmt_transmit_config_t tx = {.loop_count = 0};
    if (rmt_transmit(s_chan, s_encoder, symbols, sizeof(symbols), &tx) != ESP_OK) {
        return;
    }
    rmt_tx_wait_all_done(s_chan, pdMS_TO_TICKS(20));
}

// Survives warm resets (the CLI resets the board when opening the port) but
// not a power cycle, so the boot animation only plays on real power-on.
RTC_NOINIT_ATTR static uint32_t s_boot_magic;
#define LEDS_BOOT_MAGIC 0x1ED5B007u

void leds_boot_animation(void)
{
    bool cold_boot = s_boot_magic != LEDS_BOOT_MAGIC;
    s_boot_magic = LEDS_BOOT_MAGIC;
    if (!cold_boot) {
        leds_set_rgb(0, 0, 0);
        return;
    }

    static const uint8_t colors[][3] = {
        {64, 0, 0}, // red
        {0, 64, 0}, // green
        {0, 0, 64}, // blue
    };

    for (int round = 0; round < 2; round++) {
        for (size_t i = 0; i < sizeof(colors) / sizeof(colors[0]); i++) {
            leds_set_rgb(colors[i][0], colors[i][1], colors[i][2]);
            vTaskDelay(pdMS_TO_TICKS(120));
        }
    }
    leds_set_rgb(0, 0, 0);
}

void leds_signal(led_activity_t activity)
{
    __atomic_fetch_or(&s_activity, 1u << activity, __ATOMIC_RELAXED);
}

static void leds_task(void *arg)
{
    while (true) {
        uint32_t activity = __atomic_load_n(&s_activity, __ATOMIC_RELAXED);
        if (activity & (1u << LED_ACTIVITY_FAULT)) {
            __atomic_fetch_and(&s_activity, ~(1u << LED_ACTIVITY_FAULT), __ATOMIC_RELAXED);
            leds_set_rgb(48, 0, 0); // red: bus-off
        } else if (activity & (1u << LED_ACTIVITY_LINK)) {
            __atomic_fetch_and(&s_activity, ~(1u << LED_ACTIVITY_LINK), __ATOMIC_RELAXED);
            leds_set_rgb(0, 48, 0); // green: ESP-NOW
        } else if (activity & (1u << LED_ACTIVITY_CAN_B)) {
            __atomic_fetch_and(&s_activity, ~(1u << LED_ACTIVITY_CAN_B), __ATOMIC_RELAXED);
            leds_set_rgb(48, 0, 48); // magenta: bus B
        } else if (activity & (1u << LED_ACTIVITY_CAN_A)) {
            __atomic_fetch_and(&s_activity, ~(1u << LED_ACTIVITY_CAN_A), __ATOMIC_RELAXED);
            leds_set_rgb(0, 48, 48); // cyan: bus A
        } else {
            vTaskDelay(pdMS_TO_TICKS(15));
            continue;
        }
        vTaskDelay(pdMS_TO_TICKS(45));
        leds_set_rgb(0, 0, 0);
    }
}

void leds_start(void)
{
    xTaskCreate(leds_task, "leds", 3072, NULL, 2, NULL);
}
