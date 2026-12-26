// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Radio link, vehicle end: receives COMMAND/INPUT/HANDSET_STATS over ESP-NOW
// and replies with TELEMETRY.
//
// This module is the "radio endpoint". Everything the drive side needs from
// it goes through the functions below, so the endpoint can later move to its
// own MCU with a UART in between.
#pragma once

#include <Arduino.h>

#include "rclink_radio.h"

struct LinkCommand {
  rclink_command_packet_t packet;
  uint32_t receivedAt;
};

// What the drive side reports back for telemetry and the display.
struct LinkDriveStatus {
  bool linkAlive;  // as judged by the drive side's timeout
  bool appliedValid;
  bool inputConnected;
  bool armed;
  uint8_t driveState;
  uint16_t pulseUs;
  uint32_t appliedSequence;
  uint32_t appliedSenderMs;
  uint32_t failsafeEntries;
};

struct LinkView {
  uint32_t nowMs;  // sampled with the fields below
  bool haveCommand;
  uint32_t lastCommandAt;
  rclink_command_packet_t command;
  bool haveInput;
  rclink_input_packet_t input;
  bool haveHandsetStats;
  rclink_handset_stats_packet_t handsetStats;
  LinkDriveStatus drive;
  uint32_t receivedCommands;
  uint32_t receivedGaps;
  uint32_t maxGapBurst;
  uint32_t controlSkips;
  int8_t rssi;  // handset as heard here, RCLINK_RSSI_UNKNOWN if not measured
  // Channels.
  uint8_t channel;        // in use now
  uint8_t storedChannel;  // the one this board starts on
  bool sweepActive;
  bool sweepResultsFresh;  // a sweep ended in the last few seconds
  uint8_t sweepBeganOn;
  uint8_t surveyCount;
  rclink_survey_entry_t survey[RCLINK_SURVEY_MAX_CHANNELS];
};

bool linkBegin();

// The freshest COMMAND not yet taken. Older ones are superseded, not queued.
bool linkTakeCommand(LinkCommand* out);

// True if a COMMAND arrived within the timeout. *nowMs is the clock reading
// the answer is based on.
bool linkAlive(uint32_t timeoutMs, uint32_t* nowMs);

// Carries out channel requests from the handset. Call often from loop().
void linkService();
// True while a sweep or channel change is in progress: commands received
// meanwhile must not be acted on.
bool linkBusy();

// True once after a valid "enter update mode" request arrives.
bool linkTakeUpdateRequest();
// Shuts the radio link down (before joining Wi-Fi for an update).
void linkEnd();

void linkPublishDriveStatus(const LinkDriveStatus& status);
void linkView(LinkView* view);
const uint8_t* linkPeerAddress();
uint8_t linkChannel();
