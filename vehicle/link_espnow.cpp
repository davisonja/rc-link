// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "link_espnow.h"

#include <Preferences.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

#include "rclink_local.h"

namespace {

constexpr uint32_t TELEMETRY_EVERY_COMMANDS = 5;  // 10 Hz at 50 Hz control.

const uint8_t HANDSET_ADDRESS[6] = RCLINK_HANDSET_MAC;
const uint8_t PMK[ESP_NOW_KEY_LEN] = RCLINK_ESPNOW_PMK;
const uint8_t LMK[ESP_NOW_KEY_LEN] = RCLINK_ESPNOW_LMK;

struct TelemetryTrigger {
  uint32_t sequence;
  uint32_t senderMs;
  uint32_t receivedAt;
};

QueueHandle_t commandQueue = nullptr;
QueueHandle_t telemetryTriggerQueue = nullptr;

// Everything below is shared between the Wi-Fi task, the telemetry task, the
// control task and loop(): hold `mux` to touch it.
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
LinkView shared = {};
uint32_t lastSequence = 0;
bool haveSequence = false;
uint32_t telemetryDelivered = 0;
uint32_t telemetryFailures = 0;
uint32_t telemetryEnqueueErrors = 0;
uint32_t telemetryTriggerSkips = 0;
uint32_t nextTelemetrySequence = 0;
// Signal strength: readings since the last telemetry reply are averaged, as a
// single packet's reading is noisy. `reportedRssi` is the latest average.
int32_t rssiSum = 0;
uint32_t rssiCount = 0;
volatile int8_t reportedRssi = RCLINK_RSSI_UNKNOWN;
volatile bool updateRequested = false;

// --- Channels -----------------------------------------------------------------
//
// The vehicle changes channel only when the handset asks. Requests arrive in
// the Wi-Fi task, are acknowledged at once (the token goes out in TELEMETRY),
// and are carried out by linkService() a moment later so that the
// acknowledgement has time to reach the handset on the old channel.
const uint8_t CHANNELS[] = RCLINK_ESPNOW_CHANNEL_LIST;
constexpr size_t CHANNEL_COUNT = sizeof(CHANNELS);
constexpr uint32_t ACK_LINGER_MS = 300;
constexpr uint32_t HOP_CONTACT_MS = 2000;     // No contact on a sweep channel.
constexpr uint32_t HOP_SILENCE_MS = 5000;     // Contact made, then lost.
constexpr uint32_t COMMIT_CONTACT_MS = 3000;  // No contact after SET_CHANNEL.
constexpr uint32_t RESULTS_SHOWN_MS = 20000;

struct Request {
  bool valid;
  uint8_t action;
  uint8_t channel;
  uint8_t arg;
  uint8_t token;
  uint32_t at;
};

// Measuring window on the channel in use during a sweep.
struct Window {
  bool open;
  bool contact;
  uint8_t entry;
  bool haveSequence;
  uint32_t lastSequence;
  uint32_t lastAt;
  uint32_t openedAt;
  int32_t rssiSum;
  uint32_t rssiCount;
  uint32_t telemetryFailuresAtStart;
};

Preferences settings;
uint8_t currentChannel = RCLINK_ESPNOW_CHANNEL;
uint8_t storedChannel = RCLINK_ESPNOW_CHANNEL;
uint8_t ackToken = 0;
uint8_t lastToken = 0;
Request request = {};
Window window = {};
rclink_survey_entry_t survey[RCLINK_SURVEY_MAX_CHANNELS] = {};
uint8_t surveyCount = 0;
bool sweepActive = false;
uint8_t sweepBeganOn = 0;
uint32_t sweepDeadline = 0;
uint32_t sweepEndedAt = 0;
bool sweepEverEnded = false;
bool commitPending = false;
bool commitContact = false;
uint8_t commitPrevious = 0;
uint32_t commitAt = 0;
uint32_t nextSurveySequence = 0;

bool channelListed(uint8_t channel) {
  for (const uint8_t listed : CHANNELS) {
    if (listed == channel) return true;
  }
  return false;
}

uint16_t saturate16(uint32_t value) {
  return value > 0xffff ? 0xffff : static_cast<uint16_t>(value);
}

// ESP-NOW's receive callback in this core has no signal strength. Promiscuous
// mode shows the same frames with their radio header, so take it from there.
void onPromiscuous(void* buffer, wifi_promiscuous_pkt_type_t type) {
  if (type != WIFI_PKT_MGMT) return;
  const wifi_promiscuous_pkt_t* frame =
      static_cast<const wifi_promiscuous_pkt_t*>(buffer);
  // 802.11 header: transmitter address at offset 10.
  if (frame->rx_ctrl.sig_len < 16 ||
      memcmp(frame->payload + 10, HANDSET_ADDRESS, 6) != 0) {
    return;
  }
  portENTER_CRITICAL(&mux);
  rssiSum += frame->rx_ctrl.rssi;
  ++rssiCount;
  if (window.open) {
    window.rssiSum += frame->rx_ctrl.rssi;
    ++window.rssiCount;
  }
  portEXIT_CRITICAL(&mux);
}

void onCommand(const uint8_t* data, uint32_t now) {
  LinkCommand incoming;
  memcpy(&incoming.packet, data, sizeof(incoming.packet));
  incoming.receivedAt = now;

  // Count sequence gaps at the point of radio delivery. The one-slot command
  // queue keeps only the freshest command, so counting later would mistake
  // task delays for radio loss.
  bool telemetryDue;
  portENTER_CRITICAL(&mux);
  if (haveSequence) {
    const uint32_t delta = incoming.packet.header.sequence - lastSequence;
    if (delta > 1 && delta < 1000000) {
      const uint32_t burst = delta - 1;
      shared.receivedGaps += burst;
      if (burst > shared.maxGapBurst) shared.maxGapBurst = burst;
    }
  }
  lastSequence = incoming.packet.header.sequence;
  haveSequence = true;
  if (window.open) {
    rclink_survey_entry_t& entry = survey[window.entry];
    const uint32_t sequence = incoming.packet.header.sequence;
    if (window.haveSequence) {
      const uint32_t delta = sequence - window.lastSequence;
      if (delta > 1 && delta < 1000000) {
        entry.missing = saturate16(entry.missing + delta - 1);
      }
      const uint32_t interval = now - window.lastAt;
      if (interval > entry.max_interval_ms) {
        entry.max_interval_ms = saturate16(interval);
      }
    }
    window.haveSequence = true;
    window.lastSequence = sequence;
    window.lastAt = now;
    window.contact = true;
    entry.contact = 1;
    entry.received = saturate16(entry.received + 1u);
  }
  if (commitPending) commitContact = true;
  shared.haveCommand = true;
  shared.lastCommandAt = now;
  shared.command = incoming.packet;
  ++shared.receivedCommands;
  telemetryDue = shared.receivedCommands % TELEMETRY_EVERY_COMMANDS == 0;
  portEXIT_CRITICAL(&mux);

  if (xQueueSend(commandQueue, &incoming, 0) != pdTRUE) {
    portENTER_CRITICAL(&mux);
    ++shared.controlSkips;
    portEXIT_CRITICAL(&mux);
    xQueueOverwrite(commandQueue, &incoming);
  }
  if (telemetryDue) {
    const TelemetryTrigger trigger = {incoming.packet.header.sequence,
                                      incoming.packet.header.sender_ms, now};
    if (xQueueSend(telemetryTriggerQueue, &trigger, 0) != pdTRUE) {
      portENTER_CRITICAL(&mux);
      ++telemetryTriggerSkips;
      portEXIT_CRITICAL(&mux);
      xQueueOverwrite(telemetryTriggerQueue, &trigger);
    }
  }
}

void onReceive(const uint8_t* source, const uint8_t* data, int length) {
  if (length <= 0 || memcmp(source, HANDSET_ADDRESS, 6) != 0 ||
      commandQueue == nullptr || telemetryTriggerQueue == nullptr) {
    return;
  }
  const uint32_t now = millis();
  switch (rclink_packet_type(data, static_cast<size_t>(length))) {
    case RCLINK_PKT_COMMAND:
      onCommand(data, now);
      break;
    case RCLINK_PKT_INPUT:
      portENTER_CRITICAL(&mux);
      memcpy(&shared.input, data, sizeof(shared.input));
      shared.haveInput = true;
      portEXIT_CRITICAL(&mux);
      break;
    case RCLINK_PKT_HANDSET_STATS:
      portENTER_CRITICAL(&mux);
      memcpy(&shared.handsetStats, data, sizeof(shared.handsetStats));
      shared.haveHandsetStats = true;
      portEXIT_CRITICAL(&mux);
      break;
    case RCLINK_PKT_MAINTENANCE: {
      rclink_maintenance_packet_t packet;
      memcpy(&packet, data, sizeof(packet));
      if (packet.confirm != RCLINK_MAINTENANCE_CONFIRM) break;
      if (packet.action == RCLINK_MAINTENANCE_ENTER_UPDATE) {
        updateRequested = true;
        break;
      }
      const bool needsChannel =
          packet.action == RCLINK_MAINTENANCE_SWEEP_HOP ||
          packet.action == RCLINK_MAINTENANCE_SET_CHANNEL;
      if (packet.action < RCLINK_MAINTENANCE_SWEEP_BEGIN ||
          packet.action > RCLINK_MAINTENANCE_SET_CHANNEL ||
          (needsChannel && !channelListed(packet.channel))) {
        break;
      }
      portENTER_CRITICAL(&mux);
      // A repeat of a request already accepted is not a new request.
      if (packet.token != 0 && packet.token != lastToken) {
        lastToken = packet.token;
        ackToken = packet.token;
        request = {true, packet.action, packet.channel, packet.arg,
                   packet.token, now};
      }
      portEXIT_CRITICAL(&mux);
      break;
    }
    default:
      break;
  }
}

void onSent(const uint8_t*, esp_now_send_status_t status) {
  portENTER_CRITICAL(&mux);
  if (status == ESP_NOW_SEND_SUCCESS) {
    ++telemetryDelivered;
  } else {
    ++telemetryFailures;
  }
  portEXIT_CRITICAL(&mux);
}

void sendTelemetry(const TelemetryTrigger& trigger) {
  rclink_telemetry_packet_t packet = {};
  LinkDriveStatus drive;
  portENTER_CRITICAL(&mux);
  const uint32_t now = millis();
  rclink_header_fill(&packet.header, RCLINK_PKT_TELEMETRY,
                     nextTelemetrySequence, now);
  drive = shared.drive;
  packet.received_commands = shared.receivedCommands;
  packet.received_gaps = shared.receivedGaps;
  packet.max_gap_burst = shared.maxGapBurst;
  packet.control_skips = shared.controlSkips;
  packet.telemetry_delivered = telemetryDelivered;
  packet.telemetry_failures = telemetryFailures;
  packet.telemetry_enqueue_errors = telemetryEnqueueErrors;
  packet.telemetry_trigger_skips = telemetryTriggerSkips;
  packet.maintenance_ack = ackToken;
  if (rssiCount > 0) {
    reportedRssi = static_cast<int8_t>(
        (rssiSum - static_cast<int32_t>(rssiCount) / 2) /
        static_cast<int32_t>(rssiCount));
    rssiSum = 0;
    rssiCount = 0;
  }
  portEXIT_CRITICAL(&mux);

  const uint32_t turnaround = now - trigger.receivedAt;
  packet.turnaround_ms = static_cast<uint8_t>(turnaround > 255 ? 255 : turnaround);
  packet.pack_millivolts = 0xffff;  // No pack sensor yet.
  packet.vehicle_rssi = reportedRssi;
  packet.received_sequence = trigger.sequence;
  packet.received_sender_ms = trigger.senderMs;
  packet.drive_state = drive.driveState;
  packet.esc_pulse_us = drive.pulseUs;
  packet.failsafe_entries = drive.failsafeEntries;
  if (drive.appliedValid) {
    packet.header.flags |= RCLINK_TELEMETRY_APPLIED_VALID;
    packet.applied_sequence = drive.appliedSequence;
    packet.applied_sender_ms = drive.appliedSenderMs;
  }
  if (drive.linkAlive) {
    packet.header.flags |= RCLINK_TELEMETRY_LINK_ALIVE;
    if (drive.appliedValid && drive.inputConnected) {
      packet.header.flags |= RCLINK_TELEMETRY_INPUT_CONNECTED;
    }
  } else {
    packet.header.flags |= RCLINK_TELEMETRY_FAILSAFE;
  }
  if (drive.armed) packet.header.flags |= RCLINK_TELEMETRY_ARMED;

  const esp_err_t result = esp_now_send(
      HANDSET_ADDRESS, reinterpret_cast<const uint8_t*>(&packet),
      sizeof(packet));
  portENTER_CRITICAL(&mux);
  if (result == ESP_OK) {
    ++nextTelemetrySequence;
  } else {
    ++telemetryEnqueueErrors;
  }
  portEXIT_CRITICAL(&mux);
}

void telemetryTask(void*) {
  TelemetryTrigger trigger;
  for (;;) {
    if (xQueueReceive(telemetryTriggerQueue, &trigger, portMAX_DELAY) == pdTRUE) {
      // Reply as soon as the receive callback asks. Waiting for the next
      // control tick can put this transmission on top of the next inbound
      // command as the two clocks drift in phase.
      sendTelemetry(trigger);
    }
  }
}

}  // namespace

