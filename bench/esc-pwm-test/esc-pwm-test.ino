// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <Arduino.h>
#include <TFT_eSPI.h>

#include "esc_pwm.h"

// M0 bench driver for the X60: neutral from boot, then serial commands (see
// README.md) set widths, run ramps and the neutral-dwell test, and stop the
// pulses for the signal-loss checks. BOOT always forces neutral.
constexpr uint8_t ESC_SIGNAL_PIN = 22;  // CN1: GND / IO22 / IO27 / 3.3V.
constexpr uint8_t ESC_LEDC_CHANNEL = 0;
constexpr uint8_t BOOT_BUTTON_PIN = 0;  // Active low, board pull-up.
constexpr uint32_t DEBOUNCE_MS = 40;
constexpr uint32_t ARM_HOLD_MS = 3000;  // Neutral before any input is honoured.
constexpr uint32_t SEGMENT_STEP_MS = 20;  // One update per PWM frame.

// ESC output feedback for timing the signal-loss cut-out: one X60 motor lead
// -> 10k -> IO27, 6.8k from IO27 to GND (7.4 V -> 3.0 V). The X60 drives at
// 1 kHz, so a pulsing output gives ~2000 edges/s.
constexpr uint8_t ESC_FEEDBACK_PIN = 27;  // CN1 yellow.
constexpr uint16_t CUTOUT_TEST_US = 1700;
constexpr uint32_t CUTOUT_REARM_MS = 2500;  // Neutral: re-arm + chirp.
constexpr uint32_t CUTOUT_DRIVE_MS = 1000;
constexpr uint32_t CUTOUT_GAP_US = 10000;   // 10 missing drive periods = off.
constexpr uint32_t CUTOUT_TIMEOUT_MS = 3000;
constexpr uint32_t MIN_PULSING_EDGES = 100;  // In the 200 ms before the stop.

volatile uint32_t feedbackEdges = 0;
volatile uint32_t lastFeedbackEdgeUs = 0;

void IRAM_ATTR onFeedbackEdge() {
  ++feedbackEdges;
  lastFeedbackEdgeUs = micros();
}

// Dwell test: forward, brake, neutral for the dwell under test, then a second
// below-neutral push that F/B/R should turn into reverse.
constexpr uint16_t DWELL_FORWARD_US = 1700;
constexpr uint32_t DWELL_FORWARD_MS = 1000;
constexpr uint16_t DWELL_BRAKE_US = 1300;
constexpr uint32_t DWELL_BRAKE_MS = 500;
constexpr uint16_t DWELL_REVERSE_US = 1300;
constexpr uint32_t DWELL_REVERSE_MS = 1500;

// A queued run of linear segments; a hold is a segment with startUs == endUs.
struct Segment {
  uint16_t startUs;
  uint16_t endUs;
  uint32_t durationMs;
  const char* label;
};

constexpr size_t MAX_SEGMENTS = 8;
Segment segments[MAX_SEGMENTS];
size_t segmentCount = 0;
size_t segmentIndex = 0;
uint32_t segmentStartedAt = 0;
uint32_t lastSegmentStepAt = 0;
bool sequenceRunning = false;
const char* sequenceName = "";

TFT_eSPI tft;
uint32_t bootAt = 0;
bool armHold = true;
bool lastButtonDown = false;
uint32_t buttonChangedAt = 0;
char lineBuffer[48];
size_t lineLength = 0;
String lastCommand = "-";
String statusNote = "Holding neutral for arming...";
bool displayDirty = true;
uint16_t displayedUs = 0;
uint32_t lastDisplayAt = 0;

const char* outputName(esc_pwm::Output output) {
  switch (output) {
    case esc_pwm::Output::FLOATING:
      return "OFF (floating)";
    case esc_pwm::Output::HELD_LOW:
      return "HELD LOW";
    case esc_pwm::Output::HELD_HIGH:
      return "HELD HIGH";
    default:
      return "PULSES";
  }
}

