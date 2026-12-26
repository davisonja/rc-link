// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "wired_pad.h"

#include <string.h>

#include <hardware/sync.h>
#include <pico/time.h>
#include <tusb.h>
#include <host/hcd.h>
#include <host/usbh_pvt.h>

#include "pad_logic.h"

// Wired Nacon Compact pad (BB4469CGM) on the Pico's USB port, as host.
//
// Measured on a Mac, 23 Dec 2026 (../../../reference/nacon-pad/README.md): the
// pad first enumerates as a PS4 HID gamepad (146b:0d05). If the host gets an
// answer to feature report 0x03 it stays that way; otherwise it drops off after
// about 0.15 s and returns as XInput (146b:0603). Both modes drive the truck.
// PS4 mode adds the RGB light, so it is requested, but never depended on.

enum {
    NACON_VID = 0x146b,
    NACON_PID_PS4 = 0x0d05,

    PS4_CAPABILITIES_REPORT = 0x03,
    PS4_CAPABILITIES_LENGTH = 48,
    PS4_OUTPUT_LENGTH = 32,
    // Mounted this long after answering 0x03 counts as held (it drops at ~150).
    // Normally done in about 200 ms.
    MOUNT_TIMEOUT_MS = 1500,
    PS4_HELD_MS = 500,
    // Or this long without an answer: it is evidently staying anyway.
    PS4_UNANSWERED_MS = 1000,

    // The pad reports ~250 times/s even at rest, so silence means trouble.
    REPORT_TIMEOUT_MS = 100,
    LIGHT_INTERVAL_MS = 100,

    TINYUSB_DEBOUNCE_MS = 450,
    DEBOUNCE_MS = 100,
};

// Written by the main loop, read by the SPI timer: use the lock helpers.
static rclink_spi_control_t controls_now;
static uint32_t report_count;
static uint32_t last_report_at;
static bool have_report;
// Not the packed SPI struct: its 16-bit fields sit at odd offsets, and the
// RP2040 faults on a misaligned access through a pointer (see bump()).
static struct {
    uint16_t usb_vid;
    uint16_t usb_pid;
    uint16_t usb_ps4_seen;
    uint16_t usb_caps_ok;
    uint16_t usb_ps4_held;
    uint16_t usb_xinput_seen;
    uint16_t usb_caps_ms;
    uint8_t usb_state;
} diagnostics;

static volatile uint32_t attached_at;
static volatile uint16_t attach_count;
static volatile bool attached;
static volatile bool removed;
static bool mounted;

// Main loop only.
static uint8_t ps4_address;
static uint8_t ps4_instance;
static uint32_t ps4_held_from;
static bool ps4_capabilities_ok;
static uint8_t ps4_capabilities[PS4_CAPABILITIES_LENGTH];
static uint8_t ps4_output[PS4_OUTPUT_LENGTH];
// Packed 0xRRGGBB; -1 = nothing sent to this pad yet.
static int32_t light_wanted = 0xff0000;
static int32_t light_sent = -1;
static uint32_t light_sent_at;

static uint32_t milliseconds(void) {
    return (uint32_t)to_ms_since_boot(get_absolute_time());
}

static void set_usb_state(uint8_t state) {
    const uint32_t irq = save_and_disable_interrupts();
    diagnostics.usb_state = state;
    restore_interrupts(irq);
}

static void bump(uint16_t* counter) {
    const uint32_t irq = save_and_disable_interrupts();
    ++*counter;
    restore_interrupts(irq);
}

static void accept_controls(const rclink_spi_control_t* controls) {
    const uint32_t now = milliseconds();
    const uint32_t irq = save_and_disable_interrupts();
    controls_now = *controls;
    last_report_at = now;
    ++report_count;
    have_report = true;
    restore_interrupts(irq);
}

static void forget_controls(uint8_t usb_state) {
    const uint32_t irq = save_and_disable_interrupts();
    memset(&controls_now, 0, sizeof(controls_now));
    have_report = false;
    diagnostics.usb_state = usb_state;
    restore_interrupts(irq);
}

