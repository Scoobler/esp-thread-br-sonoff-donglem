set(requires esp_ot_cli_extension openthread protocol_examples_common vfs esp_wifi esp_eth esp_rcp_update ot_examples_common nvs_flash driver console mdns spiffs mbedtls json esp_app_format dongle_m_usb_protocol)

if(CONFIG_OPENTHREAD_CLI_OTA)
    list(APPEND requires esp_http_client esp_br_http_ota)
endif()

idf_component_register(SRC_DIRS "src"
                       INCLUDE_DIRS "include"
                       REQUIRES "${requires}"
)

if(CONFIG_OPENTHREAD_BR_SOFTAP_SETUP)
    idf_component_optional_requires(PRIVATE esp_ot_br_server)
endif()

if(CONFIG_ESP_BR_DONGLE_M_WEB_GATE)
    idf_component_optional_requires(PRIVATE esp_ot_br_server spiffs)
endif()

if(CONFIG_ESP_BR_SETTINGS)
    idf_component_optional_requires(PRIVATE esp_br_settings)
endif()

# Keep asynchronous OpenThread CLI vprintf output out of Dongle-M USB frames.
if(CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_M)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=vprintf")
endif()

if(CONFIG_ESP_BR_BOARD_ETH_CH390)
    idf_component_optional_requires(PRIVATE espressif__ch390)
endif()

if(CONFIG_ESP_BR_BOARD_SONOFF_DONGLE_MP10)
    # ESP-IDF unconditionally includes OT_RADIO_CAPS_RECEIVE_TIMING (rx-timing)
    # in s_radio_caps (esp_openthread_radio_spinel.cpp), whereas TI's CC2674P10
    # SimpleLink OpenThread RCP omits it due to an RF sleep-recovery limitation.
    # Wrap ot::Spinel::RadioSpinel::Init(bool, bool, SpinelDriver*, uint16_t, bool)
    # in esp_br_board.c to mask out OT_RADIO_CAPS_RECEIVE_TIMING without
    # patching ESP-IDF; -Wl,-u forces the wrapper to be linked before libopenthread.a.
    # Context: https://github.com/espressif/esp-thread-br/issues/126
    target_link_libraries(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=_ZN2ot6Spinel11RadioSpinel4InitEbbPNS0_12SpinelDriverEtb"
        "-Wl,-u,__wrap__ZN2ot6Spinel11RadioSpinel4InitEbbPNS0_12SpinelDriverEtb")
endif()
