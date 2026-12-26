// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Which channel the link is on: stored choice, finding the vehicle at
// power-up, changing channel, and the channel sweep.
//
// The vehicle only moves when told to, and starts on the channel it last
// agreed. So does this handset. If it gets no answer there at power-up it
// tries each channel in the list until the vehicle acknowledges a packet. It
// does not go looking when the link drops in normal running: a vehicle that
// has driven out of range comes back on the same channel.
#pragma once

#include <Arduino.h>

#include "rclink_sweep.h"

enum class ChannelPhase : uint8_t {
  STARTING,   // waiting for the vehicle on the stored channel
  SEARCHING,  // trying each channel in turn
  NORMAL,
  SWEEPING,
  CHANGING,   // moving to a chosen channel
};

struct ChannelView {
  ChannelPhase phase;
  uint8_t channel;        // in use now
  uint8_t sweepStep;      // 1-based, while sweeping
  uint8_t sweepSteps;
  uint8_t secondsLeft;    // on the channel being measured
  bool resultsFresh;      // a sweep finished in the last 20 s
  uint8_t resultCount;
  int8_t best;            // index into results, -1 if none
  rclink_sweep_result_t results[4];
};

// Returns the channel to start the radio on.
uint8_t channelBegin();
// Called by the radio task every tick. `atRest`: no forward or brake demand.
// `systemButton`: the pad's Xbox/PS button is down.
void channelTick(uint32_t now, bool atRest, bool systemButton);
// False while searching, sweeping or changing: commands sent meanwhile must
// be neutral.
bool channelDriving();
void channelRequestSweep();
// False if the channel is not in this build's list.
bool channelRequestChange(uint8_t channel);
void channelView(ChannelView* view);