namespace {

void setChannel(uint8_t channel) {
  esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
  portENTER_CRITICAL(&mux);
  currentChannel = channel;
  // Commands lost while changing channel are not radio loss.
  haveSequence = false;
  portEXIT_CRITICAL(&mux);
}

// Caller holds mux.
void closeWindowLocked() {
  if (!window.open) return;
  rclink_survey_entry_t& entry = survey[window.entry];
  entry.rssi = window.rssiCount == 0
      ? static_cast<int8_t>(RCLINK_RSSI_UNKNOWN)
      : static_cast<int8_t>(window.rssiSum /
                            static_cast<int32_t>(window.rssiCount));
  entry.telemetry_failed =
      saturate16(telemetryFailures - window.telemetryFailuresAtStart);
  window.open = false;
}

// Caller holds mux. Starts measuring `channel`, replacing any earlier result
// for it.
void openWindowLocked(uint8_t channel, uint32_t now) {
  uint8_t index = 0;
  while (index < surveyCount && survey[index].channel != channel) ++index;
  if (index == surveyCount) {
    if (surveyCount == RCLINK_SURVEY_MAX_CHANNELS) return;
    ++surveyCount;
  }
  survey[index] = {};
  survey[index].channel = channel;
  survey[index].rssi = static_cast<int8_t>(RCLINK_RSSI_UNKNOWN);
  window = {};
  window.open = true;
  window.entry = index;
  window.openedAt = now;
  window.telemetryFailuresAtStart = telemetryFailures;
}

void endSweep(uint32_t now) {
  portENTER_CRITICAL(&mux);
  closeWindowLocked();
  sweepActive = false;
  sweepEverEnded = true;
  sweepEndedAt = now;
  portEXIT_CRITICAL(&mux);
}

void sendSurvey(uint8_t token) {
  rclink_survey_packet_t packet = {};
  portENTER_CRITICAL(&mux);
  rclink_header_fill(&packet.header, RCLINK_PKT_SURVEY, nextSurveySequence++,
                     millis());
  packet.count = surveyCount;
  packet.token = token;
  memcpy(packet.entry, survey, sizeof(packet.entry));
  portEXIT_CRITICAL(&mux);
  esp_now_send(HANDSET_ADDRESS, reinterpret_cast<const uint8_t*>(&packet),
               sizeof(packet));
}

void carryOut(const Request& wanted, uint32_t now) {
  switch (wanted.action) {
    case RCLINK_MAINTENANCE_SWEEP_BEGIN:
      portENTER_CRITICAL(&mux);
      sweepActive = true;
      sweepBeganOn = currentChannel;
      surveyCount = 0;
      openWindowLocked(currentChannel, now);
      portEXIT_CRITICAL(&mux);
      Serial.printf("SWEEP begun on channel %u\n", currentChannel);
      break;
    case RCLINK_MAINTENANCE_SWEEP_HOP:
      if (!sweepActive) break;
      portENTER_CRITICAL(&mux);
      closeWindowLocked();
      portEXIT_CRITICAL(&mux);
      setChannel(wanted.channel);
      if (wanted.channel != sweepBeganOn) {
        portENTER_CRITICAL(&mux);
        openWindowLocked(wanted.channel, now);
        portEXIT_CRITICAL(&mux);
      }
      Serial.printf("SWEEP on channel %u\n", wanted.channel);
      break;
    case RCLINK_MAINTENANCE_SWEEP_RESULTS:
      sendSurvey(wanted.token);
      break;
    case RCLINK_MAINTENANCE_SWEEP_END:
      if (sweepActive) endSweep(now);
      break;
    case RCLINK_MAINTENANCE_SET_CHANNEL:
      if (sweepActive) endSweep(now);
      if (wanted.channel == currentChannel) {
        if (storedChannel != currentChannel) {
          storedChannel = currentChannel;
          settings.putUChar("channel", storedChannel);
        }
        break;
      }
      portENTER_CRITICAL(&mux);
      commitPrevious = currentChannel;
      commitPending = true;
      commitContact = false;
      commitAt = now;
      portEXIT_CRITICAL(&mux);
      setChannel(wanted.channel);
      Serial.printf("CHANNEL moving to %u\n", wanted.channel);
      break;
    default:
      break;
  }
  // Each accepted request keeps a sweep alive for one more step: the time on
  // a channel, with room for the handshakes around it.
  sweepDeadline = now + (static_cast<uint32_t>(RCLINK_SWEEP_DWELL_S) + 15) * 1000;
}

}  // namespace

