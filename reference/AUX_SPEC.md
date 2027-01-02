# AUX dongle UART protocol: implementer's spec

Sources (not copied into this repository; line numbers refer to these exact files):
- `aux.h`: https://github.com/GrKoR/esphome_aux_ac_component, `components/aux_ac/aux_ac.h`, git blob
  e19266fa17bcde3e090d653e42c8b14188ba3882 (unchanged at commit 11b9d4fd7616b7e807d3165cca486bde584a11af).
  Cited as `aux.h:LINE`.
- `auxproto.md`: https://github.com/GrKoR/AUX_HVAC_Protocol, `README.md` (Russian), git blob
  9826e31ed7dc4d2178b136597b3f7c6b1ef822a5 (unchanged at commit 2afcc42be21f3ab76a519d356a4a20550f318411).
  Cited as `auxproto.md:LINE`.

The spec says what the code does. Where only the README describes something, the citation is the README. Where the
two disagree, both are given. "AC" is the air conditioner; "dongle" is the Wi-Fi module (our firmware).

From 2.5.0-rc4 the engine talks to the AC as the Della unit's factory Wi-Fi module does. Addresses of the form
`0801....` are places in that module's code, as read from
its flash dump. The GrKoR sources describe the frame layout and the status fields; where they
describe what a dongle sends or when (sections 2.3 to 2.5, 3.1, 4.4, 4.5), they are not what the firmware does unless
the text says so.

Byte numbering: "packet byte N" counts from the start byte (0). "body[N]" = packet byte 8+N. This is the code's own
convention (`aux.h:1156`, `aux.h:1313`, `aux.h:1897`).

Bit order of C bitfields. The structs in `aux.h` put the first-declared bitfield in the least significant bit. The
code's own masks prove this: `v_louver:3` is declared before `target_temp_int:5` (`aux.h:387-388`). The mask for
vertical louvers is `0b00000111` (`aux.h:525`). The setpoint is written as `(T-8) << 3` under mask `0b11111000`
(`aux.h:474`, `aux.h:1908`, `aux.h:1942`). The same holds for `inverter_power_limitation_value:7` /
`AC_POWLIMVAL_MASK 0b01111111` (`aux.h:424-425`, `aux.h:632`). In every table below, bit 0 is the LSB.

---

## 0. Physical layer

- 4800 baud, 8 data bits, even parity, 1 stop bit (8E1) (`auxproto.md:9-11`). `aux.h` does not set the UART itself:
  it uses the ESPHome `UARTComponent` it is given (`aux.h:859`, `aux.h:2371`).
- Buffer size is 35 bytes. Standard packets are at most 34 bytes. Royal Clima CO-D xxHNI sends a 35-byte big
  status (`aux.h:158-161`, `auxproto.md:23`).

## 1. Frame layout

```
| header (8) | body (LEN bytes, 0..25) | CRC16 (2, high byte first) |
```

### 1.1 Header (`aux.h:186-196`, `auxproto.md:27-103`)

| byte | code name        | AC→dongle | dongle→AC | notes |
|------|------------------|-----------|-----------|-------|
| 0    | `start_byte`     | `0xBB`    | `0xBB`    | `AC_PACKET_START_BYTE` (`aux.h:181`). The receiver syncs on it (`aux.h:1249`). |
| 1    | `_unknown1`      | `0x00`    | `0x00`    | always 0 (`auxproto.md:49-50`). The code leaves it 0 from `memset` (`aux.h:1160`). |
| 2    | `packet_type`    | type      | type      | see 1.3 |
| 3    | `wifi`           | `0x00`    | `0x80`    | `AC_PACKET_ANSWER 0x80` is set on every outgoing packet (`aux.h:182`, `aux.h:1174`, `aux.h:1830`, `aux.h:1894`). AC→dongle is `0x00` (`auxproto.md:62-65`). |
| 4    | `ping_answer_01` | `0x00`    | `0x00`; `0x01` only in aux.h's ping reply (2.2) | the code sets `0x01` only in the ping reply (`aux.h:1385`). README: `auxproto.md:70-73`. |
| 5    | `_unknown2`      | `0x00`    | `0x00`, `0x01` in frames of 2.2a and 2.2b | `auxproto.md:78-79`; the original module's frame builder writes `0x01` (2.2a, 2.2b). |
| 6    | `body_length`    | LEN       | LEN       | number of body bytes, excluding header and CRC (`auxproto.md:84-96`) |
| 7    | `_unknown3`      | `0x00`    | `0x00`    | `auxproto.md:102-103` |

Total frame length = `8 + LEN + 2` (`aux.h:1321`, `aux.h:1398`, `aux.h:1836`).

### 1.2 Body lengths by type and direction (`auxproto.md:88-96`, checked against code)

| TYPE | direction | LEN | code |
|------|-----------|-----|------|
| 0x01 | AC→dongle | 0 | a ping with a body is rejected (`aux.h:1367-1375`) |
| 0x01 | dongle→AC | 8 | `aux.h:1386` |
| 0x06 | dongle→AC | 2 (status request) or 15 (set params) | `aux.h:1832`, `aux.h:1855`, `aux.h:1896` |
| 0x07 | AC→dongle | 4 (ack), 15 (small status), 24 or 25 (big status) | `aux.h:2192`, `aux.h:2062`, `aux.h:2127` |
| 0x09 | AC→dongle | 1 | README only (`auxproto.md:94-95`) |
| 0x09 | dongle→AC | 0 | README only |
| 0x0B | dongle→AC | 2 | README only (`auxproto.md:96`) |

### 1.3 Packet types (`aux.h:165-169`)

| value | define | meaning |
|-------|--------|---------|
| 0x01 | `AC_PTYPE_PING` | ping (AC→dongle) and ping reply (dongle→AC) |
| 0x06 | `AC_PTYPE_CMD`  | dongle command or request |
| 0x07 | `AC_PTYPE_INFO` | AC info / reply |
| 0x09 | `AC_PTYPE_INIT` | init (HEALTH pressed 8 times); ignored by the code |
| 0x0B | `AC_PTYPE_UNKN` | unknown dongle packet; ignored by the code |

