// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rclink_sweep.h"

static uint16_t permille(uint32_t part, uint32_t whole) {
    if (whole == 0) return 1000;
    const uint32_t value = (part * 1000u + whole / 2u) / whole;
    return (uint16_t)(value > 1000u ? 1000u : value);
}

uint16_t rclink_sweep_loss_permille(const rclink_sweep_result_t* result) {
    if (!result->contact || result->sent == 0) return 1000;
    uint16_t loss = permille(result->failed, result->sent);
    if (result->have_vehicle) {
        const uint16_t vehicle = permille(
            result->v_missing,
            (uint32_t)result->v_received + result->v_missing);
        if (vehicle > loss) loss = vehicle;
    }
    return loss;
}

int rclink_sweep_compare(const rclink_sweep_result_t* a,
                         const rclink_sweep_result_t* b) {
    if (a->contact != b->contact) return a->contact ? -1 : 1;
    if (!a->contact) return 0;
    const int loss = (int)rclink_sweep_loss_permille(a) -
                     (int)rclink_sweep_loss_permille(b);
    if (loss != 0) return loss;
    // Differences smaller than these are noise between two runs on the same
    // channel, and must not move the link.
    if (a->have_vehicle && b->have_vehicle) {
        const int interval =
            (int)a->v_max_interval_ms - (int)b->v_max_interval_ms;
        if (interval > RCLINK_SWEEP_INTERVAL_MARGIN_MS ||
            interval < -RCLINK_SWEEP_INTERVAL_MARGIN_MS) {
            return interval;
        }
    }
    const uint32_t low =
        a->ack_mean_us < b->ack_mean_us ? a->ack_mean_us : b->ack_mean_us;
    const uint32_t high =
        a->ack_mean_us < b->ack_mean_us ? b->ack_mean_us : a->ack_mean_us;
    if (high - low > low / 2u) {
        return a->ack_mean_us < b->ack_mean_us ? -1 : 1;
    }
    return 0;
}

int rclink_sweep_best(const rclink_sweep_result_t* results, int count,
                      uint8_t current_channel) {
    int best = -1;
    for (int i = 0; i < count; ++i) {
        if (!results[i].contact) continue;
        if (best < 0) {
            best = i;
            continue;
        }
        const int order = rclink_sweep_compare(&results[i], &results[best]);
        if (order < 0 ||
            (order == 0 && results[i].channel == current_channel)) {
            best = i;
        }
    }
    return best;
}
