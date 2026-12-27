// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "pic_icsp.h"

#include <stddef.h>
#include <string.h>

// Section and table numbers are those of DS41390D.

// Commands (Table 4-1). Six bits, least significant first.
#define CMD_LOAD_CONFIGURATION 0x00u
#define CMD_LOAD_PROGRAM 0x02u
#define CMD_LOAD_DATA 0x03u
#define CMD_READ_PROGRAM 0x04u
#define CMD_READ_DATA 0x05u
#define CMD_INCREMENT_ADDRESS 0x06u
#define CMD_RESET_ADDRESS 0x16u
#define CMD_BEGIN_INTERNALLY_TIMED 0x08u
#define CMD_BULK_ERASE_PROGRAM 0x09u
#define CMD_BULK_ERASE_DATA 0x0bu

// "MCHP", sent least significant bit first, then one more clock (4.2,
// Figure 8-9).
#define LVP_KEY 0x4d434850u

// Timing (Table 8-1), each with margin over the stated minimum or maximum.
#define HALF_CLOCK_US 2u      // TCKL, TCKH, TDS, TDH: 100 ns minimum.
#define T_DLY_US 2u           // TDLY: 1 us minimum.
#define T_ENTH_US 1000u       // TENTH: 250 us minimum.
#define T_ERAB_US 6000u       // TERAB: 5 ms maximum.
#define T_PINT_PROGRAM_US 3000u  // TPINT, program memory: 2.5 ms maximum.
#define T_PINT_CONFIG_US 6000u   // TPINT, Configuration Words and EEPROM: 5 ms.
#define T_EXIT_US 100u        // TEXIT: 1 us minimum.
#define RESET_PULSE_US 20000u

// Program memory write latches on the 1826/27 (Table 4-2).
#define LATCHES 8u

#define LVP_BIT 0x2000u  // Configuration Word 2, bit 13 (Register 3-3).
#define CONFIG1_MASK 0x3fffu  // Table 7-1.
#define DEVICE_ID_MASK 0x3fe0u  // DEV<8:0> in bits 13-5 (Register 3-1).

typedef struct {
    uint16_t id;
    const char* name;
    uint16_t program_words;
    uint16_t config2_mask;  // Table 7-1.
} known_device_t;

// Table 3-1.
static const known_device_t KNOWN[] = {
    {0x2780u, "PIC16F1826", 2048u, 0x3713u},
    {0x27a0u, "PIC16F1827", 4096u, 0x3713u},
    {0x2880u, "PIC16LF1826", 2048u, 0x3703u},
    {0x28a0u, "PIC16LF1827", 4096u, 0x3703u},
};

static void wait(const pic_hal_t* hal, uint32_t microseconds) {
    hal->delay_us(hal->context, microseconds);
}

// Data changes on the rising edge of the clock and is latched on the falling
// edge (4.0).
static void send_bits(const pic_hal_t* hal, uint32_t value, unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
        hal->clock(hal->context, true);
        hal->data_out(hal->context, ((value >> i) & 1u) != 0);
        wait(hal, HALF_CLOCK_US);
        hal->clock(hal->context, false);
        wait(hal, HALF_CLOCK_US);
    }
}

static void command(const pic_hal_t* hal, uint8_t code) {
    send_bits(hal, code, 6);
    wait(hal, T_DLY_US);
}

// Sixteen clocks: a start bit, fourteen data bits, a stop bit (4.3).
static void load(const pic_hal_t* hal, uint8_t code, uint16_t word) {
    command(hal, code);
    send_bits(hal, (uint32_t)(word & PIC_WORD_MASK) << 1, 16);
    wait(hal, T_DLY_US);
}

static uint16_t read_word(const pic_hal_t* hal, uint8_t code) {
    command(hal, code);
    hal->data_drive(hal->context, false);
    uint32_t value = 0;
    for (unsigned i = 0; i < 16; ++i) {
        hal->clock(hal->context, true);
        wait(hal, HALF_CLOCK_US);
        // The device puts each bit out on the rising edge (TCO 80 ns).
        if (hal->data_in(hal->context)) value |= 1u << i;
        hal->clock(hal->context, false);
        wait(hal, HALF_CLOCK_US);
    }
    hal->data_out(hal->context, false);
    hal->data_drive(hal->context, true);
    wait(hal, T_DLY_US);
    return (uint16_t)((value >> 1) & PIC_WORD_MASK);
}

static void increment(const pic_hal_t* hal, unsigned count) {
    for (unsigned i = 0; i < count; ++i) command(hal, CMD_INCREMENT_ADDRESS);
}

static void enter(const pic_hal_t* hal) {
    hal->clock(hal->context, false);
    hal->data_out(hal->context, false);
    hal->data_drive(hal->context, true);
    // A falling edge on MCLR whatever state it was left in.
    hal->mclr(hal->context, false);
    wait(hal, T_ENTH_US);
    hal->mclr(hal->context, true);
    wait(hal, T_ENTH_US);
    send_bits(hal, LVP_KEY, 32);
    send_bits(hal, 0, 1);  // The 33rd clock.
    wait(hal, T_ENTH_US);
}

