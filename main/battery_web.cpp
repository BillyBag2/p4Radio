#include "battery.hpp"

#include "cJSON.h"
#include <cstring>
#include <memory>

extern const char battery_html[] asm("_binary_battery_html_start");

namespace p4radio {
namespace {
esp_err_t page(httpd_req_t *request)
{
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    return httpd_resp_sendstr(request, battery_html);
}

esp_err_t state(httpd_req_t *request)
{
    const auto caps = board_battery_capabilities();
    BatteryStatus status{};
    const esp_err_t result = caps.voltage ? board_battery_read(status) : ESP_OK;
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> body(cJSON_CreateObject(), cJSON_Delete);
    auto *features = body ? cJSON_AddObjectToObject(body.get(), "capabilities") : nullptr;
    if (!features ||
        !cJSON_AddBoolToObject(features, "voltage", caps.voltage) ||
        !cJSON_AddBoolToObject(features, "percentage", caps.percentage) ||
        !cJSON_AddBoolToObject(features, "current", caps.current) ||
        !cJSON_AddBoolToObject(features, "charge_enable", caps.charge_enable) ||
        !cJSON_AddBoolToObject(features, "charge_rate", caps.charge_rate) ||
        !cJSON_AddBoolToObject(body.get(), "read_error", result != ESP_OK) ||
        (status.millivolts && !cJSON_AddNumberToObject(body.get(), "millivolts", *status.millivolts)) ||
        (status.percentage && !cJSON_AddNumberToObject(body.get(), "percentage", *status.percentage)) ||
        (status.milliamps && !cJSON_AddNumberToObject(body.get(), "milliamps", *status.milliamps)) ||
        (status.present && !cJSON_AddBoolToObject(body.get(), "present", *status.present)) ||
        (status.charge_enabled && !cJSON_AddBoolToObject(body.get(), "charge_enabled", *status.charge_enabled)) ||
        (status.high_rate && !cJSON_AddBoolToObject(body.get(), "high_rate", *status.high_rate)))
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");

    std::unique_ptr<char, decltype(&cJSON_free)> json(cJSON_PrintUnformatted(body.get()), cJSON_free);
    if (!json) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, json.get());
}

esp_err_t command(httpd_req_t *request)
{
    char value[16]{};
    // The custom header prevents cross-origin forms from changing hardware state.
    if (request->content_len ||
        httpd_req_get_hdr_value_str(request, "X-Battery-Action", value, sizeof(value)) != ESP_OK)
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Missing battery action");

    constexpr struct { const char *name; BatteryCommand command; } actions[] = {
        {"enable", BatteryCommand::Enable}, {"disable", BatteryCommand::Disable},
        {"low", BatteryCommand::LowRate}, {"high", BatteryCommand::HighRate},
    };
    for (const auto &action : actions) {
        if (std::strcmp(value, action.name) != 0) continue;
        const auto result = board_battery_command(action.command);
        if (result == ESP_OK) return state(request);
        if (result == ESP_ERR_NOT_SUPPORTED)
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Unsupported battery action");
        httpd_resp_set_status(request, "409 Conflict");
        return httpd_resp_sendstr(request, "Battery control unavailable");
    }
    return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Unknown battery action");
}
}

void register_battery_http(httpd_handle_t server)
{
    const httpd_uri_t routes[] = {
        {.uri = "/battery", .method = HTTP_GET, .handler = page, .user_ctx = nullptr},
        {.uri = "/api/battery", .method = HTTP_GET, .handler = state, .user_ctx = nullptr},
        {.uri = "/api/battery", .method = HTTP_POST, .handler = command, .user_ctx = nullptr},
    };
    for (const auto &route : routes) ESP_ERROR_CHECK(httpd_register_uri_handler(server, &route));
}
}