Command codes in body[0] (outgoing) and body[1] (incoming) (`aux.h:173-178`):
`0x01` set params, `0x11` small status, `0x21` big status, `0x2C` periodic (the only 0x2x code the code accepts).

### 1.4 CRC16 (`aux.h:1751-1797`, `aux.h:1800-1818`, `auxproto.md:112-119`)

Computed over header + body (`8 + LEN` bytes) (`aux.h:1788`):

```c
uint32_t crc = 0;
copy data into a zeroed 35-byte buffer;            // aux.h:1758-1760
if (len odd) len++;                                // pad with one 0x00 byte, aux.h:1764-1765
for (i = 0; i < len; i += 2)
    crc += (buf[i] << 8) + buf[i+1];               // big-endian 16-bit words, aux.h:1769-1773
crc = (crc >> 16) + (crc & 0xFFFF);                // one end-around carry fold, aux.h:1774
crc = ~crc;                                        // aux.h:1775
return crc & 0xFFFF;                               // aux.h:1777
```

Wire order: the high byte comes first. `pack->crc->crc[0] = crc.crc[1]` stores the high byte of the little-endian
`uint16_t` at frame offset `8+LEN`, and the low byte at `8+LEN+1` (`aux.h:1794-1795`). The check compares the same
way (`aux.h:1817`).

Note: the fold runs only once (`aux.h:1774`). The data is at most 33 bytes (8 + 25), which is 17 words, so the sum is
at most 17 × 0xFFFF = 0x10FFEF. After one fold the value can still exceed 0xFFFF. In that case the code inverts and
then drops bit 16 with `& 0xFFFF`; it does not fold a second time. Copy this exactly: one fold, invert, `& 0xFFFF`.

Checked with a Python implementation of this algorithm, and by test/native/test_aux.cpp. It reproduces
every CRC printed in the README, and the CRC of the captured frame in section 7:

| frame | CRC |
|-------|-----|
| ping in `BB 00 01 00 00 00 00 00` | `43 FF` (`auxproto.md:170-171`) |
| ping reply (section 2.2) | `1E 58` (`auxproto.md:193-194`) |
| request 0x21 | `1B 7E` |
| request 0x11 | `2B 7E` (`auxproto.md:229-230`) |
| set-params example | `94 FD` (`auxproto.md:242-243`) |
| ack example | `A4 00` (`auxproto.md:139-140`) |
| init in / init out | `38 FF` / `3A 7F` (`auxproto.md:194-195`, `1215-1216`) |
| 0x0B variants with body[0] = 0..3 | `37 7F`, `36 7F`, `35 7F`, `34 7F` (`auxproto.md:1249-1250`) |
| captured big status (section 7) | `84 3F` |

---

## 2. Ping

### 2.1 AC ping (AC→dongle)
`BB 00 01 00 00 00 00 00 43 FF` (`auxproto.md:159-171`).
The AC sends it on its own, about every 3 s: 2.963 s in `auxproto.md:127`, "каждые 3 сек." in the comment at
`aux.h:1365`. The README notes a defect: sometimes the trailing `0xFF` arrives late, glued after a 0x07/0x2x packet
(`auxproto.md:196-201`). The code does nothing about this. Such a ping fails to complete or fails CRC, and is
dropped (`aux.h:1332-1338`, `aux.h:1345-1351`).

### 2.2 Dongle reply (exact bytes)
Built at `aux.h:1382-1398` from a zeroed buffer (`aux.h:1170-1175`):

```
BB 00 01 80 01 00 08 00 | 1C 27 00 00 00 00 00 00 | 1E 58
```

- `packet_type=0x01`, `wifi=0x80`, `ping_answer_01=0x01`, `body_length=8` (`aux.h:1384-1386`).
- The body is `packet_ping_answer_body_t`: `1C 27` followed by six zeros (`aux.h:219-229`, `aux.h:1392-1393`).
- The reply never varies (`auxproto.md:198`).

### 2.2a What the firmware sends (from 2.5.0-rc4): the Della factory module's frames
(rc2 and rc3 sent frames read from Broadlink AUX module images instead.) Source: the factory module's code,
addresses given per frame.

| frame (wire bytes) | when |
|---|---|
| `BB 00 01 80 00 00 02 00 04 01 3D 7E` | the ping answer: at once for each ping, outside the queue, while the setting "ping reply" is on (0801d31a..0801d32e, body at file 0x9EB78) |
| `BB 00 06 80 00 00 02 00 20 01 1C 7E` | queued every `poll_ms` (default 4000 ms, 0801bb26), the first one period after sending became possible, with and without pings, the unit on or off (0801bb10..36) |
| `BB 00 06 80 01 00 02 00 10 01 2B 7E` | queued after each AC 0x07 frame whose body is `01 2x` (0801cc4c..58) or `01 0x` (0801ccac..c6) |
| `BB 00 06 80 00 00 0F 00 00 01 <13 bytes> <crc>` | a set command (section 4; 0801c658) |
| `BB 00 0B 80 00 00 02 00 00 NN <crc>` | queued when the Wi-Fi state differs from what was last said: up `00 02` (`37 7D`) then `00 03` (`37 7C`), down after that `00 01` (`37 7E`); said again after a bridge pause or listen-only; a new state replaces the `0B` entries not yet sent, ours (0801bdf4..beac; which NN goes with which state is ours, the dump does not say) |
| `BB 00 09 80 01 00 00 00 3A 7F` | at once, only as the answer to an AC type 09 frame (0801d332..d348); unlike the factory module the dongle does not reset its Wi-Fi setup |

Never sent: `11 01`, `21 01`, `C1`, any type 0x0A frame. AC types 0x0A and 0x02 are ignored (0801d406). There is no
start-up exchange and nothing depends on the unit's power state.

