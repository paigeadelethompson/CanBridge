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
#define CONFIG_NVS_VERSION 2

bridge_config_t g_config;

void config_sync_legacy(void)
{
    g_config.group = g_config.bus[0].group;
    g_config.bitrate = g_config.bus[0].bitrate;
}

void config_defaults(void)
{
    memset(&g_config, 0, sizeof(g_config));
    g_config.bus[0].group = CONFIG_CANBRIDGE_BUS_A_GROUP;
    g_config.bus[0].bitrate = CONFIG_CANBRIDGE_BUS_A_BITRATE;
    g_config.bus[0].enabled = true;
    g_config.bus[1].group = CONFIG_CANBRIDGE_BUS_B_GROUP;
    g_config.bus[1].bitrate = CONFIG_CANBRIDGE_BUS_B_BITRATE;
#ifdef CONFIG_CANBRIDGE_BUS_B_ENABLED_DEFAULT
    g_config.bus[1].enabled = true;
#endif
#ifdef CONFIG_CANBRIDGE_GATEWAY_DEFAULT
    g_config.gateway = true;
#endif
    g_config.channel = 1;
    config_sync_legacy();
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
        uint8_t version = 0;
        nvs_get_u8(handle, "version", &version);

        // Legacy keys first: migration source and downgrade mirror.
        bool have_legacy_group = nvs_get_u8(handle, "group", &u8) == ESP_OK;
        if (have_legacy_group) {
            g_config.bus[0].group = u8;
            // Pre-dual firmware had one logical bus; a dual node inheriting
            // that config keeps both buses in the same group.
            if (version < CONFIG_NVS_VERSION) {
                g_config.bus[1].group = u8;
            }
        }
        if (nvs_get_u32(handle, "bitrate", &u32) == ESP_OK) {
            g_config.bus[0].bitrate = u32;
        }
        if (nvs_get_u8(handle, "channel", &u8) == ESP_OK) {
            g_config.channel = u8;
        }
        // v2 keys override legacy where present.
        if (nvs_get_u8(handle, "group0", &u8) == ESP_OK) {
            g_config.bus[0].group = u8;
        }
        if (nvs_get_u8(handle, "group1", &u8) == ESP_OK) {
            g_config.bus[1].group = u8;
        }
        if (nvs_get_u32(handle, "bitrate0", &u32) == ESP_OK) {
            g_config.bus[0].bitrate = u32;
        }
        if (nvs_get_u32(handle, "bitrate1", &u32) == ESP_OK) {
            g_config.bus[1].bitrate = u32;
        }
        if (nvs_get_u8(handle, "gw", &u8) == ESP_OK) {
            g_config.gateway = u8 != 0;
        }
        if (nvs_get_u8(handle, "en1", &u8) == ESP_OK) {
            g_config.bus[1].enabled = u8 != 0;
        }
        nvs_close(handle);
    }
    config_sync_legacy();

    ESP_LOGI(TAG,
             "busA group=%u bitrate=%" PRIu32 " busB group=%u bitrate=%" PRIu32
             " en1=%d gateway=%d channel=%u",
             g_config.bus[0].group, g_config.bus[0].bitrate, g_config.bus[1].group,
             g_config.bus[1].bitrate, g_config.bus[1].enabled, g_config.gateway, g_config.channel);
    return ESP_OK;
}

esp_err_t config_save(void)
{
    config_sync_legacy();
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    nvs_set_u8(handle, "version", CONFIG_NVS_VERSION);
    nvs_set_u8(handle, "group0", g_config.bus[0].group);
    nvs_set_u8(handle, "group1", g_config.bus[1].group);
    nvs_set_u32(handle, "bitrate0", g_config.bus[0].bitrate);
    nvs_set_u32(handle, "bitrate1", g_config.bus[1].bitrate);
    nvs_set_u8(handle, "gw", g_config.gateway ? 1 : 0);
    nvs_set_u8(handle, "en1", g_config.bus[1].enabled ? 1 : 0);
    nvs_set_u8(handle, "channel", g_config.channel);
    // Legacy mirrors: downgrading firmware keeps bus A config.
    nvs_set_u8(handle, "group", g_config.bus[0].group);
    nvs_set_u32(handle, "bitrate", g_config.bus[0].bitrate);
    err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}
