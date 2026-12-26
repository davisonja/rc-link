// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Board: ESP32-2432S028R "Cheap Yellow Display".
//
// Free pins on its connectors: IO22 and IO27 on CN1, IO35 (input only) on P3.
// IO21 is the display backlight.
#pragma once

#include <stdint.h>

#define BOARD_NAME "CYD"

constexpr uint8_t BOARD_ESC_SIGNAL_PIN = 22;  // CN1, via 1 kOhm to the ESC
constexpr uint8_t BOARD_ESC_LEDC_CHANNEL = 0;
// Reserved for the steering controller's UART (not used yet).
constexpr uint8_t BOARD_STEERING_TX_PIN = 27;  // CN1
constexpr uint8_t BOARD_STEERING_RX_PIN = 35;  // P3, needs an external pull-up