The queue (0801b880, 0801b7cc): first in, first out, 15 entries. Every 80 ms the head is sent unless the reply timer
runs, and the timer starts: `reply_timeout_ms` (default 800 ms). On the first and second expiry the head stays and is
sent again; on the third it is given up: 3 transmissions. A reply removes the head early only when the head is the
query it answers: `01 2x` removes `20 01`, `01 1x` removes `10 01` (0801b9b8, 0801cc24..2a); an acknowledge removes the
set (section 4.5). A `0B` frame has no reply, so it is always sent 3 times. A set does not remove queued queries (the
factory code that would, 0801b962, never matches).

Ours, not the factory module's: a raw test frame is sent once when no reply timer runs; nothing is queued while the
TCP bridge or protocol detection owns the line, and what waits is dropped then.

### 2.2b AC answers
`01 10` (15 body bytes) answers `10 01` and `01 20` (25 body bytes) answers `20 01` on the Della, with the unit on and
off (frame log of 2026-12-30). Whether matching the factory module stops the unit from cutting the dongle's power in
standby is checked on the unit, not here.

### 2.3 Rules around the ping (code behaviour)
- The first valid ping sets `_has_connection = true` (`aux.h:1379`). Nothing in the code ever sets it back to false
  except `initAC()` (`aux.h:2373`). Every request and command function refuses to run while it is false, for example
  `aux.h:3348`, `aux.h:3473`, `aux.h:3977`. **So the dongle sends nothing on its own until the AC has pinged once.**
  This matches `auxproto.md:127`: "без входящего дежурного пакета wifi-модуль пакеты такого типа не рассылает".
- When the first ping arrives, `startupSequence()` queues small-status then big-status requests
  (`aux.h:1405-1408`, `aux.h:3445-3463`). It is retried on later pings until it returns true.
- The ping reply goes into `_outPacket` and the state machine moves straight to SENDING (`aux.h:1410`). The reply goes
  out on the next `loop()` pass, with no delay.
- `_clearOutPacket()` at `aux.h:1382` overwrites any request still waiting in `_outPacket`. The sequence step that
  queued it has already advanced (`aux.h:2040`), so the control step that follows times out after 580 ms and the
  whole sequence is cleared (`aux.h:1057-1062`). This is a weakness of the code, not a protocol rule. Our firmware
  should queue the ping reply rather than overwrite a pending request.
- Sequence control steps ignore pings while waiting for a reply (`aux.h:2052`, `aux.h:2117`, `aux.h:2182`).

The firmware (2.2a) differs: its queries do not wait for a ping, and a frame is sent whether or not a byte is waiting
to be read. Pings only hold up the link: without one for 10 s the queued commands are dropped and no new one is built
until a ping arrives.

### 2.4 Receive / send state machine (`aux.h:146-152`, `aux.h:1231-1647`, `aux.h:3946-3967`)
- **IDLE** (`aux.h:1231-1284`):
  1. Run one sequence step (`aux.h:1234`).
  2. If no RX byte is waiting and `_outPacket.msec > 0`, go to SENDING (`aux.h:1237-1246`). **The dongle transmits
     only while the RX FIFO is empty.**
  3. If the next byte is `0xBB`, clear the RX packet, timestamp it and go to RECEIVING (`aux.h:1249-1261`).
  4. Any other byte is collected as junk (logged when 35 bytes have gathered) until a `0xBB` turns up
     (`aux.h:1264-1282`).
- **RECEIVING** (`aux.h:1287-1340`):
  - Reads bytes.
  - At byte 8, sets the body and CRC pointers from LEN (`aux.h:1305-1316`).
  - When `bytesLoaded == 8+LEN+2`, goes to PARSING (`aux.h:1321-1328`).
  - A buffer overflow (more than 35 bytes) discards the packet (`aux.h:1292-1299`).
  - If `millis() - start >= _packet_timeout`, the packet is discarded (`aux.h:1332-1338`).
- **PARSING** (`aux.h:1343-1624`):
  - On CRC failure, discard (`aux.h:1345-1352`).
  - Otherwise dispatch on type (section 3), run a sequence step (`aux.h:1619-1620`), then clear the RX packet
    (`aux.h:1623`).
- **SENDING** (`aux.h:1627-1647`):
  - `write_array` + `flush`, then clear `_outPacket` and return to IDLE (`aux.h:1639-1646`).
  - There is no explicit gap between packets in the code.

### 2.5 Timing constants
The firmware: `20 01` every `poll_ms` (default 4000 ms), queue tick 80 ms, reply timer `reply_timeout_ms` (default
800 ms), 3 transmissions (2.2a); receive timeout `packet_timeout_ms` as below. A small status older than 12 s (three
periods of a `poll_ms` above 4000) no longer counts: the unit's state is reported as not valid and no set frame is built
on it, self clean is neither reported nor started from it and the remote's minute counter is not read. The big status
ages out at the same limit and stays old until the next one. A queued command waits that long for a status, and an acknowledged one 12 s for its confirmation. The table is
the GrKoR code's:

| constant | value | where |
|----------|-------|-------|
| status poll period `AC_STATES_REQUEST_INTERVAL` | 7000 ms (configurable, `set_period`) | `aux.h:121`, `aux.h:817`, `aux.h:3849`, `aux.h:3970-3978` |
| per-step reply timeout `AC_SEQUENCE_DEFAULT_TIMEOUT` | 580 ms (raised from 500) | `aux.h:758`, `aux.h:993-995`, `aux.h:1053-1062` |
| packet receive timeout `_packet_timeout` | defaults to `AC_PACKET_TIMEOUT_MIN`, clamped to [MIN, MAX] | `aux.h:890`, `aux.h:3858-3865` |
| MIN / MAX values | set by the ESPHome code generator. **Not in these files.** The comment reasons that a whole packet must arrive within 150 ms (`aux.h:124-134`). | `aux.h:135-137` |
| sequence length | 15 steps max | `aux.h:753` |

Retries: there are none. A wrong or missing reply clears the whole sequence (`aux.h:1057-1062`, `aux.h:1068-1073`).
The next periodic poll starts fresh (`aux.h:3970-3978`).

---

## 3. Status requests and replies

