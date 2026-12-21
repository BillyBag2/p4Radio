#include "rfid.hpp"
#include "button_audio.hpp"
#include "station_catalog.hpp"
#include "station_rules.hpp"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cstdint>
#include <algorithm>
#include <array>
#include <cstring>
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
    Command = 0x01, ComIrq = 0x04, Error = 0x06, Status2 = 0x08, FifoData = 0x09,
    FifoLevel = 0x0a, Control = 0x0c, BitFraming = 0x0d,
    TxMode = 0x12, RxMode = 0x13, TxControl = 0x14, TxAsk = 0x15,
    Version = 0x37,
};

struct ProgramJob {
    char uid[30]{};
    char station[97]{};
    bool erase = false;
};

// Data blocks in three sectors. The manufacturer block and sector trailers
// are excluded from every write and erase.
constexpr std::array<uint8_t, 9> kBlocks{4, 5, 6, 8, 9, 10, 12, 13, 14};
constexpr std::array<uint8_t, 4> kMagic{'P', '4', 'R', 'D'};
constexpr size_t kHeaderSize = 8;
using CardData = std::array<uint8_t, kBlocks.size() * 16>;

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

void append_crc(std::span<uint8_t> frame)
{
    const size_t payload_size = frame.size() - 2;
    const uint16_t crc = crc_a(frame.first(payload_size));
    frame[payload_size] = crc & 0xff;
    frame[payload_size + 1] = crc >> 8;
}

bool valid_crc(std::span<const uint8_t> frame)
{
    const size_t size = frame.size();
    return crc_a(frame.first(size - 2)) == (frame[size - 2] | (frame[size - 1] << 8));
}

