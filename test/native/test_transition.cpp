// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of the transition firmware's part: vault.cpp (MSB_TRANSITION) with config.cpp of the 1 MB layout,
// and transition/policy.cpp with imagecheck.cpp. Use: test_transition <raw> <1 MB gzip> <4 MB gzip> <flash out>
// The flash image it writes at the end is what test_layout4m.cpp starts from.
// test_transition --back <flash after saves in the 4 MB build> <out: 1 MB chosen> <out: 4 MB chosen>: the move again
// after a rollback and a save of the regular firmware.
// test_transition --reset <flash after a factory reset in the 4 MB build> <the same with settings saved after it>
#include <vector>
#include "transition/policy.h"
#include "vault_test.h"

uint32_t fake_ms = 1000;
EspStub ESP;

// The 1 MB image's header: the ROM ends at 1 MB.
static void running1m() { flashchip->chip_size = fakeFlash.headerSize = 0x100000; }

static void freshChip() {
  blank();
  running1m();
  fillSdk();
}

static bool radioCopied() {
  return !memcmp(at(SDK_1M), at(KEPT), 0x4000) && !memcmp(at(SDK_1M), at(SDK_4M), 0x4000);
}

static Bytes area1m() { return Bytes(at(0), at(0) + 0x100000); }

static bool refresh(Config &out, VaultChoice choice = CHOOSE_NOT) {
  const bool have = vaultRefresh(out, choice);
  expect(flashchip->chip_size == 0x100000, "the ROM's chip size is put back");
  return have;
}

// A dongle that was moved with these settings and whose 4 MB build then saved others.
static void movedAndSaved(const char *before, const char *in4m) {
  Config out;
  freshChip();
  put(OLD_A, settings(before), 1);
  refresh(out);
  fourSaved(settings(in4m));
}

// The regular firmware's own save after a rollback, as the weekly self clean does it: the same settings with the day.
static Config selfCleaned(const char *ssid) {
  Config c = settings(ssid);
  c.clean_sent_day = 20000;
  c.crc = configCrc(c);
  return c;
}

static void bothSides() {
  Config out;
  // The 4 MB build's newer settings stay, and are reported as the ones that differ.
  movedAndSaved("old", "from4m");
  expect(refresh(out) && !strcmp(out.wifi_ssid, "old"), "the network comes from the 1 MB copies");
  expect(vaultState() == VAULT_OK && vaultHas("from4m") && vaultDiffers(), "the newer 4 MB record is kept and named");

  // Then the regular firmware saves by itself: neither side goes without the user's word.
  put(OLD_B, selfCleaned("old"), 2);
  const Bytes four = sector(NEW_A);
  expect(refresh(out) && vaultState() == VAULT_CHOOSE && vaultHas("from4m") && vaultDiffers(), "both saved: choose");
  expect(out.clean_sent_day == 20000, "the 1 MB settings stay in force");
  const int writes = fakeFlash.writes;
  expect(refresh(out) && vaultState() == VAULT_CHOOSE && fakeFlash.writes == writes, "and it stays open");
  expect(refresh(out, CHOOSE_4M) && vaultState() == VAULT_OK && vaultHas("from4m"), "the 4 MB side chosen");
  expect(refresh(out) && vaultState() == VAULT_OK && vaultHas("from4m") && sector(NEW_A) == four,
         "and remembered; the 4 MB copies are not written");
  put(OLD_A, settings("third"), 3);
  expect(refresh(out) && vaultState() == VAULT_CHOOSE, "a further 1 MB save asks again");
  expect(refresh(out, CHOOSE_1M) && vaultState() == VAULT_OK && vaultHas("third") && !vaultDiffers(),
         "the 1 MB side chosen");
  expect(refresh(out) && vaultState() == VAULT_OK && vaultHas("third"), "and remembered");

  // Factory reset in the 4 MB build: its defaults are not offered against settings saved afterwards.
  movedAndSaved("old", "unused");
  fourSaved(settings("reset"), 1);
  put(OLD_B, settings("after"), 2);
  expect(refresh(out) && vaultState() == VAULT_OK && vaultHas("after"), "1 MB settings after a 4 MB reset");

  // A 4 MB save the vault did not get counts as that side.
  movedAndSaved("old", "seen");
  put(NEW_B, settings("unseen"), 101);
  expect(refresh(out) && vaultState() == VAULT_OK && vaultHas("unseen"), "the 4 MB copies are newer than the vault");

  // Vault lost, damaged or blank, with an old record still at the 4 MB place: it is not taken without a word.
  for (int blankSlots = 0; blankSlots < 2; blankSlots++) {
    movedAndSaved("old", "stale4m");
    if (blankSlots) {
      memset(at(SLOT_A), 0xFF, 4096);
      memset(at(SLOT_B), 0xFF, 4096);
    } else {
      *at(SLOT_A + 40) ^= 1;
      *at(SLOT_B + 40) ^= 1;
    }
    put(OLD_B, settings("new1m"), 2);
    expect(refresh(out) && vaultState() == VAULT_CHOOSE && !strcmp(out.wifi_ssid, "new1m"), "lost vault: choose");
    expect(refresh(out) && vaultState() == VAULT_CHOOSE && vaultHas("stale4m"), "lost vault: still open");
    expect(refresh(out, CHOOSE_1M) && vaultState() == VAULT_OK && vaultHas("new1m"), "lost vault: 1 MB chosen");
  }
  freshChip();
  put(OLD_A, settings("same"), 1);
  put(NEW_A, settings("same"), 1);
  expect(refresh(out) && vaultState() == VAULT_OK && vaultHas("same"), "equal on both sides: nothing to choose");
  freshChip();
  put(NEW_A, settings("only4m"), 1);
  expect(refresh(out) && vaultState() == VAULT_OK && !strcmp(out.wifi_ssid, "only4m"), "only the 4 MB copies");

  // Sector erases follow each other only with a yield in between, taken at the running image's chip size.
  freshChip();
  put(OLD_A, settings("home"), 1);
  fakeYields = FakeYields();
  refresh(out);
  expect(fakeYields.most == 1 && !fakeYields.wide, "yield between the sectors");

  // Safe mode looks without writing.
  int w = fakeFlash.writes, e = fakeFlash.erases;
  vaultInspect();
  expect(vaultState() == VAULT_UNCHECKED, "safe mode: a record is there");
  *at(SLOT_A + 40) ^= 1;
  *at(SLOT_B + 40) ^= 1;
  vaultInspect();
  expect(vaultState() == VAULT_UNREADABLE, "safe mode: damaged");
  memset(at(SLOT_A), 0xFF, 4096);
  memset(at(SLOT_B), 0xFF, 4096);
  vaultInspect();
  expect(vaultState() == VAULT_NONE && fakeFlash.writes == w && fakeFlash.erases == e, "safe mode: none, no write");
}

