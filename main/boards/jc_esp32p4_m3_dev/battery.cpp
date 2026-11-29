#include "battery_adc.hpp"

namespace p4radio {
namespace {
// GPIO53, R52 (68 k?) over R57 (100 k?).
BatteryAdc battery_adc{ADC_UNIT_2, ADC_CHANNEL_4, 168};
}

BatteryCapabilities board_battery_capabilities() { return {.voltage = true, .percentage = true}; }
esp_err_t board_battery_init() { return battery_adc.init(); }
esp_err_t board_battery_read(BatteryStatus &status) { return battery_adc.read(status); }
esp_err_t board_battery_command(BatteryCommand) { return ESP_ERR_NOT_SUPPORTED; }
}