### 3.1 Request frames (dongle→AC) (`aux.h:1821-1864`)
```
small: BB 00 06 80 00 00 02 00 | 11 01 | 2B 7E
big:   BB 00 06 80 00 00 02 00 | 21 01 | 1B 7E
```
body[0] = command code, body[1] = `0x01` ("всегда 0x01", `aux.h:1835`, `aux.h:1858`).

Order used by the code:
- poll and startup: small, then big (`aux.h:3413-3436`)
- command: small → command → small (`aux.h:3470-3516`)

Each request is followed by a control step that needs the matching reply within 580 ms.

### 3.2 Accepted replies (`aux.h:2061-2064`, `aux.h:2126-2129`, `aux.h:2191-2197`)
| reply | TYPE | LEN | body[0] | body[1] | extra |
|-------|------|-----|---------|---------|-------|
| small status | 0x07 | 0x0F | 0x01 | 0x11 | |
| big status   | 0x07 | 0x18 or 0x19 | 0x01 | 0x21 | 0x19 = Royal Clima (`aux.h:2127`) |
| set ack      | 0x07 | 0x04 | 0x01 | 0x01 | body[2..3] = CRC bytes [hi, lo] of the command just sent |

The parser (`aux.h:1425-1608`) decodes small and big status whenever they arrive, solicited or not. A 0x07 packet
whose body is shorter than 2, or that has fewer than 12 bytes loaded, is rejected (`aux.h:1430`).

### 3.3 Small status, TYPE 0x07 CMD 0x11, 25 bytes (`aux.h:377-429`, decode `aux.h:1440-1525`)

| pkt byte | body | bits | field | code decode | values |
|----|----|----|----|----|----|
| 8  | 0 | all | `byte_01` | not used | always `0x01` (`auxproto.md:827-828`) |
| 9  | 1 | all | `cmd_answer` | dispatch | `0x11` |
| 10 | 2 | 0-2 | `v_louver` | `louver_v = v_louver` (`aux.h:1456-1458`) | 0 swing up-down, 1 top, 2 middle-above, 3 middle, 4 middle-below, 5 bottom, 6 no effect, 7 stop (`aux.h:525-537`) |
| 10 | 2 | 3-7 | `target_temp_int` | setpoint integer part = 8 + value (`aux.h:1451`) | |
| 11 | 3 | 5-7 | `h_louver & 0xE0` | `louver_h` (`aux.h:1460-1462`) | `0x00` swing L-R; `0x20` off (AUX); `0xE0` off (Rovex / Royal Clima) (`aux.h:541-548`, `auxproto.md:884-886`). Bits 0-4 are not decoded. |
| 12 | 4 | 0-5 | `ir_timer` | not decoded | minutes since the last IR command, 0..59 (`auxproto.md:905-906`) |
| 12 | 4 | 6 | reserved | not decoded | |
| 12 | 4 | 7 | `target_temp_frac_bool` | **not used for decode** (old formula commented out at `aux.h:1450`) | half-degree flag (`auxproto.md:901`) |
| 13 | 5 | 5-7 | `fan_speed & 0xE0` | `fanSpeed` (`aux.h:1464-1466`) | `0x20` HIGH, `0x40` MEDIUM, `0x60` LOW, `0xA0` AUTO (`aux.h:557-565`) |
| 13 | 5 | 0-4 | timer hours | not decoded | `auxproto.md:917-921` |
| 14 | 6 | 6 | TURBO | `fanTurbo = b & 0x40` (`aux.h:1468-1470`) | `0x40` on (`aux.h:568-574`) |
| 14 | 6 | 7 | MUTE | `fanMute = b & 0x80` (`aux.h:1472-1474`) | `0x80` on (`aux.h:577-583`) |
| 14 | 6 | 0-4 | timer minutes | not decoded | `auxproto.md:939-943` |
| 15 | 7 | 5-7 | mode | `mode = b & 0xE0` (`aux.h:1476-1478`) | `0x00` AUTO, `0x20` COOL, `0x40` DRY, `0x80` HEAT, `0xC0` FAN (`aux.h:501-510`) |
| 15 | 7 | 1 | °F display | `t_unit = b & 0x02` (`aux.h:1480-1482`) | `0x02` Fahrenheit (`aux.h:483-489`) |
| 15 | 7 | 2 | SLEEP | `sleep = b & 0x04` (`aux.h:1484-1486`) | `0x04` on (`aux.h:516-522`) |
| 15 | 7 | 3 | iFeel | **not decoded** | README: iFeel flag. It cannot be set over the dongle link; the AC echoes 0 (`auxproto.md:989-997`). |
| 16,17 | 8,9 | | zero1/zero2 | not used | always 0 |
| 18 | 10 | 5 | POWER | `power = b & 0x20` (`aux.h:1488-1490`) | `0x20` on (`aux.h:437-443`) |
| 18 | 10 | 1 | HEALTH | `health = b & 0x02` (`aux.h:1492-1494`) | `0x02` (`aux.h:456-462`) |
| 18 | 10 | 0 | HEALTH status / SOFT | `health_status = b & 0x01` (`aux.h:1496-1498`) | the AC sets this itself (`aux.h:464-471`, `auxproto.md:1045-1056`) |
| 18 | 10 | 2 | iCLEAN | `clean = b & 0x04` (`aux.h:1500-1502`) | `0x04`; valid with power off (`aux.h:445-452`, `auxproto.md:1032-1035`) |
| 18 | 10 | 6 | TIMER enable | **not decoded** (`AC_TIMER_MASK 0x40` is defined at `aux.h:492` but never used) | `auxproto.md:1025-1026` |
| 19 | 11 | | zero3 | not used | |
| 20 | 12 | 4 | DISPLAY | `display = b & 0x10` (`aux.h:1504-1506`) | `0x10` = on, unless `display_inverted` (section 6) |
| 20 | 12 | 3 | MILDEW / anti-fungus | `mildew = b & 0x08` (`aux.h:1508-1510`) | `0x08` on |
| 21 | 13 | 0-6 | power-limit value | `power_lim_value` (`aux.h:1516-1518`) | percent, binary (`auxproto.md:1101-1105`) |
| 21 | 13 | 7 | power-limit enable | `power_lim_state = 0x80 * bit` (`aux.h:1512-1514`) | |
| 22 | 14 | all | `target_temp_frac_dec` | setpoint += value / 10.0 (`aux.h:1451`) | the AC reports `0x00` or `0x05` (`auxproto.md:1111-1113`) |
| 23,24 | | | CRC | | |

