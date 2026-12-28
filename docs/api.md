# Mini Split Buddy local API

HTTP on port 80 of the dongle, and MQTT. `<dongle>` below is its host name (`<hostname>.local`) or IP address.
The values in the examples are illustrative; the field names, types and messages are the firmware's
(`src/api_core.cpp`, `src/apiv1.cpp`, `src/web.cpp`, `src/mqtt.cpp`).

**Login.** If a web user is set under Settings > Security, the requests below need HTTP authentication
(`curl -u user:password`); without it the answer is 401. With no web user there is no login. The connection is plain
HTTP.

**Origin.** A `POST` with an `Origin` header whose host and port differ from the `Host` header is answered with 403
`{"error":"cross-origin request refused"}` (for `/update`, a failed update). `curl` sends no `Origin` unless told to.
A reverse proxy in front of the dongle has to pass the `Host` header the browser sent.

In safe mode with default settings (after six crash resets) the compiled defaults run instead of the stored settings.
`/api/config` (GET and POST) and the settings page then ask for the web login that is stored, if one is stored; every
other request goes by the login of the running defaults.

## API v1

The brand-neutral API: the same shape for every protocol. Temperatures are degrees Celsius.

| Name | Values |
|---|---|
| mode | `off` `auto` `cool` `dry` `heat` `fan_only` (also accepted: `heat_cool` for auto, `fan` for fan_only) |
| fan | `auto` `low` `medium` `high` `turbo` `quiet` (also accepted: `mute` for quiet) |
| swing | `off` `vertical` `horizontal` `both` |

Which of them a unit has is in the capabilities.

### GET /api/v1/info

```sh
curl http://<dongle>/api/v1/info
```

```json
{"name":"minisplit-1","firmware":"2.0.0","build_id":"1a2b3c4",
 "copyright":"Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).",
 "library_notice":"This firmware uses the ESP8266 Arduino core and EspSoftwareSerial, both covered by the GNU Lesser General Public License 2.1, and PubSubClient (MIT License). Core: Copyright (c) 2005-2013 Arduino Team and other authors. EspSoftwareSerial: Copyright (c) 2015-2016 Peter Lerup, 2018-2020 Dirk O. Kaar. PubSubClient: Copyright (c) 2008-2020 Nicholas O'Leary. License texts: THIRD-PARTY.md and licenses/LGPL-2.1.txt, in the project's source repository and attached to each binary release.",
 "protocol":"AUX","detected":true,"detecting":false,"detect":"using AUX","last_command_error":"",
 "update_free":425984,"sketch_size":529040,"flash_size":1048576,
 "self_clean_schedule":{"enabled":true,"supported":true,"next":"Sun 2027-01-03 03:00","last":null,
  "last_result":"none","text":"Next self clean: Sun 2027-01-03 03:00 / last: none"}}
```

- `name`: the host name. `protocol`: `AUX`, `Midea`, `Haier`, `TCL`, or `null` while no module is active.
- `detected`: the running protocol is the saved one (found by detection or chosen by hand).
  `detecting`: a detection sweep is running or waiting to repeat; `detect`: its status line.
- `last_command_error`: why the last refused command was refused; empty after an accepted one.
- `update_free`: the largest firmware file, in bytes, that an upload can store beside the running firmware.
- `sketch_size`: the size of the running firmware; `flash_size`: the size of the flash chip, both in bytes.
- `self_clean_schedule.next` and `.last` are local dates or `null`. `last_result` is `none`,
  `start sent (not confirmed by the unit)` or one of the `skipped: ...` reasons.

### GET /api/v1/state

```sh
curl http://<dongle>/api/v1/state
```

```json
{"protocol":"AUX","link":true,"valid":true,"mode":"cool","target":24.0,"fan":"auto","swing":"off",
 "room":25.5,"outdoor":18.0,"error":0,
 "extras":{"turbo":false,"mute":false,"sleep":false,"health":false,"clean":false,"display":true,"mildew":false,
  "fahrenheit":false,"power_limit":false,"power_limit_value":0,"vertical_louver":7}}
```

`link`: the unit is answering. `valid`: it has reported its state. A value it has not reported is `null`. `error` is
the unit's error code (0 = none). With no protocol active:

