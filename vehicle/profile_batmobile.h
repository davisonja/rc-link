// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Vehicle profile: Tyco 1:6 Batmobile monster truck, HYRC X60 brushed ESC.
#pragma once

#include "rclink_drive.h"

#define PROFILE_NAME "Batmobile"

// X60 measured 26 Oct 2026: dead band about 1464-1538 us around neutral.
// Each direction starts just past its edge.
constexpr rclink_drive_profile_t PROFILE_DRIVE = {
    /* esc_min_us */ 1000,
    /* esc_neutral_us */ 1500,
    /* esc_max_us */ 2000,
    /* esc_forward_start_us */ 1545,
    /* esc_reverse_start_us */ 1457,
    /* arm_hold_ms */ 3000,
};

// No COMMAND for this long is link loss. The X60's own signal-loss cut takes
// 0.1-0.75 s (measured 22 Nov 2026), so this is the failsafe that matters.
constexpr uint32_t PROFILE_LINK_TIMEOUT_MS = 250;
