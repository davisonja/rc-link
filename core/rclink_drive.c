// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rclink_drive.h"

#define CHANNEL_MAX 1000

void rclink_drive_init(rclink_drive_t* drive,
                       const rclink_drive_profile_t* profile, uint32_t now_ms) {
    drive->profile = profile;
    drive->started_ms = now_ms;
    drive->state = RCLINK_DRIVE_ARMING;
    drive->pulse_us = profile->esc_neutral_us;
}

static int32_t clamp_channel(int16_t value) {
    return value < 0 ? 0 : value > CHANNEL_MAX ? CHANNEL_MAX : value;
}

// Brake wins when both are applied. With the ESC in forward/brake/reverse
// mode the ESC itself decides whether below-neutral means brake or reverse.
static uint16_t shape(const rclink_drive_profile_t* p, int32_t forward,
                      int32_t brake) {
    if (brake > 0) {
        return (uint16_t)(p->esc_reverse_start_us -
            (brake * (p->esc_reverse_start_us - p->esc_min_us)) / CHANNEL_MAX);
    }
    if (forward > 0) {
        return (uint16_t)(p->esc_forward_start_us +
            (forward * (p->esc_max_us - p->esc_forward_start_us)) / CHANNEL_MAX);
    }
    return p->esc_neutral_us;
}

uint16_t rclink_drive_update(rclink_drive_t* drive, uint32_t now_ms,
                             bool command_valid, int16_t forward,
                             int16_t brake) {
    const rclink_drive_profile_t* p = drive->profile;
    const int32_t f = clamp_channel(forward);
    const int32_t b = clamp_channel(brake);

    if (drive->state == RCLINK_DRIVE_ARMING &&
        now_ms - drive->started_ms < p->arm_hold_ms) {
        // Still holding neutral for the ESC to arm.
    } else if (!command_valid) {
        drive->state = RCLINK_DRIVE_NO_COMMAND;
    } else if (drive->state != RCLINK_DRIVE_ACTIVE) {
        drive->state = (f == 0 && b == 0) ? RCLINK_DRIVE_ACTIVE
                                           : RCLINK_DRIVE_WAIT_NEUTRAL;
    }

    drive->pulse_us = drive->state == RCLINK_DRIVE_ACTIVE
        ? shape(p, f, b) : p->esc_neutral_us;
    return drive->pulse_us;
}
