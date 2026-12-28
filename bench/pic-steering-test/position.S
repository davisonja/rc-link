; This Source Code Form is subject to the terms of the Mozilla Public
; License, v. 2.0. If a copy of the MPL was not distributed with this
; file, You can obtain one at https://mozilla.org/MPL/2.0/.
;
; Finds out what the steering position wires do. Pulls each of four port B
; pins low in turn and reads the others, and sends a line on the serial port
; (115200 baud, TX RB2) naming the wires that are joined, whenever that
; changes. Send it anything to have the present state again. Turn the
; steering by hand; no motor.
;
; Each wire goes through 330R to 1k to its pin: ORANGE RB0 (6), GREY RB3 (9),
; GREEN RB4 (10), BLUE RB5 (11). The PIC's weak pull-ups do the rest. The
; motor driver's pins are held low, so it stays off.

        PROCESSOR 16F1827
#include <xc.inc>

        CONFIG  FOSC = INTOSC, WDTE = OFF, PWRTE = ON, MCLRE = ON
        CONFIG  CP = OFF, CPD = OFF, BOREN = ON, CLKOUTEN = OFF
        CONFIG  IESO = OFF, FCMEN = OFF
        CONFIG  WRT = OFF, PLLEN = OFF, STVREN = ON, BORV = LO
        CONFIG  LVP = ON                ; the Wi-Fi programmer needs this

#define ORANGE  0x01
#define GREY    0x08
#define GREEN   0x10
#define BLUE    0x20
#define STEADY  20                      ; scans alike before it counts

PRINT   MACRO   text
        movlw   low(text)
        movwf   FSR0L
        movlw   high(text) | 0x80       ; program memory
        movwf   FSR0H
        call    print
        ENDM

; Sets bit "result" of "pairs" if pin "wire" is low in "sample".
JOINED  MACRO   wire, result
        movf    sample, w
        andlw   wire
        btfsc   STATUS, 2
        bsf     pairs, result
        ENDM

; Names a pair if its bit is set in "shown".
NAME    MACRO   result, text
        LOCAL   skip
        btfss   shown, result
        goto    skip
        PRINT   text
skip:
        ENDM

        PSECT   udata_shr
byte:   DS      1
sample: DS      1
pairs:  DS      1                       ; this scan
last:   DS      1                       ; the scan before
shown:  DS      1                       ; what was last sent
count:  DS      1
wait:   DS      1

        PSECT   resetVec,class=CODE,delta=2
resetVec:
        goto    start

        PSECT   code
start:
        BANKSEL OSCCON
        movlw   0x7A                    ; 16 MHz, internal oscillator block
        movwf   BANKMASK(OSCCON)
stable:
        BANKSEL OSCSTAT
        btfss   BANKMASK(OSCSTAT), 0    ; HFIOFS
        goto    stable

        BANKSEL LATA
        clrf    BANKMASK(LATA)
        clrf    BANKMASK(LATB)
        BANKSEL ANSELA
        movlw   0x18                    ; RA3 and RA4 are spare
        movwf   BANKMASK(ANSELA)
        clrf    BANKMASK(ANSELB)
        BANKSEL WPUB
        movlw   ORANGE | GREY | GREEN | BLUE
        movwf   BANKMASK(WPUB)
        BANKSEL OPTION_REG
        bcf     BANKMASK(OPTION_REG), 7 ; WPUEN: pull-ups on
        BANKSEL TRISA
        movlw   0x38                    ; RA0, 1, 2, 6, 7 outputs, low
        movwf   BANKMASK(TRISA)

        BANKSEL SP1BRGL
        movlw   34                      ; 115200 baud, 0.8 % low
        movwf   BANKMASK(SP1BRGL)
        clrf    BANKMASK(SP1BRGH)
        movlw   0x08                    ; BRG16
        movwf   BANKMASK(BAUDCON)
        movlw   0x24                    ; TXEN, BRGH
        movwf   BANKMASK(TXSTA)
        movlw   0x90                    ; SPEN, CREN
        movwf   BANKMASK(RCSTA)

        PRINT   text_hello
        movlw   0xFF                    ; so that the first result is sent
        movwf   shown
        movwf   last
        clrf    count

