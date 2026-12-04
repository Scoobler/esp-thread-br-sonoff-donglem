#include "dongle_usb_codec.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_vector(void)
{
    const uint8_t json[] = "{}"; const uint8_t expected[] = {0x07,0x7b,0x7d,0x43,0xbf,0xa6,0xa3,0};
    uint8_t wire[DONGLE_USB_WIRE_MAX]; size_t length = 0; assert(dongle_usb_encode(json, 2, wire, sizeof(wire), &length) == DONGLE_USB_CODEC_OK); assert(length == sizeof(expected)); assert(memcmp(wire, expected, length) == 0);
    uint8_t decoded[DONGLE_USB_JSON_MAX]; size_t decoded_length = 0; assert(dongle_usb_decode(expected, sizeof(expected), decoded, sizeof(decoded), &decoded_length) == DONGLE_USB_CODEC_OK); assert(decoded_length == 2 && memcmp(decoded, json, 2) == 0);
}

static void test_validation(void)
{
    assert(dongle_usb_validate_json((const uint8_t *)"{\"a\":1}", 7) == DONGLE_USB_CODEC_OK);
    assert(dongle_usb_validate_json((const uint8_t *)"{\"a\":1,\"a\":2}", 13) == DONGLE_USB_CODEC_DUPLICATE_KEY);
    const uint8_t invalid_utf8[] = {'{', '"', 'a', '"', ':', '"', 0xff, '"', '}'};
    assert(dongle_usb_validate_json(invalid_utf8, sizeof(invalid_utf8)) == DONGLE_USB_CODEC_BAD_UTF8);
    const char escaped_nul[] = "{\"a\":\"\\u0000\"}";
    assert(dongle_usb_validate_json((const uint8_t *)escaped_nul, strlen(escaped_nul)) != DONGLE_USB_CODEC_OK);
    const char deep[] = "{\"a\":[[[[[[[[[0]]]]]]]]}";
    assert(dongle_usb_validate_json((const uint8_t *)deep, strlen(deep)) == DONGLE_USB_CODEC_TOO_DEEP);
}

static void test_recovery(void)
{
    uint8_t out[DONGLE_USB_JSON_MAX]; size_t n; const uint8_t bad[] = {0x01,0x01,0}; const uint8_t good[] = {0x07,0x7b,0x7d,0x43,0xbf,0xa6,0xa3,0};
    assert(dongle_usb_decode(bad, sizeof(bad), out, sizeof(out), &n) != DONGLE_USB_CODEC_OK); assert(dongle_usb_decode(good, sizeof(good), out, sizeof(out), &n) == DONGLE_USB_CODEC_OK);
}

static void test_bounds(void)
{
    char json[DONGLE_USB_JSON_MAX + 1]; size_t p = 0; json[p++] = '{'; json[p++] = '"'; json[p++] = 'x'; json[p++] = '"'; json[p++] = ':'; json[p++] = '"';
    for (size_t i = 0; i < 2036; i++) json[p++] = 'a';
    json[p++] = '"'; json[p++] = '}'; assert(p == DONGLE_USB_JSON_MAX); json[p] = '\0';
    uint8_t wire[DONGLE_USB_WIRE_MAX]; size_t wire_length = 0; assert(dongle_usb_encode((const uint8_t *)json, p, wire, sizeof(wire), &wire_length) == DONGLE_USB_CODEC_OK); assert(wire_length <= DONGLE_USB_WIRE_MAX);
    uint8_t decoded[DONGLE_USB_DECODED_MAX + 1];
    memset(decoded, 0xa5, sizeof(decoded));
    size_t decoded_length = 0;
    assert(dongle_usb_decode(wire, wire_length, decoded, DONGLE_USB_JSON_MAX, &decoded_length) == DONGLE_USB_CODEC_OK);
    assert(decoded_length == p && memcmp(decoded, json, p) == 0);
    assert(decoded[DONGLE_USB_DECODED_MAX] == 0xa5);
    decoded[decoded_length] = 0;
    assert(strlen((const char *)decoded) == p);
    uint8_t too_large[DONGLE_USB_WIRE_MAX + 1] = {0}; assert(dongle_usb_decode(too_large, sizeof(too_large), (uint8_t *)json, sizeof(json), &decoded_length) == DONGLE_USB_CODEC_ARGUMENT);
}

int main(void) { test_vector(); test_validation(); test_recovery(); test_bounds(); puts("dongle_usb_codec_test: 4 groups passed"); return 0; }
