// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of the online update (src/online.cpp) and its two switches (src/onlineprefs.cpp) against a model of
// GitHub behind hal::tls, with the answers captured from the real one in fixtures/. upload.h is a recorder here.
// Use: test_online <fixtures directory>
#include <Arduino.h>
#include <functional>
#include <string>
#include <vector>
#include <new>
#include "boot.h"
#include "config.h"
#include "online.h"
#include "relsig.h"
#include "onlineprefs.h"
#include "upload.h"
#include "hal/store.h"
#include "hal/tls.h"
#include "stack_hold.h"
#include "tls_budget.h"
#include "tls_read.h"
#include "vault_test.h"

uint32_t fake_ms = 1000;
EspStub ESP;
BootMode gBootMode = BOOT_NORMAL;
inline void delay(uint32_t ms) { fake_ms += ms; }
#include "busyweb.h"

// Every operator new, so that the status answered during a job can be shown to make none.
static long news = 0;
void *operator new(size_t n) {
  news++;
  if (void *p = malloc(n ? n : 1)) return p;
  abort();
}
void operator delete(void *p) noexcept { free(p); }
void operator delete(void *p, size_t) noexcept { free(p); }

// ------------------------------------------------------------------ the rest of the firmware
static bool flashing = false, connected = true;
static int reboots = 0;
static uint32_t crashes = 0;
void diagFeed() {}
void diagPause(bool) {}
bool netStaConnected() { return connected; }
uint32_t safeModeCrashCount() { return crashes; }
bool flashWriteActive() { return flashing; }
void scheduleReboot(uint32_t) { reboots++; }
// The cloud link (cloud.h): how often it was told to give its memory back, and to stop for a factory reset.
static int pauses = 0, stops = 0;
void cloudPause() { pauses++; }
void cloudStop() { stops++; }
static int pausesWhenFreed = 0;  // as many as had been told when the event streams were looked at
static int freed = 0, connectionsWhenFreed = -1;
static void noteFreed();
// What apiMakeRoom() reports with the job: none while there is no event stream open.
static struct { uint32_t free, block; size_t open, kept; } look = {};
void freeForOnlineJob() {
  pausesWhenFreed = pauses;
  freed++;
  noteFreed();
  if (look.open) onlineNoteRoom(look.free, look.block, look.open, look.kept);
}

// The connection of the hal::tls model below is open.
static bool open = false;
// The model's stack reading, and what the signature check in uploadEnd() makes of it.
static uint32_t fakeStack = 0, afterEnd = 0;

// ------------------------------------------------------------------ upload.h, recorded
struct Recorder {
  std::string data, error, denyData;
  bool begun = false, ended = false, aborted = false, openAtEnd = false;
  const char *prepareSays = nullptr;
  uint32_t size = 0, running = relVersion("2.0.0").number;
  UploadSource source;
  int discards = 0;
  bool storedAtDiscard = false;  // the stored settings held a network name when the update was discarded
} up;
static String upError;
void uploadNew() { up.data.clear(); upError = ""; }
void uploadSource(const UploadSource &from) { up.source = from; }
// As prepareForFlashWrite (main.cpp): an update holds the settings writes until its reboot.
static void stopForUpdate() {
  flashing = true;
  configHoldWrites(true);
}
void uploadBegin(uint32_t size, bool) {
  up.begun = true;
  up.size = size;
  stopForUpdate();
}
void discardUpdate() {
  Config s;
  up.discards++;
  up.storedAtDiscard = configReadStored(s) && s.wifi_ssid[0];
}
void uploadData(uint8_t *data, size_t len) {
  if (!up.denyData.empty()) upError = up.denyData.c_str();
  else up.data.append(reinterpret_cast<const char *>(data), len);
}
void uploadEnd() {
  up.ended = true;
  up.openAtEnd = open;
  if (afterEnd) fakeStack = afterEnd;
}
void uploadAbort() {
  up.aborted = true;
  if (flashing) scheduleReboot(2000);
}
const String &uploadError() { return upError; }
bool uploadTake() { return true; }
const char *uploadNote() { return nullptr; }
const char *releaseAsset() { return "minisplit-buddy-4m.bin.gz"; }
uint32_t releaseRunning() { return up.running; }
const char *uploadPrepare() {
  if (!up.prepareSays) stopForUpdate();
  return up.prepareSays;
}

// ------------------------------------------------------------------ GitHub
struct Answer {
  std::string text;
  bool closes = false;  // the server closes behind it
};
static std::function<Answer(const std::string &host, const std::string &path, const std::string &request)> serve;
static std::vector<std::string> asked;  // "host path [from-to]"
static std::string inbox, host;
static bool closing = false, refuseConnect = false, tooLarge = false;
static int connections = 0;
static void noteFreed() { connectionsWhenFreed = connections; }
static size_t atOnce = 700;
// The answer and the server's close come in the yield behind a look that found nothing (hal/esp8266/tls_read.h).
static bool together = false, closeComing = false, closeSeen = false;
static std::string coming;
static int refuses = 0, fakeError = 0;
static uint32_t late = 0;
static void arrive() {
  inbox += coming;
  coming.clear();
  if (closeComing) closing = true;
  closeComing = false;
}
// The core's WiFiClientSecure over that: available() yields behind its look, connected() is false once the close has
// arrived, whatever is unread.
struct CoreClient {
  int available() {
    const size_t have = inbox.size() < atOnce ? inbox.size() : atOnce;
    if (!have) arrive();
    return static_cast<int>(have);
  }
  bool connected() const { return !closing; }
  int read(uint8_t *to, size_t n) {
    if (n > inbox.size()) n = inbox.size();
    memcpy(to, inbox.data(), n);
    inbox.erase(0, n);
    return static_cast<int>(n);
  }
};
static const char *noRoom = nullptr;
// The second heap (IRAM) of the 4 MB build behind its code; 30713 bytes of code as in the 2.4.0-rc2 build.
const uint32_t SECOND_HEAP = 0xC000 - 30713 - 32;
// The room check also looks at that heap once the update has begun: beside the job's two buffers and, where upload.cpp
// takes it from there (upload.h), Updater's buffer.
static bool secondHeap = false;
// The room check: how often it was asked, from which time on it refuses (0: never), whether it was asked since the
// last open(), and the job's reservation.
static int looks = 0, refuseFrom = 0, reserves = 0;
static bool looked = false, reserved = false;
static uint32_t connectTakes = 0;
// hal::tls::scratch: the blocks held, the largest asked for, how many were held when the room was looked at.
static int held = 0, heldAtRoom = -1;
static size_t asked_scratch = 0;
static bool noScratch = false;
static size_t noScratchOf = 0;  // only a block of this size is refused