static void leave(const pic_hal_t* hal) {
    hal->clock(hal->context, false);
    hal->data_out(hal->context, false);
    wait(hal, T_EXIT_US);
    hal->data_drive(hal->context, false);
    hal->mclr(hal->context, false);
}

// Reads configuration memory 8000h-800Ah. Leaves the address at 800Ah.
static pic_status_t read_device(const pic_hal_t* hal, pic_device_t* device) {
    memset(device, 0, sizeof(*device));
    load(hal, CMD_LOAD_CONFIGURATION, PIC_WORD_MASK);  // Address 8000h.
    uint16_t words[11];
    for (unsigned i = 0; i < 11; ++i) {
        words[i] = read_word(hal, CMD_READ_PROGRAM);
        if (i < 10) increment(hal, 1);
    }
    memcpy(device->user_id, &words[0], sizeof(device->user_id));
    device->device_id = words[6];
    device->revision = (uint8_t)(words[6] & 0x1fu);
    device->config[0] = words[7];
    device->config[1] = words[8];
    device->calibration[0] = words[9];
    device->calibration[1] = words[10];
    if (device->device_id == PIC_WORD_MASK || device->device_id == 0) {
        return PIC_NO_DEVICE;
    }
    for (size_t i = 0; i < sizeof(KNOWN) / sizeof(KNOWN[0]); ++i) {
        if ((device->device_id & DEVICE_ID_MASK) == KNOWN[i].id) {
            device->name = KNOWN[i].name;
            device->program_words = KNOWN[i].program_words;
            device->config2_mask = KNOWN[i].config2_mask;
            return PIC_OK;
        }
    }
    return PIC_UNKNOWN_DEVICE;
}

// Figure 5-8. With the address in configuration memory the bulk erase also
// clears the user IDs (4.3.11). Calibration Words are not affected (3.4).
static void erase_all(const pic_hal_t* hal) {
    load(hal, CMD_LOAD_CONFIGURATION, PIC_WORD_MASK);
    command(hal, CMD_BULK_ERASE_PROGRAM);
    wait(hal, T_ERAB_US);
    command(hal, CMD_BULK_ERASE_DATA);
    wait(hal, T_ERAB_US);
    command(hal, CMD_RESET_ADDRESS);
}

static bool group_has_data(const pic_image_t* image, uint16_t start) {
    for (uint16_t i = 0; i < LATCHES; ++i) {
        if (pic_image_has_program(image, (uint16_t)(start + i))) return true;
    }
    return false;
}

static pic_status_t verify_failed(pic_result_t* result, pic_status_t status,
                                  uint16_t address, uint16_t expected,
                                  uint16_t actual) {
    result->status = status;
    result->address = address;
    result->expected = expected;
    result->actual = actual;
    return status;
}

// Figures 5-2 and 5-4: eight words at a time, aligned to the latches.
// Expects the address at 0000h.
static pic_status_t write_program(const pic_hal_t* hal,
                                  const pic_image_t* image, uint16_t size,
                                  pic_result_t* result) {
    for (uint16_t start = 0; start < size; start = (uint16_t)(start + LATCHES)) {
        if (!group_has_data(image, start)) {
            increment(hal, LATCHES);
            continue;
        }
        for (uint16_t i = 0; i < LATCHES; ++i) {
            // Words the file does not mention are written as erased.
            load(hal, CMD_LOAD_PROGRAM, image->program[start + i]);
            if (i + 1u < LATCHES) increment(hal, 1);
        }
        command(hal, CMD_BEGIN_INTERNALLY_TIMED);
        wait(hal, T_PINT_PROGRAM_US);
        increment(hal, 1);
    }
    command(hal, CMD_RESET_ADDRESS);
    for (uint16_t address = 0; address < size; ++address) {
        if (pic_image_has_program(image, address)) {
            const uint16_t actual = read_word(hal, CMD_READ_PROGRAM);
            if (actual != image->program[address]) {
                return verify_failed(result, PIC_VERIFY_PROGRAM, address,
                                     image->program[address], actual);
            }
        }
        increment(hal, 1);
    }
    return PIC_OK;
}

// Data EEPROM, a byte at a time (Figures 5-6 and 5-7). Internally timed
// programming erases each byte first (4.3.8).
static pic_status_t write_eeprom(const pic_hal_t* hal,
                                 const pic_image_t* image,
                                 pic_result_t* result) {
    command(hal, CMD_RESET_ADDRESS);
    for (uint16_t address = 0; address < PIC_EEPROM_BYTES; ++address) {
        if (pic_image_has_eeprom(image, address)) {
            load(hal, CMD_LOAD_DATA, image->eeprom[address]);
            command(hal, CMD_BEGIN_INTERNALLY_TIMED);
            wait(hal, T_PINT_CONFIG_US);
            const uint16_t actual =
                (uint16_t)(read_word(hal, CMD_READ_DATA) & 0xffu);
            if (actual != image->eeprom[address]) {
                return verify_failed(result, PIC_VERIFY_EEPROM, address,
                                     image->eeprom[address], actual);
            }
        }
        increment(hal, 1);
    }
    return PIC_OK;
}

