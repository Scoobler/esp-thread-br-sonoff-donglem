#include "dongle_usb_codec.h"

#include <string.h>

static bool is_hex(uint8_t c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

uint32_t dongle_usb_crc32(const uint8_t *data, size_t length)
{
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < length; i++) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; bit++) crc = (crc & 1u) ? (crc >> 1) ^ 0xedb88320u : crc >> 1;
    }
    return crc ^ 0xffffffffu;
}

static dongle_usb_codec_error_t utf8(const uint8_t *s, size_t n, size_t *used)
{
    uint8_t c = s[0];
    if (c == 0) return DONGLE_USB_CODEC_NUL;
    if (c < 0x80) { *used = 1; return DONGLE_USB_CODEC_OK; }
    unsigned count = c < 0xe0 ? 2u : c < 0xf0 ? 3u : 4u;
    if ((count == 2 && c < 0xc2) || (count == 3 && c < 0xe0) || (count == 4 && c > 0xf4) || n < count)
        return DONGLE_USB_CODEC_BAD_UTF8;
    uint32_t value = c & ((1u << (8u - count - 1u)) - 1u);
    for (unsigned i = 1; i < count; i++) {
        if ((s[i] & 0xc0) != 0x80) return DONGLE_USB_CODEC_BAD_UTF8;
        value = (value << 6) | (s[i] & 0x3f);
    }
    if ((count == 3 && value < 0x800) || (count == 4 && value < 0x10000) || value > 0x10ffff ||
        (value >= 0xd800 && value <= 0xdfff)) return DONGLE_USB_CODEC_BAD_UTF8;
    *used = count;
    return DONGLE_USB_CODEC_OK;
}

typedef struct {
    const uint8_t *s;
    size_t n;
    size_t p;
    unsigned depth;
} parser_t;

static void spaces(parser_t *p) { while (p->p < p->n && (p->s[p->p] == ' ' || p->s[p->p] == '\n' || p->s[p->p] == '\r' || p->s[p->p] == '\t')) p->p++; }
static bool take(parser_t *p, uint8_t c) { spaces(p); if (p->p < p->n && p->s[p->p] == c) { p->p++; return true; } return false; }

static dongle_usb_codec_error_t value(parser_t *p);

static dongle_usb_codec_error_t string(parser_t *p, size_t *start, size_t *end)
{
    spaces(p);
    if (p->p >= p->n || p->s[p->p] != '"') return DONGLE_USB_CODEC_BAD_JSON;
    p->p++; *start = p->p;
    while (p->p < p->n) {
        uint8_t c = p->s[p->p++];
        if (c == 0) return DONGLE_USB_CODEC_NUL;
        if (c == '"') { *end = p->p - 1; return DONGLE_USB_CODEC_OK; }
        if (c < 0x20) return DONGLE_USB_CODEC_BAD_JSON;
        if (c == '\\') {
            if (p->p >= p->n) return DONGLE_USB_CODEC_BAD_JSON;
            c = p->s[p->p++];
            if (strchr("\\\"/bfnrt", c) != NULL) continue;
            if (c == 'u') {
                unsigned value = 0;
                for (unsigned i = 0; i < 4; i++) {
                    if (p->p >= p->n || !is_hex(p->s[p->p])) return DONGLE_USB_CODEC_BAD_JSON;
                    uint8_t digit = p->s[p->p++];
                    value = (value << 4) | (digit <= '9' ? digit - '0' : (digit | 0x20) - 'a' + 10);
                }
                if (value == 0) return DONGLE_USB_CODEC_NUL;
                continue;
            }
            return DONGLE_USB_CODEC_BAD_JSON;
        }
        size_t used;
        dongle_usb_codec_error_t e = utf8(p->s + p->p - 1, p->n - p->p + 1, &used);
        if (e != DONGLE_USB_CODEC_OK) return e;
        p->p += used - 1;
    }
    return DONGLE_USB_CODEC_BAD_JSON;
}

