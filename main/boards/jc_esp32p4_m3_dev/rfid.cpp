#include "rfid.hpp"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cstdint>
#include <span>

namespace p4radio {
namespace {
constexpr auto kHost = SPI2_HOST;
constexpr auto kSelect = GPIO_NUM_32;
constexpr auto kReset = GPIO_NUM_33;
constexpr auto kClock = GPIO_NUM_47;
constexpr auto kMosi = GPIO_NUM_46;
constexpr auto kMiso = GPIO_NUM_45;
constexpr auto kPollInterval = pdMS_TO_TICKS(500);
constexpr uint8_t kAntennaEnable = 0x03;

// MFRC522 register addresses, before encoding the SPI address byte.
enum Register : uint8_t {
    Command = 0x01, ComIrq = 0x04, Error = 0x06, FifoData = 0x09,
    FifoLevel = 0x0a, Control = 0x0c, BitFraming = 0x0d,
    TxMode = 0x12, RxMode = 0x13, TxControl = 0x14, TxAsk = 0x15,
    Version = 0x37,
};

void wait_ms(unsigned ms)
{
    // Round up, then allow for the partial tick before the first scheduler tick.
    const TickType_t ticks = (ms * configTICK_RATE_HZ + 999) / 1000;
    vTaskDelay(ticks + 1);
}

uint16_t crc_a(std::span<const uint8_t> bytes)
{
    uint16_t crc = 0x6363;
    for (uint8_t byte : bytes) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? 0x8408 : 0);
    }
    return crc;
}

bool configure_reset_pin()
{
    gpio_config_t reset{};
    reset.pin_bit_mask = 1ULL << kReset;
    reset.mode = GPIO_MODE_OUTPUT;
    return gpio_set_level(kReset, 0) == ESP_OK && gpio_config(&reset) == ESP_OK;
}

class Reader {
public:
    bool start()
    {
        spi_bus_config_t bus{};
        bus.mosi_io_num = kMosi;
        bus.miso_io_num = kMiso;
        bus.sclk_io_num = kClock;
        bus.data2_io_num = -1;
        bus.data3_io_num = -1;
        bus.data4_io_num = -1;
        bus.data5_io_num = -1;
        bus.data6_io_num = -1;
        bus.data7_io_num = -1;
        bus.flags = SPICOMMON_BUSFLAG_MASTER;
        if (spi_bus_initialize(kHost, &bus, SPI_DMA_DISABLED) != ESP_OK) return false;
        bus_started_ = true;

        spi_device_interface_config_t device{};
        device.clock_speed_hz = 1'000'000;
        device.spics_io_num = kSelect;
        device.queue_size = 1;
        if (spi_bus_add_device(kHost, &device, &device_) != ESP_OK) return false;

        wait_ms(2);
        if (gpio_set_level(kReset, 1) != ESP_OK) return false;
        wait_ms(50);

        const uint8_t version = read(Version);
        // Allow compatible clones with a different version byte.
        if (failed_ || version == 0 || version == 0xff) return false;
        // Preserve TX2 inversion so the antenna is driven differentially.
        tx_control_idle_ = read(TxControl) & ~kAntennaEnable;
        write(TxControl, tx_control_idle_);
        write(TxMode, 0);
        write(RxMode, 0);
        write(TxAsk, 0x40); // Force 100% ASK for ISO/IEC 14443-A.
        return !failed_;
    }

    ~Reader()
    {
        gpio_set_level(kReset, 0);
        if (device_) spi_bus_remove_device(device_);
        if (bus_started_) spi_bus_free(kHost);
    }

    bool scan(RfidStatus &status)
    {
        write(TxControl, tx_control_idle_ | kAntennaEnable);
        wait_ms(5);
        uint8_t uid[10];
        const unsigned length = read_uid(uid);
        write(TxControl, tx_control_idle_);
        if (failed_) return false;
        if (length) {
            constexpr char hex[] = "0123456789ABCDEF";
            for (unsigned i = 0; i < length; ++i) {
                status.uid[3 * i] = hex[uid[i] >> 4];
                status.uid[3 * i + 1] = hex[uid[i] & 0x0f];
                status.uid[3 * i + 2] = i + 1 == length ? '\0' : ':';
            }
        }
        return true;
    }

private:
    uint8_t transfer(uint8_t address, uint8_t value)
    {
        if (failed_) return 0;
        spi_transaction_t transaction{};
        transaction.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
        transaction.length = 16;
        transaction.tx_data[0] = address;
        transaction.tx_data[1] = value;
        failed_ = spi_device_polling_transmit(device_, &transaction) != ESP_OK;
        return transaction.rx_data[1];
    }

    uint8_t read(Register reg) { return transfer(0x80 | (reg << 1), 0); }
    void write(Register reg, uint8_t value) { transfer(reg << 1, value); }