namespace hal::tls {
const char *roomError() {
  looks++;
  if (noRoom || (refuseFrom && looks >= refuseFrom)) return "not enough free memory";
  if (secondHeap && up.begun) {
    const uint32_t free = SECOND_HEAP - tlsbudget::JOB_BUFFERS - (updaterInSecondHeap(up.source) ? tlsbudget::UPDATER : 0);
    if (!tlsbudget::iramFits(free, free)) return "not enough free memory";
  }
  looked = true;
  return nullptr;
}
const char *reserve() {
  heldAtRoom = held;
  if (const char *why = roomError()) return why;
  looked = false;  // every connection is looked for on its own
  reserved = true;
  fakeError = 0;
  late = 0;
  reserves++;
  return nullptr;
}
void unreserve() { reserved = false; }
uint32_t stackUsed() { return reserved ? fakeStack : 0; }
void *scratch(size_t size) {
  if (noScratch || size == noScratchOf) return nullptr;
  held++;
  if (size > asked_scratch) asked_scratch = size;
  return malloc(size);
}
void release(void *block) {
  if (block) held--;
  free(block);
}
bool open(const char *to) {
  expect(looked && reserved, "every connection is opened after a room check, with the job's reservation");
  looked = false;
  fake_ms += connectTakes;
  if (refuseConnect) return false;
  if (refuses) {
    refuses--;
    return false;
  }
  ::open = true;
  closing = closeSeen = closeComing = false;
  inbox.clear();
  coming.clear();
  host = to;
  connections++;
  return true;
}
bool write(const uint8_t *data, size_t len) {
  if (!::open || closing) return false;
  const std::string request(reinterpret_cast<const char *>(data), len);
  const std::string path = request.substr(4, request.find(' ', 4) - 4);
  const size_t range = request.find("Range: bytes=");
  asked.push_back(host + " " + path +
                  (range == std::string::npos ? "" : " " + request.substr(range + 13, request.find('\r', range) - range - 13)));
  expect(request.find("\r\nHost: " + host + "\r\n") != std::string::npos &&
             request.find("User-Agent: minisplit-buddy\r\n") != std::string::npos &&
             request.find("Authorization") == std::string::npos && request.find("Cookie") == std::string::npos,
         "the request's headers");
  const Answer a = serve(host, path, request);
  coming += a.text;
  closeComing = a.closes;
  if (!together) arrive();
  return true;
}
int read(uint8_t *to, size_t n) {
  if (!::open) return -1;
  CoreClient client;
  return tlsread::read(client, to, n, closeSeen, late);
}
int lastError() { return fakeError; }
uint32_t lateBytes() { return late; }
bool fatal() { return tooLarge; }
void close() { ::open = false; }
}

static std::string fixtures;
static std::string fixture(const char *name) {
  const std::vector<uint8_t> b = load((fixtures + "/" + name).c_str());
  expect(!b.empty(), "fixture");
  return std::string(b.begin(), b.end());
}
static std::string reply(const std::string &status, const std::string &headers, const std::string &body) {
  return "HTTP/1.1 " + status + "\r\n" + headers + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}
static std::string redirect(const std::string &to) { return reply("302 Found", "Location: " + to + "\r\n", ""); }
static std::string chunked(const std::string &body, const std::string &headers = "") {
  std::string out = "HTTP/1.1 200 OK\r\n" + headers + "Transfer-Encoding: chunked\r\n\r\n";
  for (size_t at = 0; at < body.size(); at += 37) {
    const std::string part = body.substr(at, 37);
    char size[16];
    snprintf(size, sizeof(size), "%x\r\n", static_cast<unsigned>(part.size()));
    out += size + part + "\r\n";
  }
  return out + "0\r\n\r\n";
}
static std::string refs(std::initializer_list<const char *> names) {
  std::string body = "[";
  for (const char *n : names) body += std::string(body.size() > 1 ? "," : "") + "{\"ref\":\"refs/tags/" + n + "\"}";
  return body + "]";
}

static const char *const ASSETS = "release-assets.githubusercontent.com";
static std::string asset(size_t n) {
  std::string a(n, 0);
  for (size_t i = 0; i < n; i++) a[i] = static_cast<char>(i % 251);
  return a;
}
static std::string rangeAnswer(const std::string &file, const std::string &request) {
  unsigned long from = 0, to = 0;
  sscanf(request.c_str() + request.find("Range: bytes=") + 13, "%lu-%lu", &from, &to);
  if (to >= file.size()) to = file.size() - 1;
  return reply("206 Partial Content",
               "Content-Range: bytes " + std::to_string(from) + "-" + std::to_string(to) + "/" +
                   std::to_string(file.size()) + "\r\n",
               file.substr(from, to - from + 1));
}

// A GitHub with one release v2.4.1 whose file is file.
static std::string theFile;
static Answer github(const std::string &to, const std::string &path, const std::string &request) {
  if (to == "github.com" && path == "/zombu4/mini-split-buddy/releases/latest")
    return {redirect("https://github.com/zombu4/mini-split-buddy/releases/tag/v2.4.1"), true};
  if (to == "api.github.com") return {chunked(refs({"v2.0.0", "v2.4.1", "v2.4.2-rc1", "v2.4.2-hangloop", "v9"})), true};
  if (to == "github.com" && path.find("/releases/download/v2.4.") != std::string::npos)
    return {redirect(std::string("https://") + ASSETS + "/x?sig=1"), false};
  if (to == ASSETS) return {rangeAnswer(theFile, request), false};
  return {reply("404 Not Found", "", "Not Found"), true};
}

static std::string info() {
  std::string j;
  onlineAppendInfo(j);
  return j;
}
static bool has(const std::string &text) { return info().find(text) != std::string::npos; }

static void run(uint32_t ms = 2000000, uint32_t step = 100) {
  for (uint32_t t = 0; t < ms; t += step) {
    fake_ms += step;
    onlineLoop();
    const std::string i = info();
    if (i.find("\"state\":\"checking\"") == std::string::npos && i.find("\"state\":\"downloading\"") == std::string::npos)
      return;
  }
}

static void fresh(bool keepPrefs = false) {
  if (!keepPrefs) blank();
  up = Recorder();
  upError = "";
  flashing = false;
  connected = true;
  crashes = 0;
  reboots = 0;
  serve = github;
  asked.clear();
  refuseConnect = tooLarge = together = false;
  refuses = fakeError = 0;
  late = 0;
  noRoom = nullptr;
  secondHeap = false;
  noScratch = false;
  asked_scratch = 0;
  heldAtRoom = -1;
  looks = refuseFrom = reserves = 0;
  looked = false;
  fakeStack = connectTakes = 0;
  atOnce = 700;
  gBootMode = BOOT_NORMAL;
  configHoldWrites(false);
  theFile = asset(20480);
  fake_ms += 100000;
  look = {};
  onlineBegin();
}

static int check() {
  const char *why = nullptr;
  const int before = pauses;
  const int status = onlineCheck(why);
  if (status == 200)
    expect(pauses == before + 1 && pausesWhenFreed == pauses,
           "the cloud link gives its memory back before a check looks at the event streams");
  if (status == 200) run();
  return status;
}
static int install(const char *version) {
  const char *why = nullptr;
  const int before = pauses;
  const int status = onlineInstall(version, why);
  if (status == 200) expect(pauses == before + 1, "and before an install");
  if (status == 200) run();
  return status;
}
static int options(int daily, int pre) {
  const char *why = nullptr;
  return onlineOptions(daily, pre, why);
}

