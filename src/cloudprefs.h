// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cloudprefs.h - the stored record of the cloud link. It is not in Config (config.h): it has two sectors of its own at
// 0x3F9000 and 0x3FA000 (hal/store.h), written in turn, the higher generation in force. It is written only when it
// changes and erased by a factory reset. The login name is not in it: it is the random id of the block behind the link
// part (CloudIdent) for a secret made under that id, else the name cloud_id.h derives from the chip.
#pragma once
#include <cstddef>
#include <cstdint>

enum : uint8_t {
  CLOUD_F_SECRET = 1,       // secret holds the MQTT password of the link
  CLOUD_F_PENDING = 2,      // pending holds a secret the server has not yet accepted
  CLOUD_F_LINKED = 4,       // the server has bound this dongle to an account
  CLOUD_F_OWN = 8,          // a server entered on this dongle; else the public one of the build
  CLOUD_F_NETCHANGED = 16,  // the link was ended because the Wi-Fi network name changed
  CLOUD_F_TOKEN = 32,       // link holds the token of a pasted link line that still waits for the server's answer
  CLOUD_F_NEXT = 64,        // that line names another server than the record's: link holds it and its new secret
};
// Of CloudLinking::flags.
enum : uint8_t {
  CLOUD_L_OWN = 1,  // the other server is one of one's own; else the public one of the build
};
// What a pasted link line adds while the dongle waits for the server's answer. In flash it stands behind the record's
// 400 bytes, which are laid out as before: a record written by earlier firmware has erased flash here and reads as
// empty, and earlier firmware reads the record of a newer copy unchanged. It has a check sum of its own. In RAM it is
// apart from the record, held only while a line is taken or asked about.
struct CloudLinking {
  uint8_t token[16];
  uint8_t flags;                   // CLOUD_L_*
  uint8_t keyLen[2];               // of the other server (CLOUD_F_NEXT), as in CloudRecord
  uint8_t zero;
  uint16_t brokerPort, enrolPort;  // zero with the public server
  char server[65];
  uint8_t key[2][91];
  uint8_t secret[32];              // the new secret for the other server
  uint8_t pad;
  uint32_t crc;                    // of the bytes before it
};
static_assert(sizeof(CloudLinking) == 308, "what a link line adds to the stored record");
const uint8_t CLOUD_VERSION = 1;

struct CloudRecord {
  char magic[4];  // "MSBC"
  uint8_t version, flags;
  uint16_t brokerPort, enrolPort;  // of an own server; zero with the public one
  char server[65];                 // its name
  uint8_t keyLen[2];               // its public key and spare; keyLen[1] is 0 without a spare
  uint8_t key[2][91];
  uint8_t secret[32], pending[32];
  char account[33];  // the user name of the linked account
  char ssid[33];     // the Wi-Fi network name of the settings both secrets belong to
  uint8_t zero[3];
  uint32_t generation, crc;  // crc covers the bytes before it
};
static_assert(sizeof(CloudRecord) == 400, "the stored cloud record");

// The random login name, behind the link part: at byte 708 of a copy. Earlier firmware reads nothing there, and a copy
// it writes has erased flash here. It says which secrets were made under the id, by a check value of each: a secret
// logs in under the id exactly when its value is here, else under the MAC name. So no path that drops or moves a secret
// has to change the block. Three places: the record's secret, its pending one and that of a line for another server.
const size_t CLOUD_ID_BYTES = 16;
struct CloudIdent {
  char magic[4];  // "MSBI"; all zero: no block. With an all zero id the block says that the name was dropped.
  uint8_t id[CLOUD_ID_BYTES];
  uint32_t check[3];  // 0: empty
  uint32_t crc;       // of the bytes before it
};
static_assert(sizeof(CloudIdent) == 36, "the stored login name");
static_assert(sizeof(CloudRecord) + sizeof(CloudLinking) == 708, "where the stored login name stands");
// ident holds a login name: a block with an id. One that says the name was dropped holds none.
bool cloudIdentPresent(const CloudIdent &ident);
// Makes ident a block with the given id and no secret.
void cloudIdentMake(CloudIdent &ident, const uint8_t id[CLOUD_ID_BYTES]);
// The secret was made under ident's id.
bool cloudIdentOwns(const CloudIdent &ident, const uint8_t secret[32]);
// Enters made, a secret newly generated under the id. Of the values held before, those of the record's secret and
// pending secret (as r's flags name them) and of the secret of the line l for another server stay.
void cloudIdentAdd(CloudIdent &ident, const CloudRecord &r, const CloudLinking *l, const uint8_t made[32]);

enum CloudStored {
  CLOUD_BLANK,  // neither copy holds a record: the public server
  CLOUD_VALID,
  CLOUD_BAD     // a record is there and none can be used (damaged, unknown version, unreadable): no server
};

// The copy in force into r. With CLOUD_BLANK and CLOUD_BAD r is a new record: no server of its own, no secret. A link
// part whose check sum does not fit (as of a record written by earlier firmware) is read as empty: CLOUD_F_TOKEN and
// CLOUD_F_NEXT are then clear. link, where given, takes the link part, all zero without CLOUD_F_TOKEN. ident, where
// given, takes the login name block: that of the copy in force, else that of the other copy where that one is valid
// (earlier firmware has saved once since), else all zero. A block whose magic or check sum does not fit is not there.
CloudStored cloudPrefsLoad(CloudRecord &r, CloudLinking *link = nullptr, CloudIdent *ident = nullptr);
// Writes r and its link part over the copy not in force, with the next generation, and marks the record as belonging to
// these settings (onlineprefs.h, bit 32). With CLOUD_F_TOKEN the link part is *link (its crc is set here), or, without
// link, the stored one; where there is none to take, CLOUD_F_TOKEN and CLOUD_F_NEXT are cleared in r. False if the chip
// is refused, an update is being written, writes are stopped or the flash does not take it. The login name block is
// *ident (its crc is set here; all zero: none is written) or, without ident, the one cloudPrefsLoad() would give.
bool cloudPrefsSave(CloudRecord &r, CloudLinking *link = nullptr, CloudIdent *ident = nullptr);
// Erases both copies. False if one may still hold a record.
bool cloudPrefsErase();
void cloudPrefsStop();   // no save until the next boot or cloudPrefsAllow()
void cloudPrefsAllow();
// Once at boot: a record that does not belong to these settings (bit 32 missing, as after a save or a factory reset of
// older firmware) loses its secrets, account and linked flag; an own server stays named, a public record is erased.
void cloudPrefsBoot();
// Drops the secrets, the account, the linked flag, the network name and a waiting link line of r; the server choice
// stays.
void cloudForgetSecrets(CloudRecord &r);
// The link ends when the stored Wi-Fi network name (cfg.wifi_ssid, all 33 bytes) is not the one the record's secrets
// belong to. True on such a difference: the record is then written twice without secrets and r is that record. Where a
// write fails r stays as it was, so that the next call tries again; the caller must not connect either way.
bool cloudCheckNetwork(CloudRecord &r);