    bool exchange(std::span<const uint8_t> tx, std::span<uint8_t> rx, uint8_t last_bits = 0)
    {
        write(Command, 0x00); // Idle.
        write(ComIrq, 0x7f);
        write(FifoLevel, 0x80);
        for (uint8_t byte : tx) write(FifoData, byte);
        write(BitFraming, last_bits);
        write(Command, 0x0c); // Transceive.
        write(BitFraming, 0x80 | last_bits);

        const int64_t deadline = esp_timer_get_time() + 25'000;
        uint8_t irq = 0;
        while (!failed_ && esp_timer_get_time() < deadline) {
            irq = read(ComIrq);
            if (irq & 0x32) break; // Receive, idle or error.
            vTaskDelay(1);
        }
        const bool complete = !failed_ && (irq & 0x20) && !(read(Error) & 0xdf) &&
            read(FifoLevel) == rx.size() && !(read(Control) & 7);
        if (complete) {
            for (auto &byte : rx) byte = read(FifoData);
        }
        write(Command, 0x00);
        return complete && !failed_;
    }

    unsigned read_uid(std::span<uint8_t, 10> uid)
    {
        const uint8_t request[] = {0x26}; // Seven-bit REQA.
        uint8_t atqa[2];
        if (!exchange(request, atqa, 7)) return 0;

        // Present one tag at a time. Reject collisions and check the BCC and SAK CRC.
        unsigned length = 0;
        for (uint8_t cascade : {0x93, 0x95, 0x97}) {
            uint8_t select[9] = {cascade, 0x20};
            std::span<uint8_t> serial(select + 2, 5);
            if (!exchange({select, 2}, serial) ||
                (serial[0] ^ serial[1] ^ serial[2] ^ serial[3]) != serial[4]) return 0;

            select[1] = 0x70;
            const uint16_t crc = crc_a({select, 7});
            select[7] = crc & 0xff;
            select[8] = crc >> 8;
            uint8_t sak[3];
            if (!exchange(select, sak) || crc_a({sak, 1}) != (sak[1] | (sak[2] << 8))) return 0;
            const bool more = (sak[0] & 0x04) != 0;
            if (more && (cascade == 0x97 || serial[0] != 0x88)) return 0;
            for (unsigned i = more ? 1 : 0; i < 4; ++i) uid[length++] = serial[i];
            if (!more) return length;
        }
        return 0;
    }

    spi_device_handle_t device_ = nullptr;
    bool bus_started_ = false;
    bool failed_ = false;
    uint8_t tx_control_idle_ = 0;
};

portMUX_TYPE status_lock = portMUX_INITIALIZER_UNLOCKED;
RfidStatus status;
unsigned requested_session = 0;
TaskHandle_t worker = nullptr; // Accessed only by the HTTP task.

bool publish(unsigned session, const RfidStatus &update)
{
    portENTER_CRITICAL(&status_lock);
    const bool current = session == requested_session && status.state != RfidState::Off;
    if (current) status = update;
    portEXIT_CRITICAL(&status_lock);
    return current;
}

void poll_reader(void *)
{
    // Keep the reset output reserved and low between sessions. Configuring an
    // already reserved output again triggers the ESP-IDF GPIO conflict warning.
    bool reset_configured = false;
    for (;;) {
        portENTER_CRITICAL(&status_lock);
        const unsigned session = requested_session;
        const bool starting = status.state == RfidState::Starting;
        portEXIT_CRITICAL(&status_lock);
        if (!starting) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }

        if (!reset_configured) reset_configured = configure_reset_pin();
        if (!reset_configured) {
            publish(session, {.state = RfidState::Error});
            continue;
        }

        Reader reader;
        RfidStatus reading{.state = RfidState::Scanning};
        if (!reader.start()) reading.state = RfidState::Error;
        while (publish(session, reading) && reading.state == RfidState::Scanning) {
            if (!reader.scan(reading)) reading.state = RfidState::Error;
            if (!publish(session, reading) || reading.state == RfidState::Error) break;
            ulTaskNotifyTake(pdTRUE, kPollInterval);
        }
    }
}
}

esp_err_t board_rfid_enable(bool enable)
{
    if (enable && !worker &&
        xTaskCreate(poll_reader, "rfid", 3072, nullptr, tskIDLE_PRIORITY + 1, &worker) != pdPASS)
        return ESP_ERR_NO_MEM;

    portENTER_CRITICAL(&status_lock);
    const bool change = enable
        ? (status.state == RfidState::Off || status.state == RfidState::Error)
        : status.state != RfidState::Off;
    if (change) {
        ++requested_session;
        status = {.state = enable ? RfidState::Starting : RfidState::Off};
    }
    portEXIT_CRITICAL(&status_lock);
    if (change) xTaskNotifyGive(worker);
    return ESP_OK;
}

RfidStatus board_rfid_status()
{
    portENTER_CRITICAL(&status_lock);
    const auto snapshot = status;
    portEXIT_CRITICAL(&status_lock);
    return snapshot;
}
}
