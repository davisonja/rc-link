// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Over-the-air protocol between the handset and the vehicle.
//
// The handset maps whatever input device it has onto channels; the vehicle
// maps channels onto its actuators. Only COMMAND packets drive anything.
// INPUT and HANDSET_STATS exist for displays and logs and may be dropped,
// slowed or ignored without affecting control.
//
// The transport today is ESP-NOW (one packet per frame, little-endian).
#ifndef RCLINK_RADIO_H
#define RCLINK_RADIO_H

#include <stddef.h>
#include <stdint.h>

#include "rclink_pad.h"

#define RCLINK_RADIO_MAGIC 0x314c4352u  // "RCL1" on the wire
#define RCLINK_RADIO_VERSION 2u

enum {
    RCLINK_PKT_COMMAND = 1,        // handset -> vehicle, every control tick
    RCLINK_PKT_INPUT = 2,          // handset -> vehicle, a few per second
    RCLINK_PKT_HANDSET_STATS = 3,  // handset -> vehicle, a few per second
    RCLINK_PKT_TELEMETRY = 4,      // vehicle -> handset
    RCLINK_PKT_MAINTENANCE = 5,    // handset -> vehicle, on request only
    RCLINK_PKT_SURVEY = 6,         // vehicle -> handset, reply to a request
};

// `sequence` counts per packet type. `sender_ms` is the sender's uptime.
typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint8_t version;
    uint8_t type;
    uint16_t flags;
    uint32_t sequence;
    uint32_t sender_ms;
} rclink_header_t;

// --- COMMAND ----------------------------------------------------------------

#define RCLINK_CHANNELS 8
#define RCLINK_CHANNEL_MAX 1000  // per-mille

// Three channels have a fixed meaning. The rest, and every switch, mean
// whatever the vehicle decides.
enum {
    RCLINK_CH_STEERING = 0,  // -1000 full left .. +1000 full right
    RCLINK_CH_FORWARD = 1,   // 0 .. 1000
    RCLINK_CH_BRAKE = 2,     // 0 .. 1000: brake, or reverse from rest
    RCLINK_CH_AUX1 = 3,      // -1000 .. 1000
    RCLINK_CH_AUX2 = 4,
    RCLINK_CH_AUX3 = 5,
    RCLINK_CH_AUX4 = 6,
    RCLINK_CH_AUX5 = 7,
};

enum {
    // An input device is connected and its controls are in the channels.
    // Clear means the channels are all neutral and must not be acted on.
    RCLINK_COMMAND_INPUT_CONNECTED = 1u << 0,
};

// Switches from a gamepad: buttons in bits 0-15, D-pad in 16-19, misc in 20-23.
#define RCLINK_SWITCH_BUTTONS_SHIFT 0
#define RCLINK_SWITCH_DPAD_SHIFT 16
#define RCLINK_SWITCH_MISC_SHIFT 20

typedef struct __attribute__((packed)) {
    rclink_header_t header;
    int16_t channel[RCLINK_CHANNELS];
    uint32_t switches;
} rclink_command_packet_t;

// --- INPUT ------------------------------------------------------------------

typedef struct __attribute__((packed)) {
    rclink_header_t header;
    uint8_t pad_type;    // RCLINK_PAD_TYPE_*
    uint8_t source;      // RCLINK_SPI_SOURCE_* (none, wireless, wired)
    uint8_t battery;     // 0 = empty, 254 = full, 255 = unknown
    uint8_t usb_state;   // RCLINK_SPI_USB_*
    rclink_pad_state_t pad;
    uint16_t report_age_ms;
    uint32_t report_count;
} rclink_input_packet_t;

// --- HANDSET_STATS ----------------------------------------------------------

