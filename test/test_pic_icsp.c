// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Host tests for bench/pic-wifi-programmer: the HEX reader (pic_image.c) and
// the programming protocol (pic_icsp.c), run against a simulated
// PIC16(L)F1826/27 that follows the Microchip programming specification
// DS41390D and objects to anything the specification does not allow,
// including clocking it before a write or erase has had its time.
// Run with ./run.sh.
#include <stdio.h>
#include <string.h>

#include "pic_icsp.h"
#include "pic_image.h"

static int failures;
static int checks;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; \
    printf("FAIL %s:%d: %s\n", __func__, __LINE__, #x); } } while (0)

// --- Simulated device ---------------------------------------------------------

enum { RUNNING, KEY, PROGRAM };
enum { COMMAND, DATA_IN, DATA_OUT };
enum { LOADED_NONE, LOADED_PROGRAM, LOADED_DATA };

typedef struct {
    // Configuration of the simulation.
    uint16_t device_id;
    uint16_t program_size;
    bool lvp_enabled;
    int fault_address;  // a program word with bit 0 stuck high, or -1
    // Pins.
    bool clock;
    bool mclr_low;
    bool host_drive;
    bool host_data;
    bool device_drive;
    bool device_data;
    // State.
    uint64_t now_us;
    uint64_t busy_until;
    uint64_t last_fall;
    int mode;
    int phase;
    uint64_t shift;
    unsigned count;
    uint8_t current;
    uint16_t out;
    uint16_t pc;
    int loaded;
    uint16_t latch[8];
    uint8_t latch_loaded;
    uint16_t config_latch;
    uint8_t data_latch;
    // Memory.
    uint16_t program[4096];
    uint16_t config[11];  // 8000h-800Ah
    uint8_t eeprom[256];
    // What went wrong, if anything.
    const char* violation;
    unsigned bulk_erases;
} sim_t;

static void violate(sim_t* sim, const char* what) {
    if (sim->violation == NULL) sim->violation = what;
}

static void sim_init(sim_t* sim, uint16_t device_id, uint16_t program_size) {
    memset(sim, 0, sizeof(*sim));
    sim->device_id = device_id;
    sim->program_size = program_size;
    sim->lvp_enabled = true;
    sim->fault_address = -1;
    for (int i = 0; i < 4096; ++i) sim->program[i] = 0x3fff;
    for (int i = 0; i < 11; ++i) sim->config[i] = 0x3fff;
    sim->config[6] = device_id;
    sim->config[9] = 0x1234;   // Calibration Words: must survive everything.
    sim->config[10] = 0x0abc;
    memset(sim->eeprom, 0xff, sizeof(sim->eeprom));
    sim->now_us = 1000;
}

static uint16_t sim_read_program(const sim_t* sim) {
    if (sim->pc < 0x8000) return sim->program[sim->pc % sim->program_size];
    const unsigned index = sim->pc - 0x8000u;
    return index < 11 ? sim->config[index] : 0x3fff;
}

static void sim_execute(sim_t* sim, uint16_t word) {
    switch (sim->current) {
        case 0x00:
            sim->pc = 0x8000;
            sim->config_latch = word;
            sim->loaded = LOADED_PROGRAM;
            break;
        case 0x02:
            if (sim->pc < 0x8000) {
                sim->latch[sim->pc & 7u] = word;
                sim->latch_loaded |= (uint8_t)(1u << (sim->pc & 7u));
            } else {
                sim->config_latch = word;
            }
            sim->loaded = LOADED_PROGRAM;
            break;
        case 0x03:
            sim->data_latch = (uint8_t)word;
            sim->loaded = LOADED_DATA;
            break;
        case 0x06:
            sim->pc = sim->pc == 0x7fff ? 0 : sim->pc == 0xffff ? 0x8000
                                            : (uint16_t)(sim->pc + 1);
            break;
        case 0x16:
            sim->pc = 0;
            break;
        case 0x08:
            if (sim->loaded == LOADED_NONE) {
                violate(sim, "begin programming with nothing loaded");
            } else if (sim->loaded == LOADED_DATA) {
                sim->eeprom[sim->pc & 0xffu] = sim->data_latch;
                sim->busy_until = sim->now_us + 5000;
            } else if (sim->pc < 0x8000) {
                const uint16_t row = (uint16_t)((sim->pc % sim->program_size) & ~7u);
                for (unsigned i = 0; i < 8; ++i) {
                    if (sim->latch_loaded & (1u << i)) {
                        // Flash bits only go from one to zero without an erase.
                        sim->program[row + i] &= sim->latch[i];
                        if ((int)(row + i) == sim->fault_address) {
                            sim->program[row + i] |= 1u;
                        }
                    }
                }
                sim->latch_loaded = 0;
                sim->busy_until = sim->now_us + 2500;
            } else {
                const unsigned index = sim->pc - 0x8000u;
                if (index < 4 || index == 7) {
                    sim->config[index] &= sim->config_latch;
                } else if (index == 8) {
                    // LVP cannot be cleared in low-voltage mode, and the
                    // unimplemented bits read as one.
                    sim->config[8] = (uint16_t)(
                        (sim->config[8] & sim->config_latch) | 0x2000u |
                        (0x3fffu & ~0x3713u));
                } else {
                    violate(sim, "write to a reserved configuration address");
                }
                sim->busy_until = sim->now_us + 5000;
            }
            sim->loaded = LOADED_NONE;
            break;
        case 0x09: {
            if (sim->pc > 0x8008) violate(sim, "bulk erase above 8008h");
            const bool data_protected = (sim->config[7] & 0x0100u) == 0;
            for (int i = 0; i < 4096; ++i) sim->program[i] = 0x3fff;
            sim->config[7] = 0x3fff;
            sim->config[8] = 0x3fff;
            if (sim->pc >= 0x8000) {
                for (int i = 0; i < 4; ++i) sim->config[i] = 0x3fff;
            }
            if (data_protected) memset(sim->eeprom, 0xff, sizeof(sim->eeprom));
            sim->busy_until = sim->now_us + 5000;
            ++sim->bulk_erases;
            break;
        }
        case 0x0b:
            memset(sim->eeprom, 0xff, sizeof(sim->eeprom));
            sim->busy_until = sim->now_us + 5000;
            break;
        default:
            violate(sim, "unknown command");
            break;
    }
}

static void sim_falling(sim_t* sim) {
    if (sim->mode == RUNNING) return;
    if (sim->now_us < sim->busy_until) {
        violate(sim, "clocked while a write or erase was in progress");
    }
    if (sim->mode == KEY) {
        if (!sim->host_drive) violate(sim, "key not driven");
        if (sim->count < 32 && sim->host_data) sim->shift |= 1ull << sim->count;
        if (++sim->count == 33) {
            if (sim->lvp_enabled && sim->shift == 0x4d434850ull) {
                sim->mode = PROGRAM;
                sim->phase = COMMAND;
                sim->pc = 0;
                sim->loaded = LOADED_NONE;
                sim->latch_loaded = 0;
            } else {
                sim->mode = RUNNING;
            }
            sim->shift = 0;
            sim->count = 0;
        }
        return;
    }
    if (sim->phase == DATA_OUT) {
        if (++sim->count == 16) {
            sim->device_drive = false;
            sim->phase = COMMAND;
            sim->count = 0;
            sim->last_fall = sim->now_us;
        }
        return;
    }
    if (!sim->host_drive) violate(sim, "host not driving data it is sending");
    if (sim->host_data) sim->shift |= 1ull << sim->count;
    ++sim->count;
    if (sim->phase == COMMAND && sim->count == 6) {
        sim->current = (uint8_t)sim->shift;
        sim->shift = 0;
        sim->count = 0;
        sim->last_fall = sim->now_us;
        if (sim->current == 0x00 || sim->current == 0x02 || sim->current == 0x03) {
            sim->phase = DATA_IN;
        } else if (sim->current == 0x04 || sim->current == 0x05) {
            sim->out = sim->current == 0x04 ? sim_read_program(sim)
                                            : sim->eeprom[sim->pc & 0xffu];
            sim->phase = DATA_OUT;
        } else {
            sim_execute(sim, 0);
        }
    } else if (sim->phase == DATA_IN && sim->count == 16) {
        if ((sim->shift & 1u) || (sim->shift & 0x8000u)) {
            violate(sim, "start or stop bit not zero");
        }
        const uint16_t word = (uint16_t)((sim->shift >> 1) & 0x3fffu);
        sim->shift = 0;
        sim->count = 0;
        sim->phase = COMMAND;
        sim->last_fall = sim->now_us;
        sim_execute(sim, word);
    }
}

static void sim_rising(sim_t* sim) {
    if (sim->mode != PROGRAM) return;
    if (sim->count == 0 && sim->now_us - sim->last_fall < 1) {
        violate(sim, "less than TDLY between a command and what follows");
    }
    if (sim->phase == DATA_OUT) {
        if (sim->host_drive) violate(sim, "host driving data during a read");
        sim->device_drive = true;
        sim->device_data = sim->count >= 1 && sim->count <= 14
            ? ((sim->out >> (sim->count - 1)) & 1u) != 0 : false;
    }
}

static void hal_clock(void* context, bool high) {
    sim_t* sim = context;
    if (high == sim->clock) return;
    sim->clock = high;
    if (high) sim_rising(sim); else sim_falling(sim);
}
static void hal_data_drive(void* context, bool drive) {
    ((sim_t*)context)->host_drive = drive;
}
static void hal_data_out(void* context, bool high) {
    ((sim_t*)context)->host_data = high;
}
static bool hal_data_in(void* context) {
    const sim_t* sim = context;
    if (sim->device_drive) return sim->device_data;
    return sim->host_drive ? sim->host_data : true;  // Floats high.
}
static void hal_mclr(void* context, bool low) {
    sim_t* sim = context;
    if (low && !sim->mclr_low) {
        sim->mode = KEY;
        sim->shift = 0;
        sim->count = 0;
        sim->device_drive = false;
        sim->busy_until = sim->now_us + 250;  // TENTH.
    } else if (!low) {
        sim->mode = RUNNING;
        sim->device_drive = false;
    }
    sim->mclr_low = low;
}
static void hal_delay(void* context, uint32_t microseconds) {
    ((sim_t*)context)->now_us += microseconds;
}

static pic_hal_t hal_for(sim_t* sim) {
    pic_hal_t hal = {sim, hal_clock, hal_data_drive, hal_data_out, hal_data_in,
                     hal_mclr, hal_delay};
    return hal;
}

// --- HEX text -----------------------------------------------------------------

static char hex_text[40000];

static void hex_record(uint8_t type, uint16_t offset, const uint8_t* data,
                       unsigned length) {
    char* out = hex_text + strlen(hex_text);
    char* const end = hex_text + sizeof(hex_text);
    uint8_t sum = (uint8_t)(length + (offset >> 8) + (offset & 0xff) + type);
    out += snprintf(out, (size_t)(end - out), ":%02X%04X%02X", length, offset,
                    type);
    for (unsigned i = 0; i < length; ++i) {
        out += snprintf(out, (size_t)(end - out), "%02X", data[i]);
        sum = (uint8_t)(sum + data[i]);
    }
    snprintf(out, (size_t)(end - out), "%02X\r\n", (uint8_t)(0u - sum));
}
static void hex_upper(uint16_t upper) {
    const uint8_t data[2] = {(uint8_t)(upper >> 8), (uint8_t)upper};
    hex_record(0x04, 0, data, 2);
}
static void hex_words(uint32_t word_address, const uint16_t* words,
                      unsigned count) {
    uint8_t data[64];
    for (unsigned i = 0; i < count; ++i) {
        data[i * 2] = (uint8_t)words[i];
        data[i * 2 + 1] = (uint8_t)(words[i] >> 8);
    }
    hex_record(0x00, (uint16_t)(word_address * 2u), data, count * 2);
}
static void hex_end(void) { hex_record(0x01, 0, NULL, 0); }

static uint16_t pattern(unsigned address) {
    return (uint16_t)((address * 2654435761u >> 7) & 0x3fffu);
}

// A file like a compiler's: code at the reset vector, a block that starts
// and ends part-way through a row of latches, the last word of a 4 K
// device, user IDs, both Configuration Words and some EEPROM.
static void typical_hex(bool last_word, uint16_t config2) {
    hex_text[0] = '\0';
    uint16_t words[16];
    hex_upper(0);
    for (unsigned base = 0; base < 32; base += 16) {
        for (unsigned i = 0; i < 16; ++i) words[i] = pattern(base + i);
        hex_words(base, words, base == 16 ? 5 : 16);  // 0..20
    }
    for (unsigned i = 0; i < 11; ++i) words[i] = pattern(0x7fb + i);
    hex_words(0x7fb, words, 11);  // 7FBh..805h
    if (last_word) {
        words[0] = pattern(4095);
        hex_words(4095, words, 1);
    }
    hex_upper(1);
    const uint16_t ids[4] = {0x0001, 0x0002, 0x0003, 0x007f};
    hex_words(0x8000 - 0x8000, ids, 4);
    const uint16_t config[2] = {0x3fe4, config2};
    hex_words(0x8007 - 0x8000, config, 2);
    hex_record(0x00, 0xe000, (const uint8_t*)"\xa5\x00\x00\x00\x42\x00", 6);
    hex_end();
}

static pic_image_t image;

static bool load_hex(void) {
    pic_image_init(&image);
    pic_image_feed(&image, hex_text, strlen(hex_text));
    return pic_image_finish(&image);
}

static bool in_typical(unsigned address, bool last_word) {
    return address <= 20 || (address >= 0x7fb && address <= 0x805) ||
           (last_word && address == 4095);
}

// --- Tests --------------------------------------------------------------------

static void reads_a_hex_file(void) {
    typical_hex(true, 0x3fff);
    CHECK(load_hex());
    CHECK(image.error == NULL);
    CHECK(image.program_words == 21 + 11 + 1);
    CHECK(image.program_highest == 4095);
    CHECK(image.program[0] == pattern(0) && image.program[20] == pattern(20));
    CHECK(!pic_image_has_program(&image, 21));
    CHECK(image.program[21] == 0x3fff);
    CHECK(image.program[0x805] == pattern(0x805));
    CHECK(image.user_id_present == 0x0f && image.user_id[3] == 0x007f);
    CHECK(image.config_present == 0x03 && image.config[0] == 0x3fe4);
    CHECK(image.eeprom_bytes == 3 && image.eeprom[0] == 0xa5 &&
          image.eeprom[2] == 0x42);
    CHECK(!image.has_device_id);

    // The same file arriving a byte at a time, as it does over the network.
    static pic_image_t slow;
    pic_image_init(&slow);
    for (size_t i = 0; i < strlen(hex_text); ++i) {
        pic_image_feed(&slow, &hex_text[i], 1);
    }
    CHECK(pic_image_finish(&slow));
    CHECK(memcmp(slow.program, image.program, sizeof(image.program)) == 0);
    CHECK(memcmp(slow.eeprom, image.eeprom, sizeof(image.eeprom)) == 0);
    CHECK(slow.config[1] == image.config[1]);
}

static void rejects_bad_hex_files(void) {
    typical_hex(true, 0x3fff);
    hex_text[20] = hex_text[20] == '0' ? '1' : '0';  // Corrupt one digit.
    CHECK(!load_hex());
    CHECK(image.error != NULL && image.error_line == 2);

    typical_hex(true, 0x3fff);
    *strstr(hex_text, ":00000001FF") = '\0';  // Cut off before the end.
    CHECK(!load_hex());

    hex_text[0] = '\0';
    hex_upper(0);
    const uint16_t word = 0x1234;
    hex_words(0x1000, &word, 1);  // Beyond 4 K words.
    hex_end();
    CHECK(!load_hex());

    hex_text[0] = '\0';
    hex_end();
    CHECK(!load_hex());  // Nothing to program.

    snprintf(hex_text, sizeof(hex_text), "garbage\n");
    CHECK(!load_hex());
}

static void identifies_the_device(void) {
    static sim_t sim;
    sim_init(&sim, 0x27a0 | 0x05, 4096);
    sim.config[0] = 0x0011;
    sim.config[7] = 0x3fe4;
    pic_hal_t hal = hal_for(&sim);
    pic_device_t device;
    CHECK(pic_identify(&hal, &device) == PIC_OK);
    CHECK(strcmp(device.name, "PIC16F1827") == 0);
    CHECK(device.revision == 5 && device.program_words == 4096);
    CHECK(device.user_id[0] == 0x0011 && device.config[0] == 0x3fe4);
    CHECK(device.calibration[0] == 0x1234 && device.calibration[1] == 0x0abc);
    CHECK(sim.violation == NULL);
    CHECK(sim.mode == RUNNING && !sim.mclr_low && !sim.host_drive);

    sim_init(&sim, 0x2880, 2048);
    CHECK(pic_identify(&hal, &device) == PIC_OK);
    CHECK(strcmp(device.name, "PIC16LF1826") == 0);
    CHECK(device.program_words == 2048 && device.config2_mask == 0x3703);

    sim_init(&sim, 0x2700, 4096);  // A PIC12F1822.
    CHECK(pic_identify(&hal, &device) == PIC_UNKNOWN_DEVICE);

    sim_init(&sim, 0x27a0, 4096);
    sim.lvp_enabled = false;  // Never enters programming mode.
    CHECK(pic_identify(&hal, &device) == PIC_NO_DEVICE);
    CHECK(!sim.mclr_low && !sim.host_drive);
}

static void check_programmed(const sim_t* sim, bool last_word) {
    for (unsigned i = 0; i < sim->program_size; ++i) {
        const uint16_t expected =
            in_typical(i, last_word) ? pattern(i) : 0x3fff;
        if (sim->program[i] != expected) {
            CHECK(sim->program[i] == expected);
            printf("  at %04Xh\n", i);
            return;
        }
    }
    CHECK(sim->config[0] == 0x0001 && sim->config[3] == 0x007f);
    CHECK(sim->config[7] == 0x3fe4);
    CHECK(sim->eeprom[0] == 0xa5 && sim->eeprom[1] == 0x00 &&
          sim->eeprom[2] == 0x42 && sim->eeprom[3] == 0xff);
    CHECK(sim->config[9] == 0x1234 && sim->config[10] == 0x0abc);
    CHECK(sim->config[6] == sim->device_id);
}

static void programs_a_blank_device(void) {
    static sim_t sim;
    sim_init(&sim, 0x27a3, 4096);
    pic_hal_t hal = hal_for(&sim);
    typical_hex(true, 0x3eff);
    CHECK(load_hex());
    pic_device_t device;
    pic_result_t result;
    CHECK(pic_program(&hal, &image, &device, &result) == PIC_OK);
    CHECK(result.status == PIC_OK && !result.lvp_kept_on);
    CHECK(sim.violation == NULL);
    if (sim.violation != NULL) printf("  %s\n", sim.violation);
    check_programmed(&sim, true);
    CHECK(sim.config[8] == (0x3eff | (0x3fff & ~0x3713)));
    CHECK(sim.mode == RUNNING && !sim.mclr_low && !sim.host_drive);
    // About 0.2 s of waiting for this file: the time the device needs.
    CHECK(sim.now_us < 500000);
}

static void reprograms_a_used_protected_device(void) {
    static sim_t sim;
    sim_init(&sim, 0x27a0, 4096);
    for (int i = 0; i < 4096; ++i) sim.program[i] = (uint16_t)(i * 7 & 0x3fff);
    for (int i = 0; i < 4; ++i) sim.config[i] = 0x0000;
    sim.config[7] = 0x3e7f;  // Code and data protection on.
    sim.config[8] = 0x2000;
    memset(sim.eeprom, 0x55, sizeof(sim.eeprom));
    pic_hal_t hal = hal_for(&sim);
    typical_hex(true, 0x3fff);
    CHECK(load_hex());
    pic_device_t device;
    pic_result_t result;
    CHECK(pic_program(&hal, &image, &device, &result) == PIC_OK);
    CHECK(sim.violation == NULL);
    check_programmed(&sim, true);
}

static void keeps_low_voltage_programming_on(void) {
    static sim_t sim;
    sim_init(&sim, 0x27a0, 4096);
    pic_hal_t hal = hal_for(&sim);
    typical_hex(true, 0x1eff);  // Bit 13 clear: the file asks for LVP off.
    CHECK(load_hex());
    pic_device_t device;
    pic_result_t result;
    CHECK(pic_program(&hal, &image, &device, &result) == PIC_OK);
    CHECK(result.lvp_kept_on);
    CHECK((sim.config[8] & 0x2000) != 0);
    CHECK(sim.violation == NULL);
}

static void refuses_what_does_not_fit(void) {
    static sim_t sim;
    pic_device_t device;
    pic_result_t result;
    pic_hal_t hal = hal_for(&sim);

    // A 4 K image into a 2 K device: nothing is erased.
    sim_init(&sim, 0x2780, 2048);
    sim.program[5] = 0x0123;
    typical_hex(true, 0x3fff);
    CHECK(load_hex());
    CHECK(pic_program(&hal, &image, &device, &result) == PIC_IMAGE_TOO_BIG);
    CHECK(sim.bulk_erases == 0 && sim.program[5] == 0x0123);
    CHECK(!sim.mclr_low);

    // The same file without the last word fits a 2 K device... but 7FBh-805h
    // does not, so it is still refused.
    typical_hex(false, 0x3fff);
    CHECK(load_hex());
    CHECK(pic_program(&hal, &image, &device, &result) == PIC_IMAGE_TOO_BIG);

    // A file that names another device.
    sim_init(&sim, 0x27a0, 4096);
    typical_hex(true, 0x3fff);
    *strstr(hex_text, ":00000001FF") = '\0';
    const uint16_t other = 0x2880;
    hex_words(0x8006 - 0x8000, &other, 1);
    hex_end();
    CHECK(load_hex());
    CHECK(image.has_device_id);
    CHECK(pic_program(&hal, &image, &device, &result) == PIC_WRONG_DEVICE);
    CHECK(sim.bulk_erases == 0);

    // No device at all.
    sim_init(&sim, 0x27a0, 4096);
    sim.lvp_enabled = false;
    typical_hex(true, 0x3fff);
    CHECK(load_hex());
    CHECK(pic_program(&hal, &image, &device, &result) == PIC_NO_DEVICE);
}

static void reports_a_word_that_does_not_verify(void) {
    static sim_t sim;
    sim_init(&sim, 0x27a0, 4096);
    sim.fault_address = 0x802;
    pic_hal_t hal = hal_for(&sim);
    typical_hex(true, 0x3fff);
    CHECK(load_hex());
    CHECK((pattern(0x802) & 1u) == 0);  // So the stuck bit shows.
    pic_device_t device;
    pic_result_t result;
    CHECK(pic_program(&hal, &image, &device, &result) == PIC_VERIFY_PROGRAM);
    CHECK(result.address == 0x802 && result.expected == pattern(0x802) &&
          result.actual == (pattern(0x802) | 1u));
    CHECK(!sim.mclr_low && !sim.host_drive);
}

static void erases(void) {
    static sim_t sim;
    sim_init(&sim, 0x27a0, 4096);
    sim.program[100] = 0;
    sim.config[1] = 0;
    sim.config[7] = 0x3e7f;
    sim.eeprom[9] = 0;
    pic_hal_t hal = hal_for(&sim);
    pic_device_t device;
    CHECK(pic_erase(&hal, &device) == PIC_OK);
    CHECK(sim.program[100] == 0x3fff && sim.config[1] == 0x3fff &&
          sim.config[7] == 0x3fff && sim.eeprom[9] == 0xff);
    CHECK(sim.config[9] == 0x1234);
    CHECK(sim.violation == NULL);

    // Reset: MCLR low for a while, then released.
    const uint64_t before = sim.now_us;
    pic_reset(&hal);
    CHECK(!sim.mclr_low && sim.now_us - before >= 10000);
}

int main(void) {
    reads_a_hex_file();
    rejects_bad_hex_files();
    identifies_the_device();
    programs_a_blank_device();
    reprograms_a_used_protected_device();
    keeps_low_voltage_programming_on();
    refuses_what_does_not_fit();
    reports_a_word_that_does_not_verify();
    erases();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
