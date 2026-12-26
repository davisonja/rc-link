// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "radio.h"

#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>

#include "rclink_local.h"
#include "radio_internal.h"
#include "rclink_map.h"
#include "spi_link.h"
#include "sweep.h"

namespace {

constexpr uint32_t COMMAND_INTERVAL_MS = 20;  // 50 Hz
// INPUT and HANDSET_STATS go out once every this many commands, half a
// period apart, so no tick carries more than two packets.
constexpr uint32_t SLOW_PACKET_EVERY = 10;  // 5 Hz
constexpr size_t RTT_BINS = 128;
constexpr uint16_t RTT_BIN_WIDTH_MS = 2;

const uint8_t VEHICLE_ADDRESS[6] = RCLINK_VEHICLE_MAC;
const uint8_t PMK[ESP_NOW_KEY_LEN] = RCLINK_ESPNOW_PMK;
const uint8_t LMK[ESP_NOW_KEY_LEN] = RCLINK_ESPNOW_LMK;

struct RttStats {
  uint32_t sampleCount;
  uint64_t totalMs;
  uint16_t minimumMs;
  uint16_t maximumMs;
  uint32_t histogram[RTT_BINS];
};

// Shared between the Wi-Fi task, the radio task, the SPI task and loop().
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
bool ready = false;
uint32_t txDelivered = 0;
uint32_t txFailures = 0;
uint32_t txEnqueueErrors = 0;
uint32_t windowAt = 0;
uint32_t windowCommands = 0;
uint32_t commandsPerSecond = 0;
bool haveTelemetry = false;
uint32_t lastTelemetryAt = 0;
rclink_telemetry_packet_t latestTelemetry = {};
uint16_t latestRadioRttMs = RADIO_UNKNOWN_U16;
uint16_t latestAppliedAgeMs = RADIO_UNKNOWN_U16;
RttStats radioRttStats = {};
RttStats appliedAgeStats = {};
// Signal strength of the vehicle's packets: readings between HANDSET_STATS
// packets are averaged, as a single packet's reading is noisy.
int32_t rssiSum = 0;
uint32_t rssiCount = 0;
int8_t reportedRssi = RCLINK_RSSI_UNKNOWN;
// "Enter update mode" packets still to send. Repeated for a second in case
// some are lost; the vehicle acts on the first.
volatile uint32_t maintenancePending = 0;
uint8_t currentChannel = RCLINK_ESPNOW_CHANNEL;
uint32_t telemetryReceived = 0;
// Send times of packets the radio has not yet reported on. It reports in the
// order they were handed over, so the oldest entry belongs to the next report.
constexpr size_t SEND_TIMES = 16;
uint32_t sendTimes[SEND_TIMES];
size_t sendTimesHead = 0;
size_t sendTimesCount = 0;
// Measuring window for the channel logic; see radioStartWindow().
uint64_t windowAckSumUs = 0;
uint32_t windowAckCount = 0;
uint32_t windowAckMaxUs = 0;
int32_t windowRssiSum = 0;
uint32_t windowRssiCount = 0;
rclink_survey_packet_t latestSurvey = {};
bool surveyWaiting = false;

uint16_t elapsedAsU16(uint32_t now, uint32_t then) {
  const uint32_t elapsed = now - then;
  return elapsed >= RADIO_UNKNOWN_U16 ? RADIO_UNKNOWN_U16 - 1 : elapsed;
}

void recordRtt(RttStats& stats, uint16_t elapsedMs) {
  if (elapsedMs == RADIO_UNKNOWN_U16) return;
  const size_t bin = min(static_cast<size_t>(elapsedMs / RTT_BIN_WIDTH_MS),
                         RTT_BINS - 1);
  if (stats.sampleCount == 0 || elapsedMs < stats.minimumMs) {
    stats.minimumMs = elapsedMs;
  }
  if (stats.sampleCount == 0 || elapsedMs > stats.maximumMs) {
    stats.maximumMs = elapsedMs;
  }
  ++stats.sampleCount;
  stats.totalMs += elapsedMs;
  ++stats.histogram[bin];
}

uint16_t percentile(const RttStats& stats, uint8_t percent) {
  const uint32_t target =
      (static_cast<uint64_t>(stats.sampleCount) * percent + 99) / 100;
  uint32_t cumulative = 0;
  for (size_t i = 0; i < RTT_BINS; ++i) {
    cumulative += stats.histogram[i];
    if (cumulative >= target) {
      // The final bin is an overflow bin: its upper bound is the observed
      // maximum, not the nominal two-millisecond boundary.
      if (i == RTT_BINS - 1) return stats.maximumMs;
      return static_cast<uint16_t>(((i + 1) * RTT_BIN_WIDTH_MS) - 1);
    }
  }
  return stats.maximumMs;
}

RttSummary summarize(const RttStats& stats) {
  RttSummary summary = {};
  if (stats.sampleCount == 0) {
    summary.minimumMs = summary.meanMs = summary.maximumMs = RADIO_UNKNOWN_U16;
    summary.p95Ms = summary.p99Ms = RADIO_UNKNOWN_U16;
    return summary;
  }
  summary.sampleCount = stats.sampleCount;
  summary.minimumMs = stats.minimumMs;
  const uint64_t mean =
      (stats.totalMs + stats.sampleCount / 2) / stats.sampleCount;
  summary.meanMs = static_cast<uint16_t>(
      mean >= RADIO_UNKNOWN_U16 ? RADIO_UNKNOWN_U16 - 1 : mean);
  summary.maximumMs = stats.maximumMs;
  summary.p95Ms = percentile(stats, 95);
  summary.p99Ms = percentile(stats, 99);
  return summary;
}

// See the vehicle's link_espnow.cpp: the receive callback in this core has no
// signal strength, so it is read from the frame's radio header.
void onPromiscuous(void* buffer, wifi_promiscuous_pkt_type_t type) {
  if (type != WIFI_PKT_MGMT) return;
  const wifi_promiscuous_pkt_t* frame =
      static_cast<const wifi_promiscuous_pkt_t*>(buffer);
  if (frame->rx_ctrl.sig_len < 16 ||
      memcmp(frame->payload + 10, VEHICLE_ADDRESS, 6) != 0) {
    return;
  }
  portENTER_CRITICAL(&mux);
  rssiSum += frame->rx_ctrl.rssi;
  ++rssiCount;
  windowRssiSum += frame->rx_ctrl.rssi;
  ++windowRssiCount;
  portEXIT_CRITICAL(&mux);
}

void onReceive(const uint8_t* source, const uint8_t* data, int length) {
  if (length <= 0 || memcmp(source, VEHICLE_ADDRESS, 6) != 0) return;
  const uint8_t type = rclink_packet_type(data, static_cast<size_t>(length));
  if (type == RCLINK_PKT_SURVEY) {
    portENTER_CRITICAL(&mux);
    memcpy(&latestSurvey, data, sizeof(latestSurvey));
    surveyWaiting = true;
    portEXIT_CRITICAL(&mux);
    return;
  }
  if (type != RCLINK_PKT_TELEMETRY) return;
  rclink_telemetry_packet_t packet;
  memcpy(&packet, data, sizeof(packet));
  const uint32_t now = millis();

  // Round trip: now minus when the triggering command left here, less the
  // time the vehicle held it.
  uint16_t rtt = elapsedAsU16(now, packet.received_sender_ms);
  rtt = rtt >= packet.turnaround_ms ? rtt - packet.turnaround_ms : 0;
  const uint16_t appliedAge =
      packet.header.flags & RCLINK_TELEMETRY_APPLIED_VALID
          ? elapsedAsU16(now, packet.applied_sender_ms)
          : RADIO_UNKNOWN_U16;

  portENTER_CRITICAL(&mux);
  recordRtt(radioRttStats, rtt);
  recordRtt(appliedAgeStats, appliedAge);
  latestRadioRttMs = rtt;
  latestAppliedAgeMs = appliedAge;
  latestTelemetry = packet;
  haveTelemetry = true;
  lastTelemetryAt = now;
  ++telemetryReceived;
  portEXIT_CRITICAL(&mux);
}

void onSent(const uint8_t*, esp_now_send_status_t status) {
  const uint32_t now = micros();
  portENTER_CRITICAL(&mux);
  bool timed = false;
  uint32_t took = 0;
  if (sendTimesCount > 0) {
    took = now - sendTimes[sendTimesHead];
    sendTimesHead = (sendTimesHead + 1) % SEND_TIMES;
    --sendTimesCount;
    timed = true;
  }
  if (status == ESP_NOW_SEND_SUCCESS) {
    ++txDelivered;
    if (timed) {
      windowAckSumUs += took;
      ++windowAckCount;
      if (took > windowAckMaxUs) windowAckMaxUs = took;
    }
  } else {
    ++txFailures;
  }
  portEXIT_CRITICAL(&mux);
}

// Sends one packet. A local enqueue failure did not put the sequence number
// on the air, so it is reused rather than showing up as a radio gap.
template <typename Packet>
void send(const Packet& packet, uint32_t* sequence) {
  const uint32_t sentAt = micros();
  const esp_err_t result = esp_now_send(
      VEHICLE_ADDRESS, reinterpret_cast<const uint8_t*>(&packet),
      sizeof(packet));
  portENTER_CRITICAL(&mux);
  if (result == ESP_OK) {
    ++*sequence;
    if (sendTimesCount < SEND_TIMES) {
      sendTimes[(sendTimesHead + sendTimesCount) % SEND_TIMES] = sentAt;
      ++sendTimesCount;
    }
  } else {
    ++txEnqueueErrors;
  }
  portEXIT_CRITICAL(&mux);
}

void padFromSpi(const rclink_spi_control_t& control, rclink_pad_state_t* pad) {
  pad->buttons = control.buttons;
  pad->dpad = control.dpad;
  pad->misc_buttons = control.misc_buttons;
  pad->axis_x = control.axis_x;
  pad->axis_y = control.axis_y;
  pad->axis_rx = control.axis_rx;
  pad->axis_ry = control.axis_ry;
  pad->brake = control.brake;
  pad->throttle = control.throttle;
}

uint8_t padType(const SpiInput& input) {
  if (!input.connected) return RCLINK_PAD_TYPE_NONE;
  const bool ds4 = input.control.source == RCLINK_SPI_SOURCE_WIRED &&
      (input.control.usb_state == RCLINK_SPI_USB_PS4_PENDING ||
       input.control.usb_state == RCLINK_SPI_USB_PS4_HELD);
  return ds4 ? RCLINK_PAD_TYPE_DS4 : RCLINK_PAD_TYPE_XBOX;
}

// Returns true if the controls ask for no forward drive and no brake.
bool sendCommand(const SpiInput& input, const rclink_pad_state_t& pad) {
  static uint32_t sequence = 0;
  rclink_command_packet_t packet = {};
  rclink_header_fill(&packet.header, RCLINK_PKT_COMMAND, sequence, millis());
  bool atRest = true;
  // With no pad, or no input link, the channels stay zero and the flag stays
  // clear: the vehicle treats that as "no command". The same while the
  // channel is being changed or measured.
  if (input.connected) {
    rclink_command_packet_t mapped = {};
    rclink_map_gamepad(&pad, mapped.channel, &mapped.switches);
    atRest = mapped.channel[1] == 0 && mapped.channel[2] == 0;
    if (channelDriving()) {
      packet.header.flags |= RCLINK_COMMAND_INPUT_CONNECTED;
      memcpy(packet.channel, mapped.channel, sizeof(packet.channel));
      packet.switches = mapped.switches;
    }
  }
  send(packet, &sequence);
  return atRest;
}

void sendInput(const SpiInput& input, const rclink_pad_state_t& pad) {
  static uint32_t sequence = 0;
  rclink_input_packet_t packet = {};
  rclink_header_fill(&packet.header, RCLINK_PKT_INPUT, sequence, millis());
  packet.pad_type = padType(input);
  packet.source = input.fresh ? input.control.source : RCLINK_SPI_SOURCE_NONE;
  packet.battery = input.connected ? input.control.battery : 255;
  packet.usb_state = input.fresh ? input.control.usb_state : 0;
  if (input.connected) packet.pad = pad;
  packet.report_age_ms = input.fresh ? input.control.report_age_ms
                                     : RCLINK_SPI_REPORT_AGE_UNKNOWN;
  packet.report_count = input.fresh ? input.control.report_count : 0;
  send(packet, &sequence);
}

void sendHandsetStats() {
  static uint32_t sequence = 0;
  rclink_handset_stats_packet_t packet = {};
  rclink_header_fill(&packet.header, RCLINK_PKT_HANDSET_STATS, sequence,
                     millis());
  portENTER_CRITICAL(&mux);
  const bool fresh = haveTelemetry &&
      millis() - lastTelemetryAt <= RADIO_TELEMETRY_TIMEOUT_MS;
  if (rssiCount > 0) {
    reportedRssi = static_cast<int8_t>(
        (rssiSum - static_cast<int32_t>(rssiCount) / 2) /
        static_cast<int32_t>(rssiCount));
    rssiSum = 0;
    rssiCount = 0;
  }
  packet.tx_delivered = txDelivered;
  packet.tx_failures = txFailures;
  packet.tx_enqueue_errors = txEnqueueErrors;
  packet.radio_rtt_ms = fresh ? latestRadioRttMs : RADIO_UNKNOWN_U16;
  packet.applied_age_ms = fresh ? latestAppliedAgeMs : RADIO_UNKNOWN_U16;
  packet.handset_rssi =
      fresh ? reportedRssi : static_cast<int8_t>(RCLINK_RSSI_UNKNOWN);
  portEXIT_CRITICAL(&mux);
  send(packet, &sequence);
}

void sendMaintenance(uint8_t action, uint8_t channel, uint8_t arg,
                     uint8_t token) {
  static uint32_t sequence = 0;
  rclink_maintenance_packet_t packet = {};
  rclink_header_fill(&packet.header, RCLINK_PKT_MAINTENANCE, sequence,
                     millis());
  packet.action = action;
  packet.channel = channel;
  packet.arg = arg;
  packet.token = token;
  packet.confirm = RCLINK_MAINTENANCE_CONFIRM;
  send(packet, &sequence);
}

void radioTask(void*) {
  TickType_t wakeAt = xTaskGetTickCount();
  uint32_t tick = 0;
  for (;;) {
    vTaskDelayUntil(&wakeAt, pdMS_TO_TICKS(COMMAND_INTERVAL_MS));
    SpiInput input;
    spiLinkInput(&input);
    rclink_pad_state_t pad = {};
    padFromSpi(input.control, &pad);

    const bool atRest = sendCommand(input, pad);
    const uint32_t slot = tick++ % SLOW_PACKET_EVERY;
    if (slot == 0) sendInput(input, pad);
    if (slot == SLOW_PACKET_EVERY / 2) sendHandsetStats();
    if (maintenancePending > 0) {
      --maintenancePending;
      sendMaintenance(RCLINK_MAINTENANCE_ENTER_UPDATE, 0, 0, 0);
    }
    channelTick(millis(), atRest,
                input.connected &&
                    (pad.misc_buttons & RCLINK_MISC_SYSTEM) != 0);

    portENTER_CRITICAL(&mux);
    ++windowCommands;
    const uint32_t now = millis();
    const uint32_t length = now - windowAt;
    if (length >= 1000) {
      commandsPerSecond = (windowCommands * 1000UL) / length;
      windowCommands = 0;
      windowAt = now;
    }
    portEXIT_CRITICAL(&mux);
  }
}

bool beginEspNow() {
  WiFi.mode(WIFI_STA);
  // Bluetooth is not used on this board, so the radio never has to share:
  // keep the receiver on for telemetry.
  esp_wifi_set_ps(WIFI_PS_NONE);
  currentChannel = channelBegin();
  if (esp_wifi_set_channel(currentChannel, WIFI_SECOND_CHAN_NONE) != ESP_OK) {
    Serial.println("Could not select the ESP-NOW channel");
    return false;
  }
  if (esp_now_init() != ESP_OK) {
    Serial.println("Could not initialize ESP-NOW");
    return false;
  }
  if (esp_now_set_pmk(PMK) != ESP_OK) {
    Serial.println("Could not set the ESP-NOW primary key");
    return false;
  }
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, VEHICLE_ADDRESS, sizeof(peer.peer_addr));
  memcpy(peer.lmk, LMK, sizeof(peer.lmk));
  peer.channel = 0;  // Whatever channel the radio is on.
  peer.ifidx = WIFI_IF_STA;
  peer.encrypt = true;
  if (esp_now_add_peer(&peer) != ESP_OK) {
    Serial.println("Could not add the encrypted vehicle peer");
    return false;
  }
  if (esp_now_register_recv_cb(onReceive) != ESP_OK ||
      esp_now_register_send_cb(onSent) != ESP_OK) {
    Serial.println("Could not register the ESP-NOW callbacks");
    return false;
  }
#if RCLINK_MEASURE_RSSI
  const wifi_promiscuous_filter_t filter = {WIFI_PROMIS_FILTER_MASK_MGMT};
  esp_wifi_set_promiscuous_filter(&filter);
  esp_wifi_set_promiscuous_rx_cb(onPromiscuous);
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(currentChannel, WIFI_SECOND_CHAN_NONE);
#endif
  return true;
}

}  // namespace

