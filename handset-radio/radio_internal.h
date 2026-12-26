// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// What the channel logic (sweep.cpp) needs from the radio (radio.cpp).
#pragma once

#include <Arduino.h>

#include "rclink_radio.h"

// Running totals since boot, plus accumulators for the current measuring
// window (cleared by radioStartWindow()).
struct RadioCounters {
  uint32_t delivered;
  uint32_t failed;
  uint32_t telemetryReceived;
  uint8_t maintenanceAck;  // token the vehicle last acknowledged
  // Window.
  uint64_t ackSumUs;   // send to acknowledgement, delivered packets only
  uint32_t ackCount;
  uint32_t ackMaxUs;
  int32_t rssiSum;
  uint32_t rssiCount;
};

void radioCounters(RadioCounters* counters);
void radioStartWindow();
void radioSetChannel(uint8_t channel);
uint8_t radioChannel();
void radioSendMaintenance(uint8_t action, uint8_t channel, uint8_t arg,
                          uint8_t token);
// The vehicle's latest SURVEY reply, if one has arrived since the last call.
bool radioTakeSurvey(rclink_survey_packet_t* survey);
