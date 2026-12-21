#include "rfid.hpp"
#include "radio.hpp"
#include "cJSON.h"
#include "esp_log.h"
#include "nvs.h"

#include <cstdio>
#include <cstring>
#include <memory>

extern const char rfid_html[] asm("_binary_rfid_html_start");

namespace p4radio {
namespace {
constexpr char kMasterKey[] = "rfid_enabled";

esp_err_t save_rfid_preference(bool enable)
{
    nvs_handle_t handle;
    auto result = nvs_open("p4radio", NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_u8(handle, kMasterKey, enable);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result;
}

std::string current_station()
{
    const auto station = station_copy(g_station.load());
    if (station.enabled && station.id && station.id == g_station_token.load()) return station.name;
    return {};
}

esp_err_t page(httpd_req_t *request)
{
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    return httpd_resp_sendstr(request, rfid_html);
}

const char *tag_type(const RfidStatus &tag)
{
    switch (tag.model) {
    case RfidModel::Ntag213: return "NTAG213";
    case RfidModel::Ntag215: return "NTAG215";
    case RfidModel::Ntag216: return "NTAG216";
    case RfidModel::Unknown: break;
    }

    // These activation signatures can be shared by several chips.
    if (tag.sak & 0x20) return "ISO/IEC 14443-4 Type A";
    switch (tag.sak) {
    case 0x00:
        if (tag.atqa == 0x0044) return "NTAG / MIFARE Ultralight compatible";
        break;
    case 0x08: return "MIFARE Classic 1K compatible";
    case 0x09: return "MIFARE Mini compatible";
    case 0x18: return "MIFARE Classic 4K compatible";
    }
    return "ISO/IEC 14443 Type A (model unknown)";
}

esp_err_t state(httpd_req_t *request)
{
    const auto status = board_rfid_status();
    constexpr const char *states[] = {"off", "starting", "scanning", "error"};
    constexpr const char *cards[] = {"none", "unsupported", "unreadable", "blank", "station", "other", "incomplete"};
    constexpr const char *operations[] = {"idle", "pending", "written", "erased", "rejected", "failed"};
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> body(cJSON_CreateObject(), cJSON_Delete);
    const auto station = current_station();
    if (!body ||
        !cJSON_AddStringToObject(body.get(), "state", states[static_cast<unsigned>(status.state)]) ||
        !cJSON_AddBoolToObject(body.get(), "present", status.present) ||
        !cJSON_AddStringToObject(body.get(), "card", cards[static_cast<unsigned>(status.card)]) ||
        !cJSON_AddStringToObject(body.get(), "operation", operations[static_cast<unsigned>(status.operation)]) ||
        !cJSON_AddStringToObject(body.get(), "currentStation", station.c_str()) ||
        !cJSON_AddStringToObject(body.get(), "station", status.station))
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    if (status.uid[0]) {
        char atqa[7], sak[5];
        std::snprintf(atqa, sizeof(atqa), "0x%04X", static_cast<unsigned>(status.atqa));
        std::snprintf(sak, sizeof(sak), "0x%02X", static_cast<unsigned>(status.sak));
        if (!cJSON_AddStringToObject(body.get(), "uid", status.uid) ||
            !cJSON_AddStringToObject(body.get(), "type", tag_type(status)) ||
            !cJSON_AddStringToObject(body.get(), "atqa", atqa) ||
            !cJSON_AddStringToObject(body.get(), "sak", sak))
            return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    std::unique_ptr<char, decltype(&cJSON_free)> json(cJSON_PrintUnformatted(body.get()), cJSON_free);
    if (!json) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, json.get());
}

esp_err_t conflict(httpd_req_t *request, const char *message)
{
    httpd_resp_set_status(request, "409 Conflict");
    return httpd_resp_sendstr(request, message);
}

esp_err_t command(httpd_req_t *request)
{
    char action[8]{};
    if (request->content_len ||
        httpd_req_get_hdr_value_str(request, "X-RFID-Action", action, sizeof(action)) != ESP_OK)
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Missing RFID action");

    const bool erase = std::strcmp(action, "erase") == 0;
    if (erase || std::strcmp(action, "write") == 0) {
        char uid[30]{};
        if (httpd_req_get_hdr_value_str(request, "X-RFID-UID", uid, sizeof(uid)) != ESP_OK)
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Missing target tag UID");
        const auto station = erase ? std::string{} : current_station();
        if (!erase && station.empty()) return conflict(request, "Select an enabled station first");
        if (board_rfid_program(uid, station.c_str(), erase) != ESP_OK)
            return conflict(request, "Present the same eligible card and try again");
        return state(request);
    }

    const bool enable = std::strcmp(action, "enable") == 0;
    if (!enable && std::strcmp(action, "disable"))
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Unknown RFID action");
    const auto status = board_rfid_status();
    if (!enable && status.operation == RfidOperation::Pending)
        return conflict(request, "Wait for the card operation to finish");
    if (enable != (status.state != RfidState::Off) && save_rfid_preference(enable) != ESP_OK)
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not save RFID preference");
    if (board_rfid_enable(enable) != ESP_OK)
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not start RFID task");
    return state(request);
}
}

void restore_rfid_preference()
{
    nvs_handle_t handle;
    if (nvs_open("p4radio", NVS_READONLY, &handle) != ESP_OK) return;
    uint8_t enabled = 0;
    const auto result = nvs_get_u8(handle, kMasterKey, &enabled);
    nvs_close(handle);
    if (result == ESP_OK && enabled == 1 && board_rfid_enable(true) != ESP_OK)
        ESP_LOGW("RFID", "Could not start RFID task");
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
