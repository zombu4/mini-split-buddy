// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of signed updates: upload.cpp and imagecheck.cpp with the TEST keys. Use: test_signed_esp <4 MB gzip> <the same signed by tools/relsign.py as release 2.4.1>
// <prefix of make_foreign.py's files> [the raw firmware.bin of env esp8266_4m_testkeys]
#include <ArduinoOTA.h>
#include <Updater.h>
#include "diag.h"
#include "imagecheck.h"
#include "onlineprefs.h"
#include "signing.h"
#include "upload.h"
#include "vault_test.h"
#include "test_sign.h"

uint32_t fake_ms = 1000;
EspStub ESP;
BootMode gBootMode = BOOT_NORMAL;

static bool flashing = false;
void scheduleReboot(uint32_t) {}
void prepareForFlashWrite() {
  flashing = true;
  configHoldWrites(true);
}
bool flashWriteActive() { return flashing; }
void closeConnections() {}
void diagPause(bool) {}
void diagHeapSample() {}

static bool smallSketch = false;  // a real raw image needs more room beside it than the stub's usual sketch leaves

static void freshChip() {
  blank();
  if (smallSketch) fakeFlash.sketchSize = 0x10000;
  flashchip->chip_size = fakeFlash.headerSize = 0x400000;
  flashing = false;
  configHoldWrites(false);
  eboot_command_clear();
  Update = UpdaterClass();
}

static bool staged() {
  eboot_command cmd;
  return eboot_command_read(&cmd) == 0;
}

// gzip_fw.py's file with a statement for number behind it, as tools/relsign.py attaches one.
static Bytes signedFile(const Bytes &built, uint32_t number, uint8_t target = REL_TARGET_ESP4M,
                        const char *key = "TEST-ONLY-release.pem") {
  br_sha256_context sha;
  uint8_t digest[32];
  br_sha256_init(&sha);
  br_sha256_update(&sha, built.data(), 16);
  br_sha256_update(&sha, built.data() + 24, built.size() - 24);
  br_sha256_out(&sha, digest);
  const Bytes statement = testStatement(target, number, built.size(), digest, key);
  Bytes out(built);
  out.insert(out.end(), statement.begin(), statement.end());
  out.insert(out.end(), built.end() - 4, built.end());
  const uint32_t length = out.size() - 28;
  uint32_t crc = 0xffffffff;  // the core's crc32()
  for (size_t i = 24; i < out.size(); i++) {
    crc ^= static_cast<uint32_t>(out[i]) << 24;
    for (int b = 0; b < 8; b++) crc = crc & 0x80000000u ? (crc << 1) ^ 0x04c11db7u : crc << 1;
  }
  for (int i = 0; i < 4; i++) {
    out[16 + i] = static_cast<uint8_t>(length >> 8 * i);
    out[20 + i] = static_cast<uint8_t>(crc >> 8 * i);
  }
  return out;
}

static bool checkingOff = false;  // "Require signed firmware" switched off (test_signing.cpp has the way there)
static void applySwitch() {
  if (!checkingOff) return;
  OnlinePrefs p;
  p.unsignedAllowed = true;
  onlinePrefsSave(p);
}

// One request with one file, as web.cpp makes it; "" if the file was taken, else the reason.
static std::string send(Bytes file, const UploadSource &from = UploadSource(), size_t piece = 2048) {
  freshChip();
  applySwitch();
  uploadNew();
  uploadSource(from);
  uploadBegin(file.size() + 200, false);
  for (size_t i = 0; i < file.size(); i += piece)
    uploadData(&file[i], file.size() - i < piece ? file.size() - i : piece);
  uploadEnd();
  const bool command = staged(), take = uploadTake();
  expect(command == take && take == !uploadError().length(), "a command for eboot exactly for a file that is taken");
  return uploadError().s;
}

static UploadSource onlineFrom(uint32_t expected, bool offerPre = false) {
  UploadSource s;
  s.online = true;
  s.expect = expected;
  s.offerPre = offerPre;
  return s;
}

static bool ota(Bytes file) {
  freshChip();
  applySwitch();
  Update.begin(file.size(), U_FLASH);
  ArduinoOTA.command = U_FLASH;
  otaStarted(U_FLASH);
  if (!Update.isRunning()) return false;
  Update.write(file.data(), file.size());
  otaProgress(file.size(), file.size());
  const bool ended = Update.end() && staged();
  if (ended) otaEnded();
  return ended && staged();
}

