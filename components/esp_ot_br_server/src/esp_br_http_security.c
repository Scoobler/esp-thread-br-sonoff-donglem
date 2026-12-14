/* SPDX-License-Identifier: Apache-2.0 */
#include "esp_br_http_security.h"

#include <string.h>
#include <strings.h>

static bool parse_authority(const char *text, bool origin, char host[160], unsigned *port)
{
    const char *authority = text;
    if (origin) {
        if (strncmp(text, "http://", 7) != 0) return false;
        authority += 7;
        if (strpbrk(authority, "/?#@") != NULL) return false;
    }
    if (*authority == '\0' || strlen(authority) >= 192) return false;
    const char *host_start = authority;
    const char *host_end = NULL;
    const char *port_start = NULL;
    if (*authority == '[') {
        host_start = authority + 1;
        host_end = strchr(host_start, ']');
        if (!host_end || host_end == host_start) return false;
        if (host_end[1] == ':') port_start = host_end + 2;
        else if (host_end[1] != '\0') return false;
    } else {
        const char *colon = strrchr(authority, ':');
        if (colon && strchr(authority, ':') != colon) return false;
        host_end = colon ? colon : authority + strlen(authority);
        if (colon) port_start = colon + 1;
    }
    size_t host_len = (size_t)(host_end - host_start);
    if (host_len == 0 || host_len >= 160) return false;
    for (size_t i = 0; i < host_len; ++i) {
        unsigned char ch = (unsigned char)host_start[i];
        if (ch <= 0x20 || ch >= 0x7f || ch == '/' || ch == '?' || ch == '#' || ch == '@' || ch == '[' || ch == ']') return false;
        host[i] = (ch >= 'A' && ch <= 'Z') ? (char)(ch + ('a' - 'A')) : (char)ch;
    }
    host[host_len] = '\0';
    *port = 80;
    if (port_start) {
        if (*port_start == '\0') return false;
        unsigned value = 0;
        for (const char *p = port_start; *p; ++p) {
            if (*p < '0' || *p > '9') return false;
            unsigned digit = (unsigned)(*p - '0');
            if (value > (65535u - digit) / 10u) return false;
            value = value * 10u + digit;
        }
        if (value == 0) return false;
        *port = value;
    }
    return true;
}

bool esp_br_settings_http_origin_allowed(const char *origin, const char *host, const char *fetch_site)
{
    if (fetch_site && strcmp(fetch_site, "same-origin") != 0) return false;
    if (!origin) return true; /* Origin is optional for supported native clients. */
    if (!host || strcmp(origin, "null") == 0) return false;
    char origin_host[160], request_host[160];
    unsigned origin_port, request_port;
    return parse_authority(origin, true, origin_host, &origin_port) &&
           parse_authority(host, false, request_host, &request_port) &&
           strcmp(origin_host, request_host) == 0 && origin_port == request_port;
}

bool esp_br_settings_http_json_content_type(const char *content_type)
{
    if (!content_type || strlen(content_type) >= 96) return false;
    char value[96];
    strcpy(value, content_type);
    char *semicolon = strchr(value, ';');
    if (semicolon) {
        *semicolon++ = '\0';
        if (*semicolon == '\0') return false;
        for (const unsigned char *p = (const unsigned char *)semicolon; *p; ++p)
            if (*p < 0x20 && *p != '\t') return false;
    }
    char *start = value;
    while (*start == ' ' || *start == '\t') ++start;
    char *end = start + strlen(start);
    while (end > start && (end[-1] == ' ' || end[-1] == '\t')) *--end = '\0';
    return strcasecmp(start, "application/json") == 0;
}
