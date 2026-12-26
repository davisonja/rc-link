# CYD ESC PWM test

> **Carried over from before the rc-link restructure (December 2026).** The
> measurements and findings stand; file names, script names and `BATMOBILE_*`
> variables are the old ones. See the top-level README for the current layout.

M0 bench driver for the ESP32-2432S028R CYD. It outputs servo-style ESC
PWM on **CN1 IO22**: 50 Hz, 20 ms period, with the command carried in the high
time only.

- **1500 us neutral from the first line of `setup()`.** The LEDC duty is set
  before the pin is attached, so the first pulse out is neutral. Between reset
  and `setup()` the pin is undriven, which the ESC sees as "no signal", not as
  throttle.
- **Neutral is held for 3 s** (arming) before serial commands are accepted.
- **Serial commands at 115200** then drive it (below). **BOOT (IO0) always
  forces neutral** and cancels anything running.
- Widths are clamped to 1000-2000 us in `esc_pwm.h`. LEDC runs at 16 bits, about
  0.31 us per step.

`esc_pwm.h` has no display or radio dependencies, so it can move into the
receiver and later the drive controller as the throttle module.

## Serial commands

One per line, at 115200 baud:

| Command | Effect |
|---|---|
| `1530` | set the width (clamped to 1000-2000) |
| `n` | neutral, 1500 us |
| `+10` / `-10` | nudge from the current width |
| `ramp 1500 1600 5000` | linear ramp over 5 s, then hold the end value |
| `dwell 150` | forward 1700 for 1 s, brake 1300 for 0.5 s, neutral for 150 ms, then 1300 for 1.5 s (reverse if the dwell was long enough), then neutral |
| `off` / `low` / `high` | stop the pulses: pin floating / held LOW / held HIGH (signal-loss checks); any width command restores pulses |
| `fb` | count ESC-output edges on IO27 for 500 ms (~2000/s when pulsing at 1 kHz) |
| `cutout off` / `low` / `high` | neutral 2.5 s (re-arm), drive 1700 for 1 s, confirm the output is pulsing, stop the pulses that way, and report the ms until the ESC output stops; ends at neutral |
| `?` / `help` | status / command list |

**Feedback wiring for `fb` / `cutout`:** one X60 motor lead → **10 kΩ → IO27 (CN1
yellow)**, with **6.8 kΩ from IO27 to GND (black)**. That's 7.4 V → 3.0 V; keep the
supply under ~8.9 V or IO27 exceeds 3.6 V. **Use the X60's RED motor lead** (confirmed 22 Nov 2026). If `fb` reads ~0,
check the width is above neutral (e.g. `1700`) before suspecting the wiring.

Commands are ignored during the 3 s arming hold. A new command cancels a
running ramp or dwell. The screen does not redraw while a sequence runs,
because a redraw blocks for ~30-40 ms; serial logs each step instead. Width
changes take effect on the next 20 ms frame, so dwell times are good to about
+/-20 ms.

Open the monitor **before** switching the ESC on: opening the port resets the
CYD, which the ESC sees as signal loss.

```sh
arduino-cli monitor -p /dev/cu.usbserial-10 --config baudrate=115200
```

## Scope check

Probe IO22, ground clip on CN1 GND, nothing else on CN1. Expect 0-3.3 V, a
20 ms period (~5 ms/div), and a width that tracks the screen (~500 us/div).
Then add the X60 per `../../phases/M0-bench-bringup.md`.

## Build and flash

`../build.sh` builds it along with the other sketches, using this directory's
pinned `sketch.yaml` and the receiver's `cyd_tft_setup.h`. Flash the output with:

```sh
arduino-cli upload --profile cyd -p /dev/cu.usbserial-XXXX \
  --input-dir "$TMPDIR/batmobile-firmware-build/cyd-pwm-test/output" .
```

run from this directory. Flashing this replaces the ESP-NOW receiver on the CYD;
reflash `../cyd_espnow_receiver/` afterwards to get it back.
