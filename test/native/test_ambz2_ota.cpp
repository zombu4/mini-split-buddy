// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of the RTL8720CF's network updates: the slot writer (ota_slot.h, upload.cpp), the boot guard and the
// automatic keep (guard_rules.h, boot_guard.cpp), the flash limits, the six-crash settings (boot.cpp) and the AC port
// (acuart.cpp), on a 2 MB NOR flash in RAM. Argument 1, if given: the built firmware.uf2, argument 2 the built
// image_firmware_is.0x010000.bin, argument 3 the built files' version. The test files carry release statements signed
// with the TEST keys (test_sign.h), and the build under test is one of those (MSB_TEST_KEYS). Build and run:
// sh test/native/run.sh
#include <Arduino.h>
#include <libretiny.h>
#include <string>
#include <vector>

// ------------------------------------------------------------------ Serial0 (LibreTiny), for acuart.cpp
#define SERIAL_DATA_7 0x0400
#define SERIAL_DATA_8 0x0600
#define SERIAL_PARITY_EVEN 0x0001
#define SERIAL_PARITY_ODD 0x0002
#define SERIAL_PARITY_NONE 0x0003
#define SERIAL_STOP_BIT_1 0x0010
#define SERIAL_STOP_BIT_2 0x0030
struct SerialStub {
  bool open = false, fails = false;
  unsigned long baud = 0;
  uint16_t config = 0;
  int rx = -1, tx = -1;
  std::string sent;
  void begin(unsigned long b, uint16_t c, int r, int t) { open = !fails; baud = b; config = c; rx = r; tx = t; }
  void end() { open = false; }
  explicit operator bool() const { return open; }
  int available() { return 0; }
  int read() { return -1; }
  size_t write(const uint8_t *d, size_t n) { sent.append(reinterpret_cast<const char *>(d), n); return n; }
  void flush() {}
};
static SerialStub Serial0;

#include "boot_guard.cpp"
#include "upload.cpp"
#include "acuart.cpp"
#include "boot.h"
#include "hal/ota_policy.h"
#include "onlineprefs.h"
#include "signing.h"
#include "hal/store.h"
#include "test_sign.h"

static bool downloading = false;  // online.h: a download holds the writer
bool onlineActive() { return downloading; }

uint32_t fake_ms = 1000;
EspStub ESP;
FakeLt fakeLt;

static int fails = 0, checks = 0;
static void expect(bool ok, const std::string &what) {
  checks++;
  if (!ok) { fails++; printf("FAIL: %s\n", what.c_str()); }
}

using namespace ambz2ota;

// ------------------------------------------------------------------ the SDK's flash calls (boot_flash.c)
static bool flashFails = false;  // no erase and no write takes effect
static int refusedWrites = 0;
static bool noHeap = false;  // the self test's RAM slot cannot be allocated
void *operator new[](size_t n, const std::nothrow_t &) noexcept {
  return noHeap && n == 0x5000 ? nullptr : malloc(n);
}
void operator delete[](void *p) noexcept { free(p); }
void operator delete[](void *p, size_t) noexcept { free(p); }
struct Op { char kind; uint32_t at, n; };
static std::vector<Op> ops;
static long powerAt = -1;  // the flash operation during which the power goes, -1 for never
static bool dead = false;  // the power is gone: nothing changes any more
static bool powerGoes(char kind, uint32_t at, uint32_t n) {
  ops.push_back({kind, at, n});
  if (powerAt >= 0 && static_cast<long>(ops.size()) - 1 == powerAt) {
    dead = true;
    return true;
  }
  return false;
}
struct flash_s { int unused; };
extern "C" {
flash_s lt_flash_obj;
int flash_stream_read(flash_s *, uint32_t at, uint32_t n, uint8_t *to) {
  memcpy(to, fakeLt.mem + at, n);
  return 1;
}
void flash_erase_sector(flash_s *, uint32_t at) {
  if (dead || flashFails) return;
  const bool cut = powerGoes('e', at, 4096);
  memset(fakeLt.mem + at, 0xFF, cut ? 2048 : 4096);
}
int flash_stream_write(flash_s *, uint32_t at, uint32_t n, uint8_t *from) {
  if (flashFails) {
    refusedWrites++;
    return 0;
  }
  if (dead) return 0;
  const bool cut = powerGoes('w', at, n);
  for (uint32_t i = 0; i < (cut ? n / 2 : n); i++) fakeLt.mem[at + i] &= from[i];
  return 1;
}
}

// ------------------------------------------------------------------ the rest of the firmware
BootMode gBootMode = BOOT_NORMAL;
static bool connected = false, httpSeen = false, flashing = false, rebootWanted = false;
static int prepared = 0;
bool netStaConnected() { return connected; }
bool diagHttpSeen() { return httpSeen; }
void diagPause(bool) {}
void prepareForFlashWrite() {
  flashing = true;
  prepared++;
  configHoldWrites(true);
}
bool flashWriteActive() { return flashing; }
void scheduleReboot(uint32_t) { rebootWanted = true; }

// ------------------------------------------------------------------ slots and images
static const uint32_t PUBLIC_SERIAL_AT = SERIAL_OFFSET;
static const uint32_t IMAGE = TEST_IMAGE_SIZE;

static void putImage(int slot, uint32_t serial) {
  uint8_t image[IMAGE];
  testImage(image, ambz2guard::keys(), serial);
  memset(fakeLt.mem + slotOffset(slot), 0xFF, SLOT_SIZE);
  memcpy(fakeLt.mem + slotOffset(slot), image, IMAGE);
}
static uint32_t serialOf(int slot) { return le32(fakeLt.mem + slotOffset(slot) + PUBLIC_SERIAL_AT); }

static void erasedChip() {
  memset(fakeLt.mem, 0xFF, sizeof(fakeLt.mem));
  ops.clear();
  powerAt = -1;
  dead = false;
}

// What a reset leaves of the guard's RAM: nothing.
static void forget() {
  using namespace ambz2guard;
  run = GuardState();
  health = Health();
  lifted = confirmedAtBoot = selfTestFailed = ran = otherScanned = keepFailed = false;
  otherText[0] = 0;
  if (writer) {
    delete writer;
    writer = nullptr;
  }
  error = "";
  ::wasCheckOnly = false;
  stopped = false;
  source = UploadSource();
  note = "";
  noHeap = flashFails = false;
  connected = httpSeen = flashing = rebootWanted = false;
  gBootMode = BOOT_NORMAL;
  configHoldWrites(false);
}

// The boot loader (design 24.1): of the slots it takes as valid, the one with the higher serial number.
static int loaderChoice() {
  ambz2guard::Flash &f = ambz2guard::flash();
  const bool one = slotLooksValid(f, ambz2guard::keys(), 1), two = slotLooksValid(f, ambz2guard::keys(), 2);
  if (one && two) return serialOf(2) > serialOf(1) ? 2 : 1;
  return one ? 1 : two ? 2 : 0;
}

