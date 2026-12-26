# Pico W Bluepad32 SPI front end

> **Carried over from before the rc-link restructure (December 2026).** The
> measurements and findings stand; file names, script names and `BATMOBILE_*`
> variables are the old ones. See the top-level README for the current layout.

This firmware makes the Pico W the controller-input half of the Batmobile
handset. Bluepad32 reads the Xbox controller; a fixed 64-byte, CRC-protected
full-duplex SPI exchange sends normalized state to the IdeaSpark and receives
radio status back.

SPI protocol version 2 also sends the controller's cumulative input-report
count and the age of its latest report. The Pico calculates the age locally,
saturating at 65,534 ms; `0xffff` means no report is available. The IdeaSpark
prints both as `pad_reports` and `pad_report_age` in `RADIO_STATS`. This is
instrumentation only: report age does not yet neutralise controller input.

Wiring, with both boards powered from one USB 5 V/VIN rail:

| Pico W | Physical pin | IdeaSpark | Function |
| --- | ---: | --- | --- |
| GP18 | 24 | GPIO18 | SCLK |
| GP19 | 25 | GPIO23 | MOSI |
| GP16 | 21 | GPIO19 | MISO |
| GP17 | 22 | GPIO27 | CS |
| GND | 23 | GND | common ground |

Do not connect the regulated 3.3 V outputs. The Pico is SPI master, mode 0,
1 MHz, and exchanges a frame every 10 ms. The IdeaSpark independently treats
input older than 100 ms as disconnected/neutral.

Build this together with the IdeaSpark `spi-bridge` variant through the parent
`build.sh`; Bluepad32 is pinned to version 4.2.0. The Pico OTA bootloader joins
the local Wi-Fi only while explicitly requested, so its credentials are
required as untracked environment variables:

```sh
../build-spi-bridge.sh
```

The wrapper first loads `~/.config/batmobile/wifi.env` if it exists (outside
the project on purpose; shell syntax, `BATMOBILE_WIFI_SSID='...'` and
`BATMOBILE_WIFI_PASSWORD='...'`, chmod 600; override the path with
`BATMOBILE_WIFI_FILE`). Otherwise it prompts locally for the SSID and reads the
password with terminal echo disabled. It also accepts existing `BATMOBILE_WIFI_SSID` and
`BATMOBILE_WIFI_PASSWORD` environment variables for unattended builds.

The output directory contains:

- `batmobile_picow_bluepad_spi_initial.uf2`: combined Wi-Fi bootloader and
  application, installed once through BOOTSEL and used for recovery.
- `batmobile_picow_bluepad_spi_ota.elf`: subsequent application update image.
- `serial-flash`: the pinned host uploader used by `../upload-pico.sh`.

To enter the updater, connect USB to the IdeaSpark, open its 115200-baud serial
console, and send `pico ota` followed by newline. The Pico sends disconnected,
neutral control frames for 500 ms, acknowledges the request over SPI, and then
reboots into the Wi-Fi-only bootloader. The IdeaSpark OLED shows `PICO OTA WIFI`
and continues sending neutral control packets. With the Mac on the same LAN,
run:

```sh
../upload-pico.sh
```

The script scans the Mac's local `/24` for the updater on TCP port 4242 and
uploads the ELF. Pass an address explicitly (`../upload-pico.sh 192.168.1.42`)
or set `BATMOBILE_OTA_SUBNET` if the LAN is not a `/24`. A successful upload
CRC-seals the application and starts it immediately. If transfer is
interrupted, the bootloader retains control so the upload can be retried;
power-cycling returns to the last valid application unless that application was
already erased.

When a change bumps the shared SPI protocol version, OTA the Pico first while
both boards still speak the old version, then flash the IdeaSpark. Deliberate
version rejection means an old Pico cannot see an OTA request from a newly
flashed IdeaSpark.

