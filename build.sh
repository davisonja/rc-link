#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Builds rc-link firmware. Nothing is uploaded: see flash.sh and tools/.
#
#   ./build.sh                 all targets
#   ./build.sh vehicle         one or more of:
#                                handset-input  handset-radio  vehicle
#                                esc-pwm-test
#
# Output goes to .build/<target>/output. Set RCLINK_BUILD_DIR to move it.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
build_root=${RCLINK_BUILD_DIR:-"$root/.build"}
case "$root$build_root" in
  *" "*)
    echo "The repository and build paths must not contain spaces (the embedded toolchains cannot handle them)." >&2
    exit 1
    ;;
esac

[ $# -eq 0 ] && set -- handset-input handset-radio vehicle esc-pwm-test
for target in "$@"; do
  case "$target" in
    handset-input|handset-radio|vehicle|esc-pwm-test) ;;
    *) echo "Unknown target: $target" >&2; exit 1 ;;
  esac
done

# --- Local settings ----------------------------------------------------------

local_env=${RCLINK_LOCAL_ENV:-"$root/local.env"}
if [ -f "$local_env" ]; then
  # Values already in the environment win over the file.
  for name in RCLINK_HANDSET_MAC RCLINK_VEHICLE_MAC RCLINK_ESPNOW_PMK \
      RCLINK_ESPNOW_LMK RCLINK_ESPNOW_CHANNEL RCLINK_MEASURE_RSSI \
      RCLINK_WIFI_SSID RCLINK_WIFI_PASSWORD RCLINK_VEHICLE_OTA \
      RCLINK_OTA_PASSWORD RCLINK_ESPNOW_CHANNELS RCLINK_SWEEP_DWELL_S; do
    eval "preset_$name=\${$name-}"
  done
  # shellcheck disable=SC1090
  . "$local_env"
  for name in RCLINK_HANDSET_MAC RCLINK_VEHICLE_MAC RCLINK_ESPNOW_PMK \
      RCLINK_ESPNOW_LMK RCLINK_ESPNOW_CHANNEL RCLINK_MEASURE_RSSI \
      RCLINK_WIFI_SSID RCLINK_WIFI_PASSWORD RCLINK_VEHICLE_OTA \
      RCLINK_OTA_PASSWORD RCLINK_ESPNOW_CHANNELS RCLINK_SWEEP_DWELL_S; do
    eval "[ -n \"\$preset_$name\" ] && $name=\$preset_$name || true"
  done
fi

# Wi-Fi used for firmware updates only: local.env, else the older credentials
# file, else ask.
load_wifi() {
  wifi_file=${RCLINK_WIFI_FILE:-"$HOME/.config/batmobile/wifi.env"}
  if [ -z "${RCLINK_WIFI_SSID:-}" ] && [ -f "$wifi_file" ]; then
    # shellcheck disable=SC1090
    . "$wifi_file"
    RCLINK_WIFI_SSID=${RCLINK_WIFI_SSID:-${BATMOBILE_WIFI_SSID:-}}
    RCLINK_WIFI_PASSWORD=${RCLINK_WIFI_PASSWORD:-${BATMOBILE_WIFI_PASSWORD:-}}
  fi
  if [ -z "${RCLINK_WIFI_SSID:-}" ] && [ -t 0 ]; then
    printf 'Wi-Fi SSID for firmware updates: ' >&2
    IFS= read -r RCLINK_WIFI_SSID
    printf 'Wi-Fi password (input hidden): ' >&2
    stty -echo
    IFS= read -r RCLINK_WIFI_PASSWORD || true
    stty echo
    printf '\n' >&2
  fi
  if [ -z "${RCLINK_WIFI_SSID:-}" ] || [ -z "${RCLINK_WIFI_PASSWORD:-}" ]; then
    echo "Set RCLINK_WIFI_SSID and RCLINK_WIFI_PASSWORD (local.env) for firmware updates." >&2
    exit 1
  fi
}

c_bytes() {  # aa:bb:cc or aabbcc -> {0xaa,0xbb,0xcc}
  printf '%s' "$1" | tr -d ':' | sed -e 's/../0x&,/g' -e 's/,$//' -e 's/^/{/' -e 's/$/}/'
}