// Refused on the Update page and over ArduinoOTA, with nothing handed to eboot.
static void refused(const Bytes &file, const std::string &what) {
  const std::string got = send(file);
  expect(got != "" && !staged(), ("off: refused, " + what).c_str());
  expect(!ota(file) && !staged(), ("off: ArduinoOTA refuses it, " + what).c_str());
}

static void putLe32(Bytes &b, size_t at, uint32_t v) {
  for (int i = 0; i < 4; i++) b[at + i] = static_cast<uint8_t>(v >> 8 * i);
}

// A damaged plain gzip file of another project: the whole stream is unpacked and held to the trailer.
static void testDamagedGzip(const std::string &prefix) {
  for (const char *name : {"dynamic.gz", "stored.gz", "far.gz", "edge.gz", "fields.gz"}) {
    const Bytes good = load((prefix + "." + name).c_str());
    const std::string is = std::string(", ") + name;
    const size_t n = good.size();
    uint32_t isize = 0;
    for (int i = 0; i < 4; i++) isize |= static_cast<uint32_t>(good[n - 4 + i]) << 8 * i;
    Bytes b = good;
    b[n / 2] ^= 1;
    refused(b, "a flipped bit in the middle" + is);
    b = good;
    b.erase(b.begin() + n / 3, b.begin() + 2 * (n / 3));
    refused(b, "the middle third missing" + is);
    b.assign(good.begin(), good.begin() + n / 2);
    refused(b, "the second half missing" + is);
    b = good;
    b[n - 8] ^= 1;
    refused(b, "a wrong CRC32" + is);
    for (uint32_t size : {16u, isize - 1, isize + 1, 0u}) {
      b = good;
      putLe32(b, n - 4, size);
      refused(b, "a wrong ISIZE" + is);
    }
    b = good;
    b.insert(b.end() - 8, 0);
    refused(b, "a byte between the stream and its trailer" + is);
    expect(send(good) == "" && ota(good), ("off: and the file itself is taken" + is).c_str());
  }
}

// A raw image of a boot loader and an application, cut around the application's first bytes.
static void testCutBoot(const Bytes &whole) {
  for (size_t cut : {2048u, 4096u, 4097u, 4100u, 4104u, 4105u, 4111u, 4112u}) {
    const Bytes part(whole.begin(), whole.begin() + cut);
    refused(part, "a boot loader and application cut to " + std::to_string(cut));
  }
  expect(send(whole) == "" && ota(whole), "off: the whole of it is taken");
}

// Where the walk keeps what it unpacks: 36 KB of free flash just below the stored upload, above the first megabyte and
// the running sketch, and nothing else.
static void testUnpacking(const Bytes &gz) {
  auto at = [&](uint32_t start, int failErase, int failRead, uint32_t sketch) {
    freshChip();
    fakeFlash.sketchSize = sketch;
    Bytes padded = gz;
    padded.resize((gz.size() + 3) & ~3u, 0xff);
    memcpy(fakeFlash.mem + start, padded.data(), padded.size());
    fakeFlash.eraseFailSector = failErase;
    fakeFlash.readFailSector = failRead;
    fakeYields = FakeYields();
    const char *why = imageForeignError(start, gz.size(), 0x400000, 2);
    return std::string(why ? why : "");
  };
  const uint32_t START = 0x280000, ROOM = 9 * 4096;
  expect(at(START, -1, -1, 0x80000) == "", "a plain gzip of 250 KB");
  expect(untouched(0, START - ROOM) && untouched(START, 0x400000), "nothing outside the 36 KB below the upload");
  expect(!untouched(START - ROOM, START) && fakeYields.most <= 1, "which are used, with a yield for every erase");
  expect(at(START, (START - ROOM) / 4096 + 3, -1, 0x80000) != "", "an erase that fails refuses");
  expect(at(START, -1, (START - ROOM) / 4096 + 3, 0x80000) != "", "a read back that fails refuses");
  for (uint32_t low : {0x100000u + ROOM - 4096, 0x40000u}) {
    expect(at(low, -1, -1, 0x80000).find("no room") != std::string::npos && untouched(0, 0x400000),
           "no room above the first megabyte: refused, not skipped");
  }
  expect(at(0x100000 + ROOM, -1, -1, 0x80000) == "", "the lowest place it can be stored");
  expect(at(START, -1, -1, START - ROOM + 4096).find("no room") != std::string::npos && untouched(0, 0x400000),
         "never over the running sketch");
}

