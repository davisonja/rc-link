; This Source Code Form is subject to the terms of the Mozilla Public
; License, v. 2.0. If a copy of the MPL was not distributed with this
; file, You can obtain one at https://mozilla.org/MPL/2.0/.
;
; Drives channel A of a TB6612FNG from a PIC16F1827, by single letters on the
; serial port (115200 baud, RX RB1, TX RB2). For bringing up the steering
; motor on the bench.
;
;   L R    drive one way or the other, then stop by itself after 0.52 s
;   B      brake for the same time, then stop
;   S      stop: driver disabled, motor free
;   1..9   speed 10 % to 90 %; 0 is 100 %. Starts at 50 %.
;   H      hold: L, R and B stay on until S. Only if ALLOW_HOLD is 1, which
;          is for checking the pins with no motor supply connected.
;
; Each command is answered with the levels read back from the pins.
;
; RA1 (18) AIN1, RA0 (17) AIN2, RA7 (16) PWMA, RA6 (15) STBY, RA2 (1) LED.
; The driver pulls all of these low by itself, so it is off while the PIC is
; in reset. Clock 16 MHz; PWM 20 kHz.

#ifndef ALLOW_HOLD
#define ALLOW_HOLD 0
#endif

        PROCESSOR 16F1827
#include <xc.inc>

        CONFIG  FOSC = INTOSC, WDTE = OFF, PWRTE = ON, MCLRE = ON
        CONFIG  CP = OFF, CPD = OFF, BOREN = ON, CLKOUTEN = OFF
        CONFIG  IESO = OFF, FCMEN = OFF
        CONFIG  WRT = OFF, PLLEN = OFF, STVREN = ON, BORV = LO
        CONFIG  LVP = ON                ; the Wi-Fi programmer needs this

#define AIN2_MASK  0x01
#define AIN1_MASK  0x02
#define LED_MASK   0x04
#define STBY_MASK  0x40
#define RUN_TICKS  4                    ; Timer1 overflows of 131 ms

PRINT   MACRO   text
        movlw   low(text)
        movwf   FSR0L
        movlw   high(text) | 0x80       ; program memory
        movwf   FSR0H
        call    print
        ENDM

        PSECT   udata_shr
byte:   DS      1
command: DS     1
speed:  DS      1                       ; the digit, as a character
ticks:  DS      1                       ; time left to run; 0 when stopped
hold:   DS      1
drive:  DS      1                       ; pin levels for the next move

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

        clrf    ticks
        clrf    hold
        BANKSEL LATA
        clrf    BANKMASK(LATA)          ; everything off before it is an output
        BANKSEL APFCON0
        bsf     BANKMASK(APFCON0), 3    ; CCP2SEL: CCP2 on RA7
        BANKSEL ANSELA
        movlw   0x18                    ; RA3 and RA4 are spare
        movwf   BANKMASK(ANSELA)
        clrf    BANKMASK(ANSELB)

        BANKSEL PR2
        movlw   199                     ; 4 MHz / 200 = 20 kHz
        movwf   BANKMASK(PR2)
        movlw   '5'
        movwf   speed
        movlw   100
        BANKSEL CCPR2L
        movwf   BANKMASK(CCPR2L)
        movlw   0x0C                    ; PWM, single output
        movwf   BANKMASK(CCP2CON)
        BANKSEL T2CON
        movlw   0x04                    ; Timer2 on, no prescale
        movwf   BANKMASK(T2CON)
        movlw   0x31                    ; Timer1 on, 4 MHz / 8
        movwf   BANKMASK(T1CON)
        BANKSEL TRISA
        movlw   0x38                    ; RA0, 1, 2, 6, 7 outputs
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
        call    report

; --- Main loop ----------------------------------------------------------------

loop:
        movf    ticks, f
        btfsc   STATUS, 2
        goto    listen                  ; not running
        movf    hold, f
        btfss   STATUS, 2
        goto    listen                  ; held
        BANKSEL PIR1
        btfss   BANKMASK(PIR1), 0       ; TMR1IF
        goto    listen
        bcf     BANKMASK(PIR1), 0
        decfsz  ticks, f
        goto    listen
        call    stop
        PRINT   text_time
        call    report

listen:
        BANKSEL RCSTA
        btfss   BANKMASK(RCSTA), 1      ; OERR stops the receiver until
        goto    check
        bcf     BANKMASK(RCSTA), 4      ; CREN is turned off and on
        bsf     BANKMASK(RCSTA), 4