void linkService() {
  const uint32_t now = millis();

  Request wanted;
  portENTER_CRITICAL(&mux);
  wanted = request;
  // Asking for results changes nothing, so it need not wait.
  const bool due = wanted.valid &&
      (wanted.action == RCLINK_MAINTENANCE_SWEEP_RESULTS ||
       now - wanted.at >= ACK_LINGER_MS);
  if (due) request.valid = false;
  portEXIT_CRITICAL(&mux);
  if (due) carryOut(wanted, now);

  // A sweep channel where the handset never appears, or goes quiet: go back
  // to where the sweep began. That channel is known to work.
  portENTER_CRITICAL(&mux);
  const bool away = sweepActive && window.open && currentChannel != sweepBeganOn;
  const bool noContact = away && !window.contact &&
      now - window.openedAt > HOP_CONTACT_MS;
  const bool wentQuiet = away && window.contact &&
      now - window.lastAt > HOP_SILENCE_MS;
  if (noContact || wentQuiet) closeWindowLocked();
  portEXIT_CRITICAL(&mux);
  if (noContact || wentQuiet) {
    Serial.printf("SWEEP channel %u: %s; back to %u\n", currentChannel,
                  noContact ? "no contact" : "went quiet", sweepBeganOn);
    setChannel(sweepBeganOn);
  }

  // An abandoned sweep ends by itself.
  if (sweepActive && static_cast<int32_t>(now - sweepDeadline) > 0) {
    Serial.println("SWEEP abandoned by the handset");
    if (currentChannel != sweepBeganOn) setChannel(sweepBeganOn);
    endSweep(now);
  }

  // A new channel is kept only once the handset has been heard on it.
  if (commitPending) {
    portENTER_CRITICAL(&mux);
    const bool contact = commitContact;
    portEXIT_CRITICAL(&mux);
    if (contact) {
      commitPending = false;
      storedChannel = currentChannel;
      settings.putUChar("channel", storedChannel);
      Serial.printf("CHANNEL %u stored\n", storedChannel);
    } else if (now - commitAt > COMMIT_CONTACT_MS) {
      commitPending = false;
      Serial.printf("CHANNEL %u: no contact; back to %u\n", currentChannel,
                    commitPrevious);
      setChannel(commitPrevious);
    }
  }
}

