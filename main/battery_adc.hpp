#pragma once

#include "battery.hpp"

#include <algorithm>
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"

namespace p4radio {
class BatteryAdc {
public:
    BatteryAdc(adc_unit_t unit, adc_channel_t channel, int divider_percent)
        : unit_(unit), channel_(channel), divider_percent_(divider_percent) {}

    esp_err_t init();
    esp_err_t read(BatteryStatus &status) const;

private:
    static constexpr auto kAttenuation = ADC_ATTEN_DB_12;
    adc_unit_t unit_;
    adc_channel_t channel_;
    int divider_percent_;
    adc_oneshot_unit_handle_t adc_ = nullptr;
    adc_cali_handle_t calibration_ = nullptr;
};

inline esp_err_t BatteryAdc::init()
{
    adc_oneshot_unit_init_cfg_t unit{};
    unit.unit_id = unit_;
    esp_err_t result = adc_oneshot_new_unit(&unit, &adc_);
    if (result != ESP_OK) return result;

    const adc_oneshot_chan_cfg_t channel{.atten = kAttenuation, .bitwidth = ADC_BITWIDTH_DEFAULT};
    result = adc_oneshot_config_channel(adc_, channel_, &channel);
    if (result == ESP_OK) {
        adc_cali_curve_fitting_config_t config{};
        config.unit_id = unit_;
        config.chan = channel_;
        config.atten = kAttenuation;
        config.bitwidth = ADC_BITWIDTH_DEFAULT;
        result = adc_cali_create_scheme_curve_fitting(&config, &calibration_);
    }
    if (result != ESP_OK) {
        adc_oneshot_del_unit(adc_);
        adc_ = nullptr;
    }
    return result;
}

inline esp_err_t BatteryAdc::read(BatteryStatus &status) const
{
    if (!calibration_) return ESP_ERR_INVALID_STATE;
    int total_mv = 0;
    for (int sample = 0; sample < 16; ++sample) {
        int raw, mv;
        esp_err_t result = adc_oneshot_read(adc_, channel_, &raw);
        if (result != ESP_OK) return result;
        result = adc_cali_raw_to_voltage(calibration_, raw, &mv);
        if (result != ESP_OK) return result;
        total_mv += mv;
    }

    const int mv = (total_mv * divider_percent_ + 800) / 1600;
    status.millivolts = mv;
    // The charger can drive BAT+ with the connector empty. There is no presence pin.
    if (mv >= 2500 && mv <= 4400)
        status.percentage = std::clamp((mv - 3300) * 100 / (4200 - 3300), 0, 100);
    return ESP_OK;
}

}
