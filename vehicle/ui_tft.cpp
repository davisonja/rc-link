// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "ui_tft.h"

#include <Arduino.h>
#include <TFT_eSPI.h>
#include <WiFi.h>

#include "link_espnow.h"
#include "board_cyd.h"
#include "profile_batmobile.h"
#include "rclink_drive.h"
#include "rclink_spi.h"

namespace {

constexpr uint32_t DISPLAY_INTERVAL_MS = 100;

TFT_eSPI tft;
uint32_t lastDrawAt = 0;
uint32_t rateWindowAt = 0;
uint32_t rateWindowCommands = 0;
uint32_t commandsPerSecond = 0;
uint8_t lastStatusState = 0xff;
char lastLines[8][80];

struct Label {
  uint32_t mask;
  const char* xbox;
  const char* ds4;
};

// Position-named bits with the names printed on each kind of pad.
const Label BUTTON_LABELS[] = {
    {RCLINK_BTN_A, "A", "CROSS"},
    {RCLINK_BTN_B, "B", "CIRCLE"},
    {RCLINK_BTN_X, "X", "SQUARE"},
    {RCLINK_BTN_Y, "Y", "TRI"},
    {RCLINK_BTN_SHOULDER_L, "LB", "L1"},
    {RCLINK_BTN_SHOULDER_R, "RB", "R1"},
    {RCLINK_BTN_THUMB_L, "L3", "L3"},
    {RCLINK_BTN_THUMB_R, "R3", "R3"},
};
const Label DPAD_LABELS[] = {
    {RCLINK_DPAD_UP, "DU", "DU"},
    {RCLINK_DPAD_DOWN, "DD", "DD"},
    {RCLINK_DPAD_LEFT, "DL", "DL"},
    {RCLINK_DPAD_RIGHT, "DR", "DR"},
};
const Label MISC_LABELS[] = {
    {RCLINK_MISC_SYSTEM, "XBOX", "PS"},
    {RCLINK_MISC_SELECT, "VIEW", "SHARE"},
    {RCLINK_MISC_START, "MENU", "OPT"},
    {RCLINK_MISC_CAPTURE, "SHARE", "TPAD"},
};

void appendToken(char* output, size_t outputSize, const char* token) {
  const size_t used = strlen(output);
  if (used >= outputSize - 1) return;
  snprintf(output + used, outputSize - used, "%s%s", used == 0 ? "" : " ", token);
}

template <size_t N>
void appendLabels(char* output, size_t outputSize, const Label (&labels)[N],
                  uint32_t bits, bool ds4) {
  for (const Label& label : labels) {
    if (bits & label.mask) {
      appendToken(output, outputSize, ds4 ? label.ds4 : label.xbox);
    }
  }
}

void drawLine(uint8_t index, const char* text, int16_t y, int16_t height,
              uint8_t font, uint16_t color) {
  char* previous = lastLines[index];
  if (strcmp(text, previous) == 0) return;
  tft.fillRect(0, y, 320, height, TFT_BLACK);
  tft.setTextColor(color, TFT_BLACK);
  tft.setTextFont(font);
  tft.drawString(text, 0, y);
  snprintf(previous, sizeof(lastLines[0]), "%s", text);
}

const char* padName(const rclink_input_packet_t& input) {
  if (input.source == RCLINK_SPI_SOURCE_NONE) return "no pad";
  const bool wired = input.source == RCLINK_SPI_SOURCE_WIRED;
  if (input.pad_type == RCLINK_PAD_TYPE_DS4) return wired ? "DS4 usb" : "DS4 bt";
  return wired ? "XInput usb" : "Xbox bt";
}

void formatRssi(char* output, size_t size, int8_t rssi) {
  if (rssi == RCLINK_RSSI_UNKNOWN) {
    snprintf(output, size, "--");
  } else {
    snprintf(output, size, "%d", rssi);
  }
}

// Shown in place of the status display during a channel sweep and for a few
// seconds after it: what this end measured on each channel.
void drawSweep(const LinkView& view) {
  tft.setTextPadding(320);
  tft.setTextFont(4);
  tft.setTextColor(TFT_WHITE, TFT_PURPLE);
  tft.drawString(view.sweepActive ? " CHANNEL SWEEP" : " SWEEP RESULTS", 0, 4);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  char line[64];
  if (view.sweepActive) {
    snprintf(line, sizeof(line), "On channel %u - neutral", view.channel);
  } else {
    snprintf(line, sizeof(line), "Now on channel %u", view.channel);
  }
  tft.drawString(line, 8, 44);
  tft.setTextFont(2);
  tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  tft.drawString("  ch    heard   missing   longest gap    dBm", 8, 84);
  tft.setTextColor(TFT_CYAN, TFT_BLACK);
  for (uint8_t i = 0; i < RCLINK_SURVEY_MAX_CHANNELS; ++i) {
    if (i >= view.surveyCount) {
      line[0] = '\0';
    } else if (!view.survey[i].contact) {
      snprintf(line, sizeof(line), "  %2u    no contact", view.survey[i].channel);
    } else {
      char rssi[8];
      formatRssi(rssi, sizeof(rssi), view.survey[i].rssi);
      snprintf(line, sizeof(line), "  %2u    %5u    %5u       %5u ms     %s",
               view.survey[i].channel, view.survey[i].received,
               view.survey[i].missing, view.survey[i].max_interval_ms, rssi);
    }
    tft.drawString(line, 8, 106 + i * 20);
  }
  tft.setTextColor(TFT_DARKGREY, TFT_BLACK);
  tft.drawString("The handset picks the channel from both ends' figures.", 8,
                 204);
  tft.setTextPadding(0);
}

void draw() {
  LinkView view;
  linkView(&view);
  static bool sweepScreen = false;
  const bool showSweep = view.sweepActive || view.sweepResultsFresh;
  if (showSweep != sweepScreen) {
    // Changing screens: clear, and make the status display repaint in full.
    sweepScreen = showSweep;
    tft.fillScreen(TFT_BLACK);
    if (showSweep) tft.fillRect(0, 0, 320, 36, TFT_PURPLE);
    lastStatusState = 0xff;
    memset(lastLines, 0, sizeof(lastLines));
  }
  if (showSweep) {
    drawSweep(view);
    return;
  }
  const uint32_t age = view.haveCommand ? view.nowMs - view.lastCommandAt : 0;
  const bool linkAlive = view.haveCommand && age <= PROFILE_LINK_TIMEOUT_MS;
  const bool inputConnected = linkAlive &&
      (view.command.header.flags & RCLINK_COMMAND_INPUT_CONNECTED);

  const uint32_t windowLength = view.nowMs - rateWindowAt;
  if (windowLength >= 1000) {
    commandsPerSecond =
        ((view.receivedCommands - rateWindowCommands) * 1000UL) / windowLength;
    rateWindowCommands = view.receivedCommands;
    rateWindowAt = view.nowMs;
  }

  uint16_t statusColor = TFT_DARKGREY;
  const char* status = "WAITING FOR HANDSET";
  uint8_t statusState = 0;
  if (view.haveCommand && !linkAlive) {
    statusColor = TFT_RED;
    status = "LINK LOST - NEUTRAL";
    statusState = 1;
  } else if (linkAlive && !inputConnected) {
    statusColor = TFT_ORANGE;
    status = "RADIO OK - NO INPUT";
    statusState = 2;
  } else if (inputConnected &&
             view.drive.driveState == RCLINK_DRIVE_WAIT_NEUTRAL) {
    statusColor = TFT_BLUE;
    status = "RELEASE THE CONTROLS";
    statusState = 3;
  } else if (inputConnected) {
    statusColor = TFT_DARKGREEN;
    status = "HANDSET > " PROFILE_NAME;
    statusState = 4;
  }
  // The header is repainted only when the state changes, and each line below
  // only when its text changes.
  if (statusState != lastStatusState) {
    lastStatusState = statusState;
    tft.fillRect(0, 0, 320, 36, statusColor);
    tft.setTextColor(TFT_WHITE, statusColor);
    tft.setTextFont(4);
    tft.drawString(status, 8, 4);
  }

  char line[80];
  snprintf(line, sizeof(line), "Rx %lu %lu/s G%lu B%lu C%lu F%lu",
           static_cast<unsigned long>(view.receivedCommands),
           static_cast<unsigned long>(commandsPerSecond),
           static_cast<unsigned long>(view.receivedGaps),
           static_cast<unsigned long>(view.maxGapBurst),
           static_cast<unsigned long>(view.controlSkips),
           static_cast<unsigned long>(view.drive.failsafeEntries));
  drawLine(0, line, 38, 19, 2, TFT_LIGHTGREY);

  char vehicleRssi[8];
  char handsetRssi[8];
  formatRssi(vehicleRssi, sizeof(vehicleRssi), view.rssi);
  formatRssi(handsetRssi, sizeof(handsetRssi),
             view.haveHandsetStats && linkAlive
                 ? view.handsetStats.handset_rssi
                 : static_cast<int8_t>(RCLINK_RSSI_UNKNOWN));
  if (linkAlive) {
    const uint32_t expected = view.receivedCommands + view.receivedGaps;
    const uint32_t lossTenths = expected == 0 ? 0 : static_cast<uint32_t>(
        (static_cast<uint64_t>(view.receivedGaps) * 1000ULL) / expected);
    char rtt[16] = "--/--";
    if (view.haveHandsetStats && view.handsetStats.radio_rtt_ms != 0xffff &&
        view.handsetStats.applied_age_ms != 0xffff) {
      snprintf(rtt, sizeof(rtt), "%u/%u", view.handsetStats.radio_rtt_ms,
               view.handsetStats.applied_age_ms);
    }
    snprintf(line, sizeof(line), "Loss %lu.%lu%%  RTT/age %s ms  dBm %s/%s",
             static_cast<unsigned long>(lossTenths / 10),
             static_cast<unsigned long>(lossTenths % 10), rtt, vehicleRssi,
             handsetRssi);
  } else if (view.haveCommand) {
    snprintf(line, sizeof(line), "Last command %lu ms ago",
             static_cast<unsigned long>(age));
  } else {
    snprintf(line, sizeof(line), "No command yet");
  }
  drawLine(1, line, 58, 19, 2, TFT_LIGHTGREY);

  // What the vehicle acts on.
  int16_t channel[RCLINK_CHANNELS] = {};
  if (inputConnected) memcpy(channel, view.command.channel, sizeof(channel));
  snprintf(line, sizeof(line), "STEER  %5d", channel[RCLINK_CH_STEERING]);
  drawLine(2, line, 80, 30, 4, TFT_CYAN);
  snprintf(line, sizeof(line), "FWD %4d   BRK %4d", channel[RCLINK_CH_FORWARD],
           channel[RCLINK_CH_BRAKE]);
  drawLine(3, line, 112, 30, 4, TFT_CYAN);

  const uint16_t pulse = view.drive.pulseUs;
  static const char* const DRIVE_STATES[] = {"ARMING", "NO CMD", "RELEASE", ""};
  const char* escState = view.drive.driveState != RCLINK_DRIVE_ACTIVE
      ? DRIVE_STATES[view.drive.driveState & 3]
      : pulse > PROFILE_DRIVE.esc_neutral_us ? "FWD"
      : pulse < PROFILE_DRIVE.esc_neutral_us ? "BRK/REV" : "NEUTRAL";
  snprintf(line, sizeof(line), "ESC %4u us  %s", pulse, escState);
  drawLine(4, line, 146, 19, 2, TFT_YELLOW);

  // What the pad itself is doing: display only.
  const bool showPad = inputConnected && view.haveInput;
  if (showPad) {
    const rclink_pad_state_t& pad = view.input.pad;
    snprintf(line, sizeof(line), "%s  L %d,%d  R %d,%d  LT %u RT %u",
             padName(view.input), pad.axis_x, pad.axis_y, pad.axis_rx,
             pad.axis_ry, pad.brake, pad.throttle);
  } else {
    snprintf(line, sizeof(line), "Pad: --");
  }
  drawLine(5, line, 168, 19, 2, TFT_LIGHTGREY);

  char buttons[80] = "";
  if (showPad) {
    const bool ds4 = view.input.pad_type == RCLINK_PAD_TYPE_DS4;
    appendLabels(buttons, sizeof(buttons), BUTTON_LABELS,
                 view.input.pad.buttons, ds4);
    appendLabels(buttons, sizeof(buttons), DPAD_LABELS, view.input.pad.dpad,
                 ds4);
    appendLabels(buttons, sizeof(buttons), MISC_LABELS,
                 view.input.pad.misc_buttons, ds4);
  }
  snprintf(line, sizeof(line), "Buttons: %s", buttons[0] ? buttons : "-");
  drawLine(6, line, 188, 19, 2, TFT_LIGHTGREY);

  char battery[16] = "--";
  if (showPad && view.input.battery != 255) {
    // Truncates on purpose (96% shows 95%): under-reading is the safe side.
    snprintf(battery, sizeof(battery), "%u%%",
             (view.input.battery * 100u) / 254u);
  }
  const uint8_t* peer = linkPeerAddress();
  snprintf(line, sizeof(line),
           "PAD BAT %s  CH %u  PEER %02X:%02X:%02X:%02X:%02X:%02X  %s",
           battery, linkChannel(), peer[0], peer[1], peer[2], peer[3], peer[4],
           peer[5], BOARD_NAME);
  drawLine(7, line, 222, 18, 1, TFT_DARKGREY);
}

}  // namespace