typedef struct __attribute__((packed)) {
    rclink_header_t header;
    uint32_t tx_delivered;
    uint32_t tx_failures;
    uint32_t tx_enqueue_errors;
    uint16_t radio_rtt_ms;    // 0xffff = unknown
    uint16_t applied_age_ms;  // 0xffff = unknown
    int8_t handset_rssi;      // vehicle as heard by the handset, dBm
    uint8_t reserved[3];
} rclink_handset_stats_packet_t;

// --- TELEMETRY --------------------------------------------------------------

enum {
    RCLINK_TELEMETRY_LINK_ALIVE = 1u << 0,
    RCLINK_TELEMETRY_INPUT_CONNECTED = 1u << 1,
    RCLINK_TELEMETRY_FAILSAFE = 1u << 2,
    RCLINK_TELEMETRY_APPLIED_VALID = 1u << 3,
    RCLINK_TELEMETRY_ARMED = 1u << 4,
};

typedef struct __attribute__((packed)) {
    rclink_header_t header;
    uint8_t drive_state;       // rclink_drive_state_t
    uint8_t turnaround_ms;     // COMMAND received -> this reply sent
    uint16_t pack_millivolts;  // 0xffff = no sensor
    uint16_t esc_pulse_us;
    int8_t vehicle_rssi;       // handset as heard by the vehicle, dBm
    uint8_t maintenance_ack;   // token of the last MAINTENANCE request accepted
    // The COMMAND that triggered this reply, and the one last applied.
    uint32_t received_sequence;
    uint32_t received_sender_ms;
    uint32_t applied_sequence;
    uint32_t applied_sender_ms;
    uint32_t telemetry_delivered;
    uint32_t telemetry_failures;
    uint32_t telemetry_enqueue_errors;
    uint32_t telemetry_trigger_skips;
    uint32_t received_commands;
    uint32_t received_gaps;
    uint32_t max_gap_burst;
    uint32_t control_skips;
    uint32_t failsafe_entries;
} rclink_telemetry_packet_t;

// --- MAINTENANCE --------------------------------------------------------------
//
// Requests that change how the vehicle is running. Each carries a token; the
// vehicle echoes the token of the last request it accepted in TELEMETRY
// (maintenance_ack), and ignores a repeat of the same token, so the handset
// can send a request until it sees the echo.
//
// Channels. The vehicle only changes channel when told to. Both ends store
// the last channel they agreed on and start there; a handset that cannot find
// the vehicle at power-up looks for it on each channel in the list.
//
// A channel sweep compares the channels by using each in turn:
//   SWEEP_BEGIN            vehicle holds neutral and starts measuring where it is
//   SWEEP_HOP(channel)     both move; measuring starts at first contact there.
//                          No contact within 2 s: the vehicle goes back to
//                          the channel the sweep began on.
//   SWEEP_HOP(begin chan.) back to where the sweep began
//   SWEEP_RESULTS          vehicle replies with a SURVEY packet
//   SET_CHANNEL / SWEEP_END
enum {
    // Leave the radio link and wait for a firmware upload over Wi-Fi. Only
    // vehicles built with RCLINK_VEHICLE_OTA act on it, and only while the
    // ESC output is at neutral.
    RCLINK_MAINTENANCE_ENTER_UPDATE = 1,
    RCLINK_MAINTENANCE_SWEEP_BEGIN = 2,    // arg = seconds per channel
    RCLINK_MAINTENANCE_SWEEP_HOP = 3,      // channel
    RCLINK_MAINTENANCE_SWEEP_RESULTS = 4,
    RCLINK_MAINTENANCE_SWEEP_END = 5,
    // Move to `channel` and keep it. The vehicle stores it once it hears the
    // handset there; with no contact within 3 s it returns to the channel it
    // was on.
    RCLINK_MAINTENANCE_SET_CHANNEL = 6,
};

// Must be present for the action to be taken.
#define RCLINK_MAINTENANCE_CONFIRM 0x54445055u  // "UPDT"

