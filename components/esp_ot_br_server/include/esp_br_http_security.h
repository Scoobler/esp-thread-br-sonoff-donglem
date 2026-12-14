/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stdbool.h>

bool esp_br_settings_http_origin_allowed(const char *origin, const char *host, const char *fetch_site);
bool esp_br_settings_http_json_content_type(const char *content_type);
