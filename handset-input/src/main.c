// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <stdio.h>
#include <string.h>

#include <btstack_run_loop.h>
#include <hardware/spi.h>
#include <hardware/watchdog.h>
#include <pico/cyw43_arch.h>
#include <pico/stdlib.h>
#include <picowota/reboot.h>
#include <uni.h>

#include "bt_pad.h"
#include "rclink_spi.h"
#include "pad_logic.h"
#include "sdkconfig.h"
#include "wired_pad.h"

enum {
    SPI_RX_PIN = 16,
    SPI_CS_PIN = 17,
    SPI_SCK_PIN = 18,
    SPI_TX_PIN = 19,
    SPI_BAUD_HZ = 1000000,
    SPI_INTERVAL_MS = 10,
    STATS_INTERVAL_MS = 5000,
    OTA_NEUTRAL_MS = 500,
    WATCHDOG_MS = 2000,
    SPI_STALL_MS = 1000,
    STATUS_FRESH_MS = 200,
};

static btstack_timer_source_t spi_timer;
static uint32_t next_sequence;
static volatile uint32_t transfer_count;
static uint32_t valid_status_count;
static uint32_t invalid_status_count;
static uint32_t last_stats_at;
static rclink_spi_status_t latest_status;
static bool ota_reboot_pending;
static uint32_t ota_reboot_at;
static volatile uint32_t last_status_at;
static volatile bool vehicle_telemetry_fresh;
static volatile int8_t vehicle_rssi = RCLINK_RSSI_UNKNOWN;
static volatile bool pad_waiting_for_release;
static pad_selector_t pad_selector = {.source = RCLINK_SPI_SOURCE_NONE};
static bool recovered_by_watchdog;

static uint32_t milliseconds(void) {
    return (uint32_t)to_ms_since_boot(get_absolute_time());
}

static void print_stats(uint32_t now, bool connected) {
    const uint32_t age = now - last_stats_at;
    if (age < STATS_INTERVAL_MS) return;
    last_stats_at = now;
    printf("PICO_SPI ms=%lu pad=%s transfers=%lu status_ok=%lu status_bad=%lu "
           "esp_seq=%lu radio_rx=%lu gaps=%lu tx_lost=%lu tx_err=%lu "
           "rtt=%u applied=%u telemetry_age=%u spi_ok=%lu spi_crc=%lu\n",
           (unsigned long)now,
           connected ? "on" : "off",
           (unsigned long)transfer_count,
           (unsigned long)valid_status_count,
           (unsigned long)invalid_status_count,
           (unsigned long)latest_status.last_control_sequence,
           (unsigned long)latest_status.radio_received_packets,
           (unsigned long)latest_status.radio_gap_count,
           (unsigned long)latest_status.radio_tx_failures,
           (unsigned long)latest_status.radio_tx_errors,
           latest_status.radio_rtt_ms,
           latest_status.applied_age_ms,
           latest_status.telemetry_age_ms,
           (unsigned long)latest_status.spi_valid_frames,
           (unsigned long)latest_status.spi_crc_errors);
}

