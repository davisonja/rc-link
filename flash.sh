#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Uploads a built ESP32 target over USB, after checking the board on the port
# is the one the target is meant for.
#
#   ./flash.sh vehicle /dev/cu.usbserial-XXXX
#   ./flash.sh handset-radio /dev/cu.usbserial-XXXX
#   ./flash.sh esc-pwm-test /dev/cu.usbserial-XXXX     (goes on the vehicle board)
#   ./flash.sh pic-wifi-programmer /dev/cu.usbserial-XXXX   (its own board; no check)
#
# handset-input is not flashed from here: first install is the .uf2 through
# BOOTSEL, later ones go over Wi-Fi with tools/pico-ota.sh.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
build_root=${RCLINK_BUILD_DIR:-"$root/.build"}

if [ $# -ne 2 ]; then
  sed -n '6,15p' "$0" | sed 's/^# \{0,1\}//' >&2
  exit 1
fi
target=$1
port=$2

local_env=${RCLINK_LOCAL_ENV:-"$root/local.env"}
if [ ! -f "$local_env" ]; then
  echo "local.env is missing; it holds the board addresses this check needs." >&2
  exit 1
fi
# shellcheck disable=SC1090
. "$local_env"

case "$target" in
  vehicle)       sketch="$root/vehicle";            profile=cyd;       expected=$RCLINK_VEHICLE_MAC ;;
  esc-pwm-test)  sketch="$root/bench/esc-pwm-test"; profile=cyd;       expected=$RCLINK_VEHICLE_MAC ;;
  handset-radio) sketch="$root/handset-radio";      profile=ideaspark; expected=$RCLINK_HANDSET_MAC ;;
  pic-wifi-programmer) sketch="$root/bench/pic-wifi-programmer"; profile=esp12; expected= ;;
  *) echo "Unknown target: $target (vehicle, handset-radio, esc-pwm-test, pic-wifi-programmer)" >&2; exit 1 ;;
esac

output="$build_root/$target/output"
if ! ls "$output"/*.ino.bin >/dev/null 2>&1; then
  echo "Nothing to upload; run ./build.sh $target first." >&2
  exit 1
fi

if command -v arduino-cli >/dev/null 2>&1; then
  arduino_cli=$(command -v arduino-cli)
else
  arduino_cli="/Applications/Arduino IDE.app/Contents/Resources/app/lib/backend/resources/arduino-cli"
fi
esptool=${RCLINK_ESPTOOL:-$(ls -d "$HOME"/Library/Arduino15/packages/esp32/tools/esptool_py/*/esptool 2>/dev/null | tail -1)}
if [ ! -x "$arduino_cli" ] || [ -z "$esptool" ] || [ ! -x "$esptool" ]; then
  echo "arduino-cli or esptool was not found (set RCLINK_ESPTOOL)." >&2
  exit 1
fi

if [ -z "$expected" ]; then
  # Not one of the two link boards, so there is no address to check.
  echo "Uploading $target..."
  exec "$arduino_cli" upload --profile "$profile" --port "$port" \
    --input-dir "$output" "$sketch"
fi

# Both boards look the same to the computer. Flashing the vehicle image onto
# the handset (or the reverse) is easy to do and confusing to diagnose.
found=$("$esptool" --port "$port" --baud 115200 read_mac 2>/dev/null |
        sed -n 's/^MAC: *//p' | head -1 | tr 'A-F' 'a-f')
want=$(printf '%s' "$expected" | tr 'A-F' 'a-f')
if [ -z "$found" ]; then
  echo "Could not read the board's MAC on $port." >&2
  exit 1
fi
if [ "$found" != "$want" ]; then
  echo "Wrong board on $port: found $found, but $target goes on $want." >&2
  exit 1
fi

echo "Board $found confirmed; uploading $target..."
exec "$arduino_cli" upload --profile "$profile" --port "$port" \
  --input-dir "$output" "$sketch"
