// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// cloud.cpp - see cloud.h. State machine, topics, commands, pause and resume (design 5.2, 5.3, 7.2 to 7.6). A dongle
// is linked by one pasted line from the website, which carries the server, its ports and keys and a one-time token.
// While the link runs it holds one heap block (Link) with the record, the TLS session and the MQTT client; what has to
// outlive a pause is the 20 byte struct Survivor. The token of a waiting link line is stored behind the record, in
// flash, so that a restart goes on linking; it is in RAM only while a line is taken or asked about. Every action of the settings page drops the link first and works on
// the record in flash, so that the block never has to be kept in step with it.
#include <Arduino.h>
#include <Client.h>
#include <PubSubClient.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <memory>
#include <new>
#include "cloud.h"
#include "api_core.h"
#include "apidoc.h"
#include "bridge.h"
#include "cloud_enrol.h"
#include "cloud_id.h"
#include "cloud_public.h"
#include "cloudprefs.h"
#include "config.h"
#include "diag.h"
#include "mqtt.h"
#include "online.h"
#include "onlineprefs.h"
#include "safemode.h"
#include "web.h"
#include "hal/cloudtls.h"
#include "hal/rng.h"
#include "hal/sys.h"
#include "hal/wifi.h"
#include "hal/esp8266/tls_budget.h"
#include "proto/registry.h"

