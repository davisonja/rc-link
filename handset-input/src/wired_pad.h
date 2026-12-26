// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#ifndef RCLINK_WIRED_PAD_H
#define RCLINK_WIRED_PAD_H

#include <stdbool.h>
#include <stdint.h>

#include "pad_logic.h"
#include "rclink_spi.h"

void wired_pad_init(void);

// Call continuously from the main loop. Blocks ~150 ms while a pad enumerates.
void wired_pad_task(void);

// The next two are safe from the SPI timer, which interrupts the main loop.
// Fills the controls and report age/count. Returns true while the pad is live.
bool wired_pad_snapshot(rclink_spi_control_t* controls);
// Fills only the usb_* fields.
void wired_pad_diagnostics(rclink_spi_control_t* controls);

// Light under the PS button. Only PS4 mode has a coloured one. The step sets
// the colour while driving: see pad_light_colour().
void wired_pad_set_light(pad_light_t light, uint8_t step);

#endif