// --- TinyUSB hooks ----------------------------------------------------------

// TinyUSB waits 450 ms after reset before talking to a new device, which risks
// missing the pad's short PS4 window. 100 ms is the USB minimum. Its delay
// function is weak so that applications can replace it.
void tusb_time_delay_ms_api(uint32_t ms) {
    if (ms == TINYUSB_DEBOUNCE_MS) ms = DEBOUNCE_MS;
    busy_wait_ms(ms);
}

void tuh_event_hook_cb(uint8_t rhport, uint32_t event_id, bool in_isr) {
    (void)rhport;
    (void)in_isr;
    if (event_id == HCD_EVENT_DEVICE_ATTACH) {
        attached_at = milliseconds();
        ++attach_count;
        attached = true;
    } else if (event_id == HCD_EVENT_DEVICE_REMOVE) {
        removed = true;
    }
}

void tuh_mount_cb(uint8_t address) {
    mounted = true;
    uint16_t vid = 0;
    uint16_t pid = 0;
    tuh_vid_pid_get(address, &vid, &pid);
    const uint32_t irq = save_and_disable_interrupts();
    diagnostics.usb_vid = vid;
    diagnostics.usb_pid = pid;
    if (diagnostics.usb_state == RCLINK_SPI_USB_EMPTY) {
        diagnostics.usb_state = RCLINK_SPI_USB_UNSUPPORTED;
    }
    restore_interrupts(irq);
}

void tuh_umount_cb(uint8_t address) {
    (void)address;
    ps4_address = 0;
    ps4_capabilities_ok = false;
    forget_controls(RCLINK_SPI_USB_EMPTY);
}

// --- PS4 mode (HID) ---------------------------------------------------------

static bool request_capabilities(void) {
    return tuh_hid_get_report(ps4_address, ps4_instance,
                              PS4_CAPABILITIES_REPORT, HID_REPORT_TYPE_FEATURE,
                              ps4_capabilities, sizeof(ps4_capabilities));
}

void tuh_hid_mount_cb(uint8_t address, uint8_t instance,
                      uint8_t const* descriptor, uint16_t length) {
    (void)descriptor;
    (void)length;
    uint16_t vid = 0;
    uint16_t pid = 0;
    tuh_vid_pid_get(address, &vid, &pid);
    if (vid != NACON_VID || pid != NACON_PID_PS4) return;

    // Ask first, before anything else: the pad's clock is running.
    ps4_address = address;
    ps4_instance = instance;
    ps4_capabilities_ok = false;
    ps4_held_from = milliseconds() + PS4_UNANSWERED_MS;
    light_sent = -1;
    request_capabilities();

    const uint32_t delay = milliseconds() - attached_at;
    const uint32_t irq = save_and_disable_interrupts();
    diagnostics.usb_caps_ms = delay > 0xffffu ? 0xffffu : (uint16_t)delay;
    ++diagnostics.usb_ps4_seen;
    diagnostics.usb_state = RCLINK_SPI_USB_PS4_PENDING;
    restore_interrupts(irq);

    tuh_hid_receive_report(address, instance);
}

void tuh_hid_get_report_complete_cb(uint8_t address, uint8_t instance,
                                    uint8_t report_id, uint8_t report_type,
                                    uint16_t length) {
    (void)report_type;
    if (address != ps4_address || instance != ps4_instance ||
        report_id != PS4_CAPABILITIES_REPORT || ps4_capabilities_ok) {
        return;
    }
    if (length == 0) {
        // Refused. Keep asking until it answers or drops off the bus.
        request_capabilities();
        return;
    }
    ps4_capabilities_ok = true;
    ps4_held_from = milliseconds() + PS4_HELD_MS;
    bump(&diagnostics.usb_caps_ok);
}

void tuh_hid_report_received_cb(uint8_t address, uint8_t instance,
                                uint8_t const* report, uint16_t length) {
    rclink_spi_control_t controls;
    if (address == ps4_address && instance == ps4_instance &&
        pad_decode_ps4(report, length, &controls)) {
        accept_controls(&controls);
    }
    tuh_hid_receive_report(address, instance);
}

