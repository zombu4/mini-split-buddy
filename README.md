# Mini Split Buddy

Firmware (`minisplit-buddy`) for the ESP8266 WiFi dongle of a mini split air conditioner. It speaks the unit's UART
protocol natively (AUX, Midea, Haier or TCL) and works on your own network without a cloud: a web UI, a versioned
local API, MQTT with Home Assistant discovery, a raw 1:1 TCP bridge and two independent over-the-air update paths.

It is source-available, not open source. Personal, non-commercial use only; see [License](#license).

- [docs/api.md](docs/api.md): HTTP API, event stream, MQTT topics and discovery
- [docs/openhab.md](docs/openhab.md): openHAB setup, by discovery or with HTTP or MQTT files

## Supported units

| Protocol | Units | Line settings | Status | Weekly self clean |
|---|---|---|---|---|
| AUX | Units with the AUX UART protocol; a Della (AUX protocol) unit was measured | 4800 8E1 | tested with firmware 1.0.2 on that unit | yes |
| Midea | Midea, MRCOOL, Electrolux, Carrier and other units on the same protocol | 9600 8N1 | untested | yes, on units that report it |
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

Tried on a MRCOOL unit (2026-12-27/28): the self clean start and its end, "Keep air off people" (the key
`breeze_away`) on and off, the ionizer on and off, and both swing angles at 1, 25, 50, 75 and 100. The unit refuses an
angle of 0 or any other value; turning vertical swing on and off returned the vertical angle to 0 (the horizontal
axis was not tried that way).

On the control page both swing angles are sliders over those five positions (vertical: Up is 1, Down is 100; horizontal:
1 points the air right and 100 left, so the slider runs from Left, 100, to Right, 1), and so is the AUX vertical louver
over its positions 1 to 5 (Top to Bottom), with Swing and Stop as buttons beside it. A slider sends when it is let go.
While the unit reports no position, the thumb rests on one extra step left of the slider's first one. Home Assistant and
openHAB keep their selects. The louvers of Haier and TCL units are lists.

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

Frame layout, checksum, field decoding and the command encoding are in `reference/AUX_SPEC.md`. That spec is
taken from GrKoR's [esphome_aux_ac_component](https://github.com/GrKoR/esphome_aux_ac_component) and
[AUX_HVAC_Protocol](https://github.com/GrKoR/AUX_HVAC_Protocol), with line citations.

## Build

```sh
pip install platformio
pio run
```

Site settings stay out of git. To compile in WiFi credentials, a hostname, an NTP server or a time zone, create `src/secrets.h`
(ignored by git; the format is shown at the top of `src/build_defaults.h`):

```c
#pragma once
#define DEFAULT_WIFI_SSID   "my-network"
#define DEFAULT_WIFI_PASS   "my-password"
#define DEFAULT_HOSTNAME    "minisplit-1"
#define DEFAULT_NTP_SERVER  "192.0.2.1"
#define DEFAULT_TIME_ZONE   "CET-1CEST,M3.5.0,M10.5.0/3"
```

Without it the defaults are empty credentials, hostname `minisplitbuddy-<chip id>` and NTP `pool.ntp.org`: the dongle
opens its setup access point and the network is entered on the Settings page. `<chip id>` is the ESP8266 chip id as six
hexadecimal digits. Once the protocol is known the host name follows it (see [Network](#network)). The default time
zone is UTC (`UTC0`).

The build writes `.pio/build/esp8266/firmware.bin` and `firmware.bin.gz`, the file for updating a dongle that
runs 2.0.0 or later (see [Flash](#flash)). It targets a 1 MB flash layout
(`eagle.flash.1m64.ld`) with flash mode DOUT; a 1 MB image boots on larger chips too. The version is `FW_VERSION` in `platformio.ini`; the
build id in `GET /api/v1/info` is the git short hash of the source, with `-dirty` added for uncommitted changes
(`tools/build_id.py`; without a git checkout it is the compile date and time).

The settings are kept in two copies (flash `0xFB000`, where earlier versions keep them, and `0xFA000`). A save
overwrites the older copy and reads it back, so a power loss during a save leaves the previous settings. `0xFA000` is
in the filesystem area of the layout: the firmware has no filesystem and refuses a filesystem upload over the network.
Do not run `pio run -t uploadfs`: over a cable it overwrites the second settings copy.

**Downgrade to 1.0.2.** 1.0.2 reads only `0xFB000`. This version's first save leaves that sector as it was, so 1.0.2
then starts with the settings from before the update. After a second save (or a factory reset) in this version, 1.0.2
finds no record it can read there and starts with its defaults. On a later update, what 1.0.2 saved is taken over. This includes what 1.0.2 saves by itself: after it finds the AC wiring it stores its current settings, which after such a downgrade are its defaults. One exception: if what 1.0.2 left in `0xFB000` is identical to the record that was there when this version last wrote `0xFA000`, it counts as unchanged and the settings in `0xFA000` are used.

Host-side tests (no hardware): `sh test/native/run.sh`. They need a C++17 compiler and run the protocol modules,
detection, settings storage, the API documents, the self clean scheduler and the update image checks against stubs.
The web page and image checks also need `python3`, the web page and page script checks need Node.js (`node`), and the
discovery template check needs the Python package `jinja2`. With `JINJAVA_CP` set to the class path of Jinjava the
templates are rendered with Jinjava too (needs Java). With `MSB_PLAYWRIGHT` set to a `playwright-core` directory (and
`MSB_CHROMIUM` to a Chromium, if not its own) the packed web pages are also compared with their sources in a browser:
style rules, documents and pictures, in Chromium and, on macOS, in WebKit (needs `swiftc`).

## Flash

- **Converting a dongle that still has the vendor firmware:** if you may want that firmware back, save the whole flash
  over a serial cable first: `esptool.py --port <port> read_flash 0 0x100000 backup.bin` (1 MB; `esptool.py --port
  <port> flash_id` shows the chip's size, use that for a larger one). This firmware erases sector `0xFA000` at its
  first save.
- **Over the existing ESPHome firmware:** upload `firmware.bin` to its web OTA endpoint:
  `curl -F "update=@.pio/build/esp8266/firmware.bin" http://<ip>/update`. Use the raw `.bin` for this first step.
  Whether the bootloader already on the device can inflate gzip images depends on the core version it was built
  with.
- **From 1.0.2 to 2.0.0:** upload the raw `firmware.bin` on 1.0.2's **Update** page. 1.0.2 takes a raw image up to
  the free space above itself less 4 KB; the 1.0.2 build measured at 398,608 bytes has 557,056 bytes for it.
  - **Safer for this first step: ArduinoOTA**, which 1.0.2 has on port 8266:
    `espota.py -i <ip> -p 8266 -f firmware.bin` (add `-a <password>` if an OTA password is set). ArduinoOTA checks
    the MD5 of what it stored before it installs it; 1.0.2's web page checks no CRC or MD5.
  - **Keep the power on through the first gzip update after this step** (one time). 1.0.2 was built with flash mode
    QIO, and the update to 2.0.0 keeps the chip's mode in the image header. A gzip image carries DOUT, so the first
    one makes the bootloader rewrite flash sector 0, the sector it starts from itself (it skips that sector when
    nothing in it changed, core `eboot.c`, `copy_raw`). Power lost while that sector is erased leaves a dongle that
    only a serial cable can flash.
- **Later updates, from 2.0.0 on:** use `firmware.bin.gz`. The raw image of this firmware is larger than the free
  space above the running one.
  - web UI, page **Update**
  - `curl -F "firmware=@firmware.bin.gz" http://<ip>/update`
  - ArduinoOTA on port 8266: `espota.py -i <ip> -p 8266 -f firmware.bin.gz` (add `-a <password>` if an OTA password
    is set). `espota.py` is in the `tools` folder of the Arduino core package.
  - PlatformIO's upload over the network sends the raw `firmware.bin`, which does not fit beside a running 2.0.0.
    Use PlatformIO's upload only over a serial cable.

  The dongle checks an upload before the bootloader is told to install it: the header (an ESP8266 image that fits the
  flash chip), the length and a CRC. A raw image carries its CRC from the Arduino core's build; a gzip image must be
  one written by this project's build (`tools/gzip_fw.py`), and it must unpack to less than the flash below the
  stored upload. A gzip file made with another tool is refused.

Do not power off the device during an update or during the reboot that follows: the bootloader copies the new
image into place during that reboot. This holds for every update: power lost at any point of that copy can leave a
dongle that only a serial cable can flash.

### Dongles with 4 MB of flash: the 4 MB build

The regular build uses the first 1 MB of any chip. A dongle whose `flash_size` in `GET /api/v1/info` is `4194304` can
move to the 4 MB build, which has the same features and far more room for updates. It takes two uploads, because the
settings and the radio calibration data have to be put where a change of layout cannot lose them.

| Build | Command | File to upload | Release asset |
|---|---|---|---|
| regular, 1 MB layout | `pio run` | `.pio/build/esp8266/firmware.bin.gz` | `minisplit-buddy-1m.bin.gz` (and `.bin`) |
| transition, 1 MB layout | `pio run -e transition` | `.pio/build/transition/firmware.bin.gz` | `minisplit-buddy-transition.bin.gz` |
| 4 MB layout | `pio run -e esp8266_4m` | `.pio/build/esp8266_4m/firmware.bin.gz` | `minisplit-buddy-4m.bin.gz` |

**Never upload the 4 MB build to anything but the transition firmware or the 4 MB build.** The regular firmware of
this version refuses its `.bin.gz`; do not give its raw `.bin` to 1.0.2 or to other firmware, and do not flash it over
a cable onto a chip smaller than 4 MB.

1. The dongle has to run the regular 2.x firmware and have its settings saved (save the Settings page once if they
   never were). If you want a backup of them that holds the passwords, set a web login now.
2. Upload the transition `.bin.gz` on the **Update** page. It does not control the indoor unit and does not use MQTT;
   the unit keeps running on its own. It joins the network with the stored settings, or opens the fallback access
   point.
3. Open `http://<dongle>/`. **Settings vault** must read `verified`: the settings and the four flash sectors of the
   ESP8266 SDK have been written above 1 MB and read back. Anything else keeps the 4 MB file refused:
   - `none`: there are no stored settings. Upload the regular `.bin.gz`, save the Settings page once, start again.
   - `failed` or `unsupported`: this dongle cannot be moved. Upload the regular `.bin.gz` again.
   - `unreadable`: the vault is damaged with no stored settings to write it from, or was written by a newer version.
     It is left as it is. Upload the regular `.bin.gz`; if the vault is damaged, save the settings there and start
     again, otherwise use the newer version's transition firmware.
   - `choose`: see **Moving again** below.
   - `unchecked`: the transition firmware runs in safe mode after crashes and has checked and written nothing. Press
     **Restart and check again**.

   **Download the settings** saves a copy of them. The file holds the passwords only if a web login is set; without one
   they are left blank in it.
4. Upload the 4 MB `.bin.gz` on the same page and keep the power on. Until the vault is verified the transition
   firmware refuses it.
5. The dongle comes back with the settings the page named. `GET /api/v1/info` shows `"flash_layout":"4m"` and
   `"vault":"verified"`.

**Moving again** (after going back to the regular firmware). The transition firmware always runs with the settings of
the 1 MB layout, so that it is on the network the regular firmware was on. Where the 4 MB build had saved others, the
page names the Wi-Fi network and device name of both and offers the other ones for download:

- The 1 MB settings were not saved since: the 4 MB build starts with the settings it had saved, not with those in use
  in the transition firmware.
- Both were saved since (the regular firmware also saves by itself, for instance after a weekly self clean): the vault
  reads `choose`, and you pick the settings the 4 MB build starts with. The same happens if the vault was lost and the
  4 MB copies hold other settings than the 1 MB ones.
- After a factory reset in the 4 MB build there is nothing to choose: settings saved afterwards in the regular firmware
  are taken. What the 4 MB build saves by itself after the reset (the detected protocol and the name it gives, the self
  clean's dates) does not count. Settings you save there do, and then the rules above apply again.

After a rollback, go back to the 4 MB build only through the transition firmware. A 4 MB image put on over a serial
cable without erasing the flash asks nothing: if the regular firmware saved changed settings after the rollback, the
4 MB build takes those over the ones in the vault; if it saved none, it takes the ones the 4 MB build saved last.

**Going back.** Upload the regular `firmware.bin.gz`: the transition firmware always takes it, and so does the 4 MB
build. The regular firmware reads the settings from where it had them before the move, so it starts with the settings
of that time, not with changes made in the 4 MB build (after a factory reset there, with defaults). The vault still
holds the newer ones for a later move (above). Going back from the 4 MB build makes the bootloader copy from above
1 MB while it rewrites the first sector; a reset during that copy may leave a dongle that needs a serial cable.

**How the 4 MB build treats the settings.** It keeps them in two copies (`0x3FB000`, `0x3EF000`) and writes every
save into the vault (`0x3F6000`, `0x3F7000`) as well. If the vault cannot be brought up to date, a firmware upload is
refused; `POST /update?vault=skip` uploads all the same. If no copy can be read and the vault is damaged or was written
by a newer version, the dongle does not run on defaults: it opens its access point with the web pages and updates
only, saves no settings (a save is answered with an error), and leaves the vault as it is until a factory reset. On a
chip that is not 4 MB it writes no settings at all.
`pio run -t uploadfs` must not be used here either: it overwrites a settings copy.

Over a serial cable, back up the whole chip first: `esptool.py --port <port> read_flash 0 0x400000 backup.bin`.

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

- **Safe mode:**
  - It counts consecutive crash resets (watchdog, exception) in RTC memory.
  - After 3 in a row it boots into safe mode: WiFi, web UI, settings, update and ArduinoOTA only. The AC link,
    bridge and MQTT stay off.
  - After 6 in a row it uses the compiled default settings. The stored ones stay in flash: the settings page shows and
    changes those, behind their own web login.
  - A forgotten login in that state: the control page has **Reset all settings** (and the page left after cancelling
    the login prompt of `/settings` has a **Factory reset** button), or run `curl -X POST http://<device>/factory`; on the fallback access
    point the address is `192.168.4.1`. It erases all settings.
  - Crashes that restart through the core's postmortem handler (abort, panic, failed `new`, stack smashing) are
    counted too, through `custom_crash_callback`.
  - The counter clears after 60 s of uptime. Power-on resets it; deliberate reboots leave it unchanged.
  - The web UI also has **Restart in safe mode**.
- **WiFi cannot be joined:** use the fallback access point (above).
- **Factory reset:** use the web UI button, or hold the button GPIO (if configured) for 10 s. On a 4 MB dongle it
  also removes the copies of the settings that the 4 MB layout left above 1 MB (below). "Done" is shown only if every
  one of them was written or erased.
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
| `/api/state`, `/api/cmd`, `/api/config`, `/api/log`, `/api/raw` | State, commands, settings, frame log |

Example: `curl -d mode=cool -d target=24 -d fan=auto http://<ip>/api/v1/command`

A `POST` that carries an `Origin` header differing from its `Host` header is refused with 403, so that a page of
another site cannot send commands through a browser on your network.

The full list with requests and responses is in [docs/api.md](docs/api.md). Without a web user set, the web UI and API
ask for no login.

The pages are the files of `web/`. The build gzips them into the firmware (`tools/web_embed.py`) and stops if they
take more than 32 KB; they load nothing from the internet.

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
    off people" and swing angles. AUX: mode, set point, fan, turbo, quiet, sleep, health, mildew, display, Fahrenheit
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

## UART wiring

Default: hardware UART0, TX GPIO1, RX GPIO3. Other boards: set the pins by hand under **Settings > Unit connection**;
they apply at once, without a reboot.

| Setting | TX | RX |
|---|---|---|
| UART0: TX GPIO1, RX GPIO3 (hardware UART0, default) | GPIO1 | GPIO3 |
| Swapped: TX GPIO15, RX GPIO13 (hardware UART0 swapped) | GPIO15 | GPIO13 |
| UART0: TX GPIO2, RX GPIO3 (hardware UART0) | GPIO2 | GPIO3 |
| Software serial | any allowed pin | any allowed pin except GPIO16 |

GPIO 6-11 (SPI flash) are refused. GPIO 0, 2 and 15 are boot-strap pins, and the settings page marks them. With the
swapped UART, GPIO1 and GPIO3 cannot carry the LED or the button: the core sets them to inputs when it moves the UART.
A stored setting that still names one of them with that wiring is ignored, and the control and settings pages say so.
Software serial without a TX pin receives only: commands, raw frames and self clean are then refused.

The plug of a Midea dongle is a USB-A shaped connector that does not carry USB. It uses 5 V logic:

| Plug pin | Signal |
|---|---|
| 1 | 5 V |
| 2 (the D- position) | RX of the dongle |
| 3 (the D+ position) | TX of the dongle |
| 4 | GND |

If RX and TX are crossed, change it on the solder pads of the dongle. The firmware does not swap them.

The ESP8266 boot ROM is reported to print on GPIO1 at 74880 baud after a reset, before the firmware runs, and the
firmware cannot stop that. This is not verified here: no statement of it was found in the installed Arduino core.

## Raw TCP bridge

The bridge listens on port 2323 (configurable) for one client. Bytes pass unchanged in both directions at the
line settings of the running protocol. While a client is connected, the running protocol module sends nothing by
default: no replies, polls or commands, and what it had queued is dropped. It still decodes what the AC sends. While
protocol detection is sweeping or waiting to sweep again, bytes from the client are dropped; with no protocol saved
that lasts until a unit is heard (see [Protocol detection](#protocol-detection)). A write to the client waits at most
50 ms without progress, and there is one write per pass of the main loop; what is not taken stays in a 256-byte
buffer. Bytes that cannot be passed on (a full buffer, a sweep, a receive-only wiring) are counted on the status
page.

## Release notes

### 2.0.0

- The firmware is now Mini Split Buddy. It detects AUX, Midea, Haier and TCL; 1.0.2 spoke AUX only.
- **Settings are carried over** from 1.0.2, including WiFi, hostname and MQTT settings. New devices and factory resets
  get the names and the access point password given above.
- **Wiring search removed.** A wiring that 1.0.2 had found, or that was set by hand, is kept; otherwise the default
  (TX GPIO1, RX GPIO3) applies.
- **Fan value `mute` is now `quiet`** in `/api/v1/*`, in the `climate` object of `/api/state` and the MQTT state, and
  in the Home Assistant fan modes. `mute` is still accepted as a command value; automations that compare those values
  with `mute` need `quiet`. With an AUX unit the old top-level key `fan_mode` of `/api/state` and the MQTT state still
  says `mute`. The AUX `mute` switch keeps its name.
- **Abbreviated names are spelled out** in `/api/state` and the MQTT state: `powlim` is now `power_limit`,
  `powlim_value` is `power_limit_value`, `vlouver` is `vertical_louver` and `hlouver` is `horizontal_louver`.
  Automations that read the old keys need the new ones. As command names `powlim`, `powlim_value`, `vlouver` and
  `hswing` (now `horizontal_swing`) are still accepted with an AUX unit.
- **Rolling back:** once this version has saved settings, an older firmware does not get them: it starts with the
  settings from before the update or with its own defaults (details under **Downgrade to 1.0.2** above).
- **Do not run `pio run -t uploadfs`**: it overwrites the second settings copy.
- **Updates from this version on use `firmware.bin.gz`** (details under **Flash** above).
- **MQTT discovery entity changes:**
  - The device's manufacturer is `Mini Split Buddy`; its model names the active protocol.
  - The climate entity reads the `climate` object of the state and offers only the modes, fan speeds, swing values and
    set point limits of the active protocol.
  - Entities for functions the active protocol does not have are removed (empty retained config message).
  - New, depending on the protocol: switches for its functions (for AUX also Turbo, Mute, Fahrenheit display and
    Power limit), a Power limit value number and a Vertical louver select (AUX), a Weekly self clean switch and a Last
    weekly self clean sensor, and a Last command error sensor (Midea, TCL). Midea units that report them also get a Self
    clean running sensor, "Keep air off people" and Ionizer switches and two swing angle selects.
- **Temperatures are declared as Celsius** (`temperature_unit` in the climate discovery config). A Home Assistant or
  openHAB system set to Fahrenheit now converts them; before, it showed the Celsius numbers as they were. Automations
  in such a system that used the raw numbers need the Fahrenheit values. The dongle rounds a converted set point to
  the unit's step (0.5 or 1 degree).
- **Host name:** a dongle with an automatic name is renamed after its protocol (see [Network](#network)).

## Releases

A binary release is a `firmware.bin` or `firmware.bin.gz` handed out by the copyright holders or an authorized
distributor, under the asset names of the table in [Flash](#dongles-with-4-mb-of-flash-the-4-mb-build). The image contains libraries under the LGPL 2.1, so whoever publishes a release does the following
(section 6 of [the license text](licenses/LGPL-2.1.txt), the way of its item a):

- Build the image without `src/secrets.h`: the values in that file, the WiFi password among them, are compiled into the
  image.
- Say in the release notes: "This firmware uses the ESP8266 Arduino core and EspSoftwareSerial. Both are covered by the
  GNU Lesser General Public License 2.1; a copy is attached."
- Attach to the same release, next to the image:
  - `LICENSE`, `THIRD-PARTY.md` and the `licenses/` folder, which holds the LGPL 2.1 text;
  - the source of the linked LGPL libraries as installed for the build: the PlatformIO package
    `framework-arduinoespressif8266` 3.30102.0, which holds the ESP8266 Arduino core 3.1.2 and SoftwareSerial
    (EspSoftwareSerial 8.0.1);
  - this project's source at the release's tag, and the PubSubClient 2.8 source that the build used, so that the image
    can be linked again with a changed library.

The archives are made by hand after the build, from the project folder; publishing is not automated:

```sh
grep '"version"' ~/.platformio/packages/framework-arduinoespressif8266/package.json
tar -czf framework-arduinoespressif8266-3.30102.0.tar.gz -C ~/.platformio/packages framework-arduinoespressif8266
tar -czf PubSubClient-2.8.tar.gz -C .pio/libdeps/esp8266 PubSubClient
git archive --format=tar.gz --prefix=minisplit-buddy/ -o minisplit-buddy-source.tar.gz <release tag>
tar -czf licenses.tar.gz LICENSE THIRD-PARTY.md licenses
```

`~/.platformio` is PlatformIO's default folder. `platformio.ini` pins the platform to `espressif8266@4.2.1` and, with
`platform_packages`, the framework package to 3.30102.0. The first command shows the version installed in that folder.
Before you make the archives, check that it shows 3.30102.0; if it shows another version, do not archive that folder.

The firmware itself shows a notice naming these libraries and their license, on the update page and in
`/api/v1/info` (`library_notice`).

To link the image again with a changed library, unpack the three source archives:
`minisplit-buddy-source.tar.gz` (this project), `framework-arduinoespressif8266-3.30102.0.tar.gz` (the Arduino core
and SoftwareSerial) and `PubSubClient-2.8.tar.gz` (the MQTT client). Change the framework package in
`~/.platformio/packages/` and run `pio run` in the project folder. What a recipient may do with the result is in
[LICENSE](LICENSE), term 6.

## Layout

```
src/main.cpp      setup/loop, OTA, reboot scheduling, LED and button
src/config.*      settings struct, two-copy flash storage with CRC32, defaults
src/settings.*    settings fields, parsing and checks
src/safemode.h    crash-loop counter and forced safe mode
src/diag.h        run record across resets, loop-stall watchdog
src/netmgr.*      WiFi station, fallback AP, static IP, NTP
src/acuart.h      UART link to the AC
src/hal/*.h       hardware abstraction: one interface per header, resolved at compile time
src/hal/esp8266/  its ESP8266 side: inline definitions, and acuart (hardware UART0 variants, software serial),
                  safemode (RTC memory), diag (RTC memory), upload and imagecheck (Updater, eboot)
src/acaux.*       AUX protocol engine
src/proto/*       protocol interface, registry and modules (AUX, Midea, Haier, TCL)
src/protodetect.* protocol detection
src/bridge.*      raw TCP bridge
src/cleansched.*  weekly self clean at night, and the restore afterwards
src/autoname.h    host name after the detected protocol
src/api_core.*    v1 API documents, command parsing, discovery documents
src/apiv1.*       v1 API routes and event stream
src/mqtt.*        MQTT and Home Assistant discovery
src/web.*         web UI and the other JSON endpoints
src/imagecheck.h  checks of an uploaded firmware image
src/upload.h      what decides whether an uploaded file is installed (web and ArduinoOTA)
src/boot.*        the stored settings at boot and at a factory reset (regular and 4 MB builds)
src/vault.*       copy of the settings and SDK sectors above 1 MB (transition and 4 MB builds)
src/flashwide.h   flash access above the size the running image's header names
src/transition/*  the transition firmware
ld/               linker script of the 4 MB build
src/version.h     compiled-in copyright and library notice strings
web/              the web pages (HTML, CSS, JavaScript); the build packs only their code and licence comment
reference/        the extracted AUX protocol spec (AUX_SPEC.md), citing the upstream sources by git blob
docs/             API and openHAB documentation
test/native/      host-side tests
tools/            build_id.py (build id), web_embed.py (packs web/), gzip_fw.py (writes firmware.bin.gz)
hardware/case/    printable case
```

## License

[Mini Split Buddy Firmware License 1.0](LICENSE): the PolyForm Strict License 1.0.0 with additional terms. It is
source-available, not open source. In short (the LICENSE file is what counts): personal, non-commercial use by an
individual; no use by companies or other organizations; no sale, resale, bundling with hardware or other products, and
no redistribution, modified or not, without the copyright holders' prior written authorization. An individual may
create `src/secrets.h`, build and install on their own devices for personal, non-commercial use, with no other change
and no passing on of copies (term 5). Whoever receives a compiled image from the copyright holders or an authorized
distributor may modify it for their own use and reverse-engineer it to debug those changes (term 6). The ESP8266
Arduino core and PubSubClient, which a built image contains, stay under their own licenses.

The public repository may be viewed and forked on GitHub as GitHub's terms allow. Any other use is bound by the
license.