c_string() {  # text -> "text" with \\ and " escaped
  printf '"%s"' "$(printf '%s' "$1" | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g')"
}

hex_length_is() {  # value, digits
  [ "$(printf '%s' "$1" | tr -d ':' | tr -d '0-9a-fA-F' | wc -c)" -eq 0 ] &&
    [ "$(printf '%s' "$1" | tr -d ':' | wc -c)" -eq "$2" ]
}

write_local_header() {
  for name in RCLINK_HANDSET_MAC RCLINK_VEHICLE_MAC RCLINK_ESPNOW_PMK \
      RCLINK_ESPNOW_LMK; do
    eval "value=\${$name-}"
    if [ -z "$value" ]; then
      echo "$name is not set. Copy local.env.example to local.env and fill it in." >&2
      exit 1
    fi
  done
  hex_length_is "$RCLINK_HANDSET_MAC" 12 && hex_length_is "$RCLINK_VEHICLE_MAC" 12 || {
    echo "RCLINK_HANDSET_MAC and RCLINK_VEHICLE_MAC must be 6 hex bytes." >&2; exit 1; }
  hex_length_is "$RCLINK_ESPNOW_PMK" 32 && hex_length_is "$RCLINK_ESPNOW_LMK" 32 || {
    echo "RCLINK_ESPNOW_PMK and RCLINK_ESPNOW_LMK must be 32 hex digits." >&2; exit 1; }
  if [ "${RCLINK_VEHICLE_OTA:-0}" = 1 ]; then
    load_wifi
    if [ -z "${RCLINK_OTA_PASSWORD:-}" ]; then
      echo "RCLINK_VEHICLE_OTA=1 needs RCLINK_OTA_PASSWORD in local.env." >&2
      exit 1
    fi
  fi
  # The channels the link may use (at most four), and the one a board with
  # nothing stored starts on, which must be one of them.
  channel=${RCLINK_ESPNOW_CHANNEL:-1}
  channels=${RCLINK_ESPNOW_CHANNELS:-1,6,11}
  case ",$channels," in
    *[!0-9,]*|*,,*) echo "RCLINK_ESPNOW_CHANNELS must be a list like 1,6,11." >&2; exit 1 ;;
  esac
  case ",$channels," in
    *",$channel,"*) ;;
    *) echo "RCLINK_ESPNOW_CHANNEL ($channel) must be one of RCLINK_ESPNOW_CHANNELS ($channels)." >&2; exit 1 ;;
  esac
  if [ "$(printf '%s' "$channels" | tr ',' '\n' | wc -l)" -gt 3 ]; then
    echo "RCLINK_ESPNOW_CHANNELS can list at most four channels." >&2
    exit 1
  fi
  header="$root/common/rclink_local.h"
  new="$build_root/rclink_local.h.new"
  mkdir -p "$build_root"
  {
    echo "// Generated by build.sh from local.env. Not committed."
    echo "#pragma once"
    echo "#define RCLINK_HANDSET_MAC $(c_bytes "$RCLINK_HANDSET_MAC")"
    echo "#define RCLINK_VEHICLE_MAC $(c_bytes "$RCLINK_VEHICLE_MAC")"
    echo "#define RCLINK_ESPNOW_PMK $(c_bytes "$RCLINK_ESPNOW_PMK")"
    echo "#define RCLINK_ESPNOW_LMK $(c_bytes "$RCLINK_ESPNOW_LMK")"
    echo "#define RCLINK_ESPNOW_CHANNEL $channel"
    echo "#define RCLINK_ESPNOW_CHANNEL_LIST {$channels}"
    echo "#define RCLINK_SWEEP_DWELL_S ${RCLINK_SWEEP_DWELL_S:-10}"
    echo "#define RCLINK_MEASURE_RSSI ${RCLINK_MEASURE_RSSI:-1}"
    echo "#define RCLINK_VEHICLE_OTA ${RCLINK_VEHICLE_OTA:-0}"
    if [ "${RCLINK_VEHICLE_OTA:-0}" = 1 ]; then
      echo "#define RCLINK_WIFI_SSID $(c_string "$RCLINK_WIFI_SSID")"
      echo "#define RCLINK_WIFI_PASSWORD $(c_string "$RCLINK_WIFI_PASSWORD")"
      echo "#define RCLINK_OTA_PASSWORD $(c_string "$RCLINK_OTA_PASSWORD")"
    fi
  } > "$new"
  # Leave the file alone when nothing changed, so builds stay incremental.
  if [ -f "$header" ] && cmp -s "$new" "$header"; then
    rm -f "$new"
  else
    mv "$new" "$header"
    chmod 600 "$header"
  fi
}

