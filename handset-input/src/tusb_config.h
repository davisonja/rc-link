// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#ifndef RCLINK_TUSB_CONFIG_H
#define RCLINK_TUSB_CONFIG_H

// The Pico's USB port is a HOST for the wired pad. It is no longer a serial
// port, so the application must not enable stdio over USB.
#define CFG_TUSB_RHPORT0_MODE (OPT_MODE_HOST | OPT_MODE_FULL_SPEED)

#ifndef CFG_TUSB_OS
#define CFG_TUSB_OS OPT_OS_PICO
#endif

#define CFG_TUH_ENABLED 1
#define CFG_TUH_HUB 0
#define CFG_TUH_DEVICE_MAX 1
#define CFG_TUH_HID 1
#define CFG_TUH_CDC 0
#define CFG_TUH_MSC 0
#define CFG_TUH_VENDOR 0

// In PS4 mode the pad is composite (three audio interfaces plus HID), so its
// configuration descriptor is long. TinyUSB rejects one that does not fit.
#define CFG_TUH_ENUMERATION_BUFSIZE 512
#define CFG_TUH_HID_EPIN_BUFSIZE 64
#define CFG_TUH_HID_EPOUT_BUFSIZE 64

#endif
