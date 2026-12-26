// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "pad_logic.h"

#include <string.h>

static int16_t axis_from_u8(uint8_t value) {
    // Same scaling as Bluepad32's DS4 parser.
    return (int16_t)(((int)value - 127) * 4);
}

static int16_t read_i16(const uint8_t* bytes) {
    return (int16_t)(uint16_t)(bytes[0] | ((uint16_t)bytes[1] << 8));
}

static uint8_t dpad_from_hat(uint8_t hat) {
    static const uint8_t directions[8] = {
        RCLINK_DPAD_UP,
        RCLINK_DPAD_UP | RCLINK_DPAD_RIGHT,
        RCLINK_DPAD_RIGHT,
        RCLINK_DPAD_DOWN | RCLINK_DPAD_RIGHT,
        RCLINK_DPAD_DOWN,
        RCLINK_DPAD_DOWN | RCLINK_DPAD_LEFT,
        RCLINK_DPAD_LEFT,
        RCLINK_DPAD_UP | RCLINK_DPAD_LEFT,
    };
    // A DS4 rests at 8; the Nacon rests at 15.
    return hat < 8 ? directions[hat] : 0;
}

bool pad_decode_ps4(const uint8_t* report, size_t length,
                    rclink_spi_control_t* out) {
    if (length < 10 || report[0] != 0x01) return false;
    rclink_spi_control_t c;
    memset(&c, 0, sizeof(c));

    c.axis_x = axis_from_u8(report[1]);
    c.axis_y = axis_from_u8(report[2]);
    c.axis_rx = axis_from_u8(report[3]);
    c.axis_ry = axis_from_u8(report[4]);
    c.dpad = dpad_from_hat(report[5] & 0x0f);

    if (report[5] & 0x10) c.buttons |= RCLINK_BTN_X;  // square, west
    if (report[5] & 0x20) c.buttons |= RCLINK_BTN_A;  // cross, south
    if (report[5] & 0x40) c.buttons |= RCLINK_BTN_B;  // circle, east
    if (report[5] & 0x80) c.buttons |= RCLINK_BTN_Y;  // triangle, north
    if (report[6] & 0x01) c.buttons |= RCLINK_BTN_SHOULDER_L;
    if (report[6] & 0x02) c.buttons |= RCLINK_BTN_SHOULDER_R;
    if (report[6] & 0x04) c.buttons |= RCLINK_BTN_TRIGGER_L;
    if (report[6] & 0x08) c.buttons |= RCLINK_BTN_TRIGGER_R;
    if (report[6] & 0x10) c.misc_buttons |= RCLINK_MISC_SELECT;  // Share
    if (report[6] & 0x20) c.misc_buttons |= RCLINK_MISC_START;   // Options
    if (report[6] & 0x40) c.buttons |= RCLINK_BTN_THUMB_L;
    if (report[6] & 0x80) c.buttons |= RCLINK_BTN_THUMB_R;
    if (report[7] & 0x01) c.misc_buttons |= RCLINK_MISC_SYSTEM;
    if (report[7] & 0x02) c.misc_buttons |= RCLINK_MISC_CAPTURE;  // touchpad click

    c.brake = (uint16_t)(report[8] * 4u);
    c.throttle = (uint16_t)(report[9] * 4u);
    *out = c;
    return true;
}

static int16_t axis_from_i16(int16_t value) {
    // Floor division by 64: -32768..32767 becomes -512..511.
    const int v = value;
    return (int16_t)(v >= 0 ? v / 64 : -((-v + 63) / 64));
}

static int16_t inverted_axis_from_i16(int16_t value) {
    // XInput is up positive, Bluepad32 down positive. ~v is -v-1, which maps
    // the full range onto itself without overflowing at -32768.
    return axis_from_i16((int16_t)~value);
}

bool pad_decode_xinput(const uint8_t* report, size_t length,
                       rclink_spi_control_t* out) {
    if (length < 14 || report[0] != 0x00 || report[1] != 0x14) return false;
    rclink_spi_control_t c;
    memset(&c, 0, sizeof(c));

    if (report[2] & 0x01) c.dpad |= RCLINK_DPAD_UP;
    if (report[2] & 0x02) c.dpad |= RCLINK_DPAD_DOWN;
    if (report[2] & 0x04) c.dpad |= RCLINK_DPAD_LEFT;
    if (report[2] & 0x08) c.dpad |= RCLINK_DPAD_RIGHT;
    if (report[2] & 0x10) c.misc_buttons |= RCLINK_MISC_START;
    if (report[2] & 0x20) c.misc_buttons |= RCLINK_MISC_SELECT;
    if (report[2] & 0x40) c.buttons |= RCLINK_BTN_THUMB_L;
    if (report[2] & 0x80) c.buttons |= RCLINK_BTN_THUMB_R;
    if (report[3] & 0x01) c.buttons |= RCLINK_BTN_SHOULDER_L;
    if (report[3] & 0x02) c.buttons |= RCLINK_BTN_SHOULDER_R;
    if (report[3] & 0x04) c.misc_buttons |= RCLINK_MISC_SYSTEM;
    if (report[3] & 0x10) c.buttons |= RCLINK_BTN_A;
    if (report[3] & 0x20) c.buttons |= RCLINK_BTN_B;
    if (report[3] & 0x40) c.buttons |= RCLINK_BTN_X;
    if (report[3] & 0x80) c.buttons |= RCLINK_BTN_Y;

    c.brake = (uint16_t)(report[4] * 4u);
    c.throttle = (uint16_t)(report[5] * 4u);
    // XInput has no trigger buttons; same threshold as Bluepad32's Xbox parser.
    if (c.brake >= 32) c.buttons |= RCLINK_BTN_TRIGGER_L;
    if (c.throttle >= 32) c.buttons |= RCLINK_BTN_TRIGGER_R;

    c.axis_x = axis_from_i16(read_i16(report + 6));
    c.axis_y = inverted_axis_from_i16(read_i16(report + 8));
    c.axis_rx = axis_from_i16(read_i16(report + 10));
    c.axis_ry = inverted_axis_from_i16(read_i16(report + 12));
    *out = c;
    return true;
}

