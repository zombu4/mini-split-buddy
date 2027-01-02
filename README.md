# Mini Split Buddy

Firmware (`minisplit-buddy`) for a DIY ESP8266 WiFi dongle with 4 MB of flash on a mini split air conditioner. It
speaks the unit's UART protocol natively (AUX, Midea, Haier or TCL) and works on your own network without a cloud
(an optional [cloud link](#cloud-link), off by default, is in the source): a
web UI, a versioned local API, MQTT with Home Assistant discovery, a raw 1:1 TCP bridge and two independent
over-the-air update paths. It has been run on DIY dongles only, not on the dongles that air conditioner makers ship.

It is source-available, not open source. Personal, non-commercial use only; see [License](#license).

- [docs/api.md](docs/api.md): HTTP API, event stream, MQTT topics and discovery
- [docs/openhab.md](docs/openhab.md): openHAB setup, by discovery or with HTTP or MQTT files
- [server/README.md](server/README.md): running your own cloud gateway server, and its API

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
cloud link, for AUX, Haier hOn and Midea units that report the function ([docs/api.md](docs/api.md)). AUX and Haier hOn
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

## Build

```sh
pip install platformio
pip install --require-hashes -r tools/requirements.txt   # into the Python that runs PlatformIO
pio run
```

A build of `esp8266_4m` takes the public cloud server's name and keys from `src/cloud_server.h`, which is in the
source; `python3 tools/set_cloud_server.py '<connection line>'` writes it anew. The `*_testkeys` environments use made-up
server values and are for tests only.

**AUX timing on a dongle that already has settings.** New settings, and settings after a reset of all of them, start
with a status interval (`poll_ms`) of 4000 ms and a reply timeout (`reply_timeout_ms`) of 800 ms, the figures of the
Della's factory module. An update does not change stored settings: a dongle set up with an earlier release keeps what it
has (7000 ms and 580 ms were the defaults). To use the new figures, enter 4000 and 800 on the settings page, under
**AUX timing**.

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

The build writes `.pio/build/esp8266_4m/firmware.bin` and `firmware.bin.gz` (see [Flash](#flash)). It targets a
4 MB flash layout (`ld/eagle.flash.4m.vault.ld`) with flash mode DOUT and needs a flash chip of 4 MB. The version is
`FW_VERSION` in `platformio.ini`; the build id in `GET /api/v1/info` is the git short hash of the source, with `-dirty`
added for uncommitted changes (`tools/build_id.py`; without a git checkout it is the compile date and time).

The settings are kept in two copies (flash `0x3FB000` and `0x3EF000`). A save overwrites the older copy and reads it
back, so a power loss during a save leaves the previous settings. `0x3EF000` is in the filesystem area of the layout:
the firmware has no filesystem and refuses a filesystem upload over the network. Do not run `pio run -t uploadfs`:
over a cable it overwrites a settings copy.

Host-side tests (no hardware): `sh test/native/run.sh`. They need a C++17 compiler and run the protocol modules,
detection, settings storage, the API documents, the self clean scheduler and the update image checks against stubs.
The web page and image checks also need `python3`, the web page and page script checks need Node.js (`node`), and the
discovery template check needs the Python package `jinja2`. With `JINJAVA_CP` set to the class path of Jinjava the
templates are rendered with Jinjava too (needs Java). With `MSB_PLAYWRIGHT` set to a `playwright-core` directory (and
`MSB_CHROMIUM` to a Chromium, if not its own) the packed web pages are also compared with their sources in a browser:
style rules, documents and pictures, in Chromium and, on macOS, in WebKit (needs `swiftc`).

## Flash

- **A new dongle** (a DIY ESP8266 board, whatever firmware is on it): flash it over a serial cable; the chip must be
  4 MB. If you may want its firmware back, save the whole flash first: `esptool.py --port <port> read_flash 0 0x400000 backup.bin`
  (`esptool.py --port <port> flash_id` shows the chip's size). Then
  `pio run -e esp8266_4m -t upload --upload-port <serial port>`.
- **Updates** of a dongle that runs this firmware use the signed release file `minisplit-buddy-4m.bin.gz`:
  - web UI, page **Update**
  - `curl -F "firmware=@minisplit-buddy-4m.bin.gz" http://<ip>/update`
  - ArduinoOTA on port 8266: `espota.py -i <ip> -p 8266 -f minisplit-buddy-4m.bin.gz` (add `-a <password>` if an update
    (OTA) password is set, or `-a <web password>` if none is set and a web login is; without both ArduinoOTA is open).
    `espota.py` is in the `tools` folder of the Arduino core package.
  - PlatformIO's upload over the network sends the raw `firmware.bin`, which is refused as unsigned. Use PlatformIO's
    upload only over a serial cable.

  The dongle checks an upload before the bootloader is told to install it: the release signature (see
  [Online updates and signed files](#online-updates-and-signed-files)), the header (an ESP8266 image that fits the
  flash chip), the length and a CRC. A gzip image must be one written by this project's build (`tools/gzip_fw.py`),
  and it must unpack to less than the flash below the stored upload. A gzip file made with another tool is refused.

Do not power off the device during an update or during the reboot that follows: the bootloader copies the new
image into place during that reboot. This holds for every update: power lost at any point of that copy can leave a
dongle that only a serial cable can flash.

### Flash layout and settings

The firmware uses 4 MB of flash: `flash_size` in `GET /api/v1/info` is `4194304` and `flash_layout` is `"4m"`.

**Never upload the 4 MB build to 1.0.2 or to other firmware, and do not flash it over a cable onto a chip smaller than
4 MB.**

**A dongle still on the 1 MB layout.** Releases from 2.4.1 on carry no 1 MB and no transition file; flash such a dongle,
if its chip is 4 MB, over a serial cable. Without an erase the 4 MB build reads the settings it had. Without a cable, a
4 MB chip can still be moved by the transition file and then the 4 MB file of release v2.1.0, by the steps of that
release's README; from 2.1.0 the dongle updates as usual.

**How the firmware treats the settings.** It keeps them in two copies (`0x3FB000`, `0x3EF000`) and writes every
save into the vault (`0x3F6000`, `0x3F7000`) as well. If the vault cannot be brought up to date, a firmware upload is
refused; `POST /update?vault=skip` uploads all the same. If no copy can be read and the vault is damaged or was written
by a newer version, the dongle does not run on defaults: it opens its access point with the web pages and updates
only, saves no settings (a save is answered with an error), and leaves the vault as it is until a factory reset. On a
chip that is not 4 MB it writes no settings at all.
`pio run -t uploadfs` must not be used here either: it overwrites a settings copy.

Over a serial cable, back up the whole chip first: `esptool.py --port <port> read_flash 0 0x400000 backup.bin`.

### Online updates and signed files

The firmware (2.4.0 on) can update itself from this repository's GitHub releases, and
it installs only files that carry a release signature: on the **Update** page, over ArduinoOTA and from GitHub. An
unsigned or raw image is refused, and so is a release older than the running one. For files you upload yourself (the Update page and ArduinoOTA) the refusals can
be switched off at the dongle (below); a download from GitHub always has to be a signed release newer than the running
one.

- **Check for updates** on the **Update** page asks GitHub for the newest release. It reports only; it never installs.
  **Check once a day** does the same by itself. It is off unless switched on.
- **Open the page by address or name.** Every change, not only an update, is taken only from a page opened by the
  dongle's IP address or `name.local`, not through another DNS name such as a router's `name.lan` or a proxy's. With a
  stored host name that holds a dot, only the IP address works.
- **There is no rollback.** An installed update replaces the running firmware. After three crashes in a row the
  dongle starts in safe mode without the AC link, MQTT and bridge, but safe mode starts the same network and web code:
  a release that faults there can only be replaced over a serial cable.
- **Without a web login** any device on your network can install a newer signed release, upload a signed file (a signed
  test build too) and ask for the signature check to be switched off (below). Set a web login to prevent this.
- **Install** downloads the file and verifies it before anything is switched over. It needs a release newer than the
  running one. Keep the dongle powered. While it runs, settings, restarts, factory reset and other
  uploads wait; the factory-reset button still works: it ends the install, erases the settings and restarts the running
  firmware.
- **What the pages say.** During a check the **Update** page says `Checking`; the control page keeps the values it shows
  and reports nothing. During an install the Update page says `Downloading: N %. Keep the dongle powered.`, then
  `Installed. The dongle restarts now; this page reloads in 30 seconds.`, and the control page says
  `Installing an update` with its controls off. A failed install shows `Not installed: <reason>. The running firmware
  stays.` on the Update page; where the dongle restarts after it, the control page says `Restarting after an update`.
- **Offer pre-releases** (off unless switched on) includes versions such as `2.4.1-rc1`. A dongle on a pre-release
  with the switch off stays on it until a newer full release appears.
- **What is verified:** the signature of the file, its board, and its version. The connection to GitHub is encrypted,
  but the server's certificate is not checked: what GitHub or anyone in between reports as the newest version is not
  trusted until the file's signature has been verified.
- **Testing:** a test build (a version such as `2.4.1-neverkeeps`) is taken only by hand, on
  `/update?testbuild=1`.

**Installing something else: switching the signature check off.** The dongle is yours. **Require signed firmware** is
on by default; with it off, the Update page and ArduinoOTA also take unsigned files and older versions, and the page
says "Signature checking is off". The online install is not affected: the server's certificate is not checked, so the
signature is what tells a download from GitHub apart from one that someone on the way made. Switching it off takes a
power cycle at the unit. Without a web login a device on your network can keep a request waiting, so that any power cut
counts as that power cycle, and can then switch the check off and install unsigned firmware. Set a web login to
prevent this. The steps:

1. On the **Update** page press **Switch signature checking off**.
2. Within 10 minutes, pull the dongle's plug and put it back. A restart from the page, a crash or a reset does not
   count and drops the request.
3. Within 10 minutes after that, press **Confirm: checking off** on the Update page.

While a request is pending, and while the check is off, every page says so, a page already open within half a minute.
Asking again while a request is pending changes nothing. A restart drops it, so if you did
not make it, restart the dongle from the Control or Settings page and set or change the web password: until that restart
or the next power cycle the request stands.

**Require signed firmware** on the same page switches it on again at once, and so does a factory reset. A serial cable
works whatever the setting is. With the check off, a file still has to be a firmware for this chip that fits:

- a raw image (`.bin`) with a valid ESP8266 image header for a flash chip no larger than this one. An image with the
  Arduino core's length and CRC has to match them; one without has to hold all the segments its header names;
- a plain `.bin.gz` of any project (one gzip member), if it unpacks to such a header. It is built for DOUT flash
  mode, or for the mode the dongle runs in, because the mode inside a gzip file cannot be changed. Before anything is
  installed the dongle unpacks all of it and refuses it unless the result has the CRC32 and length the file ends with;
  the Update page, in a browser that can unpack gzip, checks the same before sending it;
- a `.bin.gz` of this repository's build, checked as before.

Other firmware does not roll back by itself: if it does not start or cannot be reached, only the serial cable recovers
the dongle. The Update page asks before it installs a file that is not Mini Split Buddy firmware.

**Keys and releases** (for the copyright holders). `python3 tools/make_release_keys.py <release key> <backup key>`
makes the release key and the offline backup key, written outside the repository and encrypted with the passphrase
typed at the prompt (any length; Enter alone writes the key unencrypted, protected only by where it is kept), and puts
the public keys into `src/release_key.h`; commit that file. The committed file holds this project's public keys. With
test keys in it the environment `esp8266_4m` does not build a release version; `esp8266_4m_testkeys` takes the test
keys of `test/native/test_keys/`, for tests only. A release is
built, then signed with `python3 tools/sign_release.py --version <x.y.z> --key <release key> --out <directory>
--archives <directory of the source archives> --notes <release notes>`. It writes every asset of the release: the
signed file, `licenses.zip`, copies of the source archives, and `SHA256SUMS.txt`. Before writing them it runs the
bootloader's inflate on the file, as built and as signed (it needs the ESP8266 core the build installed), and where
`firmware.bin` lies beside the file given with `--esp` the file has to hold that image. Publish them under the tag `v<x.y.z>`, as a pre-release for `-rcN`. It takes only the release key; test
builds are signed with it too, and the host tests use test keys.

Keep the backup key off the working machine. It signs nothing: the tool takes it only with `--release-key-lost`. Losing
both private keys means that later files can only be installed over a serial cable.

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

## Cloud link

The cloud link lets you see and control the unit from anywhere through a server's website: state and temperatures, and
the commands of `POST /api/v1/command`. It is **off by default**, and with it off the dongle looks up and sends nothing
to a cloud server. It needs no inbound port and no router change. Firmware updates, settings changes, restarts, factory
reset, raw frames and the frame log are not offered from the cloud.

> **Release candidate:** the cloud link is in builds of `esp8266_4m` from this source, version 2.5.0-rc1 and later; no
> published release has it yet. Release candidates of 2.5.0 have run it on two dongles, on an AUX unit and on a MRCOOL
> (Midea) unit, against a live server: linking by the pasted line, staying connected, and on the website the unit's
> state and temperatures and changes of the set temperature. Treat what is not named here as not yet tried on hardware.

**Which server.** A link line names the server: its name, ports and public keys. The line comes from the website of the
server you want, the public one (`nexus.northcaptiva.com`, whose name and keys are also built into the firmware) or
your own (see [server/README.md](server/README.md)).

**Linking.**

1. On the website, sign in and press **Add a dongle** (or sign up: the account is made when your dongle links). It
   shows one line starting with `msb2;`, with a **Copy** button. The line works once, for 30 minutes.
2. On the dongle's settings page, section **Cloud**, paste the line and press **Link**, check the server it names, and
   confirm with **Link**.
3. The website shows the dongle, and the dongle's page shows the account it is linked to.

A line that does not parse changes nothing, and a working link stays until the new one is made: if the new line is
refused, has run out or is cancelled, the earlier link is used again. **Cancel linking** ends a waiting line. **Turn
off** closes the link and keeps it for **Turn on**. A waiting line survives a restart.

**Web password.** Turning the link on without a web password opens a popup, and the question before linking says so
too. A web password is optional; it keeps others on your home network from linking or unlinking the dongle.

**Wi-Fi changes.** Saving another Wi-Fi network name ends the cloud link (the settings page asks first; the API and a
restored backup do not ask). After you change the dongle's Wi-Fi network, your account shows it as offline until you
paste a new line from **Add a dongle** into it. A new Wi-Fi password alone changes nothing.

**Before you give a dongle away**, press **Forget this cloud link**. A connected dongle also removes itself from the
account; one that is not connected leaves an offline entry there, which you remove on the website. Then also do a
**factory reset**: "Forget" keeps the dongle's random login name, and where the server did not hear of it, the next
holder is answered "linked to another account". A factory reset erases the link and the name. A network with exactly the same name counts as the same network. Going back to older firmware and
saving the online update switches, or doing a factory reset there, ends the link as well.

**Updating to 2.5.0-rc7.** A linked dongle reconnects by itself under the name it had. It takes a random login name
with the next link line you paste: the website then shows it as a new entry; remove the old, offline one (first, if the
account already holds 20 dongles) and name the new one. Going back to 2.5.0-rc6 or earlier after that needs a new line,
as that firmware does not know the random name.

**A power cut while one of the online switches is being saved** (the link's on switch included) can lose it, and a new
link line is then needed. The other settings are not touched.

**Gaps in the link.**

- It is closed while the dongle checks for an update (the daily check too) or installs one, and the website shows the
  dongle offline meanwhile. It connects again afterwards.
- No new connection is tried while a TCP bridge client is connected, while a unit command is pending, in safe mode, or
  for the first 10 minutes after a restart from a fault.
- After a failure it tries again after 5, 10, 20 seconds and so on up to 15 minutes, and hourly after ten failures.
- While the link is on, the local MQTT connection uses a keep-alive of 60 seconds instead of 15, so your broker notices
  a dead dongle later.

The dongle needs outbound TCP to the server's two ports (the installer's defaults are 8883 and 8884); the page says
when it cannot open a connection to one ("cannot reach ...") and, apart from that, when the connection opens but the
secure handshake fails ("secure connection to ... failed (error n)", with the TLS library's error number). The other
states it shows include "not linked: paste a line from your website's Add a dongle", "removed from the account",
"the server no longer accepts this dongle: paste a new line from Add a dongle", "not enough free memory" and "the
server ignores the fragment length". The connection is TLS, and the dongle checks the server's public key, not its
certificate's name or dates.

**What is sent and kept.**

- Sent: a random login name made on the dongle (a dongle linked by firmware before 2.5.0-rc7 keeps, until its next
  link line, a name made from the chip's factory MAC address: a hash, from which the address can be found by trying),
  a password made on the dongle, the host name, firmware version, capabilities and the unit's state. The default host
  name ends in the chip id.
- Not sent: Wi-Fi name or password, home network addresses, web login, local MQTT settings, location, frame log.
- The server sees your public IP address and when the dongle is online, which with the state can show when a home is in
  use. Its operator can read what passes; behind a proxy such as Cloudflare the proxy can too (passwords, link lines,
  commands and state of the website's traffic).
- Kept there: your user name, e-mail address and password hash, and each dongle's name, firmware version, protocol,
  last contact and identifier. The unit's state is held in memory only. Deleting the account deletes these; backups age
  out after 30 days.
- With automations also kept there: your time zone, your location if you give it, your rules and waiting settings, run
  hours for the filter reminder, notices for 30 days and the push addresses of your browsers.

**Automations.** A server of version 1.1.0-rc1 or later can set the unit by rules: at a time or at sunrise or sunset, at
a room temperature, when a self clean starts or finishes, and after a number of run hours; it can also send a notice.
The rules run on the server only, not on the dongle. After a rule's self clean the unit is put back as it was: an AUX
unit as soon as the end of the clean is seen (it cuts the dongle's power shortly afterwards), any other 10 minutes
later. See [server/README.md](server/README.md#automations).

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
- **WiFi cannot be joined:** use the fallback access point (above).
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
| `/api/cloud` | State of the [cloud link](#cloud-link) and its actions |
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

The full list with requests and responses is in [docs/api.md](docs/api.md). Without a web user set, the web UI and API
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

## Release notes

### 2.4

- **RTL8720CF dongles are no longer supported:** releases from 2.4.1 on carry no file for them.
- **1 MB dongles and the transition firmware are no longer supported.** A 1 MB dongle refuses the 4 MB file ("not a
  gzip image written by the build"); that is expected.
- **Address the dongle by its IP address or `name.local`.** Every `POST` under another name is refused with 403: scripts,
  Home Assistant and openHAB rules that use a router's `name.lan`, a DDNS name or a proxy's name need the IP address or
  `name.local`.
- **With a web login set, the TCP bridge asks for it:** a bridge client sends `AUTH <user>:<password>` first (see
  [Raw TCP bridge](#raw-tcp-bridge)).
- **ArduinoOTA asks for the web password** when a web login is set and no update password is: `espota.py` needs
  `-a <web password>`.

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
  settings from before the update or with its own defaults.
- **Do not run `pio run -t uploadfs`**: it overwrites a settings copy.
- **Updates from this version on use a `.bin.gz`** (details under **Flash** above).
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

A binary release is one or more firmware files handed out by the copyright holders or an authorized distributor,
such as `minisplit-buddy-4m.bin.gz`. The images contain
libraries under the LGPL 2.1, so whoever
publishes a release does the following (section 6 of [the license text](licenses/LGPL-2.1.txt), the way of its item a).

The LGPL parts of each image, and where their source is:

| Image | LGPL part | Source: package and version, as `platformio.ini` pins them | Upstream |
|---|---|---|---|
| ESP8266 | ESP8266 Arduino core 3.1.2 and its libraries `ESP8266WiFi`, `ESP8266mDNS`, `ArduinoOTA`, `Ticker` | `framework-arduinoespressif8266` 3.30102.0 (`platform_packages`) | <https://github.com/esp8266/Arduino> |
| ESP8266 | `ESP8266WebServer`, a changed copy of the core's library | `lib/MsbWebServer` of this project, in `minisplit-buddy-source.tar.gz` | <https://github.com/esp8266/Arduino> |
| ESP8266 | SoftwareSerial (EspSoftwareSerial 8.0.1) | in the same package | <https://github.com/plerup/espsoftwareserial> |

PubSubClient 2.8 (MIT, <https://github.com/knolleary/pubsubclient>) is in every image; its
source is attached too, so that an image can be linked again. [THIRD-PARTY.md](THIRD-PARTY.md) lists every other part.

- Build the images without `src/secrets.h`: the values in that file, the WiFi password among them, are compiled into an
  ESP8266 image.
- Say in the release notes: "This firmware uses the ESP8266 Arduino core and EspSoftwareSerial. Parts of them are
  covered by the GNU Lesser General Public License 2.1; a copy is attached."
- Publish every version as a pre-release first. Mark that same release as the latest only after its ESP8266 file has
  booted on both ESP8266 test dongles.
- Attach to the same release, next to the images:

| Asset | What it holds |
|---|---|
| `licenses.zip` | `LICENSE`, `THIRD-PARTY.md` and `licenses/`, with the LGPL 2.1 text; written by `tools/sign_release.py` |
| `SHA256SUMS.txt` | written by `tools/sign_release.py` |
| `minisplit-buddy-source.tar.gz` | this project's source at the release's tag |
| `framework-arduinoespressif8266-3.30102.0.tar.gz` | ESP8266 core and SoftwareSerial |
| `PubSubClient-2.8.tar.gz` | the MQTT client |

`tools/sign_release.py` writes the first two and copies the archives beside the signed file. The source archives are made by hand after the build, from the project folder, into the directory given
to `--archives`; archives to be attached to a release by hand are checked first with
`python3 tools/sign_release.py --check-archives <directory>`,
which writes nothing. Publishing is not automated. The commands are those of the `tar` of macOS; the options keep your user name out of the archives (GNU tar:
`--owner=0 --group=0 --numeric-owner`):

```sh
grep '"version"' ~/.platformio/packages/framework-arduinoespressif8266/package.json
pack() { COPYFILE_DISABLE=1 tar --uid 0 --gid 0 --uname root --gname root --exclude .git --exclude __pycache__ "$@"; }
pack -czf framework-arduinoespressif8266-3.30102.0.tar.gz -C ~/.platformio/packages framework-arduinoespressif8266
pack -czf PubSubClient-2.8.tar.gz -C .pio/libdeps/esp8266_4m PubSubClient
git archive --format=tar.gz --prefix=minisplit-buddy/ -o minisplit-buddy-source.tar.gz <release tag>
```

`~/.platformio` is PlatformIO's default folder. The first command shows the version installed there. Before you make the
archives, check that it shows 3.30102.0; if it shows another version, do not archive that folder.

The ESP8266 firmware itself shows a notice naming its libraries and their license, on the update page and in
`/api/v1/info` (`library_notice`).

To link an image again with a changed library, unpack `minisplit-buddy-source.tar.gz` (this project) and the archives
of the libraries for that image. Put a changed `framework-arduinoespressif8266` in
`~/.platformio/packages/` and run `pio run -e <environment>` in
the project folder, here `esp8266_4m`. The build needs the packages of
`tools/requirements.txt` in the Python that runs PlatformIO (`pip install --require-hashes -r tools/requirements.txt`,
again after PlatformIO is reinstalled). A dongle takes an image you built
yourself over a serial cable, or on the Update page with the signature check switched off (above). What a recipient may
do with the result is in [LICENSE](LICENSE), term 6.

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
src/relsig.h      release versions and the signature a release file carries
src/release_key.h the public keys those signatures are checked with
src/online.*      update check and download from the GitHub releases
src/cloud*        the cloud link: state machine, stored record (flash `0x3F9000`, `0x3FA000`), login name and key,
                  sign-up request
server/           the cloud gateway server: installer, web app and pages (see server/README.md)
src/onlineprefs.* the two switches of the online update
third_party/      BearSSL, for the host tests
lib/              changed copy of the web server library (LGPL 2.1 or later, not under LICENSE)
src/boot.*        the stored settings at boot and at a factory reset
src/vault.*       copy of the settings above 1 MB
src/flashwide.h   flash access above the size the running image's header names
ld/               linker script
src/version.h     compiled-in copyright and library notice strings
web/              the web pages (HTML, CSS, JavaScript); the build packs only their code and licence comment
reference/        the extracted AUX protocol spec (AUX_SPEC.md), citing the upstream sources by git blob
docs/             API and openHAB documentation
test/native/      host-side tests
tools/            build_id.py (build id), web_embed.py (packs web/), gzip_fw.py (writes firmware.bin.gz),
                  make_release_keys.py and sign_release.py (keys and signed release files), release_key_guard.py
                  (no release build with test keys), relsign.py (the signed file's format), web_online.py (the update
                  page's signed-update parts), rodata_flash.py (constants to flash), heap_budget.py (heap check after the link),
                  requirements.txt (Python packages of the build and the tests),
                  make_cloud_key.py, set_cloud_server.py, cloud_server_guard.py (keys and public values of the cloud
                  server), make_server_key.py, pack_server.py, sign_server.py (server releases)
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
