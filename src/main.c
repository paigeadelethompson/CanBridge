#include <inttypes.h>
#include <stdio.h>

#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "app";

void app_main(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);

    uint32_t flash_size = 0;
    esp_flash_get_size(NULL, &flash_size);

    ESP_LOGI(TAG, "ESP32-S3, %d core(s), chip revision v%d.%d", chip.cores, chip.revision / 100,
             chip.revision % 100);
    ESP_LOGI(TAG, "Flash:  %" PRIu32 " MB", flash_size / (1024 * 1024));

    if (esp_psram_is_initialized()) {
        ESP_LOGI(TAG, "PSRAM:  %u MB (initialized)",
                 (unsigned)(esp_psram_get_size() / (1024 * 1024)));
    } else {
        ESP_LOGI(TAG, "PSRAM:  not initialized");
    }

    ESP_LOGI(TAG, "Heap:   %u bytes internal free, %u bytes PSRAM free",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    uint32_t tick = 0;
    while (true) {
        ESP_LOGI(TAG, "tick %" PRIu32 ", free heap %u bytes", tick++,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_DEFAULT));
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}
