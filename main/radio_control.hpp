#pragma once
#include "esp_http_server.h"

namespace p4radio {
inline constexpr int kVolumeTestSeconds = 3;
enum class RadioAction { PreviousStation, NextStation, VolumeDown, VolumeUp, Off, Tune, Count, Resume };
void request_radio_action(RadioAction action);
void adjust_radio_volume(int delta);
void register_control_http(httpd_handle_t server);
}
