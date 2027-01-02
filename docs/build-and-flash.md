# Build and flash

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
hexadecimal digits. Once the protocol is known the host name follows it (see [Network](setup.md#network)). The default time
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
  [Online updates and signed files](updates.md#online-updates-and-signed-files)), the header (an ESP8266 image that fits the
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