// A start of the chip: the boot loader's choice, then the guard; a restart by the guard starts again.
static int boot(lt_reboot_reason_t reason = REBOOT_REASON_POWER) {
  for (int round = 0; round < 4; round++) {
    forget();
    fakeRunningSlot = loaderChoice();
    fake_ms = 1000;
    fakeChip.reason = reason;
    const int reboots = fakeChip.reboots;
    msbGuardBoot();
    if (fakeChip.reboots == reboots) return fakeRunningSlot;
    reason = REBOOT_REASON_SOFTWARE;
  }
  return -1;
}

// loop() passes, one per step, for ms milliseconds.
static void runFor(uint32_t ms, uint32_t step = 1000) {
  for (uint32_t t = 0; t < ms; t += step) {
    fake_ms += step;
    ambz2guard::loopStep();
  }
}
static void healthy() {
  connected = true;
  httpSeen = true;
}
static GuardRecord record() {
  GuardRecord r;
  loadGuard(ambz2guard::flash(), r);
  return r;
}
static bool imageWhole(int slot) { return slotPasses(ambz2guard::flash(), ambz2guard::keys(), slot); }

// ------------------------------------------------------------------ automatic keep
static void testKeep() {
  erasedChip();
  putImage(1, 10);
  expect(boot() == 1, "slot 1 runs");
  expect(fakeChip.watchdogMs == 20000, "the guard arms the watchdog");
  expect(!ambz2guard::state().confirmed && !ambz2guard::state().target && !ambz2guard::locked(),
         "first install: not confirmed, no target, not locked");
  healthy();
  runFor(599000);
  expect(!ambz2guard::state().confirmed, "not before 10 minutes");
  runFor(2000);
  expect(ambz2guard::state().confirmed && record().confirmed == 10, "kept after 10 healthy minutes");
  expect(fakeChip.reboots >= 0 && !rebootWanted, "without a restart");
  boot();
  expect(ambz2guard::state().confirmed, "still kept after a power cycle");

  // Each condition missing.
  for (int missing = 0; missing < 4; missing++) {
    erasedChip();
    putImage(1, 10);
    boot();
    healthy();
    if (missing == 0) gBootMode = BOOT_SAFE;
    if (missing == 1) connected = false;
    if (missing == 2) httpSeen = false;
    if (missing == 3) {
      runFor(300000);
      connected = false;
      runFor(2000);
      connected = true;
      runFor(599000 - 302000);
    } else {
      runFor(900000);
    }
    expect(!ambz2guard::state().confirmed, "not kept with condition " + std::to_string(missing) + " missing");
  }
  runFor(400000);
  expect(ambz2guard::state().confirmed, "after a loss, 10 minutes from the new join");

  // A station that joins late: 10 minutes from the join.
  erasedChip();
  putImage(1, 10);
  boot();
  httpSeen = true;
  runFor(200000);
  connected = true;
  runFor(590000);
  expect(!ambz2guard::state().confirmed, "a late join does not count from the start");
  runFor(12000);
  expect(ambz2guard::state().confirmed, "but from the join");
}

// A keep that does not succeed is tried again after a minute, not on every pass.
static void testKeepRetry() {
  erasedChip();
  putImage(1, 10);
  boot();
  healthy();
  noHeap = true;
  runFor(601000);
  std::string info = "{";
  ambz2guard::appendInfo(info);
  expect(!ambz2guard::state().confirmed && info.find("\"self_test_failed\":true") != std::string::npos,
         "no memory for the self test: not kept");
  noHeap = false;
  runFor(58000);
  expect(!ambz2guard::state().confirmed, "not at once");
  runFor(3000);
  info = "{";
  ambz2guard::appendInfo(info);
  expect(ambz2guard::state().confirmed && info.find("\"self_test_failed\":false") != std::string::npos,
         "kept a minute later");

  erasedChip();
  putImage(1, 10);
  boot();
  healthy();
  runFor(599000);
  flashFails = true;
  refusedWrites = 0;
  runFor(50000, 10);
  expect(!ambz2guard::state().confirmed && refusedWrites == 1, "a write that fails: not kept, tried once");
  ops.clear();
  flashFails = false;
  runFor(5000, 10);
  expect(!ambz2guard::state().confirmed && ops.empty(), "no flash call until the minute is over");
  runFor(10000);
  expect(ambz2guard::state().confirmed, "then kept");
}

// ------------------------------------------------------------------ trial and rollback
// Slot 1 holds the kept image 10, slot 2 the new image 11, which the loader takes.
static void newImage() {
  erasedChip();
  putImage(1, 10);
  boot();
  healthy();
  runFor(601000);
  putImage(2, 11);
  ops.clear();
}