namespace {
// ---------------------------------------------------------------- what outlives a pause
enum : uint8_t {
  F_ON = 1,         // the link is switched on (bit 16 of onlineprefs.h)
  F_LINKING = 2,    // a pasted link line waits for the server's answer
  F_CRASH = 4,      // this boot followed a crash: no attempt for its first 10 minutes
  F_REMOVED = 8,    // the server has removed the dongle: no attempt until a new link line
  F_STOPPED = 16,   // a factory reset runs: nothing more until the restart
  F_PAUSED = 32,    // for an update check or an install
  F_SPARE = 64,     // the next attempt takes the spare key
  F_REFUSED = 128,  // the server has refused the login three times in a row
};
// Why the last attempt did not end in a connection.
enum : uint8_t { ST_CONNECTING, ST_UNREACHABLE, ST_HANDSHAKE, ST_NO_FRAGMENT, ST_NO_MEMORY };
// How the last link line ended without a link; shown until the next action of the settings page.
enum : uint8_t { END_NONE, END_REFUSED, END_BUSY, END_RAN_OUT };

struct Survivor {
  uint8_t flags;
  uint8_t fails;     // attempts without success in a row
  uint8_t refusals;  // "bad credentials" or "not authorised" in a row
  uint8_t state;     // ST_*
  uint8_t ended;     // END_*
  uint16_t writes;   // configWriteCount() at the last look at the network name
  int16_t tlsError;  // the number of the last failed handshake (cloudtls.h)
  uint32_t linkEnd;  // millis() at which a waiting link line is given up
  uint32_t nextAt;   // millis() before which no attempt is made
};
static_assert(sizeof(Survivor) == 20, "what outlives a pause");
Survivor s;

// A link line waits this long from the paste (from the boot, after a restart); the server's token lives as long from
// its own making, so the server has said "expired" by then at the latest.
const uint32_t LINK_MS = 30UL * 60 * 1000;
const uint32_t CRASH_MS = 10UL * 60 * 1000;
const uint32_t STABLE_MS = 60000;  // a connection that lasted this long starts the backoff anew
const size_t CMD_MAX = 384;        // a down/ message

// ---------------------------------------------------------------- the module block
enum : uint8_t { SEND_HELLO = 1, SEND_CAPS = 2, SEND_STATE = 4 };

struct Link {
  CloudRecord rec;
  alignas(2) uint8_t session[hal::cloudtls::SESSION_BYTES];
  PubSubClient *mq;
  alignas(PubSubClient) uint8_t mqSpace[sizeof(PubSubClient)];
  uint32_t connectedAt, watchUntil, stateBuilt, stateSent, stateCrc, refillAt;
  const char *inTopic;  // the message PubSubClient::loop() took, in its buffer until the next publish
  const uint8_t *inData;
  uint32_t inLength;
  uint8_t send, tokens;
  bool watched;
  char name[33];  // the login name of the held connection
};
#ifdef ARDUINO_ARCH_ESP8266
// tls_budget.h counts CLOUD_MODULE for this block and its header.
static_assert(sizeof(Link) + 8 <= tlsbudget::CLOUD_MODULE, "the link's block: tls_budget.h");
#endif
Link *m = nullptr;

void dropClient() {
  if (!m || !m->mq) return;
  m->mq->~PubSubClient();
  m->mq = nullptr;
}

// Connection and block are gone; nothing is said to the server, which then publishes the will.
void drop() {
  dropClient();
  hal::cloudtls::abort();
  delete m;
  m = nullptr;
}

bool makeLink() {
  if (m) return true;
  m = new (std::nothrow) Link();
  return m != nullptr;
}

// ---------------------------------------------------------------- the server
struct CloudEndpoint {
  char name[CLOUD_NAME_MAX + 1];
  uint16_t broker, enrol;
  const uint8_t *key, *spare;  // DER, in flash or in the record
  size_t keyLen, spareLen;
};

// The server a record or a waiting link line names. With "own server" clear the public server's values are read from
// the build, so that a later release's name or spare reaches the dongle.
void endpoint(bool own, const char *name, uint16_t broker, uint16_t enrol, const uint8_t (*key)[CLOUD_KEY_DER],
              const uint8_t *keyLen, CloudEndpoint &out) {
  memset(&out, 0, sizeof(out));
  if (own) {
    memcpy(out.name, name, sizeof(out.name) - 1);
    out.broker = broker;
    out.enrol = enrol;
    out.key = key[0];
    out.keyLen = keyLen[0];
    out.spare = key[1];
    out.spareLen = keyLen[1];
    return;
  }
  strncpy_P(out.name, CLOUD_PUBLIC_NAME, sizeof(out.name) - 1);
  out.broker = CLOUD_PUBLIC_BROKER_PORT;
  out.enrol = CLOUD_PUBLIC_ENROL_PORT;
  out.key = CLOUD_PUBLIC_KEY;
  out.keyLen = sizeof(CLOUD_PUBLIC_KEY);
  out.spare = CLOUD_PUBLIC_SPARE;
  out.spareLen = sizeof(CLOUD_PUBLIC_SPARE);
}

// The server of the link the record holds.
void serverOf(const CloudRecord &r, CloudEndpoint &out) {
  endpoint(r.flags & CLOUD_F_OWN, r.server, r.brokerPort, r.enrolPort, r.key, r.keyLen, out);
}

// The server the next connection goes to: the other server of a waiting link line l, else the record's.
void targetOf(const CloudRecord &r, const CloudLinking *l_, CloudEndpoint &out) {
  if (!(r.flags & CLOUD_F_NEXT) || !l_) return serverOf(r, out);
  const CloudLinking &l = *l_;
  endpoint(l.flags & CLOUD_L_OWN, l.server, l.brokerPort, l.enrolPort, l.key, l.keyLen, out);
}

// A line names the build's public server when its name and both ports are the build's and its main key is one of the
// build's two (after a key change the server's line carries the former spare as its main key).
bool isPublic(const CloudServer &line) {
  CloudEndpoint p;
  endpoint(false, nullptr, 0, 0, nullptr, nullptr, p);
  uint8_t main_[CLOUD_KEY_DER], spare[CLOUD_KEY_DER];
  memcpy_P(main_, p.key, sizeof(main_));
  memcpy_P(spare, p.spare, sizeof(spare));
  return !strcasecmp(line.name, p.name) && line.brokerPort == p.broker && line.enrolPort == p.enrol &&
         (!memcmp(line.key[0], main_, sizeof(main_)) || !memcmp(line.key[0], spare, sizeof(spare)));
}

// The line names the server of these stored values.
bool namesServer(const CloudServer &line, bool own, const char *name, uint16_t broker, uint16_t enrol,
                 const uint8_t *keyLen, const uint8_t (*key)[CLOUD_KEY_DER]) {
  if (isPublic(line)) return !own;
  return own && !memcmp(name, line.name, sizeof(line.name)) && broker == line.brokerPort && enrol == line.enrolPort &&
         !memcmp(keyLen, line.keyLen, sizeof(line.keyLen)) && !memcmp(key, line.key, sizeof(line.key));
}

// The line names the server of the record.
bool sameServer(const CloudRecord &r, const CloudServer &line) {
  return namesServer(line, r.flags & CLOUD_F_OWN, r.server, r.brokerPort, r.enrolPort, r.keyLen, r.key);
}

bool loginName(char out[33]) {
  uint8_t mac[6];
  if (!hal::sys::factoryMac(mac)) return false;
  cloudLoginName(mac, out);
  return true;
}

// The login name that goes with a secret: the random id where the secret was made under it, else the MAC name.
bool nameFor(const CloudIdent &ident, const uint8_t secret[32], char out[33]) {
  if (!cloudIdentOwns(ident, secret)) return loginName(out);
  cloudHex(ident.id, CLOUD_ID_BYTES, out);
  return true;
}

// The next attempt, in ms from now.
void retryIn(uint32_t ms) { s.nextAt = millis() + ms; }

// A connection or an attempt has failed: 5, 10, 20 ... 900 s, an hour after 10 failures, and up to 15 s at random.
void failed(uint8_t state) {
  s.state = state;
  if (s.fails < 255) s.fails++;
  uint32_t seconds = 3600;
  if (s.fails < 10) {
    seconds = 5UL << (s.fails - 1);
    if (seconds > 900) seconds = 900;
  }
  retryIn(seconds * 1000 + hal::rng::next() % 15001);
}

// The held connection ended. The TLS session is kept in the block.
void lost() {
  if (millis() - m->connectedAt >= STABLE_MS) s.fails = 0;
  dropClient();
  hal::cloudtls::close();
  failed(ST_CONNECTING);
}

// The stored network name is not the record's: the link ends (design 7.2). The last gate before every connect.
bool networkChanged(CloudRecord &r) {
  if (gBootMode != BOOT_NORMAL || !cloudCheckNetwork(r)) return false;
  s.flags &= ~(F_LINKING | F_REMOVED | F_REFUSED);
  return true;
}

void checkNetwork() {
  if (gBootMode != BOOT_NORMAL) return;
  std::unique_ptr<CloudRecord> r(new (std::nothrow) CloudRecord);
  if (!r || cloudPrefsLoad(*r) != CLOUD_VALID) return;
  if (networkChanged(*r)) drop();
}

// ---------------------------------------------------------------- publishing
bool publish(const char *kind, const char *data, size_t n) {
  char topic[64];
  if (!m || !m->mq) return false;
  snprintf(topic, sizeof(topic), "msb/d/%s/up/%s", m->name, kind);
  diagFeed();
  const bool sent = m->mq->beginPublish(topic, n, false) &&
                    m->mq->write(reinterpret_cast<const uint8_t *>(data), n) == n && m->mq->endPublish();
  diagFeed();
  return sent;
}

bool publish(const char *kind, const std::string &text) { return publish(kind, text.data(), text.size()); }

// up/online "1". Retained where the broker took the retained will, so that a server that connects later learns of the
// dongle; the only retained message the dongle sends.
bool publishOnline(bool retained) {
  char topic[64];
  if (!m || !m->mq) return false;
  snprintf(topic, sizeof(topic), "msb/d/%s/up/online", m->name);
  diagFeed();
  const bool sent = m->mq->beginPublish(topic, 1, retained) &&
                    m->mq->write(reinterpret_cast<const uint8_t *>("1"), 1) == 1 && m->mq->endPublish();
  diagFeed();
  return sent;
}

bool room(uint32_t free, uint32_t block) {
  return hal::sys::freeHeap() >= free && hal::sys::maxFreeBlock() >= block;
}

bool sendHello() {
  char name[33];
  snprintf(name, sizeof(name), "%.32s", cfg.hostname);
  return publish("hello", "{\"proto\":1,\"fw\":\"" FW_VERSION "\",\"name\":\"" + apiEscape(name) + "\"}");
}

// At most one document a pass; one that has no room is sent on a later pass. "caps" needs the larger block and does not
// hold back "state" while it waits.
bool sendDue() {
  const uint32_t now = millis();
  if (m->send & SEND_HELLO) {
    if (!sendHello()) return false;
    m->send &= ~SEND_HELLO;
    return true;
  }
  if ((m->send & SEND_CAPS) && room(tlsbudget::MARGIN + tlsbudget::CLOUD_DOC, 3584)) {
    if (!publish("caps", apiCapabilities())) return false;
    m->send &= ~SEND_CAPS;
    return true;
  }
  if (m->watched && static_cast<int32_t>(now - m->watchUntil) >= 0) m->watched = false;
  const bool asked = m->send & SEND_STATE;
  if (!asked && now - m->stateBuilt < (m->watched ? 2000UL : 60000UL)) return true;
  if (!room(tlsbudget::MARGIN + tlsbudget::CLOUD_DOC, 2048)) return true;
  const String state = climateJson();
  m->stateBuilt = now;
  const uint32_t crc = configCrcBytes(reinterpret_cast<const uint8_t *>(state.c_str()), state.length());
  if (!asked && crc == m->stateCrc && now - m->stateSent < 60000UL) return true;
  if (!publish("state", state.c_str(), state.length())) return false;
  m->send &= ~SEND_STATE;
  m->stateCrc = crc;
  m->stateSent = now;
  return true;
}

// ---------------------------------------------------------------- messages from the server
// A command: the fields of POST /api/v1/command and ref. It goes the way of the web route (apiRunCommand).
bool command(std::vector<JsonField> &fields) {
  std::string ref;
  for (size_t i = 0; i < fields.size(); i++) {
    if (fields[i].key != "ref") continue;
    ref = fields[i].value;
    fields.erase(fields.begin() + i);
    break;
  }
  if (ref.empty() || ref.size() > 32) return true;
  for (const char c : ref)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return true;
  // One command a second, with a burst of 5.
  const uint32_t earned = (millis() - m->refillAt) / 1000;
  if (earned) {
    m->tokens = earned >= static_cast<uint32_t>(5 - m->tokens) ? 5 : m->tokens + earned;
    m->refillAt += earned * 1000;
  }
  std::string result = "{\"ref\":\"" + ref + "\",\"status\":";
  if (!m->tokens) return publish("result", result + "429,\"error\":\"too many commands\"}");
  if (m->tokens == 5) m->refillAt = millis();
  m->tokens--;
  std::string body;
  const int status = apiRunCommand(fields, body);
  std::vector<JsonField> answer;
  std::string why;
  apiParseObject(body.c_str(), answer, why);
  result += std::to_string(status);
  for (const JsonField &f : answer) {
    if (f.key == "seq") result += ",\"seq\":" + f.value;
    else if (f.key == "error" || f.key == "applied") result += ",\"" + f.key + "\":\"" + apiEscape(f.value) + "\"";
  }
  return publish("result", result + "}");
}

// down/link: the account the dongle is linked to; an empty name: the server has removed it.
void linkedTo(const std::string &account) {
  CloudRecord &r = m->rec;
  if (account.empty()) {
    cloudForgetSecrets(r);
    cloudPrefsSave(r);
    s.flags |= F_REMOVED;
    drop();
    return;
  }
  if (account.size() > 32) return;
  if ((r.flags & CLOUD_F_LINKED) && account == r.account) return;
  r.flags |= CLOUD_F_LINKED;
  memset(r.account, 0, sizeof(r.account));
  memcpy(r.account, account.data(), account.size());
  cloudPrefsSave(r);
}

// The message the MQTT client took. Unknown topics and fields are ignored.
bool handle() {
  const char *topic = m->inTopic;
  m->inTopic = nullptr;
  char mine[48];
  snprintf(mine, sizeof(mine), "msb/d/%s/down/", m->name);
  if (strncmp(topic, mine, strlen(mine)) || m->inLength > CMD_MAX) return true;
  const std::string kind = topic + strlen(mine);
  if (kind == "hello") {
    m->send |= SEND_HELLO | SEND_CAPS | SEND_STATE;
    return true;
  }
  if (kind != "link" && kind != "watch" && kind != "cmd") return true;
  if (kind == "cmd" && !room(tlsbudget::MARGIN + tlsbudget::CLOUD_CMD, 512)) return true;
  // A copy: publishing writes over the client's buffer.
  const std::string text(reinterpret_cast<const char *>(m->inData), m->inLength);
  std::vector<JsonField> fields;
  std::string why;
  if (!apiParseObject(text.c_str(), fields, why, API_MAX_FIELDS + 1)) return true;
  if (kind == "cmd") return command(fields);
  for (const JsonField &f : fields) {
    if (kind == "link" && f.key == "account" && f.type == J_STRING) {
      linkedTo(f.value);
      return true;
    }
    if (kind == "watch" && f.key == "watch" && f.type == J_NUMBER) {
      long seconds = strtol(f.value.c_str(), nullptr, 10);
      if (seconds < 0) seconds = 0;
      if (seconds > 120) seconds = 120;
      m->watched = seconds != 0;
      m->watchUntil = millis() + seconds * 1000;
      return true;
    }
  }
  return true;
}

void onMessage(char *topic, uint8_t *data, unsigned int length) {
  if (!m) return;
  m->inTopic = topic;
  m->inData = data;
  m->inLength = length;
}

// ---------------------------------------------------------------- connecting
// The TLS connection to port of server, with the key that is due. On failure why is ST_HANDSHAKE, with the number in
// s.tlsError, where the TCP connection had opened, ST_NO_MEMORY where memory for the connection was refused (-1000,
// which is found before the server is asked for), else ST_UNREACHABLE.
Client *openTls(const CloudEndpoint &server, uint16_t port, uint8_t *session, uint8_t &why) {
  const bool spare = (s.flags & F_SPARE) && server.spareLen;
  bool handshake = false;
  int error = 0;
  diagFeed();
  Client *c = hal::cloudtls::open(server.name, port, spare ? server.spare : server.key,
                                  spare ? server.spareLen : server.keyLen, session, &handshake, &error);
  diagFeed();
  why = error == -1000 ? ST_NO_MEMORY : handshake ? ST_HANDSHAKE : ST_UNREACHABLE;
  if (!c && why == ST_HANDSHAKE) s.tlsError = static_cast<int16_t>(error);
  // A failure the library names may be the key: the other one is tried next.
  if (!c && handshake && error > 0) s.flags ^= F_SPARE;
  return c;
}

// The login was refused (MQTT states 4 and 5).
void refused(bool pending) {
  CloudRecord &r = m->rec;
  if (pending) {
    // The server did not take the new secret: the old one, where there is one, is used again.
    r.flags &= ~CLOUD_F_PENDING;
    memset(r.pending, 0, sizeof(r.pending));
    cloudPrefsSave(r);
    retryIn(2000);
    return;
  }
  if (!(r.flags & CLOUD_F_LINKED)) return failed(ST_CONNECTING);
  if (++s.refusals >= 3) {
    // Removed, disabled or moved to another account. It goes on trying, so that a restored server gets it back.
    r.flags &= ~CLOUD_F_LINKED;
    memset(r.account, 0, sizeof(r.account));
    cloudPrefsSave(r);
    s.flags |= F_REFUSED;
    s.refusals = 0;
  }
  failed(ST_CONNECTING);
}

// Logs in at the broker, with the pending secret where there is one.
void login(const CloudIdent &ident) {
  CloudRecord &r = m->rec;
  CloudEndpoint server;
  serverOf(r, server);
  const bool pending = r.flags & CLOUD_F_PENDING;
  char password[65];
  char *const id = m->name;
  if (!nameFor(ident, pending ? r.pending : r.secret, id)) return failed(ST_CONNECTING);
  char will[64];
  snprintf(will, sizeof(will), "msb/d/%s/up/online", id);
  // The will "0" and the "1" are retained. A broker that does not take a retained will (retained messages switched off,
  // or a rule against it, which is answered "not authorized") ends the connect: once more in the same attempt, then,
  // with neither of them retained, as earlier firmware did. Only a refusal of that plain connect, or one of the
  // credentials themselves, counts against the login.
  bool retained = true;
  for (;;) {
    uint8_t why;
    Client *c = openTls(server, server.broker, m->session, why);
    if (!c) return failed(why);
    if (!hal::cloudtls::mflnOk()) {
      hal::cloudtls::close();
      return failed(ST_NO_FRAGMENT);
    }
    m->mq = new (m->mqSpace) PubSubClient(*c);
    m->mq->setCallback(onMessage);
    // Seconds. The broker drops a silent dongle, and publishes its will, one and a half times this after its last
    // packet.
    m->mq->setKeepAlive(30);
    m->mq->setSocketTimeout(2);
    if (!m->mq->setBufferSize(512)) {  // nothing was sent: no reason to try without retain
      dropClient();
      hal::cloudtls::close();
      return failed(ST_NO_MEMORY);
    }
    cloudHex(pending ? r.pending : r.secret, 32, password);
    diagFeed();
    const bool on = m->mq->connect(id, id, password, will, 0, retained, "0");
    diagFeed();
    memset(password, 0, sizeof(password));
    if (on) break;
    const int state = m->mq->state();
    dropClient();
    hal::cloudtls::close();
    if (state == MQTT_CONNECT_BAD_CREDENTIALS || (state == MQTT_CONNECT_UNAUTHORIZED && !retained))
      return refused(pending);
    if (!retained) return failed(ST_CONNECTING);  // the server was reached: nothing says the network blocks it
    retained = false;
  }
  if (pending) {  // the server has taken the new secret
    memcpy(r.secret, r.pending, sizeof(r.secret));
    memset(r.pending, 0, sizeof(r.pending));
    r.flags = (r.flags & ~CLOUD_F_PENDING) | CLOUD_F_SECRET | CLOUD_F_LINKED;
    cloudPrefsSave(r);
    s.ended = END_NONE;  // a line that was refused or ran out has linked the dongle after all
  }
  s.refusals = 0;
  s.flags &= ~F_REFUSED;
  s.state = ST_CONNECTING;
  m->connectedAt = millis();
  m->watched = false;
  m->tokens = 5;
  m->refillAt = millis();
  m->inTopic = nullptr;
  m->send = SEND_HELLO | SEND_CAPS | SEND_STATE;
  char filter[64];
  snprintf(filter, sizeof(filter), "msb/d/%s/down/#", id);
  if (!m->mq->subscribe(filter) || !publishOnline(retained)) lost();
}

// ---------------------------------------------------------------- linking
// A waiting link line is over: its token, and the other server it named with that server's new secret, leave the
// record. The record's own server and secrets stay as they are. False if the record could not be written.
bool dropLine(CloudRecord &r) {
  r.flags &= ~(CLOUD_F_TOKEN | CLOUD_F_NEXT);
  return cloudPrefsSave(r);
}

// The same on the stored record, for the settings page and for a line that has run out.
// False if the line may still be stored.
bool dropStoredLine() {
  s.flags &= ~F_LINKING;
  std::unique_ptr<CloudRecord> r(new (std::nothrow) CloudRecord);
  if (!r) return false;
  if (cloudPrefsLoad(*r) != CLOUD_VALID || !(r->flags & CLOUD_F_TOKEN)) return true;
  return dropLine(*r);
}

// The same for "off" and "cancel": where it cannot be written the line goes on waiting, as a restart would take it up
// again.
bool endLine() {
  const uint8_t waiting = s.flags & F_LINKING;
  if (dropStoredLine()) return true;
  s.flags |= waiting;
  return false;
}

// "done": what waited becomes the link. With another server the record takes it, and nothing of the former one's
// secrets stays in either copy.
void linked(const char *account, const CloudLinking &l) {
  CloudRecord &r = m->rec;
  const bool moved = r.flags & CLOUD_F_NEXT;
  if (moved) {
    r.flags = (r.flags & ~CLOUD_F_OWN) | (l.flags & CLOUD_L_OWN ? CLOUD_F_OWN : 0);
    memcpy(r.server, l.server, sizeof(r.server));
    r.brokerPort = l.brokerPort;
    r.enrolPort = l.enrolPort;
    memcpy(r.keyLen, l.keyLen, sizeof(r.keyLen));
    memcpy(r.key, l.key, sizeof(r.key));
    memcpy(r.secret, l.secret, sizeof(r.secret));
  } else {
    memcpy(r.secret, r.pending, sizeof(r.secret));
  }
  memset(r.pending, 0, sizeof(r.pending));
  r.flags = (r.flags & ~(CLOUD_F_PENDING | CLOUD_F_TOKEN | CLOUD_F_NEXT)) | CLOUD_F_SECRET | CLOUD_F_LINKED;
  memset(r.account, 0, sizeof(r.account));
  memcpy(r.account, account, strlen(account));
  if (!cloudPrefsSave(r) || (moved && !cloudPrefsSave(r))) {
    // What the flash holds counts. Where it still has the token the server is asked again: it answers "done" again
    // for 30 minutes.
    if (cloudPrefsLoad(r) != CLOUD_VALID || (r.flags & CLOUD_F_TOKEN)) return;
  }
  s.flags &= ~(F_LINKING | F_REMOVED | F_REFUSED);
  // The session kept in the block is of the former connection's server.
  memset(m->session, 0, sizeof(m->session));
}

// "refused": the line is over. A pending secret for the record's own server stays: the server may hold it (a restart of
// its web app forgets the line after the dongle was bound), so the next login tries it and, refused, drops it and goes
// back to the old one.
void rejected(uint8_t reason) {
  CloudRecord &r = m->rec;
  // Where the write fails the line stays and is asked about again.
  if (!dropLine(r)) return;
  s.flags &= ~(F_LINKING | F_SPARE);
  s.ended = reason == ENROL_BUSY ? END_BUSY : END_REFUSED;
}

enum Asked : uint8_t {
  NOT_REACHED,  // no TCP connection
  NO_HANDSHAKE, // the TLS handshake failed
  NO_ANSWER,    // connected, but nothing came back
  ANSWERED,     // something came back
  NO_FRAGMENT,  // the server ignores the fragment length
  NO_ROOM,      // no memory for the connection
};

// One attempt: the request in one write, at most 5 s for the answer (design 5.3).
Asked askToLink(const CloudEndpoint &server, const CloudLinking &l, const CloudIdent &ident) {
  CloudRecord &r = m->rec;
  uint8_t why;
  Client *c = openTls(server, server.enrol, nullptr, why);
  if (!c) return why == ST_HANDSHAKE ? NO_HANDSHAKE : why == ST_NO_MEMORY ? NO_ROOM : NOT_REACHED;
  if (!hal::cloudtls::mflnOk()) {
    hal::cloudtls::abort();
    return NO_FRAGMENT;
  }
  std::unique_ptr<char[]> buf(new (std::nothrow) char[CLOUD_ENROL_MAX]);
  char id[33], token[CLOUD_TOKEN_CHARS + 1];
  cloudTokenText(l.token, token);
  const uint8_t *secret = r.flags & CLOUD_F_NEXT ? l.secret : r.pending;
  const size_t n = buf && nameFor(ident, secret, id)
                       ? cloudEnrolRequest(buf.get(), CLOUD_ENROL_MAX, server.name, id, secret, token)
                       : 0;
  size_t got = 0;
  EnrolAnswer answer;
  bool parsed = false;
  if (n && c->write(reinterpret_cast<const uint8_t *>(buf.get()), n) == n) {
    const uint32_t start = millis();
    while (!parsed && got < CLOUD_ENROL_MAX && millis() - start < 5000) {
      diagFeed();
      if (c->available() > 0) {
        const int read = c->read(reinterpret_cast<uint8_t *>(buf.get()) + got, CLOUD_ENROL_MAX - got);
        if (read > 0) {
          got += read;
          parsed = cloudEnrolParse(buf.get(), got, answer);
        }
      } else if (!c->connected()) {
        break;
      } else {
        delay(10);
      }
    }
  }
  hal::cloudtls::abort();
  if (!parsed) return got ? ANSWERED : NO_ANSWER;
  if (answer.state == ENROL_DONE) linked(answer.account, l);
  else if (answer.state == ENROL_REFUSED) rejected(answer.reason);
  return ANSWERED;
}

// Asks until the server says "done" or "refused"; "waiting", another status (429, 5xx) and no answer are asked again.
void enrol(const CloudIdent &ident) {
  // The waiting line is held only while it is asked about.
  std::unique_ptr<CloudLinking> l(new (std::nothrow) CloudLinking);
  if (!l) {
    s.state = ST_NO_MEMORY;
    retryIn(5000);
    return;
  }
  cloudPrefsLoad(m->rec, l.get());
  CloudEndpoint server;
  targetOf(m->rec, l.get(), server);
  const Asked asked = askToLink(server, *l, ident);
  const bool answered = asked == ANSWERED || asked == NO_FRAGMENT;
  if (!(s.flags & F_LINKING)) {  // done or refused: on to the broker
    s.fails = 0;
    s.state = ST_CONNECTING;
    retryIn(0);
    return;
  }
  if (answered) s.fails = 0;
  else if (s.fails < 255) s.fails++;
  s.state = asked == NOT_REACHED    ? ST_UNREACHABLE
            : asked == NO_HANDSHAKE ? ST_HANDSHAKE
            : asked == NO_FRAGMENT  ? ST_NO_FRAGMENT
            : asked == NO_ROOM      ? ST_NO_MEMORY
                                    : ST_CONNECTING;
  retryIn(cloudEnrolDelayMs(answered, s.fails));  // from the end of the attempt
}

// An attempt is due. Gates, the record, the network name, then one of the two connections.
void attempt() {
  const uint32_t need = tlsbudget::SPARE + tlsbudget::CLOUD_HELD_DRAM;
  // A block that is held already has been taken out of the free heap.
  if (hal::cloudtls::roomError(m ? need - tlsbudget::CLOUD_MODULE : need)) {
    s.state = ST_NO_MEMORY;
    retryIn(5000);
    return;
  }
  if (!makeLink()) {
    s.state = ST_NO_MEMORY;
    retryIn(5000);
    return;
  }
  CloudRecord &r = m->rec;
  CloudIdent ident;
  if (cloudPrefsLoad(r, nullptr, &ident) != CLOUD_VALID ||
      !(r.flags & (CLOUD_F_SECRET | CLOUD_F_PENDING | CLOUD_F_TOKEN))) {
    drop();  // nothing to connect with; a pasted link line makes an attempt due at once
    retryIn(60000);
    return;
  }
  if (networkChanged(r)) {
    const bool written = !(r.flags & (CLOUD_F_SECRET | CLOUD_F_PENDING | CLOUD_F_TOKEN));
    drop();
    if (!written) failed(ST_CONNECTING);  // the write is tried again at this pace
    return;
  }
  if (!(r.flags & CLOUD_F_TOKEN)) s.flags &= ~F_LINKING;
  if (s.flags & F_LINKING) enrol(ident);
  else if (r.flags & (CLOUD_F_SECRET | CLOUD_F_PENDING)) login(ident);
  else {  // only a line that could not be taken out of the record: nothing to connect with
    drop();
    retryIn(60000);
  }
}

// The held connection: what came in, then what is due to go out.
void run() {
  if (!hal::wifi::connected() || !m->mq->loop()) return lost();
  if (hal::sys::freeHeap() < tlsbudget::SPARE) {  // other work has taken the memory
    drop();
    s.state = ST_NO_MEMORY;
    retryIn(5000);
    return;
  }
  if (m->inTopic) {
    if (!handle()) return lost();
    if (!m) return;  // removed from the account
  }
  if (!sendDue()) lost();
}

// The conditions of design 7.4 under which no attempt is made, to either port.
bool mayAttempt() {
  if (gBootMode != BOOT_NORMAL || (s.flags & (F_CRASH | F_REMOVED))) return false;
  if (!hal::wifi::connected() || bridgeClientConnected()) return false;
  const AcProtocol *p = protoActive();
  return !p || !p->busy();
}

// ---------------------------------------------------------------- the settings page
// The record for a change: the stored one, or a new one where there is none. With one that cannot be read, anew: true
// erases it first; else false.
bool forChange(CloudRecord &r, CloudLinking &l, CloudIdent &ident, bool anew) {
  const CloudStored stored = cloudPrefsLoad(r, &l, &ident);
  if (stored != CLOUD_BAD) return true;
  return anew && cloudPrefsErase();
}

// The link's switch, in flash and here; the local MQTT connection takes its keep-alive from it (mqtt.cpp).
bool switchLink(bool on) {
  bool was = false, belongs = false;
  cloudBitsGet(was, belongs);
  if (!cloudBitsSet(on, belongs)) return false;
  s.flags = on ? s.flags | F_ON : s.flags & ~F_ON;
  if (was != on && gBootMode == BOOT_NORMAL) mqttBegin();
  return true;
}

void useRandom(uint8_t *out, size_t n) {
  for (size_t i = 0; i < n; i += 4) {
    const uint32_t word = hal::rng::next();
    memcpy(out + i, &word, n - i < 4 ? n - i : 4);
  }
}

// A state the page starts afresh from.
void startOver() {
  drop();
  s.flags &= ~(F_LINKING | F_REMOVED | F_REFUSED | F_SPARE);
  s.refusals = s.fails = 0;
  s.state = ST_CONNECTING;
  s.ended = END_NONE;
  retryIn(0);
}

// What the last connection attempt ran into, "" where it was neither of the two that name the server. "cannot reach"
// is only for a TCP connection that did not open.
std::string failure(const CloudEndpoint &server) {
  const uint16_t port = s.flags & F_LINKING ? server.enrol : server.broker;
  const std::string where = std::string(server.name) + " port " + std::to_string(port);
  if (s.state == ST_UNREACHABLE) return "cannot reach " + where + ": the network here may block it";
  if (s.state == ST_HANDSHAKE)
    return "secure connection to " + where + " failed (error " + std::to_string(s.tlsError) + ")";
  return std::string();
}

// How the last link line ended without a link, "" where it did not.
const char *endedText() {
  switch (s.ended) {
    case END_REFUSED: return "This line was already used or is older than 30 minutes: press Add a dongle again";
    case END_BUSY: return "The server could not link the dongle now: see the website, then paste the line again";
    case END_RAN_OUT: return "The line ran out: press Add a dongle again.";
    default: return "";
  }
}

// The state line of the page: "connected", or why not.
std::string statusText(const CloudRecord &r, CloudStored stored, const CloudEndpoint &server) {
  uint8_t mac[6];
  if (!hal::sys::factoryMac(mac)) return "this chip's identifier cannot be read";
  if (stored == CLOUD_BAD) return "the cloud record cannot be read";
  if (r.flags & CLOUD_F_NETCHANGED) return "the Wi-Fi network changed: paste a new line from Add a dongle";
  if (s.flags & F_REMOVED) return "removed from the account";
  if (!(s.flags & F_ON)) return "off";
  if (!(r.flags & (CLOUD_F_SECRET | CLOUD_F_PENDING | CLOUD_F_TOKEN)))
    return "not linked: paste a line from your website's Add a dongle";
  if (gBootMode != BOOT_NORMAL) return "not tried in safe mode";
  if (s.flags & F_PAUSED) return "paused for an update";
  if (m && m->mq) return "connected";
  if (s.flags & F_CRASH) return "waiting after a restart from a fault";
  if (!hal::wifi::connected()) return "no network";
  if (bridgeClientConnected()) return "waiting: TCP bridge client connected";
  const AcProtocol *p = protoActive();
  if (p && p->busy()) return "waiting: a command for the unit is pending";
  if (s.flags & F_REFUSED) return "the server no longer accepts this dongle: paste a new line from Add a dongle";
  if (s.state == ST_NO_FRAGMENT) return "the server ignores the fragment length";
  if (s.state == ST_NO_MEMORY) return "not enough free memory";
  const std::string failed_ = failure(server);
  if (!failed_.empty()) return failed_;
  return s.flags & F_LINKING ? "linking" : "connecting";
}

void member(std::string &j, const char *name, const std::string &value) {
  j += std::string(",\"") + name + "\":\"" + apiEscape(value) + "\"";
}
void member(std::string &j, const char *name, bool value) {
  j += std::string(",\"") + name + (value ? "\":true" : "\":false");
}
}  // namespace