void uiBegin() {
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, TFT_BACKLIGHT_ON);
  tft.init();
  tft.setRotation(3);  // Landscape, connectors at the top.
  tft.setTextDatum(TL_DATUM);
  tft.fillScreen(TFT_BLACK);
  tft.setTextColor(TFT_YELLOW, TFT_BLACK);
  tft.setTextFont(4);
  tft.drawString("Starting...", 8, 8);
}

void uiError(const char* message) {
  tft.setTextColor(TFT_RED, TFT_BLACK);
  tft.setTextFont(4);
  tft.drawString(message, 8, 44);
}

void uiNotice(const char* heading, const char* line1, const char* line2,
              const char* line3) {
  tft.fillScreen(TFT_BLACK);
  tft.fillRect(0, 0, 320, 36, TFT_PURPLE);
  tft.setTextColor(TFT_WHITE, TFT_PURPLE);
  tft.setTextFont(4);
  tft.drawString(heading, 8, 4);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.drawString(line1, 8, 56);
  tft.drawString(line2, 8, 96);
  tft.setTextFont(2);
  tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  tft.drawString(line3, 8, 150);
  // Force a full repaint if the status display ever comes back.
  lastStatusState = 0xff;
  memset(lastLines, 0, sizeof(lastLines));
}

void uiNoticeProgress(const char* text, unsigned permille) {
  constexpr int16_t x = 8, y = 196, width = 304, height = 22;
  if (permille > 1000) permille = 1000;
  const int16_t filled = static_cast<int16_t>((width - 4) * permille / 1000);
  tft.drawRect(x, y, width, height, TFT_WHITE);
  tft.fillRect(x + 2, y + 2, filled, height - 4, TFT_GREEN);
  tft.fillRect(x + 2 + filled, y + 2, width - 4 - filled, height - 4, TFT_BLACK);
  tft.setTextFont(2);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextPadding(width);
  tft.drawString(text, x, y - 20);
  tft.setTextPadding(0);
}

void uiUpdate() {
  const uint32_t now = millis();
  if (now - lastDrawAt < DISPLAY_INTERVAL_MS) return;
  lastDrawAt = now;
  draw();
}
