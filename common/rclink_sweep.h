// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Channel sweep: comparing the results from each channel and picking one.
// Plain C with no hardware dependencies; tested on the host (test/run.sh).
#ifndef RCLINK_SWEEP_H
#define RCLINK_SWEEP_H

#include <stdbool.h>
#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

// Both ends' measurements for one channel.
typedef struct {
    uint8_t channel;
    bool contact;  // the two ends met on this channel
    // Handset side.
    uint32_t sent;            // packets handed to the radio
    uint32_t failed;          // of those, not acknowledged
    uint32_t ack_mean_us;     // send to acknowledgement, mean
    uint16_t ack_max_ms;
    uint16_t telemetry_received;
    int8_t handset_rssi;
    // Vehicle side; valid only if have_vehicle.
    bool have_vehicle;
    uint16_t v_received;
    uint16_t v_missing;
    uint16_t v_max_interval_ms;
    uint16_t v_telemetry_failed;
    int8_t vehicle_rssi;
} rclink_sweep_result_t;

// One command period: two clean channels differ by less than this.
#define RCLINK_SWEEP_INTERVAL_MARGIN_MS 20

// Loss in the worse direction, per mille, rounded. 1000 if there was no
// contact or nothing was sent.
uint16_t rclink_sweep_loss_permille(const rclink_sweep_result_t* result);

// Negative if `a` is the better channel, positive if `b` is, 0 if they tie.
// Order of importance: contact; loss in the worse direction; the vehicle's
// longest wait between commands (what trips its failsafe), if they differ by
// more than RCLINK_SWEEP_INTERVAL_MARGIN_MS; mean time to get a packet
// acknowledged, if one is more than half as long again as the other.
int rclink_sweep_compare(const rclink_sweep_result_t* a,
                         const rclink_sweep_result_t* b);

// Index of the best result, or -1 if none had contact. A tie goes to
// `current_channel`, so the link does not move without a reason.
int rclink_sweep_best(const rclink_sweep_result_t* results, int count,
                      uint8_t current_channel);

#if defined(__cplusplus)
}
#endif

#endif
