/*
 * Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
 *
 * Proprietary and confidential - internal tool of Ravenhammer Research Inc.
 * Unauthorized use, copying or distribution is prohibited. See LICENSE.
 */

#include "config.h"

#include <inttypes.h>
#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "config";
static const char *NVS_NAMESPACE = "canbridge";

bridge_config_t g_config;

void config_defaults(void)
{
    memset(&g_config, 0, sizeof(g_config));
    g_config.group = 1;
    g_config.bitrate = 500000;
    g_config.channel = 1;
    // default ESP-NOW key, hex "fade69deaf" padded with zeros
    static const uint8_t default_key[16] = {0xfa, 0xde, 0x69, 0xde, 0xaf};
    memcpy(g_config.key, default_key, sizeof(g_config.key));
}

esp_err_t config_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        return err;
    }

    config_defaults();

    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        uint8_t u8;
        uint32_t u32;

        if (nvs_get_u8(handle, "group", &u8) == ESP_OK) {
            g_config.group = u8;
        }
        if (nvs_get_u32(handle, "bitrate", &u32) == ESP_OK) {
            g_config.bitrate = u32;
        }
        if (nvs_get_u8(handle, "channel", &u8) == ESP_OK) {
            g_config.channel = u8;
        }
        size_t key_len = sizeof(g_config.key);
        nvs_get_blob(handle, "key", g_config.key, &key_len);
        nvs_close(handle);
    }

    ESP_LOGI(TAG, "group=%u bitrate=%" PRIu32 " channel=%u", g_config.group, g_config.bitrate,
             g_config.channel);
    return ESP_OK;
}

esp_err_t config_save(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    nvs_set_u8(handle, "group", g_config.group);
    nvs_set_u32(handle, "bitrate", g_config.bitrate);
    nvs_set_u8(handle, "channel", g_config.channel);
    nvs_set_blob(handle, "key", g_config.key, sizeof(g_config.key));
    err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}