static void testTrial() {
  newImage();
  expect(boot() == 2 && ambz2guard::state().trial() && ambz2guard::locked(), "the new image is on trial");
  const int reboots = fakeChip.reboots;
  runFor(598000);
  expect(fakeChip.reboots == reboots, "no restart before 10 minutes");
  runFor(2000);
  expect(fakeChip.reboots > reboots, "a trial that is not confirmed restarts itself");
  healthy();

  newImage();
  boot();
  healthy();
  const int before = fakeChip.reboots;
  runFor(605000);
  expect(ambz2guard::state().confirmed && !ambz2guard::locked() && fakeChip.reboots == before,
         "a healthy trial is kept and not restarted");

  // A station that needs a while to join still gets its 10 healthy minutes; one that joins late does not.
  newImage();
  boot();
  httpSeen = true;
  runFor(100000);
  connected = true;
  int count = fakeChip.reboots;
  runFor(602000);
  expect(ambz2guard::state().confirmed && fakeChip.reboots == count, "a join after 100 s: kept at 701 s");
  newImage();
  boot();
  runFor(130000);
  healthy();
  count = fakeChip.reboots;
  runFor(471000);
  expect(!ambz2guard::state().confirmed && fakeChip.reboots > count, "a join after 130 s: restarted at 10 minutes");

  // Three starts, the fourth rolls back; power-on starts count.
  newImage();
  ambz2boot::Record b;
  memset(&b, 0, sizeof(b));
  b.crashes = 5;
  b.clean.ok_day = 123;
  ambz2boot::seal(b);
  memcpy(fakeLt.mem + 0x1D2000, &b, sizeof(b));
  for (int i = 0; i < 3; i++)
    expect(boot(i ? REBOOT_REASON_WATCHDOG : REBOOT_REASON_POWER) == 2, "trial start " + std::to_string(i + 1));
  expect(boot() == 1, "the fourth start rolls back");
  expect(fakeLt.mem[SLOT2 + TYPE_OFFSET] == 0 && record().rolled == 11 && ambz2guard::state().confirmed &&
             !ambz2guard::locked(),
         "the new image is invalid, the old one runs kept");
  memcpy(&b, fakeLt.mem + 0x1D2000, sizeof(b));
  expect(ambz2boot::valid(b) && b.crashes == 0 && b.clean.ok_day == 123, "crash count cleared, clean records kept");

  // The other slot does not pass the full check: nothing is invalidated.
  newImage();
  boot();
  fakeLt.mem[SLOT1 + 0x4000 + HEADER_SIZE + 40] ^= 1;  // inside the second part
  boot();
  boot();
  expect(boot() == 2 && fakeLt.mem[SLOT2 + TYPE_OFFSET] == TYPE_FIRMWARE && record().noTarget == 1 &&
             !ambz2guard::locked(),
         "a damaged target: the new image stays, no target");
  const int r0 = fakeChip.reboots;
  runFor(700000);
  expect(fakeChip.reboots == r0, "and no timed restart");

  // A target without the guard's mark passes its hashes and is still no target: it could never be updated.
  newImage();
  {
    uint8_t image[IMAGE];
    testImage(image, ambz2guard::keys(), 10);
    memset(image + TEST_MARK_OFFSET, 0xFF, sizeof(MSB_GUARD_MARK));
    Hmac256 mac;
    mac.begin(HASH_KEY);
    mac.add(image + 0x4000, HEADER_SIZE + le32(image + 0x4000));
    mac.finish(image + 0x4000 + HEADER_SIZE + le32(image + 0x4000));
    memcpy(fakeLt.mem + SLOT1, image, IMAGE);
    expect(slotLooksValid(ambz2guard::flash(), ambz2guard::keys(), 1) && !imageWhole(1), "an unguarded image");
  }
  for (int i = 0; i < 3; i++) boot();
  expect(boot() == 2 && record().noTarget == 1 && fakeLt.mem[SLOT2 + TYPE_OFFSET] == TYPE_FIRMWARE,
         "is not rolled back to");

  // A lost record only starts a new trial.
  newImage();
  memset(fakeLt.mem + 0x1D3000, 0xFF, 0x2000);
  expect(boot() == 2 && ambz2guard::state().trial() && record().trialBoots == 1, "lost record: a new trial");

  // The loader ignores the cleared type byte and starts the rolled-back image again: never invalidated again.
  newImage();
  for (int i = 0; i < 4; i++) boot();
  fakeRunningSlot = 2;
  forget();
  const int r1 = fakeChip.reboots;
  msbGuardBoot();
  expect(fakeChip.reboots == r1 && record().rolled == 11 && !ambz2guard::locked(),
         "the running serial is the rolled-back one: no restart");
  runFor(700000);
  expect(fakeChip.reboots == r1, "nor a timed one");

  // An unknown running slot: nothing is touched.
  for (int slot : {0, 3}) {
    newImage();
    fakeRunningSlot = slot;
    forget();
    ops.clear();
    msbGuardBoot();
    healthy();
    runFor(700000);
    expect(ops.empty() && !ambz2guard::locked(), "running slot " + std::to_string(slot));
    uploadNew();
    uploadBegin(0, false);
    expect(uploadError().indexOf("slot is not known") >= 0 && ops.empty(), "no upload then");
  }
}

static void testKept() {
  newImage();
  boot();
  healthy();
  runFor(605000);  // image 11 is kept
  for (int i = 0; i < 10; i++) expect(boot(REBOOT_REASON_WATCHDOG) == 2, "failed start " + std::to_string(i + 1));
  expect(boot(REBOOT_REASON_WATCHDOG) == 1 && record().rolled == 11, "after ten the kept image is rolled back");
  expect(!ambz2guard::state().confirmed, "the older image proves itself anew");

  // Starts by power-on are not counted: a flickering supply takes no good image back.
  newImage();
  boot();
  healthy();
  runFor(605000);
  for (int i = 0; i < 30; i++) boot(REBOOT_REASON_POWER);
  expect(fakeRunningSlot == 2 && record().rolled == 0 && record().starts == 0, "power cuts roll nothing back");

  // Reaching 60 seconds, or a deliberate restart, clears the count.
  newImage();
  boot();
  healthy();
  runFor(605000);
  for (int i = 0; i < 30; i++) {
    boot(REBOOT_REASON_WATCHDOG);
    if (i % 8 == 7) runFor(61000);
  }
  expect(fakeRunningSlot == 2 && record().rolled == 0, "runs of 60 s clear the count");
  for (int i = 0; i < 30; i++) {
    ambz2boot::Record b;
    memset(&b, 0, sizeof(b));
    b.flags = ambz2boot::DELIBERATE;
    ambz2boot::seal(b);
    memcpy(fakeLt.mem + 0x1D2000, &b, sizeof(b));
    boot(REBOOT_REASON_SOFTWARE);
  }
  expect(fakeRunningSlot == 2 && record().rolled == 0, "deliberate restarts do not count");
}

// The power goes during each flash operation of the guard's boots in turn. Whatever it hits, the chip keeps starting a
// whole image and ends on the kept one, and the confirmed serial is not lost.
static void testGuardPowerCuts() {
  newImage();
  ops.clear();
  for (int i = 0; i < 5; i++) boot();
  const long total = static_cast<long>(ops.size());
  expect(total > 6, "a rollback writes flash");
  int bad = 0;
  for (long cut = 0; cut < total; cut++) {
    newImage();
    ops.clear();
    powerAt = cut;
    for (int i = 0; i < 5 && !dead; i++) boot();
    powerAt = -1;
    dead = false;
    for (int i = 0; i < 8; i++) boot();
    if (!(fakeRunningSlot == 1 && imageWhole(1) && record().confirmed == 10 && ambz2guard::state().confirmed)) bad++;
  }
  expect(bad == 0, "power cuts in the guard: " + std::to_string(bad) + " of " + std::to_string(total) + " end badly");
}

// ------------------------------------------------------------------ uploads
typedef std::vector<uint8_t> Bytes;

static Bytes statementFor(const Bytes &image, uint32_t number, uint8_t target = REL_TARGET_RTL,
                          const char *key = "TEST-ONLY-release.pem") {
  Sha256 body;
  body.add(&image[SECTOR], image.size() - SECTOR);
  uint8_t digest[32];
  imageDigest(image.data(), body, digest);
  return testStatement(target, number, image.size(), digest, key);
}

static Bytes fileWith(const Bytes &image, const Bytes &statement) {
  Bytes file(testBlockCount() * UF2_BLOCK);
  for (uint32_t i = 0; i < testBlockCount(); i++)
    testBlock(&file[i * UF2_BLOCK], image.data(), ambz2guard::keys(), i, statement.data());
  return file;
}

static const uint32_t NEXT = 0x020401FF;  // 2.4.1, above the running 2.4.0-rc1

