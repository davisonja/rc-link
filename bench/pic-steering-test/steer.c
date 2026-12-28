// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "steer.h"

enum { IDLE, NUDGE, PAUSE, MOVE, RUN_ON, BRAKE, SETTLE, BACK };
enum { PLAN_GO, PLAN_LEARN, PLAN_EXERCISE };

#define STEADY_MS 3                 // alike before a reading counts
#define BAD_MS 20                   // impossible for this long is a fault
#define ASTRAY_MS 30                // two zones the wrong way, likewise
#define ASTRAY_NEXT_MS 400          // one zone: may be stuck on its edge
#define BRAKE_MS 40
#define SETTLE_MS 100
#define TRIES 5
#define CLEAR_MS 10                 // in the zone this long: off its edge
#define NUDGES 4
#define NUDGED_MS 25                // likewise, for the first nudge
#define WIDEST_MS 150               // straight, for the run-on times
#define BACK_MS 60                  // away from what stopped it, for a run-up
#define BACK_TIMES 3
#define KNOCKED_MS 100              // out of place for this long: put it back
#define KNOCKS 5                    // in a row, before giving up
#define CALM_MS 2000                // in place for this long ends the row
#define PUSH_AFTER_MS 120           // no progress for this long: push harder
#define PUSH_STEP_MS 4              // for each extra percent
#define STUCK_FULL_MS 1000          // stands for full power at once
#define LEARN_RUN_ON_MS 40

// A move ends some way past the contact's edge: the steering eases back a
// little when the motor lets go, and stopping on the edge would lose it.
// The time to cross straight is the unit, as it allows for the speed.
static uint16_t full_run_on_ms(const steer_t* s) {
    if (s->plan == PLAN_LEARN && s->target != STEER_STRAIGHT) {
        return LEARN_RUN_ON_MS;
    }
    return s->straight_ms / 2;  // The middle of straight, or just into full.
}

uint8_t steer_decode(bool green_grey, bool green_blue, bool orange_grey,
                     bool orange_blue, bool green_orange) {
    if (green_orange) return STEER_INVALID;
    if (green_grey && !green_blue && !orange_grey) {
        return orange_blue ? STEER_FULL_LEFT : STEER_PART_LEFT;
    }
    if (green_blue && !green_grey && !orange_blue) {
        return orange_grey ? STEER_FULL_RIGHT : STEER_PART_RIGHT;
    }
    if (!green_grey && !green_blue && !orange_grey && !orange_blue) {
        return STEER_STRAIGHT;
    }
    return STEER_INVALID;
}

static void finish(steer_t* s, steer_event_t event) {
    s->state = IDLE;
    s->drive = STEER_OFF;
    s->event = event;
    s->count = 0;
    s->calm = 0;
    if (event != STEER_DONE) s->held = STEER_INVALID;
    if (event >= STEER_NO_CHANGE) s->learned = false;
}

static void enter(steer_t* s, uint8_t state, steer_drive_t drive) {
    s->state = state;
    s->drive = drive;
    s->count = 0;
}

// The steering has a stiff spot at each edge of straight, probably a notch
// that holds the wheels straight with the motor off. Enough power to pass
// it is too much for stopping within straight, so power grows only while the
// steering is not getting anywhere.
static void push(steer_t* s, uint16_t stuck_ms) {
    s->power = s->base;
    if (stuck_ms > PUSH_AFTER_MS) {
        uint16_t more = (stuck_ms - PUSH_AFTER_MS) / PUSH_STEP_MS;
        s->power = more >= 100 - s->base ? 100 : (uint8_t)(s->base + more);
    }
    if (s->power > s->peak) s->peak = s->power;
}

// Follows progress during a move: how long it has been stuck, and, when
// learning, how long straight takes to cross.
static void track(steer_t* s) {
    s->stuck++;
    if (s->run == CLEAR_MS && s->zone == s->best && !s->eased) {
        // Well inside a new zone, so over its edge. Once for each zone, or
        // flicker on the edge could hold the power down for good.
        s->eased = true;
        s->stuck = 0;
    }
    // The longest unbroken stretch: the contacts flicker at both edges.
    if (s->plan == PLAN_LEARN && s->step == 2 && s->zone == STEER_STRAIGHT &&
        s->run > s->straight_ms && s->run <= WIDEST_MS) {
        s->straight_ms = s->run;
    }
}

static void start_move(steer_t* s) {
    if (s->zone == s->target) {
        // Already there: settle deals with what comes next.
        s->count = SETTLE_MS - 1;
        s->state = SETTLE;
        s->drive = STEER_OFF;
        return;
    }
    s->from = s->zone;
    s->best = s->zone;
    s->astray = 0;
    s->ms = 0;
    s->ran = 0;
    s->run = 0;
    s->stuck = 0;
    s->eased = true;  // Starting out, not over an edge.
    push(s, 0);
    s->going_left = s->zone > s->target;
    enter(s, MOVE,
          s->going_left == s->a_is_left ? STEER_DRIVE_A : STEER_DRIVE_B);
}

