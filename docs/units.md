# Supported units and protocols

## Supported units

| Protocol | Units | Line settings | Status | Weekly self clean |
|---|---|---|---|---|
| AUX | Units with the AUX UART protocol; a Della (AUX protocol) unit was measured | 4800 8E1 | tested on that unit | yes |
| Midea | Midea, MRCOOL, Electrolux, Carrier and other units on the same protocol | 9600 8N1 | tested on a MRCOOL unit; other brands untested | yes, on units that report it |
| Haier smartAir2 | Haier units with the smartAir2 command set | 9600 8N1 | untested | no |
| Haier hOn | Haier units with the hOn command set | 9600 8N1 | untested | yes |
| TCL | TCL units | 9600 8E1 | untested | no |

"Untested" means the module was written from protocol facts published by others (cited in the sources) and checked
against host tests only; it has not been run against a real unit. A brand name does not say which protocol a given
unit speaks.

A Midea unit that reports them in its capability reply also gets these settings; on other units they are not shown:

| Setting | What it is |
|---|---|
| Self clean running | reading; the weekly self clean is offered too |
| Keep air off people | aims the louvers so the air does not blow straight at people; on / off, in cool, dry and fan only |
| Ionizer | on / off |
| Vertical and horizontal swing angle | 1, 25, 50, 75 or 100 %; the unit reports 0 when no angle is set, shown as "Default" |
| Fresh air | untested; off, low, medium, high or boost |
| Jet cool | untested; on / off |
| Quiet outdoor unit | untested; on / off |
| iECO | untested; on / off, not switched on in cool or heat unless the unit names that mode |
| Gear | untested; power limit level: off, 75 or 50 on some units, off, 80, 60, 40, 20 or 1 on others |

**Untested:** fresh air, jet cool, quiet outdoor unit, iECO and gear have not been tried on any unit. They were written
from the protocol as others published it. A control appears only when the unit's capability reply announces the
function and a read has named its value, and none is taken while the unit is off. The MRCOOL unit named below announces
none of them.

Tried on a MRCOOL unit (2026-12-27/28): the self clean start and its end, "Keep air off people" (the key
`breeze_away`) on and off, the ionizer on and off, and both swing angles at 1, 25, 50, 75 and 100. The unit refuses an
angle of 0 or any other value; turning vertical swing on and off returned the vertical angle to 0 (the horizontal
axis was not tried that way).

On the control page both swing angles are sliders over those five positions (vertical: Up is 1, Down is 100; horizontal:
1 points the air right and 100 left, so the slider runs from Left, 100, to Right, 1), and so is the AUX vertical louver
over its positions 1 to 5 (Top to Bottom), with Swing and Stop as buttons beside it. A slider sends when it is let go.
While the unit reports no position, the thumb rests on one extra step left of the slider's first one. Home Assistant and
openHAB keep their selects. The louvers of Haier and TCL units are lists.

**Starting a self clean by command** (from firmware 2.6.0): `{"clean_start":true}` on `POST /api/v1/command` or over the
cloud link, for AUX, Haier hOn and Midea units that report the function ([docs/api.md](api.md)). AUX and Haier hOn
take it only while the unit is off. **Untested:** the Haier hOn start has not been tried on any unit, and a Midea start
with the unit off has not been tried either. Haier smartAir2 and TCL have no command.

## Protocol detection

- With no protocol saved, the dongle **listens** on the line settings of AUX, Midea, Haier and TCL, 10 s each, until
  a valid frame arrives: one for AUX and TCL, two for Midea and Haier, whose frame checks are weaker. If nothing was
  heard it then sends the read-only status queries of Midea, Haier and TCL, 3 times each, because a unit of these can
  be silent until it is asked. It saves the match. Without a match the sweep, queries included, starts again 60 s after it ends (about every 2 minutes).
- **Detect protocol** on the control page (or `POST /api/detect`) does the same listening and queries, also when a
  protocol is saved. It is refused while a TCP bridge client has the module paused.
- Detection does not send a set command. A receive-only wiring (software serial without a TX pin) only listens.
- While a TCP bridge client has the module paused, no queries are sent, but the listening sweep goes on, changing the
  line settings as usual, so a unit that transmits by itself is still found (status "listening only — TCP bridge
  connected, no probes sent"). If nothing is heard, a saved protocol runs again, paused; without one the dongle keeps
  listening and repeating the sweep. A client that connects while queries are going out stops them. Queries that a
  client held back are sent in a new sweep after it disconnects, if no protocol is saved and the search is still
  running. With `bridge_pause_engine` off there is no pause: the sweep, queries included, goes on as without a
  client.
- After 10 minutes without a link on the saved protocol the dongle listens again, without queries; if it hears
  nothing, the saved protocol runs on.
- **By hand:** choose the protocol under **Settings > Unit connection**, together with the Haier command set (smartAir2 by
  default, or hOn). **Auto-detect** there forgets the choice.

## AUX protocol facts

Measured on a Della (AUX protocol) unit on 2026-12-26:

- The AC speaks the AUX protocol at **4800 baud, 8 data bits, even parity, 1 stop bit**.
- The AC pings `BB 00 01 00 00 00 00 00 43 FF` about every 3 s.
- After the dongle's ping reply `BB 00 01 80 01 00 08 00 1C 27 00 00 00 00 00 00 1E 58`, the big status request
  `BB 00 06 80 00 00 02 00 21 01 1B 7E` returns a 35-byte status frame.
- Frames sent at 8N1 got no reply.

Measured on the same unit on 2026-12-29: in mode auto it acknowledged set frames for 21 °C and 20 °C and held 25 °C. The
firmware therefore takes no set temperature for an AUX unit in auto (the page's controls are disabled
there, and a command is refused) while **Unit holds its own temperature in AUTO** is on, in the AUX section of the
settings page; it is on by default. For an AUX unit that takes a set temperature in auto, switch it off: the temperature
is then sent as in any mode.

## Unit codes (TCL and Haier smartAir2)

The firmware shows code numbers that a TCL or a Haier smartAir2 unit sends, as `unit code N`: in a
Readings row of the control page, as `unit_codes` in the state, and as a Home Assistant sensor named **Unit code**.
**Untested:** neither protocol has been tried on a unit, and no nonzero smartAir2 report from a unit was found.

- A code is not an error. What a TCL code means is not known, and the names published for the smartAir2 ones are not
  confirmed on such a unit. `error` stays `null`, and there is no banner, alarm or problem sensor.
- TCL: the codes are flags in the status, read as one author's reading of one version of the original Wi-Fi module's
  firmware gives them. Recordings of a unit with no recorded fault show codes 42 and 49 for about 45 seconds in heat
  mode. Codes 81 and 82 are in a byte that no accepted status length carries.
- Haier smartAir2: the codes are those of the last alarm report the unit sent, which the dongle does not confirm. How
  often a unit sends one, and whether it sends an empty one when a code goes away, is not known.

Frame layout, checksum, field decoding and the command encoding are in `reference/AUX_SPEC.md`. That spec is
taken from GrKoR's [esphome_aux_ac_component](https://github.com/GrKoR/esphome_aux_ac_component) and
[AUX_HVAC_Protocol](https://github.com/GrKoR/AUX_HVAC_Protocol), with line citations.