bool linkBusy() { return sweepActive || commitPending; }

bool linkBegin() {
  commandQueue = xQueueCreate(1, sizeof(LinkCommand));
  telemetryTriggerQueue = xQueueCreate(1, sizeof(TelemetryTrigger));
  if (commandQueue == nullptr || telemetryTriggerQueue == nullptr) return false;

  // Start on the channel last agreed with the handset.
  settings.begin("rclink", false);
  const uint8_t saved = settings.getUChar("channel", RCLINK_ESPNOW_CHANNEL);
  storedChannel = channelListed(saved) ? saved : RCLINK_ESPNOW_CHANNEL;
  currentChannel = storedChannel;

  WiFi.mode(WIFI_STA);
  esp_wifi_set_ps(WIFI_PS_NONE);
  if (esp_wifi_set_channel(currentChannel, WIFI_SECOND_CHAN_NONE) != ESP_OK) {
    return false;
  }
  if (esp_now_init() != ESP_OK) return false;
  if (esp_now_set_pmk(PMK) != ESP_OK) return false;

  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, HANDSET_ADDRESS, sizeof(peer.peer_addr));
  memcpy(peer.lmk, LMK, sizeof(peer.lmk));
  peer.channel = 0;  // Whatever channel the radio is on.
  peer.ifidx = WIFI_IF_STA;
  peer.encrypt = true;
  if (esp_now_add_peer(&peer) != ESP_OK) return false;
  if (esp_now_register_recv_cb(onReceive) != ESP_OK) return false;
  if (esp_now_register_send_cb(onSent) != ESP_OK) return false;