void decode_card(const CardData &data, RfidStatus &tag)
{
    if (std::ranges::all_of(data, [](uint8_t byte) { return byte == 0; })) {
        tag.card = RfidCard::Blank;
        return;
    }
    if (!std::ranges::equal(kMagic, std::span(data).first<4>()) || data[4] != 1) {
        tag.card = RfidCard::Other;
        return;
    }
    tag.card = RfidCard::Incomplete;
    const size_t length = data[5];
    if (length >= sizeof(tag.station)) return;
    const auto name = std::string_view(reinterpret_cast<const char *>(data.data() + kHeaderSize), length);
    if (!station_rules::valid_name(name) ||
        crc_a(std::span(data).subspan(kHeaderSize, length)) != (data[6] | (data[7] << 8))) return;
    std::memcpy(tag.station, name.data(), name.size());
    tag.card = RfidCard::Station;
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

    bool scan(RfidStatus &status, const ProgramJob &job, RfidOperation &operation)
    {
        write(TxControl, tx_control_idle_ | kAntennaEnable);
        wait_ms(5);
        uint8_t uid[10];
        RfidStatus tag{.state = RfidState::Scanning};
        const unsigned length = read_uid(uid, tag);
        status.present = length != 0;
        if (length) {
            tag.present = true;
            constexpr char hex[] = "0123456789ABCDEF";
            for (unsigned i = 0; i < length; ++i) {
                tag.uid[3 * i] = hex[uid[i] >> 4];
                tag.uid[3 * i + 1] = hex[uid[i] & 0x0f];
                tag.uid[3 * i + 2] = i + 1 == length ? '\0' : ':';
            }
            if (tag.sak == 0x08) {
                const std::span<const uint8_t, 4> auth_uid(uid + length - 4, 4);
                if (job.uid[0] || std::strcmp(tag.uid, status.uid) ||
                    status.card == RfidCard::Unreadable || reread_) {
                    read_station_card(tag, auth_uid, job, operation);
                } else {
                    tag.card = status.card;
                    std::memcpy(tag.station, status.station, sizeof(tag.station));
                }
            } else {
                tag.card = RfidCard::Unsupported;
            }
            status = tag;
        }
        if (job.uid[0] && operation == RfidOperation::Pending) operation = RfidOperation::Rejected;
        reread_ = !length;
        write(Status2, read(Status2) & ~0x08); // Stop MIFARE Crypto1 before the next selection.
        write(TxControl, tx_control_idle_);
        return !failed_;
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

    bool exchange(std::span<const uint8_t> tx, std::span<uint8_t> rx,
                  uint8_t last_bits = 0, uint8_t rx_bits = 0)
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
            read(FifoLevel) == rx.size() && (read(Control) & 7) == rx_bits;
        if (complete) {
            for (auto &byte : rx) byte = read(FifoData);
        }
        write(Command, 0x00);
        return complete && !failed_;
    }

    bool authenticate(uint8_t block, std::span<const uint8_t, 4> uid)
    {
        // Use the transport Key A on blank cards dedicated to p4Radio.
        const uint8_t frame[] = {0x60, block, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                 uid[0], uid[1], uid[2], uid[3]};
        write(Command, 0);
        write(ComIrq, 0x7f);
        write(FifoLevel, 0x80);
        for (uint8_t byte : frame) write(FifoData, byte);
        write(Command, 0x0e); // MFAuthent.
        const int64_t deadline = esp_timer_get_time() + 35'000;
        uint8_t irq = 0;
        while (!failed_ && esp_timer_get_time() < deadline) {
            irq = read(ComIrq);
            if (irq & 0x12) break;
            vTaskDelay(1);
        }
        const bool authenticated = (irq & 0x10) && !(irq & 0x02) && (read(Status2) & 0x08);
        write(Command, 0);
        return authenticated && !failed_;
    }

    bool read_block(uint8_t block, std::span<uint8_t, 16> data)
    {
        uint8_t frame[] = {0x30, block, 0, 0};
        append_crc(frame);
        uint8_t response[18];
        if (!exchange(frame, response) || !valid_crc(response)) return false;
        std::copy_n(response, data.size(), data.begin());
        return true;
    }

    bool write_block(uint8_t block, std::span<const uint8_t, 16> data)
    {
        uint8_t address[] = {0xa0, block, 0, 0};
        append_crc(address);
        uint8_t ack[1];
        if (!exchange(address, ack, 0, 4) || (ack[0] & 0x0f) != 0x0a) return false;
        uint8_t frame[18];
        std::ranges::copy(data, frame);
        append_crc(frame);
        return exchange(frame, ack, 0, 4) && (ack[0] & 0x0f) == 0x0a;
    }

    bool read_card(CardData &data, std::span<const uint8_t, 4> uid)
    {
        for (size_t i = 0; i < kBlocks.size(); ++i) {
            if (i % 3 == 0 && !authenticate(kBlocks[i], uid)) return false;
            if (!read_block(kBlocks[i], std::span(data).subspan(i * 16).first<16>())) return false;
        }
        return true;
    }

    bool update_card(const CardData &data, std::span<const uint8_t, 4> uid)
    {
        const auto header = std::span(data).first<16>();
        // Invalidate the record before changing the remaining blocks.
        std::array<uint8_t, 16> incomplete{};
        std::ranges::copy(kMagic, incomplete.begin());
        incomplete[4] = 1;
        if (!authenticate(kBlocks[0], uid) || !write_block(kBlocks[0], incomplete)) return false;
        for (size_t i = 1; i < kBlocks.size(); ++i) {
            if ((i == 1 || i % 3 == 0) && !authenticate(kBlocks[i], uid)) return false;
            if (!write_block(kBlocks[i], std::span(data).subspan(i * 16).first<16>())) return false;
        }
        return authenticate(kBlocks[0], uid) && write_block(kBlocks[0], header);
    }

    void read_station_card(RfidStatus &tag, std::span<const uint8_t, 4> uid,
                           const ProgramJob &job, RfidOperation &operation)
    {
        CardData data{};
        tag.card = RfidCard::Unreadable;
        if (!read_card(data, uid)) return;
        decode_card(data, tag);
        if (!job.uid[0] || std::strcmp(tag.uid, job.uid)) return;
        const bool allowed = job.erase ? tag.card == RfidCard::Station || tag.card == RfidCard::Incomplete
                                       : tag.card == RfidCard::Blank;
        if (!allowed) return;

        CardData expected{};
        if (!job.erase) {
            const size_t length = std::strlen(job.station);
            std::ranges::copy(kMagic, expected.begin());
            expected[4] = 1;
            expected[5] = length;
            std::memcpy(expected.data() + kHeaderSize, job.station, length);
            const uint16_t crc = crc_a(std::span(expected).subspan(kHeaderSize, length));
            expected[6] = crc & 0xff;
            expected[7] = crc >> 8;
        }
        if (!update_card(expected, uid) || !read_card(data, uid) || data != expected) {
            operation = RfidOperation::Failed;
            tag.card = RfidCard::Unreadable;
            tag.station[0] = '\0';
            return;
        }
        tag.station[0] = '\0';
        decode_card(data, tag);
        operation = job.erase ? RfidOperation::Erased : RfidOperation::Written;
    }

    RfidModel read_ntag_model()
    {
        uint8_t command[] = {0x60, 0, 0}; // GET_VERSION followed by CRC-A.
        const uint16_t crc = crc_a({command, 1});
        command[1] = crc & 0xff;
        command[2] = crc >> 8;
        uint8_t version[10];
        if (!exchange(command, version) ||
            crc_a({version, 8}) != (version[8] | (version[9] << 8)) ||
            version[0] != 0x00 || version[1] != 0x04 || version[2] != 0x04 ||
            version[3] != 0x02 || version[4] != 0x01 || version[5] != 0x00 ||
            version[7] != 0x03) return RfidModel::Unknown;

        switch (version[6]) {
        case 0x0f: return RfidModel::Ntag213;
        case 0x11: return RfidModel::Ntag215;
        case 0x13: return RfidModel::Ntag216;
        default: return RfidModel::Unknown;
        }
    }

    unsigned read_uid(std::span<uint8_t, 10> uid, RfidStatus &status)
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
            if (!more) {
                const uint16_t answer = atqa[0] | (atqa[1] << 8);
                const auto model = answer == 0x0044 && sak[0] == 0
                    ? read_ntag_model() : RfidModel::Unknown;
                if (failed_) return 0;
                status.atqa = answer;
                status.sak = sak[0];
                status.model = model;
                return length;
            }
        }
        return 0;
    }

    spi_device_handle_t device_ = nullptr;
    bool bus_started_ = false;
    bool failed_ = false;
    uint8_t tx_control_idle_ = 0;
    bool reread_ = true;
};

