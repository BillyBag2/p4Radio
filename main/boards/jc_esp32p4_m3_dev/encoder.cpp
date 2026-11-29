#include "encoder.hpp"
#include "radio.hpp"
#include "radio_control.hpp"
#include "button_audio.hpp"

#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <atomic>

namespace p4radio {
namespace {
constexpr auto kSwitch = GPIO_NUM_1;
constexpr auto kData = GPIO_NUM_2;
constexpr auto kClock = GPIO_NUM_20;
constexpr int64_t kDebounceUs = 30'000;
constexpr uint64_t kSampleUs = 1'000;

struct Event {
    unsigned session;
    int direction; // Zero is a button press.
};

std::atomic<unsigned> session{0}; // Odd while enabled.
std::atomic<uint8_t> volume_divisor{kDefaultVolumeDivisor};
QueueHandle_t events = nullptr;
esp_timer_handle_t timer = nullptr;
bool pins_configured = false;

// Sampler state is initialized before starting the timer and owned by its callback.
uint8_t phase = 0;
int movement = 0;
bool raw_pressed = false;
bool stable_pressed = false;
int64_t changed_at = 0;

uint8_t read_phase()
{
    return (gpio_get_level(kClock) << 1) | gpio_get_level(kData);
}

void sample(void *)
{
    const unsigned active = session.load();
    if (!(active & 1)) return;
    const uint8_t next = read_phase();
    if (next != phase) {
        constexpr int8_t direction[] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};
        const int step = direction[(phase << 2) | next];
        phase = next;
        movement = step ? movement + step : 0;
        if (movement == 4 || movement == -4) {
            const Event event{active, movement / 4};
            xQueueSend(events, &event, 0);
            movement = 0;
        }
    }

    const bool pressed = gpio_get_level(kSwitch) == 0;
    if (pressed != raw_pressed) {
        raw_pressed = pressed;
        changed_at = esp_timer_get_time();
    } else if (pressed != stable_pressed && esp_timer_get_time() - changed_at >= kDebounceUs) {
        stable_pressed = pressed;
        if (pressed) {
            const Event event{active, 0};
            xQueueSend(events, &event, 0);
        }
    }
}

void handle_events(void *)
{
    unsigned last_session = 0;
    uint8_t last_divisor = 0;
    int cycles = 0;
    for (;;) {
        Event event;
        if (!xQueueReceive(events, &event, portMAX_DELAY) || event.session != session.load()) continue;
        const uint8_t divisor = volume_divisor.load();
        if (event.session != last_session || divisor != last_divisor) {
            cycles = 0;
            last_session = event.session;
            last_divisor = divisor;
        }
        const bool off = g_sleep_requested.load() && !g_resume_requested.load();
        if (!event.direction) {
            cycles = 0;
            request_radio_action(off ? RadioAction::Resume : RadioAction::Off);
        } else if (off) {
            cycles = 0;
        } else {
            if (cycles * event.direction < 0) cycles = 0;
            cycles += event.direction;
            if (cycles == divisor || cycles == -divisor) {
                request_button_sound();
                adjust_radio_volume(event.direction);
                cycles = 0;
            }
        }
    }
}

esp_err_t prepare()
{
    if (!pins_configured) {
        gpio_config_t inputs{};
        inputs.pin_bit_mask = (1ULL << kSwitch) | (1ULL << kData) | (1ULL << kClock);
        inputs.mode = GPIO_MODE_INPUT;
        inputs.pull_up_en = GPIO_PULLUP_ENABLE;
        const auto result = gpio_config(&inputs);
        if (result != ESP_OK) return result;
        pins_configured = true;
    }
    if (!events) {
        events = xQueueCreate(16, sizeof(Event));
        if (!events) return ESP_ERR_NO_MEM;
        if (xTaskCreate(handle_events, "encoder", 3072, nullptr, tskIDLE_PRIORITY + 1, nullptr) != pdPASS) {
            vQueueDelete(events);
            events = nullptr;
            return ESP_ERR_NO_MEM;
        }
    }
    if (!timer) {
        esp_timer_create_args_t args{};
        args.callback = sample;
        args.name = "encoder";
        args.skip_unhandled_events = true;
        return esp_timer_create(&args, &timer);
    }
    return ESP_OK;
}
}

EncoderSettings board_encoder_settings()
{
    return {.enabled = (session.load() & 1) != 0, .volume_divisor = volume_divisor.load()};
}

esp_err_t board_encoder_configure(EncoderSettings settings)
{
    if (!valid_volume_divisor(settings.volume_divisor)) return ESP_ERR_INVALID_ARG;
    const auto previous = board_encoder_settings();
    if (settings.enabled != previous.enabled) {
        if (settings.enabled) {
            const auto result = prepare();
            if (result != ESP_OK) return result;
            phase = read_phase();
            movement = 0;
            raw_pressed = stable_pressed = gpio_get_level(kSwitch) == 0;
            changed_at = esp_timer_get_time();
            volume_divisor.store(settings.volume_divisor);
            session.fetch_add(1);
            const auto started = esp_timer_start_periodic(timer, kSampleUs);
            if (started != ESP_OK) {
                session.fetch_add(1);
                volume_divisor.store(previous.volume_divisor);
                return started;
            }
        } else {
            const auto stopped = esp_timer_stop_blocking(timer, portMAX_DELAY);
            if (stopped != ESP_OK) return stopped;
            session.fetch_add(1);
        }
    }
    volume_divisor.store(settings.volume_divisor);
    return ESP_OK;
}
}