void cloudBegin() {
  memset(&s, 0, sizeof(s));
  if (safeModeCrashCount() > 0) s.flags |= F_CRASH;
  cloudPrefsBoot();
  checkNetwork();
  // A link line that was waiting before the restart goes on waiting.
  std::unique_ptr<CloudRecord> r(new (std::nothrow) CloudRecord);
  if (r && cloudPrefsLoad(*r) == CLOUD_VALID && (r->flags & CLOUD_F_TOKEN)) {
    s.flags |= F_LINKING;
    s.linkEnd = millis() + LINK_MS;
  }
  bool on = false, belongs = false;
  cloudBitsGet(on, belongs);
  if (on) s.flags |= F_ON;
  s.writes = configWriteCount();
  s.nextAt = millis();
}

void cloudLoop() {
  if (s.flags & F_STOPPED) return;
  if (onlineBusy() || flashWriteActive()) return cloudPause();
  if (s.flags & F_PAUSED) {
    s.flags &= ~F_PAUSED;
    retryIn(2000);
  }
  // Before anything else: a save of the settings may have changed the network name.
  if (s.writes != static_cast<uint16_t>(configWriteCount())) {
    s.writes = configWriteCount();
    checkNetwork();
  }
  if ((s.flags & F_CRASH) && millis() >= CRASH_MS) s.flags &= ~F_CRASH;
  if (!(s.flags & F_ON)) return drop();
  if ((s.flags & F_LINKING) && static_cast<int32_t>(millis() - s.linkEnd) >= 0) {
    // With the record's own server the server may have taken the pending secret and its answer been lost: one login
    // tries it.
    drop();
    dropStoredLine();
    s.ended = END_RAN_OUT;
    s.fails = 0;
    retryIn(2000);
  }
  if (m && m->mq) return run();
  if (static_cast<int32_t>(millis() - s.nextAt) < 0 || !mayAttempt()) return;
  attempt();
}