check:
        BANKSEL PIR1
        btfss   BANKMASK(PIR1), 5       ; RCIF
        goto    loop
        BANKSEL RCREG
        movf    BANKMASK(RCREG), w
        movwf   command

        ; Letters in either case. Digits and line ends pass through.
        btfsc   command, 6
        bcf     command, 5
        movf    command, w
        xorlw   'S'
        btfsc   STATUS, 2
        goto    do_stop
        xorlw   'S' ^ 'L'
        btfsc   STATUS, 2
        goto    do_left
        xorlw   'L' ^ 'R'
        btfsc   STATUS, 2
        goto    do_right
        xorlw   'R' ^ 'B'
        btfsc   STATUS, 2
        goto    do_brake
        xorlw   'B' ^ 'H'
        btfsc   STATUS, 2
        goto    do_hold
        xorlw   'H' ^ 13
        btfsc   STATUS, 2
        goto    loop
        xorlw   13 ^ 10
        btfsc   STATUS, 2
        goto    loop
        movlw   '0'                     ; a digit?
        subwf   command, w
        btfss   STATUS, 0
        goto    unknown
        sublw   9
        btfsc   STATUS, 0
        goto    do_speed
unknown:
        PRINT   text_help
        goto    loop

do_stop:
        call    stop
        clrf    hold
        call    report
        goto    loop
do_left:
        movlw   AIN1_MASK
        goto    move
do_right:
        movlw   AIN2_MASK
        goto    move
do_brake:
        movlw   AIN1_MASK | AIN2_MASK
move:
        movwf   drive
        call    stop                    ; off while the direction changes
        BANKSEL LATA
        movf    drive, w
        iorwf   BANKMASK(LATA), f
        movlw   STBY_MASK | LED_MASK
        iorwf   BANKMASK(LATA), f
        BANKSEL TMR1H
        clrf    BANKMASK(TMR1H)
        clrf    BANKMASK(TMR1L)
        BANKSEL PIR1
        bcf     BANKMASK(PIR1), 0
        movlw   RUN_TICKS
        movwf   ticks
        call    report
        goto    loop

do_hold:
#if ALLOW_HOLD
        movlw   1
        movwf   hold
        PRINT   text_hold
#else
        PRINT   text_nohold
#endif
        goto    loop

; Compare value = digit x 20, of 200; 0 means 200.
do_speed:
        movf    command, w
        movwf   speed
        movlw   0x0F
        andwf   command, f
        movlw   10
        movf    command, f
        btfsc   STATUS, 2
        movwf   command
        lslf    command, f              ; x 2
        lslf    command, f              ; x 4
        movf    command, w
        lslf    command, f              ; x 8
        lslf    command, f              ; x 16
        addwf   command, w              ; x 20
        BANKSEL CCPR2L
        movwf   BANKMASK(CCPR2L)
        call    report
        goto    loop

; Driver disabled, both inputs low, LED off.
stop:
        BANKSEL LATA
        bcf     BANKMASK(LATA), 6
        movlw   ~(AIN1_MASK | AIN2_MASK | LED_MASK) & 0xFF
        andwf   BANKMASK(LATA), f
        clrf    ticks
        return

; --- Output -------------------------------------------------------------------

report:
        PRINT   text_ain1
        movlw   AIN1_MASK
        call    level
        PRINT   text_ain2
        movlw   AIN2_MASK
        call    level
        PRINT   text_stby
        movlw   STBY_MASK
        call    level
        PRINT   text_speed
        movf    speed, w
        movwf   byte
        call    send
        PRINT   text_end
        return

; Sends 1 or 0 for the pins in W, as read back from port A.
level:
        BANKSEL PORTA
        andwf   BANKMASK(PORTA), w
        movlw   '1'
        btfsc   STATUS, 2
        movlw   '0'
        movwf   byte
        goto    send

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
text_hello:  DB 'S','t','e','e','r','i','n','g',' ','d','r','i','v','e','r',' ','t','e','s','t',13,10,0
text_time:   DB 't','i','m','e',' ','u','p',':',' ',0
text_ain1:   DB 'A','I','N','1','=',0
text_ain2:   DB ' ','A','I','N','2','=',0
text_stby:   DB ' ','S','T','B','Y','=',0
text_speed:  DB ' ','s','p','e','e','d','=',0
text_help:   DB 'L',' ','R',' ','B',' ','S',' ','H',' ','0','-','9',13,10,0
#if ALLOW_HOLD
text_hold:   DB 'h','o','l','d',' ','o','n',' ','u','n','t','i','l',' ','S'
#else
text_nohold: DB 'n','o',' ','h','o','l','d',' ','i','n',' ','t','h','i','s',' ','b','u','i','l','d'
#endif
text_end:    DB 13,10,0

        END     resetVec