static int back(const char *in, const char *out1, const char *out4) {
  Config out;
  for (int four = 0; four < 2; four++) {
    blank();
    loadImage(in);
    running1m();
    put(OLD_B, settings("rolled"), 9);
    expect(refresh(out) && vaultState() == VAULT_CHOOSE && !strcmp(out.wifi_ssid, "rolled") && vaultHas("four"),
           "after the 4 MB build and a rollback: choose");
    expect(refresh(out, four ? CHOOSE_4M : CHOOSE_1M) && vaultState() == VAULT_OK && vaultHas(four ? "four" : "rolled"),
           "chosen");
    saveImage(four ? out4 : out1);
  }
  printf("transition again: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}

// The move again after a factory reset in the 4 MB build (images of test_layout4m.cpp: its real reset, reboots and
// saves). quiet: only the firmware saved afterwards. set: the user saved settings afterwards.
static int afterReset(const char *quiet, const char *set) {
  Config out;

  blank();
  loadImage(quiet);
  running1m();
  expect(refresh(out) && vaultState() == VAULT_OK && !vaultDiffers(), "reset, nothing saved in 1 MB: nothing to choose");

  blank();
  loadImage(quiet);
  running1m();
  put(OLD_B, settings("after"), 2);
  expect(refresh(out) && vaultState() == VAULT_OK && vaultHas("after") && !vaultDiffers(),
         "1 MB settings after a 4 MB reset are taken without a question");

  blank();
  loadImage(set);
  running1m();
  put(OLD_B, settings("after"), 2);
  expect(refresh(out) && vaultState() == VAULT_CHOOSE && vaultHas("again4") && !strcmp(out.wifi_ssid, "after"),
         "settings saved after the reset on both sides: choose");

  printf("transition after a reset: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}

static void vaultCases() {
  Config out;

  freshChip();
  expect(!refresh(out) && vaultState() == VAULT_NONE, "no settings: nothing to keep");
  expect(fakeFlash.writes == 0 && fakeFlash.erases == 0, "and nothing is written, defaults least of all");

  freshChip();
  put(OLD_A, settings("home"), 1);
  const Bytes before = area1m();
  expect(refresh(out) && !strcmp(out.wifi_ssid, "home"), "stored settings read");
  expect(vaultState() == VAULT_OK && vaultHas("home"), "vault written and verified");
  expect(radioCopied(), "SDK sectors kept and put at the 4 MB place");
  expect(area1m() == before, "nothing below 1 MB changes");
  expect(untouched(0, KEPT) && untouched(0x3F4000, SLOT_A) && untouched(0x3F8000, SDK_4M),
         "only the zone's sectors and the 4 MB SDK sectors are written");
  int writes = fakeFlash.writes;
  expect(refresh(out) && vaultState() == VAULT_OK && fakeFlash.writes == writes, "unchanged: no second write");

  put(OLD_B, settings("moved"), 2);
  expect(refresh(out) && vaultState() == VAULT_OK && vaultHas("moved"), "a newer record replaces the vault's");
  *at(SLOT_B) = 0;  // the slot written last
  expect(vaultHas("home"), "the slot before still holds the earlier record");

  *at(SDK_1M + 5) ^= 1;  // the running SDK changed its sector
  expect(refresh(out) && vaultState() == VAULT_OK && radioCopied(), "changed SDK sectors are copied again");

  // Copies lost: the vault gives the settings, and no copy is written.
  freshChip();
  put(OLD_A, settings("kept"), 1);
  refresh(out);
  memset(at(OLD_A), 0xFF, 4096);
  const Bytes lost = area1m();
  expect(refresh(out) && !strcmp(out.wifi_ssid, "kept") && vaultState() == VAULT_OK, "settings from the vault");
  expect(area1m() == lost, "the 1 MB copies are not written");

  // A damaged record never reaches the vault.
  freshChip();
  put(OLD_A, settings("good"), 1);
  refresh(out);
  put(OLD_B, settings("broken"), 2);
  *at(OLD_B + 10) ^= 1;
  refresh(out);
  expect(vaultHas("good"), "damaged record not stored");
  fakeFlash.readFailSector = OLD_A / 4096;
  refresh(out);
  fakeFlash.readFailSector = -1;
  expect(vaultHas("good"), "unreadable record not stored");

  // Damaged vault.
  *at(SLOT_A + 40) ^= 1;
  *at(SLOT_B + 40) = 0;
  expect(refresh(out) && vaultState() == VAULT_OK && vaultHas("good"), "a damaged vault is written again");
  *at(SLOT_A + 40) ^= 1;
  *at(SLOT_B + 40) ^= 1;
  memset(at(OLD_A), 0xFF, 4096);
  memset(at(OLD_B), 0xFF, 4096);
  writes = fakeFlash.writes;
  expect(!refresh(out) && vaultState() == VAULT_UNREADABLE && fakeFlash.writes == writes,
         "damaged vault and no copy: left as it is, not verified");

  // A newer firmware's vault is left alone.
  freshChip();
  put(OLD_A, settings("good"), 1);
  refresh(out);
  *at(SLOT_A + 4) = 2;  // format
  writes = fakeFlash.writes;
  put(OLD_B, settings("later"), 2);
  expect(refresh(out) && vaultState() == VAULT_UNREADABLE && fakeFlash.writes == writes, "newer format not written");

  // Failures.
  freshChip();
  put(OLD_A, settings("home"), 1);
  fakeFlash.writeFails = true;
  expect(refresh(out) && vaultState() == VAULT_FAILED, "write failure is reported");
  fakeFlash.writeFails = false;
  fakeFlash.eraseFails = true;
  expect(refresh(out) && vaultState() == VAULT_FAILED, "erase failure is reported");
  fakeFlash.eraseFails = false;
  fakeFlash.writeLimit = 100;  // the chip says written, the read-back differs
  expect(refresh(out) && vaultState() == VAULT_FAILED, "read-back catches a silent write failure");
  fakeFlash.writeLimit = -1;

  const struct { uint32_t real, physical; const char *what; } chips[] = {
      {0x100000, 0x100000, "1 MB chip"}, {0x200000, 0x200000, "2 MB chip"},
      {0x400000, 0x100000, "1 MB chip reporting 4 MB"}, {0x400000, 0x200000, "2 MB chip reporting 4 MB"}};
  for (const auto &chip : chips) {
    freshChip();
    put(OLD_A, settings("home"), 1);
    for (uint32_t m = chip.physical; m < FAKE_FLASH_SIZE; m += chip.physical) memcpy(at(m), at(0), chip.physical);
    fakeFlash.realSize = chip.real;
    fakeFlash.physical = chip.physical;
    expect(refresh(out) && vaultState() == VAULT_UNSUPPORTED && fakeFlash.writes == 0 && fakeFlash.erases == 0,
           chip.what);
  }
}

// Power lost at every erase and write of a first save and of an update: the next boot finishes the job, and at no
// point is the 1 MB area changed or a wrong record in the vault.
static void powerCuts() {
  Config out;
  for (int update = 0; update < 2; update++) {
    for (long cut = 1;; cut++) {
      freshChip();
      put(OLD_A, settings("first"), 1);
      if (update) {
        refresh(out);
        put(OLD_B, settings("second"), 2);
      }
      const Bytes before = area1m();
      fakeFlash.opsLeft = cut;
      refresh(out);
      const bool done = fakeFlash.opsLeft != 0;
      const VaultState state = vaultState();
      fakeFlash.opsLeft = -1;
      expect(area1m() == before, "power cut: 1 MB area unchanged");
      Config kept;
      if (vaultReadRecord(kept))
        expect(!strcmp(kept.wifi_ssid, "first") || (update && !strcmp(kept.wifi_ssid, "second")),
               "power cut: the vault holds a whole record");
      else
        expect(!update, "power cut: the earlier record stays");
      expect(done == (state == VAULT_OK), "power cut: verified only when complete");
      expect(refresh(out) && vaultState() == VAULT_OK && vaultHas(update ? "second" : "first") && radioCopied(),
             "power cut: the next boot completes it");
      if (done) break;
    }
  }
}

static void policy(const Bytes &raw, const Bytes &gz, const Bytes &gz4) {
  const uint32_t chip = 0x400000;
  auto head = [](const Bytes &b, uint32_t chipSize, bool verified) {
    return transitionHeaderRefusal(b.data(), b.size(), chipSize, 2, verified);
  };
  expect(!head(gz, chip, false) && !head(raw, chip, false), "1 MB firmware taken with no verified vault");
  expect(head(gz4, chip, false) != nullptr, "4 MB file refused until the vault verifies");
  expect(!head(gz4, chip, true), "4 MB file taken with a verified vault");
  expect(head(gz4, 0x100000, true) != nullptr, "4 MB file refused on a 1 MB chip");
  Bytes b = gz4;
  b[13] = 'S';
  expect(head(b, chip, true) != nullptr, "4 MB image not from a 4 MB build of this project");
  b = raw;
  b[3] = 0x40;
  expect(head(b, chip, true) != nullptr, "raw 4 MB image");
  b[3] = 0x30;
  expect(head(b, chip, true) != nullptr, "2 MB image");
  b[3] = 0x20;
  b[0] = 0;
  expect(head(b, chip, true) != nullptr, "not an image");

  running1m();
  const uint32_t start = 0x80000;
  auto staged = [&](const Bytes &img, bool verified) {
    memset(at(0), 0xFF, 0x100000);
    memcpy(at(start), img.data(), img.size());
    return transitionStagedRefusal(start, img.size(), chip, 2, verified);
  };
  expect(staged(raw, false) != nullptr, "raw image without this project's name");
  const char *name = "Mini Split Buddy - Copyright";
  for (size_t where : {size_t(100), size_t(250), raw.size() - strlen(name)}) {  // also across a read's edge
    b = raw;
    memcpy(&b[where], name, strlen(name));
    expect(!staged(b, false), "raw 1 MB firmware of this project");
  }
  b = raw;
  memcpy(&b[300], "MMini Split Buddy - Copyright", 29);
  expect(!staged(b, false), "the name after a false start");
  expect(!staged(gz, false), "stored 1 MB gzip");
  expect(staged(gz4, false) != nullptr && !staged(gz4, true), "stored 4 MB gzip follows the vault");
  fakeFlash.readFailSector = start / 4096;
  expect(staged(gz, true) != nullptr, "unreadable stored image refused");
  fakeFlash.readFailSector = -1;
}

int main(int argc, char **argv) {
  if (argc == 5 && !strcmp(argv[1], "--back")) return back(argv[2], argv[3], argv[4]);
  if (argc == 4 && !strcmp(argv[1], "--reset")) return afterReset(argv[2], argv[3]);
  if (argc != 5) return 2;
  vaultCases();
  bothSides();
  powerCuts();
  policy(load(argv[1]), load(argv[2]), load(argv[3]));

  Config out;
  freshChip();
  put(OLD_A, settings("home"), 1);
  refresh(out);
  expect(vaultState() == VAULT_OK, "flash image for the 4 MB test");
  saveImage(argv[4]);

  printf("transition: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
