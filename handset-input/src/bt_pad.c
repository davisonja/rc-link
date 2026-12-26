// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "bt_pad.h"

#include <string.h>

#include <btstack.h>  // HCI event handler + gap_update_connection_parameters

#include <pico/cyw43_arch.h>
#include <pico/time.h>

#include "pad_logic.h"
#include "sdkconfig.h"

// pad_logic.h repeats Bluepad32's bits for the wired pad. Checked here because
// uni.h and TinyUSB cannot be included in the same file (both define HID types).
_Static_assert(RCLINK_DPAD_UP == DPAD_UP && RCLINK_DPAD_DOWN == DPAD_DOWN &&
               RCLINK_DPAD_LEFT == DPAD_LEFT && RCLINK_DPAD_RIGHT == DPAD_RIGHT,
               "D-pad bits differ from Bluepad32");
_Static_assert(RCLINK_BTN_A == BUTTON_A && RCLINK_BTN_B == BUTTON_B &&
               RCLINK_BTN_X == BUTTON_X && RCLINK_BTN_Y == BUTTON_Y &&
               RCLINK_BTN_SHOULDER_L == BUTTON_SHOULDER_L &&
               RCLINK_BTN_SHOULDER_R == BUTTON_SHOULDER_R &&
               RCLINK_BTN_TRIGGER_L == BUTTON_TRIGGER_L &&
               RCLINK_BTN_TRIGGER_R == BUTTON_TRIGGER_R &&
               RCLINK_BTN_THUMB_L == BUTTON_THUMB_L &&
               RCLINK_BTN_THUMB_R == BUTTON_THUMB_R,
               "Button bits differ from Bluepad32");
_Static_assert(RCLINK_MISC_SYSTEM == MISC_BUTTON_SYSTEM &&
               RCLINK_MISC_SELECT == MISC_BUTTON_SELECT &&
               RCLINK_MISC_START == MISC_BUTTON_START,
               "Misc button bits differ from Bluepad32");

static uni_hid_device_t* active_device;
static rclink_spi_control_t latest_controls;
static bool controller_connected;
static bool have_controller_report;
static uint32_t last_controller_report_at;
static uint32_t controller_report_count;

// ---------------------------------------------------------------------------
// Short BLE supervision timeout (22 Nov 2026).
//
// The Xbox pad reports only on change, so a held trigger is silent and a dead
// pad looks the same as a steady one. Bluepad32 keeps presenting the last state
// until the BLE link's supervision timeout declares it lost: measured ~3.1-3.3 s
// of stale throttle at the truck. As the BLE central we set the connection
// parameters, so once the pad is ready we keep its interval/latency and ask for
// a much shorter supervision timeout. The pad's radio must accept an LL update.
//
// Status on the Pico W LED (the Pico has no log output: its USB port hosts
// the wired pad): ON = the controller confirmed a timeout <= the target; OFF at
// boot-complete and on disconnect.
#define SUPERVISION_TARGET_MS 400u
#define SUPERVISION_MAX_ATTEMPTS 3u

static btstack_packet_callback_registration_t hci_event_registration;
static hci_con_handle_t le_handle = HCI_CON_HANDLE_INVALID;
// Battery Service client state (see "Pad battery" below).
static uint16_t bas_cid;
static bool bas_connected;
static uint8_t pad_battery = 255;  // 0-254, 255 = unknown
static uint8_t bas_state;          // see rclink_spi.h
static uint8_t bas_status;
static uint8_t bas_attempts;
static btstack_timer_source_t bas_retry_timer;
static uint16_t le_interval;     // 1.25 ms units
static uint16_t le_latency;      // connection events
static uint16_t le_supervision;  // 10 ms units
static uint8_t supervision_attempts;
static bool supervision_wanted;  // set once the pad is ready

static uint16_t supervision_target_units(void) {
    // BLE requires timeout > (1 + latency) * interval * 2. Keep 50% margin.
    const uint32_t minimum_ms =
        ((uint32_t)(1u + le_latency) * le_interval * 125u * 2u) / 100u;
    uint32_t target_ms = SUPERVISION_TARGET_MS;
    if (target_ms < minimum_ms * 3u / 2u) target_ms = minimum_ms * 3u / 2u;
    uint32_t units = (target_ms + 9u) / 10u;
    if (units < 10u) units = 10u;      // spec minimum 100 ms
    if (units > 3200u) units = 3200u;  // spec maximum 32 s
    return (uint16_t)units;
}

