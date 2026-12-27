// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Wi-Fi programmer and serial bridge for a PIC16(L)F1826/27 on the bench.
//
//   pic_image   reads an Intel HEX file
//   pic_icsp    low-voltage programming (Microchip DS41390D)
//
// Over HTTP (user "rclink", the password from local.env; see tools/pic.sh):
//   GET  /         what this is and its settings (no password)
//   GET  /id       read the PIC's device ID and configuration
//   POST /flash    erase, write and verify the HEX file sent as form
//                  field "hex"
//   POST /erase    erase the PIC
//   POST /reset    restart the PIC
//   POST /baud     ?rate=N sets the serial bridge speed (kept)
//   POST /update   new firmware for this board
// TCP port 23 is the PIC's serial port, both ways, one client at a time and
// with no password: for a bench network only.
//
// Until Wi-Fi is up, progress is printed on the USB serial port at 115200.
// After that the serial port belongs to the PIC.

#include <EEPROM.h>
#include <ESP8266HTTPUpdateServer.h>
#include <ESP8266WebServer.h>
#include <ESP8266WiFi.h>
#include <ESP8266mDNS.h>

#include "board_lolin.h"  // Or board_witty.h.
#include "pic_icsp.h"
#include "pic_image.h"
#include "programmer_local.h"

