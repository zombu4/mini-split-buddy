# Mini Split Buddy local API

HTTP on port 80 of the dongle, and MQTT. `<dongle>` below is its host name (`<hostname>.local`) or IP address. An
automatic host name (`minisplitbuddy-<chip id>`) changes to `aux-`, `midea-`, `haier-` or `tcl-<chip id>` once the
protocol is known; the MQTT base topic stays what it was.
The values in the examples are illustrative; the field names, types and messages are the firmware's
(`src/api_core.cpp`, `src/apiv1.cpp`, `src/web.cpp`, `src/mqtt.cpp`).

**Login.** If a web user is set under Settings > Security, the requests below need HTTP authentication
(`curl -u user:password`); without it the answer is 401. With no web user there is no login. The connection is plain
HTTP.

**Origin.** A `POST` with an `Origin` header whose host and port differ from the `Host` header is answered with 403
`{"error":"cross-origin request refused"}` (for `/update`, a failed update). `curl` sends no `Origin` unless told to.
A reverse proxy in front of the dongle has to pass the `Host` header the browser sent.

**Host.** Every `POST` also needs a `Host` header that is an IPv4 address in dotted form, an IPv6
address in brackets, the dongle's host name or `<hostname>.local`; a port and one trailing dot are allowed. A stored
host name with a dot in it (an older build could save one) does not count, as it may be a public DNS name; use the IP
address then. Anything else, such as a router's `<hostname>.lan` or a proxy's name, is answered with 403
`{"error":"open this page by the dongle's IP address (or name.local)"}` (with `"ok":false` as well from `/update` and
the update page's requests). This keeps out a page of another site whose DNS name is pointed at the dongle. `GET`
requests are answered under any name.

In safe mode with default settings (after six crash resets) the compiled defaults run instead of the stored settings.
`/api/config` and `/api/cloud` (GET and POST) and the settings page then ask for the web login that is stored, if one
is stored, and so do `POST /update` and the online update and signing requests; every other request goes by the login of the running
defaults.

**TCP bridge and ArduinoOTA.** With a web user set, a client of the raw TCP bridge first sends the line
`AUTH <user>:<password>` (ended by a line feed, a carriage return before it is allowed). The answer is `OK`, or
`ERR auth` and the connection is closed. A wrong line is answered at its line feed, and a line without one after 10
seconds, never earlier; for 2 seconds behind a failed login every client is answered `ERR busy`. Nothing passes in
either direction before the `OK`. ArduinoOTA asks for the update password, or, when none is set, for the web password of
the web login.

**Updates close connections.** Before a web upload, an online install or an ArduinoOTA update the dongle drops the event
streams, sends a bridge client `ERR update` and closes it, and takes neither again until it has restarted or, where the
update was refused before anything was stopped, at once. A check for updates leaves the event
streams and the bridge client connected and sends nothing on the streams while it runs; where memory is short it drops
streams, the oldest first. A stream is
dropped with a TCP reset, so a client may see a connection error rather than an end of the stream.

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
{"name":"minisplit-1","firmware":"2.4.2","build_id":"1a2b3c4",
 "copyright":"Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).",
 "library_notice":"This firmware uses the ESP8266 Arduino core and EspSoftwareSerial, both covered by the GNU Lesser General Public License 2.1, and PubSubClient (MIT License). Core: Copyright (c) 2005-2013 Arduino Team and other authors. EspSoftwareSerial: Copyright (c) 2015-2016 Peter Lerup, 2018-2020 Dirk O. Kaar. PubSubClient: Copyright (c) 2008-2020 Nicholas O'Leary. License texts: THIRD-PARTY.md and licenses/LGPL-2.1.txt, in the project's source repository and attached to each binary release.",
 "protocol":"AUX","detected":true,"detecting":false,"detect":"using AUX","last_command_error":"",
 "update_free":2424832,
 "online":{"state":"idle","latest":"2.4.2","prerelease":false,"installable":false,"checked_s_ago":23,"progress":null,
  "error":null,"note":null,"daily":false,"offer_pre":false,"connect_ms":1308,"stack_used":4260,"room":null,
  "tls_error":null,"late_bytes":0,"install_failed":false},
 "signature":{"required":true,"off_step":null,"seconds_left":null},
 "sketch_size":716160,"flash_size":4194304,"flash_layout":"4m","vault":"verified",
 "self_clean_schedule":{"enabled":true,"supported":true,"next":"Sun 2027-01-03 03:00","last":null,
  "last_result":"none","restore":"none","text":"Next self clean: Sun 2027-01-03 03:00 / last: none"}}
```

- `name`: the host name. `protocol`: `AUX`, `Midea`, `Haier`, `TCL`, or `null` while no module is active.
- `detected`: the running protocol is the saved one (found by detection or chosen by hand).
  `detecting`: a detection sweep is running or waiting to repeat; `detect`: its status line.
- `last_command_error`: why the last refused command was refused; empty after an accepted one.
- `update_free`: the largest firmware file, in bytes, that an upload can store beside the running firmware.
- `sketch_size`: the size of the running firmware; `flash_size`: the size of the flash chip, both in bytes.
- `flash_layout` and `vault` ([Flash layout and settings](build-and-flash.md#flash-layout-and-settings)): `flash_layout` is `"4m"`. `vault`
  says how the copy of the settings above 1 MB stands: `verified`, `behind` (it holds an earlier record), `none`,
  `failed`, `unreadable` (damaged or from a newer version, left as it is) or `unsupported`.
- `self_clean_schedule.next` and `.last` are local dates or `null`. `last_result` is `none`, `start sent` or one of the
  `skipped: ...` reasons. `restore` says what became of the settings of a unit that was on: `none`, `pending`,
  `restored`, `cancelled by user`, `interrupted`, `failed`, `not restored: restart` or `timed out`.
- `online` (2.4.0 on): `state` is `idle`, `checking`,
  `downloading`, `restarting` or `error`; `latest` the version the last check found, or `null`; `prerelease` whether
  that is one; `installable` whether it is newer than the running firmware; `checked_s_ago` seconds since the check;
  `progress` percent of a download, else `null`; `error` and `note` texts or `null`; `daily` and `offer_pre` the two
  switches; `install_failed` whether the error is a failed install; `connect_ms` the longest time the last check or
  download took to open a connection (name lookup, TCP and handshake) and `stack_used` the most bytes of the TLS stack
  it used, each `null` while there is no reading; `tls_error` the last error of the TLS engine on any
  connection of the last check or download (BearSSL's number, on ESP8266 as the core's `getLastSSLError()` gives it;
  `null` for none) and `late_bytes` the bytes of its answers that were read after the server's close had been seen
  (0 for none). A job that is refused leaves these readings of the one before. `stack_used`, `tls_error` and
  `late_bytes` are read before the stored image's signature is checked, and, like every member of `online`, are gone
  after the restart that follows an install. `room` (2.4.2 on) is what the last check saw when it decided on the open
  event streams: `{"free":N,"block":N,"streams_open":N,"streams_kept":N}`, the free main heap and its largest free
  block in bytes at its first look, the streams open before that look and those it kept; `null` where no stream was open,
  before a check and after a download.
- `signature` (2.4.0 on): `required` is false once "Require signed firmware" has been switched
  off; `off_step` is `"power_cycle"` (asked for: pull the plug and put it back), `"confirm"` (done: confirm now) or
  `null`; `seconds_left` of that step, else `null`.

### POST /update/check, /update/online, /update/options

All ask for the web login when one is set, refuse another site's `Origin` and need a `Host` that names the dongle
(above). Answer `{"ok":true}` or `{"ok":false,"error":"..."}`.

- `POST /update/check` starts a check for a newer release (status 429 if the last one is less than a minute old). The
  result appears in `online`. A connection that cannot be opened, closes early, stays silent or gives an answer that is
  not understood is tried once more after a second (with "Offer pre-releases" on, the tag list and the asset request
  fall back to the latest full release instead). The error of a request that failed for the last time ends with the
  `tls_error` number and the `late_bytes` count.
- `POST /update/online?version=<latest>` installs the release the last check found. It needs a version newer than the
  running one; the dongle restarts when the file has been verified.
- `POST /update/options?daily=0|1&prerelease=0|1` sets the switches; either may be left out.

**While a check or an install runs** (and until the restart behind an install) the dongle has little free memory, and
its web server does not take requests then. Every connection is answered and closed:

- `GET /api/v1/info` gives a short document: `name`, `firmware`, `build_id`, `copyright`, `library_notice`, `online`,
  `signature`, `sketch_size` and `flash_size`, with the names and types above.
- `GET /update` and the files it loads (`/update.js`, `/common.js`, `/app.css`) are served.
- Every other request answers 503 with `{"ok":false,"error":"busy with an online update"}` and `Retry-After: 2`:
  commands, settings, uploads, restarts and `GET /api/v1/state` too. An install closes open event streams; a check keeps
  them, silent, unless memory is short.
- During a check MQTT stays connected; state, discovery and refusal messages wait until the check has ended. A message
  that arrives over MQTT in that time is not read: `<prefix>/error` then says `busy with an update or a check`, and
  state and discovery are published again.
- An install publishes `offline` on `<prefix>/availability` and disconnects from the broker. The dongle is on MQTT again
  only after the restart, and a message sent to it in that time is not reported on `<prefix>/error`.
- With a web login set, it is asked for as usual, by HTTP Basic only.

A check takes at most 30 seconds, a download at most 10 minutes. A factory reset by the button ends the job first and
then resets the stored settings. An install or upload that was waiting for its restart is given up by a factory reset:
the running firmware starts again, with default settings.

### POST /update/signing/off, /update/signing/confirm, /update/signing/on

"Require signed firmware" ([Online updates and signed files](updates.md#online-updates-and-signed-files)); all ask for the web login when one is set, refuse
another site's `Origin` and need a `Host` that names the dongle (above). Answer `{"ok":true}` or
`{"ok":false,"error":"..."}`.

- `POST /update/signing/off` asks for the check to be switched off. It counts for one start only: the next one, if it
  is by power-on within 10 minutes.
- `POST /update/signing/confirm` switches it off, within 10 minutes after that power-on.
- `POST /update/signing/on` switches it on again.

### GET /api/v1/state

```sh
curl http://<dongle>/api/v1/state
```

```json
{"protocol":"AUX","link":true,"valid":true,"mode":"cool","target":24.0,"fan":"auto","swing":"off",
 "room":25.5,"outdoor":18.0,"error":0,"cmd_seq":41207,
 "extras":{"turbo":false,"mute":false,"sleep":false,"health":false,"clean":false,"display":true,"mildew":false,
  "fahrenheit":false,"power_limit":false,"power_limit_value":0,"vertical_louver":7}}
```

`link`: the unit is answering. `valid`: it has reported its state. A value it has not reported is `null`. `error` is
the unit's error code (0 = none), and `null` where the dongle has not read one: TCL and Haier smartAir2 units; a Midea
unit whose status does not reach the error code, or whose last status is old or lost with the link; and an AUX unit
without a long status of the last 12 seconds (three status intervals where `poll_ms` is above 4000), where `room` and
`outdoor` are `null` too. An
AUX unit is asked for its status every `poll_ms`, on and off, as its factory module does (`20 01`, then `10 01` after
each answer). Its `valid` is also `false` while the last short
status is older than 12 seconds (three status intervals where `poll_ms` is above 4000). A Haier
hOn unit reports it (and `null` once the link to it is lost), as do a Midea and an AUX unit with such a status. With no
protocol active:

```json
{"protocol":null,"link":false,"valid":false,"mode":null,"target":null,"fan":null,"swing":null,"room":null,
 "outdoor":null,"error":null,"cmd_seq":41207,"extras":{},"detail":"no protocol active"}
```

`unit_codes` (TCL and Haier smartAir2 units only; the key is absent otherwise) follows
`error`. It holds code numbers the unit sends, in ascending order: `[42,49]`, `[]` when codes were read and none is set,
`null` while none has been read on this link. A code is not an error: what a TCL code means is not known, the published
names of the smartAir2 ones are not confirmed on such a unit, and `error` stays `null` beside it. TCL codes (1 to 80) are
those of the last status. smartAir2 codes (0 to 87) are those of the last alarm report, `null` until one arrives; how
often a unit sends it is not known. A report with a code above 87 gives `null`. Neither has been tried on a unit.

```json
{"protocol":"TCL","link":true,"valid":true,"mode":"heat","target":24.0,"fan":"auto","swing":"off","room":22.0,
 "outdoor":9.0,"error":null,"unit_codes":[42,49],"cmd_seq":41207,"extras":{}}
```

#### What became of a command: `cmd_seq` and `error_keys`

`cmd_seq` is the number of the newest command of `POST /api/v1/command` up to which the dongle has finished every
command. Every accepted POST is answered with its number (`seq`). Numbers run from 1 to 65535 and start over at 1; 0 is
never one, and the first number after a start of the dongle is a random one. The command with number `seq` is finished
once `(cmd_seq - seq) & 0xFFFF` is below 256: its exchange with the unit has been answered, given up or dropped. A
difference of 256 or more means "not yet", or a number from before a restart; so give up after a time of your own (the
web page takes 10 s).

Commands that went out in one frame finish together. Under a stream of commands `cmd_seq` advances frame by frame. A
write that is held back (a Midea swing angle while the unit is switching on) keeps `cmd_seq` below its command's number
until it has gone out; a command that asked for no such write does not wait for it. Commands from MQTT, `/api/cmd` and
the weekly self clean have no number of their own.

`error_keys` lists the settings that were accepted and then not sent, refused by the unit, left unanswered or dropped:
by a TCP bridge client, a lost link, a protocol detection or a change of protocol. It is left out while there is none.
The names are `target`, `mode`, `fan`, `swing`, `power` and the keys of the extras. A power command of a protocol
without a `power` extra (AUX, Midea, TCL) is the mode and is named `mode`. A `fan` value `turbo` or `quiet` is a switch
of the unit on AUX and Haier, and its failure is named `fan`. Haier names `turbo` or `quiet` beside it only when the flag
was left out before the set frame went out (another switch took its place, or the unit's state no longer allowed it); a
set frame that the unit refuses or leaves unanswered, and a command dropped as a whole, name `fan` alone. A request
(`/api/cmd` or `POST /api/v1/command`) that also has the switch's own field (`turbo`; `mute` on AUX, `quiet` on Haier)
has that name listed too. A `swing` of `/api/cmd` or MQTT is named `swing` alone.

`replaced_keys` is the part of `error_keys` that was left out because a later command, or a later field of the same
request, replaced it or ruled it out. It is left out while it names nothing. It is in the document of `/api/v1/state`,
and as `climate.replaced_keys` in `/api/state` and on MQTT. A replacement sets no `last_error`. It is decided when the
later command is accepted: a waiting Haier (hOn) `turbo` followed by mode `fan_only` and then by mode `cool` stays
replaced. It covers:

- AUX: a switch turned on and still waiting that a later command turns off (`turbo` by a `fan` speed, `mute`, `health`
  or the mode dry; `mute` by a `fan` speed, `turbo` or `health`; `sleep` by the mode dry or `fan_only`, or `health`;
  `health` by `sleep`; `mildew` by `clean`); a waiting `fan` speed that `turbo` or `mute` takes over; `clean` that a
  command switching the unit on rules out; `swing` and `vertical_louver`, of which the later one stands; a waiting
  `target` that a later command leaves in mode auto or fan_only.
- Haier: `turbo`, `quiet`, `sleep` and `heat_10c` exclude each other and a `fan` speed; a mode, a power switch or a swing
  rules out what cannot go with it (for example `display` by power off, a louver position by the swing of its direction,
  an auto `fan` by a power switch that brings the unit back in fan-only mode). `fan` `turbo` or `quiet` is not listed
  when a later switch turns its flag on again.
- Midea: a preset by another preset or by a mode that does not have it; `fan` by a preset or the auto mode; `fan`,
  `swing`, the swing angles and `breeze_away` by a mode that rules them out; `fresh_air`, `jet_cool`, `outdoor_silent`,
  `ieco` and `gear` by mode off. A self clean's restore of the unit's settings replaces what a user still has waiting.
- TCL: `fan` and `fan_step` replace each other; off replaces `fan`, `fan_step`, `display`, `eco`, `sleep`, `health` and
  `comfort`; swing off replaces the swing range of its direction.

A switch that was turned off again before the frame left, and a flag that only an earlier `fan` value had asked for when
another `fan` value follows, are replaced without being listed. A scheduled self clean that a command takes the place of
is reported by the schedule and is not in `replaced_keys`; on AUX its start is still named in `error_keys`, unless the
command was `clean` off. The control page puts no message in the row of a setting that its own later tap replaced while
it was waiting, and says so where another client's command replaced it. A value that had left in a frame and was turned
off by a later command before the page received a state showing it is in neither list; the page then says that the unit
did not confirm.

A name stays until a newer command for that setting is accepted, from any client, and keeps its place in
`replaced_keys` over a change of protocol. The settings
the weekly self clean sends itself (its start on AUX, the restore of a unit that was on) are listed in the same way.

`error_seq` gives for each setting the number of the newest numbered command of it that failed, for example
`"error_seq":{"mode":41207}`. It stays when a newer command takes the name out of `error_keys`, so a client can tell
that its own command failed although another client has commanded the same setting since: the command with number `seq`
failed for a setting if `error_seq` has `seq` for it. A command that has finished without failing is not charged with a
later failure of the setting (for example of the self clean's restore). It is left out while it names nothing, and an entry goes once 256
newer numbers have been given. A setting that neither field names once its command is finished has not necessarily taken
effect: read its value.

A Midea unit's answer to a property write (`breeze_away`, the swing angles, `fresh_air`, `jet_cool`, `outdoor_silent`,
`ieco`, `gear`) is matched by the property it names. No
capture shows that the unit repeats the request's message id, so an answer that came seconds after its write had been
given up, while a newer write of the same property was out, would be counted for the newer one. The dongle reads the
property back after every write, and the extras show what the unit holds.

```json
{"protocol":"Midea","link":true,"valid":true,"mode":"cool","target":24.0,"fan":"auto","swing":"off","room":25.5,
 "outdoor":18.0,"error":0,"cmd_seq":41207,"error_keys":["swing_angle_v"],"error_seq":{"swing_angle_v":41207},
 "extras":{"last_error":"unit refused swing_angle_v"}}
```

The extras depend on the protocol; `{}` until the unit has reported its status.

| Protocol | Extras |
|---|---|
| AUX | `turbo`, `mute`, `sleep`, `health`, `clean`, `display`, `mildew`, `fahrenheit` (the unit's Fahrenheit display), `power_limit` (booleans), `power_limit_value` (percent; 30-100 when written), `vertical_louver` (0-5, 7), and `indoor_fan` (read-only number 0-7: the indoor fan's real speed, 0 off, 1 mute or clean, 2 low, 4 mid, 6 high, 7 turbo; only while the big status is current, otherwise left out; no Home Assistant entity). The two power limit keys are accepted on inverter units only |
| Midea | `eco`, `turbo`, `sleep`, `freeze_protection` (heat mode only), `fahrenheit`, `beeper`; only on units that report the function: `self_clean` (read-only), `breeze_away` ("Keep air off people": cool, dry and fan only), `ionizer`, `swing_angle_v`, `swing_angle_h` (write 1, 25, 50, 75 or 100; 0 is only reported); also `fresh_air` (0, 40, 60, 80, 100: off, low, medium, high, boost), `jet_cool`, `outdoor_silent`, `ieco` (booleans) and `gear` (the power limit level: 100 is off; 75, 50 or 80, 60, 40, 20, 1 as the unit has them), all five untested; `last_error` (text, only while there is one) |
| Haier | `power`, `turbo`, `quiet`, `health`, `heat_10c`, `display`; hOn also `sleep`, `beeper`, `fahrenheit`, `lock_remote` (disables the unit's remote control), `vertical_louver` (1, 2, 4, 6, 8, 10, 3), `horizontal_louver` (3, 4, 0, 5, 6), and `self_clean`, `sterilize_clean` (read-only); `last_error` (text, only while there is one) |
| TCL | `eco`, `sleep`, `health`, `comfort`, `display`, `beeper`, `vertical_louver`, `horizontal_louver` (0-5), `vertical_swing_range` (1-3), `horizontal_swing_range` (1-4), `fan_step` (0, 1, 4, 2, 5, 3: auto, low, middle, medium, high, focus); `last_error` (text, only while there is one) |

`beeper` says whether the unit beeps on the commands the dongle sends from then on. The unit does not report it: the
value shown is the dongle's own choice, off after a restart. Midea and TCL set frames carry it (of the two frames a
Midea mode change with a preset takes, only the second). With Haier (hOn) only the settings frame carries it: a change
of power alone (`5D 01`) has no beeper field, so what the unit does then is its own affair, and the self clean frame
always asks for no beep.

Untried on hardware: Haier `fahrenheit` and `lock_remote` and Midea `fahrenheit`. Their bit positions are from the
protocol headers, and the reference control code never writes them. Midea `breeze_away`, `ionizer`, `swing_angle_v`
and `swing_angle_h` were written and read back on a MRCOOL unit (2026-12-28). The swing angles take 1, 25, 50, 75 or
100; the unit reports 0 when no angle is set (the web page shows "Default"), and a write of 0 is refused, so a client
that used to send 0 or "Off" must stop doing so.

**Untested on any unit:** `fresh_air`, `jet_cool`, `outdoor_silent`, `ieco` and `gear`. Each is there only when the
unit's capability reply announces it and a read has named its value. All are refused while the unit is off
(`not allowed while off`); `ieco` is not switched on in cool or heat unless the capability reply names that mode
(`not allowed in this mode`), and a waiting one that a mode change rules out is dropped (`ieco not sent`). A fresh air
speed or gear level outside the lists is reported as the number and cannot be written back. One frame holds only part of
many waiting properties; the rest follow in further frames under the same `cmd_seq`.

The Midea properties (`self_clean`, `breeze_away`, the swing angles, `fresh_air`, `jet_cool`, `outdoor_silent`, `ieco`,
`gear`) are left out until the unit has named their value.
They are read one at a time between the status polls, so a change made with the remote control can take up to about
80 seconds to show, longer the more properties the unit has. A swing angle outside the listed positions is reported as the number and cannot be written back. While
`self_clean` is `true`, only a command that switches the unit on is accepted
(`cleaning: only power on is accepted`). If the unit leaves three reads of it in a row unanswered, `self_clean` is left
out again and commands are accepted. The weekly self clean can start from a unit that is on and writes its settings
back afterwards (see [Weekly self clean](setup.md#weekly-self-clean)).

A set point may carry any fraction: it is rounded to the unit's step (0.5 or 1 degree) before the limits are checked,
so that a converted Fahrenheit value (72 °F is 22.22 °C) is accepted.

The API is in degrees Celsius. A client showing Fahrenheit converts and sends the °C value on the unit's step;
`extras.fahrenheit` is the unit's own display, not a unit of the API.

Refusals that depend on the unit's state: `display` (Haier, TCL) and `fan_step` need the unit on; a Haier louver
position needs the swing of its direction off; a TCL swing range needs the swing of its direction on. Some TCL units
switch to auto when the display is turned off (not confirmed on hardware).

`fan` and `fan_step` both set the fan speed and are refused together in one request. A queued setting that a later
command replaces or rules out before it was sent (for example `display` followed by power off, a louver position
followed by swing, or a Midea preset followed by a mode that does not have it) is named in `replaced_keys`, not in
`last_error`. `last_error` (Midea, Haier, TCL) names a queued setting that was left out because of the unit's own state
when its frame was made (for example `display` after the remote control switched the unit off).

When several Midea properties of one request (for example `breeze_away`, `swing_angle_v`, `swing_angle_h`) are refused by
the unit, not answered or not sent, `last_error` names each, separated by commas (`unit refused swing_angle_v,
swing_angle_h`). It holds whole names only: a list that does not fit ends with `, ...`, and `error_keys` has every name. When
one is refused or unanswered and another is not sent, both texts are kept, separated by `; `
(`unit refused swing_angle_v; breeze_away not sent`).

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
 "outdoor_temperature":true,"self_clean":true,"clean_command":true,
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

`self_clean` is `true` where the protocol module can start a self clean (AUX, Haier hOn, and Midea units that report the
function). `clean_command` (from firmware 2.6.0) is `true` for the same units and says that the command `clean_start`
exists; older releases have no such member.

`target.fixed_modes` lists the modes in which the dongle sends no set temperature.
AUX units have `"fixed_modes":["auto"]` inside `target` while the setting `aux_auto_own` ("Unit holds its own
temperature in AUTO") is on (default); the key is left out where there is no such mode. `modes` still lists every mode,
and the state's `target` stays the value the unit reports.

With no protocol active:
`{"protocol":null,"detail":"no protocol active"}`.

### POST /api/v1/command

A JSON object, or the same keys as form fields. Keys: `mode`, `target` (also `temperature`, `setpoint`), `fan`,
`swing`, `power`, and the writable extras of the active protocol. In JSON, `mode`, `fan` and `swing` are strings,
`target` a number, `power` and boolean extras booleans. A `choice` extra takes its value as a number or as one of the
strings listed in `options`. A JSON body holds at most 64 keys.

```sh
curl -H 'Content-Type: application/json' -d '{"mode":"cool","target":23.5,"fan":"low"}' http://<dongle>/api/v1/command
curl -d power=off http://<dongle>/api/v1/command
```

**Starting a self clean** (from firmware 2.6.0): `{"clean_start":true}`.

```sh
curl -H 'Content-Type: application/json' -d '{"clean_start":true}' http://<dongle>/api/v1/command
```

It is taken only alone and only as `true` (form value: `true`, `on`, `yes` or `1`), else HTTP 400
(`clean_start only alone`, `wrong type: clean_start`, `bad clean_start`). The protocol module refuses with HTTP 409:
`not supported` (TCL, Haier smartAir2, a Midea unit that has not reported the function), `already cleaning` or
`self clean already queued` (Midea), `self clean only while the unit is off` (AUX, Haier hOn), `a cleaning cycle is
running` or `a command is under way` (Haier hOn), and the general refusals below. Accepted means queued: the answer holds
`seq`, but `cmd_seq` does not wait for the start to go out and `error_keys` does not name it; whether the unit cleans is
seen in the extra `self_clean` (Midea, Haier hOn) of the state. There is no stop. The command is also taken over the
cloud link and, with Midea and Haier, by `POST /api/cmd` and the MQTT topic `<prefix>/set/clean_start`; AUX units there
have the key `clean`.

- **Midea:** the start is sent as it is, with the unit on or off; a running MRCOOL unit took it and switched off. A
  start from off is untried on a unit.
- **Haier hOn:** **untested on a unit**; the frame is checked against host tests only.

Accepted (HTTP 200): the change is queued for the unit; read the state to see it take effect. `seq` is the number of
this command (see `cmd_seq` under `GET /api/v1/state`).

```json
{"queued":true,"seq":41207}
```

Refused:

| Status | Meaning | Examples of `error` |
|---|---|---|
| 400 | not understood | `bad mode`, `unknown key x`, `wrong type: target`, `target outside 16.0..32.0`, `power on needs a mode`, `no command` |
| 409 | cannot be done now | `safe mode`, `protocol detection running`, `no protocol active`, `TCP bridge connected`, `no status from the unit`, `no set temperature is sent in auto mode`, `no set temperature while the stored mode is auto: name another mode` |

**AUX, mode auto.** While the setting `aux_auto_own` is on (default), the dongle sends no
set temperature to an AUX unit in auto; switched off, `target` in auto is taken and sent like in any mode, and the unit
may use it or keep its own. With the setting on, a command with a `target` that would leave it
in auto is refused as a whole: `no set temperature is sent in auto mode` with the unit on (or switched on by
the command), `no set temperature while the stored mode is auto: name another mode` while it stays off.
`{"mode":"auto","target":22}` is refused; `{"mode":"cool","target":22}` is taken. Before the unit's first status the
mode is not known: the command is queued, and if the status then says auto, `target` is listed in `error_keys`.

```json
{"error":"not allowed while off","applied":"state"}
```

`applied` appears when part of the request had already been queued: `state` stands for mode, target, fan, swing and
power, followed by the extras taken before the refused one. A refused request gets no `seq`, also when part of it was
queued.

### GET /api/v1/events

Server-Sent Events. A `state` event carries the document of `GET /api/v1/state`: one after connecting, then one for
each change (compared every 250 ms). After 15 s without an event a comment line keeps the connection open. At most 2
clients; a third one takes the place of the oldest. An event or comment line that a client's connection has no room
for is sent piece by piece as room appears, without holding up the dongle's other work; a change in the meantime is sent
after it, as one event with the newest state. A client that has not taken an event or comment line 30 s after it became
due is dropped. The stream starts with `retry: 30000`, so an `EventSource` whose connection closed waits 30 s before it
connects again. A stream is closed when an update starts; while a check runs it gets nothing, and it is closed only
where memory is short. A new one is answered 503 while either runs. A
browser does not connect again by itself after a 503, so a page opens a new `EventSource` (the dongle's own page does).

```sh
curl -N http://<dongle>/api/v1/events
```

```text
retry: 30000

event: state
data: {"protocol":"AUX","link":true,"valid":true,"mode":"cool","target":24.0,"fan":"auto","swing":"off","room":25.5,"outdoor":18.0,"error":0,"cmd_seq":41207,"extras":{}}

: keep-alive

```

## Other HTTP endpoints

### GET /api/state

Device information, the neutral state under `climate` (as `/api/v1/state`), the self clean schedule, and the
top-level keys for AUX scripts, the ones firmware 1.0.2 abbreviated spelled out (all of them with AUX; `power`, `mode`, `hvac_mode`, `setpoint`, `fan`, `fan_mode`,
`swing`, `ambient`, `t_outdoor`, `error_byte` with the other protocols; `error_byte` is `null` where `error` is).

Readings of the unit are top-level keys of this document
only (not of `/api/v1/state`, MQTT discovery or Home Assistant entities), and each Midea reading is present only while
there is one. With a Midea unit that answers the group queries
([MIDEA_GROUPS.md](../reference/MIDEA_GROUPS.md)): `t_inbound` (indoor coil), `t_outbound` (outdoor coil),
`t_discharge` (discharge pipe), all °C in half degrees, `compressor_hz`, `compressor_target_hz`, `compressor_amps`,
`supply_volts`, `outdoor_fan_rpm`, `outdoor_power_w`, `indoor_fan_rpm`, `indoor_fan_target_rpm`, `defrost`
(boolean) and `humidity` (percent; only from a unit with the sensor). From a Midea unit's status: `display` and
`follow_me` (booleans), and `filter_alert` (boolean) and `target_humidity` (percent) only when the unit's capability
reply offers the filter reminder or a humidity setting. With AUX, the long status keys `inverter`, `ambient`,
`t_inbound`, `t_outdoor`, `t_outbound`, `t_compressor`, `inverter_power`, `real_fan`, `defrost` and `error_byte` are
`null` once that status is older than 12 seconds (three status intervals where `poll_ms` is above 4000), whether the
unit is on or off. `big_age_s` is the age of that status. While it is that old and the unit's last short status said off,
`big_last` holds what the unit sent last: `t_inbound`, `t_outdoor`, `t_outbound`, `t_compressor` and, from an inverter
unit, `inverter_power`. It is absent in every other case; the control page shows these values as "last known" with
their age. It is held in memory only, so a restart or a power cut of the dongle ends it.

`pins_ignored` is present only while a
stored LED or button pin is left unused because the swapped UART takes over GPIO1 and GPIO3; it names the pin.
`crash_count` (crash resets in a row) is present only while `boot_mode` is `safe` or `safe_defaults`.
`cpu_mhz` is the CPU clock (160 from 2.5.0-rc5); `wifi_sleep_off` is `true` while the radio runs with no sleep mode
(from 2.5.0-rc5 the dongle never uses Wi-Fi power saving, and sends with the highest transmit ceiling).
`free_heap` is the free memory in bytes; `max_free_block` is the largest single free block
of it.
`detect` reads `listening only — TCP bridge connected, no probes sent` while a detection sweep runs with a bridge
client that pauses the module. A sweep that then finds nothing reads `nothing heard while a TCP bridge client was
connected (no probes sent)`, or `nothing heard; a TCP bridge client stopped the probes` if the client came while
probes were going out; either is followed by `; using the saved <protocol>` or `; listening, next sweep within 60 s`.
Shortened:

```json
{"fw":"2.4.2","hostname":"minisplit-1","uptime_s":3600,"time":"2026-12-27 12:00","boot_mode":"normal",
 "rssi":-55,"ip":"192.0.2.10","mqtt":true,"protocol":"AUX","climate":{"protocol":"AUX","link":true},"link":true,
 "small_valid":true,"power":true,"mode":"cool","setpoint":24.0,"big_valid":true,"ambient":25.5,
 "stats":{"rx_frames":1200,"tx_frames":900}}
```

With AUX, `power`, `mode`, `setpoint` and the other short-status keys hold the unit's last report; `small_age_s` and
`climate.valid` tell its age (`climate.valid` is `false` once it is older than 12 seconds, or three status intervals
where `poll_ms` is above 4000).

### POST /api/cmd

Form fields. With AUX: `power`, `mode`, `temperature` (also `setpoint`, `target`), `fan` (also `mute`), `swing`,
`vertical_louver` (0-5, 7), `horizontal_swing`, `turbo`, `mute`, `sleep`, `fahrenheit`, `health`, `clean`, `display`,
`mildew`, `power_limit`, `power_limit_value` (a whole number, 30-100). With the other protocols: the keys of `/api/v1/command`.
With AUX the 1.0.2 names `vlouver`, `hswing`, `powlim` and `powlim_value` are still accepted here (and as MQTT set
topics); `/api/state` reports only the new names (`horizontal_louver` was `hlouver`).

Accepted: HTTP 200, `{"queued":true}`. Refused: 400 or 409 with `{"error":"..."}` only. This endpoint never returns
`applied`: with a protocol other than AUX, part of a refused request may already have been queued, and the answer does
not say which (read the state). With AUX all keys go into one command, and a refused request queues nothing. An AUX
unit in mode auto is sent no set temperature (see `POST /api/v1/command`).

```sh
curl -d mode=cool -d temperature=24 -d fan=auto http://<dongle>/api/cmd
```

### GET and POST /api/config

`GET` returns the settings as JSON. Passwords are left out (`..._set` says whether one is stored); addresses are empty
on DHCP. `POST` takes the same field names as form fields, or that JSON object posted back. Only the fields sent are
changed; an empty password field leaves the stored one, `<name>_clear=1` removes it. Unknown keys and unreadable values
are refused with 400 and `{"error":"..."}`. A JSON body holds at most 64 keys.

```sh
curl http://<dongle>/api/config
curl -d mqtt_enabled=1 -d mqtt_host=broker.local http://<dongle>/api/config
```

```json
{"saved":true,"reboot":false}
```

`aux_auto_own` is "Unit holds its own temperature in AUTO" of the settings page's AUX
section: `1` (default) or `0`, taken as `0`/`1`, `off`/`on`, `false`/`true` or `no`/`yes`, in force at once. On: no set
temperature is sent to an AUX unit in auto. Off: it is sent. A request without the key leaves it as it is. A backup
holds it; 2.4.0-rc5 and earlier refuse a backup that names it (remove the `aux_auto_own` entry there). A save by an
earlier 4 MB build keeps a stored `0`.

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

`poll_ms` and `reply_timeout_ms` start at 4000 and 800 in new settings and after a reset of all settings. An update does
not change stored values: a dongle set up with an earlier release keeps its own (7000 and 580 were the defaults) until
4000 and 800 are entered on the settings page (**AUX timing**).

### POST /update

A multipart upload, field `firmware` (`vault` and `testbuild` are the query arguments read). The firmware keeps at
most 4 form fields and query arguments together, the file not counted: a request with more than 4 form fields fails,
and query arguments beyond the room the fields leave are dropped without an error. This limit holds for a multipart POST
to any address (`curl -F`), not only to `/update`; URL-encoded (`curl -d`) and JSON bodies are not counted in it.
Answer: `{"ok":true}` and the dongle restarts, or `{"ok":false,"error":"..."}`
with status 500 (403 for another site's `Origin` and for a `Host` that does not name the dongle); the running firmware
stays. The web login is asked for when one is set; in safe mode with default settings the stored one is asked for.
While the dongle is about to restart into an installed upload, a further one is answered 409. A factory reset in that
time takes the upload back, although it was answered `"ok":true`.

```sh
curl -F "firmware=@minisplit-buddy-4m.bin.gz" http://<dongle>/update
```

An upload is refused while the settings vault cannot be brought up to date; `POST /update?vault=skip` uploads all the
same.

From 2.4.0 on the firmware takes only signed release files, and none older than the running one,
unless "Require signed firmware" has been switched off (the answer then carries a `detail` that says so).
A test build is taken only with `POST /update?testbuild=1`. After a pre-release or test build the answer carries a
`detail` that says so.

### Frame log, raw frames, detection, maintenance

| Request | Result |
|---|---|
| `GET /api/log` | `[{"ms":1234,"dir":"R","hex":"BB 00 01 00 00 00 00 00 43 FF"}]` (AUX frames) |
| `POST /api/raw` with `type=06&body=21 01` | AUX only: header and CRC are added; `{"queued":true}`, or 400 for unreadable values, or 409 with one of `safe mode`, `raw frames are AUX only`, `no protocol active`, `TCP bridge connected`, `AUX engine disabled`, `AC UART not open`, `no TX pin`, `listen only: protocol detection running` |
| `POST /api/detect` | listen, then read-only status queries, also with a saved protocol; `{"detecting":true}`, or 409 `{"error":"safe mode or update running"}` or `{"error":"TCP bridge connected"}` |
| `POST /api/reboot` | `{"reboot":true}` |
| `POST /reboot` | `{"ok":true,"detail":"restarting"}` |
| `POST /safemode` | restart into safe mode: `{"ok":true,"detail":"restarting into safe mode"}` |
| `POST /factory` | erase all settings and restart: `{"ok":true,"detail":"..."}`, or status 500 `{"ok":false,"error":"..."}` if the flash write failed. With the form field `page` (the button of the settings login refusal) the answer is an HTML page. An upload that was waiting for its restart is given up: the running firmware starts again |

With no protocol saved the dongle also searches by itself: it listens, then sends the read-only status queries of Midea,
Haier and TCL, and starts again 60 s after each sweep ends until a unit is found (`detecting` and `detect` in `/api/v1/state`). The
10-minute relisten of a saved protocol sends no queries. No query is sent while a TCP bridge client has the module
paused or on a receive-only wiring, and there is no search in safe mode.

The plug of a Midea dongle carries 5 V logic, not USB: pin 1 5 V, pin 2 (the D- position) RX of the dongle, pin 3 (the
D+ position) TX of the dongle, pin 4 GND. Crossed RX and TX are changed on the solder pads of the dongle; the firmware
does not swap them.

## Cloud link

The switch and state of the [cloud link](cloud.md) of this dongle. The server's own API is in
[server/README.md](../server/README.md#api).

> **Unconfirmed:** `/api/cloud` has not been built or tested, and no released firmware has it.

### GET /api/cloud

The web login is asked for when one is set. Every field is always present; an absent value is `""`, `false` or `0`.
When the dongle has too little free memory to build the reply, GET and POST answer 503
`{"error":"not enough free memory"}` (a POST's action may still have taken effect); try again a moment later.

```sh
curl http://<dongle>/api/cloud
```

```json
{"on":true,"source":"own","server":"dongles.example.org","connected":false,"status":"linking","key":true,
 "linked":false,"account":"","net_changed":false,"linking":true,"last_error":"","tls_error":0}
```

| Field | Value |
|---|---|
| `on` | the link is switched on |
| `source` | `public` (the build's server), `own` (another server, named by a link line) or `none` (the stored record cannot be read) |
| `server` | the server's name (of the waiting line, while one for another server waits); `""` with `none` |
| `connected` | the connection to the server is up |
| `status` | `connected`, or why not (below) |
| `key` | the dongle holds a link, a secret waiting to be accepted or a waiting line |
| `linked` | the server shown has bound the dongle to an account |
| `account` | that account's user name |
| `net_changed` | the link ended because the Wi-Fi network name changed |
| `linking` | a pasted line is waiting for the server (up to 30 minutes) |
| `last_error` | how the last line ended without a link, else why the last connection attempt failed, else `""` |
| `tls_error` | the TLS library's error number of a failed handshake, else `0` |

`last_error` is one of `This line was already used or is older than 30 minutes: press Add a dongle again`,
`The server could not link the dongle now: see the website, then paste the line again`,
`The line ran out: press Add a dongle again.`, `cannot reach <server> port <port>: the network here may block it` (the
TCP connection did not open) or `secure connection to <server> port <port> failed (error <n>)` (it opened and the
handshake failed).

`status` is one of `connected`, `off`, `connecting`, `linking`,
`not linked: paste a line from your website's Add a dongle`,
`the Wi-Fi network changed: paste a new line from Add a dongle`, `removed from the account`,
`the server no longer accepts this dongle: paste a new line from Add a dongle`, `not tried in safe mode`,
`paused for an update`, `waiting after a restart from a fault`, `no network`, `waiting: TCP bridge client connected`,
`waiting: a command for the unit is pending`, `the server ignores the fragment length`, `not enough free memory`,
`this chip's identifier cannot be read`, `the cloud record cannot be read`, or one of the two connection failures of
`last_error`.

With too little memory to read the record the answer is `{"error":"not enough free memory"}` (status 200). While an
update check or install runs, the request is answered 503 like the other requests (above).

### POST /api/cloud

Form fields, with the login, `Origin` and `Host` rules of every `POST`. `action` is required; `line` goes with
`action=link` and with nothing else.

| `action` | Does |
|---|---|
| `on` | switches the link on |
| `off` | switches it off and ends a waiting line; the link is kept |
| `link` | takes a link line from `line`, switches the link on and waits up to 30 minutes for the server; an earlier link is kept until the server answers "done" |
| `cancel` | ends a waiting line (200 also when none waits) |
| `forget` | tells a connected server to remove the dongle, erases the link and switches it off; the choice of server and the dongle's random login name stay (a factory reset erases them) |

```sh
curl -d action=link --data-urlencode 'line=msb2;dongles.example.org;8883;8884;<key>;;<token>' http://<dongle>/api/cloud
```

Accepted: 200 with the `GET` document. Refused: `{"error":"..."}` with 400 (`unknown field`, `no action`,
`unknown action`, `a link line goes with the action link, and only with it`, or what is wrong with the line) or
409 (`the dongle restarts`, `an update is running`, `not enough free memory`, `not in safe mode`,
`this chip's identifier cannot be read`, `the cloud record cannot be read: paste a link line`,
`the cloud record cannot be written`). A refused line changes nothing.

A link line is `msb2;<name>;<broker port>;<sign-up port>;<key>;<spare key>;<token>`: seven parts, at most 400
characters. The spare key may be empty; each key is the base64 of a P-256 public key; the name is a host name of at most
64 characters, not an address; the token is 26 characters of base32 (`A`-`Z`, `2`-`7`, either case). Spaces and line
breaks around the line are ignored, inside it they are refused. The website makes the line; it works once, for 30
minutes.

### Messages to the server

The dongle publishes under `msb/d/<login name>/up/` at QoS 0 (`online`, `hello`, `caps`, `state`, `result`, `unlink`)
and reads `msb/d/<login name>/down/#`. From firmware 2.6.0-rc2 its last will (`online` `0`) and the `online` `1` it
sends after subscribing are retained; nothing else is. A server whose broker does not take a retained will still gets
the dongle: when such a connect fails for a reason other than bad credentials (CONNACK 4), the dongle connects once
more right away with neither of the two retained. "Not authorized" (CONNACK 5) counts against the login only when that
plain connect is answered with it too.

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

A refused command is followed by the state, published again. With an AUX unit in mode auto
while the setting `aux_auto_own` is on (default), a `set/temperature` puts
`temperature: no set temperature is sent in auto mode` on `<prefix>/error`, and `climate.target` keeps the unit's value.
The Home Assistant climate card keeps its up and down buttons in auto: a press is answered this way and the card returns
to the unit's value.

## Home Assistant discovery

On by default when MQTT is on (discovery prefix `homeassistant`). The dongle publishes retained config messages to
`<discovery prefix>/<component>/<id>[_<key>]/config`, where `<id>` is the base topic with `/` replaced by `_`. They
are published once the unit has reported its status, and again when the protocol, its capabilities, set point limits
or extras change. An empty retained message removes an entity the active protocol, or this unit, does not have.

The dongle subscribes to `homeassistant/status` (and `<discovery prefix>/status` when the prefix differs) and publishes
the config messages again when it reads `online`: after a random 2 to 8 s, at most once a minute.

The climate config declares `"temperature_unit":"C"`, so a system set to Fahrenheit converts the values. openHAB only
discovers under the default prefix `homeassistant` (see [openhab.md](openhab.md)).

| Entity | Component | Key |
|---|---|---|
| Climate (mode, fan, swing, set point, room temperature) | `climate` | none |
| AC link | `binary_sensor` | `link` |
| Ambient temperature, Error byte | `sensor` | `ambient`, `error_byte` |
| Unit code (TCL and Haier smartAir2): `42, 49` or `none`, no device class | `sensor` | `unit_codes` |
| Outdoor temperature (protocols that report it) | `sensor` | `t_outdoor` |
| Coil, compressor temperatures and inverter power (AUX) | `sensor` | `t_inbound`, `t_outbound`, `t_compressor`, `inverter_power` |
| Writable boolean extras | `switch` | the extra's name |
| Read-only boolean extras | `binary_sensor` | the extra's name |
| Writable number extras (AUX power limit value) | `number` (box) | `power_limit_value` |
| Writable choice extras (louver positions, TCL swing ranges and fan step; the entity shows the names) | `select` | the extra's name |
| Other extras | `sensor` | the extra's name |
| Weekly self clean on/off, last result with the restore outcome (units that can clean) | `switch`, `sensor` | `clean_schedule`, `clean_last` |

## mDNS

The service `_minisplitbuddy._tcp` on port 80, TXT `fw=<version>` and `proto=<protocol name or none>`.
