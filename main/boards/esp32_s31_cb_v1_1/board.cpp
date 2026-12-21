#include "sdkconfig.h"
#include "board.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"

#if !defined(BOARD_ESP32_S31_CB_V1_1) || !defined(CONFIG_IDF_TARGET_ESP32S31)
#error "ESP32-S31_CB_V1.1 requires its board configuration and ESP32-S31"
#endif
#if !P4RADIO_HEADLESS
#error "ESP32-S31_CB_V1.1 is headless"
#endif
namespace p4radio {
namespace {
constexpr char kTag[] = "BOARD";
i2c_master_bus_handle_t i2c_bus = nullptr;
}

void board_init()
{
    ESP_LOGI(kTag, "Initialising ESP32-S31_CB_V1.1 (headless)");
    // Waiken-Smart ESP32-S31 CB V1.1 ES8389 control bus.
    i2c_master_bus_config_t bus{};
    bus.i2c_port = I2C_NUM_0;
    bus.sda_io_num = GPIO_NUM_0;
    bus.scl_io_num = GPIO_NUM_1;
    bus.clk_source = I2C_CLK_SRC_DEFAULT;
    bus.glitch_ignore_cnt = 7;
    bus.flags.enable_internal_pullup = true;
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus, &i2c_bus));
}

esp_codec_dev_handle_t board_speaker_init()
{
    // Waiken-Smart CB V1.1: ES8389 MCLK/BCLK/WS/DOUT 2/3/4/5,
    // with both NS4150B amplifiers enabled by GPIO7.
    static esp_codec_dev_handle_t speaker = nullptr;
    if (speaker) return speaker;

    i2s_chan_handle_t tx = nullptr;
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.auto_clear = true;
    ESP_ERROR_CHECK(i2s_new_channel(&channel, &tx, nullptr));
    i2s_std_config_t config{};
    config.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(24000);
    config.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    config.gpio_cfg.mclk = GPIO_NUM_2;
    config.gpio_cfg.bclk = GPIO_NUM_3;
    config.gpio_cfg.ws = GPIO_NUM_4;
    config.gpio_cfg.dout = GPIO_NUM_5;
    config.gpio_cfg.din = GPIO_NUM_NC;
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx, &config));
    ESP_ERROR_CHECK(i2s_channel_enable(tx));

    audio_codec_i2s_cfg_t data_config{};
    data_config.port = I2S_NUM_0;
    data_config.tx_handle = tx;
    const audio_codec_data_if_t *data = audio_codec_new_i2s_data(&data_config);
    audio_codec_i2c_cfg_t control_config{};
    control_config.port = I2C_NUM_0;
    control_config.addr = ES8389_CODEC_DEFAULT_ADDR;
    control_config.bus_handle = i2c_bus;
    const audio_codec_ctrl_if_t *control = audio_codec_new_i2c_ctrl(&control_config);
    const audio_codec_gpio_if_t *gpio = audio_codec_new_gpio();
    const audio_codec_if_t *codec = nullptr;
    if (data && control && gpio) {
        es8389_codec_cfg_t codec_config{};
        codec_config.ctrl_if = control;
        codec_config.gpio_if = gpio;
        codec_config.codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC;
        codec_config.pa_pin = GPIO_NUM_7;
        codec_config.use_mclk = true;
        codec = es8389_codec_new(&codec_config);
        if (codec) {
            esp_codec_dev_cfg_t device{};
            device.dev_type = ESP_CODEC_DEV_TYPE_OUT;
            device.codec_if = codec;
            device.data_if = data;
            speaker = esp_codec_dev_new(&device);
            if (speaker) {
                // Diagnostic: bypass ES8389 suspend while retaining I2S close/reopen.
                const int result = esp_codec_set_disable_when_closed(speaker, false);
                if (result == ESP_CODEC_DEV_OK)
                    ESP_LOGI(kTag, "ES8389 test: suspend on close disabled");
                else
                    ESP_LOGE(kTag, "ES8389 test: failed to disable suspend (%d)", result);
                return speaker;
            }
        }
    }
    audio_codec_delete_codec_if(codec);
    audio_codec_delete_ctrl_if(control);
    audio_codec_delete_gpio_if(gpio);
    audio_codec_delete_data_if(data);
    i2s_channel_disable(tx);
    i2s_del_channel(tx);
    return nullptr;
}

bool board_speaker_is_mono() { return false; }
} // namespace p4radio
