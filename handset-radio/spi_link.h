// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// SPI link to handset-input. This board is the slave: each 64-byte exchange
// brings the pad's controls in and sends radio status back.
#pragma once

#include <Arduino.h>

#include "rclink_spi.h"

// No valid frame for this long means the input side is gone: send neutral.
constexpr uint32_t SPI_INPUT_TIMEOUT_MS = 100;

struct SpiInput {
  bool fresh;      // a valid frame arrived within the timeout
  bool connected;  // fresh, and a pad is connected
  rclink_spi_control_t control;
};

struct SpiLinkStats {
  uint32_t ageMs;  // UINT32_MAX before the first frame
  uint32_t validFrames;
  uint32_t badFrames;
  uint32_t lengthErrors;
  uint32_t headerErrors;
  // The last rejected frame, for diagnosing a mismatched build.
  uint16_t lastBadBytes;
  uint32_t lastBadMagic;
  uint8_t lastBadVersion;
  uint8_t lastBadKind;
  uint32_t lastBadCrc;
  uint32_t lastBadExpectedCrc;
};

bool spiLinkBegin();
void spiLinkInput(SpiInput* input);
void spiLinkStats(SpiLinkStats* stats);

// Asks handset-input to reboot into its Wi-Fi updater.
void spiLinkRequestOta(bool request);
void spiLinkOtaState(bool* requested, bool* active);
