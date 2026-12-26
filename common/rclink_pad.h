// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Normalised gamepad state, shared by every target.
//
// Buttons are named by position, using Bluepad32's bit layout: A is the south
// face button whatever is printed on it (Cross on a DualShock). The pad type
// travels separately so a display can show the printed names.
#ifndef RCLINK_PAD_H
#define RCLINK_PAD_H

#include <stdint.h>

enum {
    RCLINK_DPAD_UP = 1u << 0,
    RCLINK_DPAD_DOWN = 1u << 1,
    RCLINK_DPAD_RIGHT = 1u << 2,
    RCLINK_DPAD_LEFT = 1u << 3,

    RCLINK_BTN_A = 1u << 0,  // south
    RCLINK_BTN_B = 1u << 1,  // east
    RCLINK_BTN_X = 1u << 2,  // west
    RCLINK_BTN_Y = 1u << 3,  // north
    RCLINK_BTN_SHOULDER_L = 1u << 4,
    RCLINK_BTN_SHOULDER_R = 1u << 5,
    RCLINK_BTN_TRIGGER_L = 1u << 6,
    RCLINK_BTN_TRIGGER_R = 1u << 7,
    RCLINK_BTN_THUMB_L = 1u << 8,
    RCLINK_BTN_THUMB_R = 1u << 9,

    RCLINK_MISC_SYSTEM = 1u << 0,
    RCLINK_MISC_SELECT = 1u << 1,
    RCLINK_MISC_START = 1u << 2,
    RCLINK_MISC_CAPTURE = 1u << 3,  // Share on Xbox, touchpad click on DS4
};

// Which printed labels the pad carries.
enum {
    RCLINK_PAD_TYPE_NONE = 0,
    RCLINK_PAD_TYPE_XBOX = 1,  // A B X Y, LB RB, View Menu
    RCLINK_PAD_TYPE_DS4 = 2,   // Cross Circle Square Triangle, L1 R1, Share Options
};

// Axes -512..511 (right and down positive), pedals 0..1023.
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
} rclink_pad_state_t;

#define RCLINK_RSSI_UNKNOWN 127

#endif