bool radioBegin() {
  windowAt = millis();
  const bool started = beginEspNow() &&
      xTaskCreate(radioTask, "radio", 4096, nullptr, 3, nullptr) == pdPASS;
  portENTER_CRITICAL(&mux);
  ready = started;
  portEXIT_CRITICAL(&mux);
  return started;
}

void radioRequestVehicleUpdate() { maintenancePending = 50; }

void radioCounters(RadioCounters* counters) {
  portENTER_CRITICAL(&mux);
  counters->delivered = txDelivered;
  counters->failed = txFailures;
  counters->telemetryReceived = telemetryReceived;
  counters->maintenanceAck = latestTelemetry.maintenance_ack;
  counters->ackSumUs = windowAckSumUs;
  counters->ackCount = windowAckCount;
  counters->ackMaxUs = windowAckMaxUs;
  counters->rssiSum = windowRssiSum;
  counters->rssiCount = windowRssiCount;
  portEXIT_CRITICAL(&mux);
}

void radioStartWindow() {
  portENTER_CRITICAL(&mux);
  windowAckSumUs = 0;
  windowAckCount = 0;
  windowAckMaxUs = 0;
  windowRssiSum = 0;
  windowRssiCount = 0;
  portEXIT_CRITICAL(&mux);
}

void radioSetChannel(uint8_t channel) {
  esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
  portENTER_CRITICAL(&mux);
  currentChannel = channel;
  portEXIT_CRITICAL(&mux);
}