#if RCLINK_MEASURE_RSSI
  const wifi_promiscuous_filter_t filter = {WIFI_PROMIS_FILTER_MASK_MGMT};
  esp_wifi_set_promiscuous_filter(&filter);
  esp_wifi_set_promiscuous_rx_cb(onPromiscuous);
  esp_wifi_set_promiscuous(true);
  // Promiscuous mode can move the radio; put it back on the link's channel.
  esp_wifi_set_channel(currentChannel, WIFI_SECOND_CHAN_NONE);
#endif

  return xTaskCreate(telemetryTask, "telemetry", 3072, nullptr, 4, nullptr) ==
         pdPASS;
}

bool linkTakeCommand(LinkCommand* out) {
  return commandQueue != nullptr &&
         xQueueReceive(commandQueue, out, 0) == pdTRUE;
}

bool linkAlive(uint32_t timeoutMs, uint32_t* nowMs) {
  // Read the clock while the receive timestamp is stable. Sampling it first
  // can make a newer timestamp appear to be in the future and wrap the age.
  portENTER_CRITICAL(&mux);
  const uint32_t now = millis();
  const bool alive =
      shared.haveCommand && now - shared.lastCommandAt <= timeoutMs;
  portEXIT_CRITICAL(&mux);
  *nowMs = now;
  return alive;
}