static pic_status_t write_one(const pic_hal_t* hal, uint16_t address,
                              uint16_t value, uint16_t mask,
                              pic_status_t failure, pic_result_t* result) {
    load(hal, CMD_LOAD_PROGRAM, value);
    command(hal, CMD_BEGIN_INTERNALLY_TIMED);
    wait(hal, T_PINT_CONFIG_US);
    const uint16_t actual = read_word(hal, CMD_READ_PROGRAM);
    if ((actual & mask) != (value & mask)) {
        return verify_failed(result, failure, address, value & mask,
                             actual & mask);
    }
    return PIC_OK;
}

// Figure 5-5: user IDs, then the Configuration Words, one word at a time.
// The Configuration Words go last because they can turn on code protection.
static pic_status_t write_configuration(const pic_hal_t* hal,
                                        const pic_image_t* image,
                                        const pic_device_t* device,
                                        pic_result_t* result) {
    load(hal, CMD_LOAD_CONFIGURATION, PIC_WORD_MASK);  // Address 8000h.
    for (uint16_t i = 0; i < PIC_USER_IDS; ++i) {
        if (image->user_id_present & (1u << i)) {
            const pic_status_t status = write_one(
                hal, (uint16_t)(PIC_ADDR_USER_ID + i), image->user_id[i],
                PIC_WORD_MASK, PIC_VERIFY_USER_ID, result);
            if (status != PIC_OK) return status;
        }
        increment(hal, 1);
    }
    increment(hal, 3);  // 8004h -> 8007h.
    for (uint16_t i = 0; i < PIC_CONFIG_WORDS; ++i) {
        if (image->config_present & (1u << i)) {
            uint16_t value = image->config[i];
            uint16_t mask = CONFIG1_MASK;
            if (i == 1) {
                if ((value & LVP_BIT) == 0) result->lvp_kept_on = true;
                value |= LVP_BIT;
                mask = device->config2_mask;
            }
            const pic_status_t status = write_one(
                hal, (uint16_t)(PIC_ADDR_CONFIG1 + i), value, mask,
                PIC_VERIFY_CONFIG, result);
            if (status != PIC_OK) return status;
        }
        increment(hal, 1);
    }
    return PIC_OK;
}

pic_status_t pic_identify(const pic_hal_t* hal, pic_device_t* device) {
    enter(hal);
    const pic_status_t status = read_device(hal, device);
    leave(hal);
    return status;
}

pic_status_t pic_erase(const pic_hal_t* hal, pic_device_t* device) {
    enter(hal);
    const pic_status_t status = read_device(hal, device);
    if (status == PIC_OK) erase_all(hal);
    leave(hal);
    return status;
}

pic_status_t pic_program(const pic_hal_t* hal, const pic_image_t* image,
                         pic_device_t* device, pic_result_t* result) {
    memset(result, 0, sizeof(*result));
    enter(hal);
    pic_status_t status = read_device(hal, device);
    if (status == PIC_OK && image->has_device_id &&
        (image->device_id & DEVICE_ID_MASK) !=
            (device->device_id & DEVICE_ID_MASK)) {
        status = PIC_WRONG_DEVICE;
    }
    if (status == PIC_OK && image->program_words > 0 &&
        image->program_highest >= device->program_words) {
        status = PIC_IMAGE_TOO_BIG;
    }
    if (status == PIC_OK) {
        erase_all(hal);
        status = write_program(hal, image, device->program_words, result);
    }
    if (status == PIC_OK) status = write_eeprom(hal, image, result);
    if (status == PIC_OK) {
        status = write_configuration(hal, image, device, result);
    }
    leave(hal);
    result->status = status;
    return status;
}

void pic_reset(const pic_hal_t* hal) {
    hal->mclr(hal->context, true);
    wait(hal, RESET_PULSE_US);
    hal->mclr(hal->context, false);
}

const char* pic_status_text(pic_status_t status) {
    switch (status) {
        case PIC_OK: return "ok";
        case PIC_NO_DEVICE:
            return "no answer from the device: check wiring and power, and "
                   "that low-voltage programming has not been turned off";
        case PIC_UNKNOWN_DEVICE: return "not a PIC16(L)F1826 or 1827";
        case PIC_WRONG_DEVICE:
            return "the HEX file was built for a different device";
        case PIC_IMAGE_TOO_BIG:
            return "the HEX file has program words beyond this device's memory";
        case PIC_VERIFY_PROGRAM: return "program memory did not verify";
        case PIC_VERIFY_USER_ID: return "user ID did not verify";
        case PIC_VERIFY_CONFIG: return "Configuration Word did not verify";
        case PIC_VERIFY_EEPROM: return "data EEPROM did not verify";
    }
    return "unknown";
}
