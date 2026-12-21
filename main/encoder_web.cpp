#include "encoder.hpp"
#include "radio.hpp"

#include "esp_log.h"
#include "nvs.h"
#include <cstdio>
#include <cstring>

extern const char encoder_html[] asm("_binary_encoder_html_start");

namespace p4radio {
namespace {
constexpr char kEncoderKey[] = "encoder";
constexpr uint8_t kEnabledBit = 0x80;
constexpr uint8_t kDivisorFormatBit = 0x40;

esp_err_t save(const EncoderSettings &settings)
{
    nvs_handle_t handle;
    auto result = nvs_open("p4radio", NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_u8(handle, kEncoderKey, kDivisorFormatBit | settings.volume_divisor |
                                             (settings.enabled ? kEnabledBit : 0));
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result;
}

esp_err_t page(httpd_req_t *request)
{
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    return httpd_resp_sendstr(request, encoder_html);
}

esp_err_t state(httpd_req_t *request)
{
    const auto settings = board_encoder_settings();
    const bool on = !g_sleep_requested.load() || g_resume_requested.load();
    char json[96];
    std::snprintf(json, sizeof(json), R"({"enabled":%s,"speed":%u,"volume":%d,"maxVolume":%d,"on":%s})",
                  settings.enabled ? "true" : "false", static_cast<unsigned>(settings.volume_divisor),
                  volume_settings().level, kMaxVolume, on ? "true" : "false");
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, json);
}

esp_err_t command(httpd_req_t *request)
{
    char action[8]{};
    if (request->content_len ||
        httpd_req_get_hdr_value_str(request, "X-Encoder-Action", action, sizeof(action)) != ESP_OK)
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Missing encoder action");

    const auto previous = board_encoder_settings();
    auto settings = previous;
    if (!std::strcmp(action, "enable")) settings.enabled = true;
    else if (!std::strcmp(action, "disable")) settings.enabled = false;
    else if (action[1] == '\0' && valid_volume_divisor(static_cast<uint8_t>(action[0] - '0')))
        settings.volume_divisor = action[0] - '0';
    else return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Unknown encoder action");

    if (settings.enabled == previous.enabled && settings.volume_divisor == previous.volume_divisor)
        return state(request);
    if (board_encoder_configure(settings) != ESP_OK)
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not configure the encoder");
    if (save(settings) != ESP_OK) {
        if (board_encoder_configure(previous) != ESP_OK)
            ESP_LOGW("ENCODER", "Could not restore encoder settings after NVS failure");
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not save encoder settings");
    }
    return state(request);
}
}

void restore_encoder_settings()
{
    nvs_handle_t handle;
    if (nvs_open("p4radio", NVS_READONLY, &handle) != ESP_OK) return;
    uint8_t value = 0;
    const auto result = nvs_get_u8(handle, kEncoderKey, &value);
    nvs_close(handle);
    if (result != ESP_OK) return;
    // Older settings multiplied the volume step, so keep enable and use the new default divisor.
    const auto divisor = (value & kDivisorFormatBit)
        ? static_cast<uint8_t>(value & ~(kEnabledBit | kDivisorFormatBit))
        : kDefaultVolumeDivisor;
    if (!valid_volume_divisor(divisor)) return;
    if (board_encoder_configure({.enabled = (value & kEnabledBit) != 0, .volume_divisor = divisor}) != ESP_OK) {
        board_encoder_configure({.volume_divisor = divisor});
        ESP_LOGW("ENCODER", "Could not start the saved encoder configuration");
    }
}

void register_encoder_http(httpd_handle_t server)
{
    const httpd_uri_t routes[] = {
        {.uri = "/encoder", .method = HTTP_GET, .handler = page, .user_ctx = nullptr},
        {.uri = "/api/encoder", .method = HTTP_GET, .handler = state, .user_ctx = nullptr},
        {.uri = "/api/encoder", .method = HTTP_POST, .handler = command, .user_ctx = nullptr},
    };
    for (const auto &route : routes) ESP_ERROR_CHECK(httpd_register_uri_handler(server, &route));
}
}
