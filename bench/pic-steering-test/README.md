# pic-steering-test

Bench programs for a steering controller: a PIC16F1827 and a TB6612FNG motor
driver working a toy truck's original steering unit. That unit is a geared
motor with contacts that report where the steering is, not a servo.

| Build target | What it does |
|---|---|
| `pic-steering-position` | Prints which contact wires are joined, to map an unknown unit by turning it by hand. |
| `pic-steering-test` | Drives the motor for half a second at a time, to check the driver and its wiring. |
| `pic-steering-pins` | The same, with an extra command that holds the pins, to check them with a meter. **No motor connected.** |
| `pic-steering` | The controller: full left, straight and full right. |

Build with `./build.sh <target>`, and load it with `tools/pic.sh flash` (see
[pic-wifi-programmer](../pic-wifi-programmer/README.md)) or any PIC programmer.

## Wiring

| PIC pin | | Goes to |
|---|---|---|
| RA1 | 18 | TB6612 AIN1 |
| RA0 | 17 | TB6612 AIN2 |
| RA7 | 16 | TB6612 PWMA |
| RA6 | 15 | TB6612 STBY |
| RB0, RB3, RB4, RB5 | 6, 9, 10, 11 | contact wires ORANGE, GREY, GREEN, BLUE, each through 1k |
| RB1, RB2 | 7, 8 | serial in and out, 115200 baud |
| RA2 | 1 | LED, lit while the driver is on |

The PIC runs from 3.3 V, and so does the TB6612's VCC. The motor supply goes
to the TB6612's VM only (4.5 V at least), with the grounds joined.

## The contacts

| Position | Wires joined |
|---|---|
| Full left | ORANGE-BLUE, GREY-GREEN |
| Partly left | GREY-GREEN |
| Straight | none |
| Partly right | GREEN-BLUE |
| Full right | ORANGE-GREY, GREEN-BLUE |

Straight looks the same as a disconnected sensor, so the controller does not
move on request until it has seen the contacts change.

## The controller

Commands are single letters on the serial port.

| Send | |
|---|---|
| `W` | Learn: a small wiggle that finds which way the motor turns, checks the contacts, and times the crossing of straight. Needed first, and after a change of speed. |
| `1` `3` `5` | Full left, straight, full right. |
| `X` | End to end five times, then straight. |
| `S` | Stop, and let go. |
| `+` `-` | Usual motor power, in tenths. |
| `?` | Where it is. |

**The wheels can move by themselves:** once in place the motor is off, but it
drives back if something knocks the steering away. Send `S` before touching it.

This unit has a stiff spot at each edge of straight, probably a notch that
holds the wheels straight. So the controller runs at moderate power, pushes
harder only while it is getting nowhere, then backs off for a run-up, three
times at most. After that it turns the motor off and reports a fault, and
needs `W` again.

The logic is in `steer.c`, with no hardware in it. `test/run.sh` runs it
against a simulated motor and contacts: wired either way round, unplugged,
shorted, jammed, flickering, knocked out of place and held there.

## Tried on hardware

With 6 V on the motor and the wheels off the ground: `W`, `1`, `3` and `5`,
being pushed out of each position, and being held out of straight until it gave
up. On carpet, with the truck on its wheels: `X` finished with no fault, in
22 s against 15 s in the air. The speed keys were only tried on an earlier
version.

Known limits:

- On carpet the tyres push the steering back from full left when the motor lets
  go, so it keeps having to push out again. It should push back sooner and
  harder, as the original electronics seem to.
- `X` moves on after five corrections without saying so.

The power, time and distance settings suit this one steering unit.
