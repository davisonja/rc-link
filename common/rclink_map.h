// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Input mapping: a gamepad's controls -> COMMAND channels and switches.
// Plain C with no hardware dependencies; tested on the host (test/run.sh).
#ifndef RCLINK_MAP_H
#define RCLINK_MAP_H

#include <stdint.h>

#include "rclink_pad.h"
#include "rclink_radio.h"

#if defined(__cplusplus)
extern "C" {
#endif

// Stick movement inside this (of 512) is centre. The rest is rescaled so the
// output still reaches full scale.
#define RCLINK_MAP_STICK_DEADZONE 40
// A resting trigger can read a few counts (of 1023).
#define RCLINK_MAP_PEDAL_DEADZONE 24

// Steering: D-pad left/right is full lock and overrides the left stick's X.
// Forward: right trigger. Brake: left trigger.
// AUX1 left stick Y, AUX2 right stick X, AUX3 right stick Y (down/right
// positive, no dead zone). AUX4-5 unused.
void rclink_map_gamepad(const rclink_pad_state_t* pad,
                        int16_t channel[RCLINK_CHANNELS], uint32_t* switches);

#if defined(__cplusplus)
}
#endif

#endif