portMUX_TYPE status_lock = portMUX_INITIALIZER_UNLOCKED;
RfidStatus status;
ProgramJob pending_job;
RfidOperation operation_result = RfidOperation::Idle;
unsigned requested_session = 0;
TaskHandle_t worker = nullptr; // Accessed at startup and by the HTTP task.

bool publish(unsigned session, const RfidStatus &update)
{
    portENTER_CRITICAL(&status_lock);
    const bool current = session == requested_session && status.state != RfidState::Off;
    if (current) {
        status = update;
        status.operation = operation_result;
    }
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
        char last_present_uid[30]{};
        unsigned misses = 0;
        if (!reader.start()) reading.state = RfidState::Error;
        while (publish(session, reading) && reading.state == RfidState::Scanning) {
            ProgramJob job;
            portENTER_CRITICAL(&status_lock);
            if (session == requested_session) job = pending_job;
            portEXIT_CRITICAL(&status_lock);

            auto operation = RfidOperation::Pending;
            if (!reader.scan(reading, job, operation)) reading.state = RfidState::Error;
            bool save = false;
            portENTER_CRITICAL(&status_lock);
            const bool current = requested_session == session;
            if (current && (job.uid[0] || (reading.state == RfidState::Error && pending_job.uid[0]))) {
                pending_job = {};
                operation_result = reading.state == RfidState::Error ? RfidOperation::Failed : operation;
            }
            if (reading.present) {
                misses = 0;
                if (reading.card != RfidCard::Unreadable && std::strcmp(last_present_uid, reading.uid)) {
                    std::strcpy(last_present_uid, reading.uid);
                    if (session == requested_session && reading.state == RfidState::Scanning &&
                        !job.uid[0] && reading.card == RfidCard::Station &&
                        select_enabled_station_by_name(reading.station)) {
                        g_playback_requested.store(true);
                        if (g_sleep_requested.load()) g_resume_requested.store(true);
                        save = true;
                    }
                }
            } else if (misses < 2 && ++misses == 2) {
                last_present_uid[0] = '\0';
            }
            if (current) {
                status = reading;
                status.operation = operation_result;
            }
            portEXIT_CRITICAL(&status_lock);
            if (save) request_preferences_save();
            if (!current || reading.state == RfidState::Error) break;
            ulTaskNotifyTake(pdTRUE, kPollInterval);
        }
    }
}
}

esp_err_t board_rfid_enable(bool enable)
{
    if (enable && !worker &&
        xTaskCreate(poll_reader, "rfid", 4096, nullptr, tskIDLE_PRIORITY + 1, &worker) != pdPASS) {
        portENTER_CRITICAL(&status_lock);
        status = {.state = RfidState::Error};
        portEXIT_CRITICAL(&status_lock);
        return ESP_ERR_NO_MEM;
    }

    portENTER_CRITICAL(&status_lock);
    const bool change = enable
        ? (status.state == RfidState::Off || status.state == RfidState::Error)
        : status.state != RfidState::Off;
    if (change) {
        ++requested_session;
        status = {.state = enable ? RfidState::Starting : RfidState::Off};
        pending_job = {};
        operation_result = RfidOperation::Idle;
    }
    portEXIT_CRITICAL(&status_lock);
    if (change && worker) xTaskNotifyGive(worker);
    return ESP_OK;
}

esp_err_t board_rfid_program(const char *uid, const char *station, bool erase)
{
    if (!erase && !station_rules::valid_name(station)) return ESP_ERR_INVALID_ARG;
    portENTER_CRITICAL(&status_lock);
    const bool allowed = erase ? status.card == RfidCard::Station || status.card == RfidCard::Incomplete
                               : status.card == RfidCard::Blank;
    const bool ready = status.state == RfidState::Scanning && status.present &&
        allowed && operation_result != RfidOperation::Pending && !std::strcmp(uid, status.uid);
    if (ready) {
        std::strcpy(pending_job.uid, uid);
        std::strcpy(pending_job.station, station);
        pending_job.erase = erase;
        operation_result = status.operation = RfidOperation::Pending;
    }
    portEXIT_CRITICAL(&status_lock);
    if (ready) xTaskNotifyGive(worker);
    return ready ? ESP_OK : ESP_ERR_INVALID_STATE;
}
RfidStatus board_rfid_status()
{
    portENTER_CRITICAL(&status_lock);
    const auto snapshot = status;
    portEXIT_CRITICAL(&status_lock);
    return snapshot;
}
}
