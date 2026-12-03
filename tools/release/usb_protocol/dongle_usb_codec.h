#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DONGLE_USB_JSON_MAX 2044u
#define DONGLE_USB_DECODED_MAX 2048u
#define DONGLE_USB_ENCODED_MAX 2057u
#define DONGLE_USB_WIRE_MAX 2058u
#define DONGLE_USB_JSON_DEPTH_MAX 8u

typedef enum {
    DONGLE_USB_CODEC_OK = 0,
    DONGLE_USB_CODEC_ARGUMENT,
    DONGLE_USB_CODEC_TOO_LARGE,
    DONGLE_USB_CODEC_BAD_COBS,
    DONGLE_USB_CODEC_BAD_CRC,
    DONGLE_USB_CODEC_BAD_UTF8,
    DONGLE_USB_CODEC_BAD_JSON,
    DONGLE_USB_CODEC_DUPLICATE_KEY,
    DONGLE_USB_CODEC_NUL,
    DONGLE_USB_CODEC_TOO_DEEP,
} dongle_usb_codec_error_t;

uint32_t dongle_usb_crc32(const uint8_t *data, size_t length);

dongle_usb_codec_error_t dongle_usb_encode(const uint8_t *json, size_t json_length,
                                           uint8_t *wire, size_t wire_capacity,
                                           size_t *wire_length);

dongle_usb_codec_error_t dongle_usb_decode(const uint8_t *wire, size_t wire_length,
                                           uint8_t *json, size_t json_capacity,
                                           size_t *json_length);

dongle_usb_codec_error_t dongle_usb_validate_json(const uint8_t *json, size_t length);