This prototype updater has transport CRC checking but no signed-image or
per-device authentication. Its exposure is limited to the explicitly entered
maintenance window on the WPA-protected local LAN. Add signed images before
treating this as a production update path.

The application has no serial output (its USB port hosts the wired pad, below).
Read link health on the IdeaSpark: `spi_ok` in `RADIO_STATS` should rise by about
84/s, the rate measured for the 10 ms relative timer.

Pairing keys are retained. On first use, put the Xbox controller in pairing
mode; subsequent boots should autoconnect. The Pico accepts one wireless gamepad.

## Wired pad on the Pico's USB port (first run on hardware 23 Dec 2026)

The micro-B port is now a USB **host** for the wired Nacon pad (`146b:0d05` /
`146b:0603`), alongside the wireless pad. Both feed the same SPI control frame.

**Consequences**

- The Pico has no USB serial output any more. The IdeaSpark prints a
  `WIRED_PAD` line with each `RADIO_STATS` line.
- `pico ota` still works. For BOOTSEL recovery, unplug the pad's adapter and use
  the port normally.
- The pad takes 5 V from the shared VIN rail (it declares 500 mA; unmeasured).
  **Never plug the Pico into a computer while the rail is powered.**

**Which pad drives:** the wired one whenever it is live; unplug it to go back to
wireless. A pad that takes over sends neutral until both triggers have been
released. A wired pad silent for 100 ms counts as gone.

**Modes:** the pad starts in PS4 mode and falls back to XInput unless feature
report 0x03 is answered (`../../reference/nacon-pad/README.md`). The firmware asks
as soon as the pad enumerates and drives from either mode. TinyUSB's 450 ms
debounce is shortened to 100 ms (`tusb_time_delay_ms_api`), since 450 ms could
miss the PS4 window altogether.

**Light under the PS button (PS4 mode only):** green = driving and truck telemetry
arriving; red = no truck telemetry; amber = release both triggers.

**Watchdog:** TinyUSB's RP2040 host driver panics on some USB errors. A 2 s
watchdog reboots the Pico if that happens or if the SPI timer stops for 1 s; the
IdeaSpark has already gone neutral after 100 ms. Shown as `watchdog_reboot=1`.

`WIRED_PAD` fields (counts since the Pico booted):

| Field | Meaning |
| --- | --- |
| `source` | `none`, `wireless`, `wired`, or `old-pico` (image without this feature) |
| `usb` | `empty`, `ps4-pending`, `ps4-held`, `xinput`, `unsupported` |
| `attaches` | raw connects, including plug bounce and retries after a stuck enumeration |
| `ps4_seen` / `caps_ok` / `ps4_held` | enumerated in PS4 mode / answered 0x03 / stayed |
| `xinput_seen` | enumerated in XInput mode |
| `caps_ms` | last attach to 0x03 request, ms |

**First hardware test** (CYD/ESC output disconnected or wheels off the ground):

1. Flash both boards (either order: the SPI version is unchanged).
2. No wired pad: confirm the Xbox pad still works as before and `usb=empty`.
3. Plug in the Nacon: expect `source=wired`, `lt`/`rt` following the triggers.
4. Replug ~10 times, a few seconds apart, and read the counts. `ps4_held` /
   `attaches` alone misleads: a drop to XInput adds a second attach. Compare
   `ps4_held` with the number of replugs. `ps4_seen=0` means the window was missed.
5. Hold R2 while plugging in, and while unplugging with the Xbox pad's trigger
   held: output must stay neutral until release.

**Results, 23 Dec 2026** (no wireless pad connected; CYD off until the last item):

- First image: PS4 mode held on 3 of 3 enumerations, then no plug-in enumerated
  again. TinyUSB does not clear a control transfer interrupted at address 0;
  `wired_pad.c` now restarts the USB host after each unplug and after 1.5 s without
  enumeration.