static void testCheck() {
  fresh();
  expect(has("\"state\":\"idle\"") && has("\"latest\":null") && has("\"checked_s_ago\":null") && has("\"daily\":false") &&
             has("\"offer_pre\":false"), "before a check");
  // The answers as GitHub gave them.
  serve = [](const std::string &, const std::string &, const std::string &) { return Answer{fixture("latest.http"), true}; };
  atOnce = 512;
  freed = 0;
  const int before = connections;
  expect(check() == 200 && has("\"latest\":\"2.1.0\"") && has("\"error\":null") && has("\"prerelease\":false") &&
             has("\"installable\":true"), "the captured latest release");
  expect(freed == 1 && connectionsWhenFreed == before, "event streams closed once, before the first connection");
  expect(asked == std::vector<std::string>{"github.com /zombu4/mini-split-buddy/releases/latest"}, "one request");
  expect(check() == 429, "once a minute");
  fake_ms += 60000;
  expect(check() == 200, "again after a minute");

  fresh();
  up.running = relVersion("2.4.1").number;
  check();
  expect(has("\"latest\":\"2.4.1\"") && has("\"installable\":false"), "nothing newer");

  fresh();
  serve = [](const std::string &, const std::string &, const std::string &) { return Answer{fixture("missing.http"), true}; };
  check();
  expect(has("\"state\":\"error\"") && has("\"latest\":null"), "no release");
  for (const char *to : {"https://github.com/zombu4/mini-split-buddy/releases/tag/nightly",
                         "https://github.com/zombu4/mini-split-buddy/releases/tag/v2.4.1-rc1",
                         "https://github.com/zombu4/mini-split-buddy/releases"}) {
    fresh();
    serve = [to](const std::string &, const std::string &, const std::string &) { return Answer{redirect(to), true}; };
    check();
    expect(has("\"latest\":null") && has("\"state\":\"error\""), to);
  }
  fresh();
  refuseConnect = true;
  check();
  expect(has("\"state\":\"error\""), "no connection");
  fresh();
  serve = [](const std::string &, const std::string &, const std::string &) { return Answer{"", false}; };
  check();
  expect(has("\"state\":\"error\""), "no answer");
  fresh();
  noRoom = "not enough free memory";
  freed = 0;
  expect(check() == 409 && freed == 0, "no memory: nothing is closed");
  fresh();
  flashing = true;
  expect(check() == 409, "not during an upload");
}

static void testPreCheck() {
  fresh();
  expect(options(-1, 1) == 200 && has("\"offer_pre\":true"), "pre-releases on");
  check();
  expect(has("\"latest\":\"2.4.2-rc1\"") && has("\"prerelease\":true") && has("\"note\":null"), "the newest tag");
  expect(asked.size() == 2 && asked[0] == "api.github.com /repos/zombu4/mini-split-buddy/git/matching-refs/tags/v" &&
             asked[1] == "github.com /zombu4/mini-split-buddy/releases/download/v2.4.2-rc1/minisplit-buddy-4m.bin.gz",
         "the tag list, then the asset");
  expect(options(-1, 0) == 200 && has("\"latest\":null") && has("\"checked_s_ago\":null"), "a change clears the result");

  // The captured tag list and the captured redirect to the asset.
  fresh();
  options(-1, 1);
  serve = [](const std::string &to, const std::string &, const std::string &) {
    return Answer{fixture(to == "api.github.com" ? "refs.http" : "download.http"), true};
  };
  check();
  expect(has("\"latest\":\"2.1.0\""), "the captured answers");

  // Whatever goes wrong with the list or the asset falls back to the newest full release.
  const std::string lists[] = {reply("404 Not Found", "", "{}"), reply("403 Forbidden", "", "{}"),
                               reply("429 Too Many Requests", "", "{}"),
                               chunked(refs({"v2.4.2-rc1"}), "Link: <https://api.github.com/x?page=2>; rel=\"next\"\r\n"),
                               reply("200 OK", "", "[]"), ""};
  for (const std::string &list : lists) {
    fresh();
    options(-1, 1);
    serve = [list](const std::string &to, const std::string &path, const std::string &request) {
      return to == "api.github.com" ? Answer{list, true} : github(to, path, request);
    };
    check();
    expect(has("\"latest\":\"2.4.1\"") && has("pre-releases could not be checked"), "fallback");
  }
  fresh();
  options(-1, 1);
  serve = [](const std::string &to, const std::string &path, const std::string &request) {
    return path.find("v2.4.2-rc1") != std::string::npos ? Answer{reply("404 Not Found", "", ""), true}
                                                       : github(to, path, request);
  };
  check();
  expect(has("\"latest\":\"2.4.1\"") && has("could not be checked"), "a tag without the asset");
}

static std::vector<std::string> ranges() {
  std::vector<std::string> out;
  for (const std::string &a : asked)
    if (!a.compare(0, strlen(ASSETS), ASSETS)) out.push_back(a.substr(a.rfind(' ') + 1));
  return out;
}

static void ready(size_t size = 20480) {
  fresh();
  theFile = asset(size);
  check();
  asked.clear();
}