void drawDisplay() {
  const uint16_t us = esc_pwm::pulseUs();
  const bool pulsing = esc_pwm::output() == esc_pwm::Output::PULSES;
  const char* label = !pulsing ? outputName(esc_pwm::output())
                      : us == esc_pwm::NEUTRAL_US ? "NEUTRAL"
                      : us < esc_pwm::NEUTRAL_US  ? "BRAKE / REV"
                                                  : "FORWARD";
  const uint16_t color = !pulsing                      ? TFT_RED
                         : us == esc_pwm::NEUTRAL_US   ? TFT_GREEN
                         : us < esc_pwm::NEUTRAL_US    ? TFT_ORANGE
                                                       : TFT_CYAN;

  tft.fillScreen(TFT_BLACK);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextFont(4);
  tft.drawString("ESC PWM TEST  IO22  50 Hz", 8, 4);

  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(color, TFT_BLACK);
  tft.setTextFont(7);
  tft.drawString(pulsing ? String(us) : String("----"), 160, 90);
  tft.setTextFont(4);
  tft.drawString(pulsing ? String("us  ") + label : String(label), 160, 145);

  tft.setTextDatum(TL_DATUM);
  tft.setTextFont(2);
  tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  tft.drawString(String("Last: ") + lastCommand, 8, 180);
  tft.setTextColor(TFT_YELLOW, TFT_BLACK);
  tft.drawString(sequenceRunning ? String("Running: ") + sequenceName
                                 : statusNote,
                 8, 200);
  tft.setTextColor(TFT_DARKGREY, TFT_BLACK);
  tft.drawString("BOOT = neutral   'help' on serial 115200", 8, 222);

  displayedUs = us;
  displayDirty = false;
  lastDisplayAt = millis();
}

void setPulseLogged(int32_t us) {
  esc_pwm::setPulseUs(us);
  Serial.printf("pulse %u us\n", esc_pwm::pulseUs());
  displayDirty = true;
}

void cancelSequence(const char* why) {
  if (!sequenceRunning) return;
  sequenceRunning = false;
  Serial.printf("sequence '%s' cancelled (%s)\n", sequenceName, why);
}

void forceNeutral(const char* why) {
  cancelSequence(why);
  esc_pwm::neutral();
  Serial.printf("NEUTRAL (%s)\n", why);
  displayDirty = true;
}

void startSequence(const char* name) {
  sequenceName = name;
  segmentIndex = 0;
  segmentStartedAt = millis();
  lastSegmentStepAt = 0;
  sequenceRunning = segmentCount > 0;
  Serial.printf("sequence '%s' start\n", name);
  if (sequenceRunning) {
    const Segment& s = segments[0];
    esc_pwm::setPulseUs(s.startUs);
    Serial.printf("  %s: %u -> %u us over %lu ms\n", s.label, s.startUs,
                  s.endUs, static_cast<unsigned long>(s.durationMs));
  }
  displayDirty = true;
}

void addSegment(uint16_t startUs, uint16_t endUs, uint32_t durationMs,
                const char* label) {
  if (segmentCount >= MAX_SEGMENTS) return;
  segments[segmentCount++] = {esc_pwm::clampUs(startUs),
                              esc_pwm::clampUs(endUs), durationMs, label};
}

void runSequence() {
  if (!sequenceRunning) return;
  const uint32_t now = millis();
  const Segment& s = segments[segmentIndex];
  const uint32_t elapsed = now - segmentStartedAt;

  if (elapsed >= s.durationMs) {
    esc_pwm::setPulseUs(s.endUs);
    if (++segmentIndex >= segmentCount) {
      sequenceRunning = false;
      Serial.printf("sequence '%s' done, holding %u us\n", sequenceName,
                    esc_pwm::pulseUs());
      displayDirty = true;
      return;
    }
    segmentStartedAt = now;
    const Segment& next = segments[segmentIndex];
    esc_pwm::setPulseUs(next.startUs);
    Serial.printf("  %s: %u -> %u us over %lu ms\n", next.label, next.startUs,
                  next.endUs, static_cast<unsigned long>(next.durationMs));
    displayDirty = true;
    return;
  }

  if (s.startUs != s.endUs && now - lastSegmentStepAt >= SEGMENT_STEP_MS) {
    lastSegmentStepAt = now;
    const int32_t span = static_cast<int32_t>(s.endUs) - s.startUs;
    esc_pwm::setPulseUs(s.startUs + span * static_cast<int32_t>(elapsed) /
                                        static_cast<int32_t>(s.durationMs));
  }
}

uint32_t edgesSince(uint32_t startCount) { return feedbackEdges - startCount; }

bool bootPressed() { return digitalRead(BOOT_BUTTON_PIN) == LOW; }

// Waits, but gives up (returning false) if BOOT is pressed.
bool waitMs(uint32_t ms) {
  const uint32_t start = millis();
  while (millis() - start < ms) {
    if (bootPressed()) return false;
    delay(1);
  }
  return true;
}

void measureFeedback() {
  const uint32_t start = feedbackEdges;
  delay(500);
  Serial.printf("feedback: %lu edges in 500 ms (~%lu/s; pulsing at 1 kHz = ~2000/s)\n",
                static_cast<unsigned long>(edgesSince(start)),
                static_cast<unsigned long>(edgesSince(start) * 2));
}