- Fixed image: 13 of 13 connections held PS4 mode (12 replugs, plus one already
  connected at boot after the OTA); no XInput fallback, no watchdog reboot.
  0x03 is requested about 155 ms after attach (303 ms at boot).
- L2 and R2 both reach 1020 through the SPI link.
- Not tested: Xbox pad on this image, handover between pads, XInput fallback on
  the Pico, ESC output from the wired pad, 5 V current.
- Cold power-up with the pad connected: goes red by itself, PS4 mode on the first
  attach (0x03 requested at 307 ms).
- No light on some very quick replugs: expected, since the colour is only sent about
  0.7 s after contact.
- Light flickered red/green while telemetry was healthy: a clock-read race in
  `update_pad_light()` (main.c), fixed and reflashed; steady green confirmed.
- Nacon unplugged with a trigger held: CYD goes to neutral immediately (seen on its
  screen). CYD power pulled: the pad's light turns red. Steady green after a replug.
- CYD on: light turned green; the CYD screen followed the triggers (1020 at full)
  and sticks. Over ~28 s, 1395 control packets with 0 lost and 442 telemetry with
  0 lost; radio round trip mean 4 ms, max 13; applied control age mean 26 ms, max 45.

`test/run.sh` runs the report-decoding and pad-selection tests on the Mac.

## Short BLE supervision timeout (22 Nov 2026)

The Xbox pad reports only on change, so a silent pad (dead, out of range) is
indistinguishable from a held-still trigger, and Bluepad32 presents the last
state until the BLE supervision timeout fires (measured ~3.1 s of stale throttle
at the truck). Once the pad is ready, `batmobile_platform.c` keeps the
negotiated interval/latency and requests a **400 ms** supervision timeout
(raised if the BLE minimum demands it; re-applied if the pad renegotiates).
**The Pico W LED turns ON when the controller confirms a timeout <= target**,
and off on disconnect. Measured afterwards: pad-off 420-460 ms after a battery
pull. Details in `../../phases/M0-bench-bringup.md` (task 5).

## OTA gotchas found 22 Nov 2026

- `find_picowota.py` scans the /24 of the Mac's **default-route** address; with
  a full-tunnel VPN up that is the VPN subnet.
  Set `BATMOBILE_OTA_SUBNET` or pass the address.
- Its 0.12 s probe timeout is too short for this Wi-Fi (ping up to ~100 ms).
- Run from a Claude Code session, `serial-flash` and Python got `no route to
  host` while Apple's `/usr/bin/nc` reached port 4242 fine: **macOS Local
  Network privacy** (not the session sandbox; same result with it disabled).
  **Fix: `../upload-pico-relay.sh [address]`** relays loopback
  `127.0.0.1:4242` to the Pico through `nc` (loopback isn't covered), finds the
  Pico W in the ARP table if no address is given, and waits for the updater.
  Proven 22 Nov 2026 (3 uploads). From your own terminal, plain
  `../upload-pico.sh <address>` works too.

## Pad battery (22 Nov 2026)

The Xbox pad's HID reports carry no battery value (Bluepad32's
`controller->battery` stays 0), and Bluepad32 doesn't query the BLE Battery
Service, so `batmobile_platform.c` runs BTstack's `battery_service_client` once
the pad is ready (poll 60 s + notifications; 5 retries 3 s apart). It needs
`MAX_NR_BATTERY_SERVICE_CLIENTS 1` in `btstack_config.h`: the pool defaults to
0 and the connect fails with `0x56` (`BTSTACK_MEMORY_ALLOC_FAILED`). The level
travels as SPI v3 `battery` (0-254, 255 unknown) with `battery_state` /
`battery_status` diagnostics, printed by the IdeaSpark as
`pad_battery=` / `pad_bas=<state>/<status>` (state 5 = level read, status =
percent). The IdeaSpark OLED shows `B<n>%` on the TX line; the ESP-NOW packet
(v3, 47 bytes) carries it to the CYD footer as `PAD BAT <n>%`.