void cloudPause() {
  drop();
  s.flags |= F_PAUSED;
}

void cloudStop() {
  drop();
  s.flags &= ~F_LINKING;  // the record is left as it is: nothing is written from here on
  s.flags |= F_STOPPED;
  cloudPrefsStop();
}

int cloudAction(const char *action, const char *line, std::string &error) {
  const auto refuse = [&error](int status, const char *why) {
    error = why;
    return status;
  };
  if (s.flags & F_STOPPED) return refuse(409, "the dongle restarts");
  if (onlineBusy() || flashWriteActive()) return refuse(409, "an update is running");
  const std::string what = action;
  std::unique_ptr<CloudRecord> r(new (std::nothrow) CloudRecord);
  if (!r) return refuse(409, "not enough free memory");
  const char *const unwritten = "the cloud record cannot be written";

  if (what == "on") {
    if (cloudPrefsLoad(*r) == CLOUD_BAD) return refuse(409, "the cloud record cannot be read: paste a link line");
    drop();
    s.ended = END_NONE;
    if (!switchLink(true)) return refuse(409, unwritten);
    retryIn(0);
    return 200;
  }
  if (what == "off") {
    drop();
    s.ended = END_NONE;
    return endLine() && switchLink(false) ? 200 : refuse(409, unwritten);
  }
  if (what == "link") {
    uint8_t mac[6];
    if (gBootMode != BOOT_NORMAL) return refuse(409, "not in safe mode");
    if (!hal::sys::factoryMac(mac)) return refuse(409, "this chip's identifier cannot be read");
    std::unique_ptr<CloudServer> server(new (std::nothrow) CloudServer);
    std::unique_ptr<CloudLinking> l(new (std::nothrow) CloudLinking);
    if (!server || !l) return refuse(409, "not enough free memory");
    // A line that is refused changes nothing.
    if (const char *why = cloudLineParse(line, *server)) return refuse(400, why);
    CloudIdent ident;
    if (!forChange(*r, *l, ident, true)) return refuse(409, unwritten);
    // Secrets of another Wi-Fi network are not kept beside the new name (design 7.2).
    const bool otherNetwork = (r->flags & (CLOUD_F_SECRET | CLOUD_F_PENDING | CLOUD_F_TOKEN)) &&
                              memcmp(r->ssid, cfg.wifi_ssid, sizeof(r->ssid));
    if (otherNetwork) cloudForgetSecrets(*r);
    const bool next = !sameServer(*r, *server);
    // The same line pasted again while it waits keeps its secret: the server may be linking with it already, and it
    // refuses that token with any other.
    const bool same = (r->flags & CLOUD_F_TOKEN) && !memcmp(l->token, server->token, sizeof(l->token)) &&
                      (next ? (r->flags & CLOUD_F_NEXT) &&
                                  namesServer(*server, l->flags & CLOUD_L_OWN, l->server, l->brokerPort, l->enrolPort,
                                              l->keyLen, l->key)
                            : !(r->flags & CLOUD_F_NEXT) && (r->flags & CLOUD_F_PENDING));
    startOver();
    // An earlier line that still waits is replaced. The record's server, secret, account and linked flag stay until
    // the server answers "done".
    r->flags &= ~(CLOUD_F_TOKEN | CLOUD_F_NEXT | CLOUD_F_NETCHANGED);
    if (!same) {
      memset(l.get(), 0, sizeof(*l));
      if (!next) {
        useRandom(r->pending, sizeof(r->pending));
        r->flags |= CLOUD_F_PENDING;
      } else {
        if (!isPublic(*server)) {
          l->flags = CLOUD_L_OWN;
          memcpy(l->server, server->name, sizeof(l->server));
          l->brokerPort = server->brokerPort;
          l->enrolPort = server->enrolPort;
          memcpy(l->keyLen, server->keyLen, sizeof(l->keyLen));
          memcpy(l->key, server->key, sizeof(l->key));
        }
        useRandom(l->secret, sizeof(l->secret));
      }
      memcpy(l->token, server->token, sizeof(l->token));
      // The new secret is made under the random id: the one the dongle has, else one made now.
      if (!cloudIdentPresent(ident)) {
        uint8_t id[CLOUD_ID_BYTES];
        useRandom(id, sizeof(id));
        cloudIdentMake(ident, id);
      }
      cloudIdentAdd(ident, *r, next ? l.get() : nullptr, next ? l->secret : r->pending);
    }
    r->flags |= CLOUD_F_TOKEN | (next ? CLOUD_F_NEXT : 0);
    memcpy(r->ssid, cfg.wifi_ssid, sizeof(r->ssid));
    // Twice where secrets of the other network were dropped, so that neither copy keeps one.
    if (!cloudPrefsSave(*r, l.get(), &ident) || (otherNetwork && !cloudPrefsSave(*r, l.get(), &ident)) ||
        !switchLink(true)) {
      dropStoredLine();  // a line said to be refused is not taken up after a restart
      return refuse(409, unwritten);
    }
    s.flags |= F_LINKING;
    s.linkEnd = millis() + LINK_MS;
    return 200;
  }
  if (what == "cancel") {
    s.ended = END_NONE;
    if (s.flags & F_LINKING) {
      drop();
      if (!endLine()) return refuse(409, unwritten);
      s.fails = 0;
      retryIn(2000);  // the pending secret is then settled by a login
    }
    return 200;
  }
  if (what == "forget") {
    if (m && m->mq) publish("unlink", "{}", 2);
    startOver();
    CloudIdent ident;
    if (cloudPrefsLoad(*r, nullptr, &ident) == CLOUD_VALID) {
      // The choice of server and the random login name stay, nothing else. Written over both copies, not erased
      // first: a power cut leaves one of them with both.
      cloudForgetSecrets(*r);
      r->flags &= CLOUD_F_OWN;
      if (!cloudPrefsSave(*r, nullptr, &ident) || !cloudPrefsSave(*r, nullptr, &ident)) {
        // A write failed: the secrets must go all the same. Both copies are erased and the record written again.
        cloudPrefsStop();
        const bool erased = cloudPrefsErase();
        cloudPrefsAllow();
        if (!cloudPrefsSave(*r, nullptr, &ident) || !erased) return refuse(409, unwritten);
      }
    } else {
      cloudPrefsStop();
      const bool erased = cloudPrefsErase();
      cloudPrefsAllow();
      if (!erased) return refuse(409, unwritten);
    }
    return switchLink(false) ? 200 : refuse(409, unwritten);
  }
  return refuse(400, "unknown action");
}

