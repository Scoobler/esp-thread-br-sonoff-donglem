#pragma once
#include "cJSON.h"
bool dongle_m_settings_add_rcp_status(cJSON *);
bool dongle_m_settings_in_rcp_fault_hold(void);
bool dongle_m_settings_rcp_update_active(void);
bool dongle_m_settings_add_usb_readonly(cJSON *);
esp_err_t dongle_m_settings_request_rcp_update(void);