static void ps4_task(void) {
    if (ps4_address == 0) return;
    const uint32_t now = milliseconds();
    if (diagnostics.usb_state == RCLINK_SPI_USB_PS4_PENDING) {
        if ((int32_t)(now - ps4_held_from) < 0) return;
        set_usb_state(RCLINK_SPI_USB_PS4_HELD);
        bump(&diagnostics.usb_ps4_held);
    }
    const int32_t light = light_wanted;
    if (light == light_sent ||
        (light_sent >= 0 && now - light_sent_at < LIGHT_INTERVAL_MS) ||
        !tuh_hid_send_ready(ps4_address, ps4_instance)) {
        return;
    }
    // Same bytes as the Nacon pad notes: 4-5 rumble, 6-8 RGB.
    memset(ps4_output, 0, sizeof(ps4_output));
    ps4_output[0] = 0x05;
    ps4_output[1] = 0x07;
    ps4_output[6] = (uint8_t)(light >> 16);
    ps4_output[7] = (uint8_t)(light >> 8);
    ps4_output[8] = (uint8_t)light;
    if (tuh_hid_send_report(ps4_address, ps4_instance, 0, ps4_output,
                            sizeof(ps4_output))) {
        light_sent = light;
        light_sent_at = now;
    }
}

// --- XInput mode (vendor class) ----------------------------------------------

static uint8_t xinput_endpoint;
CFG_TUH_MEM_SECTION CFG_TUH_MEM_ALIGN static uint8_t xinput_buffer[64];

static bool xinput_listen(uint8_t address) {
    if (!usbh_edpt_claim(address, xinput_endpoint)) return false;
    if (usbh_edpt_xfer(address, xinput_endpoint, xinput_buffer,
                       sizeof(xinput_buffer))) {
        return true;
    }
    usbh_edpt_release(address, xinput_endpoint);
    return false;
}

static bool xinput_init(void) {
    xinput_endpoint = 0;
    return true;
}

static bool xinput_deinit(void) {
    return true;
}

static bool xinput_open(uint8_t rhport, uint8_t address,
                        tusb_desc_interface_t const* interface,
                        uint16_t length) {
    (void)rhport;
    if (interface->bInterfaceClass != TUSB_CLASS_VENDOR_SPECIFIC ||
        interface->bInterfaceSubClass != 0x5d ||
        interface->bInterfaceProtocol != 0x01) {
        return false;
    }
    uint16_t vid = 0;
    uint16_t pid = 0;
    // Other XInput pads may report only on change, which REPORT_TIMEOUT_MS
    // would treat as a dead pad. Accept only the make that was tested.
    if (!tuh_vid_pid_get(address, &vid, &pid) || vid != NACON_VID) return false;

    uint8_t const* p = (uint8_t const*)interface;
    uint8_t const* const end = p + length;
    for (p = tu_desc_next(p); p < end && tu_desc_len(p) != 0;
         p = tu_desc_next(p)) {
        if (tu_desc_type(p) != TUSB_DESC_ENDPOINT) continue;
        tusb_desc_endpoint_t const* endpoint = (tusb_desc_endpoint_t const*)p;
        if (tu_edpt_dir(endpoint->bEndpointAddress) != TUSB_DIR_IN) continue;
        if (!tuh_edpt_open(address, endpoint)) return false;
        xinput_endpoint = endpoint->bEndpointAddress;
        return true;
    }
    return false;
}

static bool xinput_set_config(uint8_t address, uint8_t interface_number) {
    bump(&diagnostics.usb_xinput_seen);
    set_usb_state(RCLINK_SPI_USB_XINPUT);
    xinput_listen(address);
    usbh_driver_set_config_complete(address, interface_number);
    return true;
}

static bool xinput_transfer(uint8_t address, uint8_t endpoint,
                            xfer_result_t result, uint32_t length) {
    if (endpoint != xinput_endpoint) return true;
    rclink_spi_control_t controls;
    if (result == XFER_RESULT_SUCCESS &&
        pad_decode_xinput(xinput_buffer, length, &controls)) {
        accept_controls(&controls);
    }
    xinput_listen(address);
    return true;
}