static Bytes testFile(uint32_t serial, uint32_t number = NEXT) {
  Bytes image(IMAGE);
  testImage(image.data(), ambz2guard::keys(), serial);
  return fileWith(image, statementFor(image, number));
}

static Bytes testFileImage(uint32_t serial) {
  Bytes image(IMAGE);
  testImage(image.data(), ambz2guard::keys(), serial);
  return image;
}

static std::string upload(const Bytes &file, bool checkOnly = false, bool take = true) {
  uploadNew();
  uploadBegin(0, checkOnly);
  for (size_t at = 0; at < file.size(); at += 1436)
    uploadData(const_cast<uint8_t *>(&file[at]), file.size() - at < 1436 ? file.size() - at : 1436);
  uploadEnd();
  if (take) {
    const bool taken = uploadTake();
    if (!taken && !uploadError().length()) return "not taken";
  }
  return uploadError().s;
}

// A kept image 10 in slot 1, an older one in slot 2.
static void keptImage() {
  erasedChip();
  putImage(1, 10);
  boot();
  healthy();
  runFor(601000);
  putImage(2, 5);
  boot();
  ops.clear();
}

static void testUpload() {
  keptImage();
  expect(fakeRunningSlot == 1 && ambz2guard::state().confirmed, "image 10 runs");
  const Bytes file = testFile(20);
  expect(upload(file) == "", "a newer file is installed");
  expect(!memcmp(fakeLt.mem + SLOT2, testFileImage(20).data(), IMAGE), "slot 2 holds the image");
  bool inSlot = true;
  for (const Op &o : ops) inSlot = inSlot && o.at >= SLOT2 && o.at + o.n <= SLOT2 + SLOT_SIZE;
  expect(inSlot, "every write lands in the inactive slot");
  expect(ops.size() > 2 && ops.front().kind == 'e' && ops.front().at == SLOT2 && ops.back().kind == 'w' &&
             ops.back().at == SLOT2 && ops.back().n == 32,
         "the first sector is erased first, the signature written last");
  expect(boot() == 2 && ambz2guard::state().trial(), "it starts on trial");
  uploadNew();
  ops.clear();
  uploadBegin(0, false);
  expect(uploadError().indexOf("not confirmed") >= 0 && ops.empty(), "no upload while unconfirmed");
  expect(upload(testFile(30), true) == "" && ambz2guard::uploadWasCheckOnly() && ops.empty(),
         "but a check-only one, which writes nothing");

  keptImage();
  expect(upload(testFile(10)).find("older") != std::string::npos, "equal serial");
  expect(upload(testFile(9)).find("older") != std::string::npos, "older serial");
  expect(!slotLooksValid(ambz2guard::flash(), ambz2guard::keys(), 2), "the refused slot is not valid");
  expect(upload(testFile(9), true) == "", "a check has no serial rule");
  GuardRecord r = record();
  r.rolled = 40;
  storeGuard(ambz2guard::flash(), r);
  boot();
  expect(upload(testFile(40)).find("rolled back") != std::string::npos, "the rolled-back serial");

  // Abort, time-out, a request that fails after the file's end.
  keptImage();
  const Bytes f = testFile(20);
  uploadNew();
  uploadBegin(0, false);
  uploadData(const_cast<uint8_t *>(f.data()), 20 * UF2_BLOCK);
  uploadAbort();
  expect(rebootWanted && !slotLooksValid(ambz2guard::flash(), ambz2guard::keys(), 2) && fakeLt.mem[SLOT2] == 0xFF,
         "abort: first sector erased, restart");
  rebootWanted = false;
  runFor(3000);
  expect(!rebootWanted, "the scheduled restart is not put forward by the loop");
  expect(imageWhole(1) && loaderChoice() == 1, "the running image stays");

  keptImage();
  expect(upload(f, false, false) == "", "checked and not yet taken");
  expect(fakeLt.mem[SLOT2] == 0xFF && fakeLt.mem[SLOT2 + 31] == 0xFF, "without the signature");
  runFor(1000);
  expect(rebootWanted && !slotLooksValid(ambz2guard::flash(), ambz2guard::keys(), 2) && !uploadTake(),
         "never taken: erased at the next loop pass");

  keptImage();
  uploadNew();
  uploadBegin(0, false);
  uploadData(const_cast<uint8_t *>(f.data()), 20 * UF2_BLOCK);
  int feeds = fakeChip.watchdogFeeds;
  uploadData(const_cast<uint8_t *>(f.data()) + 20 * UF2_BLOCK, UF2_BLOCK);
  expect(fakeChip.watchdogFeeds > feeds, "the upload feeds the watchdog");
  fake_ms += 600000;
  feeds = fakeChip.watchdogFeeds;
  uploadData(const_cast<uint8_t *>(f.data()) + 21 * UF2_BLOCK, UF2_BLOCK);
  uploadData(const_cast<uint8_t *>(f.data()) + 22 * UF2_BLOCK, UF2_BLOCK);
  expect(fakeChip.watchdogFeeds == feeds && uploadError().indexOf("too long") >= 0, "and stops after 10 minutes");
  expect(!slotLooksValid(ambz2guard::flash(), ambz2guard::keys(), 2), "time-out: slot erased");

  // A second file that is denied, then a request that ends without a handler and without an abort.
  keptImage();
  uploadNew();
  uploadBegin(0, false);
  uploadData(const_cast<uint8_t *>(f.data()), 20 * UF2_BLOCK);
  uploadNew();
  uploadDeny("not authorized");
  uploadBegin(0, false);
  rebootWanted = false;
  runFor(1000);
  expect(rebootWanted, "the stopped services come back by a restart");
  rebootWanted = false;
  runFor(5000);
  expect(!rebootWanted, "asked for once");

  // A test build: its own firmware name and the statement's test flag, taken only when the request asks for one.
  keptImage();
  Keys other = ambz2guard::keys();
  other.firmware = other.testFirmware;
  Bytes image(IMAGE);
  testImage(image.data(), other, 20);
  const Bytes statement = statementFor(image, 0x02040100);
  Bytes test = fileWith(image, statement);
  testBlock(test.data(), image.data(), other, 0, statement.data());
  expect(upload(test).find("another firmware") != std::string::npos, "a test build is refused");
  expect(serialOf(2) == 5 && ops.empty(), "and nothing is written");
  auto send = [&](bool asked) {
    uploadNew();
    UploadSource from;
    from.testbuild = asked;
    uploadSource(from);
    uploadBegin(0, false);
    uploadData(test.data(), test.size());
    uploadEnd();
    return uploadTake();
  };
  expect(!send(false), "also with the request's other fields");
  expect(send(true), "with ?testbuild=1 it is installed: " + uploadError().s);
  keptImage();
  expect(upload(test) != "", "the next request has to ask again");

  // Power cut during each flash operation of an upload, then the boot loader: it takes a whole image.
  keptImage();
  upload(f);
  const long total = static_cast<long>(ops.size());
  int bad = 0;
  for (long cut = 0; cut < total; cut++) {
    keptImage();
    powerAt = cut;
    upload(f);
    powerAt = -1;
    dead = false;
    const int slot = loaderChoice();
    if (!slot || !imageWhole(slot)) bad++;
  }
  expect(total > 20 && bad == 0, "power cuts in an upload: " + std::to_string(bad) + " of " + std::to_string(total));

  // The writer's self test, and a writer on faulty flash.
  expect(writerSelfTest(ambz2guard::keys(), SELFTEST_STATEMENT_A, SELFTEST_STATEMENT_B), "self test");
  struct Faulty {
    RamSlot slot;
    int fault;
    bool read(uint32_t at, uint8_t *to, uint32_t n) { return slot.read(at, to, n); }
    bool erase(uint32_t at) { return fault == 1 && at % 0x2000 ? true : slot.erase(at); }
    bool write(uint32_t at, const uint8_t *from, uint32_t n) {
      uint8_t copy[4096];
      memcpy(copy, from, n);
      if (fault == 2 && at == SLOT2 + 0x1100) copy[0] = 0;
      if (fault == 3 && n == 32) return true;  // the signature is dropped
      return slot.write(at, copy, n);
    }
    void feed() {}
  };
  for (int fault = 1; fault <= 3; fault++)
    expect(!writerSelfTest<Faulty, RelVerify>(ambz2guard::keys(), SELFTEST_STATEMENT_A, SELFTEST_STATEMENT_B,
                                              [fault](RamSlot &s) { return Faulty{s, fault}; }),
           "self test fails on a faulty writer " + std::to_string(fault));

  // A broken verifier, wrong keys or wrong statements: the image is not kept.
  struct Yes { static const char *check(const uint8_t *, const uint8_t *) { return nullptr; } };
  struct No { static const char *check(const uint8_t *, const uint8_t *) { return "no"; } };
  auto same = [](RamSlot &s) { return s; };
  expect(!writerSelfTest<RamSlot, Yes>(ambz2guard::keys(), SELFTEST_STATEMENT_A, SELFTEST_STATEMENT_B, same),
         "self test fails on a verifier that takes everything");
  expect(!writerSelfTest<RamSlot, No>(ambz2guard::keys(), SELFTEST_STATEMENT_A, SELFTEST_STATEMENT_B, same),
         "self test fails on a verifier that takes nothing");
  Keys swapped = ambz2guard::keys();
  swapped.backup = swapped.release;
  expect(!writerSelfTest(swapped, SELFTEST_STATEMENT_A, SELFTEST_STATEMENT_B), "self test fails without the backup key");
  expect(!writerSelfTest(ambz2guard::keys(), SELFTEST_STATEMENT_B, SELFTEST_STATEMENT_B), "self test fails when statement A is not the release key's");
}

