// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Host tests for ../common/rclink_sweep.c. Run with ./run.sh.
#include <stdio.h>

#include "rclink_sweep.h"

static int failures;
static int checks;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; \
    printf("FAIL %s:%d: %s\n", __func__, __LINE__, #x); } } while (0)

// A clean ten-second window: 600 sent, 500 commands heard.
static rclink_sweep_result_t clean(uint8_t channel) {
    rclink_sweep_result_t r = {0};
    r.channel = channel;
    r.contact = true;
    r.sent = 600;
    r.ack_mean_us = 2000;
    r.have_vehicle = true;
    r.v_received = 500;
    r.v_max_interval_ms = 25;
    return r;
}

static void loss_is_the_worse_direction(void) {
    rclink_sweep_result_t r = clean(1);
    CHECK(rclink_sweep_loss_permille(&r) == 0);
    r.failed = 6;  // 1.0 %
    CHECK(rclink_sweep_loss_permille(&r) == 10);
    r.v_received = 475; r.v_missing = 25;  // 5.0 % at the vehicle
    CHECK(rclink_sweep_loss_permille(&r) == 50);
    r.have_vehicle = false;  // vehicle figures never arrived
    CHECK(rclink_sweep_loss_permille(&r) == 10);
    r.contact = false;
    CHECK(rclink_sweep_loss_permille(&r) == 1000);
    r = clean(1);
    r.sent = 0;
    CHECK(rclink_sweep_loss_permille(&r) == 1000);
}

static void order_of_importance(void) {
    rclink_sweep_result_t a = clean(1), b = clean(6);
    CHECK(rclink_sweep_compare(&a, &b) == 0);
    // Contact beats everything.
    b.contact = false;
    a.failed = 300;
    CHECK(rclink_sweep_compare(&a, &b) < 0);
    // Loss beats the rest.
    a = clean(1); b = clean(6);
    a.failed = 12; a.v_max_interval_ms = 21; a.ack_mean_us = 1000;
    CHECK(rclink_sweep_compare(&a, &b) > 0);
    // A difference too small to mean anything does not decide it: one lost
    // packet in 6000 rounds to 0, and the longest wait decides instead.
    a = clean(1); b = clean(6);
    a.sent = b.sent = 6000;
    a.failed = 1; a.v_max_interval_ms = 40;
    b.v_max_interval_ms = 180;
    CHECK(rclink_sweep_compare(&a, &b) < 0);
    // Then acknowledgement time.
    a = clean(1); b = clean(6);
    b.ack_mean_us = 9000;
    CHECK(rclink_sweep_compare(&a, &b) < 0);
    CHECK(rclink_sweep_compare(&b, &a) > 0);
    // Differences within the noise are a tie (bench, 27 Dec 2026: 30 against
    // 33 ms, 2829 against 2847 us on three equally clean channels).
    a = clean(1); b = clean(6);
    a.v_max_interval_ms = 33; b.v_max_interval_ms = 30;
    a.ack_mean_us = 2847; b.ack_mean_us = 2829;
    CHECK(rclink_sweep_compare(&a, &b) == 0);
    b.v_max_interval_ms = 54;
    CHECK(rclink_sweep_compare(&a, &b) < 0);
}

static void best_prefers_staying_put(void) {
    rclink_sweep_result_t r[3] = {clean(1), clean(6), clean(11)};
    CHECK(rclink_sweep_best(r, 3, 6) == 1);
    CHECK(rclink_sweep_best(r, 3, 11) == 2);
    CHECK(rclink_sweep_best(r, 3, 13) == 0);  // current not in the list
    r[1].failed = 60;
    CHECK(rclink_sweep_best(r, 3, 6) == 0);
    r[0].contact = false;
    CHECK(rclink_sweep_best(r, 3, 6) == 2);
    r[1].contact = false; r[2].contact = false;
    CHECK(rclink_sweep_best(r, 3, 6) == -1);
    CHECK(rclink_sweep_best(r, 0, 6) == -1);
}

int main(void) {
    loss_is_the_worse_direction();
    order_of_importance();
    best_prefers_staying_put();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
