// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of relsig.h: release versions, the signed statement and the rules of each path.
#include <Arduino.h>
#include <cstdio>
#include <cstring>
#include <string>
#include "test_sign.h"
#include "test_keys/test_release_key.h"

uint32_t fake_ms = 0;
EspStub ESP;

static int fails = 0, checks = 0;
static void expect(bool ok, const std::string &what) {
  checks++;
  if (!ok) { fails++; printf("FAIL: %s\n", what.c_str()); }
}

static_assert(relVersion("2.4.0-rc1").ok && relVersion("2.4.0-rc1").number == 0x02040001u, "at compile time");
static_assert(!relVersion("2.4.0-rc0").ok && !relVersion("02.4.0").ok, "at compile time");

static uint32_t number(const char *text) {
  const RelVersion v = relVersion(text);
  expect(v.ok, std::string("a version: ") + text);
  return v.number;
}

int main() {
  const struct { const char *text; uint32_t number; } good[] = {
      {"2.4.0-rc1", 0x02040001}, {"2.4.0-rc254", 0x020400FE}, {"2.4.0", 0x020400FF},
      {"2.4.1-neverkeeps", 0x02040100}, {"99.255.255", 0x63FFFFFF}, {"0.0.1", 0x000001FF}};
  for (const auto &g : good) expect(number(g.text) == g.number, g.text);
  for (const char *bad : {"", "2.4", "2.4.0.", "2.04.0", "2.4.0-", "2.4.0-rc0", "2.4.0-rc255", "2.4.0-rc01",
                          "2.4.0-rc1x", "100.0.0", "2.256.0", "v2.4.0", "2.4.0 ", "2.4.0-a b"})
    expect(!relVersion(bad).ok, std::string("not a version: ") + bad);
  // The order of the versions the first release goes through: each is newer than the one before.
  const char *order[] = {"2.3.0", "2.4.0-testkeys", "2.4.0-rc1", "2.4.0-rc2", "2.4.0-rc3", "2.4.0-rc4",
                         "2.4.0-rc5", "2.4.0", "2.4.1-neverkeeps", "2.4.1"};
  for (size_t i = 1; i < sizeof(order) / sizeof(order[0]); i++)
    expect(number(order[i]) > number(order[i - 1]), std::string("newer: ") + order[i]);

  uint8_t digest[32];
  for (int i = 0; i < 32; i++) digest[i] = static_cast<uint8_t>(i);
  const std::vector<uint8_t> s = testStatement(REL_TARGET_ESP4M, number("2.4.1"), 1234, digest);
  RelStatement out;
  expect(s.size() == RELSIG_SIZE && relsigParse(s.data(), out) && out.target == REL_TARGET_ESP4M && !out.flags &&
             out.number == 0x020401FF && out.length == 1234 && !memcmp(out.digest, digest, 32),
         "a statement");
  expect(!relsigVerify(s.data(), RELSIG_RELEASE_KEY), "signed by the release key");
  expect(relsigVerify(s.data(), RELSIG_BACKUP_KEY), "not by the backup key");
  expect(!relsigVerifyEither(s.data(), RELSIG_RELEASE_KEY, RELSIG_BACKUP_KEY), "either");
  expect(!relsigVerifyEither(testStatement(1, 5, 5, digest, "TEST-ONLY-backup.pem").data(), RELSIG_RELEASE_KEY,
                             RELSIG_BACKUP_KEY),
         "the backup key");
  for (size_t at = 0; at < RELSIG_SIZE; at++) {
    std::vector<uint8_t> bad = s;
    bad[at] ^= 1;
    expect(!relsigParse(bad.data(), out) || relsigVerify(bad.data(), RELSIG_RELEASE_KEY),
           "one changed bit at " + std::to_string(at));
  }

  // The rules: target, test flag, pre-release, age, the expected release.
  auto refusal = [](uint8_t target, const char *version, const char *running, bool online, bool testbuild,
                    bool offerPre, const char *expected) {
    RelStatement st;
    st.target = target;
    st.number = relVersion(version).number;
    st.flags = relFlags(st.number);
    RelRules r;
    r.target = REL_TARGET_ESP4M;
    r.running = running ? relVersion(running).number : 0;
    r.online = online;
    r.testbuild = testbuild;
    r.offerPre = offerPre;
    r.expect = expected ? relVersion(expected).number : 0;
    return relRefusal(st, r) != nullptr;
  };
  expect(!refusal(1, "2.4.1", "2.4.0", false, false, false, nullptr), "newer by hand");
  expect(!refusal(1, "2.4.0", "2.4.0", false, false, false, nullptr), "the same by hand");
  expect(refusal(1, "2.3.0", "2.4.0", false, false, false, nullptr), "older by hand");
  expect(refusal(2, "2.4.1", "2.4.0", false, false, false, nullptr), "another board");
  expect(refusal(1, "2.4.1-hangloop", "2.4.0", false, false, false, nullptr), "a test build");
  expect(!refusal(1, "2.4.1-hangloop", "2.4.0", false, true, false, nullptr), "asked for");
  expect(refusal(1, "2.4.1-hangloop", "2.4.0", true, true, true, "2.4.1-hangloop"), "never online");
  expect(!refusal(1, "2.4.1-rc1", "2.4.0", false, false, false, nullptr), "a pre-release by hand");
  expect(refusal(1, "2.4.1-rc1", "2.4.0", true, false, false, "2.4.1-rc1"), "online, not offered");
  expect(!refusal(1, "2.4.1-rc1", "2.4.0", true, false, true, "2.4.1-rc1"), "online, offered");
  expect(refusal(1, "2.4.0", "2.4.0", true, false, false, "2.4.0"), "online only newer");
  expect(refusal(1, "2.4.2", "2.4.0", true, false, false, "2.4.1"), "online only what was checked");
  expect(!refusal(1, "2.3.0", nullptr, false, false, false, nullptr), "no number rule in a check-only run");

  printf("release statements: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