// ------------------------------------------------------------------ release statements
static std::string online(const Bytes &file, uint32_t expectNumber, bool offerPre = false) {
  uploadNew();
  UploadSource from;
  from.online = true;
  from.offerPre = offerPre;
  from.expect = expectNumber;
  uploadSource(from);
  uploadBegin(file.size(), false);
  uploadData(const_cast<uint8_t *>(file.data()), file.size());
  uploadEnd();
  uploadTake();
  return uploadError().s;
}

static const char *preflight(const Bytes &file, uint32_t number) {
  uploadNew();
  UploadSource from;
  from.online = true;
  from.expect = number;
  uploadSource(from);
  return uploadPreflight(file.data(), &file[(file.size() / UF2_BLOCK - 16) * UF2_BLOCK], file.size());
}

static void testStatements() {
  Bytes image = testFileImage(20);
  const Bytes good = statementFor(image, NEXT);
  auto refused = [&](const Bytes &file, const char *why, const char *what) {
    for (bool checkOnly : {false, true}) {
      keptImage();
      const std::string got = upload(file, checkOnly);
      expect(got.find(why) != std::string::npos, std::string(what) + (checkOnly ? " (check): " : ": ") + got);
      expect(imageWhole(1) && loaderChoice() == 1, std::string(what) + ": the running image stays");
    }
  };
  // What is refused at block 0 never erases anything.
  auto early = [&](const Bytes &file, const char *why, const char *what) {
    keptImage();
    const std::string got = upload(file);
    expect(got.find(why) != std::string::npos && ops.empty(), std::string(what) + " before any erase: " + got);
  };
  keptImage();
  expect(upload(fileWith(image, statementFor(image, NEXT, REL_TARGET_RTL, "TEST-ONLY-backup.pem"))) == "",
         "the backup key signs too");
  early(fileWith(image, Bytes(RELSIG_SIZE, 0)), "no release signature", "unsigned");
  Bytes bad = good;
  bad[RELSIG_SIGNED + 5] ^= 1;
  early(fileWith(image, bad), "does not verify", "a changed signature");
  bad = good;
  bad[13] ^= 1;
  early(fileWith(image, bad), "does not verify", "a changed number");
  early(fileWith(image, statementFor(image, NEXT, REL_TARGET_ESP4M)), "other", "another target");
  early(fileWith(image, statementFor(image, NEXT, REL_TARGET_SELFTEST)), "other", "the self test's target");
  Bytes body = fileWith(image, good);
  body[40 * UF2_BLOCK + 32 + 7] ^= 1;
  refused(body, "", "one bit of the body");
  // Older, equal and pre-release, manual and online.
  keptImage();
  expect(upload(testFile(20, 0x020300FF)).find("older") != std::string::npos && ops.empty(), "an older release");
  keptImage();
  expect(upload(testFile(20, 0x02040001)) == "", "the running release again, by hand");
  keptImage();
  expect(upload(testFile(20, 0x02040002)) == "" && uploadNote(), "a newer pre-release by hand, with a note");
  keptImage();
  expect(upload(testFile(20, 0x02040100)).find("test build") != std::string::npos, "a test build without ?testbuild=1");
  keptImage();
  expect(online(testFile(20), NEXT) == "", "online: the release that was checked");
  keptImage();
  expect(online(testFile(20), 0x020402FF) != "" && ops.empty(), "online: not the release that was checked");
  keptImage();
  expect(online(testFile(20, 0x02040001), 0x02040001, true) != "" && ops.empty(), "online: not newer");
  keptImage();
  expect(online(testFile(20, 0x02040002), 0x02040002) != "" && ops.empty(), "online: pre-releases not offered");
  keptImage();
  expect(online(testFile(20, 0x02040002), 0x02040002, true) == "", "online: pre-releases offered");

  // What is looked at before an online download erases anything.
  keptImage();
  const Bytes f = fileWith(image, good);
  expect(!preflight(f, NEXT) && ops.empty(), "preflight passes a good file");
  expect(preflight(f, 0x020402FF) != nullptr, "preflight: another release");
  expect(preflight(testFile(10), NEXT) != nullptr, "preflight: an older serial number");
  Bytes shortened(f.begin(), f.end() - UF2_BLOCK);
  expect(preflight(shortened, NEXT) != nullptr && ops.empty(), "preflight: another length");

  // A download holds its writer over loop passes.
  keptImage();
  downloading = true;
  uploadNew();
  uploadBegin(0, false);
  uploadData(const_cast<uint8_t *>(f.data()), 20 * UF2_BLOCK);
  runFor(3000);
  uploadData(const_cast<uint8_t *>(f.data()) + 20 * UF2_BLOCK, f.size() - 20 * UF2_BLOCK);
  uploadEnd();
  expect(uploadTake() && !uploadError().length() && !rebootWanted, "the loop keeps a download's writer");
  downloading = false;
}

