#include "radio.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include "esp_log.h"
#include "nvs.h"

namespace p4radio {

char g_status[96] = "Starting radio";

void set_status(const char *message)
{
    portENTER_CRITICAL(&g_status_mux);
    std::snprintf(g_status, sizeof(g_status), "%s", message);
    portEXIT_CRITICAL(&g_status_mux);
    ESP_LOGI(kTag, "%s", message);
}

std::string status_copy()
{
    char copy[sizeof(g_status)];
    portENTER_CRITICAL(&g_status_mux);
    std::memcpy(copy, g_status, sizeof(copy));
    portEXIT_CRITICAL(&g_status_mux);
    copy[sizeof(copy) - 1] = '\0';
    return copy;
}

std::string hostname_copy()
{
    char name[sizeof(g_hostname)];
    portENTER_CRITICAL(&g_status_mux);
    std::memcpy(name, g_hostname, sizeof(name));
    portEXIT_CRITICAL(&g_status_mux);
    return name;
}

bool valid_hostname(const std::string &name)
{
    if (name.empty() || name.size() > 32 || name.front() == '-' || name.back() == '-') return false;
    for (unsigned char ch : name) if (!(ch >= 'a' && ch <= 'z') && !(ch >= '0' && ch <= '9') && ch != '-') return false;
    return true;
}

bool valid_max_bitrate(int kbps)
{
    return std::find(kStandardBitrates.begin(), kStandardBitrates.end(), kbps) != kStandardBitrates.end();
}

#if !P4RADIO_HEADLESS
bool valid_display_skin(DisplaySkinId skin)
{
    return std::any_of(kDisplaySkins.begin(), kDisplaySkins.end(),
                       [skin](const auto &option) { return option.id == skin; });
}

const char *display_skin_name(DisplaySkinId skin)
{
    for (const auto &option : kDisplaySkins) if (option.id == skin) return option.name;
    return "Unknown";
}
#endif

void save_preferences()
{
    nvs_handle_t nvs;
    if (nvs_open("p4radio", NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    nvs_set_i32(nvs, "station", g_station.load());
    const auto volume = volume_settings();
    nvs_set_u8(nvs, "volume_pct", volume_percent(volume.level));
    nvs_set_u8(nvs, "max_volume_pct", volume.max_percent);
    nvs_commit(nvs);
    nvs_close(nvs);
}

void load_preferences()
{
    nvs_handle_t nvs;
    if (nvs_open("p4radio", NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    int32_t value = 0;
    if (nvs_get_i32(nvs, "station", &value) == ESP_OK && value >= 0 && value < kMaxStations) {
        g_station.store(value);
    }
    uint8_t volume_pct = 0, max_volume_pct = 100;
    if (nvs_get_u8(nvs, "volume_pct", &volume_pct) == ESP_OK)
        value = (std::min<int>(volume_pct, 100) * kMaxVolume + 50) / 100;
    else if (nvs_get_i32(nvs, "volume20", &value) != ESP_OK &&
             nvs_get_i32(nvs, "volume10", &value) != ESP_OK)
        value = kDefaultVolume;
    nvs_get_u8(nvs, "max_volume_pct", &max_volume_pct);
    restore_volume_settings(value, max_volume_pct);
    int32_t max_bitrate = 0;
    if (nvs_get_i32(nvs, "max_bitrate", &max_bitrate) == ESP_OK && valid_max_bitrate(max_bitrate))
        g_max_bitrate_kbps.store(max_bitrate);
#if !P4RADIO_HEADLESS
    uint8_t display_flags = 0;
    if (nvs_get_u8(nvs, "display_flags", &display_flags) == ESP_OK) {
        g_show_volume_bar.store((display_flags & 1) != 0);
        g_show_buffer_bar.store((display_flags & 2) != 0);
        g_show_power_meter.store((display_flags & 4) != 0);
    }
    uint8_t skin = 0;
    if (nvs_get_u8(nvs, "skin", &skin) == ESP_OK && valid_display_skin(static_cast<DisplaySkinId>(skin)))
        g_display_skin.store(static_cast<DisplaySkinId>(skin));
#endif
    size_t name_size = sizeof(g_hostname);
    char name[sizeof(g_hostname)] = {};
    if (nvs_get_str(nvs, "hostname", name, &name_size) == ESP_OK && valid_hostname(name))
        std::snprintf(g_hostname, sizeof(g_hostname), "%s", name);
    size_t size = sizeof(g_saved_ssid);
    nvs_get_str(nvs, "ssid", g_saved_ssid, &size);
    size = sizeof(g_saved_password);
    nvs_get_str(nvs, "password", g_saved_password, &size);
    nvs_close(nvs);
}

esp_err_t save_web_settings(const WebSettings &settings)
{
    if (!valid_hostname(settings.hostname) || !valid_max_bitrate(settings.max_bitrate)) return ESP_ERR_INVALID_ARG;
#if !P4RADIO_HEADLESS
    if (!valid_display_skin(settings.skin)) return ESP_ERR_INVALID_ARG;
#endif
    nvs_handle_t handle;
    esp_err_t result = nvs_open("p4radio", NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_str(handle, "hostname", settings.hostname.c_str());
    if (result == ESP_OK) result = nvs_set_i32(handle, "max_bitrate", settings.max_bitrate);
#if !P4RADIO_HEADLESS
    uint8_t display_flags = 0;
    nvs_get_u8(handle, "display_flags", &display_flags);
    display_flags = (display_flags & ~0x07u) | (settings.volume_bar ? 1 : 0) |
        (settings.buffer_bar ? 2 : 0) | (settings.power_meter ? 4 : 0);
    if (result == ESP_OK) result = nvs_set_u8(handle, "display_flags", display_flags);
    if (result == ESP_OK) result = nvs_set_u8(handle, "skin", static_cast<uint8_t>(settings.skin));
#endif
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    if (result != ESP_OK) return result;
    portENTER_CRITICAL(&g_status_mux);
    std::snprintf(g_hostname, sizeof(g_hostname), "%s", settings.hostname.c_str());
    portEXIT_CRITICAL(&g_status_mux);
#if !P4RADIO_HEADLESS
    g_show_volume_bar.store(settings.volume_bar);
    g_show_buffer_bar.store(settings.buffer_bar);
    g_show_power_meter.store(settings.power_meter);
    g_display_skin.store(settings.skin);
    ESP_LOGI(kTag, "Saved display skin: %s", display_skin_name(settings.skin));
#endif
    if (g_max_bitrate_kbps.exchange(settings.max_bitrate) != settings.max_bitrate) g_scan_requested.store(true);
    return ESP_OK;
}

void save_wifi_credentials(const char *ssid, const char *password)
{
    nvs_handle_t nvs;
    ESP_ERROR_CHECK(nvs_open("p4radio", NVS_READWRITE, &nvs));
    ESP_ERROR_CHECK(nvs_set_str(nvs, "ssid", ssid));
    ESP_ERROR_CHECK(nvs_set_str(nvs, "password", password));
    ESP_ERROR_CHECK(nvs_commit(nvs));
    nvs_close(nvs);
    std::snprintf(g_saved_ssid, sizeof(g_saved_ssid), "%s", ssid);
    std::snprintf(g_saved_password, sizeof(g_saved_password), "%s", password);
}


} // namespace p4radio
