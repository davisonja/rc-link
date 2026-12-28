# rc-link

A radio-control link built from microcontroller dev boards: a handset that
reads a gamepad, a vehicle end that drives an ESC, and a small packet protocol
between them with telemetry coming back.

It runs today on a Raspberry Pi Pico W and two ESP32 boards. The first vehicle
is a 1:6 monster truck with a brushed ESC.

## Development note/warning/disclaimer

This is a Proof-of-Concept build with Claude Code; while the code that
makes it to `main` has been tested to work with the real hardware involved, it hasn't
necessarily been reviewed (by automated tools or a human), nor has it necessarily been
tested in the real world - we know the vehicle controller drops the ESC to idle when it
loses signal because we pulled the power from the gamepad/handset, not how it actually
behaves at the edge of transmission range, or when it encounters radio interference.

## How it fits together

```
 gamepad ──USB or Bluetooth──▶ handset-input ──SPI──▶ handset-radio
                               (Pico W)               (ESP32 + OLED)
                                                           │
                                                 ESP-NOW   │  COMMAND, INPUT, HANDSET_STATS ▶
                                                           │  ◀ TELEMETRY
                                                           ▼
                                                        vehicle ──servo PWM──▶ ESC
                                                        (ESP32 + TFT)
```

The handset turns whatever it is holding into **channels** (steering, forward,
brake, five spare) and switches. The vehicle turns channels into actuator
outputs. Neither end knows what the other is made of: a different input device
needs a new mapping in the handset only, and a different vehicle needs a new
profile in the vehicle only.

Only `COMMAND` packets drive anything. `INPUT` carries the raw pad state and
pad type for displays and debugging, and can be dropped without affecting
control. The packets are defined in [`common/rclink_radio.h`](common/rclink_radio.h).

## Layout

| Path | What it is |
|---|---|
| `handset-input/` | Pico W firmware: wired (USB host) and Bluetooth gamepads in, SPI out. Pico SDK + Bluepad32. |
| `handset-radio/` | ESP32 firmware: SPI in, ESP-NOW out, status on an OLED. |
| `vehicle/` | ESP32 firmware: ESP-NOW in, ESC out, status on a TFT. Board and vehicle are picked by `board_*.h` and `profile_*.h`. |
| `common/` | The protocol headers and the gamepad-to-channels mapping, shared by all targets. |
| `core/` | Drive logic (arming, failsafe, throttle shaping) in plain C with no hardware dependencies. |
| `esp32/` | ESP32-specific pieces shared between sketches (ESC PWM output, display setup). |
| `bench/esc-pwm-test/` | Bench tool for characterising an ESC: outputs chosen pulse widths. |
| `bench/pic-wifi-programmer/` | Bench tool: an ESP8266 that programs a PIC16(L)F1826/27 over Wi-Fi and bridges its serial port, with a console page. See its README. |
| `bench/pic-serial-echo/` | PIC16F1827 program that echoes its serial port, to test that bridge. |
| `bench/pic-steering-test/` | PIC16F1827 steering controller for a motor-and-contacts steering unit, with programs to map and check the hardware. See its README. |
| `test/` | Host tests for `core/`, the mapping and the pad logic. No boards needed. |
| `tools/` | Over-the-air update scripts for `handset-input` and the vehicle. |
| `docs/` | Notes carried over from earlier work. |

## Safety behaviour

- The vehicle outputs a neutral pulse before anything else in `setup()`.
- No `COMMAND` for 250 ms, or a handset reporting no input device, means
  neutral.
- After boot, link loss or loss of the input device, forward and brake must
  both return to zero before either is honoured again.
- The handset sends neutral if the link from `handset-input` goes quiet for
  100 ms.
- A watchdog resets the vehicle if its control task stops running.

This is hobby firmware for a toy-sized vehicle. It has not been reviewed for
anything where a failure could hurt someone.

## Building

Needs `arduino-cli` (or Arduino IDE 2, which bundles it), CMake, Ninja, Go and
an `arm-none-eabi-gcc` toolchain. The Pico SDK and picotool are taken from the
Arduino RP2040 package if it is installed. Library and platform versions are
pinned in each `sketch.yaml` and in `build.sh`.

```sh
cp local.env.example local.env    # then fill in board addresses and keys
test/run.sh                       # host tests
./build.sh                        # every target, into .build/
./build.sh vehicle                # or just one
```

`local.env` holds the two ESP32 MAC addresses, the ESP-NOW keys and the Wi-Fi
network used for firmware updates. It is never committed.

## Flashing

```sh
./flash.sh vehicle /dev/cu.usbserial-XXXX
./flash.sh handset-radio /dev/cu.usbserial-XXXX
```

`flash.sh` reads the board's MAC first and refuses if it is not the board the
target belongs on.

`handset-input` is installed once by copying
`.build/handset-input/output/handset-input-initial.uf2` to the Pico in BOOTSEL
mode. After that, send `pico ota` on the `handset-radio` serial console and
run `tools/pico-ota.sh`.

A vehicle built with `RCLINK_VEHICLE_OTA=1` in `local.env` can also be updated
without a cable: send `vehicle ota` on the `handset-radio` console and run
`tools/vehicle-ota.sh`. The vehicle only accepts the request with the ESC
output at neutral; it then leaves the radio link, joins Wi-Fi and waits for
the upload, holding neutral throughout. The option is off by default, and a
vehicle built without it has no update path except USB.

All three boards must be updated together when a protocol version changes
(`RCLINK_RADIO_VERSION`, `RCLINK_SPI_VERSION`): mismatched ends ignore each
other, and the vehicle stays in neutral.

## Signal strength

Both ESP32s measure the other's signal strength and the handset shows both
(`V` = handset as heard by the vehicle, `H` = vehicle as heard by the
handset). With a wired DualShock-4-mode pad, the pad's light goes from green
through amber to orange as the vehicle's reading falls from -55 to -90 dBm,
and red when telemetry stops.

## Licence

[MPL-2.0](LICENSE). Third-party code fetched by the build keeps its own
licence: Bluepad32 and BTstack (BTstack is free for non-commercial use only),
picowota, serial-flash, the Pico SDK, arduino-esp32, TFT_eSPI and U8g2.