bool linkTakeUpdateRequest() {
  if (!updateRequested) return false;
  updateRequested = false;
  return true;
}

void linkEnd() {
  esp_wifi_set_promiscuous(false);
  esp_now_unregister_recv_cb();
  esp_now_unregister_send_cb();
  esp_now_deinit();
}

void linkPublishDriveStatus(const LinkDriveStatus& status) {
  portENTER_CRITICAL(&mux);
  shared.drive = status;
  portEXIT_CRITICAL(&mux);
}

void linkView(LinkView* view) {
  portENTER_CRITICAL(&mux);
  *view = shared;
  view->nowMs = millis();
  view->channel = currentChannel;
  view->storedChannel = storedChannel;
  view->sweepActive = sweepActive;
  view->sweepResultsFresh = !sweepActive && sweepEverEnded &&
      view->nowMs - sweepEndedAt <= RESULTS_SHOWN_MS;
  view->sweepBeganOn = sweepBeganOn;
  view->surveyCount = surveyCount;
  memcpy(view->survey, survey, sizeof(survey));
  portEXIT_CRITICAL(&mux);
  view->rssi = reportedRssi;
}

const uint8_t* linkPeerAddress() { return HANDSET_ADDRESS; }
uint8_t linkChannel() { return currentChannel; }