// ------------------------------------------------------------------ "Require signed firmware" (design 23.12)
// A kept image on a chip whose switch sector says that the check is off.
static void keptOff() {
  keptImage();
  OnlinePrefs p;
  p.unsignedAllowed = true;
  onlinePrefsSave(p);
  ops.clear();
}

static void testSigningSwitch() {
  const Bytes none(RELSIG_SIZE, 0);
  auto unsignedFile = [&](uint32_t serial) {
    Bytes image = testFileImage(serial);
    return fileWith(image, none);
  };
  auto steps = [](lt_reboot_reason_t reason) {
    const char *why = nullptr;
    signingForget();  // the run before this one has ended: nothing of it is in RAM
    expect(signingRequestOff(why) == 200, "the request");
    fakeChip.reason = reason;
    fake_ms = 1000;
    signingBegin();
    return signingConfirmOff(why) == 200;
  };

  // On trial the settings are locked, and a request left in flash is taken out all the same.
  newImage();
  boot();
  const char *why = nullptr;
  expect(ambz2guard::state().trial() && signingRequestOff(why) == 409, "on trial: no request");
  OnlinePrefs left;
  left.offPending = true;
  expect(onlinePrefsSave(left, true), "a request in flash");
  signingBegin();
  expect(!onlinePrefsLoad().offPending && signingConfirmOff(why) == 409 && signingRequired(), "on trial: not taken");

  for (lt_reboot_reason_t reason : {REBOOT_REASON_SOFTWARE, REBOOT_REASON_WATCHDOG, REBOOT_REASON_DEBUGGER,
                                    REBOOT_REASON_UNKNOWN}) {
    keptImage();
    onlinePrefsErase();
    expect(!steps(reason) && signingRequired(), "only a power-on counts");
  }
  keptImage();
  onlinePrefsErase();
  expect(upload(unsignedFile(20)).find("no release signature") != std::string::npos && ops.empty(), "on: refused");
  keptImage();
  expect(steps(REBOOT_REASON_POWER) && !signingRequired(), "off after a power-on");

  expect(upload(unsignedFile(20)) == "" && serialOf(2) == 20 && uploadNote(), "off: an unsigned file is installed");
  expect(boot() == 2 && ambz2guard::state().trial(), "and starts on trial, as any image");
  keptOff();
  expect(upload(testFile(20, 0x020300FF)) == "", "off: an older version");
  keptOff();
  expect(upload(unsignedFile(20), true) == "" && ambz2guard::uploadWasCheckOnly() && ops.empty(), "off: check only");
  // A download is signed, newer and this firmware, whatever the switch says.
  keptOff();
  expect(online(unsignedFile(20), NEXT).find("no release signature") != std::string::npos && ops.empty(),
         "off: an unsigned download is refused");
  keptOff();
  const Bytes f = unsignedFile(20);
  expect(preflight(f, NEXT) != nullptr && ops.empty(), "off: the preflight refuses it");
  keptOff();
  expect(online(testFile(20), NEXT) == "" && !strstr(uploadNote() ? uploadNote() : "", "checking is off"),
         "off: a signed release is downloaded as with the check on");
  keptOff();
  expect(preflight(testFile(9), NEXT) != nullptr && ops.empty(), "off: the preflight keeps the serial number rule");
  keptOff();
  expect(online(testFile(20, 0x020300FF), 0x020300FF) != "" && ops.empty(), "off: no older download");
  // The checks of the file and the image stay.
  keptOff();
  Bytes hurt = unsignedFile(20);
  hurt[65 * UF2_BLOCK + 32 + 0x70] ^= 1;  // image byte 0x4070, under the second part's hash
  expect(upload(hurt) != "" && loaderChoice() == 1 && imageWhole(1) && upload(hurt, true) != "",
         "off: a damaged image is still refused");
  keptOff();
  Bytes chip = unsignedFile(20);
  chip[28] ^= 1;  // the family id of block 0
  expect(upload(chip).find("another chip") != std::string::npos && ops.empty(), "off: another chip");

  // An older and an equal build of this firmware: the running image is made invalid, or the loader would keep it.
  for (uint32_t serial : {9u, 10u}) {
    keptOff();
    expect(upload(unsignedFile(serial)) == "" && loaderChoice() == 2 && !slotLooksValid(ambz2guard::flash(), ambz2guard::keys(), 1),
           "off: an older or equal build is installed");
    expect(uploadNote() && strstr(uploadNote(), "does not roll back"), "and the answer says so");
    expect(boot() == 2 && !ambz2guard::state().trial() && !ambz2guard::locked(), "it starts, without a trial");
    healthy();
    runFor(601000);
    expect(ambz2guard::state().confirmed && upload(unsignedFile(30)) == "", "it is kept and takes the next update");
  }
  keptOff();
  expect(upload(unsignedFile(20)) == "" && slotLooksValid(ambz2guard::flash(), ambz2guard::keys(), 1) &&
             !strstr(uploadNote(), "roll back"),
         "off: a newer build keeps the running image as its way back");

  // A build that was rolled back and is installed again is on trial again.
  keptOff();
  GuardRecord r = record();
  r.rolled = 20;
  expect(storeGuard(ambz2guard::flash(), r), "a rolled-back build on record");
  boot();
  expect(upload(unsignedFile(20)) == "" && record().rolled == 0, "off: the rolled-back build is taken");
  expect(boot() == 2 && ambz2guard::state().trial(), "and is on trial");

  // Another firmware of this chip: no guard mark, other tags, any serial number.
  auto foreignFile = [&](uint32_t serial) {
    Bytes image = testFileImage(serial);
    memset(image.data() + TEST_MARK_OFFSET, 0, sizeof(MSB_GUARD_MARK) + 1);
    Hmac256 mac;
    mac.begin(HASH_KEY);
    mac.add(image.data() + 0x4000, HEADER_SIZE + le32(image.data() + 0x4000));
    mac.finish(image.data() + 0x4000 + HEADER_SIZE + le32(image.data() + 0x4000));
    Keys other = ambz2guard::keys();
    other.board = "another-board";
    other.firmware = "another-firmware";
    Bytes file = fileWith(image, none);
    testBlock(file.data(), image.data(), other, 0, none.data());
    return file;
  };
  keptImage();
  onlinePrefsErase();
  expect(upload(foreignFile(3)) != "" && ops.empty(), "on: another firmware is refused");
  keptOff();
  expect(online(foreignFile(20), NEXT) != "" && ops.empty() && preflight(foreignFile(20), NEXT) != nullptr,
         "off: another firmware is not downloaded");
  for (uint32_t serial : {3u, 20u}) {
    keptOff();
    expect(upload(foreignFile(serial)) == "" && serialOf(2) == serial, "off: another firmware is installed");
    expect(loaderChoice() == 2 && !slotLooksValid(ambz2guard::flash(), ambz2guard::keys(), 1),
           "off: the loader starts it, and it does not roll back");
    expect(uploadNote() && strstr(uploadNote(), "does not roll back"), "and the answer says so");
  }
  keptOff();
  expect(upload(foreignFile(3), true) == "" && ops.empty() && strstr(uploadNote(), "not Mini Split Buddy"),
         "off: check only names another firmware");
  Bytes broken = foreignFile(3);
  broken[65 * UF2_BLOCK + 32 + 0x70] ^= 1;
  keptOff();
  expect(upload(broken) != "" && loaderChoice() == 1 && imageWhole(1), "off: a broken foreign image is refused");
  keptImage();
  onlinePrefsErase();
  expect(upload(broken) != "" && loaderChoice() == 1 && imageWhole(1), "on: a broken foreign image is refused");

  // The power goes during any flash operation of such an install: the loader still finds an image.
  keptOff();
  upload(foreignFile(3));
  const size_t steps_ = ops.size();
  bool bootable = steps_ > 3;
  for (size_t cut = 0; cut < steps_; cut++) {
    keptOff();
    powerAt = static_cast<long>(cut);
    upload(foreignFile(3));
    powerAt = -1;
    dead = false;
    bootable = bootable && loaderChoice() != 0;
  }
  expect(bootable, "off: a power cut never leaves both slots invalid");
  expect(writerSelfTest(ambz2guard::keys(), SELFTEST_STATEMENT_A, SELFTEST_STATEMENT_B), "off: the self test still verifies");

  keptOff();
  expect(signingRequireOn(why) == 200 && signingRequired(), "on again");
  expect(upload(unsignedFile(20)).find("no release signature") != std::string::npos && ops.empty(), "refused again");
}

