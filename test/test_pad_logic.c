// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Host tests for ../handset-input/src/pad_logic.c. Run with ./run.sh.
// "Captured" reports are real ones from the Nacon pad, 23 Dec 2026.
#include <stdio.h>
#include <string.h>

#include "pad_logic.h"

static int failures;
static int checks;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; \
    printf("FAIL %s:%d: %s\n", __func__, __LINE__, #x); } } while (0)

static void ps4_captured_rest(void) {
    // 01 80 d4 00 80 0f 00 00 00 00 ... (first report after plug-in)
    uint8_t r[64] = {0x01, 0x80, 0xd4, 0x00, 0x80, 0x0f};
    r[35] = r[39] = 0x80;
    rclink_spi_control_t c;
    CHECK(pad_decode_ps4(r, sizeof(r), &c));
    CHECK(c.dpad == 0 && c.buttons == 0 && c.misc_buttons == 0);
    CHECK(c.brake == 0 && c.throttle == 0);
    CHECK(c.axis_x == 4 && c.axis_rx == -508 && c.axis_ry == 4);
}

static void ps4_controls(void) {
    uint8_t r[64] = {0x01, 0, 255, 127, 127, 0x08, 0, 0, 255, 128};
    rclink_spi_control_t c;
    CHECK(pad_decode_ps4(r, sizeof(r), &c));
    CHECK(c.axis_x == -508 && c.axis_y == 512 && c.axis_rx == 0);
    CHECK(c.brake == 1020 && c.throttle == 512);
    static const uint8_t hats[8] = {1, 5, 4, 6, 2, 10, 8, 9};
    for (uint8_t h = 0; h < 16; ++h) {
        r[5] = h;
        CHECK(pad_decode_ps4(r, sizeof(r), &c));
        CHECK(c.dpad == (h < 8 ? hats[h] : 0));
    }
    r[5] = 0x28; r[6] = 0x21; r[7] = 0x03;  // cross, L1, Options, PS + touch click
    CHECK(pad_decode_ps4(r, sizeof(r), &c));
    CHECK(c.buttons == (RCLINK_BTN_A | RCLINK_BTN_SHOULDER_L));
    CHECK(c.misc_buttons == (RCLINK_MISC_START | RCLINK_MISC_SYSTEM |
                             RCLINK_MISC_CAPTURE));
}

static void xinput_captured_rest(void) {
    const uint8_t r[20] = {0x00, 0x14, 0, 0, 0, 0, 0, 0,
                           0xa5, 0x05, 0xa6, 0xc4};
    rclink_spi_control_t c;
    CHECK(pad_decode_xinput(r, sizeof(r), &c));
    CHECK(c.axis_x == 0 && c.axis_y == -23);     // LY 1445, sign flipped
    CHECK(c.axis_rx == -238 && c.axis_ry == -1); // RX -15194: the drift fault
    CHECK(c.buttons == 0 && c.brake == 0 && c.throttle == 0);
}

static void xinput_extremes(void) {
    uint8_t r[20] = {0x00, 0x14, 0x08, 0x10, 255, 7,
                     0x00, 0x80, 0x00, 0x80, 0xff, 0x7f, 0xff, 0x7f};
    rclink_spi_control_t c;
    CHECK(pad_decode_xinput(r, sizeof(r), &c));
    CHECK(c.axis_x == -512 && c.axis_y == 511);
    CHECK(c.axis_rx == 511 && c.axis_ry == -512);
    CHECK(c.dpad == RCLINK_DPAD_RIGHT && c.brake == 1020 && c.throttle == 28);
    CHECK(c.buttons == (RCLINK_BTN_A | RCLINK_BTN_TRIGGER_L));
}

static void rejects_other_reports(void) {
    rclink_spi_control_t c;
    memset(&c, 0x5a, sizeof(c));
    const rclink_spi_control_t before = c;
    const uint8_t led[3] = {0x01, 0x03, 0x0e};  // captured XInput start-up
    const uint8_t rumble[3] = {0x02, 0x03, 0x00};
    const uint8_t cut[13] = {0x00, 0x14};
    CHECK(!pad_decode_xinput(led, 3, &c) && !pad_decode_xinput(rumble, 3, &c));
    CHECK(!pad_decode_xinput(cut, 13, &c) && !pad_decode_xinput(cut, 0, &c));
    CHECK(!pad_decode_ps4(led, 3, &c) && !pad_decode_ps4(cut, 13, &c));
    CHECK(memcmp(&c, &before, sizeof(c)) == 0);
}

static rclink_spi_control_t pad(uint16_t brake, uint16_t throttle) {
    rclink_spi_control_t c;
    memset(&c, 0, sizeof(c));
    c.brake = brake;
    c.throttle = throttle;
    c.axis_x = 100;
    return c;
}

static void wireless_alone_is_unchanged(void) {
    pad_selector_t s = {.source = RCLINK_SPI_SOURCE_NONE};
    rclink_spi_control_t bt = pad(0, 900), usb = pad(0, 0), out;
    bool on;
    pad_select(&s, &bt, false, &usb, false, &out, &on);
    CHECK(!on && out.throttle == 0 && s.source == RCLINK_SPI_SOURCE_NONE);
    pad_select(&s, &bt, true, &usb, false, &out, &on);
    CHECK(on && memcmp(&out, &bt, sizeof(out)) == 0);
}

static void handover_waits_for_release(void) {
    pad_selector_t s = {.source = RCLINK_SPI_SOURCE_NONE};
    rclink_spi_control_t bt = pad(0, 900), usb = pad(0, 700), out;
    bool on;
    pad_select(&s, &bt, true, &usb, false, &out, &on);
    // Wired pad appears with its trigger held.
    pad_select(&s, &bt, true, &usb, true, &out, &on);
    CHECK(on && s.source == RCLINK_SPI_SOURCE_WIRED);
    CHECK(s.waiting_for_release && out.throttle == 0 && out.axis_x == 0);
    usb.throttle = PAD_PEDAL_RELEASED + 1;
    pad_select(&s, &bt, true, &usb, true, &out, &on);
    CHECK(out.throttle == 0);
    usb.throttle = PAD_PEDAL_RELEASED;
    pad_select(&s, &bt, true, &usb, true, &out, &on);
    CHECK(!s.waiting_for_release && out.axis_x == 100);
    usb.throttle = 700;
    pad_select(&s, &bt, true, &usb, true, &out, &on);
    CHECK(out.throttle == 700);
    // Unplugged: the wireless trigger is still held, so stay neutral.
    pad_select(&s, &bt, true, &usb, false, &out, &on);
    CHECK(on && s.source == RCLINK_SPI_SOURCE_WIRELESS && out.throttle == 0);
    bt.throttle = 0;
    pad_select(&s, &bt, true, &usb, false, &out, &on);
    bt.throttle = 900;
    pad_select(&s, &bt, true, &usb, false, &out, &on);
    CHECK(out.throttle == 900);
}

static void unplug_with_no_wireless_is_neutral(void) {
    pad_selector_t s = {.source = RCLINK_SPI_SOURCE_NONE};
    rclink_spi_control_t bt = pad(0, 0), usb = pad(0, 0), out;
    bool on;
    pad_select(&s, &bt, false, &usb, true, &out, &on);
    usb.throttle = 1020;
    pad_select(&s, &bt, false, &usb, true, &out, &on);
    CHECK(on && out.throttle == 1020);
    pad_select(&s, &bt, false, &usb, false, &out, &on);
    CHECK(!on && out.throttle == 0);
    // Replugged with the trigger still held: neutral until released.
    pad_select(&s, &bt, false, &usb, true, &out, &on);
    CHECK(on && out.throttle == 0);
}

static uint8_t settle(pad_link_light_t* light, int8_t rssi) {
    uint8_t step = 0;
    for (int i = 0; i < 1000; ++i) step = pad_link_light_update(light, rssi, 10);
    return step;
}

static void link_light_steps(void) {
    pad_link_light_t light = {0};
    // Unknown shows the top step; the first real reading is taken as it is.
    CHECK(pad_link_light_update(&light, RCLINK_RSSI_UNKNOWN, 10) == 7);
    CHECK(pad_link_light_update(&light, -90, 10) == 0);
    CHECK(pad_link_light_update(&light, RCLINK_RSSI_UNKNOWN, 10) == 7);
    CHECK(pad_link_light_update(&light, -40, 10) == 7);
    CHECK(settle(&light, PAD_RSSI_STRONG_DBM) == 7);
    CHECK(settle(&light, PAD_RSSI_WEAK_DBM) == 0);
    CHECK(settle(&light, -100) == 0);
    CHECK(settle(&light, -70) == 4);  // (90 - 70) * 8 / 35 = 4.6
}

static void link_light_ignores_flicker(void) {
    pad_link_light_t light = {0};
    pad_link_light_update(&light, -70, 10);
    const uint8_t steady = settle(&light, -70);
    // Single readings 12 dB either side of a steady signal, every 100 ms for
    // 10 s: the light must not move.
    int changes = 0;
    for (int i = 0; i < 1000; ++i) {
        const int8_t rssi = (i % 10 == 0) ? (int8_t)((i % 20 == 0) ? -58 : -82)
                                          : (int8_t)-70;
        if (pad_link_light_update(&light, rssi, 10) != steady) ++changes;
    }
    CHECK(changes == 0);
    // Alternating readings either side of a step boundary: one colour.
    settle(&light, -73);
    const uint8_t at_boundary = light.step;
    changes = 0;
    for (int i = 0; i < 2000; ++i) {
        if (pad_link_light_update(&light, (i & 1) ? -72 : -74, 10) != at_boundary) {
            ++changes;
        }
    }
    CHECK(changes == 0);
}

static void link_light_follows_a_real_change(void) {
    pad_link_light_t light = {0};
    pad_link_light_update(&light, -60, 10);
    settle(&light, -60);
    const uint8_t before = light.step;
    // A 20 dB drop shows within three seconds, and not instantly.
    CHECK(pad_link_light_update(&light, -80, 10) == before);
    uint8_t step = before;
    for (int i = 0; i < 300; ++i) step = pad_link_light_update(&light, -80, 10);
    CHECK(step <= before - 3);
    // A long gap between calls does not overshoot the reading.
    pad_link_light_update(&light, -60, 60000);
    CHECK(light.smoothed_q8 == -60 * 256);
}

static void light_colours(void) {
    uint8_t rgb[3];
    pad_light_colour(PAD_LIGHT_DRIVING, 7, rgb);
    CHECK(rgb[0] == 0 && rgb[1] == 255 && rgb[2] == 0);
    pad_light_colour(PAD_LIGHT_DRIVING, 0, rgb);
    CHECK(rgb[0] == 255 && rgb[1] == 60 && rgb[2] == 0);
    pad_light_colour(PAD_LIGHT_DRIVING, 200, rgb);  // out of range clamps
    CHECK(rgb[0] == 0 && rgb[1] == 255);
    pad_light_colour(PAD_LIGHT_LINK_LOST, 7, rgb);
    CHECK(rgb[0] == 255 && rgb[1] == 0 && rgb[2] == 0);
    pad_light_colour(PAD_LIGHT_WAITING, 7, rgb);
    CHECK(rgb[0] == 0 && rgb[1] == 0 && rgb[2] == 255);
    uint8_t previous_green = 0;
    for (uint8_t step = 0; step < PAD_LIGHT_STEPS; ++step) {
        pad_light_colour(PAD_LIGHT_DRIVING, step, rgb);
        CHECK(rgb[1] >= previous_green);
        previous_green = rgb[1];
    }
}

int main(void) {
    link_light_steps();
    link_light_ignores_flicker();
    link_light_follows_a_real_change();
    light_colours();
    ps4_captured_rest();
    ps4_controls();
    xinput_captured_rest();
    xinput_extremes();
    rejects_other_reports();
    wireless_alone_is_unchanged();
    handover_waits_for_release();
    unplug_with_no_wireless_is_neutral();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
