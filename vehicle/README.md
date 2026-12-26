# CYD ESP-NOW receiver

> **Carried over from before the rc-link restructure (December 2026).** The
> measurements and findings stand; file names, script names and `BATMOBILE_*`
> variables are the old ones. See the top-level README for the current layout.

Bench receiver for the Batmobile controller experiment. It targets the
on-hand **ESP32-2432S028R Cheap Yellow Display** and receives the 50 Hz,
47-byte version 3 control packet (v3 adds the pad battery, 22 Nov 2026) sent by `../ideaspark_bluepad_display/` using
AES-128 CCMP encrypted ESP-NOW unicast on channel 1. It returns 70-byte
version 3 telemetry at a nominal 10 Hz.

The 320x240 display shows:

- link/controller state, with a green, orange, or red heading
  - The bench CYD showed inverted colours (22 Nov 2026: `XBOX > CYD` came out
    **purple**). `cyd_tft_setup.h` now defines `TFT_INVERSION_ON`; if a
    different CYD batch then looks inverted, remove it.
  - Display rotation is `setRotation(3)` (landscape, 180 deg from the old 1).
- total packets, packets per second, radio-level sequence gaps, maximum missing
  burst (`B`), fixed-rate control-task supersessions (`C`), display-task
  supersessions (`U`), cumulative loss percentage, and packet age
- failsafe-entry count (`F`)
- both Xbox sticks and analogue triggers
- pressed button names
- sender MAC and radio channel
- receiver-turnaround-adjusted radio RTT and applied-state age (`R/A`)

If no valid packet arrives for 250 ms, the display changes to
`LINK LOST - NEUTRAL` and all shown controls return to zero.

**ESC output (added 22 Nov 2026, M0 task 4):** servo PWM on **CN1 IO22** (via
1 kOhm to the X60 signal), using `esc_pwm.h` (a copy of the module in
`../cyd_pwm_test/`). Neutral 1500 us from the first line of `setup()`, held 3 s
to arm. The 50 Hz control task maps the right trigger to 1545-2000 us and the
left trigger to 1457-1000 us (2% deadzone; left wins if both are pressed; the
X60 in F/B/R decides brake vs reverse). The output is 1500 us unless armed, the
link is alive and the pad is connected. The screen shows `ESC <us> <state>`;
serial logs arming and link transitions. Flashing this sketch onto the CYD
replaces `cyd_pwm_test`.

The receiver callback feeds two independent one-slot queues. A dedicated
FreeRTOS task consumes the control queue every 20 ms with latest-state
semantics, while the Arduino loop consumes the display queue as a passive
observer. The control task clears its applied state to neutral on timeout and
an independent event-driven telemetry task replies as soon as every fifth
packet schedules it. Consequently, neither control timing nor telemetry
turnaround depends on TFT drawing time, and a reply does not wait until the
next 20 ms control tick where it could collide with the following inbound
frame. `C` and `U` make control and display supersessions visible separately.

## Build configuration

The recommended reproducible build is the parent firmware directory's
[`build.sh`](../build.sh). It uses this sketch's pinned `sketch.yaml` profile
and force-includes the repository-owned `cyd_tft_setup.h`.

Select **ESP32 Dev Module** from the normal Espressif ESP32 board package.
For manual Arduino IDE builds, configure TFT_eSPI `User_Setup.h` for this CYD:

- ILI9341_2 driver
- MISO 12, MOSI 13, SCLK 14
- CS 15, DC 2, reset tied to board reset
- backlight GPIO 21, active high

Both ends must use the same packet layout, version, ESP-NOW channel, PMK, LMK,
and allow-listed peer MAC addresses.

Every fifth valid packet reaching the receive callback schedules telemetry.
The reply echoes both that packet's sequence/timestamp and the latest state
consumed by the fixed-rate control task. It also returns cumulative receive,
gap, control/display supersession, maximum-gap-burst, and failsafe-entry
counters. A one-byte saturated receive-to-reply turnaround lets the IdeaSpark
remove CYD scheduling time from radio RTT. Battery voltage is reserved but
unknown on this bench target. Telemetry delivery successes, delivery failures,
local enqueue errors, and overwritten telemetry triggers are also returned so
intermittent reverse-link stalls can be attributed correctly.

Telemetry protocol version 3 is a 70-byte packet and is not compatible with
the earlier 46-byte version 1 or 58-byte version 2 reply. Flash the matching
IdeaSpark and CYD builds as a pair.

## Bench result

The first gap counter ran after a one-slot "latest command wins" queue, so it
incorrectly mixed radio loss with states superseded while the TFT task was
busy. Sequence accounting now happens in the ESP-NOW receive callback and the
two figures are shown separately.

At about 0.75 m, encrypted unicast reached sequence 9,500 with `Gap 0` and
`UI 13`; the IdeaSpark simultaneously showed `L0 E0`. Thus no radio delivery
loss was observed, while 13 already-received older states were harmlessly
replaced by fresher complete states. There was no visible control lag.
