// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "sweep.h"

#include <Preferences.h>

#include "radio_internal.h"
#include "rclink_local.h"

namespace {

const uint8_t CHANNELS[] = RCLINK_ESPNOW_CHANNEL_LIST;
constexpr uint8_t CHANNEL_COUNT = sizeof(CHANNELS);

constexpr uint32_t STARTUP_WAIT_MS = 2000;   // Before looking elsewhere.
constexpr uint32_t SEARCH_DWELL_MS = 160;    // Per channel while looking.
constexpr uint32_t REQUEST_TIMEOUT_MS = 1500;
constexpr uint32_t ARRIVE_TIMEOUT_MS = 2500; // Vehicle gives up at 2 s.
constexpr uint32_t COMMIT_TIMEOUT_MS = 3500; // Vehicle gives up at 3 s.
constexpr uint32_t RECOVER_TIMEOUT_MS = 7000;
constexpr uint32_t RESULTS_TIMEOUT_MS = 3000;
constexpr uint32_t RESULTS_RETRY_MS = 300;
constexpr uint32_t RESULTS_SHOWN_MS = 20000;
constexpr uint32_t BUTTON_HOLD_MS = 1500;
constexpr uint32_t DWELL_MS = static_cast<uint32_t>(RCLINK_SWEEP_DWELL_S) * 1000;
// Packets acknowledged before a channel counts as "in contact". More than
// one, so a packet queued before a channel change cannot count.
constexpr uint32_t CONTACT_PACKETS = 2;

// What the state machine is doing. Each waits for one thing.
enum class Step : uint8_t {
  STARTING,
  SEARCHING,
  NORMAL,
  REQUEST,   // sending a request until the vehicle acknowledges it
  ARRIVE,    // on a new channel, waiting for contact
  DWELL,     // measuring
  RESULTS,   // asking the vehicle for its figures
  RECOVER,   // back where the procedure began, waiting for the vehicle
};

// What to do when the current step succeeds or is recovered from.
enum class Then : uint8_t {
  NONE,
  MEASURE_HERE,   // SWEEP_BEGIN acknowledged
  ARRIVE_HOP,     // SWEEP_HOP acknowledged: move, then measure
  ARRIVE_RETURN,  // SWEEP_HOP back acknowledged: move, then get results
  ARRIVE_COMMIT,  // SET_CHANNEL acknowledged: move, then store
  FINISHED,       // SWEEP_END acknowledged
  NEXT_CHANNEL,
  GET_RESULTS,
};

Preferences settings;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
ChannelView shared = {};
volatile bool sweepRequested = false;
volatile uint8_t changeRequested = 0;

Step step = Step::STARTING;
Then then = Then::NONE;
uint8_t storedChannel = RCLINK_ESPNOW_CHANNEL;
uint32_t stepStartedAt = 0;
uint32_t deliveredAtStart = 0;
bool announcedStart = false;

// Request in flight.
uint8_t token = 0;
uint8_t requestAction = 0;
uint8_t requestChannel = 0;

// Procedure.
bool sweeping = false;
uint8_t beganOn = 0;       // channel the procedure started on
uint8_t targetChannel = 0;
uint8_t order[4];          // channels in the order they are measured
uint8_t orderCount = 0;
uint8_t orderIndex = 0;
uint8_t attempts = 0;      // failed tries at reaching order[orderIndex]
rclink_sweep_result_t results[4];
uint8_t resultCount = 0;
int8_t best = -1;
uint32_t resultsAt = 0;
bool haveResults = false;
RadioCounters windowStart;
uint32_t lastResultsRequestAt = 0;
uint8_t searchIndex = 0;
uint32_t buttonDownAt = 0;
bool buttonWasDown = false;
bool buttonFired = false;

bool listed(uint8_t channel) {
  for (const uint8_t candidate : CHANNELS) {
    if (candidate == channel) return true;
  }
  return false;
}

// A token the vehicle has not just acknowledged: it ignores a repeat of the
// last one it accepted, which after a handset restart could be any value.
uint8_t nextToken() {
  RadioCounters counters;
  radioCounters(&counters);
  do {
    if (++token == 0) token = 1;
  } while (token == counters.maintenanceAck);
  return token;
}

uint32_t delivered() {
  RadioCounters counters;
  radioCounters(&counters);
  return counters.delivered;
}

void enter(Step next, uint32_t now) {
  step = next;
  stepStartedAt = now;
  deliveredAtStart = delivered();
}

bool inContact() { return delivered() - deliveredAtStart >= CONTACT_PACKETS; }

void store(uint8_t channel) {
  if (storedChannel == channel) return;
  storedChannel = channel;
  settings.putUChar("channel", channel);
}

void request(uint8_t action, uint8_t channel, Then next, uint32_t now) {
  requestAction = action;
  requestChannel = channel;
  nextToken();
  then = next;
  enter(Step::REQUEST, now);
}

void moveTo(uint8_t channel, Step next, uint32_t now) {
  radioSetChannel(channel);
  enter(next, now);
}

void beginWindow(uint8_t channel, uint32_t now) {
  rclink_sweep_result_t& result = results[resultCount];
  result = {};
  result.channel = channel;
  result.contact = true;
  result.handset_rssi = RCLINK_RSSI_UNKNOWN;
  result.vehicle_rssi = RCLINK_RSSI_UNKNOWN;
  radioStartWindow();
  radioCounters(&windowStart);
  enter(Step::DWELL, now);
}

void endWindow() {
  RadioCounters end;
  radioCounters(&end);
  rclink_sweep_result_t& result = results[resultCount++];
  result.failed = end.failed - windowStart.failed;
  result.sent = (end.delivered - windowStart.delivered) + result.failed;
  result.ack_mean_us = end.ackCount == 0
      ? 0 : static_cast<uint32_t>(end.ackSumUs / end.ackCount);
  result.ack_max_ms = static_cast<uint16_t>(
      min<uint32_t>((end.ackMaxUs + 500) / 1000, 0xffff));
  result.telemetry_received = static_cast<uint16_t>(min<uint32_t>(
      end.telemetryReceived - windowStart.telemetryReceived, 0xffff));
  if (end.rssiCount != 0) {
    result.handset_rssi = static_cast<int8_t>(
        end.rssiSum / static_cast<int32_t>(end.rssiCount));
  }
}

void recordNoContact(uint8_t channel) {
  rclink_sweep_result_t& result = results[resultCount++];
  result = {};
  result.channel = channel;
  result.handset_rssi = RCLINK_RSSI_UNKNOWN;
  result.vehicle_rssi = RCLINK_RSSI_UNKNOWN;
}

void printResults() {
  for (uint8_t i = 0; i < resultCount; ++i) {
    const rclink_sweep_result_t& r = results[i];
    Serial.printf(
        "SWEEP_RESULT channel=%u contact=%u loss_permille=%u sent=%lu "
        "failed=%lu ack_mean_us=%lu ack_max_ms=%u telemetry=%u "
        "handset_rssi=%d vehicle=%u v_received=%u v_missing=%u "
        "v_max_interval_ms=%u v_telemetry_failed=%u vehicle_rssi=%d%s\n",
        r.channel, r.contact ? 1 : 0, rclink_sweep_loss_permille(&r),
        static_cast<unsigned long>(r.sent),
        static_cast<unsigned long>(r.failed),
        static_cast<unsigned long>(r.ack_mean_us), r.ack_max_ms,
        r.telemetry_received, r.handset_rssi, r.have_vehicle ? 1 : 0,
        r.v_received, r.v_missing, r.v_max_interval_ms, r.v_telemetry_failed,
        r.vehicle_rssi, i == best ? " BEST" : "");
  }
}

void finishProcedure(uint32_t now) {
  sweeping = false;
  enter(Step::NORMAL, now);
}

// The sweep is over and both ends are back where it began: rank, then move
// to the winner or stay.
void decide(uint32_t now) {
  best = static_cast<int8_t>(
      rclink_sweep_best(results, resultCount, beganOn));
  haveResults = true;
  resultsAt = now;
  printResults();
  const uint8_t winner = best < 0 ? beganOn : results[best].channel;
  Serial.printf("SWEEP done: channel %u (was %u)\n", winner, beganOn);
  if (winner != beganOn) {
    targetChannel = winner;
    request(RCLINK_MAINTENANCE_SET_CHANNEL, winner, Then::ARRIVE_COMMIT, now);
  } else {
    request(RCLINK_MAINTENANCE_SWEEP_END, 0, Then::FINISHED, now);
  }
}

void mergeSurvey(const rclink_survey_packet_t& survey) {
  for (uint8_t i = 0; i < survey.count && i < RCLINK_SURVEY_MAX_CHANNELS; ++i) {
    const rclink_survey_entry_t& entry = survey.entry[i];
    for (uint8_t j = 0; j < resultCount; ++j) {
      rclink_sweep_result_t& result = results[j];
      if (result.channel != entry.channel) continue;
      result.have_vehicle = true;
      result.v_received = entry.received;
      result.v_missing = entry.missing;
      result.v_max_interval_ms = entry.max_interval_ms;
      result.v_telemetry_failed = entry.telemetry_failed;
      result.vehicle_rssi = entry.rssi;
      // Both ends must have seen the other for the channel to count.
      if (!entry.contact) result.contact = false;
    }
  }
}

// Measure the next channel in the order, or head back for the results.
void nextChannel(uint32_t now) {
  if (orderIndex < orderCount) {
    targetChannel = order[orderIndex];
    request(RCLINK_MAINTENANCE_SWEEP_HOP, targetChannel, Then::ARRIVE_HOP, now);
  } else if (radioChannel() != beganOn) {
    targetChannel = beganOn;
    request(RCLINK_MAINTENANCE_SWEEP_HOP, beganOn, Then::ARRIVE_RETURN, now);
  } else {
    enter(Step::RESULTS, now);
    lastResultsRequestAt = 0;
  }
}

void startSweep(uint32_t now) {
  sweeping = true;
  beganOn = radioChannel();
  resultCount = 0;
  best = -1;
  haveResults = false;
  // The channel in use is measured first, without moving.
  orderCount = 0;
  for (const uint8_t channel : CHANNELS) {
    if (channel != beganOn) order[orderCount++] = channel;
  }
  orderIndex = 0;
  attempts = 0;
  rclink_survey_packet_t stale;
  radioTakeSurvey(&stale);
  Serial.printf("SWEEP starting on channel %u, %u s per channel\n", beganOn,
                static_cast<unsigned>(RCLINK_SWEEP_DWELL_S));
  request(RCLINK_MAINTENANCE_SWEEP_BEGIN, 0, Then::MEASURE_HERE, now);
}

// Something did not happen in time. Go back to where the procedure began,
// which is where the vehicle goes too, and carry on from there.
void recover(Then next, uint32_t now) {
  then = next;
  if (radioChannel() != beganOn) radioSetChannel(beganOn);
  enter(Step::RECOVER, now);
}

void acknowledged(uint32_t now) {
  switch (then) {
    case Then::MEASURE_HERE:
      beginWindow(beganOn, now);
      break;
    case Then::ARRIVE_HOP:
    case Then::ARRIVE_RETURN:
    case Then::ARRIVE_COMMIT:
      moveTo(targetChannel, Step::ARRIVE, now);
      break;
    case Then::FINISHED:
    default:
      finishProcedure(now);
      break;
  }
}

void requestTimedOut(uint32_t now) {
  switch (then) {
    case Then::MEASURE_HERE:
    case Then::FINISHED:
      // Still on the starting channel; nothing has moved.
      Serial.println("SWEEP: no answer from the vehicle");
      finishProcedure(now);
      break;
    case Then::ARRIVE_HOP:
      // The hop request was sent from a channel that may be too poor to
      // carry it. The vehicle goes back by itself; meet it there and try
      // the same channel once more from solid ground.
      if (++attempts >= 2) {
        Serial.printf("SWEEP channel %u: could not arrange the move\n",
                      targetChannel);
        recordNoContact(targetChannel);
        ++orderIndex;
        attempts = 0;
      }
      recover(Then::NEXT_CHANNEL, now);
      break;
    case Then::ARRIVE_RETURN:
      recover(Then::GET_RESULTS, now);
      break;
    case Then::ARRIVE_COMMIT:
    default:
      Serial.println("CHANNEL: no answer from the vehicle; staying put");
      recover(Then::NONE, now);
      break;
  }
}

void arrived(uint32_t now) {
  switch (then) {
    case Then::ARRIVE_HOP:
      ++orderIndex;
      attempts = 0;
      beginWindow(targetChannel, now);
      break;
    case Then::ARRIVE_RETURN:
      enter(Step::RESULTS, now);
      lastResultsRequestAt = 0;
      break;
    case Then::ARRIVE_COMMIT:
    default:
      store(targetChannel);
      Serial.printf("CHANNEL now %u\n", targetChannel);
      finishProcedure(now);
      break;
  }
}

void arriveTimedOut(uint32_t now) {
  switch (then) {
    case Then::ARRIVE_HOP:
      Serial.printf("SWEEP channel %u: no contact\n", targetChannel);
      recordNoContact(targetChannel);
      ++orderIndex;
      attempts = 0;
      recover(Then::NEXT_CHANNEL, now);
      break;
    case Then::ARRIVE_RETURN:
      recover(Then::GET_RESULTS, now);
      break;
    case Then::ARRIVE_COMMIT:
    default:
      Serial.printf("CHANNEL %u: no contact; going back to %u\n",
                    targetChannel, beganOn);
      recover(Then::NONE, now);
      break;
  }
}

void recovered(uint32_t now) {
  switch (then) {
    case Then::NEXT_CHANNEL:
      nextChannel(now);
      break;
    case Then::GET_RESULTS:
      enter(Step::RESULTS, now);
      lastResultsRequestAt = 0;
      break;
    default:
      finishProcedure(now);
      break;
  }
}

void publish(uint32_t now) {
  ChannelView view = {};
  view.phase = step == Step::STARTING ? ChannelPhase::STARTING
      : step == Step::SEARCHING ? ChannelPhase::SEARCHING
      : step == Step::NORMAL ? ChannelPhase::NORMAL
      : sweeping ? ChannelPhase::SWEEPING : ChannelPhase::CHANGING;
  view.channel = radioChannel();
  view.sweepSteps = CHANNEL_COUNT;
  view.sweepStep = static_cast<uint8_t>(min<int>(resultCount + 1, CHANNEL_COUNT));
  if (step == Step::DWELL) {
    const uint32_t elapsed = now - stepStartedAt;
    view.secondsLeft = elapsed >= DWELL_MS
        ? 0 : static_cast<uint8_t>((DWELL_MS - elapsed + 999) / 1000);
  }
  view.resultsFresh = haveResults && now - resultsAt <= RESULTS_SHOWN_MS;
  view.resultCount = resultCount;
  view.best = best;
  memcpy(view.results, results, sizeof(view.results));
  portENTER_CRITICAL(&mux);
  shared = view;
  portEXIT_CRITICAL(&mux);
}

}  // namespace