// ------------------------------------------------------------------ the real built file
static Bytes load(const char *path) {
  Bytes b;
  if (FILE *f = fopen(path, "rb")) {
    int c;
    while ((c = fgetc(f)) != EOF) b.push_back(static_cast<uint8_t>(c));
    fclose(f);
  }
  return b;
}

static void testRealFile(const char *uf2Path, const char *imagePath) {
  const Bytes file = load(uf2Path), image = load(imagePath);
  expect(file.size() > 1000000 && file.size() % UF2_BLOCK == 0 && image.size() > 500000, "the built files are there");
  if (file.size() < 1000000) return;

  keptImage();
  expect(upload(file) == "", "the built UF2 is accepted: " + uploadError().s);
  expect(!memcmp(fakeLt.mem + SLOT2, image.data(), image.size()), "slot 2 holds the built image");
  expect(imageWhole(2), "which passes the full check");
  keptImage();
  expect(upload(file, true) == "" && ops.empty(), "check-only passes it: " + uploadError().s);

  // Blocks of the image bytes: the data part starts at block 1, the header part after it.
  uint32_t headerStart = 0;
  for (uint32_t i = 2; i < file.size() / UF2_BLOCK; i++)
    if (le32(&file[i * UF2_BLOCK] + 8) & 0x8000) { headerStart = i; break; }
  auto byteAt = [&](Bytes &f, uint32_t at) -> uint8_t & {
    const uint32_t block = at < SECTOR ? headerStart + at / 256 : 1 + at / 256;
    return f[block * UF2_BLOCK + 32 + at % 256];
  };
  auto refused = [&](const Bytes &f, const char *what) {
    for (bool checkOnly : {false, true}) {
      keptImage();
      const std::string why = upload(f, checkOnly);
      expect(why != "" && why != "not taken", std::string(what) + (checkOnly ? " (check)" : "") + " refused");
      expect(imageWhole(1) && loaderChoice() == 1, std::string(what) + ": the running image stays");
    }
  };
  const uint32_t blocks = file.size() / UF2_BLOCK;
  Bytes m(file.begin(), file.end() - 40 * UF2_BLOCK);
  refused(m, "truncated");
  m = file; m[28] ^= 1; refused(m, "wrong family");
  auto tagByte = [&](const char *text) {
    Bytes f = file;
    for (size_t i = 32; i + strlen(text) < UF2_BLOCK; i++)
      if (!memcmp(&f[i], text, strlen(text))) { f[i] ^= 1; break; }
    return f;
  };
  refused(tagByte("generic-rtl8720cf"), "wrong board");
  refused(tagByte("minisplitbuddy-rtl"), "wrong name");
  m = file;
  for (int i = 0; i < 512; i++) std::swap(m[100 * UF2_BLOCK + i], m[101 * UF2_BLOCK + i]);
  refused(m, "block out of order");
  m = file; putLe32(&m[200 * UF2_BLOCK + 12], SLOT_SIZE); refused(m, "address past the slot");
  m = file;
  {
    uint8_t *b = &m[300 * UF2_BLOCK];
    putLe32(b + 8, le32(b + 8) | 0x8000);
    const uint8_t patch[4] = {0, 0, 0, 0};
    testTag(b + 32 + 256, 0xB948DE, patch, 4);
  }
  refused(m, "binpatch");
  m = file;
  for (uint32_t at = 0; at + 16 < image.size(); at++)
    if (!memcmp(&image[at], MSB_GUARD_MARK, 16)) byteAt(m, at) = 'X';
  refused(m, "no marker");
  keptImage();
  expect(upload(m).find("no boot guard") != std::string::npos, "with that reason");
  const uint32_t second = 0x4000, third = HEADER_OFFSET + le32(&image[HEADER_OFFSET + 4]) + le32(&image[second + 4]);
  for (uint32_t at : {0x0u, 0x120u, 0x200u, 0x2000u, second + 0x100, third + 0x100,
                      static_cast<uint32_t>(third + HEADER_SIZE + le32(&image[third]))}) {
    m = file;
    byteAt(m, at) ^= 1;
    char name[40];
    snprintf(name, sizeof(name), "one bit at 0x%X of %u blocks", static_cast<unsigned>(at), static_cast<unsigned>(blocks));
    refused(m, name);
  }
}

