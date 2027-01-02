# Mini Split Buddy

Firmware (`minisplit-buddy`) for a DIY ESP8266 WiFi dongle on a mini split air conditioner. It controls the unit over
your own network, with no cloud needed, and has been run on DIY dongles only, not on the makers' own dongles.

- Web UI and a versioned local API
- MQTT with Home Assistant discovery, and openHAB
- Raw 1:1 TCP bridge
- Two independent over-the-air update paths
- Optional cloud link, off by default

## Supported units

| Protocol | Units | Tried on a real unit |
|---|---|---|
| AUX | Units with the AUX UART protocol, such as a Della (AUX protocol) unit | yes |
| Midea | Midea, MRCOOL, Electrolux, Carrier and others on this protocol | MRCOOL only |
| Haier smartAir2 | Haier units with the smartAir2 command set | no |
| Haier hOn | Haier units with the hOn command set | no |
| TCL | TCL units | no |

A brand name does not say which protocol a unit speaks; the dongle detects it. [Unit details](docs/units.md)

## Get started

You need an ESP8266 dongle with a 4 MB flash chip and a serial cable.

**1. Build.**

```sh
pip install platformio
pip install --require-hashes -r tools/requirements.txt   # into the Python that runs PlatformIO
pio run
```

**2. Flash** the dongle over the serial cable.

```sh
pio run -e esp8266_4m -t upload --upload-port <serial port>
```

**3. Set up WiFi.** Join the access point `minisplitbuddy-<chip id>` (password `minisplitbuddy`), open
`http://192.168.4.1` and enter your network on the Settings page.

**4. Open the web page** at the dongle's IP address or `<hostname>.local`, and set a web login.

To compile the WiFi settings in, create `src/secrets.h` (ignored by git) before you build:

```c
#pragma once
#define DEFAULT_WIFI_SSID   "my-network"
#define DEFAULT_WIFI_PASS   "my-password"
#define DEFAULT_HOSTNAME    "minisplit-1"
#define DEFAULT_NTP_SERVER  "192.0.2.1"
#define DEFAULT_TIME_ZONE   "CET-1CEST,M3.5.0,M10.5.0/3"
```

More: [build, flash and wiring](docs/build-and-flash.md), [network, web page and features](docs/setup.md)

## Home Assistant, MQTT and openHAB

Home Assistant finds the dongle by MQTT discovery. See the [API and MQTT topics](docs/api.md) and
[openHAB setup](docs/openhab.md).

## Cloud link

See and control the unit from anywhere through a server's website. [How to link a dongle](docs/cloud.md), or
[run your own server](server/README.md).

## Updates

A dongle that runs this firmware installs signed files from [Releases](https://github.com/zombu4/mini-split-buddy/releases), on its **Update** page.
[Updates, signing and release notes](docs/updates.md)

## Recovery

Safe mode, the fallback access point, factory reset and the serial cable: [recovery](docs/setup.md#recovery). Do not
power off the dongle during an update.

## License

Source-available, not open source. Personal, non-commercial use only: [LICENSE](LICENSE),
[in short](docs/license.md), [third-party parts](THIRD-PARTY.md).

Developers: [source layout](docs/layout.md)
