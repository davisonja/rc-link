// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "pic_image.h"

#include <string.h>

void pic_image_init(pic_image_t* image) {
    memset(image, 0, sizeof(*image));
    for (size_t i = 0; i < PIC_PROGRAM_WORDS_MAX; ++i) {
        image->program[i] = PIC_WORD_MASK;
    }
    for (size_t i = 0; i < PIC_USER_IDS; ++i) image->user_id[i] = PIC_WORD_MASK;
    for (size_t i = 0; i < PIC_CONFIG_WORDS; ++i) image->config[i] = PIC_WORD_MASK;
    memset(image->eeprom, 0xff, sizeof(image->eeprom));
}

static bool fail(pic_image_t* image, const char* error) {
    if (image->error == NULL) {
        image->error = error;
        image->error_line = image->line_number;
    }
    return false;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Sets one byte of a 14-bit word: the HEX file has the low byte first.
static void set_word_byte(uint16_t* word, bool high, uint8_t value) {
    if (high) {
        *word = (uint16_t)((*word & 0x00ffu) | ((uint16_t)(value & 0x3fu) << 8));
    } else {
        *word = (uint16_t)((*word & 0x3f00u) | value);
    }
}

static bool store(pic_image_t* image, uint32_t byte_address, uint8_t value) {
    const uint32_t word = byte_address >> 1;
    const bool high = (byte_address & 1u) != 0;
    if (word < PIC_PROGRAM_WORDS_MAX) {
        set_word_byte(&image->program[word], high, value);
        image->program_present[word / 8u] |= (uint8_t)(1u << (word % 8u));
        return true;
    }
    if (word < 0x8000u) {
        return fail(image, "address beyond the program memory of these devices");
    }
    if (word < PIC_ADDR_USER_ID + PIC_USER_IDS) {
        const uint32_t index = word - PIC_ADDR_USER_ID;
        set_word_byte(&image->user_id[index], high, value);
        image->user_id_present |= (uint8_t)(1u << index);
        return true;
    }
    if (word == PIC_ADDR_DEVICE_ID) {
        set_word_byte(&image->device_id, high, value);
        image->has_device_id = true;
        return true;
    }
    if (word == PIC_ADDR_CONFIG1 || word == PIC_ADDR_CONFIG2) {
        const uint32_t index = word - PIC_ADDR_CONFIG1;
        set_word_byte(&image->config[index], high, value);
        image->config_present |= (uint8_t)(1u << index);
        return true;
    }
    if (word < 0x8200u) {
        // Reserved and calibration words: never written, so ignored.
        return true;
    }
    if (word >= PIC_ADDR_EEPROM && word < PIC_ADDR_EEPROM + PIC_EEPROM_BYTES) {
        if (!high) {
            const uint32_t index = word - PIC_ADDR_EEPROM;
            image->eeprom[index] = value;
            image->eeprom_present[index / 8u] |= (uint8_t)(1u << (index % 8u));
        }
        return true;
    }
    return fail(image, "address outside program, configuration and EEPROM memory");
}

static bool parse_line(pic_image_t* image) {
    const char* line = image->line;
    size_t length = image->line_length;
    while (length > 0 && (line[length - 1] == '\r' || line[length - 1] == ' ' ||
                          line[length - 1] == '\t')) {
        --length;
    }
    if (length == 0) return true;
    if (image->ended) return fail(image, "data after the end-of-file record");
    if (line[0] != ':') return fail(image, "line does not start with ':'");
    if (length < 11 || (length - 1) % 2 != 0) {
        return fail(image, "record has the wrong length");
    }
    uint8_t bytes[300];
    const size_t count = (length - 1) / 2;
    if (count > sizeof(bytes)) return fail(image, "record too long");
    uint8_t sum = 0;
    for (size_t i = 0; i < count; ++i) {
        const int high = hex_digit(line[1 + i * 2]);
        const int low = hex_digit(line[2 + i * 2]);
        if (high < 0 || low < 0) return fail(image, "not a hexadecimal digit");
        bytes[i] = (uint8_t)((high << 4) | low);
        sum = (uint8_t)(sum + bytes[i]);
    }
    if (sum != 0) return fail(image, "record checksum is wrong");
    const size_t data_length = bytes[0];
    if (count != data_length + 5) return fail(image, "record has the wrong length");
    const uint32_t offset = ((uint32_t)bytes[1] << 8) | bytes[2];
    const uint8_t* data = &bytes[4];
    switch (bytes[3]) {
        case 0x00:
            for (size_t i = 0; i < data_length; ++i) {
                if (!store(image, image->upper_address + offset + (uint32_t)i,
                           data[i])) {
                    return false;
                }
            }
            return true;
        case 0x01:
            image->ended = true;
            return true;
        case 0x04:
            if (data_length != 2) return fail(image, "bad extended address record");
            image->upper_address = (((uint32_t)data[0] << 8) | data[1]) << 16;
            return true;
        default:
            return fail(image, "record type not supported");
    }
}

bool pic_image_feed(pic_image_t* image, const char* text, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        if (image->error != NULL) return false;
        if (text[i] == '\n') {
            ++image->line_number;
            if (!parse_line(image)) return false;
            image->line_length = 0;
        } else if (image->line_length < sizeof(image->line)) {
            image->line[image->line_length++] = text[i];
        } else {
            ++image->line_number;
            return fail(image, "line too long");
        }
    }
    return image->error == NULL;
}

bool pic_image_finish(pic_image_t* image) {
    if (image->error != NULL) return false;
    if (image->line_length > 0) {  // Last line without a newline.
        ++image->line_number;
        if (!parse_line(image)) return false;
        image->line_length = 0;
    }
    if (!image->ended) return fail(image, "no end-of-file record: file incomplete");
    image->program_words = 0;
    image->program_highest = 0;
    for (uint16_t i = 0; i < PIC_PROGRAM_WORDS_MAX; ++i) {
        if (pic_image_has_program(image, i)) {
            ++image->program_words;
            image->program_highest = i;
        }
    }
    image->eeprom_bytes = 0;
    for (uint16_t i = 0; i < PIC_EEPROM_BYTES; ++i) {
        if (pic_image_has_eeprom(image, i)) ++image->eeprom_bytes;
    }
    if (image->program_words == 0 && image->config_present == 0 &&
        image->eeprom_bytes == 0 && image->user_id_present == 0) {
        return fail(image, "file holds nothing to program");
    }
    return true;
}