```json
{"protocol":null,"link":false,"valid":false,"mode":null,"target":null,"fan":null,"swing":null,"room":null,
 "outdoor":null,"error":null,"extras":{},"detail":"no protocol active"}
```

The extras depend on the protocol; `{}` until the unit has reported its status.

| Protocol | Extras |
|---|---|
| AUX | `turbo`, `mute`, `sleep`, `health`, `clean`, `display`, `mildew`, `fahrenheit` (the unit's Fahrenheit display), `power_limit` (booleans), `power_limit_value` (percent; 30-100 when written), `vertical_louver` (0-5, 7). The two power limit keys are accepted on inverter units only |
| Midea | `eco`, `turbo`, `sleep`, `freeze_protection` (heat mode only), `fahrenheit`, `beeper`; `last_error` (text, only while there is one) |
| Haier | `power`, `turbo`, `quiet`, `health`, `heat_10c`, `display`; hOn also `sleep`, `beeper`, `fahrenheit`, `lock_remote` (disables the unit's remote control), `vertical_louver` (1, 2, 4, 6, 8, 10, 3), `horizontal_louver` (3, 4, 0, 5, 6), and `self_clean`, `sterilize_clean` (read-only); `last_error` (text, only while there is one) |
| TCL | `eco`, `sleep`, `health`, `comfort`, `display`, `beeper`, `vertical_louver`, `horizontal_louver` (0-5), `vertical_swing_range` (1-3), `horizontal_swing_range` (1-4), `fan_step` (0, 1, 4, 2, 5, 3: auto, low, middle, medium, high, focus); `last_error` (text, only while there is one) |

`beeper` says whether the unit beeps on the commands the dongle sends from then on. The unit does not report it: the
value shown is the dongle's own choice, off after a restart. Midea and TCL set frames carry it (of the two frames a
Midea mode change with a preset takes, only the second). With Haier (hOn) only the settings frame carries it: a change
of power alone (`5D 01`) has no beeper field, so what the unit does then is its own affair, and the self clean frame
always asks for no beep.

Untried on hardware: Haier `fahrenheit` and `lock_remote` and Midea `fahrenheit`. Their bit positions are from the
protocol headers, and the reference control code never writes them.

Refusals that depend on the unit's state: `display` (Haier, TCL) and `fan_step` need the unit on; a Haier louver
position needs the swing of its direction off; a TCL swing range needs the swing of its direction on. Some TCL units
switch to auto when the display is turned off (not confirmed on hardware).

`fan` and `fan_step` both set the fan speed and are refused together in one request. A queued setting that a later
command replaces or rules out before it was sent (for example `display` followed by power off, a louver position
followed by swing, or a Midea preset followed by a mode that does not have it) is named in `last_error` (Midea, Haier,
TCL).

### GET /api/v1/capabilities

```sh
curl http://<dongle>/api/v1/capabilities
```

```json
{"protocol":"AUX","modes":["off","auto","cool","dry","heat","fan_only"],
 "fan_modes":["auto","low","medium","high","turbo","quiet"],
 "swing_modes":["off","vertical","horizontal","both"],
 "target":{"min":16.0,"max":32.0,"step":0.5,
  "modes":{"auto":[16.0,32.0],"cool":[16.0,32.0],"dry":[16.0,32.0],"heat":[16.0,32.0],"fan_only":[16.0,32.0]}},
 "outdoor_temperature":true,"self_clean":true,
 "extras":[{"key":"turbo","type":"bool","writable":true,"name":"Turbo","kind":"bool","available":true},
  {"key":"power_limit_value","type":"number","writable":true,"name":"Power limit value","kind":"number",
   "available":true,"min":30,"max":100,"step":1,"unit":"%"},
  {"key":"vertical_louver","type":"number","writable":true,"name":"Vertical louver","kind":"choice","available":true,
   "options":["0","1","2","3","4","5","7"],
   "labels":["swing","top","upper middle","middle","lower middle","bottom","stop"]}]}
```

(`extras` is shortened here; it lists every extra of the state.) A writable extra also says what it takes:

| Member | Meaning |
|---|---|
| `name` | a display name, for the keys the firmware has one for |
| `kind` | `bool` (on / off), `number` or `choice` |
| `available` | `false`: this unit does not have the setting (AUX power limit on a unit not known to be an inverter) |
| `min`, `max`, `step` | `number`: the whole numbers accepted |
| `options` | `choice`: the values accepted by `/api/v1/command` |
| `labels` | `choice`: a name for each option, in the same order (only if the options have names) |
| `unit` | only if the value has one |
| `help` | only if there is something to know before using it: the TCL `display`, the untried `fahrenheit` and `lock_remote` |

With no protocol active:
`{"protocol":null,"detail":"no protocol active"}`.

### POST /api/v1/command

A JSON object, or the same keys as form fields. Keys: `mode`, `target` (also `temperature`, `setpoint`), `fan`,
`swing`, `power`, and the writable extras of the active protocol. In JSON, `mode`, `fan` and `swing` are strings,
`target` a number, `power` and boolean extras booleans. A `choice` extra takes its value as a number or as one of the
strings listed in `options`.

```sh
curl -H 'Content-Type: application/json' -d '{"mode":"cool","target":23.5,"fan":"low"}' http://<dongle>/api/v1/command
curl -d power=off http://<dongle>/api/v1/command
```

Accepted (HTTP 200): the change is queued for the unit; read the state to see it take effect.

```json
{"queued":true}
```

Refused:

| Status | Meaning | Examples of `error` |
|---|---|---|
| 400 | not understood | `bad mode`, `unknown key x`, `wrong type: target`, `target outside 16.0..32.0`, `power on needs a mode`, `no command` |
| 409 | cannot be done now | `safe mode`, `protocol detection running`, `no protocol active`, `TCP bridge connected`, `no status from the unit` |

```json
{"error":"not allowed while off","applied":"state"}
```

`applied` appears when part of the request had already been queued: `state` stands for mode, target, fan, swing and
power, followed by the extras taken before the refused one.

### GET /api/v1/events

Server-Sent Events. A `state` event carries the document of `GET /api/v1/state`: one after connecting, then one for
each change (compared every 250 ms). After 15 s without an event a comment line keeps the connection open. At most 2
clients; a third one takes the place of the oldest, and a client that takes no data for 30 s is dropped. The stream
starts with `retry: 30000`, so an `EventSource` whose connection closed waits 30 s before it connects again.

```sh
curl -N http://<dongle>/api/v1/events
```

```text
retry: 30000

event: state
data: {"protocol":"AUX","link":true,"valid":true,"mode":"cool","target":24.0,"fan":"auto","swing":"off","room":25.5,"outdoor":18.0,"error":0,"extras":{}}

: keep-alive

```

## Other HTTP endpoints

### GET /api/state

Device information, the neutral state under `climate` (as `/api/v1/state`), the self clean schedule, and the
top-level keys for AUX scripts, the ones firmware 1.0.2 abbreviated spelled out (all of them with AUX; `power`, `mode`, `hvac_mode`, `setpoint`, `fan`, `fan_mode`,
`swing`, `ambient`, `t_outdoor`, `error_byte` with the other protocols). `pins_ignored` is present only while a
stored LED or button pin is left unused because the swapped UART takes over GPIO1 and GPIO3; it names the pin.
`crash_count` (crash resets in a row) is present only while `boot_mode` is `safe` or `safe_defaults`.
`detect` reads `listening only — TCP bridge connected, no probes sent` while a detection sweep runs with a bridge
client that pauses the module. A sweep that then finds nothing reads `nothing heard while a TCP bridge client was
connected (no probes sent)`, or `nothing heard; a TCP bridge client stopped the probes` if the client came while
probes were going out; either is followed by `; using the saved <protocol>` or `; listening, next sweep within 60 s`.
Shortened:

```json
{"fw":"2.0.0","hostname":"minisplit-1","uptime_s":3600,"time":"2026-12-27 12:00","boot_mode":"normal",
 "rssi":-55,"ip":"192.0.2.10","mqtt":true,"protocol":"AUX","climate":{"protocol":"AUX","link":true},"link":true,
 "small_valid":true,"power":true,"mode":"cool","setpoint":24.0,"big_valid":true,"ambient":25.5,
 "stats":{"rx_frames":1200,"tx_frames":900}}
```

### POST /api/cmd

Form fields. With AUX: `power`, `mode`, `temperature` (also `setpoint`, `target`), `fan` (also `mute`), `swing`,
`vertical_louver` (0-5, 7), `horizontal_swing`, `turbo`, `mute`, `sleep`, `fahrenheit`, `health`, `clean`, `display`,
`mildew`, `power_limit`, `power_limit_value` (a whole number, 30-100). With the other protocols: the keys of `/api/v1/command`.
With AUX the 1.0.2 names `vlouver`, `hswing`, `powlim` and `powlim_value` are still accepted here (and as MQTT set
topics); `/api/state` reports only the new names (`horizontal_louver` was `hlouver`).

Accepted: HTTP 200, `{"queued":true}`. Refused: 400 or 409 with `{"error":"..."}` only. This endpoint never returns
`applied`: with a protocol other than AUX, part of a refused request may already have been queued, and the answer does
not say which (read the state). With AUX all keys go into one command, and a refused request queues nothing.

```sh
curl -d mode=cool -d temperature=24 -d fan=auto http://<dongle>/api/cmd
```

### GET and POST /api/config

`GET` returns the settings as JSON. Passwords are left out (`..._set` says whether one is stored); addresses are empty
on DHCP. `POST` takes the same field names as form fields, or that JSON object posted back. Only the fields sent are
changed; an empty password field leaves the stored one, `<name>_clear=1` removes it. Unknown keys and unreadable values
are refused with 400 and `{"error":"..."}`.

```sh
curl http://<dongle>/api/config
curl -d mqtt_enabled=1 -d mqtt_host=broker.local http://<dongle>/api/config
```

```json
{"saved":true,"reboot":false}
```

`time_zone` is a POSIX TZ rule of at most 63 characters, default `UTC0`, such as `EST5EDT,M3.2.0,M11.1.0`; it applies
without a restart. A rule is `std offset [dst [offset],start[/time],end[/time]]`: names of 3 to 10 letters, or 3 to 8
characters between `<` and `>`; offsets up to 14 hours, positive west of Greenwich; dates `Mm.w.d`, `Jn` or `n`; times
of 0 to 167 hours. A daylight name needs both dates. The old name `tz_offset_min` (minutes ahead of UTC, -720 to 840)
is still accepted by `POST`, becomes the rule of that fixed offset and is ignored beside `time_zone`; `GET` no longer
lists it.

```sh
curl --data-urlencode 'time_zone=EST5EDT,M3.2.0,M11.1.0' http://<dongle>/api/config
```

In safe mode the answer also has `"applied":false` and a `detail` text when no reboot follows.

### GET /api/v1/settings

What each setting is: the settings page builds its form from it. Values are in `/api/config`. Sent chunked; the login
is that of `/api/config`.

```sh
curl http://<dongle>/api/v1/settings
```

```json
{"groups":[["wifi","Wi-Fi"],["net","Network"]],
 "fields":[{"name":"wifi_ssid","group":"wifi","label":"Network name","type":"text","reboot":true,"maxlength":32},
  {"name":"poll_ms","group":"aux","label":"Status interval","type":"number","reboot":false,"unit":"ms",
   "min":1000,"max":600000},
  {"name":"haier_variant","group":"unit","label":"Haier command set","type":"choice","reboot":false,
   "options":[["0","smartAir2"],["1","hOn"]]}],
 "live":{"ip":"192.0.2.10","gateway":"192.0.2.1","netmask":"255.255.255.0","dns":"192.0.2.1","dns2":""},
 "stored":{"ip":"","gateway":"","netmask":"","dns":""},
 "pins_ignored":[],"safe_defaults":false}
```

(Shortened.) `type` is `text`, `password`, `bool`, `choice`, `number`, `ip` or `zone` (a time zone rule; its `options`
are `[rule, cities]` pairs and any other rule can be sent too); `help` and `unit` are present only where
there is something to say. `reboot`: a change takes effect after a restart. `live`: the addresses in use; `stored`: those
kept from a static setup, which switching the static address on takes first. `safe_defaults`: the compiled defaults are
running and the stored settings are shown.

### POST /update

A multipart upload, field `firmware`. Answer: `{"ok":true}` and the dongle restarts, or `{"ok":false,"error":"..."}`
with status 500 (403 for another site's `Origin`); the running firmware stays.

```sh
curl -F "firmware=@firmware.bin.gz" http://<dongle>/update
```

### Frame log, raw frames, detection, maintenance

| Request | Result |
|---|---|
| `GET /api/log` | `[{"ms":1234,"dir":"R","hex":"BB 00 01 00 00 00 00 00 43 FF"}]` (AUX frames) |
| `POST /api/raw` with `type=06&body=21 01` | AUX only: header and CRC are added; `{"queued":true}`, or 400 for unreadable values, or 409 with one of `safe mode`, `raw frames are AUX only`, `no protocol active`, `TCP bridge connected`, `AUX engine disabled`, `AC UART not open`, `no TX pin`, `listen only: protocol detection running` |
| `POST /api/detect` | listen, then read-only status queries; `{"detecting":true}`, or 409 `{"error":"safe mode or update running"}` or `{"error":"TCP bridge connected"}` |
| `POST /api/reboot` | `{"reboot":true}` |
| `POST /reboot` | `{"ok":true,"detail":"restarting"}` |
| `POST /safemode` | restart into safe mode: `{"ok":true,"detail":"restarting into safe mode"}` |
| `POST /factory` | erase all settings and restart: `{"ok":true,"detail":"..."}`, or status 500 `{"ok":false,"error":"..."}` if the flash write failed. With the form field `page` (the button of the settings login refusal) the answer is an HTML page |

## MQTT

Set the broker under Settings > Home Assistant and MQTT. The base topic `<prefix>` is the host name unless another one is set.

| Topic | Direction | Content |
|---|---|---|
| `<prefix>/availability` | from the dongle | `online` / `offline`, retained; `offline` is also the last will |
| `<prefix>/state` | from the dongle | the document of `GET /api/state`, retained; sent on changes and at least every 60 s |
| `<prefix>/set/<key>` | to the dongle | one command; `<key>` as in `POST /api/cmd` |
| `<prefix>/set/clean_schedule` | to the dongle | `ON` / `OFF`: the weekly self clean, stored as a setting |
| `<prefix>/error` | from the dongle | `<key>: <reason>` of a refused command, not retained |

```sh
mosquitto_pub -h <broker> -t '<prefix>/set/mode' -m cool
mosquitto_sub -h <broker> -t '<prefix>/#' -v
```

## Home Assistant discovery

On by default when MQTT is on (discovery prefix `homeassistant`). The dongle publishes retained config messages to
`<discovery prefix>/<component>/<id>[_<key>]/config`, where `<id>` is the base topic with `/` replaced by `_`. They
are published once the unit has reported its status, and again when the protocol, its capabilities, set point limits
or extras change. An empty retained message removes an entity the active protocol, or this unit, does not have.

| Entity | Component | Key |
|---|---|---|
| Climate (mode, fan, swing, set point, room temperature) | `climate` | none |
| AC link | `binary_sensor` | `link` |
| Ambient temperature, Error byte | `sensor` | `ambient`, `error_byte` |
| Outdoor temperature (protocols that report it) | `sensor` | `t_outdoor` |
| Coil, compressor temperatures and inverter power (AUX) | `sensor` | `t_inbound`, `t_outbound`, `t_compressor`, `inverter_power` |
| Writable boolean extras | `switch` | the extra's name |
| Read-only boolean extras | `binary_sensor` | the extra's name |
| Writable number extras (AUX power limit value) | `number` (box) | `power_limit_value` |
| Writable choice extras (louver positions, TCL swing ranges and fan step; the entity shows the names) | `select` | the extra's name |
| Other extras | `sensor` | the extra's name |
| Weekly self clean on/off, last result (units that can clean) | `switch`, `sensor` | `clean_schedule`, `clean_last` |

## mDNS

The service `_minisplitbuddy._tcp` on port 80, TXT `fw=<version>` and `proto=<protocol name or none>`.