**Setpoint (code):** `T = 8 + (byte10 >> 3) + byte22 / 10.0` (`aux.h:1451`).
The README formula is `8 + (byte10 >> 3) + 0.5 * (byte12 >> 7)` (`auxproto.md:852-855`). The code changed to byte 22.
The README notes that byte 22 starts carrying tenths only after the setpoint has been written once by a 0x06 command
(`auxproto.md:1113`).

### 3.4 Big status, TYPE 0x07 CMD 0x21 (or 0x2C), 34/35 bytes (`aux.h:233-373`, decode `aux.h:1527-1590`)

| pkt byte | body | bits | field | code decode | README |
|----|----|----|----|----|----|
| 8  | 0 | | `byte_01` | | always `0x01` |
| 9  | 1 | | `cmd_answer` | 0x21 and 0x2C are decoded (`aux.h:1527-1528`); other 0x2x codes only log a warning (`aux.h:1602-1604`) | periodic packets use 0x20..0x2F (`auxproto.md:293-307`) |
| 10 | 2 | 5 | `is_inverter` | `_is_inverter` (`aux.h:1539`) | INV (`auxproto.md:381-404`) |
| 10 | 2 | 2 | `is_inverter_periodic` | not used | iPRD |
| 11 | 3 | 0 | `power` | not used by decode | PWR |
| 11 | 3 | 1 | `sleep` | not used | SLP |
| 11 | 3 | 2 | `v_louver` | not used | VL (inverted on Rovex, `auxproto.md:433-434`) |
| 11 | 3 | 3 | `h_louver` | not used | HL |
| 11 | 3 | 4 | `louvers_on` | not used | LON |
| 11 | 3 | 5-7 | `mode` | not used | 000 AUTO/OFF, 001 COOL, 010 DRY, 100 HEAT, 110 FAN (`auxproto.md:418-426`) |
| 12 | 4 | 4 | `needDefrost` | not used (`aux.h:1578-1580`) | NDF |
| 12 | 4 | 5 | `defrostMode` | `defrost` (`aux.h:1581-1583`) | DF |
| 12 | 4 | 7 | `clean` | not used | CL |
| 12 | 4 | 3 | (in `reserv40`) | not used | defrost on some units (`auxproto.md:458-460`) |
| 13 | 5 | 0-2 | `realFanSpeed` | `realFanSpeed` (`aux.h:1568-1570`) | 0 off, 1 mute/clean, 2 low, 4 mid, 6 high, 7 turbo (`aux.h:586-595`, `auxproto.md:479-487`) |
| 14 | 6 | 1-7 | `fanPWM` | not used | fan PWM (`auxproto.md:495-510`) |
| 15 | 7 | | `ambient_temperature_int` | ambient = `b15 - 0x20 + (b31 & 0x0F) / 10.0` (`aux.h:1542`) | Tint |
| 16 | 8 | | `zero3` | not used | |
| 17 | 9 | | `in_temperature_int` | `temp_inbound = b17 - 0x20` (`aux.h:1553`) | To (`auxproto.md:542-570`) |
| 18 | 10 | | `zero4` | not used | |
| 19 | 11 | | `zero5` | not used | 0x00 or 0x64 |
| 20 | 12 | | `outdoor_temperature` | `temp_outdoor = b20 - 0x20` (`aux.h:1548`) | oT; updates every 6-7 h when the AC is off (`auxproto.md:600`) |
| 21 | 13 | | `out_temperature_int` | `temp_outbound = b21 - 0x20` (`aux.h:1558`) | |
| 22 | 14 | all | `compressor_temperature_int` | `temp_compressor = b22 - 0x20` (`aux.h:1563`). Whole byte; bit 7 is not masked. | bits 0-6 = temperature, bit 7 unknown (`auxproto.md:626-639`) |
| 23 | 15 | | `zero9` | not used | |
| 24 | 16 | | `inverter_power` | `inverter_power` (%) (`aux.h:1573-1575`) | 0..100 |
| 25-28 | 17-20 | | zero11..14 | not used | |
| 29 | 21 | | `zero15` | not used | error code: `0x07` while E5 is shown (`auxproto.md:731-763`) |
| 30 | 22 | | `zero16` | not used | |
| 31 | 23 | 0-3 | `ambient_temperature_frac` | used in ambient | Tid |
| 31 | 23 | 5 | `unknown` | not used | Royal Clima 18HNI |
| 32 | 24 | | (no field) | not used | extra `0x00` on newer or Royal Clima units (`auxproto.md:785-786`) |

Temperatures are stored as `int8_t` except ambient, which is a float (`aux.h:703-707`).
Neither file decodes compressor frequency. The only "error code" is the README note on byte 29.

---

## 4. Set-params command, TYPE 0x06 CMD 0x01 (`aux.h:1872-2022`)

### 4.1 Frame
```
BB 00 06 80 00 00 0F 00 | 01 01 b2 b3 b4 b5 b6 b7 00 00 b10 00 b12 b13 b14 | CRChi CRClo
```
LEN = 0x0F; body[0] = 0x01, body[1] = 0x01 (`aux.h:1896-1899`).
body[2..14] use the same layout as small-status packet bytes 10..22 (`auxproto.md:252`, `auxproto.md:279-280`).

### 4.2 Build procedure (exact)
1. `sq_requestDoCommand` waits until `_outPacket` is empty (`aux.h:2158`). It then calls
   `_fillSetCommand(true, ...)`, which zeroes the whole packet buffer (`aux.h:2161`, `aux.h:1879-1880`).
