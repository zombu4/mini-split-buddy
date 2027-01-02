# Setup and features

- [Network](#network)
- [Recovery](#recovery)
- [Activity LED](#activity-led)
- [Web UI and API](#web-ui-and-api)
- [Time zone](#time-zone)
- [Weekly self clean](#weekly-self-clean)
- [Raw TCP bridge](#raw-tcp-bridge)

## Network

- **WiFi:**
  1. It tries the stored credentials for 20 s, then the compiled ones (from `src/secrets.h`, if set) for 20 s.
  2. Then it opens the fallback access point `minisplitbuddy-<chip id>` (password `minisplitbuddy` unless changed; a
     unit updated from 1.0.2 keeps the password it had stored). The web UI is at `http://192.168.4.1`.
  3. While the AP is up it keeps retrying the station every 60 s.
  4. After 10 minutes without the station, with no client on the access point and no update running, the dongle
     restarts. A safe mode chosen with **Restart in safe mode** ends with that restart.
- **Addresses:** DHCP by default. The settings page then shows the leased IP address, gateway, netmask and DNS server
  as grey values. Addresses are saved only with **Fixed address** on; one sent while DHCP stays on is refused (form and
  API). Switching it on takes, for each box left empty, the value stored from an earlier static setup, else the leased
  one. `GET /api/config` gives empty address values on DHCP. A DNS server of your own needs
  static IP: on DHCP the lease sets it (core `ESP8266WiFiSTA.cpp`, `config()` sets DNS servers only with a static
  address).
- **Name:** a new dongle is called `minisplitbuddy-<chip id>`. When a protocol is detected or chosen, the host name
  becomes `aux-<chip id>`, `midea-<chip id>`, `haier-<chip id>` or `tcl-<chip id>`, without a restart, and follows a
  later change of protocol.
  - Only an automatic name is changed. A name you typed stays, and so does a compiled `DEFAULT_HOSTNAME` unless it is
    itself one of these automatic names.
  - The setup access point keeps the name `minisplitbuddy-<chip id>`.
  - The MQTT base topic does not move: if none was set, the old host name is stored as the base topic at the rename.
  - The old `<name>.local` address stops resolving, so bookmarks and TCP bridge clients that use it need the new name.
    During setup, look for `minisplitbuddy-<chip id>` first and then for the protocol's name.
- **mDNS:** `<hostname>.local`; the service `_minisplitbuddy._tcp` (port 80) carries the TXT records `fw` (version)
  and `proto` (active protocol, or `none`).

## Recovery

**Checked by host tests only:** what the firmware does after a broken-off download or upload, with too little memory
during an install, after power is lost during a save, and after repeated crashes (safe mode, the compiled default
settings). These failure and fallback paths are checked against stubs on a computer, not on a dongle.

- **Safe mode:**
  - It counts consecutive crash resets (watchdog, exception) in RTC memory.
  - After 3 in a row it boots into safe mode: WiFi, web UI, settings, update and ArduinoOTA only. The
    AC link, bridge, MQTT and cloud link stay off. ArduinoOTA asks for its password there too; without a web login and without an
    update password it is open.
  - After 6 in a row it uses the compiled default settings. The stored ones stay in flash: the settings page shows and
    changes those, behind their own web login.
  - A forgotten login in that state: the control page has **Reset all settings** (and the page left after cancelling
    the login prompt of `/settings` has a **Factory reset** button), or run `curl -X POST http://<device>/factory`; on the fallback access
    point the address is `192.168.4.1`. It erases all settings.
  - Crashes that restart through the core's postmortem handler (abort, panic, failed `new`, stack smashing) are
    counted too, through `custom_crash_callback`.
  - The counter clears after 60 s of uptime. Power-on resets it; deliberate reboots leave it unchanged.
  - The web UI also has **Restart in safe mode**.
- **WiFi cannot be joined:** use the fallback access point (see [Network](#network)).
- **Factory reset:** use the web UI button, or hold the button GPIO (if configured) for 10 s. It also removes the copies
  of the settings that the 1 MB layout left (flash `0xFA000`, `0xFB000`). "Done" is shown only if every copy was written
  or erased.
- **No network access to the dongle at all:** flash it over a serial cable
  (`pio run -t upload --upload-port <serial port>`).

## Activity LED

GPIO2, active low, by default. It is dark while idle and flashes for 60 ms on traffic on the AC line: frames the
running protocol module receives or sends (and line noise it discards), detection queries and bytes through the raw
bridge. **Settings > Board pins** changes the pin and polarity or turns it off.

## Web UI and API

| Path | Purpose |
|---|---|
| `/` | Set point and AC controls, unit settings (every setting of the unit with its allowed values), readings, device details, detect protocol, restart, safe mode, factory reset, settings backup. Restart, safe mode, detection and reset ask first |
| `/settings` | All settings: Wi-Fi, static address, setup hotspot, unit connection, AUX timing (shown with the AUX protocol), MQTT, TCP bridge, self clean, time, web login, OTA password, LED and button pins. Maintenance: restart, safe mode, factory reset, settings backup and restoring one (every change is shown first; a backup holds no passwords, and no addresses when the router assigns them) |
| `/log` | Last 48 AUX frames (R from AC, T sent, B bridge bytes, E errors); send a raw AUX frame |
| `/update` | Firmware upload, version, copyright and library notice |
| `/api/v1/...` | Brand-neutral state, capabilities, commands and event stream |
| `/api/cloud` | State of the [cloud link](cloud.md) and its actions |
| `/api/state`, `/api/cmd`, `/api/config`, `/api/log`, `/api/raw` | State, commands, settings, frame log |

A settings backup downloaded from `/` or `/settings` is saved under the name in the heading of the control page, for
example `midea-A1B2C3-settings.json` (`minisplit-settings.json` while the page has no name). Characters that a file name
cannot hold, and dots or spaces at its ends, are left out.

The control page shows temperatures in °F, whatever the unit's own display shows. **Temperatures on this page** in the
Dongle card chooses °C instead; the choice is kept in the browser and is not written to the unit. The API stays in °C.

Example: `curl -d mode=cool -d target=24 -d fan=auto http://<ip>/api/v1/command`

A `POST` is refused with 403 when its `Origin` differs from its `Host`, or when `Host` is not the dongle's IP address,
`name` or `name.local`; so a page of another site cannot send commands through a browser on your network, also not with
a DNS name re-pointed at the dongle. With a web login set, a client of the [raw TCP bridge](#raw-tcp-bridge) logs in
too, and ArduinoOTA asks for the update password or, without one, the web password.

The full list with requests and responses is in [api.md](api.md). Without a web user set, the web UI and API
ask for no login.

The pages are the files of `web/`. The build gzips them into the firmware (`tools/web_embed.py`) and stops if they
take more than 36 KB; they load nothing
from the internet.

## Time zone

The clock comes from NTP. **Settings > Time > Time zone** says how it is shown and when the weekly self clean runs: a
list of zones by city, or **Other (POSIX rule)** for any other one, such as `EST5EDT,M3.2.0,M11.1.0`. Daylight saving
follows the rule, so a zone needs no change in spring or autumn. A rule the C library of the dongle would not read is
refused. The setting applies without a restart. In `/api/config` it is `time_zone`.

Earlier builds had a fixed `tz_offset_min` instead. On update it becomes the rule of that offset (0 is `UTC0`, -300
`<-05>5`, without daylight saving): pick the zone once to get daylight saving. `tz_offset_min` is still accepted in a
`POST /api/config` and in a restored backup.

**Going back** to a build without time zones loses settings. After one save in this version the older build reads the
copy from before that save, so later changes are gone; after two saves it can read neither copy and runs on its
compiled defaults: the compiled Wi-Fi, no web login and the default hotspot password. Saves by the self clean count
too. Before updating, download a settings backup and note the passwords, which a backup does not hold.

## Weekly self clean

Once a week, at night, the unit is told to run its self clean. A unit that is off stays off afterwards. An AUX or Midea
unit that was on is set back to what it was doing when the clean has ended (see **A running unit** below).

- **Units:** AUX (the `clean` bit), Haier with the hOn command set, and Midea units that report the self clean function
  (property `0x0039`). No clean command was found for Haier smartAir2 or TCL, so nothing is sent to those.
- **Time:** Sunday 03:00 by default, local time in the zone set under **Settings > Time**, daylight saving included
  (see [Time zone](#time-zone)). A time that the spring change skips is taken at the first moment after the gap; one
  that the autumn change repeats is taken the first time only. Day and time are under **Settings > Self clean**.
  Without a time from NTP nothing is cleaned.
- **A unit that does not answer** for the first 10 minutes is tried at the same time the next night, 7 nights at most,
  then the next week. So is a unit that is on and cannot be set back (Haier). A unit that is already cleaning is
  left to it.
- **A running unit** (AUX, Midea) is cleaned too, and set back afterwards:
  - The dongle notes the settings. Midea: mode, set point, fan, swing, preset, ionizer, Fahrenheit display, "Keep air
    off people", swing angles and, where the unit has them, fresh air, jet cool, quiet outdoor unit, iECO and gear
    (untested). AUX: mode, set point, fan, turbo, quiet, sleep, health, mildew, display, Fahrenheit
    display, louvers and power limit.
  - Midea takes the start while on and switches itself off. An AUX unit is switched off first, and the start follows
    20 s later, when the lid has closed. Home Assistant and openHAB show the unit as off.
  - When the unit reports the end of the clean, the settings are written back. A failed attempt is repeated after 30 s,
    3 attempts in all.
  - Only an end in the unit's usual time after the start counts: Midea 29 to 50 minutes (a MRCOOL unit took 31 to 33),
    AUX 60 to 95 minutes (a Della unit took 63 to 64). An earlier end is taken as an interrupted clean, and with no end
    by the longer time the dongle gives up. In both cases nothing is switched on.
  - A unit that never reports the clean is set back only if the dongle switched it off itself or it reports that it is
    not cleaning. With the clean state unknown nothing is switched on.
  - **Your command wins.** A change of mode or power (web page, API, MQTT), a raw frame, a TCP bridge client that
    pauses the module, or a unit switched on by its remote during the clean cancels the restore. A command the unit
    refuses counts too, except between the dongle's own power off and the start. While the settings are being written
    back, any command that is taken cancels the rest.
  - A unit that was off before the clean stays off.
- **A missed night is made up.** If the time passes while the dongle has no power or no time from NTP, the clean is
  tried the following night.
- **A new or changed schedule starts at its next slot.** After the first setup, after switching the schedule on, or
  after changing its day, time or the time zone, nothing is sent before the chosen day and time comes round.
- **Power:** the dongle sends a power off of its own only to a running AUX unit, before its clean. On Haier hOn units
  the unit decides what happens after the clean.
- **AUX:** the clean bit is sent only with the unit off; a command that switches the unit on clears it. The logged clean
  was of a Della unit; the restore after it is tested on the host.
- **Midea:** the start is sent once, to a unit that is on or off: a start that is not answered is not repeated. A start
  the unit refuses counts as a skip. While the clean runs, only a command that switches the unit on is accepted. The
  captured start was sent to a running unit, which switched off and showed `CL`; a start of a unit that is already off
  has not been tried.
- **After a restart:** the last result, a pending retry and a restore under way are kept in RTC memory. A restore is
  carried on if the dongle is back within 10 minutes; otherwise nothing is switched on and the outcome is
  `not restored: restart`. A power loss clears them; the date of the last sent start is also stored with the settings
  (one flash write per start), so it is not sent twice. The time since which the schedule is in force is stored there
  too (one flash write after setup or a schedule change).
- **Where to see it:** the control page, `self_clean_schedule` in `GET /api/v1/info` and `/api/state`, and in Home
  Assistant a result sensor and an on/off switch (`<prefix>/set/clean_schedule`). "start sent" means the frame was
  written to the UART. AUX and Haier send no confirmation that is checked; a Midea unit's reply to the start is read
  only to see a refusal. For a unit that was on, the result is followed by what became of its settings: `pending`,
  `restored`, `cancelled by user`, `interrupted`, `failed`, `not restored: restart` or `timed out`.

## Raw TCP bridge

The bridge listens on port 2323 (configurable) for one client. Bytes pass unchanged in both directions at the
line settings of the running protocol. While a client is connected, the running protocol module sends nothing by
default: no replies, polls or commands, and what it had queued is dropped. It still decodes what the AC sends. While
protocol detection is sweeping or waiting to sweep again, bytes from the client are dropped; with no protocol saved
that lasts until a unit is heard (see [Protocol detection](units.md#protocol-detection)). A write to the client waits at most
50 ms without progress, and there is one write per pass of the main loop; what is not taken stays in a 256-byte
buffer. Bytes that cannot be passed on (a full buffer, a sweep, a receive-only wiring) are counted on the status
page.

Without a web login the bridge is open to every device on your network. With one, a client first sends the line
`AUTH <user>:<password>`, ended by a line feed (a carriage return before it is allowed); the password crosses the network
in clear text, as with the web pages' login. The dongle answers `OK` and passes bytes from then on. A wrong line is
answered with `ERR auth` at its line feed, a line without one after 10 seconds, and the connection is closed; for 2
seconds behind that every client is answered `ERR busy`. Before the `OK` nothing passes in either direction and the
module keeps working.

Before a firmware update is written (web upload, online install, ArduinoOTA) the dongle gives the bridge client's memory
to the update: what the client has sent goes to the unit until the client is quiet for 300 ms (at most 1 s), the client
gets `ERR update`, and the connection is closed. A client that sends without such a gap, or that had sent only part of a
frame, leaves a cut frame on the line, as its own disconnect does. A check for updates never disconnects the client.
It leaves the live pages connected too, unless memory is short.