# --- ESP32 targets (Arduino CLI, pinned by each sketch.yaml) -------------------

find_arduino_cli() {
  if command -v arduino-cli >/dev/null 2>&1; then
    arduino_cli=$(command -v arduino-cli)
  else
    arduino_cli="/Applications/Arduino IDE.app/Contents/Resources/app/lib/backend/resources/arduino-cli"
  fi
  if [ ! -x "$arduino_cli" ]; then
    echo "arduino-cli was not found; install it or Arduino IDE 2." >&2
    exit 1
  fi
}

build_esp32() {  # target, sketch directory, profile, "tft" or ""
  target=$1
  sketch=$2
  profile=$3
  display=${4:-}
  out="$build_root/$target"
  mkdir -p "$out"
  echo "Building $target..."
  # The shared code (common/, core/, esp32/) is listed as local libraries in
  # each sketch.yaml.
  set -- --profile "$profile" \
    --build-path "$out/work" --output-dir "$out/output"
  if [ "$display" = tft ]; then
    # TFT_eSPI is configured by force-including the board's setup header,
    # not by editing the library. These must be compiler.*.extra_flags:
    # build.extra_flags would replace the core's own defines.
    set -- "$@" \
      --build-property "compiler.c.extra_flags=-include $root/esp32/cyd_tft_setup.h" \
      --build-property "compiler.cpp.extra_flags=-include $root/esp32/cyd_tft_setup.h"
  fi
  "$arduino_cli" compile "$@" "$sketch"
  built="$built
  $out/output"
}

# --- handset-input (Pico SDK, CMake) -----------------------------------------

fetch_pinned() {  # name, url, commit, directory
  if [ ! -d "$4/.git" ]; then
    echo "Fetching pinned $1..."
    mkdir -p "$(dirname "$4")"
    git clone --no-checkout "$2" "$4"
    git -C "$4" checkout "$3"
    git -C "$4" submodule update --init --recursive
  fi
  if [ "$(git -C "$4" rev-parse HEAD)" != "$3" ]; then
    echo "$1 at $4 is not at the pinned commit $3." >&2
    exit 1
  fi
}

apply_patch_once() {  # directory, patch
  if git -C "$1" apply --reverse --check "$2" >/dev/null 2>&1; then
    :  # Already applied.
  elif git -C "$1" apply --check "$2"; then
    git -C "$1" apply "$2"
  else
    echo "Could not apply $(basename "$2")." >&2
    exit 1
  fi
}

newest() {  # glob pattern -> the last match, or nothing
  # shellcheck disable=SC2086
  ls -d $1 2>/dev/null | tail -1
}