2. The function first calls itself with `cmd = &_current_ac_state` (`aux.h:1883-1884`). Every field of the last
   decoded small status is encoded by the per-field rules below.
   **The raw small-status bytes are not copied.** Bits the decoder does not keep end up 0 in the command:
   - byte 11 bits 0-4
   - byte 12 bits 0-6 (IR minute counter)
   - byte 13 bits 0-4 and byte 14 bits 0-5 (timer h/min)
   - byte 15 bit 3 (iFeel)
   - byte 18 bit 6 (timer enable)
   - bytes 16, 17, 19
3. The requested `cmd` is then applied on top. Fields set to `*_UNTOUCHED (0xFF)` leave the bits from step 2 alone
   (`aux.h:434`, `aux.h:1890`).

   This differs from the official dongle. The README says it takes the received status body, edits byte 18 and
   sends it back (`auxproto.md:1266-1268`).

### 4.3 Per-field encoding (each is read-modify-write on that body byte)
| setting | body idx (pkt byte) | operation | line |
|----|----|----|----|
| setpoint integer | 2 (10) | `b = (b & 0x07) \| (((uint8_t)T - 8) << 3)` | `aux.h:1908` |
| setpoint half | 4 (12) bit 7 | set if `T - (uint8_t)T >= 0.5`, else clear | `aux.h:1911-1918` |
| setpoint tenths | 14 (22) | `((uint8_t)(T*10)) % 10` | `aux.h:1919` |
| setpoint clamp | | clamped to 16..32 and to the visual min/max | `aux.h:896-910`, `aux.h:108-109`, `aux.h:1906` |
| (setpoint is written only if `temp_target_matter`, which the small-status decode sets to true, `aux.h:1454`) | | | `aux.h:1903` |
| power-limit value | 13 (21) bits 0-6 | value clamped to [MIN, MAX] limit | `aux.h:1923-1927`, `aux.h:913-920` |
| power-limit enable | 13 (21) bit 7 | `0x80` / `0x00` | `aux.h:1930-1933` |
| vertical louver | 2 (10) bits 0-2 | value 0..5 or 7 (6 refused at `aux.h:3819`) | `aux.h:1940-1943` |
| horizontal louver | 3 (11) bits 5-7 | `0x00` swing, `0xE0` off (the code always sends 0xE0 for off, `aux.h:546`, `aux.h:3269`, `aux.h:3290`) | `aux.h:1946-1949` |
| fan speed | 5 (13) bits 5-7 | `0x20` / `0x40` / `0x60` / `0xA0` | `aux.h:1952-1955` |
| turbo | 6 (14) bit 6 | `0x40` / `0` | `aux.h:1958-1961` |
| mute | 6 (14) bit 7 | `0x80` / `0` | `aux.h:1964-1967` |
| mode | 7 (15) bits 5-7 | table in 3.3 | `aux.h:1970-1973` |
| °F | 7 (15) bit 1 | `0x02` / `0` | `aux.h:1974-1977` |
| sleep | 7 (15) bit 2 | `0x04` / `0` | `aux.h:1978-1981` |
| power | 10 (18) bit 5 | `0x20` / `0` | `aux.h:1984-1987` |
| clean | 10 (18) bit 2 | `0x04` / `0` | `aux.h:1990-1993` |
| health | 10 (18) bit 1 | `0x02` / `0` | `aux.h:1996-1999` |
| health status | 10 (18) bit 0 | echoed from the last status | `aux.h:2002-2005` |
| display | 12 (20) bit 4 | `0x10` / `0` | `aux.h:2008-2011` |
| mildew | 12 (20) bit 3 | `0x08` / `0` | `aux.h:2014-2017` |
| timer (`timer`, `timer_hours`, `timer_minutes`) | | **never encoded**; the fields exist in the struct (`aux.h:670-672`) and are only reset (`aux.h:1124-1126`) | |
| iFeel | | not supported by the code; not controllable over the dongle link (`auxproto.md:993-997`) | |

4. CRC over 23 bytes, written high byte first (`aux.h:2020-2021`).

The firmware: body[0..1] are `00 01`, as in the factory module's set command (0801c658, builder 0801baac), and
body[2..14] are the last status with the commands applied; no status is read first. Only what a command names changes,
under the rules of 4.4. The factory module's own side effects are not applied: its clearing of sleep, turbo and mute on
another mode and turning the automatic fan speed into low in fan mode (0801c3ce..c444), and its clearing of sleep,
health, turbo and mute on power off.

### 4.4 Interdependencies the code applies (in `control()`, `aux.h:2969-3335`)
| user action | fields set |
|----|----|
| OFF | power = 0x00 (`aux.h:2983-2992`) |
| COOL / HEAT / AUTO (HEAT_COOL) | power = 0x20, mode = 0x20 / 0x80 / 0x00 (`aux.h:2994-3028`) |
| FAN_ONLY | power on, mode 0xC0, sleep off (`aux.h:3030-3041`) |
| DRY | power on, mode 0x40, turbo off, sleep off (`aux.h:3043-3055`) |
| fan AUTO / LOW / MED / HIGH | speed, turbo off, mute off (`aux.h:3071-3101`) |
| custom fan TURBO | turbo on, mute off (`aux.h:3116-3124`) |
| custom fan MUTE | mute on, turbo off (`aux.h:3125-3134`) |
| preset SLEEP | allowed if the mode is COOL/HEAT/DRY/AUTO; sleep on, health off, health_status off (`aux.h:3144-3166`) |
| preset NONE | health off, sleep off, mildew off, clean off (`aux.h:3168-3179`) |
| CLEAN | allowed only when power is off; clean on, mildew off (`aux.h:3189-3202`) |
| HEALTH | allowed only when power is on; health on, turbo/mute/sleep off; fan AUTO in COOL/HEAT/AUTO, MEDIUM in FAN (`aux.h:3204-3234`) |
| ANTIFUNGUS | mildew on, clean off (`aux.h:3236-3253`) |
| swing OFF | h = 0xE0; v = 7 if v was 0, else the existing v is kept (`aux.h:3267-3280`) |
| swing BOTH | h = 0x00, v = 0 (`aux.h:3282-3287`) |
| swing VERTICAL | h = 0xE0, v = 0 (`aux.h:3289-3294`) |
| swing HORIZONTAL | h = 0x00; v = 7 if v was 0, else kept (`aux.h:3296-3306`) |
| target temperature | ignored when the mode is FAN (`aux.h:3311-3320`) |
| power limit | inverter units only (`aux.h:3649-3653`, `aux.h:3694-3698`) |

