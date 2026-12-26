// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// rc-link handset, radio end.
//
//   spi_link  controls in from handset-input, radio status back
//   radio     COMMAND / INPUT / HANDSET_STATS out, TELEMETRY in (ESP-NOW)
//   sweep     which channel the link uses: finding the vehicle, channel sweep
//   ui_oled   status display
//
// Serial console (115200): "pico ota" asks handset-input to reboot into its
// Wi-Fi updater; "pico ota cancel" withdraws the request; "vehicle ota" asks
// the vehicle to wait for a Wi-Fi upload (tools/vehicle-ota.sh).
#include <Arduino.h>
#include <WiFi.h>

#include "board_ideaspark.h"
#include "radio.h"
#include "spi_link.h"
#include "sweep.h"
#include "ui_oled.h"

constexpr uint32_t STATS_PRINT_INTERVAL_MS = 5000;

static char command[32];
static size_t commandLength = 0;
static uint32_t lastStatsAt = 0;

static void handleCommand(const char* text) {
  if (strcmp(text, "pico ota") == 0) {
    spiLinkRequestOta(true);
    Serial.println("PICO_OTA requested; waiting for Pico acknowledgement");
  } else if (strcmp(text, "pico ota cancel") == 0) {
    spiLinkRequestOta(false);
    Serial.println("PICO_OTA request cancelled");
  } else if (strcmp(text, "vehicle ota") == 0) {
    radioRequestVehicleUpdate();
    Serial.println("VEHICLE_OTA requested; see the vehicle's display");
  } else if (strcmp(text, "sweep") == 0) {
    channelRequestSweep();
    Serial.println("SWEEP requested");
  } else if (strcmp(text, "channel") == 0) {
    ChannelView view;
    channelView(&view);
    Serial.printf("CHANNEL %u\n", view.channel);
  } else if (strncmp(text, "channel ", 8) == 0) {
    const int channel = atoi(text + 8);
    if (channelRequestChange(static_cast<uint8_t>(channel))) {
      Serial.printf("CHANNEL %d requested\n", channel);
    } else {
      Serial.println("CHANNEL: not one of the channels in this build");
    }
  } else {
    Serial.printf("Unknown command: %s\n", text);
    Serial.println("Commands: pico ota | pico ota cancel | vehicle ota | "
                   "sweep | channel [n]");
  }
}

static void pollConsole() {
  while (Serial.available() > 0) {
    const char value = static_cast<char>(Serial.read());
    if (value == '\r' || value == '\n') {
      if (commandLength != 0) {
        command[commandLength] = '\0';
        handleCommand(command);
        commandLength = 0;
      }
    } else if (value >= ' ' && value <= '~' &&
               commandLength + 1 < sizeof(command)) {
      command[commandLength++] = value;
    }
  }
}