// Re-arm at neutral, drive CUTOUT_TEST_US, confirm the output is pulsing, stop
// the input pulses the given way, and time how long the ESC output keeps going.
void runCutout(esc_pwm::Output how) {
  Serial.printf("cutout (%s): neutral %lu ms to (re-)arm...\n", outputName(how),
                static_cast<unsigned long>(CUTOUT_REARM_MS));
  esc_pwm::neutral();
  bool ok = waitMs(CUTOUT_REARM_MS);
  if (ok) {
    esc_pwm::setPulseUs(CUTOUT_TEST_US);
    ok = waitMs(CUTOUT_DRIVE_MS - 200);
  }
  const uint32_t before = feedbackEdges;
  if (ok) ok = waitMs(200);
  if (!ok) {
    forceNeutral("BOOT during cutout");
    return;
  }

  const uint32_t pulsingEdges = edgesSince(before);
  if (pulsingEdges < MIN_PULSING_EDGES) {
    esc_pwm::neutral();
    Serial.printf("cutout: only %lu edges in 200 ms at %u us; output not seen "
                  "(check the divider / try the other motor lead)\n",
                  static_cast<unsigned long>(pulsingEdges), CUTOUT_TEST_US);
    displayDirty = true;
    return;
  }

  const uint32_t stoppedAtMs = millis();
  const uint32_t stoppedAt = micros();
  esc_pwm::stopPulses(how);

  int32_t cutUs = 0;
  bool cut = false;
  while (millis() - stoppedAtMs < CUTOUT_TIMEOUT_MS) {
    const uint32_t now = micros();
    const uint32_t lastEdge = lastFeedbackEdgeUs;
    if (now - lastEdge >= CUTOUT_GAP_US) {
      cutUs = static_cast<int32_t>(lastEdge - stoppedAt);
      cut = true;
      break;
    }
    if (bootPressed()) break;
    delay(1);
  }

  esc_pwm::neutral();
  displayDirty = true;
  if (cut) {
    // Negative means the last edge came before the stop: already off.
    Serial.printf("cutout (%s): output stopped %.1f ms after the input "
                  "pulses stopped (last edge)\n",
                  outputName(how), cutUs / 1000.0f);
  } else {
    Serial.printf("cutout (%s): output still pulsing after %lu ms, or BOOT "
                  "pressed; back at neutral\n",
                  outputName(how),
                  static_cast<unsigned long>(CUTOUT_TIMEOUT_MS));
  }
}

void printHelp() {
  Serial.println(
      "Commands (one per line):\n"
      "  <us>              set pulse width, clamped 1000-2000 (e.g. 1530)\n"
      "  n                 neutral (1500); BOOT button does the same\n"
      "  +<us> / -<us>     nudge from the current width (e.g. +10)\n"
      "  ramp <a> <b> <ms> linear ramp a->b, then hold b\n"
      "  dwell <ms>        fwd 1700 1s > brake 1300 0.5s > neutral <ms> >\n"
      "                    1300 1.5s (reverse if dwell was long enough) > 1500\n"
      "  off | low | high  stop pulses: floating / held LOW / held HIGH\n"
      "  fb                count ESC-output edges on IO27 for 500 ms\n"
      "  cutout <off|low|high>  re-arm, drive 1700, stop pulses that way,\n"
      "                    report ms until the ESC output stops\n"
      "  ?                 status\n"
      "Any new command cancels a running ramp/dwell.");
}

void printStatus() {
  Serial.printf("output %s, pulse %u us, %s\n", outputName(esc_pwm::output()),
                esc_pwm::pulseUs(),
                sequenceRunning ? sequenceName : "no sequence");
}