static void testInstall() {
  ready();
  expect(install("2.4.2") == 409 && install("") == 409 && asked.empty(), "only the version that was checked");
  int before = connections;
  expect(install("2.4.1") == 200 && up.data == theFile && up.ended && !up.aborted && reboots == 1, "installed");
  expect(up.size == 20480 && up.source.online && !up.source.testbuild && up.source.expect == relVersion("2.4.1").number,
         "the upload's source and size");
  expect(ranges().size() == 10 && ranges()[0] == "0-2047" && ranges()[9] == "18432-20479", "in ranges of 2 KB");
  expect(connections - before == 2, "one connection to the asset server");
  expect(has("\"state\":\"restarting\"") && has("\"progress\":100") && onlineActive(), "until the restart");
  expect(check() == 409 && options(1, -1) == 409, "nothing else then");

  // A short last range, and the captured range answer's headers.
  ready(5000);
  install("2.4.1");
  expect(up.data == theFile, "a short last range");

  // Where services were stopped, a failure restarts them: here no range arrives, so nothing is ever begun.
  ready();
  serve = [](const std::string &to, const std::string &path, const std::string &request) {
    if (to == ASSETS) return Answer{reply("500 Internal Server Error", "", ""), true};
    return github(to, path, request);
  };
  flashing = false;
  install("2.4.1");
  expect(!up.begun && !up.aborted && reboots == 1 && !onlineActive(), "restart after stopping the services");

  ready();
  up.prepareSays = "the vault";
  expect(install("2.4.1") == 409 && asked.empty() && !onlineActive(), "preparation refused");

  ready();
  up.denyData = "the file is older";
  install("2.4.1");
  expect(up.aborted && has("the file is older") && has("\"install_failed\":true") && reboots >= 1 && !onlineActive(),
         "a refused file");

  // A connection that drops is taken up at the same place.
  ready();
  int drops = 0;
  serve = [&drops](const std::string &to, const std::string &path, const std::string &request) {
    Answer a = github(to, path, request);
    if (to == ASSETS && request.find("bytes=4096-") != std::string::npos && drops < 3) {
      drops++;
      a.text.resize(a.text.size() / 2);
      a.closes = true;
    }
    return a;
  };
  install("2.4.1");
  expect(drops == 3 && up.data == theFile, "taken up again");

  // The server closes the kept connection between two ranges.
  ready();
  serve = [](const std::string &to, const std::string &path, const std::string &request) {
    Answer a = github(to, path, request);
    if (to == ASSETS) a.closes = true;
    return a;
  };
  install("2.4.1");
  expect(up.data == theFile, "a connection per range");

  // A server that ends the connection behind every range answer, the first one too, and says so: each further range
  // opens a new connection while the update runs, which needs the second heap's room beside the job's buffers.
  for (const char *version : {"HTTP/1.1", "HTTP/1.0"}) {
    ready();
    secondHeap = true;
    serve = [version](const std::string &to, const std::string &path, const std::string &request) {
      Answer a = github(to, path, request);
      if (to == ASSETS) {
        a.text.replace(0, 8, version);
        a.text.insert(a.text.find("\r\n") + 2, "Connection: close\r\n");
        a.closes = true;
      }
      return a;
    };
    before = connections;
    install("2.4.1");
    expect(up.data == theFile && up.ended && !up.aborted && reboots == 1 && has("\"error\":null"),
           "closing answers: installed");
    expect(connections - before == 11, "closing answers: one connection per range, after the address");
  }
  // What the reconnect finds there: with Updater's buffer in that heap too it would be refused.
  const uint32_t beside = SECOND_HEAP - tlsbudget::JOB_BUFFERS;
  expect(beside == 14295 && tlsbudget::iramFits(beside, beside) &&
             !tlsbudget::iramFits(beside - tlsbudget::UPDATER, beside - tlsbudget::UPDATER),
         "the reconnect's room");

  // An address that ran out: a new one is asked for.
  ready();
  int stale = 0;
  serve = [&stale](const std::string &to, const std::string &path, const std::string &request) {
    if (to == ASSETS && request.find("bytes=6144-") != std::string::npos && !stale++)
      return Answer{reply("403 Forbidden", "", ""), true};
    return github(to, path, request);
  };
  install("2.4.1");
  expect(up.data == theFile && stale >= 2, "a new address");

  // Five retries, then it is over.
  ready();
  int tries = 0;
  serve = [&tries](const std::string &to, const std::string &path, const std::string &request) {
    if (to == ASSETS && request.find("bytes=2048-") != std::string::npos) {
      tries++;
      return Answer{reply("500 Internal Server Error", "", ""), true};
    }
    return github(to, path, request);
  };
  const uint32_t started = fake_ms;
  install("2.4.1");
  expect(tries == 6 && up.aborted && has("\"state\":\"error\"") && fake_ms - started >= 31000, "six tries in 31 s");

  ready();
  serve = [](const std::string &to, const std::string &path, const std::string &request) {
    if (to == ASSETS && request.find("bytes=2048-") != std::string::npos)
      return Answer{rangeAnswer(asset(30000), request), false};
    return github(to, path, request);
  };
  install("2.4.1");
  expect(up.aborted && has("changed during the download"), "another total");

  // Redirects.
  for (const char *to : {"https://example.com/x", "http://release-assets.githubusercontent.com/x",
                         "https://githubusercontent.com.example.com/x", "https://.githubusercontent.com/x",
                         "https://a.githubusercontent.com:81/x", "/relative"}) {
    ready();
    serve = [to](const std::string &h, const std::string &path, const std::string &request) {
      return path.find("/releases/download/") != std::string::npos ? Answer{redirect(to), true}
                                                                   : github(h, path, request);
    };
    install("2.4.1");
    expect(!up.begun && has("not GitHub's") && asked.size() == 1, to);
  }
  ready();
  serve = [](const std::string &, const std::string &, const std::string &) {
    return Answer{redirect("https://a.githubusercontent.com/" + std::string(3000, 'a')), true};
  };
  install("2.4.1");
  expect(has("address is too long"), "a location longer than a line");
  ready();
  serve = [](const std::string &, const std::string &, const std::string &) {
    return Answer{redirect("https://github.com/again"), true};
  };
  install("2.4.1");
  expect(has("too many redirects"), "a redirect loop");
  ready();
  serve = [](const std::string &to, const std::string &path, const std::string &request) {
    Answer a = github(to, path, request);
    a.text.insert(a.text.find("\r\n") + 2, "X-Long: " + std::string(5000, 'b') + "\r\n");
    return a;
  };
  install("2.4.1");
  expect(up.data == theFile, "longer header lines are skipped");

  ready();
  serve = [](const std::string &to, const std::string &path, const std::string &request) {
    if (to != ASSETS) return github(to, path, request);
    tooLarge = true;
    return Answer{"", true};
  };
  install("2.4.1");
  expect(has("larger than the dongle can take"), "a record that does not fit");

  // Ten minutes for a download.
  ready(3000000);
  atOnce = 64;
  const char *why = nullptr;
  expect(onlineInstall("2.4.1", why) == 200, "started");
  run(700000, 1000);
  expect(up.aborted && has("took too long"), "ten minutes");

  // Pre-releases are installed only while they are offered.
  fresh();
  options(-1, 1);
  check();
  expect(install("2.4.2-rc1") == 200 && up.source.offerPre, "a pre-release");
  fresh();
  up.running = relVersion("2.4.1").number;
  check();
  expect(install("2.4.1") == 409, "not newer");
  // With "Require signed firmware" off a download still has to be newer, and a change of the two switches keeps that
  // setting.
  OnlinePrefs p = onlinePrefsLoad();
  p.unsignedAllowed = true;
  onlinePrefsSave(p);
  expect(options(1, -1) == 200 && onlinePrefsLoad().unsignedAllowed && onlinePrefsLoad().daily,
         "a switch changed: the setting stays");
  up.running = relVersion("2.5.0").number;
  check();
  expect(has("\"latest\":\"2.4.1\"") && has("\"installable\":false"), "off: the check offers as before");
  expect(install("2.4.1") == 409 && !up.begun, "off: an older version is not downloaded");
  up.running = relVersion("2.4.0-rc1").number;
  expect(install("2.4.1") == 200 && up.ended && up.source.online, "off: a newer one is, as a download");

  // A reason left by an earlier upload is not the download's.
  ready();
  upError = "an earlier manual upload's reason";
  serve = [](const std::string &to, const std::string &path, const std::string &request) {
    return path.find("/releases/download/") != std::string::npos
               ? Answer{reply("404 Not Found", "", ""), true}
               : github(to, path, request);
  };
  install("2.4.1");
  expect(has("no file for this dongle") && !has("earlier manual upload"), "the download's own reason");
}

static void testPrefs() {
  fresh();
  OnlinePrefs p = onlinePrefsLoad();
  expect(!p.daily && !p.offerPre, "blank: off");
  const int writes = fakeFlash.writes;
  expect(options(0, 0) == 200 && fakeFlash.writes == writes, "no change, no write");
  expect(options(1, -1) == 200 && onlinePrefsLoad().daily && !onlinePrefsLoad().offerPre, "daily kept");
  fresh(true);
  expect(has("\"daily\":true"), "over a restart");
  fakeFlash.mem[hal::store::PREFS_OFFSET + 5] ^= 1;
  expect(!onlinePrefsLoad().daily, "damaged: off");
  expect(hal::store::PREFS_OFFSET == 0x3F8000, "its sector");
  options(1, 1);
  configHoldWrites(true);
  expect(onlinePrefsErase() && !onlinePrefsLoad().daily, "the factory reset erases it");
}