typedef struct __attribute__((packed)) {
    rclink_header_t header;
    uint8_t action;
    uint8_t channel;
    uint8_t arg;
    uint8_t token;  // never 0
    uint32_t confirm;
} rclink_maintenance_packet_t;

// --- SURVEY -------------------------------------------------------------------

#define RCLINK_SURVEY_MAX_CHANNELS 4

// What the vehicle saw on one channel during a sweep.
typedef struct __attribute__((packed)) {
    uint8_t channel;
    uint8_t contact;           // 0 = never heard the handset there
    int8_t rssi;               // mean, dBm
    uint8_t reserved;
    uint16_t received;         // COMMAND packets
    uint16_t missing;          // sequence gaps
    uint16_t max_interval_ms;  // longest wait between two COMMANDs
    uint16_t telemetry_failed; // TELEMETRY sends not acknowledged
} rclink_survey_entry_t;

typedef struct __attribute__((packed)) {
    rclink_header_t header;
    uint8_t count;
    uint8_t token;  // of the SWEEP_RESULTS request this answers
    uint8_t reserved[2];
    rclink_survey_entry_t entry[RCLINK_SURVEY_MAX_CHANNELS];
} rclink_survey_packet_t;

#if defined(__cplusplus)
#define RCLINK_STATIC_ASSERT static_assert
#else
#define RCLINK_STATIC_ASSERT _Static_assert
#endif
RCLINK_STATIC_ASSERT(sizeof(rclink_header_t) == 16, "radio header layout");
RCLINK_STATIC_ASSERT(sizeof(rclink_command_packet_t) == 36, "COMMAND layout");
RCLINK_STATIC_ASSERT(sizeof(rclink_input_packet_t) == 42, "INPUT layout");
RCLINK_STATIC_ASSERT(sizeof(rclink_handset_stats_packet_t) == 36,
                     "HANDSET_STATS layout");
RCLINK_STATIC_ASSERT(sizeof(rclink_telemetry_packet_t) == 76,
                     "TELEMETRY layout");
RCLINK_STATIC_ASSERT(sizeof(rclink_maintenance_packet_t) == 24,
                     "MAINTENANCE layout");
RCLINK_STATIC_ASSERT(sizeof(rclink_survey_packet_t) == 68, "SURVEY layout");

static inline void rclink_header_fill(rclink_header_t* header, uint8_t type,
                                      uint32_t sequence, uint32_t sender_ms) {
    header->magic = RCLINK_RADIO_MAGIC;
    header->version = RCLINK_RADIO_VERSION;
    header->type = type;
    header->flags = 0;
    header->sequence = sequence;
    header->sender_ms = sender_ms;
}

// Returns the packet type if `data` is a well-formed packet of exactly the
// right size for its type, otherwise 0.
static inline uint8_t rclink_packet_type(const void* data, size_t length) {
    rclink_header_t header;
    if (length < sizeof(header)) return 0;
    __builtin_memcpy(&header, data, sizeof(header));
    if (header.magic != RCLINK_RADIO_MAGIC ||
        header.version != RCLINK_RADIO_VERSION) {
        return 0;
    }
    switch (header.type) {
        case RCLINK_PKT_COMMAND:
            return length == sizeof(rclink_command_packet_t) ? header.type : 0;
        case RCLINK_PKT_INPUT:
            return length == sizeof(rclink_input_packet_t) ? header.type : 0;
        case RCLINK_PKT_HANDSET_STATS:
            return length == sizeof(rclink_handset_stats_packet_t)
                ? header.type : 0;
        case RCLINK_PKT_TELEMETRY:
            return length == sizeof(rclink_telemetry_packet_t)
                ? header.type : 0;
        case RCLINK_PKT_MAINTENANCE:
            return length == sizeof(rclink_maintenance_packet_t)
                ? header.type : 0;
        case RCLINK_PKT_SURVEY:
            return length == sizeof(rclink_survey_packet_t) ? header.type : 0;
        default:
            return 0;
    }
}

#endif
