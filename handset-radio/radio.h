// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Radio link, handset end: sends COMMAND at 50 Hz plus INPUT and
// HANDSET_STATS a few times a second, and receives TELEMETRY.
#pragma once

#include <Arduino.h>

#include "rclink_radio.h"
#include "rclink_spi.h"

constexpr uint16_t RADIO_UNKNOWN_U16 = 0xffff;
constexpr uint32_t RADIO_TELEMETRY_TIMEOUT_MS = 500;

struct RadioView {
  bool ready;
  uint32_t txDelivered;
  uint32_t txFailures;
  uint32_t txEnqueueErrors;
  uint32_t commandsPerSecond;
  bool haveTelemetry;
  bool telemetryFresh;
  uint32_t telemetryAgeMs;  // UINT32_MAX before the first one
  rclink_telemetry_packet_t telemetry;
  uint16_t radioRttMs;      // RADIO_UNKNOWN_U16 if unknown
  uint16_t appliedAgeMs;
  // dBm, RCLINK_RSSI_UNKNOWN when not measured or telemetry is stale.
  int8_t vehicleRssi;  // this handset as heard by the vehicle
  int8_t handsetRssi;  // the vehicle as heard here
};

struct RttSummary {
  uint32_t sampleCount;
  uint16_t minimumMs;
  uint16_t meanMs;
  uint16_t maximumMs;
  uint16_t p95Ms;
  uint16_t p99Ms;
};

bool radioBegin();
void radioView(RadioView* view);
// Radio round trip, and age of the command the vehicle last applied.
void radioRttSummaries(RttSummary* radio, RttSummary* applied);
// Asks the vehicle to leave the link and wait for a firmware upload.
void radioRequestVehicleUpdate();
// Fills the radio's part of the SPI status frame.
void radioFillStatus(rclink_spi_status_t* status);
