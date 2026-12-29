// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Left, straight and right steering on the bench: PIC16F1827, TB6612FNG channel A and
// the stock steering unit. Commands come as single letters on the serial port
// (115200 baud, RX RB1, TX RB2). Nothing moves until told.
//   W      learn: a small wiggle. Needed first, and after a change of speed
//   1 3 5  full left, straight, full right. It goes back if knocked away
//   X      end to end five times, then straight
//   S      stop; so does any other command
//   + -    usual speed; it pushes harder by itself when stuck
//   ?      where it is
//
// Pins (18-pin DIP numbers):
//   RA1 (18) AIN1   RA0 (17) AIN2   RA7 (16) PWMA   RA6 (15) STBY
//   RB0 (6) ORANGE  RB3 (9) GREY    RB4 (10) GREEN  RB5 (11) BLUE
//   RA2 (1) LED, lit while the driver is on
// Each contact wire needs 330R to 1k in series.
//
// The driver pulls its inputs low by itself, so the motor is off whenever the
// PIC is in reset, and the watchdog resets a PIC that stops running this.

#include <stdbool.h>
#include <stdint.h>
#include <xc.h>

#include "steer.h"

#pragma config FOSC = INTOSC, WDTE = ON, PWRTE = ON, MCLRE = ON
#pragma config CP = OFF, CPD = OFF, BOREN = ON, CLKOUTEN = OFF
#pragma config IESO = OFF, FCMEN = OFF
#pragma config WRT = OFF, PLLEN = OFF, STVREN = ON, BORV = LO
#pragma config LVP = ON  // The Wi-Fi programmer needs this.

#define _XTAL_FREQ 16000000

#define ORANGE 0x01
#define GREY 0x08
#define GREEN 0x10
#define BLUE 0x20

static steer_t steer;
static uint8_t level = 6;  // Speed in tenths.

// --- Serial output, queued so that printing never holds up the motor -----------

static char queue[64];
static uint8_t queue_in, queue_out;

static void send_waiting(void) {
    if (queue_in != queue_out && PIR1bits.TXIF) {
        TXREG = queue[queue_out];
        queue_out = (queue_out + 1) & (sizeof queue - 1);
    }
}

static void put(char c) {
    uint8_t next = (queue_in + 1) & (sizeof queue - 1);
    if (next == queue_out) {
        // Full. Wait only when the motor is off; otherwise lose the text.
        if (steer.drive != STEER_OFF) return;
        while (next == queue_out) {
            send_waiting();
            CLRWDT();
        }
    }
    queue[queue_in] = c;
    queue_in = next;
}

static void print(const char* text) {
    while (*text) put(*text++);
}

static void print_number(uint16_t n) {
    char digits[5];
    uint8_t count = 0;
    do {
        digits[count++] = (char)('0' + n % 10);
        n /= 10;
    } while (n);
    while (count) put(digits[--count]);
}

static void end_line(void) { print("\r\n"); }

static void print_zone(uint8_t zone) {
    static const char* const names[] = {"full left",  "part left",
                                        "straight",   "part right",
                                        "full right", "BAD"};
    print(names[zone]);
}

// --- Hardware -------------------------------------------------------------------

static void set_speed(void) {
    steer.base = level * 10;
    print("speed ");
    print_number(level * 10u);
    put('%');
    end_line();
}

static void hardware_begin(void) {
    OSCCON = 0x7A;  // 16 MHz, internal.
    while (!OSCSTATbits.HFIOFS) continue;
    LATA = 0;
    LATB = 0;
    ANSELA = 0x18;  // RA3 and RA4 are spare.
    ANSELB = 0;
    WPUB = ORANGE | GREY | GREEN | BLUE;
    OPTION_REGbits.nWPUEN = 0;

    APFCON0bits.CCP2SEL = 1;  // CCP2 on RA7.
    PR2 = 199;                // 20 kHz.
    CCPR2L = 80;
    CCP2CON = 0x0C;
    T2CON = 0x04;
    PR4 = 249;     // 16 MHz / 4 / 16 / 250 = 1 kHz.
    T4CON = 0x06;
    TRISA = 0x38;  // RA0, 1, 2, 6, 7 outputs.

    SP1BRGL = 34;  // 115200 baud, 0.8 % low.
    SP1BRGH = 0;
    BAUDCON = 0x08;
    TXSTA = 0x24;
    RCSTA = 0x90;
}

