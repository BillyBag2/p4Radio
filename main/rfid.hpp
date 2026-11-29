#pragma once

#include "esp_http_server.h"
#include <cstdint>

namespace p4radio {

enum class RfidState { Off, Starting, Scanning, Error };
enum class RfidModel { Unknown, Ntag213, Ntag215, Ntag216 };
enum class RfidCard { None, Unsupported, Unreadable, Blank, Station, Other, Incomplete };
enum class RfidOperation { Idle, Pending, Written, Erased, Rejected, Failed };

struct RfidStatus {
    RfidState state = RfidState::Off;
    char uid[30]{}; // Up to ten hexadecimal bytes separated by colons.
    uint16_t atqa = 0;
    uint8_t sak = 0;
    RfidModel model = RfidModel::Unknown;
    bool present = false;
    RfidCard card = RfidCard::None;
    RfidOperation operation = RfidOperation::Idle;
    char station[97]{};
};

// Commands are issued by the HTTP task. SPI is owned by the board worker.
esp_err_t board_rfid_enable(bool enable);
RfidStatus board_rfid_status();
esp_err_t board_rfid_program(const char *uid, const char *station, bool erase);
void restore_rfid_preference();
void register_rfid_http(httpd_handle_t server);

}