static uint16_t run_on_ms(const steer_t* s) {
    return full_run_on_ms(s) >> s->over;
}

static void begin(steer_t* s, uint8_t zone) {
    s->target = zone;
    s->tries = 0;
    s->over = 0;
    s->took_ms = 0;
    s->peak = 0;
    s->backed = 0;
    start_move(s);
}

static void next_step(steer_t* s) {
    s->step++;
    if (s->plan == PLAN_LEARN) {
        // 1: the nudge is over. Then cross straight from left to right, to
        // time it, and come back to the middle.
        if (s->step == 1) {
            begin(s, STEER_PART_LEFT);
            return;
        }
        if (s->step == 2) {
            begin(s, STEER_PART_RIGHT);
            return;
        }
        if (s->step == 3) {
            begin(s, STEER_STRAIGHT);
            return;
        }
    } else if (s->plan == PLAN_EXERCISE && s->step <= 10) {
        begin(s, s->step == 10 ? STEER_STRAIGHT
                 : (s->step & 1) ? STEER_FULL_RIGHT : STEER_FULL_LEFT);
        return;
    }
    if (s->zone == s->target) {
        s->held = s->target;
        finish(s, STEER_DONE);
    } else {
        finish(s, STEER_MISSED);
    }
}

void steer_init(steer_t* s, uint16_t learn_ms, uint16_t move_ms) {
    s->base = 100;
    s->power = 0;
    s->peak = 0;
    s->backed = 0;
    s->over = 0;
    s->ran = 0;
    s->run = 0;
    s->stuck = 0;
    s->eased = true;
    s->learn_ms = learn_ms;
    s->move_ms = move_ms;
    s->zone = STEER_INVALID;
    s->learned = false;
    s->a_is_left = true;
    s->target = STEER_STRAIGHT;
    s->held = STEER_INVALID;
    s->knocks = 0;
    s->calm = 0;
    s->going_left = false;
    s->swapped = false;
    s->straight_ms = 0;
    s->plan = PLAN_GO;
    s->step = 0;
    s->last = STEER_INVALID;
    s->same = 0;
    s->bad = 0;
    s->event = STEER_NOTHING;
    enter(s, IDLE, STEER_OFF);
}

bool steer_busy(const steer_t* s) { return s->state != IDLE; }

void steer_learn(steer_t* s) {
    s->learned = false;
    s->straight_ms = 0;
    s->swapped = false;
    if (s->zone == STEER_INVALID) {
        finish(s, STEER_BAD_SENSOR);
        return;
    }
    s->plan = PLAN_LEARN;
    s->step = 0;
    s->from = s->zone;
    s->peak = 0;
    s->backed = 0;
    push(s, 0);
    s->tries = 0;
    s->ran = 0;
    enter(s, NUDGE, STEER_DRIVE_A);
}

void steer_go(steer_t* s, uint8_t zone) {
    if (!s->learned) {
        finish(s, STEER_NOT_LEARNED);
        return;
    }
    s->plan = PLAN_GO;
    s->knocks = 0;
    begin(s, zone);
}

void steer_exercise(steer_t* s) {
    if (!s->learned) {
        finish(s, STEER_NOT_LEARNED);
        return;
    }
    s->plan = PLAN_EXERCISE;
    s->step = 0;
    begin(s, STEER_FULL_LEFT);
}

void steer_stop(steer_t* s) {
    s->held = STEER_INVALID;
    if (s->state != IDLE) finish(s, STEER_STOPPED);
    s->drive = STEER_OFF;
}

steer_event_t steer_event(steer_t* s) {
    steer_event_t event = s->event;
    s->event = STEER_NOTHING;
    return event;
}

static void read_zone(steer_t* s, uint8_t reading) {
    if (reading >= STEER_INVALID) {
        s->same = 0;
        if (s->bad < BAD_MS) s->bad++;
        return;
    }
    s->bad = 0;
    if (reading != s->last) {
        s->last = reading;
        s->same = 0;
    }
    if (s->same < STEADY_MS) s->same++;
    if (s->run < 255) s->run++;
    if (s->same == STEADY_MS || s->zone == STEER_INVALID) {
        if (s->zone != reading) s->run = 0;
        s->zone = reading;
    }
}