### 4.5 Command sequence and AC reply (`aux.h:3470-3516`, `aux.h:2175-2215`)
1. `06/11` request → AC replies with `07/11` small status (refreshes `_current_ac_state`).
2. `06/01` command (built from that state plus the changes).
3. The AC sends the ack `BB 00 07 00 00 00 04 00 01 01 <CRChi> <CRClo> <crc>`. body[2] and body[3] must equal the
   two CRC bytes of the command, in wire order (`aux.h:2196-2197`, `auxproto.md:1162-1170`).
   Example: command CRC `94 FD` → ack `BB 00 07 00 00 00 04 00 01 01 94 FD A4 00` (`auxproto.md:1127-1140`; CRC
   checked).
4. `06/11` request → `07/11` status to confirm.

Each reply must come within 580 ms of its step starting, or the sequence is aborted.

The firmware (2.2a; 0801c658):
1. A queued command starts when a ping has arrived, the last status is fresh (2.5) and fewer than 14 frames are
   queued; else after 12 s (three periods of a longer `poll_ms`) it is dropped and counted as failed.
2. The set frame is built from that status, appended to the queue and sent up to 3 times. Commands given meanwhile wait
   for the next one. The `poll_ms` timer starts again.
3. An acknowledge `01 0x` with the frame's CRC removes it. With another CRC the frame stays and is sent again (the
   factory module takes any acknowledge as done). Either way `10 01` is queued and the timer starts again (0801ccac..c6).
4. The next `01 1x` status confirms the command. If `10 01` is given up, or nothing comes in 12 s, it has failed.
   After any failed command (also a set given up after its last transmission) the unit may have applied the set, so
   `10 01` is queued at once and no further set is built until a `01 1x` status arrives (ours).
A link expiry, a bridge pause, listen-only or a stopped engine removes the set frame from the queue.

---

## 5. Other packet types

| packet | bytes | code handling |
|----|----|----|
| 0x07 CMD 0x2C (periodic) | same layout as the big status | decoded as big status (`aux.h:1528`) |
| 0x07 CMD 0x20..0x2F except 0x2C | same layout as the big status (`auxproto.md:293-307`) | logged as unknown, ignored (`aux.h:1602-1604`) |
| 0x07 CMD 0x01 (ack) arriving outside a sequence | | ignored (`aux.h:1592-1600`); the firmware queues `10 01` after it (2.2a) |
| 0x07 CMD 0x1x, 0x2x, 0x0x in the firmware | | `01 1x` with 15 body bytes is the small status, `01 2x` with 24 or 25 the big one, `01 0x` with 4 the acknowledge (the factory module goes by body[1]>>4, 0801cc00) |
| 0x06 from the AC | | warning, dropped (`aux.h:1415-1423`) |
| 0x09 init, AC→dongle | `BB 00 09 00 00 00 01 00 02 38 FF` | ignored by `aux.h` (`aux.h:1610`); the firmware answers it (2.2a) |
| 0x09 reply, dongle→AC | `BB 00 09 80 01 00 00 00 3A 7F` (`auxproto.md:1204-1216`) | `aux.h` never sends it; the firmware as the factory module (2.2a) |
| 0x0B, dongle→AC | `auxproto.md:1224-1256` writes `NN 00`; the factory module and the firmware `00 NN` (2.2a) | `aux.h` never sends it, and the README sees no reaction of the AC (`auxproto.md:1227`) |
| 0x0A, both ways | not sent | not in `aux.h`; ignored by the firmware, as by the factory module |
| 0x06 CMD 0x10, 0x20 | the queries of 2.2a | not in `aux.h` |
| display toggle | an ordinary 0x06/0x01 command with only `display` set (`aux.h:2261-2282`) | |
| vertical louver position | an ordinary 0x06/0x01 command with only `louver_v` set (`aux.h:3808-3832`) | |
| power on/off | an ordinary 0x06/0x01 command (`aux.h:3519-3540`) | |
| raw test packet | `sendTestPacket()`: forces `0xBB`, caps LEN at 25, computes CRC; no reply check (`aux.h:3565-3637`) | |
| timer | there is no timer command in the code | |

---

## 6. Model quirks and settings flags

| flag / quirk | effect | line |
|----|----|----|
| `display_inverted` (default false) | when true, display ON sends bit = 0, and the sensor shows `(display == 0x10) XOR inverted`. Needed for Rovex. | `aux.h:824-827`, `aux.h:3543-3558`, `aux.h:2934`, `auxproto.md:1074-1076` |
| `optimistic` (default true) | publishes the requested state at once, before the AC confirms | `aux.h:829-831`, `aux.h:3325-3328` |
| `show_action` (default true) | action is estimated from inverter power, real fan speed and ambient-inbound temperature | `aux.h:822`, `aux.h:2534-2649`, `aux.h:3925-3928` |
| `_is_inverter` | taken from big-status byte 10 bit 5; enables power limiting | `aux.h:1539`, `aux.h:3649` |
| horizontal louver off | `0x20` (AUX) and `0xE0` (Rovex / Royal Clima) are both read as off; the code sends `0xE0` | `aux.h:2427-2435`, `aux.h:545-546` |
| Royal Clima big status | LEN `0x19`, 35-byte frame | `aux.h:2127`, `aux.h:158-161` |
| Rovex big-status VL bit | inverted (informational; the code does not use it) | `auxproto.md:434` |
| defrost bit | the code uses only bit 5; some units use bit 3 or bit 4 | `aux.h:1578-1581`, `auxproto.md:456-460` |
| MUTE | accepted only in FAN mode on Rovex | `aux.h:576`, `aux.h:3127-3129` |
| TURBO | works only in COOL and HEAT | `aux.h:567` |
| packet timeout setter bug | a value above MAX is set to **MIN**, not MAX | `aux.h:3862-3863` |
| temperature range | 16..32 °C in 0.5 °C steps | `aux.h:108-111` |
| `_has_connection` | never resets once true | `aux.h:1379`, `aux.h:2373` |
| PRESETS_SAVING | per-mode settings memory; compiled out by default (`//#define`) | `aux.h:26`, `aux.h:679-696` |