static void printStats(uint32_t now) {
  static const char* const SOURCES[] = {"unknown", "none", "wireless", "wired"};
  static const char* const USB_STATES[] = {
      "empty", "ps4-pending", "ps4-held", "xinput", "unsupported"};
  SpiInput input;
  spiLinkInput(&input);
  SpiLinkStats spi;
  spiLinkStats(&spi);
  RadioView radio;
  radioView(&radio);
  RttSummary rtt;
  RttSummary applied;
  radioRttSummaries(&rtt, &applied);
  const rclink_telemetry_packet_t& t = radio.telemetry;

  Serial.printf(
      "RADIO_STATS ms=%lu spi_age=%lu spi_ok=%lu spi_bad=%lu spi_len_err=%lu "
      "spi_header_err=%lu spi_last_bad=%u/%08lx/%u/%u/%08lx/%08lx "
      "pad_reports=%lu pad_report_age=%u pad_battery=%u pad_bas=%u/0x%02x "
      "tx_ok=%lu tx_lost=%lu tx_err=%lu vehicle_rssi=%d handset_rssi=%d "
      "telem_seq=%lu telem_age=%lu telem_ok=%lu telem_lost=%lu telem_err=%lu "
      "telem_trigger_skips=%lu rx=%lu gaps=%lu max_burst=%lu control_skips=%lu "
      "failsafe_entries=%lu drive_state=%u esc_us=%u "
      "radio_rtt_n=%lu min=%u mean=%u max=%u p95=%u p99=%u "
      "applied_age_n=%lu min=%u mean=%u max=%u p95=%u p99=%u\n",
      static_cast<unsigned long>(now),
      static_cast<unsigned long>(spi.ageMs),
      static_cast<unsigned long>(spi.validFrames),
      static_cast<unsigned long>(spi.badFrames),
      static_cast<unsigned long>(spi.lengthErrors),
      static_cast<unsigned long>(spi.headerErrors),
      spi.lastBadBytes, static_cast<unsigned long>(spi.lastBadMagic),
      spi.lastBadVersion, spi.lastBadKind,
      static_cast<unsigned long>(spi.lastBadCrc),
      static_cast<unsigned long>(spi.lastBadExpectedCrc),
      static_cast<unsigned long>(input.fresh ? input.control.report_count : 0),
      input.fresh ? input.control.report_age_ms : RCLINK_SPI_REPORT_AGE_UNKNOWN,
      input.connected ? input.control.battery : 255,
      input.control.battery_state, input.control.battery_status,
      static_cast<unsigned long>(radio.txDelivered),
      static_cast<unsigned long>(radio.txFailures),
      static_cast<unsigned long>(radio.txEnqueueErrors),
      radio.vehicleRssi, radio.handsetRssi,
      static_cast<unsigned long>(t.header.sequence),
      static_cast<unsigned long>(radio.telemetryAgeMs),
      static_cast<unsigned long>(t.telemetry_delivered),
      static_cast<unsigned long>(t.telemetry_failures),
      static_cast<unsigned long>(t.telemetry_enqueue_errors),
      static_cast<unsigned long>(t.telemetry_trigger_skips),
      static_cast<unsigned long>(t.received_commands),
      static_cast<unsigned long>(t.received_gaps),
      static_cast<unsigned long>(t.max_gap_burst),
      static_cast<unsigned long>(t.control_skips),
      static_cast<unsigned long>(t.failsafe_entries),
      t.drive_state, t.esc_pulse_us,
      static_cast<unsigned long>(rtt.sampleCount), rtt.minimumMs, rtt.meanMs,
      rtt.maximumMs, rtt.p95Ms, rtt.p99Ms,
      static_cast<unsigned long>(applied.sampleCount), applied.minimumMs,
      applied.meanMs, applied.maximumMs, applied.p95Ms, applied.p99Ms);

  if (!input.fresh) return;
  const rclink_spi_control_t& pad = input.control;
  Serial.printf(
      "WIRED_PAD ms=%lu source=%s usb=%s id=%04x:%04x attaches=%u ps4_seen=%u "
      "caps_ok=%u ps4_held=%u xinput_seen=%u caps_ms=%u wait_release=%u "
      "watchdog_reboot=%u lt=%u rt=%u\n",
      static_cast<unsigned long>(now),
      pad.source < 4 ? SOURCES[pad.source] : "?",
      pad.usb_state < 5 ? USB_STATES[pad.usb_state] : "?",
      pad.usb_vid, pad.usb_pid, pad.usb_attaches, pad.usb_ps4_seen,
      pad.usb_caps_ok, pad.usb_ps4_held, pad.usb_xinput_seen, pad.usb_caps_ms,
      (pad.pico_flags & RCLINK_SPI_PICO_WAITING_RELEASE) ? 1 : 0,
      (pad.pico_flags & RCLINK_SPI_PICO_WATCHDOG_REBOOT) ? 1 : 0,
      pad.brake, pad.throttle);
}

void setup() {
  Serial.begin(115200);
  uiBegin();

  // The input link starts first: the radio task reads it from its first tick.
  if (!spiLinkBegin()) uiMessage("SPI ERROR", "See Serial log");
  if (!radioBegin()) uiMessage("RADIO ERROR", "See Serial log");
  Serial.printf("rc-link handset radio on %s, MAC %s\n", BOARD_NAME,
                WiFi.macAddress().c_str());
}

void loop() {
  pollConsole();
  uiUpdate();
  const uint32_t now = millis();
  if (now - lastStatsAt >= STATS_PRINT_INTERVAL_MS) {
    lastStatsAt = now;
    printStats(now);
  }
  delay(1);
}
