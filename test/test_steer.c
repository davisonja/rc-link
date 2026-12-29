// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Runs the steering logic against a simulated motor and contacts.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "steer.h"

static int checks, failures;
#define CHECK(condition)                                               \
    do {                                                               \
        checks++;                                                      \
        if (!(condition)) {                                            \
            failures++;                                                \
            printf("FAILED line %d: %s\n", __LINE__, #condition);      \
        }                                                              \
    } while (0)

// x runs from -1 (left stop) to 1. The contacts change at +-part and +-full.
typedef struct {
    double x, v, top, lag_ms, brake_ms, coast_ms, part, full;
    bool a_right, dead, unplugged;
    bool stuck_wires;
    // Friction, as a share of full voltage; stiff applies when climbing to
    // the edge of straight, from either side. With both 0 the speed is top, whatever the power.
    double drag, stiff;
    bool blocked;                   // held still
    bool flicker;                   // the contacts, near their edges
    double spring;                  // eases back this far when let go
    double eased, way;
    int bounce;                     // 1 in this many readings is wrong; 0 none
    int at_stop_ms, worst_stop_ms;
} plant_t;

static plant_t normal(void) {
    plant_t p = {.top = 1.0 / 250, .lag_ms = 15, .brake_ms = 8, .coast_ms = 60,
                 .part = 0.15, .full = 0.85};
    return p;
}

static uint8_t reading(const plant_t* p) {
    if (p->stuck_wires) return steer_decode(true, true, false, false, false);
    if (p->unplugged) return steer_decode(false, false, false, false, false);
    if (p->flicker) {
        plant_t q = *p;
        q.flicker = false;
        q.x += (rand() % 21 - 10) / 1000.0;
        return reading(&q);
    }
    if (p->bounce && rand() % p->bounce == 0) return (uint8_t)(rand() % 6);
    return steer_decode(p->x < -p->part, p->x > p->part, p->x > p->full,
                        p->x < -p->full, false);
}

static double power;                // percent

static void move(plant_t* p, steer_drive_t drive) {
    double want = 0, lag = p->coast_ms;
    if (drive == STEER_BRAKE) lag = p->brake_ms;
    if (drive == STEER_DRIVE_A || drive == STEER_DRIVE_B) {
        want = ((drive == STEER_DRIVE_A) == p->a_right) ? p->top : -p->top;
        lag = p->lag_ms;
    }
    if (p->dead) want = 0;
    // A hump at each edge of straight: hard to climb, easy to leave.
    const double edge = p->x > 0 ? p->part : -p->part;
    const bool climbing = fabs(p->x - edge) < 0.03 && want * (edge - p->x) > 0;
    const double friction = climbing ? p->stiff : p->drag;
    if (friction > 0) {
        const double left = power / 100 - friction;
        want *= left > 0 ? left : 0;
    }
    if (want != 0) {
        p->way = want > 0 ? 1 : -1;
        p->eased = 0;
    } else if (drive == STEER_OFF && p->eased < p->spring) {
        p->eased += p->spring / 40;
        p->x -= p->way * p->spring / 40;
    }
    p->v += (want - p->v) / lag;
    if (p->blocked) p->v = 0;
    p->x += p->v;
    if (fabs(p->x) >= 1) {
        p->x = p->x > 0 ? 1 : -1;
        p->v = 0;
        if (want * p->x > 0) p->at_stop_ms++;
        if (p->at_stop_ms > p->worst_stop_ms) p->worst_stop_ms = p->at_stop_ms;
    } else {
        p->at_stop_ms = 0;
    }
}

static steer_event_t run(steer_t* s, plant_t* p, int limit_ms, int* took) {
    int ms = 0;
    do {
        const steer_drive_t drive = steer_tick(s, reading(p));
        power = s->power;
        move(p, drive);
        ms++;
    } while (steer_busy(s) && ms < limit_ms);
    if (took) *took = ms;
    CHECK(!steer_busy(s));
    CHECK(s->drive == STEER_OFF);
    return steer_event(s);
}

static steer_t fresh(plant_t* p) {
    steer_t s;
    memset(&s, 0xA5, sizeof s);
    steer_init(&s, 800, 800);
    for (int i = 0; i < 10; i++) move(p, steer_tick(&s, reading(p)));
    return s;
}

int main(void) {
    // The mapping found on the truck, and nothing else, is valid.
    int valid = 0;
    for (int i = 0; i < 32; i++) {
        valid += steer_decode(i & 1, i & 2, i & 4, i & 8, i & 16) !=
                 STEER_INVALID;
    }
    CHECK(valid == 5);
    CHECK(steer_decode(1, 0, 0, 1, 0) == STEER_FULL_LEFT);
    CHECK(steer_decode(1, 0, 0, 0, 0) == STEER_PART_LEFT);
    CHECK(steer_decode(0, 0, 0, 0, 0) == STEER_STRAIGHT);
    CHECK(steer_decode(0, 1, 0, 0, 0) == STEER_PART_RIGHT);
    CHECK(steer_decode(0, 1, 1, 0, 0) == STEER_FULL_RIGHT);

    // Either wiring, any starting place, several speeds.
    const double starts[] = {-1, -0.9, -0.5, -0.16, 0, 0.14, 0.5, 0.86, 1};
    const double tops[] = {1.0 / 700, 1.0 / 400, 1.0 / 250, 1.0 / 150};
    for (int wiring = 0; wiring < 2; wiring++) {
        for (unsigned t = 0; t < 4; t++) {
            for (unsigned i = 0; i < 9; i++) {
                plant_t p = normal();
                p.a_right = wiring;
                p.top = tops[t];
                p.x = starts[i];
                steer_t s = fresh(&p);
                steer_go(&s, STEER_FULL_LEFT);
                CHECK(steer_event(&s) == STEER_NOT_LEARNED);
                CHECK(steer_tick(&s, reading(&p)) == STEER_OFF);
                steer_learn(&s);
                CHECK(run(&s, &p, 20000, NULL) == STEER_DONE);
                CHECK(s.learned && s.a_is_left == !wiring);
                CHECK(s.zone == STEER_STRAIGHT);
                CHECK(fabs(p.x) < 0.12);
                const uint8_t order[] = {0, 4, 2, 4, 0, 2, 0, 0, 4, 4, 2, 2};
                for (unsigned k = 0; k < sizeof order; k++) {
                    steer_go(&s, order[k]);
                    CHECK(run(&s, &p, 10000, NULL) == STEER_DONE);
                    CHECK(reading(&p) == order[k]);
                }
                p.worst_stop_ms = 0;
                steer_exercise(&s);
                CHECK(run(&s, &p, 60000, NULL) == STEER_DONE);
                CHECK(s.zone == STEER_STRAIGHT);
                CHECK(p.worst_stop_ms < 20);
            }
        }
    }

    // A slow motor: 136 ms across straight, 0.6 s across each part zone,
    // easing back a little when let go.
    for (int wiring = 0; wiring < 2; wiring++) {
        for (int i = -10; i <= 10; i++) {
            plant_t p = normal();
            p.a_right = wiring;
            p.top = 0.1 / 136;
            p.part = 0.05;
            p.full = 0.5;
            p.spring = 0.015;
            p.x = i / 20.0;
            steer_t s = fresh(&p);
            steer_learn(&s);
            CHECK(run(&s, &p, 30000, NULL) == STEER_DONE);
            CHECK(fabs(p.x) < 0.04);
            for (int from = 0; from < 5; from += 2) {
                for (int to = 0; to < 5; to += 2) {
                    steer_go(&s, (uint8_t)from);
                    CHECK(run(&s, &p, 10000, NULL) == STEER_DONE);
                    steer_go(&s, (uint8_t)to);
                    CHECK(run(&s, &p, 10000, NULL) == STEER_DONE);
                    CHECK(reading(&p) == to);
                }
            }
            p.worst_stop_ms = 0;
            steer_exercise(&s);
            CHECK(run(&s, &p, 60000, NULL) == STEER_DONE);
            CHECK(p.worst_stop_ms < 20);
        }
    }

    // With the stiff spots, as at 6 V on 28 Dec 2026: 60 % stalls on them,
    // 80 % just passes, 100 % crosses straight in 60 ms, and even 100 % cannot
    // start from rest on one. The contacts flicker.
    srand(2);
    int missed = 0, moves = 0;
    for (int stiffness = 50; stiffness <= 110; stiffness += 5) {
        for (int start = -10; start <= 10; start++) {
            plant_t p = normal();
            p.a_right = start & 1;
            p.top = 0.0039;
            p.part = 0.1;
            p.full = 0.9;
            p.drag = 0.15;
            p.stiff = stiffness / 100.0;
            p.spring = 0.015;
            p.flicker = true;
            p.x = start / 10.0;
            steer_t s = fresh(&p);
            s.base = 60;
            steer_learn(&s);
            CHECK(run(&s, &p, 30000, NULL) == STEER_DONE);
            for (int from = 0; from < 5; from += 2) {
                for (int to = 0; to < 5; to += 2) {
                    steer_go(&s, (uint8_t)from);
                    run(&s, &p, 20000, NULL);
                    steer_go(&s, (uint8_t)to);
                    const steer_event_t e = run(&s, &p, 20000, NULL);
                    CHECK(e == STEER_DONE || e == STEER_MISSED);
                    moves++;
                    missed += e != STEER_DONE || s.zone != to;
                }
            }
        }
    }
    printf("stiff spots: %d of %d moves missed\n", missed, moves);
    CHECK(missed * 200 <= moves);

    // Knocked out of place: put back from anywhere, and left alone after stop.
    for (int held = 0; held < 5; held += 2) {
        for (int to = -10; to <= 10; to++) {
            plant_t p = normal();
            p.top = 0.0039;
            p.part = 0.1;
            p.full = 0.9;
            p.drag = 0.15;
            p.stiff = 0.8;
            p.spring = 0.015;
            p.flicker = true;
            steer_t s = fresh(&p);
            s.base = 60;
            steer_learn(&s);
            CHECK(run(&s, &p, 30000, NULL) == STEER_DONE);
            steer_go(&s, (uint8_t)held);
            CHECK(run(&s, &p, 20000, NULL) == STEER_DONE);
            for (int again = 0; again < 8; again++) {  // More than KNOCKS.
                p.x = to / 10.0;
                p.v = 0;
                for (int i = 0; i < 6000; i++) {
                    const steer_drive_t d = steer_tick(&s, reading(&p));
                    power = s.power;
                    move(&p, d);
                }
                CHECK(!steer_busy(&s) && s.learned);
                // Right on a contact's edge, either reading is true.
                const double x = fabs(p.x);
                CHECK(s.zone == held || fabs(x - p.part) < 0.011 ||
                      fabs(x - p.full) < 0.011);
            }
            steer_stop(&s);
            p.x = held == 0 ? 0.5 : -0.5;
            for (int i = 0; i < 1000; i++) {
                CHECK(steer_tick(&s, reading(&p)) == STEER_OFF);
            }

            // Knocked away and held there: gives up, and stays off.
            steer_learn(&s);
            CHECK(run(&s, &p, 30000, NULL) == STEER_DONE);
            steer_go(&s, (uint8_t)held);
            CHECK(run(&s, &p, 20000, NULL) == STEER_DONE);
            p.x = held == 0 ? 0.5 : -0.5;
            p.blocked = true;
            int driven = 0;
            for (int i = 0; i < 20000; i++) {
                const steer_drive_t d = steer_tick(&s, reading(&p));
                driven += d != STEER_OFF;
                move(&p, d);
                if (i > 5000) CHECK(d == STEER_OFF);
            }
            CHECK(steer_event(&s) == STEER_TIMEOUT && !s.learned);
            CHECK(driven > 500 && driven < 3600);
        }
    }

    // Pushed back every time it is put right: gives up as well.
    {
        plant_t p = normal();
        steer_t s = fresh(&p);
        steer_learn(&s);
        CHECK(run(&s, &p, 20000, NULL) == STEER_DONE);
        steer_go(&s, STEER_FULL_LEFT);
        CHECK(run(&s, &p, 20000, NULL) == STEER_DONE);
        int pushes = 0;
        for (int i = 0; i < 30000 && s.learned; i++) {
            if (!steer_busy(&s) && s.zone == STEER_FULL_LEFT) {
                p.x = -0.5;
                p.v = 0;
                pushes++;
            }
            move(&p, steer_tick(&s, reading(&p)));
        }
        CHECK(!s.learned && pushes >= 5 && steer_event(&s) == STEER_TIMEOUT);
    }

    // Unplugged, or a dead motor: both ways tried, then a fault, soon.
    for (int which = 0; which < 2; which++) {
        plant_t p = normal();
        p.unplugged = which == 0;
        p.dead = which == 1;
        steer_t s = fresh(&p);
        int took;
        steer_learn(&s);
        CHECK(run(&s, &p, 5000, &took) == STEER_NO_CHANGE);
        CHECK(took <= 3510);
        steer_go(&s, 0);
        CHECK(steer_event(&s) == STEER_NOT_LEARNED);
    }

    // Comes unplugged, or jams, after learning.
    for (int which = 0; which < 2; which++) {
        plant_t p = normal();
        steer_t s = fresh(&p);
        int took;
        steer_learn(&s);
        CHECK(run(&s, &p, 20000, NULL) == STEER_DONE);
        p.unplugged = which == 0;
        p.dead = which == 1;
        p.v = 0;
        steer_go(&s, STEER_FULL_RIGHT);
        CHECK(run(&s, &p, 5000, &took) == STEER_TIMEOUT);
        CHECK(took <= 3500);
        CHECK(!s.learned);
    }

    // The motor wires are swapped after learning.
    {
        plant_t p = normal();
        steer_t s = fresh(&p);
        int took;
        steer_learn(&s);
        CHECK(run(&s, &p, 20000, NULL) == STEER_DONE);
        p.a_right = !p.a_right;
        steer_go(&s, STEER_FULL_LEFT);
        CHECK(run(&s, &p, 5000, &took) == STEER_WRONG_WAY);
        CHECK(took < 700 && !s.learned);
    }

    // Shorted contacts: stops while moving, and will not start.
    {
        plant_t p = normal();
        steer_t s = fresh(&p);
        steer_learn(&s);
        for (int i = 0; i < 20; i++) move(&p, steer_tick(&s, reading(&p)));
        p.stuck_wires = true;
        int took;
        CHECK(run(&s, &p, 5000, &took) == STEER_BAD_SENSOR);
        CHECK(took <= 25);
        steer_learn(&s);
        CHECK(steer_event(&s) == STEER_BAD_SENSOR && !steer_busy(&s));
    }

    // Stop works at every moment of learning.
    for (int at = 1; at < 2500; at += 7) {
        plant_t p = normal();
        steer_t s = fresh(&p);
        steer_learn(&s);
        for (int i = 0; i < at; i++) move(&p, steer_tick(&s, reading(&p)));
        const bool busy = steer_busy(&s);
        steer_event(&s);
        steer_stop(&s);
        CHECK(steer_event(&s) == (busy ? STEER_STOPPED : STEER_NOTHING));
        for (int i = 0; i < 50; i++) {
            CHECK(steer_tick(&s, reading(&p)) == STEER_OFF);
        }
    }

    // Noisy contacts.
    srand(1);
    int good = 0;
    for (int i = 0; i < 200; i++) {
        plant_t p = normal();
        p.bounce = 10;
        p.a_right = i & 1;
        steer_t s = fresh(&p);
        steer_learn(&s);
        good += run(&s, &p, 20000, NULL) == STEER_DONE && fabs(p.x) < p.part;
    }
    CHECK(good >= 198);

    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