uint8_t channelBegin() {
  settings.begin("rclink", false);
  const uint8_t saved = settings.getUChar("channel", RCLINK_ESPNOW_CHANNEL);
  storedChannel = listed(saved) ? saved : RCLINK_ESPNOW_CHANNEL;
  token = static_cast<uint8_t>(esp_random());
  return storedChannel;
}

void channelTick(uint32_t now, bool atRest, bool systemButton) {
  if (!announcedStart) {
    announcedStart = true;
    enter(Step::STARTING, now);
  }

  // A long press of the pad's Xbox/PS button starts a sweep.
  if (systemButton && !buttonWasDown) {
    buttonDownAt = now;
    buttonFired = false;
  }
  if (systemButton && !buttonFired && now - buttonDownAt >= BUTTON_HOLD_MS) {
    buttonFired = true;
    sweepRequested = true;
  }
  buttonWasDown = systemButton;

  switch (step) {
    case Step::STARTING:
      if (inContact()) {
        enter(Step::NORMAL, now);
      } else if (now - stepStartedAt > STARTUP_WAIT_MS) {
        Serial.printf("CHANNEL %u: no vehicle; looking on the others\n",
                      radioChannel());
        searchIndex = 0;
        moveTo(CHANNELS[0], Step::SEARCHING, now);
      }
      break;

    case Step::SEARCHING:
      if (inContact()) {
        store(radioChannel());
        Serial.printf("CHANNEL %u: found the vehicle\n", radioChannel());
        enter(Step::NORMAL, now);
      } else if (now - stepStartedAt > SEARCH_DWELL_MS) {
        searchIndex = static_cast<uint8_t>((searchIndex + 1) % CHANNEL_COUNT);
        moveTo(CHANNELS[searchIndex], Step::SEARCHING, now);
      }
      break;

    case Step::NORMAL: {
      const bool wantSweep = sweepRequested;
      const uint8_t wantChannel = changeRequested;
      sweepRequested = false;
      changeRequested = 0;
      if (wantSweep) {
        if (atRest) {
          startSweep(now);
        } else {
          Serial.println("SWEEP refused: release the throttle and brake first");
        }
      } else if (wantChannel != 0 && wantChannel != radioChannel()) {
        sweeping = false;
        beganOn = radioChannel();
        targetChannel = wantChannel;
        request(RCLINK_MAINTENANCE_SET_CHANNEL, wantChannel,
                Then::ARRIVE_COMMIT, now);
      }
      break;
    }

    case Step::REQUEST: {
      RadioCounters counters;
      radioCounters(&counters);
      if (counters.maintenanceAck == token) {
        acknowledged(now);
      } else if (now - stepStartedAt > REQUEST_TIMEOUT_MS) {
        requestTimedOut(now);
      } else {
        radioSendMaintenance(requestAction, requestChannel,
                             static_cast<uint8_t>(RCLINK_SWEEP_DWELL_S), token);
      }
      break;
    }

    case Step::ARRIVE:
      if (inContact()) {
        arrived(now);
      } else if (now - stepStartedAt >
                 (then == Then::ARRIVE_COMMIT ? COMMIT_TIMEOUT_MS
                                               : ARRIVE_TIMEOUT_MS)) {
        arriveTimedOut(now);
      }
      break;

    case Step::DWELL:
      if (now - stepStartedAt >= DWELL_MS) {
        endWindow();
        nextChannel(now);
      }
      break;

    case Step::RESULTS: {
      rclink_survey_packet_t survey;
      if (radioTakeSurvey(&survey)) {
        mergeSurvey(survey);
        decide(now);
      } else if (now - stepStartedAt > RESULTS_TIMEOUT_MS) {
        Serial.println("SWEEP: vehicle figures did not arrive; using ours");
        decide(now);
      } else if (lastResultsRequestAt == 0 ||
                 now - lastResultsRequestAt >= RESULTS_RETRY_MS) {
        // A fresh token each time: the vehicle answers each request once.
        lastResultsRequestAt = now;
        radioSendMaintenance(RCLINK_MAINTENANCE_SWEEP_RESULTS, 0, 0,
                             nextToken());
      }
      break;
    }

    case Step::RECOVER:
      if (inContact()) {
        recovered(now);
      } else if (now - stepStartedAt > RECOVER_TIMEOUT_MS) {
        Serial.println("CHANNEL: lost the vehicle; looking for it");
        sweeping = false;
        searchIndex = 0;
        moveTo(CHANNELS[0], Step::SEARCHING, now);
      }
      break;
  }
  publish(now);
}

bool channelDriving() { return step == Step::NORMAL || step == Step::STARTING; }

void channelRequestSweep() { sweepRequested = true; }

bool channelRequestChange(uint8_t channel) {
  if (!listed(channel)) return false;
  changeRequested = channel;
  return true;
}

void channelView(ChannelView* view) {
  portENTER_CRITICAL(&mux);
  *view = shared;
  portEXIT_CRITICAL(&mux);
}