static dongle_usb_codec_error_t object(parser_t *p)
{
    if (!take(p, '{')) return DONGLE_USB_CODEC_BAD_JSON;
    if (++p->depth > DONGLE_USB_JSON_DEPTH_MAX) return DONGLE_USB_CODEC_TOO_DEEP;
    spaces(p);
    if (take(p, '}')) { p->depth--; return DONGLE_USB_CODEC_OK; }
    size_t key_start[32], key_end[32]; size_t keys = 0;
    for (;;) {
        size_t start, end;
        dongle_usb_codec_error_t e = string(p, &start, &end); if (e != DONGLE_USB_CODEC_OK) return e;
        if (keys >= sizeof(key_start) / sizeof(key_start[0])) return DONGLE_USB_CODEC_TOO_LARGE;
        for (size_t i = 0; i < keys; i++) if (end - start == key_end[i] - key_start[i] && memcmp(p->s + start, p->s + key_start[i], end - start) == 0) return DONGLE_USB_CODEC_DUPLICATE_KEY;
        key_start[keys] = start; key_end[keys++] = end;
        if (!take(p, ':')) return DONGLE_USB_CODEC_BAD_JSON;
        e = value(p); if (e != DONGLE_USB_CODEC_OK) return e;
        if (take(p, '}')) { p->depth--; return DONGLE_USB_CODEC_OK; }
        if (!take(p, ',')) return DONGLE_USB_CODEC_BAD_JSON;
    }
}

static dongle_usb_codec_error_t array(parser_t *p)
{
    if (!take(p, '[')) return DONGLE_USB_CODEC_BAD_JSON;
    if (++p->depth > DONGLE_USB_JSON_DEPTH_MAX) return DONGLE_USB_CODEC_TOO_DEEP;
    spaces(p); if (take(p, ']')) { p->depth--; return DONGLE_USB_CODEC_OK; }
    for (;;) {
        dongle_usb_codec_error_t e = value(p); if (e != DONGLE_USB_CODEC_OK) return e;
        if (take(p, ']')) { p->depth--; return DONGLE_USB_CODEC_OK; }
        if (!take(p, ',')) return DONGLE_USB_CODEC_BAD_JSON;
    }
}

static dongle_usb_codec_error_t value(parser_t *p)
{
    spaces(p); if (p->p >= p->n) return DONGLE_USB_CODEC_BAD_JSON;
    if (p->s[p->p] == '{') return object(p);
    if (p->s[p->p] == '[') return array(p);
    if (p->s[p->p] == '"') { size_t a, b; return string(p, &a, &b); }
    const char *literal = NULL;
    if (p->n - p->p >= 4 && memcmp(p->s + p->p, "true", 4) == 0) literal = "true";
    if (p->n - p->p >= 5 && memcmp(p->s + p->p, "false", 5) == 0) literal = "false";
    if (p->n - p->p >= 4 && memcmp(p->s + p->p, "null", 4) == 0) literal = "null";
    if (literal != NULL) { p->p += strlen(literal); return DONGLE_USB_CODEC_OK; }
    size_t start = p->p;
    if (p->s[p->p] == '-') p->p++;
    if (p->p >= p->n || p->s[p->p] < '0' || p->s[p->p] > '9') return DONGLE_USB_CODEC_BAD_JSON;
    if (p->s[p->p] == '0') p->p++; else while (p->p < p->n && p->s[p->p] >= '0' && p->s[p->p] <= '9') p->p++;
    if (p->p < p->n && p->s[p->p] == '.') { p->p++; if (p->p >= p->n || p->s[p->p] < '0' || p->s[p->p] > '9') return DONGLE_USB_CODEC_BAD_JSON; while (p->p < p->n && p->s[p->p] >= '0' && p->s[p->p] <= '9') p->p++; }
    if (p->p < p->n && (p->s[p->p] == 'e' || p->s[p->p] == 'E')) { p->p++; if (p->p < p->n && (p->s[p->p] == '+' || p->s[p->p] == '-')) p->p++; if (p->p >= p->n || p->s[p->p] < '0' || p->s[p->p] > '9') return DONGLE_USB_CODEC_BAD_JSON; while (p->p < p->n && p->s[p->p] >= '0' && p->s[p->p] <= '9') p->p++; }
    return p->p > start ? DONGLE_USB_CODEC_OK : DONGLE_USB_CODEC_BAD_JSON;
}

