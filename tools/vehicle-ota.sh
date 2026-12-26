#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Uploads the vehicle firmware over Wi-Fi to a vehicle in update mode.
# Enter update mode first: send "vehicle ota" on handset-radio's serial
# console. The vehicle's display then shows its address.
#
# Usage: tools/vehicle-ota.sh [vehicle-address]
#   With no address, looks for the vehicle's MAC in the ARP table.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
image="${RCLINK_BUILD_DIR:-"$root/.build"}/vehicle/output/vehicle.ino.bin"
if [ ! -f "$image" ]; then
  echo "Nothing to upload; run ./build.sh vehicle first." >&2
  exit 1
fi
# shellcheck disable=SC1090
. "${RCLINK_LOCAL_ENV:-"$root/local.env"}"
if [ -z "${RCLINK_OTA_PASSWORD:-}" ]; then
  echo "RCLINK_OTA_PASSWORD is not set in local.env." >&2
  exit 1
fi

host=${1:-}
if [ -z "$host" ]; then
  # arp prints each byte without its leading zero.
  mac=$(printf '%s' "$RCLINK_VEHICLE_MAC" | tr 'A-F' 'a-f' |
        sed -e 's/^0//' -e 's/:0/:/g')
  tries=0
  while [ -z "$host" ] && [ "$tries" -lt 15 ]; do
    host=$(arp -an | grep -i " at $mac " |
           sed -n 's/.*(\([0-9.]*\)).*/\1/p' | head -1)
    [ -n "$host" ] && break
    # Nudge the ARP table: the vehicle answers to a broadcast ping.
    broadcast=$(ifconfig | sed -n 's/.*broadcast \([0-9.]*\).*/\1/p' | head -1)
    [ -n "$broadcast" ] && ping -c 1 -t 1 "$broadcast" >/dev/null 2>&1 || true
    tries=$((tries + 1))
    sleep 2
  done
fi
if [ -z "$host" ]; then
  echo "Vehicle not found; pass the address shown on its display." >&2
  exit 1
fi

echo "Uploading $(basename "$image") to $host..."
# The password goes to curl through a config on stdin, not the command line.
printf 'user = "rclink:%s"\n' "$RCLINK_OTA_PASSWORD" |
  /usr/bin/curl --config - --fail --silent --show-error --max-time 180 \
    --form "firmware=@$image;type=application/octet-stream" \
    "http://$host/update"
echo
echo "Upload accepted; the vehicle restarts into the new image."
