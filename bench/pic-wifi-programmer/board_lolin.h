// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// LoLin NodeMCU V3 (ESP-12E module, CH340G). Pins are ESP8266 GPIO numbers;
// the D numbers are the ones printed on the board.
#pragma once

#include <Arduino.h>

constexpr char BOARD_NAME[] = "LoLin NodeMCU V3";

// To the PIC16(L)F1826/27 (18-pin DIP numbers in brackets).
constexpr uint8_t PIN_ICSPCLK = 5;   // D1 to RB6 (12)
constexpr uint8_t PIN_ICSPDAT = 14;  // D5 to RB7 (13)
// D0 to RA5/MCLR (4), which also needs a 10 k pull-up to the PIC's supply.
// Driven low to reset or program; otherwise left as an input so the pull-up
// holds it high.
constexpr uint8_t PIN_MCLR = 16;

// The ESP8266's one full serial port, moved off the USB adapter's pins
// (Serial.swap()) once Wi-Fi is up. These are fixed by the chip.
constexpr uint8_t PIN_UART_TX = 15;  // D8, to the PIC's RX
constexpr uint8_t PIN_UART_RX = 13;  // D7, from the PIC's TX

// Lit while the PIC is being read or written: the LED on the ESP-12E module
// (D4), which lights when the pin is low.
constexpr uint8_t PIN_BUSY_LED = 2;
constexpr uint8_t BUSY_LED_ON = LOW;
