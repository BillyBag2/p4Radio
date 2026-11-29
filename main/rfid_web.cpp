#include "rfid.hpp"

#include <cstdio>
#include <cstring>

extern const char rfid_html[] asm("_binary_rfid_html_start");

namespace p4radio {
namespace {
esp_err_t page(httpd_req_t *request)
{
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    return httpd_resp_sendstr(request, rfid_html);
}

esp_err_t state(httpd_req_t *request)
{
    const auto status = board_rfid_status();
    constexpr const char *names[] = {"off", "starting", "scanning", "error"};
    char json[96];
    // UID contains only hexadecimal digits and colons.
    std::snprintf(json, sizeof(json), R"({"state":"%s","uid":"%s"})",
                  names[static_cast<unsigned>(status.state)], status.uid);
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, json);
}

esp_err_t command(httpd_req_t *request)
{
    char action[8]{};
    if (request->content_len ||
        httpd_req_get_hdr_value_str(request, "X-RFID-Action", action, sizeof(action)) != ESP_OK)
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Missing RFID action");

    const bool enable = std::strcmp(action, "enable") == 0;
    if (!enable && std::strcmp(action, "disable") != 0)
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Unknown RFID action");
    if (board_rfid_enable(enable) != ESP_OK)
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not start RFID task");
    return state(request);
}
}

void register_rfid_http(httpd_handle_t server)
{
    const httpd_uri_t routes[] = {
        {.uri = "/rfid", .method = HTTP_GET, .handler = page, .user_ctx = nullptr},
        {.uri = "/api/rfid", .method = HTTP_GET, .handler = state, .user_ctx = nullptr},
        {.uri = "/api/rfid", .method = HTTP_POST, .handler = command, .user_ctx = nullptr},
    };
    for (const auto &route : routes) ESP_ERROR_CHECK(httpd_register_uri_handler(server, &route));
}
}