static void request_short_supervision(void) {
    if (!supervision_wanted || le_handle == HCI_CON_HANDLE_INVALID ||
        le_interval == 0) {
        return;
    }
    const uint16_t target = supervision_target_units();
    if (le_supervision <= target) {
        cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 1);
        return;
    }
    if (supervision_attempts >= SUPERVISION_MAX_ATTEMPTS) {
        logi("Supervision: giving up after %u attempts (still %u ms)\n",
             supervision_attempts, le_supervision * 10u);
        return;
    }
    ++supervision_attempts;
    logi("Supervision: interval %u x1.25ms, latency %u, timeout %u ms -> "
         "requesting %u ms (attempt %u)\n",
         le_interval, le_latency, le_supervision * 10u, target * 10u,
         supervision_attempts);
    gap_update_connection_parameters(le_handle, le_interval, le_interval,
                                     le_latency, target);
}

static void hci_event_handler(uint8_t packet_type, uint16_t channel,
                              uint8_t* packet, uint16_t size) {
    ARG_UNUSED(channel);
    ARG_UNUSED(size);
    if (packet_type != HCI_EVENT_PACKET) return;
    switch (hci_event_packet_get_type(packet)) {
        case HCI_EVENT_LE_META:
            switch (hci_event_le_meta_get_subevent_code(packet)) {
                case HCI_SUBEVENT_LE_CONNECTION_COMPLETE:
                    if (hci_subevent_le_connection_complete_get_status(packet) != 0) break;
                    le_handle = hci_subevent_le_connection_complete_get_connection_handle(packet);
                    le_interval = hci_subevent_le_connection_complete_get_conn_interval(packet);
                    le_latency = hci_subevent_le_connection_complete_get_conn_latency(packet);
                    le_supervision = hci_subevent_le_connection_complete_get_supervision_timeout(packet);
                    supervision_attempts = 0;
                    logi("LE connected: interval %u x1.25ms, latency %u, timeout %u ms\n",
                         le_interval, le_latency, le_supervision * 10u);
                    break;
                case HCI_SUBEVENT_LE_ENHANCED_CONNECTION_COMPLETE_V1:
                    if (hci_subevent_le_enhanced_connection_complete_v1_get_status(packet) != 0) break;
                    le_handle = hci_subevent_le_enhanced_connection_complete_v1_get_connection_handle(packet);
                    le_interval = hci_subevent_le_enhanced_connection_complete_v1_get_conn_interval(packet);
                    le_latency = hci_subevent_le_enhanced_connection_complete_v1_get_conn_latency(packet);
                    le_supervision = hci_subevent_le_enhanced_connection_complete_v1_get_supervision_timeout(packet);
                    supervision_attempts = 0;
                    logi("LE connected (enhanced): interval %u x1.25ms, latency %u, timeout %u ms\n",
                         le_interval, le_latency, le_supervision * 10u);
                    break;
                case HCI_SUBEVENT_LE_CONNECTION_UPDATE_COMPLETE:
                    if (hci_subevent_le_connection_update_complete_get_connection_handle(packet) != le_handle) break;
                    if (hci_subevent_le_connection_update_complete_get_status(packet) != 0) {
                        logi("Supervision: update rejected, status 0x%02x\n",
                             hci_subevent_le_connection_update_complete_get_status(packet));
                        break;
                    }
                    le_interval = hci_subevent_le_connection_update_complete_get_conn_interval(packet);
                    le_latency = hci_subevent_le_connection_update_complete_get_conn_latency(packet);
                    le_supervision = hci_subevent_le_connection_update_complete_get_supervision_timeout(packet);
                    logi("LE params now: interval %u x1.25ms, latency %u, timeout %u ms\n",
                         le_interval, le_latency, le_supervision * 10u);
                    // Applies the short timeout, or re-applies it if the pad
                    // later negotiated a long one back.
                    request_short_supervision();
                    break;
                default:
                    break;
            }
            break;
        case HCI_EVENT_DISCONNECTION_COMPLETE:
            if (hci_event_disconnection_complete_get_connection_handle(packet) == le_handle) {
                le_handle = HCI_CON_HANDLE_INVALID;
                le_interval = 0;
                supervision_wanted = false;
                if (bas_connected) battery_service_client_disconnect(bas_cid);
                bas_connected = false;
                pad_battery = 255;
                bas_state = 0;
                bas_attempts = 0;
                btstack_run_loop_remove_timer(&bas_retry_timer);
                cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 0);
            }
            break;
        default:
            break;
    }
}

