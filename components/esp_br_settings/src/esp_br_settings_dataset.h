/*
 * SPDX-FileCopyrightText: 2026 Sonoff Dongle-M OTBR contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"
#include "openthread/dataset.h"
#include "openthread/instance.h"

/* Shared bounded OpenThread acquisition for externally initiated settings work. */
bool esp_br_settings_openthread_lock_acquire(otInstance **instance);

bool esp_br_settings_parse_dataset_tlvs(const char *hex, otOperationalDatasetTlvs *tlvs);
bool esp_br_settings_valid_dataset(const otOperationalDatasetTlvs *tlvs, otOperationalDataset *parsed);

/* Caller holds the OpenThread lock. */
otError esp_br_settings_apply_dataset_locked(otInstance *instance, const otOperationalDatasetTlvs *tlvs,
                                              const char **result);