static void spi_timer_handler(btstack_timer_source_t* timer) {
    rclink_spi_frame_t transmit;
    rclink_spi_frame_t receive;
    bool connected = false;
    memset(&transmit, 0, sizeof(transmit));
    memset(&receive, 0, sizeof(receive));

    transmit.magic = RCLINK_SPI_MAGIC;
    transmit.version = RCLINK_SPI_VERSION;
    transmit.kind = RCLINK_SPI_KIND_CONTROL;
    transmit.sequence = next_sequence++;
    transmit.sender_millis = milliseconds();
    transmit.payload.control.report_age_ms =
        RCLINK_SPI_REPORT_AGE_UNKNOWN;
    if (ota_reboot_pending) {
        // Keep the wire explicitly neutral long enough for the IdeaSpark to
        // acknowledge and forward several neutral radio frames before SPI
        // stops while the Wi-Fi bootloader is running.
        transmit.flags |= RCLINK_SPI_FLAG_OTA_ACK;
    } else {
        rclink_spi_control_t wireless;
        rclink_spi_control_t wired;
        bool wireless_live = false;
        bt_pad_snapshot(&wireless, &wireless_live);
        const bool wired_live = wired_pad_snapshot(&wired);
        pad_select(&pad_selector, &wireless, wireless_live, &wired, wired_live,
                   &transmit.payload.control, &connected);
        if (connected) {
            transmit.flags |= RCLINK_SPI_FLAG_CONTROLLER_CONNECTED;
        }
        pad_waiting_for_release = pad_selector.waiting_for_release;
        transmit.payload.control.source = pad_selector.source;
        wired_pad_diagnostics(&transmit.payload.control);
        transmit.payload.control.pico_flags =
            (recovered_by_watchdog ? RCLINK_SPI_PICO_WATCHDOG_REBOOT : 0) |
            (pad_waiting_for_release ? RCLINK_SPI_PICO_WAITING_RELEASE : 0);
    }
    rclink_spi_finish_frame(&transmit);

    gpio_put(SPI_CS_PIN, 0);
    busy_wait_us_32(1);
    spi_write_read_blocking(spi0,
                            (const uint8_t*)&transmit,
                            (uint8_t*)&receive,
                            sizeof(transmit));
    // The blocking helper has drained RX, but the RP2040 serializer can still
    // be shifting the final MOSI bits. Keep CS asserted through that final
    // byte; otherwise the ESP32 sees a corrupted most-significant CRC byte.
    while (spi_is_busy(spi0)) {
        tight_loop_contents();
    }
    busy_wait_us_32(2);
    gpio_put(SPI_CS_PIN, 1);
    ++transfer_count;

    if (rclink_spi_frame_valid(&receive, RCLINK_SPI_KIND_STATUS)) {
        latest_status = receive.payload.status;
        last_status_at = milliseconds();
        vehicle_telemetry_fresh = (latest_status.status_flags &
                                 RCLINK_SPI_STATUS_TELEMETRY_FRESH) != 0;
        vehicle_rssi = latest_status.vehicle_rssi;
        ++valid_status_count;
        if (!ota_reboot_pending &&
            (latest_status.status_flags &
             RCLINK_SPI_STATUS_OTA_REQUEST)) {
            ota_reboot_pending = true;
            ota_reboot_at = milliseconds() + OTA_NEUTRAL_MS;
            printf("OTA requested by handset-radio; sending neutral before reboot\n");
        }
    } else {
        ++invalid_status_count;
    }

    const uint32_t now = milliseconds();
    print_stats(now, connected);
    if (ota_reboot_pending && (int32_t)(now - ota_reboot_at) >= 0) {
        printf("Rebooting into Pico W Wi-Fi updater\n");
        sleep_ms(20);
        picowota_reboot(true);
    }
    btstack_run_loop_set_timer(timer, SPI_INTERVAL_MS);
    btstack_run_loop_add_timer(timer);
}

static void update_pad_light(void) {
    // Read before the clock: the SPI interrupt can update it in between, and a
    // status newer than "now" would wrap round and look stale (red flicker).
    const uint32_t status_at = last_status_at;
    const uint32_t now = milliseconds();
    const bool status_fresh = now - status_at <= STATUS_FRESH_MS;
    static pad_link_light_t link_light;
    static uint32_t link_light_at;
    const bool driving = status_fresh && vehicle_telemetry_fresh;
    const uint8_t step = pad_link_light_update(
        &link_light, driving ? vehicle_rssi : (int8_t)RCLINK_RSSI_UNKNOWN,
        now - link_light_at);
    link_light_at = now;
    wired_pad_set_light(
        pad_waiting_for_release ? PAD_LIGHT_WAITING
        : driving ? PAD_LIGHT_DRIVING : PAD_LIGHT_LINK_LOST,
        step);
}

// TinyUSB's RP2040 host driver panics on some USB errors, which would leave the
// bridge dead until a power cycle (the IdeaSpark goes neutral after 100 ms
// either way). Reboot instead, and also if the SPI timer has stopped.
static void feed_watchdog(void) {
    static uint32_t seen_transfers;
    static uint32_t seen_at;
    const uint32_t now = milliseconds();
    if (transfer_count != seen_transfers || seen_at == 0) {
        seen_transfers = transfer_count;
        seen_at = now;
    }
    if (now - seen_at < SPI_STALL_MS) watchdog_update();
}

int main(void) {
    recovered_by_watchdog = watchdog_enable_caused_reboot();
    stdio_init_all();

    spi_init(spi0, SPI_BAUD_HZ);
    spi_set_format(spi0, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    gpio_set_function(SPI_RX_PIN, GPIO_FUNC_SPI);
    gpio_set_function(SPI_SCK_PIN, GPIO_FUNC_SPI);
    gpio_set_function(SPI_TX_PIN, GPIO_FUNC_SPI);
    gpio_init(SPI_CS_PIN);
    gpio_put(SPI_CS_PIN, 1);
    gpio_set_dir(SPI_CS_PIN, GPIO_OUT);

    if (cyw43_arch_init()) {
        printf("Could not initialize CYW43439\n");
        return 1;
    }
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 1);

    uni_platform_set_custom(bt_pad_platform());
    uni_init(0, NULL);

    btstack_run_loop_set_timer_handler(&spi_timer, spi_timer_handler);
    btstack_run_loop_set_timer(&spi_timer, SPI_INTERVAL_MS);
    btstack_run_loop_add_timer(&spi_timer);

    wired_pad_init();
    watchdog_enable(WATCHDOG_MS, true);

    // Bluetooth and the SPI timer run from the CYW43 background interrupt
    // (pico_cyw43_arch_none), so btstack_run_loop_execute() would only sleep
    // here. The main thread belongs to USB instead.
    while (true) {
        wired_pad_task();
        update_pad_light();
        feed_watchdog();
    }
}
