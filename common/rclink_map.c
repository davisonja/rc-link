// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "rclink_map.h"

static int16_t clamp(int32_t value, int32_t low, int32_t high) {
    return (int16_t)(value < low ? low : value > high ? high : value);
}

static int16_t axis(int16_t value) {
    return clamp(((int32_t)value * RCLINK_CHANNEL_MAX) / 512,
                 -RCLINK_CHANNEL_MAX, RCLINK_CHANNEL_MAX);
}

static int16_t axis_with_deadzone(int16_t value) {
    const int32_t span = 512 - RCLINK_MAP_STICK_DEADZONE;
    int32_t v = value;
    if (v > RCLINK_MAP_STICK_DEADZONE) {
        v -= RCLINK_MAP_STICK_DEADZONE;
    } else if (v < -RCLINK_MAP_STICK_DEADZONE) {
        v += RCLINK_MAP_STICK_DEADZONE;
    } else {
        return 0;
    }
    return clamp((v * RCLINK_CHANNEL_MAX) / span,
                 -RCLINK_CHANNEL_MAX, RCLINK_CHANNEL_MAX);
}

static int16_t pedal(uint16_t value) {
    const int32_t span = 1023 - RCLINK_MAP_PEDAL_DEADZONE;
    if (value <= RCLINK_MAP_PEDAL_DEADZONE) return 0;
    return clamp((((int32_t)value - RCLINK_MAP_PEDAL_DEADZONE) *
                  RCLINK_CHANNEL_MAX) / span,
                 0, RCLINK_CHANNEL_MAX);
}

void rclink_map_gamepad(const rclink_pad_state_t* pad,
                        int16_t channel[RCLINK_CHANNELS], uint32_t* switches) {
    const int left = (pad->dpad & RCLINK_DPAD_LEFT) != 0;
    const int right = (pad->dpad & RCLINK_DPAD_RIGHT) != 0;
    if (left != right) {
        channel[RCLINK_CH_STEERING] =
            (int16_t)(left ? -RCLINK_CHANNEL_MAX : RCLINK_CHANNEL_MAX);
    } else {
        channel[RCLINK_CH_STEERING] = axis_with_deadzone(pad->axis_x);
    }
    channel[RCLINK_CH_FORWARD] = pedal(pad->throttle);
    channel[RCLINK_CH_BRAKE] = pedal(pad->brake);
    channel[RCLINK_CH_AUX1] = axis(pad->axis_y);
    channel[RCLINK_CH_AUX2] = axis(pad->axis_rx);
    channel[RCLINK_CH_AUX3] = axis(pad->axis_ry);
    channel[RCLINK_CH_AUX4] = 0;
    channel[RCLINK_CH_AUX5] = 0;

    *switches = ((uint32_t)pad->buttons << RCLINK_SWITCH_BUTTONS_SHIFT) |
                ((uint32_t)(pad->dpad & 0x0f) << RCLINK_SWITCH_DPAD_SHIFT) |
                ((uint32_t)(pad->misc_buttons & 0x0f) << RCLINK_SWITCH_MISC_SHIFT);
}
