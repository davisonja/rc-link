# Batmobile firmware builds

> **Carried over from before the rc-link restructure (December 2026).** The
> measurements and findings stand; file names, script names and `BATMOBILE_*`
> variables are the old ones. See the top-level README for the current layout.

Run the matching IdeaSpark and CYD builds from this directory or the project
root with:

```sh
./build.sh
```

Each sketch has an Arduino CLI `sketch.yaml` profile that pins its board core,
FQBN options, and library versions. The first build downloads isolated copies
of those dependencies into Arduino CLI's profile cache; subsequent builds use
the pinned cache rather than whichever cores and libraries happen to be
installed globally.

The script uses `arduino-cli` from `PATH`, or falls back to the copy bundled
with Arduino IDE 2 on macOS. It was verified with Arduino CLI 1.4.1.

Build work and exported binaries default to:

```text
$TMPDIR/batmobile-firmware-build/ideaspark/output
$TMPDIR/batmobile-firmware-build/cyd/output
```

The split-controller prototype has its own build mode:

```sh
./build-spi-bridge.sh
```

The wrapper prompts for the local Wi-Fi SSID and reads the password without
echoing it or placing it in shell history. Existing `BATMOBILE_WIFI_SSID` and
`BATMOBILE_WIFI_PASSWORD` environment variables can be used for unattended
builds.

That builds the IdeaSpark as an ESP-NOW-only SPI slave, builds the unchanged
CYD, and builds the Pico W Bluepad32 SPI master. Its additional outputs are:

```text
$TMPDIR/batmobile-firmware-build/ideaspark-spi-bridge/output
$TMPDIR/batmobile-firmware-build/picow-bluepad-spi/output
```

The mode pins Bluepad32, the Pico W Wi-Fi OTA bootloader, and its host uploader
to exact commits. Wi-Fi credentials are embedded only in the generated
bootloader under the temporary build directory, not in repository files. On this
Mac it finds the Pico SDK, ARM compiler, and `picotool` installed by the
Arduino RP2040 package. Set `BATMOBILE_BLUEPAD32_ROOT`, `PICO_SDK_PATH`, or
`BATMOBILE_PICOTOOL` when those live elsewhere. A missing default Bluepad32
checkout is fetched into the build directory, so the first build needs network
access; later builds use the pinned checkouts.

Install `batmobile_picow_bluepad_spi_initial.uf2` through BOOTSEL once. For
later updates, enter `pico ota` in the IdeaSpark serial console and run
`./upload-pico.sh`; it finds the bootloader on the local `/24` and uploads the
generated `batmobile_picow_bluepad_spi_ota.elf`. See
`picow_bluepad_spi/README.md` for recovery, explicit-address, and security
details.

For the repeatable radio-coexistence control case, compile the IdeaSpark with
Bluepad32 omitted and the ESP32 Bluetooth controller stopped:

```sh
BATMOBILE_IDEASPARK_MODE=bluetooth-off ./build.sh
```

That variant is exported to
`$TMPDIR/batmobile-firmware-build/ideaspark-bluetooth-off/output`; the CYD
build is unchanged. The default `normal` mode remains the controller-capable
Bluepad32 build. The Bluetooth-off firmware labels both its OLED page and
`RADIO_STATS` output, so results cannot be mistaken for the normal build.

Set `BATMOBILE_BUILD_DIR` to use another space-free location. The older
Bluepad32 compiler toolchain cannot handle a build path containing spaces.

The CYD build force-includes `cyd_espnow_receiver/cyd_tft_setup.h`. This keeps
the ILI9341 driver, pins, fonts, SPI rates, and backlight polarity in the
repository instead of relying on a modified global TFT_eSPI `User_Setup.h`.
The include is added through `compiler.c.extra_flags` and
`compiler.cpp.extra_flags`; do not put it in `build.extra_flags`, because doing
so replaces the ESP32 core's required architecture and core-configuration
defines rather than appending to them.

`build.sh` deliberately does not upload. The IdeaSpark and CYD can appear at
the same serial-device path at different times, so every upload must first
identify the attached board by its Wi-Fi station MAC. Protocol changes must be
flashed to both boards as a matching pair. The Pico W UF2 can be copied to its
`RPI-RP2` BOOTSEL volume. The combined initial Pico image changes the flash
layout to reserve its Wi-Fi updater, so it must be installed once before the
OTA ELF can be used.
