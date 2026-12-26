// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// rc-link vehicle end.
//
//   link_espnow   radio endpoint: COMMAND in, TELEMETRY out, channel changes
//   rclink_drive  (../core) decides the ESC pulse: arming, failsafe, shaping
//   esc_pwm       (../esp32) puts the pulse on the pin
//   ui_tft        status display
//   update_wifi   optional: firmware upload over Wi-Fi, entered on request
//
// The board and the vehicle are chosen by the two headers below.
#include <Arduino.h>
#include <WiFi.h>
#include <esp_task_wdt.h>

#include "board_cyd.h"
#include "profile_batmobile.h"

#include "esc_pwm.h"
#include "link_espnow.h"
#include "rclink_drive.h"
#include "rclink_radio.h"
#include "ui_tft.h"
#include "update_wifi.h"

constexpr uint32_t CONTROL_INTERVAL_MS = 20;
// A hung control task leaves the last pulse width on the pin, and the X60
// keeps driving on it. The watchdog resets into setup(), which outputs
// neutral before anything else.
constexpr uint32_t CONTROL_WATCHDOG_S = 1;

static rclink_drive_t drive;
static bool started = false;
// Set when the vehicle leaves the link for an update: the control task then
// treats every command as invalid, whatever is still in its hands.
static volatile bool updating = false;

static void controlTask(void*) {
  esp_task_wdt_add(nullptr);
  TickType_t wakeAt = xTaskGetTickCount();
  LinkCommand applied = {};
  bool haveApplied = false;
  bool previousAlive = false;
  uint32_t failsafeEntries = 0;
  int reportedState = -1;

  for (;;) {
    vTaskDelayUntil(&wakeAt, pdMS_TO_TICKS(CONTROL_INTERVAL_MS));
    esp_task_wdt_reset();

    LinkCommand incoming;
    if (linkTakeCommand(&incoming)) {
      applied = incoming;
      haveApplied = true;
    }
    uint32_t now;
    const bool alive = linkAlive(PROFILE_LINK_TIMEOUT_MS, &now);
    if (previousAlive && !alive) ++failsafeEntries;
    previousAlive = alive;
    if (!alive) {
      // Never keep a live command across a link timeout.
      applied = {};
      haveApplied = false;
    }
    const bool inputConnected = haveApplied && !updating && !linkBusy() &&
        (applied.packet.header.flags & RCLINK_COMMAND_INPUT_CONNECTED);

    const uint16_t pulse = rclink_drive_update(
        &drive, now, alive && inputConnected,
        applied.packet.channel[RCLINK_CH_FORWARD],
        applied.packet.channel[RCLINK_CH_BRAKE]);
    if (pulse != esc_pwm::pulseUs()) esc_pwm::setPulseUs(pulse);

    LinkDriveStatus status = {};
    status.linkAlive = alive;
    status.appliedValid = haveApplied;
    status.inputConnected = inputConnected;
    status.armed = drive.state != RCLINK_DRIVE_ARMING;
    status.driveState = drive.state;
    status.pulseUs = pulse;
    status.appliedSequence = applied.packet.header.sequence;
    status.appliedSenderMs = applied.packet.header.sender_ms;
    status.failsafeEntries = failsafeEntries;
    linkPublishDriveStatus(status);

    if (drive.state != reportedState) {
      static const char* const NAMES[] = {
          "arming: holding neutral", "no command: neutral",
          "waiting for the controls to be released", "active"};
      Serial.printf("DRIVE %s\n", NAMES[drive.state & 3]);
      reportedState = drive.state;
    }
  }
}

void setup() {
  // First, before anything that can take time or fail: neutral pulses out.
  // Even if the radio fails to start, the ESC sees a steady neutral.
  esc_pwm::begin(BOARD_ESC_SIGNAL_PIN, BOARD_ESC_LEDC_CHANNEL);
  rclink_drive_init(&drive, &PROFILE_DRIVE, millis());

  Serial.begin(115200);
  uiBegin();

  if (!linkBegin()) {
    uiError("RADIO FAILED");
    Serial.println("Radio link failed to start");
    return;
  }
  esp_task_wdt_init(CONTROL_WATCHDOG_S, true);
  if (xTaskCreate(controlTask, "control", 3072, nullptr, 3, nullptr) != pdPASS) {
    uiError("CONTROL TASK FAILED");
    Serial.println("Could not start the control task");
    return;
  }
  Serial.printf("rc-link vehicle: %s on %s, MAC %s\n", PROFILE_NAME, BOARD_NAME,
                WiFi.macAddress().c_str());
  started = true;
}

void loop() {
  if (updating) {
    updateWifiPoll();
  } else if (started) {
    linkService();
    // An update is only entered from rest: the ESC output must be neutral.
    if (linkTakeUpdateRequest() && updateWifiAvailable()) {
      if (esc_pwm::pulseUs() == PROFILE_DRIVE.esc_neutral_us) {
        updating = true;
        Serial.println("UPDATE requested over the link; leaving the link");
        // Uploading stalls tasks briefly while flash is written.
        esp_task_wdt_init(10, true);
        updateWifiBegin();
      } else {
        Serial.println("UPDATE request refused: ESC output is not neutral");
      }
    }
    if (!updating) uiUpdate();
  }
  delay(1);
}
