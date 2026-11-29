#pragma once

#include "esp_http_server.h"

namespace p4radio {

enum class RfidState { Off, Starting, Scanning, Error };

struct RfidStatus {
    RfidState state = RfidState::Off;
    char uid[30]{}; // Up to ten hexadecimal bytes separated by colons.
};

// Commands are issued by the HTTP task. SPI is owned by the board worker.
esp_err_t board_rfid_enable(bool enable);
RfidStatus board_rfid_status();
void register_rfid_http(httpd_handle_t server);

}