build_handset_input() {
  out="$build_root/handset-input"
  deps="$build_root/deps"
  bluepad_root=${RCLINK_BLUEPAD32_ROOT:-"$deps/bluepad32-4.2.0"}
  picowota_root=${RCLINK_PICOWOTA_ROOT:-"$deps/picowota"}
  serial_flash_root=${RCLINK_SERIAL_FLASH_ROOT:-"$deps/serial-flash"}
  # The Pico SDK, ARM compiler and picotool default to the copies the Arduino
  # RP2040 package installs.
  arduino_rp2040="$HOME/Library/Arduino15/packages/rp2040"
  pico_sdk=${PICO_SDK_PATH:-$(newest "$arduino_rp2040/hardware/rp2040/*/pico-sdk")}
  picotool=${RCLINK_PICOTOOL:-$(newest "$arduino_rp2040/tools/pqt-picotool/*/picotool")}

  load_wifi

  fetch_pinned "Bluepad32 4.2.0" https://github.com/ricardoquesada/bluepad32.git \
    6efa7123fe8badf5a40ad1205743a80b31c00ea4 "$bluepad_root"
  fetch_pinned "picowota" https://github.com/usedbytes/picowota.git \
    ac8960b274f0f76013364a9b83325036cb52f030 "$picowota_root"
  fetch_pinned "serial-flash" https://github.com/usedbytes/serial-flash.git \
    51e30aae59cde7daa17cb43accabf6d1315964b8 "$serial_flash_root"
  apply_patch_once "$picowota_root" "$root/handset-input/patches/picowota-pico-sdk-2.2.patch"
  # 768-byte blocks: about 15x faster through tools/pico-ota-relay.sh.
  apply_patch_once "$serial_flash_root" "$root/handset-input/patches/serial-flash-768-byte-blocks.patch"

  if [ -z "$pico_sdk" ] || [ ! -f "$pico_sdk/pico_sdk_init.cmake" ]; then
    echo "Pico SDK not found; set PICO_SDK_PATH." >&2
    exit 1
  fi
  if [ -z "$picotool" ] || [ ! -x "$picotool" ]; then
    echo "picotool not found; set RCLINK_PICOTOOL." >&2
    exit 1
  fi
  if ! command -v arm-none-eabi-gcc >/dev/null 2>&1 &&
      [ -x /Applications/ARM/bin/arm-none-eabi-gcc ]; then
    PATH="/Applications/ARM/bin:$PATH"
    export PATH
  fi
  if ! command -v arm-none-eabi-gcc >/dev/null 2>&1; then
    echo "arm-none-eabi-gcc was not found; install the Pico ARM toolchain." >&2
    exit 1
  fi
  if ! command -v go >/dev/null 2>&1; then
    echo "Go was not found; it is needed to build the update uploader." >&2
    exit 1
  fi

  echo "Building handset-input..."
  cmake -S "$root/handset-input" -B "$out/work" -G Ninja \
    -DPICO_BOARD=pico_w \
    -DPICO_SDK_PATH="$pico_sdk" \
    -DBLUEPAD32_ROOT="$bluepad_root" \
    -DPICOWOTA_ROOT="$picowota_root" \
    -DPICOWOTA_WIFI_SSID="$RCLINK_WIFI_SSID" \
    -DPICOWOTA_WIFI_PASS="$RCLINK_WIFI_PASSWORD" \
    -DRCLINK_PICOTOOL="$picotool" \
    -DCMAKE_BUILD_TYPE=Release
  cmake --build "$out/work"
  mkdir -p "$out/output"
  # First install: the .uf2 through BOOTSEL. After that: the .elf over Wi-Fi.
  cp "$out/work/rclink_handset_input.elf" "$out/output/handset-input-ota.elf"
  cp "$out/work/picowota_rclink_handset_input.uf2" "$out/output/handset-input-initial.uf2"

  echo "Building the update uploader..."
  if [ "$(uname -s)" = Darwin ]; then
    GOCACHE="$out/go-cache" GOMODCACHE="$deps/go-mod-cache" CGO_ENABLED=1 \
      go -C "$serial_flash_root" build -ldflags=-linkmode=external \
      -o "$out/output/serial-flash" .
    # Older Go toolchains do not emit a signature accepted by newer macOS.
    codesign --force --sign - "$out/output/serial-flash"
  else
    GOCACHE="$out/go-cache" GOMODCACHE="$deps/go-mod-cache" CGO_ENABLED=0 \
      go -C "$serial_flash_root" build -o "$out/output/serial-flash" .
  fi
  built="$built
  $out/output"
}

# -----------------------------------------------------------------------------

built=""
for target in "$@"; do
  case "$target" in
    handset-input)
      build_handset_input
      ;;
    handset-radio)
      find_arduino_cli
      write_local_header
      build_esp32 handset-radio "$root/handset-radio" ideaspark
      ;;
    vehicle)
      find_arduino_cli
      write_local_header
      build_esp32 vehicle "$root/vehicle" cyd tft
      ;;
    esc-pwm-test)
      find_arduino_cli
      build_esp32 esc-pwm-test "$root/bench/esc-pwm-test" cyd tft
      ;;
  esac
done

echo "Built:$built"
