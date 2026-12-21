#include "battery.hpp"

namespace p4radio {
BatteryCapabilities board_battery_capabilities() { return {}; }
esp_err_t board_battery_init() { return ESP_OK; }
esp_err_t board_battery_read(BatteryStatus &) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t board_battery_command(BatteryCommand) { return ESP_ERR_NOT_SUPPORTED; }
} // namespace p4radio
