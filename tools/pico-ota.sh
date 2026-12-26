#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Uploads handset-input over Wi-Fi to a Pico W that is in its updater.
# Enter the updater first: send "pico ota" on handset-radio's serial console.
#
# Usage: tools/pico-ota.sh [pico-address]
#   With no address, scans the local /24 for the updater (port 4242).
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
output="${RCLINK_BUILD_DIR:-"$root/.build"}/handset-input/output"
uploader="$output/serial-flash"
image="$output/handset-input-ota.elf"

if [ ! -x "$uploader" ] || [ ! -f "$image" ]; then
  echo "Nothing to upload; run ./build.sh handset-input first." >&2
  exit 1
fi

host=${1:-${RCLINK_PICO_OTA_HOST:-}}
if [ -z "$host" ]; then
  host=$(python3 "$root/tools/find_picowota.py")
fi

echo "Uploading $(basename "$image") to $host:4242..."
exec "$uploader" "tcp:$host:4242" "$image"