namespace {

constexpr char HOSTNAME[] = "pic-programmer";
constexpr char HTTP_USER[] = "rclink";
constexpr uint32_t DEFAULT_BAUD = 115200;
constexpr uint32_t BUSY_LED_HOLD_MS = 250;  // A read alone is too quick to see.
constexpr uint32_t SETTINGS_MAGIC = 0x50494331;  // "PIC1"

struct Settings {
  uint32_t magic;
  uint32_t baud;
};

ESP8266WebServer server(80);
ESP8266HTTPUpdateServer updater;
WiFiServer bridgeServer(23);
WiFiClient bridgeClient;
Settings settings = {SETTINGS_MAGIC, DEFAULT_BAUD};
pic_image_t image;      // About 9 KB: too big for the stack.
bool uploadAllowed = false;
bool bridgeRunning = false;
bool busyLedHolding = false;
uint32_t busyLedHeldSince = 0;

// --- Pins ---------------------------------------------------------------------

void halClock(void*, bool high) { digitalWrite(PIN_ICSPCLK, high); }
void halDataDrive(void*, bool drive) {
  pinMode(PIN_ICSPDAT, drive ? OUTPUT : INPUT);
}
void halDataOut(void*, bool high) { digitalWrite(PIN_ICSPDAT, high); }
bool halDataIn(void*) { return digitalRead(PIN_ICSPDAT) == HIGH; }
void halMclr(void*, bool low) {
  if (low) {
    digitalWrite(PIN_MCLR, LOW);
    pinMode(PIN_MCLR, OUTPUT);
  } else {
    pinMode(PIN_MCLR, INPUT);
  }
}
void halDelay(void*, uint32_t microseconds) {
  if (microseconds >= 1000) {
    delay((microseconds + 999) / 1000);  // Lets Wi-Fi run.
    return;
  }
  delayMicroseconds(microseconds);
  // A long run of short delays (reading 4096 words back) must not starve
  // the watchdog.
  static uint32_t lastYieldAt = 0;
  if (millis() - lastYieldAt >= 20) {
    lastYieldAt = millis();
    yield();
  }
}

const pic_hal_t hal = {nullptr, halClock, halDataDrive, halDataOut,
                       halDataIn, halMclr, halDelay};

// The clock and data lines are only driven while the PIC is held in
// programming mode: the rest of the time they are the PIC's own RB6 and RB7.
void pinsBegin() {
  busyLedHolding = false;
  digitalWrite(PIN_BUSY_LED, BUSY_LED_ON);
  digitalWrite(PIN_ICSPCLK, LOW);
  pinMode(PIN_ICSPCLK, OUTPUT);
}
void pinsEnd() {
  pinMode(PIN_ICSPCLK, INPUT);
  pinMode(PIN_ICSPDAT, INPUT);
  busyLedHolding = true;
  busyLedHeldSince = millis();
}
void busyLedPoll() {
  if (busyLedHolding && millis() - busyLedHeldSince >= BUSY_LED_HOLD_MS) {
    busyLedHolding = false;
    digitalWrite(PIN_BUSY_LED, !BUSY_LED_ON);
  }
}

// --- Serial bridge ------------------------------------------------------------

void bridgeBegin() {
  Serial.flush();
  Serial.end();
  Serial.setRxBufferSize(1024);
  Serial.begin(settings.baud);
  Serial.swap();  // TX GPIO15, RX GPIO13.
  bridgeServer.begin();
  bridgeServer.setNoDelay(true);
  bridgeRunning = true;
}

void bridgePoll() {
  if (bridgeServer.hasClient()) {
    if (bridgeClient) bridgeClient.stop();  // The newest client wins.
    bridgeClient = bridgeServer.accept();
    bridgeClient.setNoDelay(true);
  }
  uint8_t buffer[256];
  if (bridgeClient && bridgeClient.connected()) {
    int waiting = bridgeClient.available();
    const int room = Serial.availableForWrite();
    if (waiting > room) waiting = room;
    if (waiting > static_cast<int>(sizeof(buffer))) waiting = sizeof(buffer);
    if (waiting > 0) {
      const int taken = bridgeClient.read(buffer, waiting);
      if (taken > 0) Serial.write(buffer, taken);
    }
  }
  int received = Serial.available();
  if (received > 0) {
    if (received > static_cast<int>(sizeof(buffer))) received = sizeof(buffer);
    received = Serial.readBytes(buffer, received);
    // With nobody listening the PIC's output is dropped.
    if (bridgeClient && bridgeClient.connected()) {
      bridgeClient.write(buffer, received);
    }
  }
}

// --- HTTP ---------------------------------------------------------------------

bool authorised() {
  if (server.authenticate(HTTP_USER, PROGRAMMER_PASSWORD)) return true;
  server.requestAuthentication();
  return false;
}

String describe(const pic_device_t& device) {
  char text[240];
  snprintf(text, sizeof(text),
           "device: %s revision %u (ID %04Xh)\n"
           "configuration words: %04Xh %04Xh\n"
           "user IDs: %04Xh %04Xh %04Xh %04Xh\n"
           "calibration words: %04Xh %04Xh\n",
           device.name != nullptr ? device.name : "unknown", device.revision,
           device.device_id, device.config[0], device.config[1],
           device.user_id[0], device.user_id[1], device.user_id[2],
           device.user_id[3], device.calibration[0], device.calibration[1]);
  return String(text);
}

void sendResult(pic_status_t status, const String& text) {
  server.send(status == PIC_OK ? 200 : 500, "text/plain", text);
}

void handleRoot() {
  char text[320];
  snprintf(text, sizeof(text),
           "rc-link PIC programmer on %s\n"
           "for PIC16(L)F1826/27, low-voltage programming\n"
           "ICSPCLK GPIO%u, ICSPDAT GPIO%u, MCLR GPIO%u\n"
           "serial bridge: TCP port 23, %lu baud, TX GPIO%u, RX GPIO%u\n"
           "uptime: %lu s\n",
           BOARD_NAME, PIN_ICSPCLK, PIN_ICSPDAT, PIN_MCLR,
           static_cast<unsigned long>(settings.baud), PIN_UART_TX,
           PIN_UART_RX, static_cast<unsigned long>(millis() / 1000));
  server.send(200, "text/plain", text);
}

void handleId() {
  if (!authorised()) return;
  pic_device_t device;
  pinsBegin();
  const pic_status_t status = pic_identify(&hal, &device);
  pinsEnd();
  String text = describe(device);
  if (status != PIC_OK) text += String("error: ") + pic_status_text(status) + "\n";
  sendResult(status, text);
}

void handleErase() {
  if (!authorised()) return;
  pic_device_t device;
  pinsBegin();
  const pic_status_t status = pic_erase(&hal, &device);
  pinsEnd();
  String text = describe(device);
  text += status == PIC_OK ? String("erased\n")
                           : String("error: ") + pic_status_text(status) + "\n";
  sendResult(status, text);
}

void handleReset() {
  if (!authorised()) return;
  pic_reset(&hal);
  server.send(200, "text/plain", "PIC restarted\n");
}

void handleBaud() {
  if (!authorised()) return;
  const long rate = server.arg("rate").toInt();
  if (rate < 300 || rate > 1000000) {
    server.send(400, "text/plain", "rate must be 300 to 1000000\n");
    return;
  }
  settings.baud = static_cast<uint32_t>(rate);
  EEPROM.put(0, settings);
  EEPROM.commit();
  Serial.flush();
  Serial.begin(settings.baud);
  Serial.swap();  // begin() puts the port back on the USB adapter's pins.
  server.send(200, "text/plain",
              String("serial bridge now ") + rate + " baud\n");
}

// The HEX file arrives in pieces and is read as it comes.
void handleFlashUpload() {
  HTTPUpload& upload = server.upload();
  if (upload.status == UPLOAD_FILE_START) {
    uploadAllowed = server.authenticate(HTTP_USER, PROGRAMMER_PASSWORD);
    pic_image_init(&image);
  } else if (upload.status == UPLOAD_FILE_WRITE && uploadAllowed) {
    pic_image_feed(&image, reinterpret_cast<const char*>(upload.buf),
                   upload.currentSize);
  }
}

void handleFlash() {
  if (!authorised()) return;
  const bool allowed = uploadAllowed;
  uploadAllowed = false;
  if (!allowed) {
    server.send(400, "text/plain", "send the HEX file as form field \"hex\"\n");
    return;
  }
  if (!pic_image_finish(&image)) {
    char text[160];
    snprintf(text, sizeof(text), "error: HEX file line %lu: %s\n",
             static_cast<unsigned long>(image.error_line), image.error);
    server.send(400, "text/plain", text);
    return;
  }
  pic_device_t device;
  pic_result_t result;
  const uint32_t startedAt = millis();
  pinsBegin();
  const pic_status_t status = pic_program(&hal, &image, &device, &result);
  pinsEnd();

  String text = describe(device);
  char line[200];
  snprintf(line, sizeof(line),
           "HEX file: %u program words (highest %04Xh), %u EEPROM bytes, "
           "%s configuration words\n",
           image.program_words, image.program_highest, image.eeprom_bytes,
           image.config_present == 3 ? "both"
               : image.config_present == 0 ? "no" : "one of the");
  text += line;
  if (result.lvp_kept_on) {
    text += "note: the file turns low-voltage programming off; it was left "
            "on, or this programmer could not be used again\n";
  }
  if (status == PIC_OK) {
    snprintf(line, sizeof(line),
             "programmed and verified in %lu ms; the PIC is running\n",
             static_cast<unsigned long>(millis() - startedAt));
  } else if (status >= PIC_VERIFY_PROGRAM) {
    snprintf(line, sizeof(line),
             "error: %s at %04Xh: wrote %04Xh, read %04Xh\n",
             pic_status_text(status), result.address, result.expected,
             result.actual);
  } else {
    snprintf(line, sizeof(line), "error: %s\n", pic_status_text(status));
  }
  text += line;
  sendResult(status, text);
}

void httpBegin() {
  server.on("/", HTTP_GET, handleRoot);
  server.on("/id", HTTP_GET, handleId);
  server.on("/erase", HTTP_POST, handleErase);
  server.on("/reset", HTTP_POST, handleReset);
  server.on("/baud", HTTP_POST, handleBaud);
  server.on("/flash", HTTP_POST, handleFlash, handleFlashUpload);
  updater.setup(&server, "/update", HTTP_USER, PROGRAMMER_PASSWORD);
  server.begin();
}

}  // namespace

