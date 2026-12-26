// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// SPI link inside the handset: handset-input (master) <-> handset-radio (slave).
//
// One fixed 64-byte frame each way per exchange, CRC32-protected. 64 bytes is
// the most an ESP32 SPI slave handles without DMA. Controls go to the radio;
// radio status comes back in the same exchange.
#ifndef RCLINK_SPI_H
#define RCLINK_SPI_H

#include <stddef.h>
#include <stdint.h>

#include "rclink_pad.h"

#define RCLINK_SPI_MAGIC 0x49505352u  // "RSPI" on the wire
#define RCLINK_SPI_VERSION 4u
#define RCLINK_SPI_FRAME_SIZE 64u
#define RCLINK_SPI_REPORT_AGE_UNKNOWN 0xffffu

enum {
    RCLINK_SPI_KIND_CONTROL = 1,
    RCLINK_SPI_KIND_STATUS = 2,
};

enum {
    RCLINK_SPI_FLAG_CONTROLLER_CONNECTED = 1u << 0,
    // Set while handset-input sends neutral frames just before rebooting
    // into its Wi-Fi updater.
    RCLINK_SPI_FLAG_OTA_ACK = 1u << 1,
};

enum {
    RCLINK_SPI_STATUS_LINK_ALIVE = 1u << 0,
    RCLINK_SPI_STATUS_ESPNOW_READY = 1u << 1,
    RCLINK_SPI_STATUS_TELEMETRY_FRESH = 1u << 2,
    // Held until handset-input acknowledges it.
    RCLINK_SPI_STATUS_OTA_REQUEST = 1u << 3,
};

// Which pad the controls are coming from.
enum {
    RCLINK_SPI_SOURCE_UNKNOWN = 0,
    RCLINK_SPI_SOURCE_NONE = 1,
    RCLINK_SPI_SOURCE_WIRELESS = 2,
    RCLINK_SPI_SOURCE_WIRED = 3,
};

// What is on handset-input's USB host port.
enum {
    RCLINK_SPI_USB_EMPTY = 0,
    RCLINK_SPI_USB_PS4_PENDING = 1,  // PS4 mode, may still drop out
    RCLINK_SPI_USB_PS4_HELD = 2,     // PS4 mode, stayed
    RCLINK_SPI_USB_XINPUT = 3,
    RCLINK_SPI_USB_UNSUPPORTED = 4,
};

enum {
    RCLINK_SPI_PICO_WATCHDOG_REBOOT = 1u << 0,  // last boot was a recovery
    RCLINK_SPI_PICO_WAITING_RELEASE = 1u << 1,  // neutral: trigger held
};

typedef struct __attribute__((packed)) {
    uint16_t buttons;
    uint8_t dpad;
    uint8_t misc_buttons;
    int16_t axis_x;
    int16_t axis_y;
    int16_t axis_rx;
    int16_t axis_ry;
    uint16_t brake;
    uint16_t throttle;
    // Reports received from the pad, and the age of the latest when this
    // frame was built.
    uint32_t report_count;
    uint16_t report_age_ms;
    // 0 = empty, 254 = full, 255 = unknown.
    uint8_t battery;
    // Battery Service client diagnostics. State: 0 not started, 1 connect requested,
    // 2 connect call failed, 3 connected, 4 service not available, 5 level read.
    uint8_t battery_state;
    uint8_t battery_status;  // last BTstack status / instance count
    // Wired pad. Counts are since boot.
    uint8_t source;            // RCLINK_SPI_SOURCE_*
    uint8_t usb_state;         // RCLINK_SPI_USB_*
    uint16_t usb_vid;          // last device to enumerate
    uint16_t usb_pid;
    uint16_t usb_attaches;     // raw connects, enumerated or not
    uint16_t usb_ps4_seen;     // enumerated in PS4 mode
    uint16_t usb_caps_ok;      // answered feature report 0x03
    uint16_t usb_ps4_held;     // then stayed in PS4 mode
    uint16_t usb_xinput_seen;  // enumerated in XInput mode
    uint16_t usb_caps_ms;      // last attach to 0x03 request, ms
    uint8_t pico_flags;        // RCLINK_SPI_PICO_*
} rclink_spi_control_t;

typedef struct __attribute__((packed)) {
    uint32_t last_control_sequence;
    // dBm, RCLINK_RSSI_UNKNOWN when not measured or telemetry is stale.
    int8_t vehicle_rssi;   // handset as heard by the vehicle
    int8_t handset_rssi;   // vehicle as heard by the handset
    uint16_t reserved;
    uint32_t radio_received_packets;
    uint32_t radio_gap_count;
    uint32_t radio_tx_delivered;
    uint32_t radio_tx_failures;
    uint32_t radio_tx_errors;
    uint16_t radio_rtt_ms;
    uint16_t applied_age_ms;
    uint16_t telemetry_age_ms;
    uint16_t status_flags;
    uint32_t spi_valid_frames;
    uint32_t spi_crc_errors;
} rclink_spi_status_t;

typedef union __attribute__((packed)) {
    rclink_spi_control_t control;
    rclink_spi_status_t status;
    uint8_t raw[44];
} rclink_spi_payload_t;

typedef struct __attribute__((packed, aligned(4))) {
    uint32_t magic;
    uint8_t version;
    uint8_t kind;
    uint16_t flags;
    uint32_t sequence;
    uint32_t sender_millis;
    rclink_spi_payload_t payload;
    uint32_t crc32;
} rclink_spi_frame_t;

#if defined(__cplusplus)
static_assert(sizeof(rclink_spi_control_t) == 44, "SPI control layout changed");
static_assert(sizeof(rclink_spi_status_t) == 44, "SPI status layout changed");
static_assert(sizeof(rclink_spi_frame_t) == RCLINK_SPI_FRAME_SIZE,
              "SPI frame must remain exactly 64 bytes");
#else
_Static_assert(sizeof(rclink_spi_control_t) == 44, "SPI control layout changed");
_Static_assert(sizeof(rclink_spi_status_t) == 44, "SPI status layout changed");
_Static_assert(sizeof(rclink_spi_frame_t) == RCLINK_SPI_FRAME_SIZE,
               "SPI frame must remain exactly 64 bytes");
#endif

static inline uint32_t rclink_spi_crc32(const void* data, size_t length) {
    const uint8_t* bytes = (const uint8_t*)data;
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < length; ++i) {
        crc ^= bytes[i];
        for (uint8_t bit = 0; bit < 8; ++bit) {
            const uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xedb88320u & mask);
        }
    }
    return ~crc;
}

static inline void rclink_spi_finish_frame(rclink_spi_frame_t* frame) {
    frame->crc32 = rclink_spi_crc32(frame, offsetof(rclink_spi_frame_t, crc32));
}

static inline int rclink_spi_frame_valid(const rclink_spi_frame_t* frame,
                                             uint8_t expected_kind) {
    return frame->magic == RCLINK_SPI_MAGIC &&
           frame->version == RCLINK_SPI_VERSION &&
           frame->kind == expected_kind &&
           frame->crc32 == rclink_spi_crc32(
               frame, offsetof(rclink_spi_frame_t, crc32));
}

#endif
