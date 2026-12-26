// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#ifndef RCLINK_PAD_LOGIC_H
#define RCLINK_PAD_LOGIC_H

// Wired-pad report decoding and wired/wireless selection. Plain C with no
// Pico or USB dependencies, so ../test/run.sh can test it on the Mac.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rclink_spi.h"

// Button and D-pad bits are in rclink_pad.h (shared with the other targets).

// Pedal reading (0-1023) at or below which a trigger counts as released.
#define PAD_PEDAL_RELEASED 40u

// Both return false, leaving *out alone, if the bytes are not an input report.
// Output uses Bluepad32's ranges: axes -512..511 (down positive), pedals
// 0..1023 (0..1020 from an 8-bit trigger).
bool pad_decode_ps4(const uint8_t* report, size_t length,
                    rclink_spi_control_t* out);
bool pad_decode_xinput(const uint8_t* report, size_t length,
                       rclink_spi_control_t* out);

typedef struct {
    uint8_t source;             // RCLINK_SPI_SOURCE_*
    bool waiting_for_release;   // neutral until both triggers are released
} pad_selector_t;

// Chooses the pad that drives. The wired pad wins whenever it is live. A pad
// that takes over sends neutral until its triggers have been released, so
// plugging or unplugging one with a trigger held cannot jump the throttle.
// (A wireless pad that connects when nothing was driving is not held back:
// that is how the bridge has always behaved.)
void pad_select(pad_selector_t* selector,
                const rclink_spi_control_t* wireless, bool wireless_live,
                const rclink_spi_control_t* wired, bool wired_live,
                rclink_spi_control_t* out, bool* connected);

// --- Link-quality light -------------------------------------------------------
//
// The pad's light shows the signal strength the vehicle reports for the
// handset. A single reading moves by 10 dB or more as people and hands move
// near the antennas, so the light follows a smoothed value and only changes
// colour once that has clearly moved into the next step.
#define PAD_RSSI_STRONG_DBM (-55)   // top step and above: green
#define PAD_RSSI_WEAK_DBM (-90)     // bottom step and below: orange
#define PAD_LIGHT_STEPS 8
#define PAD_LIGHT_SMOOTHING_MS 1000 // time constant of the smoothing
// How far past a step boundary the smoothed value must go before the light
// changes, in 1/256ths of a step.
#define PAD_LIGHT_HYSTERESIS_Q8 64

typedef struct {
    bool primed;
    int32_t smoothed_q8;  // dBm x 256
    uint8_t step;         // 0 (weak) .. PAD_LIGHT_STEPS - 1 (strong)
} pad_link_light_t;

// Feed the latest reading and the time since the previous call; returns the
// step to show. RCLINK_RSSI_UNKNOWN restarts the smoothing and shows the top
// step: a vehicle that does not measure signal must not look like a failing
// link.
uint8_t pad_link_light_update(pad_link_light_t* state, int8_t vehicle_rssi,
                              uint32_t elapsed_ms);

typedef enum {
    PAD_LIGHT_LINK_LOST,  // red: pad works, no telemetry from the vehicle
    PAD_LIGHT_WAITING,    // blue: release both triggers
    PAD_LIGHT_DRIVING,    // green fading through amber to orange with the step
} pad_light_t;

// Colour for the pad's light. The step is used only while driving.
void pad_light_colour(pad_light_t light, uint8_t step, uint8_t rgb[3]);

#endif
