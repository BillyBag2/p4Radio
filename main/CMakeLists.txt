include(${CMAKE_CURRENT_LIST_DIR}/../cmake/boards.cmake)
set(BOARD_SOURCE "boards/${MY_BOARD}/board.cpp")
set(BOARD_EXTRA_SOURCES "boards/${MY_BOARD}/battery.cpp")
set(DISPLAY_SOURCES)
set(DISPLAY_ASSETS)
set(ADVANCED_TAB "")
set(RFID_TAB "")
set(ENCODER_TAB "")
set(BOARD_WEB_ASSETS)
if(BOARD_WIFI_HOSTED)
    list(APPEND BOARD_REQUIRES esp_wifi_remote esp_hosted)
endif()
if(BOARD_HEADLESS_DEFAULT AND NOT "$ENV{P4RADIO_HEADLESS}" STREQUAL "ON")
    message(FATAL_ERROR "Board '${MY_BOARD}' is headless-only; select a headless project configuration")
endif()
if(NOT "$ENV{P4RADIO_HEADLESS}" STREQUAL "ON")
    list(APPEND DISPLAY_SOURCES "display.cpp" "display_skin.cpp" "display_skin_square.cpp"
                               "display_skin_circular.cpp" "display_skin_retro.cpp" "advanced.cpp")
    set(advanced_page "${CMAKE_CURRENT_BINARY_DIR}/advanced.html")
    list(APPEND DISPLAY_ASSETS "${advanced_page}" "web/advanced.js")
    list(APPEND BOARD_REQUIRES driver fatfs sdmmc lvgl ${BOARD_DISPLAY_REQUIRES_${MY_BOARD}})
    set(ADVANCED_TAB [[<a href="/advanced">Advanced</a>]])
endif()
if(MY_BOARD STREQUAL "jc_esp32p4_m3_dev")
    list(APPEND BOARD_REQUIRES esp_adc esp_driver_gpio esp_driver_spi)
    list(APPEND BOARD_EXTRA_SOURCES "boards/jc_esp32p4_m3_dev/rfid.cpp" "rfid_web.cpp"
                                   "boards/jc_esp32p4_m3_dev/encoder.cpp" "encoder_web.cpp")
    set(RFID_TAB [[<a href="/rfid">RFID</a>]])
    set(ENCODER_TAB [[<a href="/encoder">Encoder</a>]])
    set(rfid_page "${CMAKE_CURRENT_BINARY_DIR}/rfid.html")
    set(encoder_page "${CMAKE_CURRENT_BINARY_DIR}/encoder.html")
    list(APPEND BOARD_WEB_ASSETS "${rfid_page}" "${encoder_page}")
elseif(MY_BOARD STREQUAL "waveshare185c")
    list(APPEND BOARD_REQUIRES esp_adc)
    list(APPEND BOARD_EXTRA_SOURCES "boards/waveshare185c/panel_init.c")
elseif(MY_BOARD STREQUAL "esp32_4848s040")
    list(APPEND BOARD_EXTRA_SOURCES "boards/esp32_4848s040/panel_init.c"
                                    "boards/esp32_4848s040/speaker.cpp")
endif()
if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/${BOARD_SOURCE}")
    message(FATAL_ERROR "Missing implementation for board '${MY_BOARD}'")
endif()

set(battery_page "${CMAKE_CURRENT_BINARY_DIR}/battery.html")
set(control_page "${CMAKE_CURRENT_BINARY_DIR}/control.html")
set(stations_page "${CMAKE_CURRENT_BINARY_DIR}/stations.html")
idf_component_register(SRCS "${BOARD_SOURCE}" ${BOARD_EXTRA_SOURCES} ${DISPLAY_SOURCES} "main.cpp" "radio_state.cpp" "settings.cpp" "network.cpp"
                         "streams.cpp" "stream_input.cpp" "radio_browser_dns.cpp" "station_catalog.cpp" "station_web.cpp"
                         "playback.cpp" "button_audio.cpp" "radio_control.cpp" "battery_web.cpp"
                    INCLUDE_DIRS "."
                    EMBED_TXTFILES "${battery_page}" "${control_page}" "${stations_page}" "web/stations.js" "web/stations.css" "web/navigation.css" ${DISPLAY_ASSETS} ${BOARD_WEB_ASSETS}
                    REQUIRES esp_wifi esp_event esp_netif lwip esp_http_server esp_http_client nvs_flash esp_timer mbedtls esp_codec_dev esp_audio_codec ${BOARD_REQUIRES})
configure_file("web/battery.html" "${battery_page}" @ONLY)
configure_file("web/control.html" "${control_page}" @ONLY)
configure_file("web/stations.html" "${stations_page}" @ONLY)
if(rfid_page)
    configure_file("web/rfid.html" "${rfid_page}" @ONLY)
    configure_file("web/encoder.html" "${encoder_page}" @ONLY)
endif()
if(advanced_page)
    configure_file("web/advanced.html" "${advanced_page}" @ONLY)
endif()

target_compile_definitions(${COMPONENT_LIB} PRIVATE ${MY_BOARD_DEFINE}=1 P4RADIO_WIFI_HOSTED=${BOARD_WIFI_HOSTED}
                           P4RADIO_HEADLESS=$<BOOL:$ENV{P4RADIO_HEADLESS}>)

# LVGL 9.6 marks several legacy headers as deprecated with #warning. The
# ESP LVGL adapter 0.6.4 still includes those headers, and IDF treats the
# warnings as errors by default. Keep the warnings visible without failing
# the build until the adapter updates its includes.
if(MY_BOARD STREQUAL "waveshare86")
    idf_component_get_property(esp_lvgl_adapter_lib espressif__esp_lvgl_adapter COMPONENT_LIB)
    target_compile_options(${esp_lvgl_adapter_lib} PRIVATE -Wno-error=cpp)
endif()
