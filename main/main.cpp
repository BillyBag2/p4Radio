#include "radio.hpp"
#include "battery.hpp"
#ifdef BOARD_JC_ESP32P4_M3_DEV
#include "encoder.hpp"
#include "rfid.hpp"
#endif
#include "button_audio.hpp"
#include "esp_log.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

using namespace p4radio;

extern "C" void app_main(void)
{
    esp_err_t nvs_result = nvs_flash_init();
    if (nvs_result == ESP_ERR_NVS_NO_FREE_PAGES || nvs_result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_result = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_result);
    // Invalidate older high-bitrate stream URLs once, preserving radio/Wi-Fi preferences.
    nvs_handle_t cache;
    if (nvs_open("streams96", NVS_READWRITE, &cache) == ESP_OK) {
        uint32_t revision = 0;
        if (nvs_get_u32(cache, "revision", &revision) != ESP_OK || revision != 4) {
            esp_err_t result = nvs_erase_all(cache);
            if (result == ESP_OK) result = nvs_set_u32(cache, "revision", 4);
            if (result == ESP_OK) result = nvs_commit(cache);
            ESP_LOGI(kTag, "Stream cache reset: %s", esp_err_to_name(result));
        }
        nvs_close(cache);
    }
    load_preferences();
    load_station_catalog();
    board_init();
    const esp_err_t battery_result = board_battery_init();
    if (battery_result != ESP_OK)
        ESP_LOGW("BATTERY", "Battery initialisation: %s", esp_err_to_name(battery_result));
    initialize_audio();
    initialize_button_audio();
#if !P4RADIO_HEADLESS
    build_ui();
#endif
#ifdef BOARD_JC_ESP32P4_M3_DEV
    restore_rfid_preference();
    restore_encoder_settings();
#endif
    const bool network_ready = ensure_network_stack();
    if (!network_ready) {
#if P4RADIO_WIFI_HOSTED
        // Ethernet remains a possible fallback on the 86-panel assembly, but this build
        // intentionally reports the missing C6 link rather than pretending that P4 has Wi-Fi.
        set_status("C6 Wi-Fi unavailable: check reset/power and firmware");
#else
        set_status("Wi-Fi initialization failed");
#endif
    }
    xTaskCreate(playback_task, "radio_playback", 8192, nullptr, 5, nullptr);
}