static void testDaily() {
  auto pass = [](uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 1000) {
      fake_ms += 1000;
      onlineLoop();
    }
  };
  fresh();
  freed = 0;
  options(1, -1);
  pass(299000);
  expect(asked.empty(), "not in the first five minutes");
  pass(602000);
  expect(asked.size() == 1 && has("\"latest\":\"2.4.1\""), "once after at most fifteen");
  expect(freed >= 1, "the daily check closes the streams too");
  pass(86000000);
  expect(asked.size() == 1, "not before a day");
  pass(500000);
  expect(asked.size() == 2, "then again");
  // Switched off, or without a network, for longer than half the range of the millisecond clock: the check comes as
  // soon as it can.
  for (int why = 0; why < 2; why++) {
    fresh();
    if (why == 1) options(1, -1), connected = false;
    fake_ms += 700000;
    onlineLoop();
    for (int day = 0; day < 30; day++) fake_ms += 86400000u, onlineLoop();
    if (why == 0) options(1, -1);
    connected = true;
    pass(2000);
    expect(!asked.empty(), "after 30 days");
  }
  fresh();
  pass(2000000);
  expect(asked.empty(), "off by default");
  for (int why = 0; why < 3; why++) {
    fresh();
    options(1, -1);
    if (why == 0) gBootMode = BOOT_SAFE;
    if (why == 1) connected = false;
    if (why == 2) flashing = true;
    pass(2000000);
    expect(asked.empty(), "not then");
  }
  fresh();
  options(1, -1);
  crashes = 1;
  onlineBegin();
  pass(2000000);
  expect(asked.empty(), "not after a crash");
}

// The order of the allocations around the room check, and what is left behind.
static void testMemory() {
  fresh();
  check();
  expect(heldAtRoom == 1 && asked_scratch == 2050 && held == 0 && !reserved && reserves == 1,
         "a check: the line buffer before the reservation, both given back");
  ready();
  install("2.4.1");
  expect(up.data == theFile && !up.openAtEnd, "the connection is closed before the stored image is checked");
  expect(!reserved, "the reservation is given back after an install");
  expect(heldAtRoom == 1, "an install looks for room before it takes the range buffer");
  onlineBegin();
  expect(held == 0, "freed after an install");
  fresh();
  noScratch = true;
  const char *why = nullptr;
  expect(onlineCheck(why) == 409 && std::string(why) == "not enough free memory" && asked.empty(), "no line buffer");
  ready();
  noScratch = true;
  expect(install("2.4.1") == 409 && !up.begun && asked.empty() && !onlineActive() && !flashing, "no line buffer for an install");
  ready();
  noScratchOf = tlsbudget::PIECE;
  expect(install("2.4.1") == 409 && !up.begun && asked.empty() && !flashing && !reserved && held == 0,
         "no range buffer: the reservation is given back, nothing stopped");
  noScratchOf = 0;
  fresh();
  noRoom = "not enough free memory";
  expect(check() == 409 && held == 0 && !reserved, "a refusal frees the buffer");
  // An install without the room is refused with nothing stopped, erased or restarted.
  ready();
  noRoom = "not enough free memory";
  expect(onlineInstall("2.4.1", why) == 409 && std::string(why) == "not enough free memory" && !flashing && !up.begun &&
             reboots == 0 && held == 0 && !reserved && asked.empty(),
         "an install without room stops nothing");

  // Readings of the last job.
  fresh();
  expect(has("\"connect_ms\":null") && has("\"stack_used\":null"), "no reading yet");
  fakeStack = 5568;
  connectTakes = 1234;
  check();
  expect(has("\"connect_ms\":1234") && has("\"stack_used\":5568"), "the readings of a check");
}

static void sameAsInfo(const std::string &what);

// The end of an answer that arrives with the close is read, and the readings say so.
static void testLateBytes() {
  // tls_read.h itself: nothing yet, then the data and the close in one step.
  fresh();
  CoreClient client;
  bool seen = false;
  uint32_t count = 0;
  uint8_t to[8];
  inbox.clear();
  closing = false;
  coming = "answer";
  closeComing = true;
  expect(tlsread::read(client, to, 4, seen, count) == 4 && !memcmp(to, "answ", 4) && seen && count == 4,
         "data with the close: read");
  expect(tlsread::read(client, to, sizeof(to), seen, count) == 2 && !memcmp(to, "er", 2) && count == 6, "and its rest");
  expect(tlsread::read(client, to, sizeof(to), seen, count) == -1 && count == 6, "then closed");
  closing = seen = false;
  count = 0;
  expect(tlsread::read(client, to, sizeof(to), seen, count) == 0 && !seen, "nothing yet, still open");

  fresh();
  together = true;
  const std::string answer = fixture("latest.http");
  serve = [answer](const std::string &, const std::string &, const std::string &) { return Answer{answer, true}; };
  atOnce = 512;
  check();
  expect(has("\"latest\":\"2.1.0\"") && has("\"error\":null") && asked.size() == 1, "a check: read at the first try");
  expect(late == answer.size() && has("\"late_bytes\":" + std::to_string(late) + ","), "the bytes read after the close");
  expect(has("\"tls_error\":null"), "no TLS error");
  sameAsInfo("late bytes");

  // A download whose every range comes with a close.
  ready();
  together = true;
  serve = [](const std::string &to, const std::string &path, const std::string &request) {
    Answer a = github(to, path, request);
    if (to == ASSETS) a.closes = true;
    return a;
  };
  install("2.4.1");
  expect(up.data == theFile && ranges().size() == 10 && !up.aborted, "every range read at the first try");

  // A job without late bytes shows none, and a refused job keeps the last one's readings.
  fresh();
  check();
  expect(has("\"late_bytes\":0") && has("\"tls_error\":null"), "none");
  fresh();
  together = true;
  fakeError = 0;
  check();
  const uint32_t before = late;
  fake_ms += 60000;
  noRoom = "not enough free memory";
  expect(check() == 409 && before && has("\"late_bytes\":" + std::to_string(before)), "kept over a refusal");
}

// A check whose connection closes early or cannot be opened tries once more.
static void testCheckRetry() {
  const auto half = [](const std::string &to, const std::string &path, const std::string &request) {
    Answer a = github(to, path, request);
    a.text.resize(a.text.size() / 2);
    a.closes = true;
    return a;
  };
  fresh();
  serve = half;
  uint32_t from = fake_ms;
  check();
  expect(asked.size() == 2 && asked[0] == asked[1] && has("\"state\":\"error\"") && !reserved && held == 0, "two tries");
  expect(has("\"error\":\"the connection broke off (TLS error 0, 0 bytes read after a close)\""), "the reason's detail");
  expect(fake_ms - from >= 1000 && fake_ms - from < 5000 && looks == 3, "a second apart, each connection looked for");

  fresh();
  int tries = 0;
  serve = [&tries, half](const std::string &to, const std::string &path, const std::string &request) {
    if (tries++) return github(to, path, request);
    fakeError = -1000;
    return half(to, path, request);
  };
  check();
  expect(asked.size() == 2 && has("\"latest\":\"2.4.1\"") && has("\"error\":null"), "found on the second try");
  expect(has("\"tls_error\":-1000,"), "the first try's error is kept");

  fresh();
  refuses = 1;
  from = fake_ms;
  check();
  expect(asked.size() == 1 && has("\"latest\":\"2.4.1\"") && fake_ms - from >= 1000, "a connect that failed once");
  fresh();
  refuses = 2;
  fakeError = 0;
  check();
  expect(refuses == 0 && asked.empty() && has("no secure connection to GitHub (TLS error 0,"), "a connect that failed twice");
  fresh();
  refuses = 3;
  check();
  expect(refuses == 1, "no third try");

  // The second try's connection is looked for too.
  fresh();
  serve = half;
  refuseFrom = 3;
  check();
  expect(asked.size() == 1 && has("\"error\":\"not enough free memory\""), "no room for the second try");

  // The 30 seconds of a check still hold: a silent server, twice 10 s.
  fresh();
  serve = [](const std::string &, const std::string &, const std::string &) { return Answer{"", false}; };
  from = fake_ms;
  check();
  expect(asked.size() == 2 && has("the server stopped answering") && fake_ms - from < 30000, "silent twice");
}

