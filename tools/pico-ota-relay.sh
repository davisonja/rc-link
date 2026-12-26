#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# handset-input (Pico W) OTA via a loopback relay, for shells that macOS Local Network privacy
# blocks from the LAN (e.g. a Claude Code session, 22 Nov 2026: python3 and the
# Go serial-flash got "no route to host" while Apple's /usr/bin/nc, which is
# exempt, reached the Pico fine). serial-flash talks to 127.0.0.1:4242 (loopback
# is not covered by Local Network privacy) and nc forwards it to the Pico.
#
# Needs the serial-flash that build.sh patches to 768-byte blocks (23 Dec 2026:
# whole upload 20 s, writing at 62 KB/s). With the original 1024-byte blocks it
# ran at 4 KB/s: nc split block + header into 1024 bytes and a small remainder,
# which waited for lwIP's 250 ms delayed ACK on every block.
#
# Usage: tools/pico-ota-relay.sh [pico-address]
#   With no address, looks for a Raspberry Pi (Pico W) MAC in the ARP table.
# Enter the updater first: send "pico ota" on handset-radio's serial console.
set -eu

tools_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

host=${1:-${RCLINK_PICO_OTA_HOST:-}}
if [ -z "$host" ]; then
  # Pico W OUIs: 28:cd:c1, d8:3a:dd, 2c:cf:67.
  host=$(arp -a | grep -i -E ' at (28:cd:c1|d8:3a:dd|2c:cf:67):' |
         sed -n 's/.*(\([0-9.]*\)).*/\1/p' | head -1)
fi
if [ -z "$host" ]; then
  echo "No Pico W found in the ARP table; pass its address." >&2
  exit 1
fi

echo "Waiting for the Pico updater on $host:4242..."
tries=0
until /usr/bin/nc -z -G 2 "$host" 4242 2>/dev/null; do
  tries=$((tries + 1))
  if [ "$tries" -ge 30 ]; then
    echo "No updater on $host:4242 after ~60 s (did 'pico ota' succeed?)." >&2
    exit 1
  fi
  sleep 2
done

fifo=$(mktemp -u "${TMPDIR:-/tmp}/pico-relay.XXXXXX")
mkfifo "$fifo"
cleanup() {
  [ -n "${relay_pid:-}" ] && kill "$relay_pid" 2>/dev/null || true
  pkill -f "nc -l 127.0.0.1 4242" 2>/dev/null || true
  pkill -f "nc $host 4242" 2>/dev/null || true
  rm -f "$fifo"
}
trap cleanup EXIT HUP INT TERM

(/usr/bin/nc -l 127.0.0.1 4242 < "$fifo" | /usr/bin/nc "$host" 4242 > "$fifo") &
relay_pid=$!
sleep 1

echo "Relaying 127.0.0.1:4242 -> $host:4242"
# Drop the in-progress percentages; keep the phase names, 100% lines and errors.
"$tools_dir/pico-ota.sh" 127.0.0.1 2>&1 | tr '\r' '\n' |
  grep -v -E '^ *[0-9]+ / [0-9]+ +([0-9]|[1-9][0-9])\.[0-9]+%' || true
