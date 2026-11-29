#pragma once

#include "esp_http_server.h"
#include <cstdint>

namespace p4radio {

inline constexpr uint8_t kDefaultVolumeDivisor = 2;
inline constexpr bool valid_volume_divisor(uint8_t value)
{
    return value == 1 || value == 2 || value == 4;
}

struct EncoderSettings {
    bool enabled = false;
    uint8_t volume_divisor = kDefaultVolumeDivisor;
};

EncoderSettings board_encoder_settings();
esp_err_t board_encoder_configure(EncoderSettings settings);
void restore_encoder_settings();
void register_encoder_http(httpd_handle_t server);

}