// ---------------------------------------------------------------------------
// Pad battery via the BLE Battery Service (22 Nov 2026).
//
// The Xbox pad's HID input reports carry no battery value (Bluepad32's
// controller->battery stayed 0), and Bluepad32 never queries the standard BLE
// Battery Service. BTstack's client does: connect it once the pad is ready,
// poll every 60 s and accept notifications. Reported on SPI as 0-254, 255 =
// unknown (no reading yet).
#define BATTERY_POLL_MS 60000u
#define BATTERY_RETRY_MS 3000u
#define BATTERY_MAX_ATTEMPTS 5u
static void start_battery_client(void);

static void bas_retry_handler(btstack_timer_source_t* timer) {
    ARG_UNUSED(timer);
    start_battery_client();
}

static void schedule_battery_retry(void) {
    if (bas_attempts >= BATTERY_MAX_ATTEMPTS) return;
    btstack_run_loop_remove_timer(&bas_retry_timer);
    btstack_run_loop_set_timer_handler(&bas_retry_timer, bas_retry_handler);
    btstack_run_loop_set_timer(&bas_retry_timer, BATTERY_RETRY_MS);
    btstack_run_loop_add_timer(&bas_retry_timer);
}

static void bas_event_handler(uint8_t packet_type, uint16_t channel,
                              uint8_t* packet, uint16_t size) {
    ARG_UNUSED(channel);
    ARG_UNUSED(size);
    if (packet_type != HCI_EVENT_PACKET ||
        hci_event_packet_get_type(packet) != HCI_EVENT_GATTSERVICE_META) {
        return;
    }
    switch (hci_event_gattservice_meta_get_subevent_code(packet)) {
        case GATTSERVICE_SUBEVENT_BATTERY_SERVICE_CONNECTED: {
            const uint8_t status =
                gattservice_subevent_battery_service_connected_get_status(packet);
            bas_connected = status == ERROR_CODE_SUCCESS;
            bas_state = bas_connected ? 3 : 4;
            bas_status = bas_connected
                ? gattservice_subevent_battery_service_connected_get_num_instances(packet)
                : status;
            if (!bas_connected) schedule_battery_retry();
            logi("Battery service: %s (status 0x%02x, %u instance(s))\n",
                 bas_connected ? "connected" : "not available", status,
                 gattservice_subevent_battery_service_connected_get_num_instances(packet));
            break;
        }
        case GATTSERVICE_SUBEVENT_BATTERY_SERVICE_LEVEL:
            if (gattservice_subevent_battery_service_level_get_att_status(packet) !=
                ATT_ERROR_SUCCESS) {
                break;
            }
            {
                uint32_t percent =
                    gattservice_subevent_battery_service_level_get_level(packet);
                if (percent > 100u) percent = 100u;
                // Truncating scale, and the displays truncate again: a reading
                // may show ~1% low, never high. Deliberate (Julian, 22 Nov 2026).
                pad_battery = (uint8_t)((percent * 254u) / 100u);
                bas_state = 5;
                bas_status = (uint8_t)percent;
                logi("Battery level: %lu%%\n", (unsigned long)percent);
            }
            break;
        default:
            break;
    }
}

static void start_battery_client(void) {
    if (le_handle == HCI_CON_HANDLE_INVALID || bas_connected) return;
    ++bas_attempts;
    const uint8_t status = battery_service_client_connect(
        le_handle, &bas_event_handler, BATTERY_POLL_MS, &bas_cid);
    if (status != ERROR_CODE_SUCCESS) {
        bas_state = 2;
        bas_status = status;
        logi("Battery service: connect failed, status 0x%02x\n", status);
        schedule_battery_retry();
    } else {
        bas_state = 1;
        bas_status = 0;
    }
}

static uint32_t milliseconds(void) {
    return (uint32_t)to_ms_since_boot(get_absolute_time());
}

static int16_t clamp_axis(int32_t value) {
    if (value < -32768) return -32768;
    if (value > 32767) return 32767;
    return (int16_t)value;
}

static uint16_t clamp_pedal(int32_t value) {
    if (value < 0) return 0;
    if (value > 65535) return 65535;
    return (uint16_t)value;
}

