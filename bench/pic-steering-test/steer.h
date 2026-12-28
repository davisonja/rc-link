// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Moves the steering to full left, straight or full right, and keeps it there.
//
// The stock steering unit has contacts that tell five zones apart (see
// steer_decode). They do not tell "straight ahead" from "unplugged", and the
// motor may be wired either way round, so nothing moves on request until
// steer_learn has seen the contacts change on both sides of straight.
//
// Plain C with no hardware dependencies: tested on the host (test/run.sh).
#ifndef STEER_H
#define STEER_H

#include <stdbool.h>
#include <stdint.h>

enum {
    STEER_FULL_LEFT = 0,
    STEER_PART_LEFT = 1,
    STEER_STRAIGHT = 2,
    STEER_PART_RIGHT = 3,
    STEER_FULL_RIGHT = 4,
    STEER_INVALID = 5,              // a combination the contacts cannot make
};

typedef enum {
    STEER_OFF = 0,                  // driver disabled, motor free
    STEER_BRAKE,
    STEER_DRIVE_A,                  // AIN1 high
    STEER_DRIVE_B,                  // AIN2 high
} steer_drive_t;

typedef enum {
    STEER_NOTHING = 0,
    STEER_DONE,                     // where it was sent, or learning finished
    STEER_MISSED,                   // could not stop there; it is near
    STEER_STOPPED,                  // by request
    STEER_NOT_LEARNED,              // steer_learn has to come first
    // Faults. The motor is off, and steer_learn is needed again.
    STEER_NO_CHANGE,                // learning: the contacts never changed
    STEER_TIMEOUT,                  // a move took too long
    STEER_WRONG_WAY,
    STEER_BAD_SENSOR,
} steer_event_t;

typedef struct {
    // Settings.
    uint16_t learn_ms;              // longest first nudge, each way
    uint16_t move_ms;               // no progress for this long: back off
    uint8_t base;                   // usual motor power, percent
    // Motor power to use with the result of steer_tick, percent.
    uint8_t power;
    // For display.
    uint8_t peak;                   // the most power the last move used
    uint8_t backed;                 // and how often it had to back off
    uint8_t zone;                   // steady reading
    bool learned;
    bool a_is_left;
    uint8_t target;
    uint16_t took_ms;               // the last move
    uint16_t straight_ms;           // time to cross straight, when learning
    // Internal.
    uint8_t state, plan, step, tries, from, last, same, bad;
    uint8_t held, knocks, best, over, run;
    bool going_left, swapped, eased;
    uint16_t ms, count, ran, stuck, astray, calm;
    steer_drive_t drive;
    steer_event_t event;
} steer_t;

// Which zone the joined wires mean.
uint8_t steer_decode(bool green_grey, bool green_blue, bool orange_grey,
                     bool orange_blue, bool green_orange);

void steer_init(steer_t* s, uint16_t learn_ms, uint16_t move_ms);
void steer_learn(steer_t* s);
void steer_go(steer_t* s, uint8_t zone);  // full left, straight, full right
void steer_exercise(steer_t* s);    // end to end five times, then straight
void steer_stop(steer_t* s);        // and stop holding the place
bool steer_busy(const steer_t* s);

// Call every millisecond with the present reading.
steer_drive_t steer_tick(steer_t* s, uint8_t reading);

// What happened since the last call.
steer_event_t steer_event(steer_t* s);

#endif
