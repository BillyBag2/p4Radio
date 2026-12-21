#pragma once

#include "esp_err.h"
#include "esp_http_server.h"
#include <optional>

namespace p4radio {
struct BatteryCapabilities {
    bool voltage = false;
    bool percentage = false;
    bool current = false;
    bool charge_enable = false;
    bool charge_rate = false;
};

struct BatteryStatus {
    std::optional<int> millivolts;
    std::optional<int> percentage;
    std::optional<int> milliamps; // Positive while discharging.
    std::optional<bool> present;
    std::optional<bool> charge_enabled;
    std::optional<bool> high_rate;
};

enum class BatteryCommand { Enable, Disable, LowRate, HighRate };

BatteryCapabilities board_battery_capabilities();
// Initialise after board_init(). The HTTP server serialises later reads and commands.
esp_err_t board_battery_init();
esp_err_t board_battery_read(BatteryStatus &status);
esp_err_t board_battery_command(BatteryCommand command);
void register_battery_http(httpd_handle_t server);
}
