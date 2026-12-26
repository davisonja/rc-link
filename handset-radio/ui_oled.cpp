// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "ui_oled.h"

#include <Arduino.h>
#include <U8g2lib.h>
#include <Wire.h>

#include "board_ideaspark.h"
#include "radio.h"
#include "spi_link.h"
#include "sweep.h"

namespace {

constexpr uint32_t DISPLAY_INTERVAL_MS = 100;
constexpr uint32_t PAGE_INTERVAL_MS = 3000;

U8G2_SSD1306_128X64_NONAME_F_HW_I2C display(
    U8G2_R0, U8X8_PIN_NONE, BOARD_OLED_SCL, BOARD_OLED_SDA);
bool displayReady = false;
uint32_t lastDrawAt = 0;
char lastText[4][32];

uint8_t findDisplayAddress() {
  for (const uint8_t address : {0x3c, 0x3d}) {
    Wire.beginTransmission(address);
    if (Wire.endTransmission() == 0) return address;
  }
  return 0;
}

void formatRssi(char* output, size_t size, char label, int8_t rssi) {
  if (rssi == RCLINK_RSSI_UNKNOWN) {
    snprintf(output, size, "%c--", label);
  } else {
    snprintf(output, size, "%c%d", label, rssi);
  }
}

void showRttPage(bool radioPage) {
  RttSummary radio;
  RttSummary applied;
  radioRttSummaries(&radio, &applied);
  const RttSummary& stats = radioPage ? radio : applied;
  char heading[24];
  char values[24];
  char percentiles[24];
  snprintf(heading, sizeof(heading), "%s n%lu",
           radioPage ? "RADIO RTT" : "STATE AGE",
           static_cast<unsigned long>(stats.sampleCount));
  if (stats.sampleCount == 0) {
    snprintf(values, sizeof(values), "-- / -- / -- ms");
    snprintf(percentiles, sizeof(percentiles), "P95 -- P99 --");
  } else {
    snprintf(values, sizeof(values), "%u/%u/%u ms", stats.minimumMs,
             stats.meanMs, stats.maximumMs);
    snprintf(percentiles, sizeof(percentiles), "P95 %u P99 %u", stats.p95Ms,
             stats.p99Ms);
  }
  uiMessage(heading, "MIN AVG MAX", values, percentiles);
}

void showStatusPage() {
  SpiInput input;
  spiLinkInput(&input);
  RadioView radio;
  radioView(&radio);

  char battery[8] = "";
  if (input.connected) {
    if (input.control.battery == 255) {
      snprintf(battery, sizeof(battery), " B--");
    } else {
      // Truncates on purpose (96% shows 95%): under-reading is the safe side.
      snprintf(battery, sizeof(battery), " B%u%%",
               (input.control.battery * 100u) / 254u);
    }
  }
  char timing[24];
  snprintf(timing, sizeof(timing), "TX %lu/s%s",
           static_cast<unsigned long>(radio.commandsPerSecond), battery);

  char link[24];
  if (!radio.telemetryFresh) {
    snprintf(link, sizeof(link), "L%lu RTT LOST",
             static_cast<unsigned long>(radio.txFailures));
  } else if (radio.radioRttMs == RADIO_UNKNOWN_U16 ||
             radio.appliedAgeMs == RADIO_UNKNOWN_U16) {
    snprintf(link, sizeof(link), "L%lu RTT --/--",
             static_cast<unsigned long>(radio.txFailures));
  } else {
    snprintf(link, sizeof(link), "L%lu RTT %u/%u",
             static_cast<unsigned long>(radio.txFailures), radio.radioRttMs,
             radio.appliedAgeMs);
  }

  // V = this handset as heard by the vehicle, H = the vehicle as heard here.
  char vehicle[8];
  char handset[8];
  char rssi[24];
  formatRssi(vehicle, sizeof(vehicle), 'V', radio.vehicleRssi);
  formatRssi(handset, sizeof(handset), 'H', radio.handsetRssi);
  ChannelView channel;
  channelView(&channel);
  snprintf(rssi, sizeof(rssi), "c%u dBm %s %s", channel.channel, vehicle,
           handset);

  const char* heading = !radio.ready ? "RADIO ERROR"
      : !input.fresh ? "INPUT LINK LOST"
      : channel.phase == ChannelPhase::SEARCHING ? "FINDING VEHICLE"
      : input.connected ? "PAD > VEHICLE" : "WAITING FOR PAD";
  uiMessage(heading, timing, link, rssi);
}

}  // namespace