void handleCommand(String line) {
  line.trim();
  if (line.isEmpty()) return;
  lastCommand = line;
  displayDirty = true;

  if (armHold) {
    Serial.println("still holding neutral for arming; try again shortly");
    return;
  }

  String lower = line;
  lower.toLowerCase();
  cancelSequence("new command");

  if (lower == "help" || lower == "h") {
    printHelp();
  } else if (lower == "?") {
    printStatus();
  } else if (lower == "n" || lower == "neutral") {
    forceNeutral("command");
  } else if (lower == "off") {
    esc_pwm::stopPulses(esc_pwm::Output::FLOATING);
    Serial.println("pulses OFF, pin floating");
  } else if (lower == "low") {
    esc_pwm::stopPulses(esc_pwm::Output::HELD_LOW);
    Serial.println("pulses OFF, pin held LOW");
  } else if (lower == "high") {
    esc_pwm::stopPulses(esc_pwm::Output::HELD_HIGH);
    Serial.println("pulses OFF, pin held HIGH");
  } else if (lower == "fb") {
    measureFeedback();
  } else if (lower.startsWith("cutout")) {
    if (lower == "cutout off") {
      runCutout(esc_pwm::Output::FLOATING);
    } else if (lower == "cutout low") {
      runCutout(esc_pwm::Output::HELD_LOW);
    } else if (lower == "cutout high") {
      runCutout(esc_pwm::Output::HELD_HIGH);
    } else {
      Serial.println("usage: cutout <off|low|high>");
    }
  } else if (lower.startsWith("ramp")) {
    long a = 0, b = 0, ms = 0;
    if (sscanf(lower.c_str(), "ramp %ld %ld %ld", &a, &b, &ms) != 3 ||
        ms <= 0) {
      Serial.println("usage: ramp <from_us> <to_us> <ms>");
      return;
    }
    segmentCount = 0;
    addSegment(a, b, ms, "ramp");
    startSequence("ramp");
  } else if (lower.startsWith("dwell")) {
    long ms = -1;
    if (sscanf(lower.c_str(), "dwell %ld", &ms) != 1 || ms < 0) {
      Serial.println("usage: dwell <neutral_ms>");
      return;
    }
    segmentCount = 0;
    addSegment(DWELL_FORWARD_US, DWELL_FORWARD_US, DWELL_FORWARD_MS,
               "forward");
    addSegment(DWELL_BRAKE_US, DWELL_BRAKE_US, DWELL_BRAKE_MS, "brake");
    addSegment(esc_pwm::NEUTRAL_US, esc_pwm::NEUTRAL_US, ms, "neutral dwell");
    addSegment(DWELL_REVERSE_US, DWELL_REVERSE_US, DWELL_REVERSE_MS,
               "reverse?");
    addSegment(esc_pwm::NEUTRAL_US, esc_pwm::NEUTRAL_US, 0, "neutral");
    startSequence("dwell");
  } else if (line[0] == '+' || line[0] == '-') {
    setPulseLogged(esc_pwm::pulseUs() + line.toInt());
  } else if (isDigit(line[0])) {
    const long us = line.toInt();
    if (us < esc_pwm::MIN_US || us > esc_pwm::MAX_US) {
      Serial.printf("%ld us is outside 1000-2000; clamping\n", us);
    }
    setPulseLogged(us);
  } else {
    Serial.printf("unknown command '%s'; try 'help'\n", line.c_str());
  }
}

void readSerial() {
  while (Serial.available() > 0) {
    const char c = static_cast<char>(Serial.read());
    if (c == '\r' || c == '\n') {
      if (lineLength > 0) {
        lineBuffer[lineLength] = '\0';
        lineLength = 0;
        handleCommand(String(lineBuffer));
      }
    } else if (lineLength < sizeof(lineBuffer) - 1) {
      lineBuffer[lineLength++] = c;
    }
  }
}

void setup() {
  // Before anything else, so the first pulse is neutral.
  esc_pwm::begin(ESC_SIGNAL_PIN, ESC_LEDC_CHANNEL);
  bootAt = millis();

  Serial.begin(115200);
  pinMode(BOOT_BUTTON_PIN, INPUT_PULLUP);
  pinMode(ESC_FEEDBACK_PIN, INPUT);  // External 6.8k pull-down via the divider.
  attachInterrupt(ESC_FEEDBACK_PIN, onFeedbackEdge, CHANGE);
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, TFT_BACKLIGHT_ON);
  tft.init();
  tft.setRotation(1);
  drawDisplay();
  Serial.println("ESC PWM test: 1500 us neutral, holding for arming");
}

void loop() {
  const uint32_t now = millis();

  if (armHold && now - bootAt >= ARM_HOLD_MS) {
    armHold = false;
    statusNote = "Ready";
    displayDirty = true;
    Serial.println("ready; type 'help'");
  }

  const bool buttonDown = digitalRead(BOOT_BUTTON_PIN) == LOW;
  if (buttonDown != lastButtonDown && now - buttonChangedAt >= DEBOUNCE_MS) {
    buttonChangedAt = now;
    lastButtonDown = buttonDown;
    if (buttonDown) {
      lastCommand = "BOOT";
      forceNeutral("BOOT button");
    }
  }

  readSerial();
  runSequence();

  // A full redraw blocks for ~30-40 ms, which would stretch dwell and ramp
  // timing, so the screen only catches up once a sequence has finished.
  if (!sequenceRunning && (displayDirty || esc_pwm::pulseUs() != displayedUs)) {
    drawDisplay();
  }

  delay(2);
}
