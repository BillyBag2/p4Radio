#include "radio_control.hpp"
#include "radio.hpp"
#include "button_audio.hpp"
#include "cJSON.h"
#include "esp_timer.h"
#include <atomic>
#include <algorithm>
#include <cstring>
#include <memory>

extern const char control_html[] asm("_binary_control_html_start");

namespace p4radio {
namespace {
constexpr int kMaxVolumeStepPercent = 5;
constexpr int64_t kVolumeTestUs = kVolumeTestSeconds * 1'000'000LL;

constexpr uint32_t pack_volume(int level, int max_percent)
{
    return (static_cast<uint32_t>(max_percent) << 8) | level;
}

VolumeSettings unpack_volume(uint32_t packed)
{
    return {static_cast<int>(packed & 0xff), static_cast<int>(packed >> 8)};
}

std::atomic<uint32_t> volume_state{pack_volume(kDefaultVolume, 100)};
std::atomic<int64_t> test_deadline_us{0};
esp_timer_handle_t volume_test_timer = nullptr; // Accessed only by the HTTP task.

int max_volume_level(int percent)
{
    return std::clamp(volume_level_at_or_below(percent), kMinVolume, kMaxVolume);
}

bool volume_test_active()
{
    const auto deadline = test_deadline_us.load();
    return deadline != 0 && esp_timer_get_time() < deadline;
}

void refresh_after_volume_test(void *)
{
    request_volume_update();
}

esp_err_t start_volume_test()
{
    if (volume_test_active()) return ESP_ERR_INVALID_STATE;
    if (!volume_test_timer) {
        esp_timer_create_args_t args{};
        args.callback = refresh_after_volume_test;
        args.name = "volume_test";
        const auto created = esp_timer_create(&args, &volume_test_timer);
        if (created != ESP_OK) return created;
    }
    // OFF can cancel an audible preview before its one-shot timer expires.
    if (esp_timer_is_active(volume_test_timer)) esp_timer_stop(volume_test_timer);
    test_deadline_us.store(esp_timer_get_time() + kVolumeTestUs);
    const auto started = esp_timer_start_once(volume_test_timer, kVolumeTestUs);
    if (started != ESP_OK) {
        test_deadline_us.store(0);
        return started;
    }
    request_volume_update();
    return ESP_OK;
}
}

VolumeSettings volume_settings()
{
    return unpack_volume(volume_state.load());
}

void restore_volume_settings(int level, int max_percent)
{
    const int limit = std::clamp(max_percent, volume_percent(kMinVolume), 100);
    volume_state.store(pack_volume(std::clamp(level, kMinVolume, max_volume_level(limit)), limit));
}

int effective_volume_percent()
{
    const auto settings = volume_settings();
    return volume_percent(volume_test_active() ? max_volume_level(settings.max_percent) : settings.level);
}

void adjust_radio_volume(int delta)
{
    auto current = volume_state.load();
    uint32_t next;
    do {
        const auto settings = unpack_volume(current);
        next = pack_volume(std::clamp(settings.level + delta, kMinVolume,
                                      max_volume_level(settings.max_percent)), settings.max_percent);
        if (next == current) return;
    } while (!volume_state.compare_exchange_weak(current, next));
    request_preferences_save();
}

namespace {
void adjust_max_volume(int delta)
{
    auto current = volume_state.load();
    uint32_t next;
    do {
        const auto settings = unpack_volume(current);
        const int limit = std::clamp(settings.max_percent + delta, volume_percent(kMinVolume), 100);
        next = pack_volume(std::min(settings.level, max_volume_level(limit)), limit);
        if (next == current) return;
    } while (!volume_state.compare_exchange_weak(current, next));
    request_preferences_save();
}
}

void request_radio_action(RadioAction action)
{
    if (action == RadioAction::Count) return;
    request_button_sound();
    switch (action) {
    case RadioAction::PreviousStation:
    case RadioAction::NextStation:
        select_adjacent_station(action == RadioAction::PreviousStation ? -1 : 1);
        g_playback_requested.store(true);
        request_preferences_save();
        break;
    case RadioAction::VolumeDown:
    case RadioAction::VolumeUp:
        adjust_radio_volume(action == RadioAction::VolumeDown ? -1 : 1);
        break;
    case RadioAction::Tune:
        g_scan_requested.store(true);
        set_status("Stopping stream for a fresh search");
        break;
    case RadioAction::Off:
        if (test_deadline_us.exchange(0)) request_volume_update();
        g_resume_requested.store(false);
        g_idle_ready.store(false);
        g_playback_requested.store(false);
        g_sleep_requested.store(true);
        break;
    case RadioAction::Resume:
        if (g_sleep_requested.load()) {
            g_resume_requested.store(true);
            set_status("Resuming radio...");
        }
        break;
    case RadioAction::Count:
        break;
    }
}

namespace {
esp_err_t control_page(httpd_req_t *request)
{
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_send(request, control_html, HTTPD_RESP_USE_STRLEN);
}

esp_err_t control_state(httpd_req_t *request)
{
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> state(cJSON_CreateObject(), cJSON_Delete);
    const bool off = g_sleep_requested.load() && !g_resume_requested.load();
    const auto volume = volume_settings();
    const bool testing = volume_test_active();
    if (!state ||
        !cJSON_AddStringToObject(state.get(), "station", selected_station_name().c_str()) ||
        !cJSON_AddStringToObject(state.get(), "status", off ? "Radio is off" : status_copy().c_str()) ||
        !cJSON_AddNumberToObject(state.get(), "volume", volume.level) ||
        !cJSON_AddNumberToObject(state.get(), "maxVolume", kMaxVolume) ||
        !cJSON_AddNumberToObject(state.get(), "volumePercent", volume_percent(volume.level)) ||
        !cJSON_AddNumberToObject(state.get(), "maxVolumePercent", volume.max_percent) ||
        !cJSON_AddNumberToObject(state.get(), "effectiveVolumePercent",
                                volume_percent(testing ? max_volume_level(volume.max_percent) : volume.level)) ||
        !cJSON_AddNumberToObject(state.get(), "minVolumePercent", volume_percent(kMinVolume)) ||
        !cJSON_AddBoolToObject(state.get(), "canTestVolume", !g_sleep_requested.load() && g_playback_requested.load()) ||
        !cJSON_AddBoolToObject(state.get(), "volumeTest", testing) ||
        !cJSON_AddNumberToObject(state.get(), "buffer", g_buffer_percent.load()) ||
        !cJSON_AddNumberToObject(state.get(), "bitrate", g_stream_kbps.load()) ||
        !cJSON_AddBoolToObject(state.get(), "off", off))
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    std::unique_ptr<char, decltype(&cJSON_free)> body(cJSON_PrintUnformatted(state.get()), cJSON_free);
    if (!body) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_send(request, body.get(), HTTPD_RESP_USE_STRLEN);
}

esp_err_t control_action(httpd_req_t *request)
{
    // A custom header keeps cross-origin forms from changing radio state.
    char command[24]{};
    if (request->content_len != 0 ||
        httpd_req_get_hdr_value_str(request, "X-Radio-Action", command, sizeof(command)) != ESP_OK)
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Missing radio action");

    if (!std::strcmp(command, "max-quieter") || !std::strcmp(command, "max-louder")) {
        adjust_max_volume(!std::strcmp(command, "max-louder") ? kMaxVolumeStepPercent : -kMaxVolumeStepPercent);
        return control_state(request);
    }
    if (!std::strcmp(command, "volume-test")) {
        if (g_sleep_requested.load() || !g_playback_requested.load() || volume_test_active()) {
            httpd_resp_set_status(request, "409 Conflict");
            return httpd_resp_sendstr(request, "Start playback and wait for any current test to finish");
        }
        if (start_volume_test() != ESP_OK)
            return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not start volume test");
        return control_state(request);
    }

    constexpr struct { const char *name; RadioAction action; } actions[] = {
        {"previous", RadioAction::PreviousStation}, {"next", RadioAction::NextStation},
        {"quieter", RadioAction::VolumeDown}, {"louder", RadioAction::VolumeUp},
        {"tune", RadioAction::Tune}, {"off", RadioAction::Off}, {"resume", RadioAction::Resume},
    };
    for (const auto &entry : actions) {
        if (std::strcmp(command, entry.name) != 0) continue;
        const bool off = g_sleep_requested.load() && !g_resume_requested.load();
        if (off && (entry.action == RadioAction::VolumeUp || entry.action == RadioAction::VolumeDown)) {
            adjust_radio_volume(entry.action == RadioAction::VolumeDown ? -1 : 1);
            return control_state(request);
        }
        if (off && entry.action != RadioAction::Resume && entry.action != RadioAction::Off) {
            httpd_resp_set_status(request, "409 Conflict");
            return httpd_resp_sendstr(request, "Turn on the radio first");
        }
        if ((entry.action != RadioAction::Off || !off) &&
            (entry.action != RadioAction::Resume || off))
            request_radio_action(entry.action);
        return control_state(request);
    }
    return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Unknown radio action");
}
}

void register_control_http(httpd_handle_t server)
{
    const httpd_uri_t routes[] = {
        {.uri = "/control", .method = HTTP_GET, .handler = control_page, .user_ctx = nullptr},
        {.uri = "/api/control", .method = HTTP_GET, .handler = control_state, .user_ctx = nullptr},
        {.uri = "/api/control", .method = HTTP_POST, .handler = control_action, .user_ctx = nullptr},
    };
    for (const auto &route : routes) ESP_ERROR_CHECK(httpd_register_uri_handler(server, &route));
}
}