static void neutralise(rclink_spi_control_t* c) {
    // Controls only: report age/count and battery stay as diagnostics.
    c->buttons = 0;
    c->dpad = 0;
    c->misc_buttons = 0;
    c->axis_x = c->axis_y = c->axis_rx = c->axis_ry = 0;
    c->brake = c->throttle = 0;
}

void pad_select(pad_selector_t* selector,
                const rclink_spi_control_t* wireless, bool wireless_live,
                const rclink_spi_control_t* wired, bool wired_live,
                rclink_spi_control_t* out, bool* connected) {
    const uint8_t wanted = wired_live ? RCLINK_SPI_SOURCE_WIRED
        : wireless_live ? RCLINK_SPI_SOURCE_WIRELESS
                        : RCLINK_SPI_SOURCE_NONE;
    if (wanted != selector->source) {
        selector->waiting_for_release =
            wanted == RCLINK_SPI_SOURCE_WIRED ||
            (wanted == RCLINK_SPI_SOURCE_WIRELESS &&
             selector->source == RCLINK_SPI_SOURCE_WIRED);
        selector->source = wanted;
    }

    *connected = wanted != RCLINK_SPI_SOURCE_NONE;
    *out = wanted == RCLINK_SPI_SOURCE_WIRED ? *wired : *wireless;
    if (!*connected) {
        neutralise(out);
        return;
    }
    if (selector->waiting_for_release) {
        if (out->brake <= PAD_PEDAL_RELEASED &&
            out->throttle <= PAD_PEDAL_RELEASED) {
            selector->waiting_for_release = false;
        } else {
            neutralise(out);
        }
    }
}

uint8_t pad_link_light_update(pad_link_light_t* state, int8_t vehicle_rssi,
                              uint32_t elapsed_ms) {
    const uint8_t top = PAD_LIGHT_STEPS - 1;
    if (vehicle_rssi == RCLINK_RSSI_UNKNOWN) {
        state->primed = false;
        state->step = top;
        return top;
    }

    const int32_t reading_q8 = (int32_t)vehicle_rssi * 256;
    // Position on the scale in 1/256ths of a step: 0 at WEAK, STEPS at STRONG.
    const int32_t span = PAD_RSSI_STRONG_DBM - PAD_RSSI_WEAK_DBM;
    if (!state->primed) {
        state->primed = true;
        state->smoothed_q8 = reading_q8;
        int32_t first = ((reading_q8 - PAD_RSSI_WEAK_DBM * 256) *
                         PAD_LIGHT_STEPS) / span / 256;
        state->step = (uint8_t)(first < 0 ? 0 : first > top ? top : first);
        return state->step;
    }

    if (elapsed_ms > PAD_LIGHT_SMOOTHING_MS) elapsed_ms = PAD_LIGHT_SMOOTHING_MS;
    state->smoothed_q8 += ((reading_q8 - state->smoothed_q8) *
                           (int32_t)elapsed_ms) / PAD_LIGHT_SMOOTHING_MS;

    const int32_t position_q8 =
        ((state->smoothed_q8 - PAD_RSSI_WEAK_DBM * 256) * PAD_LIGHT_STEPS) /
        span;
    const int32_t lower = (int32_t)state->step * 256 - PAD_LIGHT_HYSTERESIS_Q8;
    const int32_t upper =
        ((int32_t)state->step + 1) * 256 + PAD_LIGHT_HYSTERESIS_Q8;
    if (position_q8 < lower || position_q8 >= upper) {
        int32_t step = position_q8 < 0 ? 0 : position_q8 / 256;
        if (step > top) step = top;
        state->step = (uint8_t)step;
    }
    return state->step;
}

void pad_light_colour(pad_light_t light, uint8_t step, uint8_t rgb[3]) {
    if (light == PAD_LIGHT_LINK_LOST) {
        rgb[0] = 255; rgb[1] = 0; rgb[2] = 0;
    } else if (light == PAD_LIGHT_WAITING) {
        rgb[0] = 0; rgb[1] = 0; rgb[2] = 255;
    } else {
        // Green at the top step, amber in the middle, orange at the bottom.
        // It stops short of pure red, which means the link is lost.
        if (step > PAD_LIGHT_STEPS - 1) step = PAD_LIGHT_STEPS - 1;
        rgb[0] = (uint8_t)(step >= 4 ? ((7u - step) * 255u) / 3u : 255u);
        rgb[1] = (uint8_t)(step >= 4 ? 255u : 60u + (step * 195u) / 4u);
        rgb[2] = 0;
    }
}