// The two moving contacts, GREEN and ORANGE, are pulled low in turn, to see
// which of the others follow.
static uint8_t read_contacts(void) {
    TRISB = (uint8_t)~GREEN;
    __delay_us(100);
    uint8_t green = PORTB;
    TRISB = (uint8_t)~ORANGE;
    __delay_us(100);
    uint8_t orange = PORTB;
    TRISB = 0xFF;
    return steer_decode(!(green & GREY), !(green & BLUE), !(orange & GREY),
                        !(orange & BLUE), !(green & ORANGE));
}

static void drive_motor(steer_drive_t drive) {
    static steer_drive_t now = STEER_OFF;
    CCPR2L = steer.power * 2;  // Of 200.
    if (drive == now) return;
    now = drive;
    LATAbits.LATA6 = 0;  // Off while the direction changes.
    LATAbits.LATA1 = drive == STEER_DRIVE_A || drive == STEER_BRAKE;
    LATAbits.LATA0 = drive == STEER_DRIVE_B || drive == STEER_BRAKE;
    LATAbits.LATA2 = drive != STEER_OFF;
    LATAbits.LATA6 = drive != STEER_OFF;
}

// --- Commands --------------------------------------------------------------------

static void help(void) {
    print("W 1 3 5 X S + - ?\r\n");
}

static void report(void) {
    print("at ");
    print_zone(steer.zone);
    if (steer.learned) {
        print(steer.a_is_left ? ", left A " : ", left B ");
        print_number(steer.straight_ms);
    }
    print(", ");
    set_speed();
}

static void command(char c) {
    if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    if (c == '\r' || c == '\n' || c == ' ') return;
    if (c == '?') {
        report();
        return;
    }
    // Anything else stops it first, and lets go.
    bool was_busy = steer_busy(&steer);
    steer_stop(&steer);
    drive_motor(steer.drive);
    if (was_busy) {
        steer_event(&steer);
        print("stopped\r\n");
    }
    if (c == '1' || c == '3' || c == '5') {
        steer_go(&steer, (uint8_t)(c - '1'));
    } else if (c == 'W') {
        steer_learn(&steer);
    } else if (c == 'X') {
        steer_exercise(&steer);
    } else if (c == '+' || c == '-') {
        if (c == '+' && level < 10) level++;
        if (c == '-' && level > 1) level--;
        steer.learned = false;  // Its timing was at the old speed.
        set_speed();
    } else if (c == 'S') {
        if (!was_busy) print("stopped\r\n");
    } else {
        help();
    }
}

static void tell(steer_event_t event) {
    if (event >= STEER_NO_CHANGE) print("FAULT: ");
    switch (event) {
    case STEER_DONE:
    case STEER_MISSED:
        if (event == STEER_MISSED) print("MISSED, ");
        print("at ");
        print_zone(steer.zone);
        print(", ");
        print_number(steer.took_ms);
        print(" ms ");
        print_number(steer.peak);
        put('%');
        if (steer.backed) {
            print(" backed ");
            print_number(steer.backed);
        }
        end_line();
        break;
    case STEER_NOT_LEARNED:
        print("W first\r\n");
        break;
    case STEER_NO_CHANGE:
        print("no change\r\n");
        break;
    case STEER_TIMEOUT:
        print("stuck at ");
        print_zone(steer.zone);
        end_line();
        break;
    case STEER_WRONG_WAY:
        print("wrong way\r\n");
        break;
    case STEER_BAD_SENSOR:
        print("sensor\r\n");
        break;
    default:
        break;
    }
}

void main(void) {
    bool watchdog = !STATUSbits.nTO;
    hardware_begin();
    steer_init(&steer, 800, 800);
    print("Steering\r\n");
    set_speed();
    if (watchdog) print("WATCHDOG\r\n");
    uint8_t told = 0xFF;
    uint8_t settle = 50;
    while (1) {
        send_waiting();
        if (RCSTAbits.OERR) {
            RCSTAbits.CREN = 0;
            RCSTAbits.CREN = 1;
        }
        if (PIR1bits.RCIF) command(RCREG);
        if (!PIR3bits.TMR4IF) continue;
        PIR3bits.TMR4IF = 0;
        CLRWDT();
        drive_motor(steer_tick(&steer, read_contacts()));
        tell(steer_event(&steer));
        if (settle) {
            settle--;
        } else if (steer.zone != told) {
            told = steer.zone;
            print("- ");
            print_zone(told);
            end_line();
        }
    }
}
