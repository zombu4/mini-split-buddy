# Midea group queries (data 0xC1): what this firmware sends and reads

Scope: the four groups the firmware asks for (1, 2, 5 and 7), the fields it serves from them and from the status, in the 4 MB build
(`MSB_TELEMETRY`; the regular 1 MB image has no room for it). The layout applies to the unit it was read from, an
MRCOOL; other models may differ.

Sources, named below by these abbreviations:

- MSM: mill1000/midea-msmart, `msmart/device/AC/command.py` (`GetGroupDataCommand`, `Response.construct`,
  `Response.validate`, the group responses).
- ESPH: esphome/esphome pull request 22836, `components/midea/air_conditioner.cpp` (reuses MSM's layout; open).
- Capture: the MRCOOL's replies over the dongle's TCP bridge, 2026-12-28, in heat mode with a set point of 24.5 C,
  outdoor unit idle.
- Watch: the same unit polled every 30 s, 2026-12-28 19:53 to 20:11, over two heating cycles. It recorded decoded
  values, not raw bytes. The two states quoted below are its samples at 19:53:36 (compressor stopped) and 19:56:11
  (compressor running).

## Request

A frame of type 0x03 (query) whose data is 22 bytes:

`41 21 01 (0x40 | group)`, sixteen `00`, message id, CRC-8 over the 21 bytes before it.

Other frames that begin with `41` change the unit (MSM's display and Follow-Me commands are `41` frames of the same
type), so the builder (`mideaBuildGroupQuery`) writes these bytes only, and only for groups 1, 2, 5 and 7. The driver
sends them with protocol byte 0, as in the capture. The frames the unit answered, one per group:

```
group 1  AA20AC8C000000000003412101410000000000000000000000000000000020B829
group 2  AA20AC8C000000000003412101420000000000000000000000000000000021409F
group 5  AA20AC8C000000000003412101450000000000000000000000000000000023CB0F
group 7  AA20AC8C0000000000034121014700000000000000000000000000000000248C4B
```

## Reply

A frame of type 0x03 whose data starts with `C1`. `d[n]` is byte n of the data, `d[0]` the `C1`. The low nibble of
`d[3]` names the group (MSM `Response.construct`). The last data byte is a CRC-8 over the bytes before it, or their
2's-complement sum (MSM `Response.validate`); this unit's captured replies carry the CRC-8.

Captured replies (protocol byte 02 from the unit):

```
group 1  AA20AC00000000000203C121014100000001F70354565D5025000000000020E490
group 2  AA20AC00000000000203C12101426969000000000000400100000000000021785E
group 5  AA20AC00000000000203C12101450053D4D30000000000009F5A00CD480023A537
group 7  AA20AC00000000000203C121014700FE03000000050000000000000000002429B2
```

## Fields served

| Key of `GET /api/state` | Group, bytes | Value | Source | Capture | Compressor stopped | Compressor running |
|---|---|---|---|---|---|---|
| `compressor_hz` | 1, `d[4]` | Hz | MSM `payload[4]`, ESPH `compressor_frequency` | `00` = 0 | 0 | 56 |
| `compressor_target_hz` | 1, `d[5]` | Hz | MSM, ESPH layout | `00` = 0 | 0 | 23 |
| `compressor_amps` | 1, `d[7]` | A | MSM, ESPH layout | `01` = 1 | 1 | 7 |
| `supply_volts` | 1, `d[8]` | V | see below | `F7` = 247 | 247 | 251 |
| `t_inbound` | 1, `d[11]` | (raw - 30) / 2 C, indoor coil | MSM, ESPH layout (T2) | `56` = 28.0 | 28.0 | 38.0 |
| `t_outbound` | 1, `d[12]` | (raw - 50) / 2 C, outdoor coil | MSM, ESPH layout (T3) | `5D` = 21.5 | 20.5 | -5.0 |
| `t_discharge` | 1, `d[14]` | C, discharge pipe | MSM, ESPH layout | `25` = 37 | 36 | 39 |
| `outdoor_fan_rpm` | 5, `d[8]` | raw x 8 rpm | MSM, ESPH layout | `00` = 0 | 0 | 824 |
| `outdoor_power_w` | 7, `d[10]`, `d[11]` | `d[10] + 256 d[11]` W | MSM, ESPH layout | `05 00` = 5 | 5 | 1788 |

Served with MSM as the source (owner's decision 2026-12-28); each has been seen in one state only on this unit:

| Key of `GET /api/state` | Group, bytes | Value | Shown | Capture |
|---|---|---|---|---|
| `indoor_fan_target_rpm` | 2, `d[4]` | raw x 8 rpm | when group 2 answers | `69` = 840 |
| `indoor_fan_rpm` | 2, `d[5]` | raw x 8 rpm | when group 2 answers | `69` = 840 |
| `defrost` | 5, `d[10]` | nonzero = defrosting | when group 5 answers | `00` = no |
| `humidity` | 5, `d[4]` | percent | when 1 to 100 (MSM: 0 = no sensor) | `00`: not shown |

A temperature byte of `FF` is taken as no reading, the rule the status frame's temperatures already follow
(`temperature()` in `src/proto/midea_frame.cpp`). In group 1, a temperature byte or the supply voltage byte that is 0
is no reading either: a reply filled with zeros proves nothing about them.

A reply's data ends with the message id and the check byte, in a group reply as in a status. No field is read from
those two: a group reply too short for its fields before them is not taken, and a status field that would fall on them
is unknown.

`supply_volts`: MSM names `d[8]` a compressor voltage. It reads 246 to 248 in the watch's samples with the compressor
at 0 Hz, so it is not the compressor's voltage; it is served under the name gcormier uses, supply voltage.

How the bytes are tied to their quantities (watch): frequency, target and current are 0, 0 and 1 A with the
compressor stopped and above that while it runs; the indoor coil rises to 43.5 C, above the room, while heating; the
outdoor coil falls below the outdoor temperature while heating; the outdoor unit's power goes from a few watts to
291 to 1811 W with the compressor. Cross-check of the temperature form in the capture: group 1 `d[10]` = `54` is
27.0 C with (raw - 30) / 2, the indoor temperature of the status frame of the same moment.

## Fields of the status (`C0`)

MSM `StateResponse`; owner's decision 2026-12-28. Capture: the MRCOOL's status of the same day,
`AA23AC00000000000203C00198507F7F000000000468500C00140000000000000010BFDA`.

| Key of `GET /api/state` | Byte | Value | Shown | Capture |
|---|---|---|---|---|
| `error_byte`, and `error` of `/api/v1/state` | `d[16]` | error code, 0 = none | when the data reaches the byte, else `null` | `00` = none |
| `filter_alert` | `d[13] & 0x20` | alert | with capability `0x0217`, value 1, 2 or 4 | `0C`: no alert |
| `display` | `d[14]` | on unless `70` | when the data reaches the byte | `00`: on |
| `follow_me` | `d[8] & 0x80` | on | always | `00`: off |
| `target_humidity` | `d[19] & 0x7F` | percent | with capability `0x021F`, value 2 or 3 | `00` |

The capability values are MSM's readers `filter_notice` and `humidity_manual_set`. The MRCOOL's capability reply has no
`0x0217` record and has `0x021F` with value 0, so it shows neither of the two. These fields are dropped, and the error
code is unknown again, when the last status is older than the group values may be, or the link is lost.

## Not served

| Field | Why |
|---|---|
| Group 2 `d[8] & 0x10` water pump; status aux heat `d[9] & 0x08` and purifier `d[9] & 0x20` | a unit without the part reads the same as one with it switched off |
| Group 4, energy | the scale is not settled: `d[6]` = `D4` is not a BCD digit; group 4 is not asked |
| Group 1 `d[10]`, indoor temperature | the status frame already carries it |
| Group 1 `d[13]`, outdoor temperature | the status frame already carries it |
| Group 11, louver angles | the angles are read through the B1 properties |

## When they are asked and how long they are shown

The group queries share the routine property read slot (one request after five status polls) in turn with the
property reads. They start after a status on the link and after the capability request is answered or given up, and
are not sent while the dongle listens only, while a TCP bridge client is connected, or while a self clean runs (every
slot then reads the clean's property). A query is sent once. A group that
misses three answers in a row is not asked again until the link is lost or the module starts again, and its values are
dropped. Values older than three rounds (`GROUP_STALE_MS`, `src/proto/proto_midea.cpp`) are dropped too, and a lost
link drops all of them.
