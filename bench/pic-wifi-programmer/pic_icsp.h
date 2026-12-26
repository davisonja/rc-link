// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Low-voltage in-circuit serial programming of the PIC16(L)F1826/27, after
// the Microchip programming specification DS41390D. Plain C: the pins are
// reached through pic_hal_t, so the same code runs against a simulated
// device in the host tests (test/test_pic_icsp.c).
//
// Low-voltage entry only works while the device's LVP configuration bit is
// set, which is how it leaves the factory. It cannot be cleared from
// low-voltage mode, and this code never asks for that.
#ifndef PIC_ICSP_H
#define PIC_ICSP_H

#include <stdbool.h>
#include <stdint.h>

#include "pic_image.h"

#if defined(__cplusplus)
extern "C" {
#endif

typedef struct {
    void* context;
    void (*clock)(void* context, bool high);       // ICSPCLK
    void (*data_drive)(void* context, bool drive); // false: ICSPDAT as input
    void (*data_out)(void* context, bool high);
    bool (*data_in)(void* context);
    void (*mclr)(void* context, bool low);         // false: released (pulled up)
    void (*delay_us)(void* context, uint32_t microseconds);
} pic_hal_t;

typedef enum {
    PIC_OK = 0,
    PIC_NO_DEVICE,        // device ID read as all ones or all zeros
    PIC_UNKNOWN_DEVICE,   // an ID that is not one of the four supported
    PIC_WRONG_DEVICE,     // HEX file was built for a different device
    PIC_IMAGE_TOO_BIG,    // program words beyond this device's memory
    PIC_VERIFY_PROGRAM,
    PIC_VERIFY_USER_ID,
    PIC_VERIFY_CONFIG,
    PIC_VERIFY_EEPROM,
} pic_status_t;

typedef struct {
    uint16_t device_id;     // as read, revision included
    uint8_t revision;
    const char* name;       // "PIC16F1827", or NULL if not recognised
    uint16_t program_words; // size of program memory
    uint16_t config2_mask;  // implemented bits of Configuration Word 2
    uint16_t user_id[PIC_USER_IDS];
    uint16_t config[PIC_CONFIG_WORDS];
    uint16_t calibration[2];
} pic_device_t;

typedef struct {
    pic_status_t status;
    // For the verify failures: where, and what was expected and read.
    uint16_t address;
    uint16_t expected;
    uint16_t actual;
    // The file asked for low-voltage programming to be turned off; it was
    // left on (see above).
    bool lvp_kept_on;
} pic_result_t;

// Reads the device ID, user IDs, Configuration and Calibration Words. The
// device is held in reset meanwhile and runs again afterwards.
pic_status_t pic_identify(const pic_hal_t* hal, pic_device_t* device);

// Erases the device (program memory, Configuration Words, user IDs and data
// EEPROM), writes the image and reads everything back. The device runs again
// afterwards.
pic_status_t pic_program(const pic_hal_t* hal, const pic_image_t* image,
                         pic_device_t* device, pic_result_t* result);

// Erases the device and leaves it blank.
pic_status_t pic_erase(const pic_hal_t* hal, pic_device_t* device);

// Holds the device in reset briefly and lets it run again.
void pic_reset(const pic_hal_t* hal);

const char* pic_status_text(pic_status_t status);

#if defined(__cplusplus)
}
#endif

#endif