String cloudDocument() {
  std::unique_ptr<CloudRecord> r(new (std::nothrow) CloudRecord);
  if (!r) return String();
  CloudStored stored = cloudPrefsLoad(*r);
  // The other server of a waiting line is what the document shows: its part is read for that.
  std::unique_ptr<CloudLinking> l;
  if (r->flags & CLOUD_F_NEXT) {
    l.reset(new (std::nothrow) CloudLinking);
    if (!l) return String();
    stored = cloudPrefsLoad(*r, l.get());
  }
  CloudEndpoint server;
  targetOf(*r, l.get(), server);
  const bool known = stored != CLOUD_BAD;
  // While a line for another server waits, what is shown is that server; the former link's account is not its.
  const bool isLinked = known && (r->flags & CLOUD_F_LINKED) && !(r->flags & CLOUD_F_NEXT);
  const bool own = r->flags & CLOUD_F_NEXT ? l && (l->flags & CLOUD_L_OWN) : r->flags & CLOUD_F_OWN;
  std::string j = std::string("{\"on\":") + (s.flags & F_ON ? "true" : "false");
  member(j, "source", std::string(!known ? "none" : own ? "own" : "public"));
  member(j, "server", std::string(known ? server.name : ""));
  member(j, "connected", m && m->mq);
  member(j, "status", statusText(*r, stored, server));
  member(j, "key", known && (r->flags & (CLOUD_F_SECRET | CLOUD_F_PENDING | CLOUD_F_TOKEN)));
  member(j, "linked", isLinked);
  member(j, "account", std::string(isLinked ? r->account : ""));
  member(j, "net_changed", known && (r->flags & CLOUD_F_NETCHANGED));
  member(j, "linking", (s.flags & F_LINKING) != 0);
  // How the last line ended comes first; else what the last connection attempt ran into.
  std::string last = endedText();
  if (last.empty() && (s.flags & F_ON) && !(m && m->mq)) last = failure(server);
  member(j, "last_error", last);
  j += ",\"tls_error\":" + std::to_string(s.state == ST_HANDSHAKE && !(m && m->mq) ? s.tlsError : 0);
  return String((j + "}").c_str());
}
