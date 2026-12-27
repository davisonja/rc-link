#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Drives the Wi-Fi PIC programmer (bench/pic-wifi-programmer).
#
#   tools/pic.sh id                read the PIC's device ID and configuration
#   tools/pic.sh flash file.hex    erase, write and verify
#   tools/pic.sh erase
#   tools/pic.sh reset             restart the PIC
#   tools/pic.sh baud 115200       set the serial bridge speed (kept)
#   tools/pic.sh console           the PIC's serial port; Ctrl-C to leave
#                                  (also http://pic-programmer.local/serial)
#   tools/pic.sh status            the programmer's own settings
#   tools/pic.sh update            send the programmer new firmware
#
# The programmer is found as pic-programmer.local; set PIC_PROGRAMMER to its
# address if that does not resolve.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
host=${PIC_PROGRAMMER:-pic-programmer.local}

usage() {
  sed -n '6,19p' "$0" | sed 's/^# \{0,1\}//' >&2
  exit 1
}
[ $# -ge 1 ] || usage

# The board has no IPv6 address, and a Mac looking up a .local name waits
# seconds for one unless told not to: hence --ipv4 and -4.

# The password goes to curl through a config on stdin, not the command line.
request() {  # curl arguments
  # shellcheck disable=SC1090
  . "${RCLINK_LOCAL_ENV:-"$root/local.env"}"
  if [ -z "${RCLINK_OTA_PASSWORD:-}" ]; then
    echo "RCLINK_OTA_PASSWORD is not set in local.env." >&2
    exit 1
  fi
  printf 'user = "rclink:%s"\n' "$RCLINK_OTA_PASSWORD" |
    /usr/bin/curl --ipv4 --config - --fail-with-body --silent --show-error \
      --max-time 120 "$@"
}

case "$1" in
  id)
    request "http://$host/id"
    ;;
  flash)
    [ $# -eq 2 ] || usage
    if [ ! -f "$2" ]; then
      echo "No such file: $2" >&2
      exit 1
    fi
    request --form "hex=@$2;type=text/plain" "http://$host/flash"
    ;;
  erase)
    request --request POST "http://$host/erase"
    ;;
  reset)
    request --request POST "http://$host/reset"
    ;;
  baud)
    [ $# -eq 2 ] || usage
    request --request POST "http://$host/baud?rate=$2"
    ;;
  console)
    exec /usr/bin/nc -4 "$host" 23
    ;;
  status)
    /usr/bin/curl --ipv4 --fail --silent --show-error --max-time 10 "http://$host/"
    ;;
  update)
    image="${RCLINK_BUILD_DIR:-"$root/.build"}/pic-wifi-programmer/output/pic-wifi-programmer.ino.bin"
    if [ ! -f "$image" ]; then
      echo "Nothing to upload; run ./build.sh pic-wifi-programmer first." >&2
      exit 1
    fi
    request --form "firmware=@$image;type=application/octet-stream" \
      "http://$host/update"
    echo
    ;;
  *)
    usage
    ;;
esac