steer_drive_t steer_tick(steer_t* s, uint8_t reading) {
    read_zone(s, reading);
    if (s->bad >= BAD_MS) {
        s->zone = STEER_INVALID;
        if (s->state != IDLE) finish(s, STEER_BAD_SENSOR);
        return s->drive;
    }

    switch (s->state) {
    case NUDGE:
        s->count++;
        s->ran = s->zone != s->from ? s->ran + 1 : 0;
        push(s, s->tries < 2 ? s->count : STUCK_FULL_MS);
        if (s->ran >= NUDGED_MS) {
            bool went_left = s->zone < s->from;
            s->a_is_left = (s->drive == STEER_DRIVE_A) == went_left;
            s->learned = true;
            enter(s, BRAKE, STEER_BRAKE);
        } else if (s->count >= s->learn_ms) {
            // A, B, then both again at full power, with a run-up.
            if (++s->tries >= NUDGES) {
                finish(s, STEER_NO_CHANGE);
            } else {
                enter(s, PAUSE, STEER_OFF);
            }
        }
        break;

    case PAUSE:
        if (++s->count >= SETTLE_MS) {
            s->from = s->zone;
            s->ran = 0;
            enter(s, NUDGE, s->tries & 1 ? STEER_DRIVE_B : STEER_DRIVE_A);
        }
        break;

    case MOVE:
        s->ms++;
        s->took_ms++;
        track(s);
        push(s, s->stuck);
        if (s->going_left ? s->zone > s->target : s->zone < s->target) {
            // Still on the way.
            if (s->going_left ? s->zone < s->best : s->zone > s->best) {
                s->best = s->zone;  // The time limit is for each zone.
                s->ms = 0;
                s->stuck = 0;
                s->eased = false;
            }
            uint8_t back = 0;
            if (s->going_left && s->zone > s->from) back = s->zone - s->from;
            if (!s->going_left && s->zone < s->from) back = s->from - s->zone;
            s->astray = back ? s->astray + 1 : 0;
            if (s->astray >= (back > 1 ? ASTRAY_MS : ASTRAY_NEXT_MS)) {
                if (s->plan == PLAN_LEARN && s->step <= 2 && !s->swapped) {
                    // The nudge misled us. Start again, once only.
                    s->swapped = true;
                    s->a_is_left = !s->a_is_left;
                    s->straight_ms = 0;
                    s->step = 0;
                    enter(s, BRAKE, STEER_BRAKE);
                } else {
                    finish(s, STEER_WRONG_WAY);
                }
            } else if (s->ms >= s->move_ms) {
                if (s->backed >= BACK_TIMES) {
                    finish(s, STEER_TIMEOUT);
                } else {
                    s->backed++;
                    enter(s, BACK, s->drive == STEER_DRIVE_A ? STEER_DRIVE_B
                                                             : STEER_DRIVE_A);
                }
            }
            break;
        }
        // There, or past it.
        if (s->zone == s->target && run_on_ms(s) > 0) {
            enter(s, RUN_ON, s->drive);
        } else {
            enter(s, BRAKE, STEER_BRAKE);
        }
        break;

    case RUN_ON:
        s->took_ms++;
        s->ms++;
        // Flickering on the edge is not being over it: keep pushing, and for
        // longer after each try that fell short.
        track(s);
        push(s, s->ran < (CLEAR_MS << (s->tries - s->over)) ? s->stuck : 0);
        if (s->going_left ? s->zone > s->target : s->zone < s->target) {
            s->ran = 0;
            s->state = MOVE;
        } else if (s->zone != s->target || ++s->ran >= run_on_ms(s)) {
            enter(s, BRAKE, STEER_BRAKE);
        }
        break;

    case BACK:
        s->took_ms++;
        if (++s->count >= BACK_MS) {
            s->ms = 0;
            s->stuck = STUCK_FULL_MS;
            s->eased = true;  // Full power until the next zone.
            s->astray = 0;
            s->best = s->zone;
            enter(s, MOVE, s->drive == STEER_DRIVE_A ? STEER_DRIVE_B
                                                     : STEER_DRIVE_A);
        }
        break;

    case BRAKE:
        if (++s->count >= BRAKE_MS) enter(s, SETTLE, STEER_OFF);
        break;

    case SETTLE:
        if (++s->count < SETTLE_MS) break;
        if (s->plan == PLAN_LEARN && s->step == 0) {
            next_step(s);
        } else if (s->plan == PLAN_LEARN && s->step == 2 && s->straight_ms) {
            next_step(s);  // Measured: no need to be exact.
        } else if (s->zone != s->target && s->tries < TRIES) {
            s->tries++;
            // Went past: stop sooner next time, to close in on it.
            if ((s->zone < s->target) == s->going_left && s->over < 3) s->over++;
            start_move(s);
        } else {
            next_step(s);
        }
        break;

    default:
        // Idle. Put it back if something knocks it out of place, but not for
        // ever: it may be up against something.
        if (s->held == STEER_INVALID) break;
        if (s->zone == s->held) {
            s->count = 0;
            if (s->calm < CALM_MS && ++s->calm == CALM_MS) s->knocks = 0;
        } else if (++s->count >= KNOCKED_MS) {
            if (++s->knocks > KNOCKS) {
                finish(s, STEER_TIMEOUT);
            } else {
                s->plan = PLAN_GO;
                begin(s, s->held);
            }
        }
        break;
    }
    return s->drive;
}