// Over ArduinoOTA Updater has written the chip's flash mode over byte 2; the core's CRC is of the byte as built.
static void testOtaCrc() {
  for (uint8_t built = 0; built < 4; built++) {
    Bytes image(20000, 0x5a);
    image[0] = 0xE9, image[1] = 1, image[2] = built, image[3] = 0x40;
    memset(&image[8], 0, 8);
    memset(&image[0x1010], 0, 8);
    uint32_t crc = 0xffffffff;
    for (uint8_t c : image) {
      crc ^= static_cast<uint32_t>(c) << 24;
      for (int b = 0; b < 8; b++) crc = crc & 0x80000000u ? (crc << 1) ^ 0x04c11db7u : crc << 1;
    }
    putLe32(image, 0x1010, image.size());
    putLe32(image, 0x1014, crc);
    image[2] = 2;  // as stored: ESP.getFlashChipMode()
    expect(ota(image), "off: ArduinoOTA takes a raw image whose flash mode byte Updater changed");
    image[5000] ^= 1;
    expect(!ota(image) && !staged(), "off: ArduinoOTA refuses a damaged raw image");
  }
}

// "Require signed firmware" off and on: another project's firmware for this chip, raw and plain gzip.
static void testForeign(const std::string &prefix, const char *realPath) {
  auto file = [&](const char *name) { return load((prefix + "." + name).c_str()); };
  const char *const FIRMWARE[] = {"raw", "dynamic.gz", "fixed.gz", "stored.gz", "named.gz", "fields.gz", "far.gz",
                                  "edge.gz", "boot.raw"};
  const char *const NOT_FIRMWARE[] = {"text.gz", "fixed-text.gz", "repeat.gz", "larger-chip.gz", "larger-chip.raw",
                                      "qio.gz", "unpacks-too-far.gz"};
  for (const char *name : FIRMWARE) {
    expect(!file(name).empty(), "the file is there");
    checkingOff = true;
    const std::string got = send(file(name));
    expect(got == "", (std::string("off: another firmware, ") + name + ": " + got).c_str());
    expect(ota(file(name)), (std::string("off: ArduinoOTA takes it, ") + name).c_str());
    expect(send(file(name), onlineFrom(relVersion("2.4.1").number)) != "" && !staged(),
           (std::string("off: never as a download, ") + name).c_str());
    checkingOff = false;
    expect(send(file(name)) != "" && !ota(file(name)), (std::string("on: refused, ") + name).c_str());
  }
  checkingOff = true;
  for (const char *name : NOT_FIRMWARE) {
    expect(!file(name).empty(), "the file is there");
    expect(send(file(name)) != "" && !staged(), (std::string("off: refused, ") + name).c_str());
    expect(!ota(file(name)) && !staged(), (std::string("off: ArduinoOTA refuses it, ") + name).c_str());
  }
  expect(send(file("larger-chip.gz")).find("larger flash chip") != std::string::npos, "off: and says why");
  expect(send(file("qio.gz")).find("flash mode") != std::string::npos, "off: the gzip flash mode rule");
  const Bytes raw = file("raw");
  for (size_t cut : {raw.size() - 1, raw.size() / 2, static_cast<size_t>(100), static_cast<size_t>(12)}) {
    const Bytes part(raw.begin(), raw.begin() + cut);
    expect(send(part) != "" && !staged() && !ota(part), "off: a cut short raw image");
  }
  testDamagedGzip(prefix);
  testCutBoot(file("boot.raw"));
  testUnpacking(file("far.gz"));
  // A damaged deflate stream is read, never past its end.
  Bytes dynamic = file("dynamic.gz");
  for (size_t at = 10; at < 60; at++) {
    Bytes hurt = dynamic;
    hurt[at] ^= 0xff;
    send(hurt);
    Bytes cut(dynamic.begin(), dynamic.begin() + at);
    cut.insert(cut.end(), dynamic.end() - 8, dynamic.end());
    expect(send(cut) != "" || at > 40, "off: a stream cut inside its first bytes");
  }
  // A real build: as another project's plain gzip file, and as a raw image whose length field is not its length.
  if (realPath) {
    smallSketch = true;
    Bytes real = load(realPath);
    expect(send(real) == "", ("off: a real build, raw: " + send(real)).c_str());
    Bytes cut(real.begin(), real.begin() + real.size() / 2);
    expect(send(cut) != "" && !ota(cut), "off: a real build cut in half");
    testCutBoot(real);
    memset(&real[0x1010], 0, 8);
    expect(send(real) == "", "off: the same without the core's fields");
    cut.assign(real.begin(), real.begin() + real.size() - 4000);
    expect(send(cut) != "" && !ota(cut), "off: and cut short");
    smallSketch = false;
  }
  checkingOff = false;
}