void bt_pad_snapshot(rclink_spi_control_t* controls,
                                   bool* connected) {
    *controls = latest_controls;
    *connected = controller_connected;
    controls->report_count = controller_report_count;
    controls->battery = pad_battery;
    controls->battery_state = bas_state;
    controls->battery_status = bas_status;
    if (!have_controller_report) {
        controls->report_age_ms = RCLINK_SPI_REPORT_AGE_UNKNOWN;
        return;
    }

    const uint32_t age = milliseconds() - last_controller_report_at;
    controls->report_age_ms = age >= RCLINK_SPI_REPORT_AGE_UNKNOWN
        ? RCLINK_SPI_REPORT_AGE_UNKNOWN - 1
        : (uint16_t)age;
}

static void platform_init(int argc, const char** argv) {
    ARG_UNUSED(argc);
    ARG_UNUSED(argv);
    logi("rc-link handset input\n");
    hci_event_registration.callback = &hci_event_handler;
    hci_add_event_handler(&hci_event_registration);
    battery_service_client_init();
}

static void platform_on_init_complete(void) {
    logi("Bluetooth ready; scanning for controller\n");
    uni_bt_start_scanning_and_autoconnect_unsafe();
    uni_bt_list_keys_unsafe();
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 0);
}

static uni_error_t platform_on_device_discovered(bd_addr_t addr,
                                                  const char* name,
                                                  uint16_t cod,
                                                  uint8_t rssi) {
    (void)addr;
    ARG_UNUSED(name);
    ARG_UNUSED(rssi);
    if (((cod & UNI_BT_COD_MINOR_MASK) & UNI_BT_COD_MINOR_KEYBOARD) ==
        UNI_BT_COD_MINOR_KEYBOARD) {
        return UNI_ERROR_IGNORE_DEVICE;
    }
    return active_device == NULL ? UNI_ERROR_SUCCESS : UNI_ERROR_IGNORE_DEVICE;
}

static void platform_on_device_connected(uni_hid_device_t* device) {
    logi("Controller transport connected: %p\n", device);
}

static void platform_on_device_disconnected(uni_hid_device_t* device) {
    if (device == active_device) {
        active_device = NULL;
        controller_connected = false;
        have_controller_report = false;
        memset(&latest_controls, 0, sizeof(latest_controls));
    }
    logi("Controller disconnected: %p\n", device);
}

static uni_error_t platform_on_device_ready(uni_hid_device_t* device) {
    if (active_device != NULL && active_device != device) {
        return UNI_ERROR_NO_SLOTS;
    }
    active_device = device;
    logi("Controller ready: %p\n", device);
    // Shorten the supervision timeout now that pairing/setup is finished.
    // (No-op if the pad came in over BR/EDR rather than LE.)
    supervision_wanted = true;
    supervision_attempts = 0;
    request_short_supervision();
    start_battery_client();
    return UNI_ERROR_SUCCESS;
}

static void platform_on_controller_data(uni_hid_device_t* device,
                                        uni_controller_t* controller) {
    if (device != active_device ||
        controller->klass != UNI_CONTROLLER_CLASS_GAMEPAD) {
        return;
    }

    const uni_gamepad_t* gamepad = &controller->gamepad;
    latest_controls.buttons = gamepad->buttons;
    latest_controls.dpad = gamepad->dpad;
    latest_controls.misc_buttons = gamepad->misc_buttons;
    latest_controls.axis_x = clamp_axis(gamepad->axis_x);
    latest_controls.axis_y = clamp_axis(gamepad->axis_y);
    latest_controls.axis_rx = clamp_axis(gamepad->axis_rx);
    latest_controls.axis_ry = clamp_axis(gamepad->axis_ry);
    latest_controls.brake = clamp_pedal(gamepad->brake);
    latest_controls.throttle = clamp_pedal(gamepad->throttle);
    last_controller_report_at = milliseconds();
    ++controller_report_count;
    have_controller_report = true;
    controller_connected = true;
}

static const uni_property_t* platform_get_property(uni_property_idx_t idx) {
    ARG_UNUSED(idx);
    return NULL;
}

static void platform_on_oob_event(uni_platform_oob_event_t event, void* data) {
    ARG_UNUSED(data);
    logi("Platform event: 0x%04x\n", event);
}

struct uni_platform* bt_pad_platform(void) {
    static struct uni_platform platform = {
        .name = "rc-link handset input",
        .init = platform_init,
        .on_init_complete = platform_on_init_complete,
        .on_device_discovered = platform_on_device_discovered,
        .on_device_connected = platform_on_device_connected,
        .on_device_disconnected = platform_on_device_disconnected,
        .on_device_ready = platform_on_device_ready,
        .on_oob_event = platform_on_oob_event,
        .on_controller_data = platform_on_controller_data,
        .get_property = platform_get_property,
    };
    return &platform;
}