static void xinput_close(uint8_t address) {
    (void)address;
    xinput_endpoint = 0;
}

usbh_class_driver_t const* usbh_app_driver_get_cb(uint8_t* count) {
    static const usbh_class_driver_t driver = {
        .name = "XInput",
        .init = xinput_init,
        .deinit = xinput_deinit,
        .open = xinput_open,
        .set_config = xinput_set_config,
        .xfer_cb = xinput_transfer,
        .close = xinput_close,
    };
    *count = 1;
    return &driver;
}

// --- Public -----------------------------------------------------------------

static void start_host(void) {
    const tusb_rhport_init_t host = {
        .role = TUSB_ROLE_HOST,
        .speed = TUSB_SPEED_FULL,
    };
    tusb_init(0, &host);
}

void wired_pad_init(void) {
    start_host();
}

// TinyUSB 0.18 does not clear a control transfer that was in flight to a device
// still at address 0 when it was unplugged (or its plug bounced), and the RP2040
// driver cannot abort one. Every later plug-in is then noticed but never
// enumerated (seen 23 Dec 2026, on the 4th replug). Restarting the host clears
// it; a pad that is connected at the time is detected again.
static void restart_host_if_needed(void) {
    const uint32_t irq = save_and_disable_interrupts();
    const bool stuck = attached && !mounted &&
        milliseconds() - attached_at > MOUNT_TIMEOUT_MS;
    const bool restart = removed || stuck;
    if (restart) {
        attached = false;
        removed = false;
    }
    restore_interrupts(irq);
    if (!restart) return;
    tuh_deinit(0);
    mounted = false;
    ps4_address = 0;
    ps4_capabilities_ok = false;
    forget_controls(RCLINK_SPI_USB_EMPTY);
    start_host();
}

void wired_pad_task(void) {
    restart_host_if_needed();
    // Poll instead of tuh_task(), which would wait forever for an event.
    tuh_task_ext(0, false);
    ps4_task();
}

bool wired_pad_snapshot(rclink_spi_control_t* controls) {
    const uint32_t irq = save_and_disable_interrupts();
    const uint32_t age = milliseconds() - last_report_at;
    const uint8_t state = diagnostics.usb_state;
    const bool reported = have_report;
    *controls = controls_now;
    controls->report_count = report_count;
    restore_interrupts(irq);

    controls->report_age_ms = !reported ? RCLINK_SPI_REPORT_AGE_UNKNOWN
        : age >= RCLINK_SPI_REPORT_AGE_UNKNOWN
            ? RCLINK_SPI_REPORT_AGE_UNKNOWN - 1
            : (uint16_t)age;
    controls->battery = 255;  // bus powered
    // A pad still deciding whether to stay in PS4 mode must not take over.
    return reported && age <= REPORT_TIMEOUT_MS &&
        (state == RCLINK_SPI_USB_PS4_HELD ||
         state == RCLINK_SPI_USB_XINPUT);
}

void wired_pad_diagnostics(rclink_spi_control_t* controls) {
    const uint32_t irq = save_and_disable_interrupts();
    controls->usb_state = diagnostics.usb_state;
    controls->usb_vid = diagnostics.usb_vid;
    controls->usb_pid = diagnostics.usb_pid;
    controls->usb_attaches = attach_count;
    controls->usb_ps4_seen = diagnostics.usb_ps4_seen;
    controls->usb_caps_ok = diagnostics.usb_caps_ok;
    controls->usb_ps4_held = diagnostics.usb_ps4_held;
    controls->usb_xinput_seen = diagnostics.usb_xinput_seen;
    controls->usb_caps_ms = diagnostics.usb_caps_ms;
    restore_interrupts(irq);
}

void wired_pad_set_light(pad_light_t light, uint8_t step) {
    uint8_t rgb[3];
    pad_light_colour(light, step, rgb);
    light_wanted = ((int32_t)rgb[0] << 16) | ((int32_t)rgb[1] << 8) | rgb[2];
}