; --- Main loop: one scan takes about 1.2 ms -------------------------------------

loop:
        clrf    pairs
        movlw   ~ORANGE & 0xFF
        call    pull
        JOINED  GREY, 0
        JOINED  GREEN, 1
        JOINED  BLUE, 2
        movlw   ~GREY & 0xFF
        call    pull
        JOINED  GREEN, 3
        JOINED  BLUE, 4
        movlw   ~GREEN & 0xFF
        call    pull
        JOINED  BLUE, 5

        movf    pairs, w
        xorwf   last, w
        btfsc   STATUS, 2
        goto    same
        movf    pairs, w
        movwf   last
        clrf    count
        goto    asked
same:
        incf    count, f
        movlw   STEADY
        xorwf   count, w
        btfss   STATUS, 2
        goto    asked
        clrf    count
        movf    pairs, w
        xorwf   shown, w
        btfsc   STATUS, 2
        goto    asked
        movf    pairs, w
        movwf   shown
        call    tell

asked:
        BANKSEL RCSTA
        btfss   BANKMASK(RCSTA), 1      ; OERR
        goto    check
        bcf     BANKMASK(RCSTA), 4
        bsf     BANKMASK(RCSTA), 4
check:
        BANKSEL PIR1
        btfss   BANKMASK(PIR1), 5       ; RCIF
        goto    loop
        BANKSEL RCREG
        movf    BANKMASK(RCREG), w
        xorlw   10                      ; CR LF asks once, not twice
        btfss   STATUS, 2
        call    tell
        goto    loop

; W = value for TRISB, with one wire's bit clear. Pulls that wire low, waits,
; reads port B into "sample" and lets go.
pull:
        BANKSEL TRISB
        movwf   BANKMASK(TRISB)
        clrf    wait
settle:
        nop
        nop
        decfsz  wait, f                 ; 256 x 5 cycles = 0.3 ms
        goto    settle
        BANKSEL PORTB
        movf    BANKMASK(PORTB), w
        movwf   sample
        BANKSEL TRISB
        movlw   0xFF
        movwf   BANKMASK(TRISB)
        return

; --- Output -------------------------------------------------------------------

tell:
        PRINT   text_joined
        movf    shown, f
        btfsc   STATUS, 2
        goto    none
        NAME    0, text_og
        NAME    1, text_on
        NAME    2, text_ob
        NAME    3, text_gn
        NAME    4, text_gb
        NAME    5, text_nb
        PRINT   text_end
        return
none:
        PRINT   text_none
        return

print:
        moviw   FSR0++
        btfsc   STATUS, 2
        return
        movwf   byte
        call    send
        goto    print

send:
        BANKSEL PIR1
        btfss   BANKMASK(PIR1), 4       ; TXIF
        goto    send
        BANKSEL TXREG
        movf    byte, w
        movwf   BANKMASK(TXREG)
        return

        PSECT   text,class=CODE,delta=2,local
text_hello:   DB 'P','o','s','i','t','i','o','n',' ','w','i','r','e','s',':',' ','t','u','r','n',' ','t','h','e',' ','s','t','e','e','r','i','n','g',' ','b','y',' ','h','a','n','d',13,10,0
text_joined:  DB 'j','o','i','n','e','d',':',0
text_none:    DB ' ','n','o','n','e',13,10,0
text_og:      DB ' ','O','R','A','N','G','E','-','G','R','E','Y',0
text_on:      DB ' ','O','R','A','N','G','E','-','G','R','E','E','N',0
text_ob:      DB ' ','O','R','A','N','G','E','-','B','L','U','E',0
text_gn:      DB ' ','G','R','E','Y','-','G','R','E','E','N',0
text_gb:      DB ' ','G','R','E','Y','-','B','L','U','E',0
text_nb:      DB ' ','G','R','E','E','N','-','B','L','U','E',0
text_end:     DB 13,10,0

        END     resetVec
