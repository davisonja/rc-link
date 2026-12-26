// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Drive control: turns the latest COMMAND into an ESC pulse width.
//
// This is the part with authority over the motor. It is plain C with no
// hardware or radio dependencies, so it runs unchanged on whichever
// controller the vehicle uses, and is tested on the host (test/run.sh).
#ifndef RCLINK_DRIVE_H
#define RCLINK_DRIVE_H

#include <stdbool.h>
#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

// Per-vehicle values: see vehicle/profile_*.h.
typedef struct {
    uint16_t esc_min_us;            // full brake / reverse
    uint16_t esc_neutral_us;
    uint16_t esc_max_us;            // full forward
    // First pulse widths outside the ESC's dead band, so that the first
    // movement of a control does something.
    uint16_t esc_forward_start_us;
    uint16_t esc_reverse_start_us;
    uint32_t arm_hold_ms;           // neutral after boot before anything counts
} rclink_drive_profile_t;

typedef enum {
    RCLINK_DRIVE_ARMING = 0,        // boot hold: neutral
    RCLINK_DRIVE_NO_COMMAND = 1,    // link lost or no input device: neutral
    RCLINK_DRIVE_WAIT_NEUTRAL = 2,  // command is back but a control is held
    RCLINK_DRIVE_ACTIVE = 3,
} rclink_drive_state_t;

typedef struct {
    const rclink_drive_profile_t* profile;
    uint32_t started_ms;
    rclink_drive_state_t state;
    uint16_t pulse_us;
} rclink_drive_t;

void rclink_drive_init(rclink_drive_t* drive,
                       const rclink_drive_profile_t* profile, uint32_t now_ms);

// Call at the control rate. `command_valid` is false when the link is down or
// the handset reports no input device; forward and brake are then ignored.
// Returns the pulse width to output.
//
// After boot, link loss or loss of the input device, forward and brake must
// both be zero once before either is honoured, so a held control cannot
// restart the motor.
uint16_t rclink_drive_update(rclink_drive_t* drive, uint32_t now_ms,
                             bool command_valid, int16_t forward,
                             int16_t brake);

#if defined(__cplusplus)
}
#endif

#endif
