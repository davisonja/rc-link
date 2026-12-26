// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <Arduino.h>

// Servo-style ESC signal on one LEDC channel. The command is the HIGH time
// only; the period stays fixed at 20 ms. Kept free of display/radio code so it
// lifts into the receiver and later the drive controller unchanged.
namespace esc_pwm {

constexpr uint16_t MIN_US = 1000;      // Full brake/reverse.
constexpr uint16_t NEUTRAL_US = 1500;  // Arms a car ESC; also the failsafe.
constexpr uint16_t MAX_US = 2000;      // Full forward.
constexpr uint32_t FREQUENCY_HZ = 50;
constexpr uint32_t PERIOD_US = 1000000 / FREQUENCY_HZ;
constexpr uint8_t RESOLUTION_BITS = 16;  // ~0.31 us per step at 50 Hz.

// What the pin is doing. Anything other than PULSES is a deliberate
// signal-loss test; setPulseUs() always returns to PULSES.
enum class Output : uint8_t { PULSES, FLOATING, HELD_LOW, HELD_HIGH };

static uint8_t g_pin = 0;
static uint8_t g_channel = 0;
static uint16_t g_pulseUs = NEUTRAL_US;
static Output g_output = Output::PULSES;

inline uint16_t clampUs(int32_t us) {
  if (us < MIN_US) return MIN_US;
  if (us > MAX_US) return MAX_US;
  return static_cast<uint16_t>(us);
}

inline void writeDuty() {
  const uint32_t duty =
      (static_cast<uint32_t>(g_pulseUs) << RESOLUTION_BITS) / PERIOD_US;
  ledcWrite(g_channel, duty);
}

inline void setPulseUs(int32_t us) {
  g_pulseUs = clampUs(us);
  writeDuty();
  if (g_output != Output::PULSES) {
    ledcAttachPin(g_pin, g_channel);
    g_output = Output::PULSES;
  }
}

inline uint16_t pulseUs() { return g_pulseUs; }
inline Output output() { return g_output; }

inline void neutral() { setPulseUs(NEUTRAL_US); }

// Stop the pulses: pin floating (unplugged lead), held LOW, or held HIGH (a
// crashed MCU can leave it stuck either way).
inline void stopPulses(Output how) {
  if (how == Output::PULSES) return;
  if (g_output == Output::PULSES) ledcDetachPin(g_pin);
  switch (how) {
    case Output::FLOATING:
      pinMode(g_pin, INPUT);
      break;
    case Output::HELD_LOW:
      pinMode(g_pin, OUTPUT);
      digitalWrite(g_pin, LOW);
      break;
    case Output::HELD_HIGH:
      pinMode(g_pin, OUTPUT);
      digitalWrite(g_pin, HIGH);
      break;
    default:
      break;
  }
  g_output = how;
}

// Call first thing in setup(): the duty is set before the pin is attached, so
// the first pulse out is already neutral.
inline void begin(uint8_t pin, uint8_t channel) {
  g_pin = pin;
  g_channel = channel;
  ledcSetup(channel, FREQUENCY_HZ, RESOLUTION_BITS);
  g_pulseUs = NEUTRAL_US;
  writeDuty();
  ledcAttachPin(pin, channel);
  g_output = Output::PULSES;
}

}  // namespace esc_pwm
