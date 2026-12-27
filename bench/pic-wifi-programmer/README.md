# pic-wifi-programmer

A Wi-Fi programmer and serial bridge for a PIC16(L)F1826 or 1827 on a
breadboard, built on an ESP8266 board. It writes a HEX file to the PIC,
restarts it, and passes the PIC's serial port through to a TCP port, so the
board under test needs no cable to the computer.

It follows Microchip's *PIC12(L)F1822/PIC16(L)F182X Memory Programming
Specification*, DS41390D, and uses low-voltage programming only.

Reading, erasing, writing and verifying work on a real PIC16F1827 (revision
3), and the serial bridge works both ways at 115200 baud, tried with the echo
program below. Not yet tried on hardware: writing data EEPROM, and the other
three devices. The protocol code is also tested on the host against a simulated
device written from the specification (`test/run.sh`).

## Limits

- **Low-voltage programming must be enabled on the PIC.** It is on a new
  part. If another programmer has turned it off (the LVP bit of
  Configuration Word 2), only a high-voltage programmer can turn it back on.
  This programmer never turns it off: a HEX file that asks for that is
  written with LVP left on, and the reply says so.
- **RA5 is MCLR.** With LVP on, the pin cannot be used as an input.
- **3.3 V.** The ESP8266's pins are 3.3 V, so the PIC must run from 3.3 V
  too. A bulk erase needs at least 2.7 V.
- **The serial bridge on TCP port 23 has no password.** Anything on the
  network can open it. The console page, programming and the other actions
  need the password.

## Wiring

For the LoLin NodeMCU V3 (`board_lolin.h`), which the sketch is set to. PIC
pin numbers are for the 18-pin DIP. Unplug USB while wiring.

| LoLin pin | GPIO | PIC | Notes |
|---|---|---|---|
| D1 | 5 | RB6 / ICSPCLK (12) | 330 Ω to 1 kΩ in series |
| D5 | 14 | RB7 / ICSPDAT (13) | 330 Ω to 1 kΩ in series |
| D0 | 16 | RA5 / MCLR (4) | plus 10 kΩ from MCLR to the PIC's supply |
| D8 (TX) | 15 | EUSART RX (RB1, pin 7, unless moved) | optional |
| D7 (RX) | 13 | EUSART TX (RB2, pin 8, unless moved) | optional |
| G | | VSS (5) | |
| 3V | | VDD (14) | if the PIC is powered from this board |

- The clock and data lines are only driven during programming. The rest of
  the time they are inputs, and RB6 and RB7 belong to the PIC's program. The
  series resistors protect both sides if that program drives them.
- Put a 100 nF capacitor across the PIC's supply pins.
- Power the PIC from a 3V pin, never from VIN or VU, which are 5 V: its
  outputs would then drive 5 V into the ESP8266. Use one 3.3 V source only.
- Never connect a PICkit while D0 is wired to MCLR: it puts about 9 V on that
  line.
- D8 must be low when the ESP8266 starts, and the board pulls it down. If the
  LoLin will not start with the PIC connected, disconnect D8 first.
- The blue LED on the ESP module lights while the PIC is being read or
  written.

### Witty Cloud ESP-12F

`board_witty.h` uses the same GPIOs, so the table applies by GPIO number.
Two differences:

- It has no 3.3 V header pin: its VCC pin is the 5 V input (measured 4.95 V
  on USB). Take 3.3 V from the tab of its AMS1117 regulator, or from the
  ESP-12F module's VCC pad.
- GPIO15 and GPIO13 also drive the board's red and blue LEDs. A serial line
  rests high, so red is lit steadily once the programmer has joined Wi-Fi and
  blinks off as data is sent to the PIC; blue does the same for the PIC's
  output when a PIC is connected. GPIO12 (green) is the busy light.

## Building and first flash

It joins the same Wi-Fi network and uses the same password as the vehicle's
update mode (`RCLINK_OTA_PASSWORD` in `local.env`).

    ./build.sh pic-wifi-programmer
    ./flash.sh pic-wifi-programmer /dev/cu.usbserial-XXXX

Until it has joined Wi-Fi it reports on the USB serial port at 115200 baud,
including its address. After that the serial port moves to GPIO15 and GPIO13
for the PIC, and later firmware goes over Wi-Fi:

    tools/pic.sh update

## Use

    tools/pic.sh id                read the PIC's device ID and configuration
    tools/pic.sh flash file.hex    erase, write and verify
    tools/pic.sh erase
    tools/pic.sh reset             restart the PIC
    tools/pic.sh baud 115200       set the serial bridge speed (kept)
    tools/pic.sh console           the PIC's serial port; Ctrl-C to leave

### Console page

`http://pic-programmer.local/serial` shows the PIC's serial port in a browser
and sends to it. Log in as `rclink` with `RCLINK_OTA_PASSWORD`. It can show
text or hex, send text or hex bytes, change the speed and restart the PIC.

- It works at the same time as `tools/pic.sh console`, and in several browser
  windows at once.
- The serial port stands still while the PIC is being programmed. The page
  marks the start and the result, then shows the new program's output.
- At most 256 bytes can be sent at a time.
- The page talks to a WebSocket on port 81. That needs a token the page
  fetches with the password; a new one is made at each start.

To test it, flash the echo program and type something:

    ./build.sh pic-serial-echo
    tools/pic.sh flash .build/pic-serial-echo/output/pic-serial-echo.hex

It greets with `PIC16F1827 echo ready`, returns every byte, and toggles an
LED on RA2 (pin 1) for each one.

The programmer is found as `pic-programmer.local`; set `PIC_PROGRAMMER` to
its address if that does not resolve. In a browser, use the address if the
name is slow: some systems wait seconds for an IPv6 address the board does not
have.

`flash` erases the whole device first: program memory, Configuration Words,
user IDs and data EEPROM. Words the HEX file does not mention are left
erased. The PIC is held in reset while it is written and runs again
afterwards.

## Another board

Include `board_witty.h` instead of `board_lolin.h` in the sketch, or copy one
of them, change the pins, and include the copy.
Any pin that can be an output will do for the clock and MCLR; the data pin
must work as both input and output. The serial pins are fixed by the
ESP8266: GPIO15 and GPIO13 are the only place its full serial port can move
to.