int main(int argc, char **argv) {
  if (argc != 4 && argc != 5) return 2;
  const Bytes built = load(argv[1]), byTool = load(argv[2]);
  const uint32_t NEXT = relVersion("2.4.1").number;
  const Bytes good = signedFile(built, NEXT);
  expect(releaseRunning() == relVersion("2.4.0-rc1").number, "the running release");

  expect(send(good) == "" && !uploadNote(), "a signed release");
  expect(send(byTool) == "", "the file tools/relsign.py signed");
  // However the file is split: the bytes held back from the digest end at any place.
  for (size_t piece : {1u, 7u, 119u, 120u, 121u, 4096u}) {
    Bytes copy = good;
    ImageCheck check;
    check.begin();
    for (size_t at = 0; at < copy.size(); at += piece)
      check.add(&copy[at], copy.size() - at < piece ? copy.size() - at : piece);
    expect(!check.finish(0xEB000) && check.statement().number == NEXT, "piece size");
  }
  expect(send(signedFile(built, NEXT, REL_TARGET_ESP4M, "TEST-ONLY-backup.pem")) == "", "the backup key");

  expect(send(built) == "the file carries no release signature", "an unsigned gzip");
  Bytes raw(20000, 0);
  raw[0] = 0xE9, raw[1] = 1, raw[2] = 3, raw[3] = 0x40;
  expect(send(raw) == "only a signed .bin.gz of a release is installed", "a raw image");
  expect(send(Bytes(good.begin(), good.end() - 4)) != "", "cut short");
  expect(send(signedFile(built, NEXT, 2)) != "", "the other board's statement");
  Bytes bad = good;
  bad[built.size() + RELSIG_SIGNED + 3] ^= 1;
  expect(send(bad) != "", "a changed signature");
  // A file whose CRC is right again but whose content is not the signed one.
  Bytes other = built;
  other[100] ^= 1;
  Bytes swapped = signedFile(other, NEXT);
  const Bytes mine = signedFile(built, NEXT);
  std::copy(mine.begin() + built.size(), mine.begin() + built.size() + RELSIG_SIZE, swapped.begin() + built.size());
  {
    uint32_t crc = 0xffffffff;
    for (size_t i = 24; i < swapped.size(); i++) {
      crc ^= static_cast<uint32_t>(swapped[i]) << 24;
      for (int b = 0; b < 8; b++) crc = crc & 0x80000000u ? (crc << 1) ^ 0x04c11db7u : crc << 1;
    }
    for (int i = 0; i < 4; i++) swapped[20 + i] = static_cast<uint8_t>(crc >> 8 * i);
  }
  expect(send(swapped) == "the file does not match its signature", "another image under this signature");
  // The second ISIZE is what eboot inflates, and it has to be the signed one.
  Bytes isize = good;
  isize[isize.size() - 4] ^= 1;
  {
    uint32_t crc = 0xffffffff;
    for (size_t i = 24; i < isize.size(); i++) {
      crc ^= static_cast<uint32_t>(isize[i]) << 24;
      for (int b = 0; b < 8; b++) crc = crc & 0x80000000u ? (crc << 1) ^ 0x04c11db7u : crc << 1;
    }
    for (int i = 0; i < 4; i++) isize[20 + i] = static_cast<uint8_t>(crc >> 8 * i);
  }
  expect(send(isize) == "the file does not match its signature", "another length to inflate");

  // The rules of each path.
  expect(send(signedFile(built, relVersion("2.3.0").number)).find("older") != std::string::npos, "an older release");
  expect(send(signedFile(built, relVersion("2.4.0-rc1").number)) == "", "the running release by hand");
  expect(send(signedFile(built, relVersion("2.4.0-rc2").number)) == "" && uploadNote(), "a pre-release, with a note");
  const Bytes test = signedFile(built, relVersion("2.4.1-neverkeeps").number);
  expect(send(test) != "", "a test build without ?testbuild=1");
  UploadSource asked;
  asked.testbuild = true;
  expect(send(test, asked) == "" && uploadNote(), "a test build with ?testbuild=1");
  expect(send(good, onlineFrom(NEXT)) == "", "online: the checked release");
  expect(!Update.beganInIram && !fakeIramSelected, "online: Updater's buffer from the main heap (upload.h)");
  expect(send(good) == "" && Update.beganInIram && !fakeIramSelected, "a user's file: from the second heap");
  expect(send(good, onlineFrom(relVersion("2.4.2").number)) != "", "online: another release than checked");
  const uint32_t rc = relVersion("2.4.0-rc2").number;
  expect(send(signedFile(built, rc), onlineFrom(rc)) != "", "online: pre-releases not offered");
  expect(send(signedFile(built, rc), onlineFrom(rc, true)) == "", "online: pre-releases offered");
  const uint32_t same = relVersion("2.4.0-rc1").number;
  expect(send(signedFile(built, same), onlineFrom(same, true)) != "", "online: not newer");

  // Too little memory for the verification's stack refuses.
  ESP.maxBlock = 6000;
  expect(send(good) == "not enough memory to verify the signature" && !fakeThunkRefs, "no room for the second stack");
  ESP.maxBlock = 4294967295u;

  // ArduinoOTA.
  expect(ota(good), "ArduinoOTA takes a signed release");
  expect(!ota(built) && !ota(raw) && !ota(test), "ArduinoOTA takes no unsigned, raw or test file");
  expect(!ota(signedFile(built, relVersion("2.3.0").number)), "ArduinoOTA takes no older release");

  // "Require signed firmware" off: unsigned, older and test files are taken; the image checks stay.
  checkingOff = true;
  expect(send(built) == "" && uploadNote() && strstr(uploadNote(), "signature checking is off"), "off: an unsigned gzip");
  Bytes image(20000, 0x5a);
  image[0] = 0xE9, image[1] = 1, image[2] = 2, image[3] = 0x40;
  memset(&image[0x1010], 0, 8);
  uint32_t crc = 0xffffffff;
  for (uint8_t c : image) {
    crc ^= static_cast<uint32_t>(c) << 24;
    for (int b = 0; b < 8; b++) crc = crc & 0x80000000u ? (crc << 1) ^ 0x04c11db7u : crc << 1;
  }
  for (int i = 0; i < 4; i++) {
    image[0x1010 + i] = static_cast<uint8_t>(image.size() >> 8 * i);
    image[0x1014 + i] = static_cast<uint8_t>(crc >> 8 * i);
  }
  expect(send(image) == "", "off: a raw image");  // filled with 0x5a: not a build of this firmware
  checkingOff = false;
  expect(send(image) == "only a signed .bin.gz of a release is installed" && !ota(image), "on: another firmware is refused");
  checkingOff = true;
  expect(send(signedFile(built, relVersion("2.3.0").number)) == "", "off: an older release");
  expect(send(test) == "", "off: a test build without ?testbuild=1");
  expect(send(swapped) == "", "off: a signature is not looked at");
  expect(send(built, onlineFrom(NEXT)) == "the file carries no release signature" && !staged(),
         "off: a download is still signed");
  expect(send(raw, onlineFrom(NEXT)) != "" && send(image, onlineFrom(NEXT)) != "", "off: and never a raw image");
  expect(send(signedFile(built, relVersion("2.3.0").number), onlineFrom(relVersion("2.3.0").number)) != "",
         "off: and never an older one");
  expect(send(good, onlineFrom(NEXT)) == "", "off: a signed release is downloaded");
  expect(send(Bytes(built.begin(), built.end() - 4)) != "", "off: a cut short gzip is still refused");
  Bytes hurt = image;
  hurt[5000] ^= 1;
  expect(send(hurt) != "", "off: a damaged raw image is still refused");
  expect(send(raw) == "", "off: a raw image without the core's length and CRC is taken on its header");
  expect(ota(built) && ota(image) && ota(good), "off: ArduinoOTA takes unsigned, raw and signed files");
  Bytes broken = built;
  broken[200] ^= 1;
  expect(!ota(broken), "off: ArduinoOTA still refuses a damaged gzip");
  testOtaCrc();
  checkingOff = false;
  expect(send(built) == "the file carries no release signature" && !ota(built), "on again: unsigned refused");
  testForeign(argv[3], argc == 5 ? argv[4] : nullptr);

  printf("signed updates, 4 MB build: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