void setup() {
  // Nothing is driven towards the PIC until asked.
  pinMode(PIN_MCLR, INPUT);
  pinMode(PIN_ICSPCLK, INPUT);
  pinMode(PIN_ICSPDAT, INPUT);
  digitalWrite(PIN_BUSY_LED, !BUSY_LED_ON);
  pinMode(PIN_BUSY_LED, OUTPUT);

  Serial.begin(115200);
  Serial.printf("\nrc-link PIC programmer on %s, MAC %s\n", BOARD_NAME,
                WiFi.macAddress().c_str());

  EEPROM.begin(sizeof(Settings));
  Settings stored;
  EEPROM.get(0, stored);
  if (stored.magic == SETTINGS_MAGIC && stored.baud >= 300 &&
      stored.baud <= 1000000) {
    settings = stored;
  }

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.hostname(HOSTNAME);
  WiFi.setAutoReconnect(true);
  WiFi.begin(PROGRAMMER_WIFI_SSID, PROGRAMMER_WIFI_PASSWORD);
}

void loop() {
  if (!bridgeRunning) {
    // Still on the USB serial port: say how joining is going.
    static uint32_t lastReportAt = 0;
    if (WiFi.status() == WL_CONNECTED) {
      Serial.printf("Wi-Fi joined: http://%s/ or http://%s.local/\n",
                    WiFi.localIP().toString().c_str(), HOSTNAME);
      Serial.printf("The serial port now moves to the PIC at %lu baud.\n",
                    static_cast<unsigned long>(settings.baud));
      MDNS.begin(HOSTNAME);
      MDNS.addService("http", "tcp", 80);
      httpBegin();
      bridgeBegin();
    } else if (millis() - lastReportAt >= 5000) {
      lastReportAt = millis();
      Serial.printf("Joining Wi-Fi... (status %d)\n", WiFi.status());
    }
    return;
  }
  server.handleClient();
  MDNS.update();
  bridgePoll();
  busyLedPoll();
}