dongle_usb_codec_error_t dongle_usb_validate_json(const uint8_t *json, size_t length)
{
    if (json == NULL || length == 0 || length > DONGLE_USB_JSON_MAX) return DONGLE_USB_CODEC_TOO_LARGE;
    for (size_t i = 0; i < length; i++) if (json[i] == 0) return DONGLE_USB_CODEC_NUL;
    parser_t p = {.s = json, .n = length, .p = 0, .depth = 0};
    dongle_usb_codec_error_t e = value(&p); spaces(&p);
    return e != DONGLE_USB_CODEC_OK ? e : p.p == p.n ? DONGLE_USB_CODEC_OK : DONGLE_USB_CODEC_BAD_JSON;
}

dongle_usb_codec_error_t dongle_usb_encode(const uint8_t *json, size_t json_length, uint8_t *wire, size_t cap, size_t *out)
{
    if (json == NULL || wire == NULL || out == NULL) return DONGLE_USB_CODEC_ARGUMENT;
    if (dongle_usb_validate_json(json, json_length) != DONGLE_USB_CODEC_OK || json_length + 4 > DONGLE_USB_DECODED_MAX) return DONGLE_USB_CODEC_BAD_JSON;
    uint8_t decoded[DONGLE_USB_DECODED_MAX]; memcpy(decoded, json, json_length); uint32_t crc = dongle_usb_crc32(json, json_length);
    for (unsigned i = 0; i < 4; i++) decoded[json_length + i] = (uint8_t)(crc >> (8 * i));
    size_t need = json_length + 5 + (json_length + 4) / 254;
    if (need > cap || need > DONGLE_USB_WIRE_MAX) return DONGLE_USB_CODEC_TOO_LARGE;
    size_t read = 0, write = 1, code = 0;
    wire[0] = 0;
    while (read < json_length + 4) { if (decoded[read] == 0) { wire[code] = (uint8_t)(write - code); code = write++; } else wire[write++] = decoded[read]; read++; if (write - code == 0xff) { wire[code] = 0xff; code = write++; } }
    wire[code] = (uint8_t)(write - code); wire[write++] = 0;
    *out = write; return DONGLE_USB_CODEC_OK;
}

dongle_usb_codec_error_t dongle_usb_decode(const uint8_t *wire, size_t wire_length, uint8_t *json, size_t cap, size_t *out)
{
    if (wire == NULL || json == NULL || out == NULL || wire_length == 0 || wire_length > DONGLE_USB_WIRE_MAX || wire[wire_length - 1] != 0) return DONGLE_USB_CODEC_ARGUMENT;
    size_t in = 0, write = 0; while (in < wire_length - 1) { uint8_t code = wire[in++]; if (code == 0 || in + code - 1 > wire_length - 1) return DONGLE_USB_CODEC_BAD_COBS; for (uint8_t i = 1; i < code; i++) { if (write >= DONGLE_USB_DECODED_MAX) return DONGLE_USB_CODEC_TOO_LARGE; json[write++] = wire[in++]; } if (code != 0xff && in < wire_length - 1) { if (write >= DONGLE_USB_DECODED_MAX) return DONGLE_USB_CODEC_TOO_LARGE; json[write++] = 0; } }
    if (write < 4 || write - 4 > cap) return DONGLE_USB_CODEC_TOO_LARGE;
    uint32_t expected = 0;
    for (unsigned i = 0; i < 4; i++) expected |= (uint32_t)json[write - 4 + i] << (8 * i);
    uint32_t actual = dongle_usb_crc32(json, write - 4);
    if (actual != expected) return DONGLE_USB_CODEC_BAD_CRC;
    dongle_usb_codec_error_t e = dongle_usb_validate_json(json, write - 4); if (e != DONGLE_USB_CODEC_OK) return e; memmove(json, json, write - 4); *out = write - 4; return DONGLE_USB_CODEC_OK;
}