uint8_t radioChannel() { return currentChannel; }

void radioSendMaintenance(uint8_t action, uint8_t channel, uint8_t arg,
                          uint8_t token) {
  sendMaintenance(action, channel, arg, token);
}

bool radioTakeSurvey(rclink_survey_packet_t* survey) {
  portENTER_CRITICAL(&mux);
  const bool waiting = surveyWaiting;
  if (waiting) *survey = latestSurvey;
  surveyWaiting = false;
  portEXIT_CRITICAL(&mux);
  return waiting;
}

void radioView(RadioView* view) {
  portENTER_CRITICAL(&mux);
  const uint32_t now = millis();
  view->ready = ready;
  view->txDelivered = txDelivered;
  view->txFailures = txFailures;
  view->txEnqueueErrors = txEnqueueErrors;
  view->commandsPerSecond = commandsPerSecond;
  view->haveTelemetry = haveTelemetry;
  view->telemetryAgeMs = haveTelemetry ? now - lastTelemetryAt : UINT32_MAX;
  view->telemetryFresh =
      haveTelemetry && view->telemetryAgeMs <= RADIO_TELEMETRY_TIMEOUT_MS;
  view->telemetry = latestTelemetry;
  view->radioRttMs = view->telemetryFresh ? latestRadioRttMs : RADIO_UNKNOWN_U16;
  view->appliedAgeMs =
      view->telemetryFresh ? latestAppliedAgeMs : RADIO_UNKNOWN_U16;
  view->vehicleRssi = view->telemetryFresh
      ? latestTelemetry.vehicle_rssi : static_cast<int8_t>(RCLINK_RSSI_UNKNOWN);
  view->handsetRssi = view->telemetryFresh
      ? reportedRssi : static_cast<int8_t>(RCLINK_RSSI_UNKNOWN);
  portEXIT_CRITICAL(&mux);
}

