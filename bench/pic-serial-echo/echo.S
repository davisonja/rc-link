; This Source Code Form is subject to the terms of the Mozilla Public
; License, v. 2.0. If a copy of the MPL was not distributed with this
; file, You can obtain one at https://mozilla.org/MPL/2.0/.
;
; Serial echo for a PIC16F1827, to test the programmer's serial bridge.
; Sends a greeting at start, then returns every byte it receives and toggles
; an LED on RA2 (pin 1) for each. RX is RB1 (pin 7), TX is RB2 (pin 8):
; 115200 baud, 8N1.
;
; Clock: internal oscillator at 16 MHz. 16 MHz / (4 x 35) = 114286 baud,
; 0.8 % below 115200.

        PROCESSOR 16F1827
#include <xc.inc>

        CONFIG  FOSC = INTOSC, WDTE = OFF, PWRTE = ON, MCLRE = ON
        CONFIG  CP = OFF, CPD = OFF, BOREN = ON, CLKOUTEN = OFF
        CONFIG  IESO = OFF, FCMEN = OFF
        CONFIG  WRT = OFF, PLLEN = OFF, STVREN = ON, BORV = LO
        CONFIG  LVP = ON                ; the Wi-Fi programmer needs this

        PSECT   udata_shr
byte:   DS      1
index:  DS      1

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
        btfss   BANKMASK(OSCSTAT), 0    ; HFIOFS: within 0.5 %
        goto    stable

        BANKSEL ANSELA
        bcf     BANKMASK(ANSELA), 2     ; RA2 digital
        clrf    BANKMASK(ANSELB)        ; port B digital
        BANKSEL LATA
        bcf     BANKMASK(LATA), 2
        BANKSEL TRISA
        bcf     BANKMASK(TRISA), 2      ; RA2 output; RB1 and RB2 stay inputs

        BANKSEL SP1BRGL
        movlw   34
        movwf   BANKMASK(SP1BRGL)
        clrf    BANKMASK(SP1BRGH)
        movlw   0x08                    ; BRG16
        movwf   BANKMASK(BAUDCON)
        movlw   0x24                    ; TXEN, BRGH
        movwf   BANKMASK(TXSTA)
        movlw   0x90                    ; SPEN, CREN
        movwf   BANKMASK(RCSTA)

        clrf    index
greet:
        movf    index, w
        call    greeting
        movwf   byte
        movf    byte, f
        btfsc   STATUS, 2               ; Z: a zero ends the text
        goto    receive
        call    send
        incf    index, f
        goto    greet

; Received bytes wait in a 64-byte ring, because this end sends 0.8 % slower
; than 115200 and a long run would otherwise overtake it. FSR0 is where the
; next byte goes in, FSR1 where the next comes out; equal means empty. The
; ring is the start of linear memory (bank 0), which nothing else here uses.
receive:
        movlw   0x20
        movwf   FSR0H
        movwf   FSR1H
        clrf    FSR0L
        clrf    FSR1L
loop:
        BANKSEL RCSTA
        btfss   BANKMASK(RCSTA), 1      ; OERR stops the receiver until
        goto    check
        bcf     BANKMASK(RCSTA), 4      ; CREN is turned off and on
        bsf     BANKMASK(RCSTA), 4
check:
        BANKSEL PIR1
        btfss   BANKMASK(PIR1), 5       ; RCIF
        goto    pass_on
        BANKSEL RCREG
        movf    BANKMASK(RCREG), w
        movwi   FSR0++
        movlw   0x3F
        andwf   FSR0L, f
        BANKSEL LATA
        movlw   1 << 2
        xorwf   BANKMASK(LATA), f
pass_on:
        movf    FSR0L, w
        xorwf   FSR1L, w
        btfsc   STATUS, 2               ; Z: nothing waiting
        goto    loop
        BANKSEL PIR1
        btfss   BANKMASK(PIR1), 4       ; TXIF
        goto    loop
        moviw   FSR1++
        BANKSEL TXREG
        movwf   BANKMASK(TXREG)
        movlw   0x3F
        andwf   FSR1L, f
        goto    loop

; Sends "byte".
send:
        BANKSEL PIR1
        btfss   BANKMASK(PIR1), 4       ; TXIF
        goto    send
        BANKSEL TXREG
        movf    byte, w
        movwf   BANKMASK(TXREG)
        return

; W = character number in, character out.
greeting:
        brw
        IRPC    c, PIC16F1827
        retlw   '&c'
        ENDM
        retlw   ' '
        IRPC    c, echo
        retlw   '&c'
        ENDM
        retlw   ' '
        IRPC    c, ready
        retlw   '&c'
        ENDM
        retlw   13
        retlw   10
        retlw   0

        END     resetVec
