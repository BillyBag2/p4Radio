#include "battery_adc.hpp"

namespace p4radio {
namespace {
// GPIO8, 3:1 divider per the Waveshare Rev2.0 demo.
BatteryAdc battery_adc{ADC_UNIT_1, ADC_CHANNEL_7, 300};
}

BatteryCapabilities board_battery_capabilities() { return {.voltage = true, .percentage = true}; }
esp_err_t board_battery_init() { return battery_adc.init(); }
esp_err_t board_battery_read(BatteryStatus &status) { return battery_adc.read(status); }
esp_err_t board_battery_command(BatteryCommand) { return ESP_ERR_NOT_SUPPORTED; }
}