void radioRttSummaries(RttSummary* radio, RttSummary* applied) {
  // Keep the critical section to two copies; the percentile scans and 64-bit
  // division happen afterwards. Static: 2 x 540 bytes is a lot of loop stack.
  static RttStats radioCopy;
  static RttStats appliedCopy;
  portENTER_CRITICAL(&mux);
  radioCopy = radioRttStats;
  appliedCopy = appliedAgeStats;
  portEXIT_CRITICAL(&mux);
  *radio = summarize(radioCopy);
  *applied = summarize(appliedCopy);
}

void radioFillStatus(rclink_spi_status_t* status) {
  RadioView view;
  radioView(&view);
  status->radio_tx_delivered = view.txDelivered;
  status->radio_tx_failures = view.txFailures;
  status->radio_tx_errors = view.txEnqueueErrors;
  status->last_control_sequence = view.telemetry.received_sequence;
  status->radio_received_packets = view.telemetry.received_commands;
  status->radio_gap_count = view.telemetry.received_gaps;
  status->vehicle_rssi = view.vehicleRssi;
  status->handset_rssi = view.handsetRssi;
  status->radio_rtt_ms = view.radioRttMs;
  status->applied_age_ms = view.appliedAgeMs;
  status->telemetry_age_ms = view.haveTelemetry
      ? static_cast<uint16_t>(min<uint32_t>(view.telemetryAgeMs, 0xfffe))
      : RADIO_UNKNOWN_U16;
  if (view.telemetryFresh) {
    status->status_flags |= RCLINK_SPI_STATUS_TELEMETRY_FRESH;
    if (view.telemetry.header.flags & RCLINK_TELEMETRY_LINK_ALIVE) {
      status->status_flags |= RCLINK_SPI_STATUS_LINK_ALIVE;
    }
  }
  if (view.ready) status->status_flags |= RCLINK_SPI_STATUS_ESPNOW_READY;
}