// Every connection of a job is looked for, and a refusal of any of them ends the job with that reason.
static void testRoomPerConnection() {
  // A check with pre-releases: the tag list, then the asset. The second connection is refused.
  fresh();
  options(-1, 1);
  refuseFrom = 3;  // the reservation, the first connection, then this one
  expect(check() == 200 && has("\"error\":\"not enough free memory\"") && asked.size() == 1 && held == 0 && !reserved,
         "a check's second connection");

  // An install's connections in order: github.com (the redirect), then the asset server (the redirect's target).
  ready();
  looks = 0;
  refuseFrom = 3;
  expect(install("2.4.1") == 200 && has("not enough free memory") && asked.size() == 1 && !up.begun && !reserved,
         "a redirect's connection");

  // A connection per range: the third range's is refused, with the download begun.
  ready();
  serve = [](const std::string &to, const std::string &path, const std::string &request) {
    Answer a = github(to, path, request);
    if (to == ASSETS) a.closes = true;
    return a;
  };
  looks = 0;
  refuseFrom = 5;
  install("2.4.1");
  expect(ranges().size() == 2 && up.aborted && has("not enough free memory") && has("\"install_failed\":true") &&
             held == 0 && !reserved && !onlineActive(),
         "a range's connection");

  // A reconnect after a drop.
  ready();
  serve = [](const std::string &to, const std::string &path, const std::string &request) {
    Answer a = github(to, path, request);
    if (to == ASSETS && request.find("bytes=4096-") != std::string::npos) {
      a.text.resize(a.text.size() / 2);
      a.closes = true;
      noRoom = "not enough free memory";
    }
    return a;
  };
  install("2.4.1");
  expect(ranges().size() == 3 && up.aborted && has("not enough free memory") && !reserved, "a retry's connection");

  // The daily check looks too.
  fresh();
  options(1, -1);
  noRoom = "not enough free memory";
  fake_ms += 900000;
  onlineLoop();
  expect(asked.empty() && has("not enough free memory") && !reserved, "the daily check");
}

// ------------------------------------------------------------------ the factory-reset button (main.cpp, buttonLoop)
namespace hal::gpio {
static bool pressed = false;
static bool buttonPressed(int8_t) { return pressed; }
}
static int8_t buttonPin = 0;
static uint32_t buttonDownSince = 0;
#include "msb_button.inc"

// Stored passwords, then the button held for 10 s: the defaults are stored, with whatever was staged given up first.
static void holdButton(const char *what) {
  const int before = reboots;
  up.discards = 0;
  up.storedAtDiscard = false;
  hal::gpio::pressed = true;
  const int stopped = stops;
  buttonLoop();
  fake_ms += 9999;
  buttonLoop();
  expect(up.discards == 0, "not before ten seconds");
  fake_ms += 1;
  buttonLoop();
  hal::gpio::pressed = false;
  buttonLoop();
  Config s;
  expect(configReadStored(s) && !s.wifi_ssid[0] && !s.wifi_pass[0] && !s.web_pass[0] && !s.mqtt_pass[0], what);
  expect(up.discards == 1 && up.storedAtDiscard, "the staged update is given up before the settings are erased");
  expect(stops == stopped + 1, "the cloud link stops before the settings are erased");
  expect(reboots > before && !onlineBusy() == !onlineActive(), "a restart");
}
static void storePasswords() {
  configDefaults(cfg);
  strcpy(cfg.wifi_ssid, "home");
  strcpy(cfg.wifi_pass, "wifi-password");
  strcpy(cfg.web_user, "me");
  strcpy(cfg.web_pass, "web-password");
  strcpy(cfg.mqtt_pass, "mqtt-password");
  expect(configSave(), "settings with passwords stored");
}

static void testButtonReset() {
  const char *why = nullptr;
  ready();
  storePasswords();
  expect(onlineInstall("2.4.1", why) == 200, "an install starts");
  for (int i = 0; i < 100 && !up.begun; i++) fake_ms += 100, onlineLoop();
  expect(up.begun && !configSave(), "the install holds the settings writes");
  holdButton("button during a download: the settings are erased");
  expect(up.aborted && !onlineBusy(), "and the download is ended");

  ready();
  storePasswords();
  expect(install("2.4.1") == 200 && onlineActive() && !configSave(), "installed, waiting for the restart");
  holdButton("button behind an install: the settings are erased");
}

// ------------------------------------------------------------------ what the check saw of the event streams
static void testRoom() {
  fresh();
  expect(has("\"room\":null"), "no look yet");
  check();
  expect(has("\"room\":null"), "no stream open: no look");
  fake_ms += 60000;
  look = {26576, 12000, 2, 1};
  check();
  expect(has("\"room\":{\"free\":26576,\"block\":12000,\"streams_open\":2,\"streams_kept\":1}"), "the first look");
  fake_ms += 60000;
  look = {};
  check();
  expect(has("\"room\":null"), "cleared by the next check");
  fake_ms += 60000;
  look = {65535, 65535, 2, 2};
  const char *why = nullptr;
  expect(onlineCheck(why) == 200, "a check with the longest readings");
  sameAsInfo("longest room");
  run();
  expect(onlineInstall("2.4.1", why) == 200 && has("\"room\":null"), "cleared by an install");
  onlineCancel("end of the test");
}

// ------------------------------------------------------------------ the web server during a job (busyweb.h)
// A connection that hands over its request a byte at a time and keeps what is written into a buffer of its own.
struct Client {
  const char *in = "";
  size_t at = 0, length = 0;
  bool open = true;
  char out[6000];
  int available() { return static_cast<int>(strlen(in + at)); }
  int read() { return in[at] ? static_cast<uint8_t>(in[at++]) : -1; }
  bool connected() { return open; }
  void write(const uint8_t *data, size_t n) {
    expect(length + n < sizeof(out), "the answer fits the test's buffer");
    memcpy(out + length, data, n);
    length += n;
    out[length] = 0;
  }
  void write_P(const char *data, size_t n) { write(reinterpret_cast<const uint8_t *>(data), n); }
};

static const uint8_t PAGE_BYTES[] = {'p', 'a', 'g', 'e'};
static const busyweb::Page PAGES[] = {{"/update", "text/html", PAGE_BYTES, sizeof(PAGE_BYTES)}};
static const char *webUser = "", *webPassword = "";
static int allocations = 0;

