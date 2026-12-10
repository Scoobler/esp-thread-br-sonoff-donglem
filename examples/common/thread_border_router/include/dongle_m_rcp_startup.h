/* SPDX-License-Identifier: CC0-1.0 */

#pragma once

#include "dongle_m_rcp_manager.h"

/* Run the same embedded-RCP manager setup used by Dongle-M app_main. */
esp_err_t dongle_m_rcp_startup_run(dongle_m_rcp_observation_t *observation);
