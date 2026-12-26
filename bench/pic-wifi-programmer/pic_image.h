// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// What is to be written to a PIC16(L)F1826/27: program words, user IDs,
// Configuration Words and data EEPROM, read from an Intel HEX file.
// Plain C with no hardware dependencies; tested on the host (test/run.sh).
//
// Addresses follow the Microchip programming specification DS41390D,
// section 7: the HEX file holds two bytes per word, low byte first, so a HEX
// address is twice the word address; data EEPROM is at HEX 1E000h, one byte
// per word.
#ifndef PIC_IMAGE_H
#define PIC_IMAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

#define PIC_PROGRAM_WORDS_MAX 4096u  // PIC16(L)F1827; the 1826 has 2048.
#define PIC_EEPROM_BYTES 256u
#define PIC_USER_IDS 4u
#define PIC_CONFIG_WORDS 2u
#define PIC_WORD_MASK 0x3fffu

// Word addresses in configuration memory.
#define PIC_ADDR_USER_ID 0x8000u
#define PIC_ADDR_DEVICE_ID 0x8006u
#define PIC_ADDR_CONFIG1 0x8007u
#define PIC_ADDR_CONFIG2 0x8008u
#define PIC_ADDR_EEPROM 0xf000u  // HEX file only.

typedef struct {
    uint16_t program[PIC_PROGRAM_WORDS_MAX];
    uint8_t program_present[PIC_PROGRAM_WORDS_MAX / 8u];
    uint16_t user_id[PIC_USER_IDS];
    uint8_t user_id_present;  // bit per location
    uint16_t config[PIC_CONFIG_WORDS];
    uint8_t config_present;   // bit per word
    uint8_t eeprom[PIC_EEPROM_BYTES];
    uint8_t eeprom_present[PIC_EEPROM_BYTES / 8u];
    bool has_device_id;       // the file names the device it was built for
    uint16_t device_id;

    // Totals, for reporting.
    uint16_t program_words;
    uint16_t program_highest;  // highest word address present
    uint16_t eeprom_bytes;

    // Parser state.
    char line[600];
    size_t line_length;
    uint32_t line_number;
    uint32_t upper_address;
    bool ended;        // the end-of-file record was seen
    const char* error; // first error, or NULL
    uint32_t error_line;
} pic_image_t;

void pic_image_init(pic_image_t* image);
// Feeds part of a HEX file. Returns false once an error has been found.
bool pic_image_feed(pic_image_t* image, const char* text, size_t length);
// Call after the last pic_image_feed. Returns false, with image->error set,
// if the file was bad or incomplete.
bool pic_image_finish(pic_image_t* image);

static inline bool pic_image_has_program(const pic_image_t* image,
                                         uint16_t address) {
    return (image->program_present[address / 8u] >> (address % 8u)) & 1u;
}
static inline bool pic_image_has_eeprom(const pic_image_t* image,
                                        uint16_t address) {
    return (image->eeprom_present[address / 8u] >> (address % 8u)) & 1u;
}

#if defined(__cplusplus)
}
#endif

#endif
