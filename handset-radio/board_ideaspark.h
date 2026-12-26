// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Board: IdeaSpark "ESP32 OLED-0.96 V3.0" (ESP32-WROOM-32, SSD1306 128x64).
#pragma once

#include <driver/spi_slave.h>

#define BOARD_NAME "IdeaSpark"

constexpr int BOARD_OLED_SDA = 21;
constexpr int BOARD_OLED_SCL = 22;

// SPI slave to handset-input (the master).
constexpr spi_host_device_t BOARD_INPUT_SPI_HOST = VSPI_HOST;
constexpr int BOARD_INPUT_SPI_SCLK = 18;
constexpr int BOARD_INPUT_SPI_MOSI = 23;
constexpr int BOARD_INPUT_SPI_MISO = 19;
constexpr int BOARD_INPUT_SPI_CS = 27;
