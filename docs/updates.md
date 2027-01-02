# Updates and releases

## Online updates and signed files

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

## Release notes

### 2.4

- **RTL8720CF dongles are no longer supported:** releases from 2.4.1 on carry no file for them.
- **1 MB dongles and the transition firmware are no longer supported.** A 1 MB dongle refuses the 4 MB file ("not a
  gzip image written by the build"); that is expected.
- **Address the dongle by its IP address or `name.local`.** Every `POST` under another name is refused with 403: scripts,
  Home Assistant and openHAB rules that use a router's `name.lan`, a DDNS name or a proxy's name need the IP address or
  `name.local`.
- **With a web login set, the TCP bridge asks for it:** a bridge client sends `AUTH <user>:<password>` first (see
  [Raw TCP bridge](setup.md#raw-tcp-bridge)).
- **ArduinoOTA asks for the web password** when a web login is set and no update password is: `espota.py` needs
  `-a <web password>`.

### 2.0.0

- The firmware is now Mini Split Buddy. It detects AUX, Midea, Haier and TCL; 1.0.2 spoke AUX only.
- **Settings are carried over** from 1.0.2, including WiFi, hostname and MQTT settings. New devices and factory resets
  get the names and the access point password given under [Network](setup.md#network).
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
- **Updates from this version on use a `.bin.gz`** (see [Flash](build-and-flash.md#flash)).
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
- **Host name:** a dongle with an automatic name is renamed after its protocol (see [Network](setup.md#network)).

## Releases

A binary release is one or more firmware files handed out by the copyright holders or an authorized distributor,
such as `minisplit-buddy-4m.bin.gz`. The images contain
libraries under the LGPL 2.1, so whoever
publishes a release does the following (section 6 of [the license text](../licenses/LGPL-2.1.txt), the way of its item a).

The LGPL parts of each image, and where their source is:

| Image | LGPL part | Source: package and version, as `platformio.ini` pins them | Upstream |
|---|---|---|---|
| ESP8266 | ESP8266 Arduino core 3.1.2 and its libraries `ESP8266WiFi`, `ESP8266mDNS`, `ArduinoOTA`, `Ticker` | `framework-arduinoespressif8266` 3.30102.0 (`platform_packages`) | <https://github.com/esp8266/Arduino> |
| ESP8266 | `ESP8266WebServer`, a changed copy of the core's library | `lib/MsbWebServer` of this project, in `minisplit-buddy-source.tar.gz` | <https://github.com/esp8266/Arduino> |
| ESP8266 | SoftwareSerial (EspSoftwareSerial 8.0.1) | in the same package | <https://github.com/plerup/espsoftwareserial> |

PubSubClient 2.8 (MIT, <https://github.com/knolleary/pubsubclient>) is in every image; its
source is attached too, so that an image can be linked again. [THIRD-PARTY.md](../THIRD-PARTY.md) lists every other part.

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
do with the result is in [LICENSE](../LICENSE), term 6.
