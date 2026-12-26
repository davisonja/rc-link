// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Host tests for ../core/rclink_drive.c. Run with ./run.sh.
#include <stdio.h>

#include "rclink_drive.h"

static int failures;
static int checks;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; \
    printf("FAIL %s:%d: %s\n", __func__, __LINE__, #x); } } while (0)

static const rclink_drive_profile_t profile = {
    .esc_min_us = 1000,
    .esc_neutral_us = 1500,
    .esc_max_us = 2000,
    .esc_forward_start_us = 1545,
    .esc_reverse_start_us = 1457,
    .arm_hold_ms = 3000,
};

static void arming_hold_ignores_commands(void) {
    rclink_drive_t d;
    rclink_drive_init(&d, &profile, 100);
    CHECK(d.pulse_us == 1500 && d.state == RCLINK_DRIVE_ARMING);
    CHECK(rclink_drive_update(&d, 200, true, 1000, 0) == 1500);
    CHECK(rclink_drive_update(&d, 3099, true, 0, 0) == 1500);
    CHECK(d.state == RCLINK_DRIVE_ARMING);
    // Hold over: neutral command activates, then throttle is honoured.
    CHECK(rclink_drive_update(&d, 3100, true, 0, 0) == 1500);
    CHECK(d.state == RCLINK_DRIVE_ACTIVE);
    CHECK(rclink_drive_update(&d, 3120, true, 1000, 0) == 2000);
}

static void held_control_at_arm_waits_for_neutral(void) {
    rclink_drive_t d;
    rclink_drive_init(&d, &profile, 0);
    CHECK(rclink_drive_update(&d, 3000, true, 800, 0) == 1500);
    CHECK(d.state == RCLINK_DRIVE_WAIT_NEUTRAL);
    CHECK(rclink_drive_update(&d, 3020, true, 0, 300) == 1500);
    CHECK(rclink_drive_update(&d, 3040, true, 0, 0) == 1500);
    CHECK(d.state == RCLINK_DRIVE_ACTIVE);
    CHECK(rclink_drive_update(&d, 3060, true, 800, 0) > 1545);
}

static void active(rclink_drive_t* d) {
    rclink_drive_init(d, &profile, 0);
    rclink_drive_update(d, 3000, true, 0, 0);
}

static void shaping(void) {
    rclink_drive_t d;
    active(&d);
    CHECK(rclink_drive_update(&d, 4000, true, 0, 0) == 1500);
    CHECK(rclink_drive_update(&d, 4000, true, 1, 0) == 1545);
    CHECK(rclink_drive_update(&d, 4000, true, 500, 0) == 1772);
    CHECK(rclink_drive_update(&d, 4000, true, 1000, 0) == 2000);
    CHECK(rclink_drive_update(&d, 4000, true, 0, 1) == 1457);
    CHECK(rclink_drive_update(&d, 4000, true, 0, 1000) == 1000);
    // Brake wins; out-of-range values clamp.
    CHECK(rclink_drive_update(&d, 4000, true, 1000, 1000) == 1000);
    CHECK(rclink_drive_update(&d, 4000, true, 30000, 0) == 2000);
    CHECK(rclink_drive_update(&d, 4000, true, -500, 0) == 1500);
    CHECK(rclink_drive_update(&d, 4000, true, 0, -1) == 1500);
}

static void command_loss_needs_neutral_to_resume(void) {
    rclink_drive_t d;
    active(&d);
    CHECK(rclink_drive_update(&d, 4000, true, 600, 0) > 1545);
    CHECK(rclink_drive_update(&d, 4020, false, 600, 0) == 1500);
    CHECK(d.state == RCLINK_DRIVE_NO_COMMAND);
    // Command returns with the control still held: stay neutral.
    CHECK(rclink_drive_update(&d, 4040, true, 600, 0) == 1500);
    CHECK(d.state == RCLINK_DRIVE_WAIT_NEUTRAL);
    CHECK(rclink_drive_update(&d, 4060, true, 0, 0) == 1500);
    CHECK(rclink_drive_update(&d, 4080, true, 600, 0) > 1545);
}

static void no_command_before_arm_hold_ends(void) {
    rclink_drive_t d;
    rclink_drive_init(&d, &profile, 0);
    CHECK(rclink_drive_update(&d, 100, false, 0, 0) == 1500);
    CHECK(d.state == RCLINK_DRIVE_ARMING);
    CHECK(rclink_drive_update(&d, 5000, false, 0, 0) == 1500);
    CHECK(d.state == RCLINK_DRIVE_NO_COMMAND);
}

static void clock_wrap(void) {
    rclink_drive_t d;
    rclink_drive_init(&d, &profile, 0xfffffc00u);
    CHECK(rclink_drive_update(&d, 0xfffffff0u, true, 0, 0) == 1500);
    CHECK(d.state == RCLINK_DRIVE_ARMING);
    CHECK(rclink_drive_update(&d, 0x00000100u, true, 0, 0) == 1500);
    CHECK(d.state == RCLINK_DRIVE_ARMING);
    rclink_drive_update(&d, 0xfffffc00u + 3000u, true, 0, 0);
    CHECK(d.state == RCLINK_DRIVE_ACTIVE);
}

int main(void) {
    arming_hold_ignores_commands();
    held_control_at_arm_waits_for_neutral();
    shaping();
    command_loss_needs_neutral_to_resume();
    no_command_before_arm_hold_ends();
    clock_wrap();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