// The answer to request, whole; allocations counts what answering it took from the heap.
static std::string ask(const std::string &request) {
  static Client c;
  c = Client();
  c.in = request.c_str();
  const busyweb::Device d = {"mini\"split", "abc1234", 692672, 4194304, webUser, webPassword};
  const long before = news;
  busyweb::answer(c, d, PAGES, 1);
  allocations = static_cast<int>(news - before);
  return std::string(c.out, c.length);
}
static std::string get(const std::string &path, const std::string &headers = "") {
  return ask("GET " + path + " HTTP/1.1\r\nHost: dongle\r\n" + headers + "\r\n");
}
static std::string bodyOf(const std::string &reply) {
  const size_t at = reply.find("\r\n\r\n");
  if (at == std::string::npos) return "";
  const std::string body = reply.substr(at + 4);
  expect(reply.find("\r\nContent-Length: " + std::to_string(body.size()) + "\r\n") != std::string::npos &&
             reply.find("\r\nConnection: close\r\n") != std::string::npos,
         "the length, and the connection ends");
  return body;
}

// The short status carries the "online" and "signature" members the full document has, byte for byte.
static void sameAsInfo(const std::string &what) {
  std::string full;
  onlineAppendInfo(full);
  signingAppendInfo(full);
  const std::string reply = get("/api/v1/info");
  expect(allocations == 0, (what + ": no operator new").c_str());
  expect(!reply.compare(0, 17, "HTTP/1.1 200 OK\r\n"), (what + ": 200").c_str());
  const std::string body = bodyOf(reply);
  expect(body.find(full + ",\"sketch_size\":692672,\"flash_size\":4194304}") != std::string::npos,
         (what + ": the members of /api/v1/info").c_str());
  expect(body.find("{\"name\":\"mini\\\"split\",\"firmware\":\"2.4.0-rc1\",\"build_id\":\"abc1234\",\"copyright\":\"") == 0 &&
             body.find("\"library_notice\":\"This firmware") != std::string::npos && body.size() < busyweb::INFO_BYTES,
         (what + ": the device's members, within the buffer").c_str());
}

static void testBusy() {
  fresh();
  expect(!onlineBusy(), "idle: the web server serves");
  const char *why = nullptr;
  expect(onlineCheck(why) == 200 && onlineBusy(), "a check is a job");
  sameAsInfo("checking");
  run();
  expect(!onlineBusy() && has("\"latest\":\"2.4.1\""), "the check's end");

  expect(onlineInstall("2.4.1", why) == 200 && onlineBusy(), "an install is one");
  int seen = 0;
  for (int i = 0; i < 100000 && !up.ended; i++) {
    fake_ms += 100;
    onlineLoop();
    if (i % 3 == 0 && !up.ended) sameAsInfo("downloading"), seen++;
  }
  expect(seen > 3 && up.ended && up.data == theFile, "the status was asked during the download");
  expect(onlineBusy(), "until the restart");
  sameAsInfo("restarting");
  expect(get("/api/v1/info").find("\"state\":\"restarting\"") != std::string::npos, "it says restarting");

  // Everything else is refused, whatever its size; the update page itself is served.
  const std::string requests[] = {get("/api/state"), get("/api/v1/state"), get("/api/v1/events"), get("/"),
                                  get("/api/v1/info/x"), get("/" + std::string(400, 'a')),
                                  ask("POST /update HTTP/1.1\r\nContent-Length: 5\r\n\r\nhello"),
                                  ask("POST /api/v1/info HTTP/1.1\r\n\r\n"),
                                  ask("POST /api/config?a=1&b=2&c=3 HTTP/1.1\r\nX: " + std::string(600, 'b') + "\r\n\r\n")};
  for (const std::string &reply : requests)
    expect(!reply.compare(0, 34, "HTTP/1.1 503 Service Unavailable\r\n") && bodyOf(reply).find("\"error\":\"busy") != std::string::npos,
           "503");
  get("/api/state");
  expect(allocations == 0, "a refusal: no operator new");
  const std::string page = get("/update?testbuild=1");
  expect(bodyOf(page) == "page" && page.find("Content-Encoding: gzip\r\n") != std::string::npos &&
             page.find("Content-Type: text/html\r\n") != std::string::npos && allocations == 0,
         "the update page, without operator new");

  // A request that does not arrive: nothing is answered, and no more than the deadline is waited.
  const uint32_t before = fake_ms;
  expect(ask("").empty() && fake_ms - before <= busyweb::FIRST_BYTE_MS, "a silent connection");
  const uint32_t half = fake_ms;
  expect(ask("GET /api/v1/info HTTP/1.1\r\n").empty() && fake_ms - half <= busyweb::REQUEST_MS, "half a request");
  expect(ask("GET /api/v1/info HTTP/1.1\r\nX: " + std::string(3000, 'c') + "\r\n\r\n").empty(), "a head without end");

  // The web login, as the server asks for it.
  webUser = "me";
  webPassword = "secret";
  expect(!get("/api/v1/info").compare(0, 25, "HTTP/1.1 401 Unauthorized") &&
             get("/update").find("WWW-Authenticate: Basic realm=\"Login Required\"\r\n") != std::string::npos &&
             allocations == 0, "no login given");
  expect(!get("/api/v1/info", "Authorization: Basic bWU6c2VjcmV0\r\n").compare(0, 15, "HTTP/1.1 200 OK"), "me:secret");
  expect(!get("/api/v1/info", "authorization:  Basic bWU6c2VjcmV0\r\n").compare(0, 15, "HTTP/1.1 200 OK"), "any case");
  for (const char *bad : {"Basic bWU6c2VjcmV", "Basic bWU6c2VjcmV1", "Basic bWU6c2VjcmV0x", "Digest x", ""})
    expect(!get("/api/v1/info", std::string("Authorization: ") + bad + "\r\n").compare(0, 12, "HTTP/1.1 401"), bad);
  webPassword = "p";  // lengths that need padding: me:p, me:pw
  expect(busyweb::authorized("Basic bWU6cA==", "me", "p") && busyweb::authorized("Basic bWU6cHc=", "me", "pw"), "padding");
  webUser = webPassword = "";

  // A cancel ends a job with its reason.
  fresh();
  onlineCheck(why);
  onlineCancel("a factory reset was asked for");
  expect(!onlineBusy() && !reserved && has("factory reset"), "a check cancelled");
  ready();
  onlineInstall("2.4.1", why);
  for (int i = 0; i < 100 && !up.begun; i++) fake_ms += 100, onlineLoop();
  onlineCancel("a factory reset was asked for");
  expect(!onlineBusy() && !reserved && up.aborted, "an install cancelled");

  // A job that is refused leaves the last one's readings; the stack is read before the stored image is checked.
  fresh();
  fakeStack = 5000;
  connectTakes = 700;
  check();
  fake_ms += 60000;
  noRoom = "not enough free memory";
  expect(check() == 409 && has("\"connect_ms\":700") && has("\"stack_used\":5000"), "readings kept over a refusal");
  ready();
  fakeStack = 5100;
  afterEnd = 6000;  // the signature check goes deeper on the same stack
  expect(install("2.4.1") == 200 && has("\"stack_used\":5100"), "the TLS stack's own reading");
  afterEnd = 0;
}

