#include "battery.hpp"

#include <algorithm>
#include "bsp/m5stack_tab5.h"
#include "driver/i2c_master.h"

namespace p4radio {
namespace {
constexpr uint32_t kEnable = IO_EXPANDER_PIN_NUM_7;
constexpr uint32_t kSlow = IO_EXPANDER_PIN_NUM_5; // nCHG_QC_EN is active low.
constexpr int kPresenceMv = 4000;
esp_io_expander_handle_t charger = nullptr;
i2c_master_dev_handle_t monitor = nullptr;
bool charger_ready = false;
bool enable_requested = true;
bool enabled = false;
bool high = false;

esp_err_t read_register(uint8_t address, uint16_t &value)
{
    uint8_t bytes[2]{};
    const auto result = i2c_master_transmit_receive(monitor, &address, 1, bytes, sizeof(bytes), 25);
    if (result == ESP_OK) value = (bytes[0] << 8) | bytes[1];
    return result;
}

esp_err_t read_voltage(int &mv)
{
    if (!monitor) return ESP_ERR_INVALID_STATE;
    uint16_t raw;
    const auto result = read_register(0x02, raw);
    if (result == ESP_OK) mv = raw * 5 / 4; // INA226 bus voltage LSB is 1.25 mV.
    return result;
}

esp_err_t update_enable(bool present)
{
    const bool next = present && enable_requested;
    if (next == enabled) return ESP_OK;
    const auto result = esp_io_expander_set_level(charger, kEnable, next);
    if (result == ESP_OK) enabled = next;
    return result;
}
}

BatteryCapabilities board_battery_capabilities() { return {true, true, true, true, true}; }

esp_err_t board_battery_init()
{
    charger = bsp_io_expander1_init();
    if (!charger) return ESP_FAIL;
    // The BSP leaves these unused pins high-impedance. The expander requires
    // output direction before writing the latch, so enable drive last.
    auto result = esp_io_expander_set_dir(charger, kEnable | kSlow, IO_EXPANDER_OUTPUT);
    if (result == ESP_OK) result = esp_io_expander_set_level(charger, kEnable, 0);
    if (result == ESP_OK) result = esp_io_expander_set_level(charger, kSlow, 1);
    if (result == ESP_OK)
        result = esp_io_expander_set_output_mode(charger, kEnable | kSlow, IO_EXPANDER_OUTPUT_MODE_PUSH_PULL);
    if (result != ESP_OK) return result;
    charger_ready = true;

    i2c_device_config_t config{};
    config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    config.device_address = 0x41;
    config.scl_speed_hz = 100000;
    result = i2c_master_bus_add_device(bsp_i2c_get_handle(), &config, &monitor);
    if (result != ESP_OK) return result;
    int mv;
    result = read_voltage(mv);
    return result == ESP_OK ? update_enable(mv >= kPresenceMv) : result;
}

esp_err_t board_battery_read(BatteryStatus &status)
{
    int mv;
    auto result = read_voltage(mv);
    if (result != ESP_OK) return result;
    status.present = mv >= kPresenceMv;
    if (charger_ready) {
        result = update_enable(*status.present);
        if (result != ESP_OK) return result;
        status.charge_enabled = enabled;
        status.high_rate = high;
    }
    if (*status.present) {
        status.millivolts = mv;
        status.percentage = std::clamp((mv - 6600) * 100 / (8400 - 6600), 0, 100);
        uint16_t shunt;
        result = read_register(0x01, shunt);
        if (result != ESP_OK) return result;
        // 2.5 µV per count across the 5 mΩ shunt. Positive is discharge.
        status.milliamps = static_cast<int16_t>(shunt) / 2;
    }
    return ESP_OK;
}

esp_err_t board_battery_command(BatteryCommand command)
{
    if (!charger_ready) return ESP_ERR_INVALID_STATE;
    if (command == BatteryCommand::Enable || command == BatteryCommand::Disable) {
        int mv = 0;
        if (command == BatteryCommand::Enable) {
            const auto result = read_voltage(mv);
            if (result != ESP_OK) return result;
            if (mv < kPresenceMv) return ESP_ERR_INVALID_STATE;
        }
        const bool previous = enable_requested;
        enable_requested = command == BatteryCommand::Enable;
        const auto result = update_enable(mv >= kPresenceMv);
        if (result != ESP_OK) enable_requested = previous;
        return result;
    }
    const bool next = command == BatteryCommand::HighRate;
    const auto result = esp_io_expander_set_level(charger, kSlow, !next);
    if (result == ESP_OK) high = next;
    return result;
}
}