// One line per channel, best marked with '*': loss in the worse direction
// (per cent) and the vehicle's longest wait between commands.
void showSweepResults(const ChannelView& channel) {
  char lines[3][24] = {"", "", ""};
  for (uint8_t i = 0; i < channel.resultCount && i < 3; ++i) {
    const rclink_sweep_result_t& r = channel.results[i];
    const char mark = i == channel.best ? '*' : ' ';
    if (!r.contact) {
      snprintf(lines[i], sizeof(lines[i]), "%c%-2u no contact", mark,
               r.channel);
    } else {
      const uint16_t loss = rclink_sweep_loss_permille(&r);
      snprintf(lines[i], sizeof(lines[i]), "%c%-2u %u.%u%% %ums", mark,
               r.channel, loss / 10, loss % 10,
               r.have_vehicle ? r.v_max_interval_ms : r.ack_max_ms);
    }
  }
  char heading[24];
  snprintf(heading, sizeof(heading), "SWEEP > CH %u", channel.channel);
  uiMessage(heading, lines[0], lines[1], lines[2]);
}

// Returns true if the channel logic has something to show.
bool showChannelActivity() {
  ChannelView channel;
  channelView(&channel);
  if (channel.phase == ChannelPhase::SWEEPING) {
    char progress[24];
    char remaining[24] = "";
    snprintf(progress, sizeof(progress), "Channel %u  (%u/%u)",
             channel.channel, channel.sweepStep, channel.sweepSteps);
    if (channel.secondsLeft > 0) {
      snprintf(remaining, sizeof(remaining), "%u s left", channel.secondsLeft);
    }
    uiMessage("CHANNEL SWEEP", progress, remaining, "Vehicle in neutral");
    return true;
  }
  if (channel.phase == ChannelPhase::CHANGING) {
    char line[24];
    snprintf(line, sizeof(line), "Moving to %u", channel.channel);
    uiMessage("CHANNEL CHANGE", line);
    return true;
  }
  if (channel.resultsFresh) {
    showSweepResults(channel);
    return true;
  }
  return false;
}

void uiBegin() {
  Wire.begin(BOARD_OLED_SDA, BOARD_OLED_SCL);
  const uint8_t address = findDisplayAddress();
  if (address == 0) {
    Serial.println("OLED not found at 0x3C or 0x3D; continuing over Serial");
    return;
  }
  // U8g2 expects the 7-bit I2C address shifted left by one bit.
  display.setI2CAddress(address << 1);
  display.setBusClock(400000);
  display.begin();
  Wire.setClock(400000);
  displayReady = true;
  uiMessage("STARTING...", "OLED OK");
}

void uiMessage(const char* heading, const char* line1, const char* line2,
               const char* line3) {
  if (!displayReady) return;
  const char* text[4] = {heading, line1, line2, line3};
  bool changed = false;
  for (size_t i = 0; i < 4; ++i) {
    if (strcmp(text[i], lastText[i]) != 0) changed = true;
  }
  if (!changed) return;

  display.clearBuffer();
  // The panel is physically a yellow 16-pixel band over a blue 48-pixel body.
  display.setFont(u8g2_font_7x14B_tf);
  display.drawStr(0, 13, heading);
  display.drawHLine(0, 15, 128);
  for (size_t i = 1; i < 4; ++i) {
    display.drawStr(0, 14 + (i * 16), text[i]);
  }
  display.sendBuffer();
  for (size_t i = 0; i < 4; ++i) {
    snprintf(lastText[i], sizeof(lastText[i]), "%s", text[i]);
  }
}

void uiUpdate() {
  const uint32_t now = millis();
  if (now - lastDrawAt < DISPLAY_INTERVAL_MS) return;
  lastDrawAt = now;

  bool otaRequested;
  bool otaActive;
  spiLinkOtaState(&otaRequested, &otaActive);
  if (otaRequested || otaActive) {
    uiMessage(otaRequested ? "PICO OTA REQUEST" : "PICO OTA WIFI",
              otaRequested ? "Waiting for Pico" : "Run pico-ota.sh",
              otaActive ? "TCP port 4242" : "Neutralising...");
    return;
  }
  if (showChannelActivity()) return;
  const uint8_t page = (now / PAGE_INTERVAL_MS) % 3;
  if (page == 0) {
    showStatusPage();
  } else {
    showRttPage(page == 1);
  }
}
