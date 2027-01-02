// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of what the cloud link derives and reads (src/cloud_id.cpp): the factory MAC, the login name, the
// link line with its token; and of the pinned key on BearSSL: a handshake against a server holding the
// pinned key's private half succeeds, against another key it fails.
#include <Arduino.h>
#include <bearssl.h>
#include <string>
#include <vector>
#include "cloud_id.h"
#include "hal/sys.h"
#include "test_keys/test_cloud_server.h"

uint32_t fake_ms = 0;
EspStub ESP;

static int fails = 0, checks = 0;
static void expect(bool ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }

static std::string base64(const uint8_t *p, size_t n) {
  static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string s;
  for (size_t i = 0; i < n; i += 3) {
    const uint32_t v = p[i] << 16 | (i + 1 < n ? p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
    s += A[v >> 18];
    s += A[(v >> 12) & 63];
    s += i + 1 < n ? A[(v >> 6) & 63] : '=';
    s += i + 2 < n ? A[v & 63] : '=';
  }
  return s;
}

static void login(uint32_t w0, uint32_t w1, uint32_t w3, const char *mac6, const char *name) {
  uint8_t mac[6];
  const bool ok = cloudMacFromWords(w0, w1, w3, mac);
  char hex[13] = "", out[33] = "";
  if (ok) {
    cloudHex(mac, 6, hex);
    cloudLoginName(mac, out);
  }
  expect(ok && !strcmp(hex, mac6), mac6);
  expect(!strcmp(out, name), name);
}

static void identifiers() {
  login(0x56000000, 0x00001234, 0x005ccf7f, "5ccf7f123456", "ac44247c261f2c6395b02153775a6172");
  login(0x56000000, 0x00001234, 0, "18fe34123456", "0139e50f092408ce8eac116dd19ae723");
  login(0x56000000, 0x00011234, 0, "acd074123456", "c743134262e903118b2adbdb21eaf6af");
  uint8_t mac[6];
  expect(!cloudMacFromWords(0x56000000, 0x00021234, 0, mac), "an unknown vendor prefix is refused");
  // The chip's own words (test/native/stub/eagle_soc.h).
  expect(hal::sys::factoryMac(mac) && mac[0] == 0x5c && mac[5] == 0x56, "the MAC of the eFuse words");
}

static void tokens() {
  uint8_t t[CLOUD_TOKEN_BYTES] = {0};
  char out[CLOUD_TOKEN_CHARS + 1];
  cloudTokenText(t, out);
  expect(!strcmp(out, "AAAAAAAAAAAAAAAAAAAAAAAAAA"), "a token of zero bits");
  memset(t, 0xff, sizeof(t));
  cloudTokenText(t, out);
  expect(!strcmp(out, "77777777777777777777777774"), "a token of one bits: the two spare bits are zero");
  for (size_t i = 0; i < sizeof(t); i++) t[i] = static_cast<uint8_t>(i);
  cloudTokenText(t, out);
  expect(!strcmp(out, "AAAQEAYEAUDAOCAJBIFQYDIOB4"), "as RFC 4648 base32 without padding");
}

static bool refused(const std::string &line) {
  CloudServer s;
  return cloudLineParse(line.c_str(), s) != nullptr;
}

static void lines() {
  const std::string key = base64(CLOUD_PUBLIC_KEY, 91), spare = base64(CLOUD_PUBLIC_SPARE, 91);
  const std::string token = "AAAQEAYEAUDAOCAJBIFQYDIOB4";
  const std::string start = "msb2;cloud.example.invalid;8883;8884;";
  const std::string plain = start + key + ";;" + token;
  CloudServer s;
  expect(!cloudLineParse(plain.c_str(), s) && !strcmp(s.name, "cloud.example.invalid") && s.brokerPort == 8883 &&
             s.enrolPort == 8884 && s.keyLen[0] == 91 && s.keyLen[1] == 0 && !memcmp(s.key[0], CLOUD_PUBLIC_KEY, 91),
         "a line without a spare");
  bool same = true;
  for (size_t i = 0; i < CLOUD_TOKEN_BYTES; i++) same = same && s.token[i] == i;
  expect(same, "the token's 16 bytes");
  expect(!cloudLineParse((start + key + ";" + spare + ";" + token).c_str(), s) && s.keyLen[1] == 91 &&
             !memcmp(s.key[1], CLOUD_PUBLIC_SPARE, 91),
         "a line with a spare");
  expect(!cloudLineParse(("  " + plain + "\n").c_str(), s), "white space around the line");
  expect(!cloudLineParse((start + key + ";;aaaqeayeaudaocajbifqydiob4").c_str(), s) && s.token[15] == 15,
         "the token in lower case");
  const std::string longest = "msb2;" + std::string(64, 'a') + ";65535;65535;" + key + ";" + spare + ";" + token;
  expect(longest.size() == 358 && longest.size() <= CLOUD_LINE_MAX && !cloudLineParse(longest.c_str(), s),
         "the longest line");
  expect(refused("msb2;cloud. example.invalid;8883;8884;" + key + ";;" + token), "white space inside");
  expect(refused("msb1;cloud.example.invalid;8883;8884;" + key), "a connection line of the old form");
  expect(refused("msb2;192.0.2.7;8883;8884;" + key + ";;" + token), "an address as the name");
  expect(refused("msb2;" + std::string(65, 'a') + ";8883;8884;" + key + ";;" + token), "a name of 65 characters");
  expect(refused("msb2;a.invalid;0;8884;" + key + ";;" + token), "port 0");
  expect(refused("msb2;a.invalid;8883;65536;" + key + ";;" + token), "port 65536");
  expect(refused(start + key + ";" + token), "six parts");
  expect(refused(plain + ";x"), "eight parts");
  expect(refused(start + key + ";;"), "no token");
  expect(refused(start + key + ";;" + token.substr(0, 25)), "a token of 25 characters");
  expect(refused(start + key + ";;" + token + "A"), "a token of 27 characters");
  expect(refused(start + key + ";;" + token.substr(0, 25) + "B"), "spare bits set");
  expect(refused(start + key + ";;" + token.substr(0, 25) + "1"), "a character outside base32");
  std::vector<uint8_t> other(CLOUD_PUBLIC_KEY, CLOUD_PUBLIC_KEY + 91);
  other[22] ^= 1;  // another curve's identifier
  expect(refused("msb2;a.invalid;8883;8884;" + base64(other.data(), 91) + ";;" + token), "a key that is not P-256");
  expect(refused(plain + std::string(401, 'a')), "over 400 characters");
}

// ------------------------------------------------------------------ the pinned key in a handshake
// The private key of one of the two test key files.
static bool privateKey(const char *file, uint8_t x[32]) {
  const std::string path = std::string(TEST_KEY_DIR) + "/" + file;
  FILE *f = fopen(path.c_str(), "rb");
  if (!f) return false;
  std::string pem;
  for (int c; (c = fgetc(f)) != EOF;) pem += static_cast<char>(c);
  fclose(f);
  std::vector<uint8_t> der;
  br_pem_decoder_context p;
  br_pem_decoder_init(&p);
  br_pem_decoder_setdest(&p, [](void *out, const void *data, size_t n) {
    const uint8_t *b = static_cast<const uint8_t *>(data);
    static_cast<std::vector<uint8_t> *>(out)->insert(static_cast<std::vector<uint8_t> *>(out)->end(), b, b + n);
  }, &der);
  for (size_t at = 0; at < pem.size();) {
    at += br_pem_decoder_push(&p, pem.data() + at, pem.size() - at);
    if (br_pem_decoder_event(&p) == BR_PEM_END_OBJ) break;
  }
  br_skey_decoder_context k;
  br_skey_decoder_init(&k);
  br_skey_decoder_push(&k, der.data(), der.size());
  const br_ec_private_key *ec = br_skey_decoder_get_ec(&k);
  if (!ec || ec->xlen != 32) return false;
  memcpy(x, ec->x, 32);
  return true;
}

// Both ends in memory, the records passed by hand until the client may send data or an end closes.
static bool handshake(const uint8_t pinned[91], const uint8_t serverX[32]) {
  static uint8_t clientBuf[BR_SSL_BUFSIZE_BIDI], serverBuf[BR_SSL_BUFSIZE_BIDI];
  br_ssl_client_context client;
  br_x509_minimal_context unused;
  br_ssl_client_init_full(&client, &unused, nullptr, 0);
  // The point of the pinned key: the last 65 bytes of its DER.
  br_ec_public_key pk = {BR_EC_secp256r1, const_cast<uint8_t *>(pinned + 26), 65};
  br_x509_knownkey_context known;
  br_x509_knownkey_init_ec(&known, &pk, BR_KEYTYPE_KEYX | BR_KEYTYPE_SIGN);
  br_ssl_engine_set_x509(&client.eng, &known.vtable);
  br_ssl_engine_set_buffer(&client.eng, clientBuf, sizeof(clientBuf), 1);
  br_ssl_engine_inject_entropy(&client.eng, "client entropy of the test, 32 b", 32);
  br_ssl_client_reset(&client, "cloud.example.invalid", 0);

  br_ssl_server_context server;
  static uint8_t anyCert[4] = {1, 2, 3, 4};  // a pinned key: what the certificate says is not read
  br_x509_certificate chain = {anyCert, sizeof(anyCert)};
  br_ec_private_key sk = {BR_EC_secp256r1, const_cast<uint8_t *>(serverX), 32};
  br_ssl_server_init_full_ec(&server, &chain, 1, BR_KEYTYPE_EC, &sk);
  br_ssl_engine_set_buffer(&server.eng, serverBuf, sizeof(serverBuf), 1);
  br_ssl_engine_inject_entropy(&server.eng, "server entropy of the test, 32 b", 32);
  br_ssl_server_reset(&server);

  br_ssl_engine_context *ends[2] = {&client.eng, &server.eng};
  for (int rounds = 0; rounds < 1000; rounds++) {
    bool moved = false;
    for (int i = 0; i < 2; i++) {
      size_t have = 0, room = 0;
      unsigned char *from = br_ssl_engine_sendrec_buf(ends[i], &have);
      unsigned char *to = br_ssl_engine_recvrec_buf(ends[1 - i], &room);
      if (!from || !to) continue;
      const size_t n = have < room ? have : room;
      memcpy(to, from, n);
      br_ssl_engine_sendrec_ack(ends[i], n);
      br_ssl_engine_recvrec_ack(ends[1 - i], n);
      moved = true;
    }
    if (br_ssl_engine_current_state(&client.eng) & BR_SSL_CLOSED) return false;
    if (br_ssl_engine_current_state(&client.eng) & BR_SSL_SENDAPP) return true;
    if (!moved) return false;
  }
  return false;
}

static void pinned() {
  uint8_t main_[32], spare[32];
  expect(privateKey("TEST-ONLY-cloud-main.pem", main_) && privateKey("TEST-ONLY-cloud-spare.pem", spare),
         "the test keys are read");
  expect(handshake(CLOUD_PUBLIC_KEY, main_), "the pinned key accepts its server");
  expect(!handshake(CLOUD_PUBLIC_KEY, spare), "the pinned key refuses a server with another key");
  expect(handshake(CLOUD_PUBLIC_SPARE, spare), "the spare accepts its server");
}

int main() {
  identifiers();
  tokens();
  lines();
  pinned();
  printf("cloud id: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