// The second stack taken at boot (stack_hold.h): only with a block for it, once, and under the jobs' own references.
static void testBootHold() {
  using namespace tlsbudget;
  fakeThunkRefs = fakeThunkRepaints = 0;
  ESP.maxBlock = DRAM_BLOCK - 1;
  expect(!holdStackAtBoot() && fakeThunkRefs == 0 && fakeThunkRepaints == 0, "no block: nothing taken, on demand as before");
  ESP.maxBlock = DRAM_BLOCK;
  expect(DRAM_BLOCK == 6264 && holdStackAtBoot() && fakeThunkRefs == 1 && fakeThunkRepaints == 1, "taken at boot");
  expect(!holdStackAtBoot() && fakeThunkRefs == 1, "once");
  stack_thunk_add_ref();
  stack_thunk_del_ref();
  expect(fakeThunkRefs == 1, "a job's reference leaves it held");
  fakeThunkRefs = fakeThunkRepaints = 0;
  ESP.maxBlock = 4294967295u;
}

// The budget of tls_budget.h against the figures of the unit and of the build (tools/heap_budget.py holds the linked
// firmware against the same ones).
static void testBudget() {
  using namespace tlsbudget;
  const uint32_t second = SECOND_HEAP;
  // The reading with the stack held (2.4.0-rc7) after streams and bridge client were closed, against the static RAM of
  // the build of that reading, against the static RAM of the current build as its heap_budget line names it
  // (BUILT_STATIC: env esp8266_4m, 2.4.0-rc8 with Addendum 28), less the protocol module that is now on the heap; the frame log is in the second heap.
  const uint32_t BUILT_STATIC = 35000;
  const uint32_t idle = MEASURED_FREE - (BUILT_STATIC - MEASURED_STATIC) - MODULE_HEAP;
  expect(MEASURED_FREE == 21136 && MEASURED_STATIC == 40464, "the reading, the stack held");
  expect(MEASURED_FREE_LOW == 20848, "the lower reading");
  expect(MARGIN == 8192 && CHECK_HELD == 10680 && INSTALL_HELD == 11296 && UPLOAD_HELD == 10440 && OTA_HELD == 13160,
         "the four paths");
  expect(BRIDGE_HELD == 3688 && BRIDGE_CLOSING == 200 && POST_ARGS == 104 && UPLOAD_CHUNK == 1024, "what the paths are made of");
  expect(SPARE == 12000 && RELEASED == 3008 && LOG_BLOCK == 2120 && MODULE_HEAP == 1480, "what an update releases");
  expect(idle - CHECK_HELD >= SPARE, "the online check releases nothing");
  for (uint32_t path : {INSTALL_HELD, UPLOAD_HELD, OTA_HELD}) expect(idle + RELEASED - path >= SPARE, "the spare left");
  // The reading taken before the streams and the client were opened in the same session, 288 bytes lower (MEASURED_FREE_LOW). The
  // check releases nothing and keeps the bridge client: its room over the floor is at least 2000 with either reading.
  expect(idle - (MEASURED_FREE - MEASURED_FREE_LOW) - CHECK_HELD >= SPARE + 2000, "the check also against the lower reading");
  // A check keeps event streams only while SPARE stays free with them (streamsFit). One has to fit at either reading.
  expect(STREAM_HELD == 2144 && KEPT_BLOCK == 10440 && BRIDGE_OPEN == 264, "what a kept stream is counted with");
  expect(idle - (CHECK_HELD + STREAM_HELD) >= SPARE && idle - (MEASURED_FREE - MEASURED_FREE_LOW) - (CHECK_HELD + STREAM_HELD) >= SPARE,
         "one stream can be kept");
  struct Need { uint32_t streams; bool bridge; uint32_t free; };
  for (const Need &n : {Need{0, false, 22680}, Need{1, false, 24824}, Need{2, false, 26968},
                        Need{0, true, 22416}, Need{1, true, 24560}, Need{2, true, 26704}}) {
    expect(streamsFit(n.free, KEPT_BLOCK, n.streams, n.bridge), "streams: room at the need");
    expect(!streamsFit(n.free - 1, KEPT_BLOCK, n.streams, n.bridge), "streams: one byte under");
    expect(!streamsFit(n.free, KEPT_BLOCK - 1, n.streams, n.bridge), "streams: no block");
  }
  expect(IRAM_NEED == 13062 && iramFits(second - JOB_BUFFERS, second - JOB_BUFFERS),
         "and the second heap, with an install's buffers");
  // The frame log is there for a check and for an install's first look, which therefore comes before the range buffer.
  expect(CHECK_IRAM == 4176 && iramFits(second - CHECK_IRAM, second - CHECK_IRAM), "a check beside the frame log");
  expect(!iramFits(second - CHECK_IRAM - (PIECE + PIECE_PAD), second), "no room for the range buffer at that look");
  expect(JOB_BUFFERS == 4112 && LINE_BYTES == 2050 && PIECE == 2048, "the buffers' blocks");
  expect(SAVE_OWN == 3464 && SAVE_UPDATE == 4300, "a settings save's records");
  // A job's first look: the margin stays whole whether or not the stack is held already.
  expect(HELD_BOOT_NEED == 11264 && DRAM_NEED == HELD_BOOT_NEED + THUNK, "the stack is counted once");
  expect(dramFits(HELD_BOOT_NEED, HELD_BLOCK, false, true) && !dramFits(HELD_BOOT_NEED - 1, 16000, false, true) &&
             !dramFits(HELD_NEED, 16000, false, true),
         "stack held since boot");
  expect(dramFits(DRAM_NEED, DRAM_BLOCK, false, false) && !dramFits(DRAM_NEED - 1, 16000, false, false) &&
             !dramFits(30000, THUNK, false, false),
         "stack still to be taken");
  // Updater takes 4096 bytes only while more than 8192 are free, so more than 4096 stay with the connection open,
  // and with it closed there is room for the next one.
  expect(HELD_NEED == 4096 && dramFits(8193 - 4096, HELD_BLOCK, true, true),
         "a further connection with the 4096 byte buffer held");
  expect(!dramFits(HELD_NEED - 1, 8000, true, true) && !dramFits(8000, HELD_BLOCK - 1, true, true) &&
             !iramFits(IRAM_NEED - 1, IRAM_NEED) && !iramFits(IRAM_NEED, 4096),
         "too little is refused");
}

#ifdef MSB_TEST_NOMEM
// Env esp8266_4m_test_nomem (design 26.7, T3): every connection of an install after its first fails for lack of
// memory, and the failure path runs. A check keeps all its connections.
static void testNoMemHook() {
  fresh();
  check();
  expect(has("\"latest\":\"2.4.1\""), "a check is not touched");
  ready();
  const int before = connections;
  expect(install("2.4.1") == 200, "the install starts");
  expect(connections - before == 1 && has("\"state\":\"error\"") && has("not enough free memory") &&
             has("\"install_failed\":true"),
         "its second connection fails");
  expect(!up.begun && !up.ended && reboots == 1 && !onlineActive() && !reserved && held == 0,
         "nothing written, the stopped services restart, all given back");
}
#endif

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  fixtures = argv[1];
#ifdef MSB_TEST_NOMEM
  testNoMemHook();
  printf("online update with the test hook: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
#endif
  testCheck();
  testPreCheck();
  testInstall();
  testPrefs();
  testDaily();
  testMemory();
  testRoomPerConnection();
  testCheckRetry();
  testLateBytes();
  testBusy();
  testButtonReset();
  testRoom();
  testBootHold();
  testBudget();
  printf("online update: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
