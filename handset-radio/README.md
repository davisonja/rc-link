# IdeaSpark Bluepad32 ESP-NOW bridge

> **Carried over from before the rc-link restructure (December 2026).** The
> measurements and findings stand; file names, script names and `BATMOBILE_*`
> variables are the old ones. See the top-level README for the current layout.

This is the Batmobile controller bridge. It runs Bluepad32 on the IdeaSpark
**ESP32 OLED-0.96 V3.0**, reads an Xbox Series controller, and sends a
versioned 47-byte (v3, incl. pad battery) control packet to the CYD receiver at 50 Hz. The CYD returns
70-byte version 3 encrypted telemetry at a nominal 10 Hz.

The `spi-bridge` build moves Bluepad32 to the Pico W and keeps the IdeaSpark's
Bluetooth controller stopped. The Pico supplies controller snapshots over a
CRC-protected 64-byte SPI exchange on GPIO 18/23/19/27
(SCLK/MOSI/MISO/CS). A dedicated priority-4 SPI task receives at 100 Hz and
returns radio status in the same transaction. If no valid SPI frame arrives
for 100 ms, the IdeaSpark marks the controller disconnected and sends neutral
controls; the CYD's independent radio failsafe still remains the final guard.

The large-text OLED dashboard shows:

- measured transmit rate and average interval
- MAC-layer unicast delivery successes (`OK`)
- deliveries that exhausted their retries (`L`)
- local enqueue errors (`E`)
- ESP-NOW channel and controller connection state
- receiver-turnaround-adjusted radio round-trip time and applied-state age

The OLED rotates between the live link page and separate accumulated radio RTT
and applied-state-age pages. Each statistics page shows sample count, minimum, mean,
maximum, p95, and p99. Percentiles come from a compact two-millisecond-bucket
histogram; minimum, mean, and maximum retain their exact millisecond values.

Serial output at 115200 baud emits a `RADIO_STATS` summary every five seconds.
It includes both timing distributions, control and telemetry delivery results,
receiver gaps, maximum missing burst, fixed-rate control-task supersessions,
telemetry-trigger supersessions, display supersessions, and failsafe entries.
Statistics reset when the board reboots.

Control state is deliberately displayed at the receiver rather than on this
OLED, so the visible response includes the radio hop.

The panel is physically two-colour: its top 16 pixel rows are yellow and its
lower 48 rows are blue. This is a fixed filter in the OLED, not a colour mode
controlled by software. The sketch uses a bold 14-pixel heading in the yellow
band and three widely spaced, bold 14-pixel status rows in the blue area.
The display redraws only when its text changes and uses a 400 kHz I2C bus. A
dedicated FreeRTOS task schedules radio transmission every 20 ms from a copied
controller snapshot, so a full OLED transfer cannot delay the 50 Hz control
stream.

The radio uses AES-128 CCMP encrypted unicast on ESP-NOW channel 1. The CYD's
station MAC is allow-listed as the sole destination. The PMK and per-peer LMK
must match the receiver sketch.

Control protocol version 2 also carries the cumulative sender delivery
counters and latest radio-RTT/state-age values so the CYD can display or log them. Telemetry
protocol version 3 echoes the original IdeaSpark timestamps for both the
radio-received command and the latest state consumed by the CYD control task;
no clock synchronization is needed. It also returns the CYD's receive-to-reply
turnaround, which is removed from radio RTT, plus the CYD's loss,
queue-supersession, maximum-burst, and failsafe counters. Applied-state age is
named separately because the control task may have consumed a newer snapshot
than the packet that triggered telemetry.

The telemetry packet also returns CYD-side telemetry delivery successes,
delivery failures, enqueue errors, and trigger supersessions. These distinguish
a reverse RF failure from a local send rejection or delayed telemetry task.

A sequence number advances only when `esp_now_send` accepts the packet. Local
enqueue errors remain visible as `E` but are not misclassified by the CYD as
over-air sequence gaps.

## Arduino IDE setup