// ------------------------------------------------------------------ settings on trial and after six crashes
static bool save(const char *ssid) {
  strcpy(cfg.wifi_ssid, ssid);
  return configSave();
}

static void testSettings() {
  keptImage();
  configDefaults(cfg);
  strcpy(cfg.wifi_ssid, "home");
  strcpy(cfg.wifi_pass, "password1");
  strcpy(cfg.web_user, "me");
  strcpy(cfg.web_pass, "secret");
  cfg.aux_enabled = 0;
  expect(configSave(), "settings saved by the kept image");
  const Bytes before(fakeLt.mem + 0x1D0000, fakeLt.mem + 0x1D2000);

  // Six crashes: stored network and login, everything else default.
  bootSettings(BOOT_SAFE_DEFAULTS);
  expect(!strcmp(cfg.wifi_ssid, "home") && !strcmp(cfg.wifi_pass, "password1") && !strcmp(cfg.web_user, "me") &&
             !strcmp(cfg.web_pass, "secret") && cfg.aux_enabled == 1,
         "six crashes keep Wi-Fi and web login");

  putImage(2, 11);
  boot();
  bootSettings(BOOT_NORMAL);
  expect(ambz2guard::locked() && hal::ota_policy::settingsLocked() && hal::ota_policy::settingsRefusal(),
         "locked on trial");
  expect(!save("other"), "no save");
  expect(!memcmp(before.data(), fakeLt.mem + 0x1D0000, before.size()), "settings sectors unchanged");
  for (int i = 0; i < 3; i++) boot();
  bootSettings(BOOT_NORMAL);
  expect(fakeRunningSlot == 1 && !strcmp(cfg.wifi_ssid, "home") &&
             !memcmp(before.data(), fakeLt.mem + 0x1D0000, before.size()),
         "after the rollback the older image reads them");

  keptImage();
  configDefaults(cfg);
  configSave();
  putImage(2, 11);
  boot();
  bootSettings(BOOT_NORMAL);
  // The firmware's own change on trial (a detected protocol): held, then saved by the keep.
  cfg.protocol = 2;
  cfg.proto_detected = 1;
  expect(!configSaveOwn(), "the firmware's own save is held on trial");
  healthy();
  runFor(605000);
  std::unique_ptr<Config> stored(new Config);
  expect(ambz2guard::state().confirmed && configReadStored(*stored) && stored->protocol == 2 &&
             stored->proto_detected == 1,
         "and written when the image is kept");

  // A keep with nothing changed writes no settings.
  keptImage();
  configDefaults(cfg);
  configSave();
  putImage(2, 11);
  boot();
  bootSettings(BOOT_NORMAL);
  const uint32_t written = configWriteCount();
  healthy();
  runFor(605000);
  expect(ambz2guard::state().confirmed && configWriteCount() == written, "nothing held, nothing written");

  keptImage();
  configDefaults(cfg);
  configSave();
  putImage(2, 11);
  boot();
  bootSettings(BOOT_NORMAL);
  hal::ota_policy::liftSettingsLock();
  expect(!ambz2guard::locked() && save("button"), "the factory reset button lifts the lock");
  boot();
  bootSettings(BOOT_NORMAL);
  healthy();
  runFor(605000);
  expect(ambz2guard::state().confirmed && save("kept"), "a kept image saves");
  // The other slot's version is the whole one behind the mark; the self test's "0" (the test image has that one, as a
  // build does, at a lower address) is not a version.
  static const char OTHER[] = MSB_GUARD_MARK "2.3.0";
  memcpy(fakeLt.mem + slotOffset(1) + 0x5000, OTHER, sizeof(OTHER));
  std::string info = "{";
  ambz2guard::appendInfo(info);
  expect(info.find("\"slot\":2") != std::string::npos && info.find("\"version\":\"" FW_VERSION "\"") != std::string::npos &&
             info.find("\"other_version\":\"2.3.0\"") != std::string::npos && info.find("\"confirmed\":true") != std::string::npos,
         "info: " + info);
  expect(!hal::ota_policy::uploadRefusal(cfg) == (cfg.web_user[0] != 0), "an upload needs a web login");
  memset(fakeLt.mem + slotOffset(1) + 0x5000, 0xFF, sizeof(OTHER));
  boot();
  info = "{";
  ambz2guard::appendInfo(info);
  expect(info.find("\"other_version\":null") != std::string::npos, "the self test's mark alone: " + info);
}

// ------------------------------------------------------------------ flash limits and the AC port
static void testLimits() {
  erasedChip();
  putImage(1, 10);
  boot();
  ops.clear();
  ambz2guard::Flash &f = ambz2guard::flash();
  uint8_t word[4] = {0, 0, 0, 0};
  int allowed = 0;
  for (uint32_t at = 0; at < FakeLt::SIZE; at += SECTOR)
    if (!(at >= SLOT2 && at < SLOT2 + SLOT_SIZE) && !(at >= 0x1D2000 && at < 0x1D5000)) allowed += f.erase(at) || f.write(at, word, 4);
  expect(allowed == 0 && ops.empty(), "nothing outside the other slot and the guard's sectors");
  expect(!f.erase(SLOT1) && !f.write(SLOT1, word, 4) && f.write(SLOT1 + TYPE_OFFSET, word, 4),
         "of the running slot only the type byte");
}

static void testUart() {
  configDefaults(cfg);
  const LineSettings midea = {9600, 8, 'N', 1}, aux = {4800, 8, 'E', 1};
  expect(acUartOpen(midea) && Serial0.rx == 13 && Serial0.tx == 14 && Serial0.baud == 9600 &&
             Serial0.config == (SERIAL_DATA_8 | SERIAL_PARITY_NONE | SERIAL_STOP_BIT_1),
         "UART0 on PA13 / PA14");
  expect(acUartCanSend() && acUartDescribe().s == "HW UART0 RX PA13 TX PA14 9600 8N1", "described");
  expect(acUartOpen(aux) && Serial0.config == (SERIAL_DATA_8 | SERIAL_PARITY_EVEN | SERIAL_STOP_BIT_1), "8E1");
  cfg.invert = 1;
  expect(!acUartOpen(midea) && !acUartActive() && acUartError()[0], "no inversion");
  cfg.invert = 0;
  Serial0.fails = true;
  expect(!acUartOpen(midea) && !acUartCanSend(), "a port that does not open");
}

int main(int argc, char **argv) {
  testKeep();
  testKeepRetry();
  testTrial();
  testKept();
  testGuardPowerCuts();
  testUpload();
  testStatements();
  testSettings();
  testSigningSwitch();
  testLimits();
  testUart();
  if (argc > 2) testRealFile(argv[1], argv[2]);
  else printf("the built UF2: not run (build env rtl8720cf_testkeys first)\n");
  printf("ambz2 updates: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
