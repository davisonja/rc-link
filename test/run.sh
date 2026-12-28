#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Builds and runs the host tests (no boards needed).
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(dirname "$here")
out=$(mktemp -d "${TMPDIR:-/tmp}/rclink-test.XXXXXX")
trap 'rm -rf "$out"' EXIT
flags="-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined"
pic="$root/bench/pic-wifi-programmer"
steer="$root/bench/pic-steering-test"
include="-I$root/common -I$root/core -I$root/handset-input/src -I$pic -I$steer"

run() {
  name=$1
  shift
  # shellcheck disable=SC2086
  cc $flags $include "$here/$name.c" "$@" -o "$out/$name" -lm
  printf '%s: ' "$name"
  "$out/$name"
}

run test_pic_icsp "$pic/pic_icsp.c" "$pic/pic_image.c"
run test_pad_logic "$root/handset-input/src/pad_logic.c"
run test_map "$root/common/rclink_map.c"
run test_drive "$root/core/rclink_drive.c"
run test_steer "$steer/steer.c"