The recommended reproducible build is the parent firmware directory's
[`build.sh`](../build.sh), which uses this sketch's pinned `sketch.yaml`
profile. The manual IDE setup below remains useful for interactive development.
The profile fixes uploads at 115200 baud because this board's USB-UART path
has not uploaded reliably at 921600 baud.

To build the controlled radio-test variant with Bluepad32 omitted and
Bluetooth stopped, run:

```sh
BATMOBILE_IDEASPARK_MODE=bluetooth-off ../build.sh
```

It writes a separate `ideaspark-bluetooth-off/output` artifact, shows
`BT OFF > ESPNOW` on the OLED, and prints `bt=off` in every `RADIO_STATS`
record. It always sends a neutral/disconnected controller snapshot and is a
measurement build, not a usable handset build.

To build the working split-controller variant plus the Pico W firmware, run:

```sh
../build-spi-bridge.sh
```

Its OLED uses `PICO > ESPNOW`, `PICO WAITING`, and `SPI LINK LOST` headings.
Serial `RADIO_STATS` records use `input=spi` and add SPI age, valid-frame, and
CRC/error counters. SPI protocol version 2 additionally logs the cumulative
Xbox input-report count as `pad_reports` and the Pico-calculated latest-report
age as `pad_report_age`; `65535` means no report is available. These fields are
currently diagnostic and do not yet enforce a controller-report timeout.

The same SPI return frame carries the deliberate Pico maintenance request.
Send `pico ota` followed by newline to the IdeaSpark's 115200-baud serial
console. It holds the request until the Pico acknowledges, while the Pico sends
neutral frames for 500 ms before rebooting into its local-Wi-Fi updater. The
OLED then shows `PICO OTA WIFI`; run `../upload-pico.sh` from the firmware
directory. `pico ota cancel` clears a request that has not yet been
acknowledged.

1. In Arduino IDE Preferences, add both board-manager URLs:

   ```text
   https://raw.githubusercontent.com/espressif/arduino-esp32/gh-pages/package_esp32_index.json
   https://raw.githubusercontent.com/ricardoquesada/esp32-arduino-lib-builder/master/bluepad32_files/package_esp32_bluepad32_index.json
   ```

2. In Boards Manager, install **ESP32** and **ESP32 + Bluepad32**.
3. In Library Manager, install **U8g2 by olikraus**.
4. Select **Tools > Board > ESP32 + Bluepad32 Arduino > ESP32 Dev Module**.
5. Use these board settings if the IDE asks:

   - Flash size: 4 MB
   - PSRAM: disabled
   - Flash mode: DIO
   - CPU frequency: 240 MHz

6. Open `ideaspark_bluepad_display.ino`, choose the IdeaSpark board's serial
   port, and upload. If automatic upload fails, hold **BOOT**, click Upload,
   and release BOOT when the IDE starts connecting.

The firmware uses the board's built-in SSD1306 display on GPIO 21 (SDA) and
GPIO 22 (SCL). It probes both common OLED addresses, `0x3c` and `0x3d`.

## Pair the Xbox Series controller

1. Power the IdeaSpark board over micro-USB. The screen should show the
   ESP-NOW transmit dashboard and `PAD OFF`.
2. Turn on the controller with the Xbox button.
3. Hold the controller's Pair button until the Xbox button flashes rapidly.
4. Wait for `PAD ON`, then exercise the controls while watching the CYD.

Pairing keys are retained across reboots. Pairing this controller to the ESP32
replaces its previously remembered Bluetooth host; double-pressing Pair may
switch it back to its remembered Xbox Wireless host if one exists.

If pairing becomes wedged, temporarily add `BP32.forgetBluetoothKeys();` after
`BP32.setup(...)`, upload and boot once, then remove it and upload again.

## What this proves

This experiment verifies the actual controller, Bluepad32, encrypted ESP-NOW
transport, analogue trigger mapping, and display hardware before truck control
is added. Nothing in this sketch drives an ESC or steering output.
