// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "update_wifi.h"

#include <Arduino.h>

#include "rclink_local.h"

#if RCLINK_VEHICLE_OTA

#include <HTTPUpdateServer.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>

#include "link_espnow.h"
#include "ui_tft.h"

namespace {

constexpr uint32_t JOIN_TIMEOUT_MS = 20000;
constexpr uint32_t IDLE_TIMEOUT_MS = 5UL * 60UL * 1000UL;

WebServer server(80);
HTTPUpdateServer updater;
uint32_t startedAt = 0;
bool serving = false;

// Called by the core as each block is written. The total comes from the
// upload request's length, which is the image plus a few hundred bytes of
// form wrapping. If the client did not send one, the running image's size
// stands in for it.
void onProgress(size_t done, size_t) {
  static uint32_t lastDrawAt = 0;
  const uint32_t now = millis();
  if (done != 0 && now - lastDrawAt < 200) return;
  lastDrawAt = now;
  startedAt = now;  // An upload in progress is not idle.
  const int announced = server.clientContentLength();
  const size_t expected =
      announced > 0 ? static_cast<size_t>(announced) : ESP.getSketchSize();
  char text[48];
  snprintf(text, sizeof(text), "Receiving: %u of %u KB",
           static_cast<unsigned>(done / 1024),
           static_cast<unsigned>(expected / 1024));
  uiNoticeProgress(text, expected == 0 ? 0 : static_cast<unsigned>(
      (static_cast<uint64_t>(done) * 1000) / expected));
}

void restartWithNotice(const char* reason) {
  Serial.printf("UPDATE %s; restarting\n", reason);
  uiNotice("UPDATE MODE", reason, "Restarting...", "");
  delay(1500);
  ESP.restart();
}

}  // namespace

bool updateWifiAvailable() { return true; }

void updateWifiBegin() {
  uiNotice("UPDATE MODE", "Joining Wi-Fi...", "", "ESC held at neutral");
  linkEnd();
  WiFi.mode(WIFI_STA);
  WiFi.begin(RCLINK_WIFI_SSID, RCLINK_WIFI_PASSWORD);
  startedAt = millis();
}

void updateWifiPoll() {
  if (!serving) {
    if (WiFi.status() == WL_CONNECTED) {
      updater.setup(&server, "/update", "rclink", RCLINK_OTA_PASSWORD);
      Update.onProgress(onProgress);
      server.begin();
      serving = true;
      startedAt = millis();
      const String address = WiFi.localIP().toString();
      Serial.printf("UPDATE ready at %s\n", address.c_str());
      uiNotice("UPDATE MODE", address.c_str(), "Run tools/vehicle-ota.sh",
               "ESC at neutral. Restarts after the upload, or in 5 minutes.");
    } else if (millis() - startedAt > JOIN_TIMEOUT_MS) {
      restartWithNotice("Wi-Fi join failed");
    }
    return;
  }
  server.handleClient();
  // HTTPUpdateServer restarts the board itself after a good upload.
  if (millis() - startedAt > IDLE_TIMEOUT_MS) {
    restartWithNotice("No upload received");
  }
}

#else

bool updateWifiAvailable() { return false; }
void updateWifiBegin() {}
void updateWifiPoll() {}

#endif