---

## 7. Test vectors (decoded with the code's formulas only)

### 7.1 Captured big status (35 bytes)
`BB 00 07 00 00 00 19 00 01 21 E0 39 00 02 54 36 36 36 36 64 28 28 2B 39 00 00 AB 2D 00 00 00 03 00 84 3F`

Header and integrity:
- **CRC is valid.** The computed value is `84 3F` and matches the frame (script in 1.4).
- LEN `0x19` = 25, so the frame is 8 + 25 + 2 = 35 bytes. The code accepts it: LEN 0x19 is allowed
  (`aux.h:2127`) and 35 bytes fills the buffer exactly (`aux.h:161`).
- This unit uses the 25-byte big-status body, the Royal Clima / "byte 32" variant.

| pkt byte | hex | field | value by the code's formula |
|----|----|----|----|
| 0-7 | `BB 00 07 00 00 00 19 00` | header | type 0x07 (info), wifi 0x00 (from the AC), LEN 25 |
| 8 | 01 | byte_01 | 0x01 |
| 9 | 21 | cmd_answer | 0x21 → big-status branch (`aux.h:1527`) |
| 10 | E0 | bit 5 `is_inverter` = 1; bit 2 periodic = 0 | **inverter = true** (`aux.h:1539`); README: `0xE0` = inverter, reply to a request (`auxproto.md:403`) |
| 11 | 39 = 0011 1001 | power = 1, sleep = 0, v_louver = 0, h_louver = 1, louvers_on = 1, mode = 001 | none of this is used by the code. README table: `001x xxx1` = COOL, power on (`auxproto.md:422`) |
| 12 | 00 | defrostMode (bit 5) = 0, needDefrost = 0, clean = 0 | **defrost = false** (`aux.h:1581`) |
| 13 | 02 | realFanSpeed = 2 | **AC_REAL_FAN_LOW** (`aux.h:590`) |
| 14 | 54 | fanPWM = 0x54 >> 1 = 42; bit 0 = 0 | not used by the code |
| 15 | 36 | ambient int | 0x36 - 0x20 = 22 |
| 16 | 36 | zero3 | not used |
| 17 | 36 | in_temperature | **temp_inbound = 22 °C** |
| 18 | 36 | zero4 | not used |
| 19 | 64 | zero5 | not used (0x64, as on "many others", `auxproto.md:588`) |
| 20 | 28 | outdoor | **temp_outdoor = 0x28 - 0x20 = 8 °C** |
| 21 | 28 | out_temperature | **temp_outbound = 8 °C** |
| 22 | 2B | compressor | **temp_compressor = 0x2B - 0x20 = 11 °C** (bit 7 = 0) |
| 23 | 39 | zero9 | not used (0x39, same as Energolux SASxxBN1, `auxproto.md:651`) |
| 24 | 00 | inverter_power | **0 %** |
| 25 | 00 | zero11 | |
| 26 | AB | zero12 | not used |
| 27 | 2D | zero13 | not used |
| 28 | 00 | zero14 | |
| 29 | 00 | zero15 | README error byte = 0 (no error) |
| 30 | 00 | zero16 | |
| 31 | 03 | ambient frac (bits 0-3) = 3; bit 5 = 0 | |
| 32 | 00 | extra byte | not used |
| 33-34 | 84 3F | CRC | valid |

**Ambient = 0x36 - 0x20 + 3/10 = 22.3 °C** (`aux.h:1542`).
`stateChanged()` (`aux.h:2534-2566`) takes the inverter branch with inverter_power == 0. The fan is LOW, not OFF,
so the action is not OFF. delta = ambient - inbound = 22.3 - 22 = 0.3 is assigned to an `int16_t`, which gives 0
(`aux.h:2548`). The DRYING test needs delta > 0, so it fails. The fan is neither MUTE nor OFF, so
**action = FAN** (`aux.h:2563`).

### 7.2 Truncated small status (12 of 25 bytes)
`BB 00 07 00 00 00 0F 00 01 11 8F 00`

- Header: type 0x07, wifi 0x00, LEN 0x0F, so the full frame would be 8 + 15 + 2 = 25 bytes.
- **The code would not decode this frame.** RECEIVING waits for `bytesLoaded == 25` (`aux.h:1321`). After
  `_packet_timeout` it logs "packet timed out" and discards it (`aux.h:1332-1338`). No CRC can be checked.
- If the formulas are applied to the bytes that did arrive:

| pkt byte | hex | field | value |
|----|----|----|----|
| 8 | 01 | byte_01 | 0x01 |
| 9 | 11 | cmd_answer | small status |
| 10 | 8F = 1000 1111 | v_louver = bits 0-2 = 7; target_temp_int = 0x8F >> 3 = 17 | **louver_v = 7 = AC_LOUVERV_OFF (stopped)** (`aux.h:535`); **setpoint integer = 8 + 17 = 25**. The tenths come from byte 22 (`aux.h:1451`), which did not arrive, so the setpoint is 25.0 + byte22/10, and byte 22 is unknown. |
| 11 | 00 | h_louver & 0xE0 = 0x00 | **louver_h = 0x00 = swing left-right** (`aux.h:544`) |
| 12-24 | missing | fan, turbo/mute, mode, power, health, clean, display, mildew, power limit, setpoint tenths, CRC | unknown |

Swing mode as the code would publish it: h is swinging, so the result is SWING_HORIZONTAL, but only if power is on
(`aux.h:2839-2851`). Power is in byte 18, which did not arrive, so this cannot be stated.
