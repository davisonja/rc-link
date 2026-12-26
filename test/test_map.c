// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Host tests for ../common/rclink_map.c. Run with ./run.sh.
#include <stdio.h>
#include <string.h>

#include "rclink_map.h"

static int failures;
static int checks;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; \
    printf("FAIL %s:%d: %s\n", __func__, __LINE__, #x); } } while (0)

static void map(const rclink_pad_state_t* pad, int16_t ch[RCLINK_CHANNELS],
                uint32_t* sw) {
    memset(ch, 0x55, sizeof(int16_t) * RCLINK_CHANNELS);
    rclink_map_gamepad(pad, ch, sw);
}

static void rest_is_neutral(void) {
    rclink_pad_state_t pad = {0};
    // A real resting pad: small stick offsets, a few counts on a trigger.
    pad.axis_x = 4; pad.axis_y = -8; pad.throttle = 12; pad.brake = 24;
    int16_t ch[RCLINK_CHANNELS]; uint32_t sw;
    map(&pad, ch, &sw);
    CHECK(ch[RCLINK_CH_STEERING] == 0);
    CHECK(ch[RCLINK_CH_FORWARD] == 0 && ch[RCLINK_CH_BRAKE] == 0);
    CHECK(ch[RCLINK_CH_AUX4] == 0 && ch[RCLINK_CH_AUX5] == 0);
    CHECK(sw == 0);
}

static void pedals_reach_full_scale(void) {
    rclink_pad_state_t pad = {0};
    int16_t ch[RCLINK_CHANNELS]; uint32_t sw;
    pad.throttle = 1023; pad.brake = 1020;  // 1020 = an 8-bit trigger at 255
    map(&pad, ch, &sw);
    CHECK(ch[RCLINK_CH_FORWARD] == 1000);
    CHECK(ch[RCLINK_CH_BRAKE] >= 996 && ch[RCLINK_CH_BRAKE] <= 1000);
    pad.throttle = 25; pad.brake = 0;
    map(&pad, ch, &sw);
    CHECK(ch[RCLINK_CH_FORWARD] == 1);
    pad.throttle = 60000;  // out of range must clamp, not wrap
    map(&pad, ch, &sw);
    CHECK(ch[RCLINK_CH_FORWARD] == 1000);
}

static void steering(void) {
    rclink_pad_state_t pad = {0};
    int16_t ch[RCLINK_CHANNELS]; uint32_t sw;
    pad.axis_x = -512;
    map(&pad, ch, &sw);
    CHECK(ch[RCLINK_CH_STEERING] == -1000);
    pad.axis_x = 511;
    map(&pad, ch, &sw);
    CHECK(ch[RCLINK_CH_STEERING] >= 995 && ch[RCLINK_CH_STEERING] <= 1000);
    pad.axis_x = 512;  // the DS4 scaling can produce this
    map(&pad, ch, &sw);
    CHECK(ch[RCLINK_CH_STEERING] == 1000);
    pad.axis_x = RCLINK_MAP_STICK_DEADZONE;
    map(&pad, ch, &sw);
    CHECK(ch[RCLINK_CH_STEERING] == 0);
    pad.axis_x = RCLINK_MAP_STICK_DEADZONE + 1;
    map(&pad, ch, &sw);
    CHECK(ch[RCLINK_CH_STEERING] > 0 && ch[RCLINK_CH_STEERING] < 10);

    // D-pad overrides the stick; both directions at once fall back to it.
    pad.axis_x = 300;
    pad.dpad = RCLINK_DPAD_LEFT;
    map(&pad, ch, &sw);
    CHECK(ch[RCLINK_CH_STEERING] == -1000);
    pad.dpad = RCLINK_DPAD_RIGHT | RCLINK_DPAD_UP;
    map(&pad, ch, &sw);
    CHECK(ch[RCLINK_CH_STEERING] == 1000);
    pad.dpad = RCLINK_DPAD_LEFT | RCLINK_DPAD_RIGHT;
    map(&pad, ch, &sw);
    CHECK(ch[RCLINK_CH_STEERING] > 0 && ch[RCLINK_CH_STEERING] < 1000);
}

static void switches_and_aux(void) {
    rclink_pad_state_t pad = {0};
    int16_t ch[RCLINK_CHANNELS]; uint32_t sw;
    pad.buttons = RCLINK_BTN_A | RCLINK_BTN_THUMB_R;
    pad.dpad = RCLINK_DPAD_UP;
    pad.misc_buttons = RCLINK_MISC_START;
    pad.axis_y = -512; pad.axis_rx = 256; pad.axis_ry = 512;
    map(&pad, ch, &sw);
    CHECK(sw == ((uint32_t)(RCLINK_BTN_A | RCLINK_BTN_THUMB_R) |
                 ((uint32_t)RCLINK_DPAD_UP << RCLINK_SWITCH_DPAD_SHIFT) |
                 ((uint32_t)RCLINK_MISC_START << RCLINK_SWITCH_MISC_SHIFT)));
    CHECK(ch[RCLINK_CH_AUX1] == -1000);
    CHECK(ch[RCLINK_CH_AUX2] == 500);
    CHECK(ch[RCLINK_CH_AUX3] == 1000);
}

int main(void) {
    rest_is_neutral();
    pedals_reach_full_scale();
    steering();
    switches_and_aux();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
