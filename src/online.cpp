// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// online.cpp - see online.h. Network access is hal::tls (hal/tls.h); the host tests put a model of GitHub behind it.
#include <Arduino.h>
#include <new>
#include <string>
#include "online.h"
#include "cloud.h"
#include "diag.h"
#include "jsonout.h"
#include "online_sizes.h"
#include "netmgr.h"
#include "onlineprefs.h"
#include "relsig.h"
#include "safemode.h"
#include "upload.h"
#include "web.h"
#include "hal/rng.h"
#include "hal/tls.h"

namespace {
const char REPO[] = "/zombu4/mini-split-buddy";
const char API_TAGS[] = "/repos/zombu4/mini-split-buddy/git/matching-refs/tags/v";
using tlsbudget::HEADER_LINE_MAX;
using tlsbudget::LINE_BYTES;
using tlsbudget::PIECE;
const uint32_t IDLE_MS = 10000;         // without a byte
const uint32_t CHECK_MS = 30000;        // for a whole check
const uint32_t INSTALL_MS = 600000;     // for a whole download
const uint32_t MANUAL_MS = 60000;       // between manual checks
const uint32_t DAY_MS = 86400000;
const uint32_t FIRST_MS = 300000;       // the first daily check: this long after boot, plus up to SPREAD_MS
const uint32_t SPREAD_MS = 600000;
const int RETRIES = 5, REDIRECTS = 3;

// ---------------------------------------------------------------- one answer
// Takes an HTTP/1.1 answer in pieces: the status line, the few headers looked at, then the body (by length, chunked
// or up to the close).
class Reply {
 public:
  // line: LINE_BYTES of the caller's, kept as long as this is used.
  void buffer(char *line) { line_ = line; }

  void reset() {
    status = 0;
    location = std::string();
    longLocation = chunked = closes = nextPage = hasRange = headersDone = done = bad = false;
    length = -1;
    rangeFrom = rangeTotal = 0;
    fill_ = 0;
    over_ = false;
    state_ = STATUS;
    left_ = 0;
  }

  // Consumes some of in[0..n); returns how much. body / bodyLen: the body bytes among them, if any.
  size_t take(const uint8_t *in, size_t n, const uint8_t *&body, size_t &bodyLen) {
    bodyLen = 0;
    if (done || bad) return n;
    if (state_ == BODY || state_ == CHUNK) {
      size_t k = n;
      if (length >= 0 || state_ == CHUNK) k = left_ < n ? left_ : n;
      body = in;
      bodyLen = k;
      if (length >= 0 || state_ == CHUNK) {
        left_ -= k;
        if (!left_) {
          if (state_ == CHUNK) state_ = CHUNK_END;
          else done = true;
        }
      }
      return k;
    }
    const uint8_t c = in[0];
    if (c != '\n') {
      if (fill_ < HEADER_LINE_MAX + 1) line_[fill_++] = static_cast<char>(c);
      else over_ = true;
      return 1;
    }
    if (fill_ && line_[fill_ - 1] == '\r') fill_--;
    if (fill_ > HEADER_LINE_MAX) over_ = true;
    line_[fill_ > HEADER_LINE_MAX ? HEADER_LINE_MAX : fill_] = 0;
    line();
    fill_ = 0;
    over_ = false;
    return 1;
  }

  // The connection closed: an answer without a length ends with it.
  void closed() {
    if (state_ == BODY && length < 0) done = true;
    else if (!done) bad = true;
  }

  int status = 0;
  std::string location;
  bool longLocation = false, chunked = false, closes = false, nextPage = false, hasRange = false, headersDone = false,
       done = false, bad = false;
  long length = -1;
  uint32_t rangeFrom = 0, rangeTotal = 0;

 private:
  enum State { STATUS, HEADER, BODY, CHUNK_SIZE, CHUNK, CHUNK_END, TRAILER };

  // The value behind "name:" (name in lower case), or nullptr.
  const char *value(const char *name) const {
    size_t i = 0;
    for (; name[i]; i++) {
      const char c = line_[i];
      if ((c >= 'A' && c <= 'Z' ? c + 32 : c) != name[i]) return nullptr;
    }
    if (line_[i++] != ':') return nullptr;
    while (line_[i] == ' ' || line_[i] == '\t') i++;
    return line_ + i;
  }

  void line() {
    if (state_ == STATUS) {
      if (strncmp(line_, "HTTP/1.", 7) || !line_[7] || line_[8] != ' ') {
        bad = true;
        return;
      }
      status = atoi(line_ + 9);
      closes = line_[7] == '0';
      state_ = HEADER;
      return;
    }
    if (state_ == CHUNK_SIZE) {
      char *end = nullptr;
      left_ = strtoul(line_, &end, 16);
      if (end == line_ || left_ > 0x100000) bad = true;
      else state_ = left_ ? CHUNK : TRAILER;
      return;
    }
    if (state_ == CHUNK_END) {
      if (line_[0]) bad = true;
      else state_ = CHUNK_SIZE;
      return;
    }
    if (state_ == TRAILER) {
      if (!line_[0]) done = true;
      return;
    }
    if (!line_[0]) {  // the headers end
      headersDone = true;
      if (chunked) {
        length = -1;
        state_ = CHUNK_SIZE;
      } else {
        left_ = length < 0 ? 0 : length;
        state_ = BODY;
        if (!length || status == 204 || status == 304) done = true;
      }
      return;
    }
    if (const char *v = value("location")) {
      if (over_) longLocation = true;
      else location = v;
    } else if (const char *v = value("content-length")) {
      length = strtol(v, nullptr, 10);
    } else if (const char *v = value("transfer-encoding")) {
      chunked = strstr(v, "chunked") != nullptr;
    } else if (const char *v = value("connection")) {
      if (strstr(v, "close") || strstr(v, "Close")) closes = true;
    } else if (const char *v = value("link")) {
      // A list too long for the buffer may name a next page past its end.
      if (over_ || strstr(v, "rel=\"next\"")) nextPage = true;
    } else if (const char *v = value("content-range")) {
      unsigned long from = 0, to = 0, total = 0;
      if (sscanf(v, "bytes %lu-%lu/%lu", &from, &to, &total) == 3 && from <= to && to < total) {
        hasRange = true;
        rangeFrom = from;
        rangeTotal = total;
      }
    }
  }

  char *line_ = nullptr;
  size_t fill_ = 0;
  unsigned long left_ = 0;
  bool over_ = false;
  State state_ = STATUS;
};

// ---------------------------------------------------------------- the tag list
// Keeps the highest release or release candidate among the names behind "refs/tags/v in the body.
class Tags {
 public:
  void add(const uint8_t *data, size_t n) {
    static const char NEEDLE[] = "\"refs/tags/v";
    for (size_t i = 0; i < n; i++) {
      const char c = static_cast<char>(data[i]);
      if (matched_ == sizeof(NEEDLE) - 1) {
        if (c == '"') {
          name_[fill_] = 0;
          consider();
          matched_ = fill_ = 0;
        } else if (fill_ < sizeof(name_) - 1) {
          name_[fill_++] = c;
        } else {
          matched_ = fill_ = 0;
        }
        continue;
      }
      matched_ = c == NEEDLE[matched_] ? matched_ + 1 : c == NEEDLE[0] ? 1 : 0;
    }
  }
  uint32_t number = 0;  // 0: no version tag
  char best[24] = "";

 private:
  void consider() {
    const RelVersion v = relVersion(name_);
    // Tags are vX.Y.Z and vX.Y.Z-rcN; any other name is not a release.
    if (!v.ok || !(v.number & 0xFF) || v.number <= number || strlen(name_) >= sizeof(best)) return;
    number = v.number;
    strcpy(best, name_);
  }
  size_t matched_ = 0, fill_ = 0;
  char name_[24];
};

// ---------------------------------------------------------------- the run
enum Job { NONE, CHECK, INSTALL };
enum Phase { TAGS, ASSET, LATEST, RESOLVE, FIRST, PIECES };

struct Run {
  ~Run() {
    hal::tls::release(line);
    hal::tls::release(piece);
  }
  char *line = nullptr;  // reply's line buffer
  Phase phase = LATEST;
  // the request
  std::string host, path;
  uint32_t from = 0, want = 0;  // the range asked for, want 0: none
  bool sent = false, reused = false, got = false;
  uint32_t lastByte = 0, started = 0, waitFrom = 0, waitMs = 0;
  int attempts = 0, redirects = 0;
  Reply reply;
  Tags tags;
  // install
  std::string assetHost, assetPath, version;
  uint32_t number = 0, total = 0, offset = 0, have = 0;
  bool begun = false;
  bool stackRead = false;  // the stack's reading was taken before the stored image was checked
  // The body of the range in hand, PIECE bytes of hal::tls::scratch. An install only: a check asks for no range.
  uint8_t *piece = nullptr;
#ifdef MSB_TEST_NOMEM
  int connections = 0;  // new ones of this job
#endif
};

Job job = NONE;
Run *run = nullptr;
std::string connectedTo;  // the host of the open connection
OnlinePrefs prefs;

// the last check, kept for the page
std::string latest, lastError, note;
uint32_t latestNumber = 0, checkedAt = 0, manualAt = 0, nextDaily = 0;
bool checked = false, manualDone = false, crashBoot = false, installed = false, installFailed = false;
// Readings of the last job: the longest open() (name lookup, TCP, handshake) and the most used of the TLS stack.
uint32_t connectMs = 0, stackBytes = 0;
// apiMakeRoom's first look of a check (the main heap is under 64 KB); openBefore 0: no look was made.
struct Room {
  uint16_t free, block;
  uint8_t openBefore, openAfter;
} room = {};
// And of its connections (hal/tls.h): the last TLS error, and the bytes read after a close was seen.
int tlsError = 0;
uint32_t lateBytes = 0;

void disconnect() {
  hal::tls::close();
  connectedTo.clear();
}

// The readings of the job's connections and of the TLS stack. The signature check of a stored image runs on the same
// stack, so they are taken before it.
void readJob() {
  if (const uint32_t used = hal::tls::stackUsed()) stackBytes = used;
  if (const int error = hal::tls::lastError()) tlsError = error;
  if (const uint32_t bytes = hal::tls::lateBytes()) lateBytes = bytes;
}

void finish() {
  if (!run || !run->stackRead) readJob();
  disconnect();
  hal::tls::unreserve();
  delete run;
  run = nullptr;
  job = NONE;
}

// A check ends: found names the newest release, or why says what went wrong.
void checkDone(const char *found, uint32_t number, const char *why) {
  checked = true;
  checkedAt = millis();
  latest = found ? found : "";
  latestNumber = found ? number : 0;
  lastError = why ? why : "";
  finish();
}

// A download ends without an install. Whatever was staged is discarded and, where services were stopped, the dongle
// restarts, a little later so that the page can read the reason.
void installFail(const char *why) {
  lastError = uploadError().length() ? uploadError().c_str() : why;
  installFailed = true;
  if (run->begun) uploadAbort();
  if (flashWriteActive()) scheduleReboot(5000);
  finish();
}

void fail(const char *why) {
  if (job == CHECK) checkDone(nullptr, 0, why);
  else installFail(why);
}

void request(Phase phase, const std::string &host, const std::string &path, uint32_t from = 0, uint32_t want = 0) {
  run->phase = phase;
  run->host = host;
  run->path = path;
  run->from = from;
  run->want = want;
  run->sent = false;
  run->have = 0;
}

std::string downloadPath() {
  return std::string(REPO) + "/releases/download/v" + run->version + "/" + releaseAsset();
}

void askLatest() { request(LATEST, "github.com", std::string(REPO) + "/releases/latest"); }

// Splits an https URL of a host a redirect may go to: github.com or <name>.githubusercontent.com.
bool allowedUrl(const std::string &url, std::string &host, std::string &path) {
  if (url.compare(0, 8, "https://")) return false;
  const size_t slash = url.find('/', 8);
  if (slash == std::string::npos) return false;
  host = url.substr(8, slash - 8);
  path = url.substr(slash);
  for (char c : host)
    if (!relDigit(c) && !(c >= 'a' && c <= 'z') && c != '.' && c != '-') return false;
  static const char SUFFIX[] = ".githubusercontent.com";
  const size_t n = sizeof(SUFFIX) - 1;
  for (char c : path)
    if (static_cast<unsigned char>(c) <= ' ') return false;
  return host == "github.com" || (host.size() > n && !host.compare(host.size() - n, n, SUFFIX));
}

void requestRange(Phase phase, uint32_t from, uint32_t want) {
  request(phase, run->assetHost, run->assetPath, from, want);
}

void nextPiece() {
  const uint32_t left = run->total - run->offset;
  requestRange(PIECES, run->offset, left < PIECE ? left : PIECE);
}

// A request's last try failed: why, with what the connections of the job showed.
void failRequest(const char *why) {
  char detail[160];
  snprintf(detail, sizeof(detail), "%s (TLS error %d, %lu bytes read after a close)", why, hal::tls::lastError(),
           static_cast<unsigned long>(hal::tls::lateBytes()));
  fail(detail);
}

// The request in hand did not get its answer: try the same again, later. A check does so once, a download RETRIES
// times for each part.
void retry(const char *why) {
  disconnect();
  if (job == CHECK && (run->phase == TAGS || run->phase == ASSET)) {
    note = "pre-releases could not be checked";
    askLatest();
    return;
  }
  if (run->attempts >= (job == CHECK ? 1 : RETRIES)) {
    failRequest(why);
    return;
  }
  run->waitFrom = millis();
  run->waitMs = 1000u << run->attempts;
  run->attempts++;
  run->sent = false;
  run->have = 0;
}

// Opens the connection if needed and sends the request.
void send() {
  Reply &r = run->reply;
  r.reset();
  run->got = false;
  run->reused = connectedTo == run->host;
  if (!run->reused) {
    disconnect();
    // Before every new connection, a redirect's and a retry's too: without the room, open() could restart the dongle.
    if (const char *why = hal::tls::roomError()) {
      fail(why);
      return;
    }
#ifdef MSB_TEST_NOMEM
    // A fault built in for one check on a dongle (design 26.7, T3): every connection of an install after its first
    // fails as one without room does. Such an image is never published: tools/sign_release.py looks for this mark.
    const volatile char *mark = "MSB-TEST-NOMEM";
    if (job == INSTALL && run->connections++ && *mark) {
      fail("not enough free memory");
      return;
    }
#endif
    diagFeed();
    const uint32_t before = millis();
    const bool opened = hal::tls::open(run->host.c_str());
    if (millis() - before > connectMs) connectMs = millis() - before;
    if (!opened) {
      if (hal::tls::fatal()) fail("the server sends records larger than the dongle can take");
      else retry("no secure connection to GitHub");
      return;
    }
    connectedTo = run->host;
  }
  std::string text = "GET " + run->path + " HTTP/1.1\r\nHost: " + run->host +
                     "\r\nUser-Agent: minisplit-buddy\r\nConnection: " + (run->want ? "keep-alive" : "close") + "\r\n";
  if (run->want) {
    char range[48];
    snprintf(range, sizeof(range), "Range: bytes=%lu-%lu\r\n", static_cast<unsigned long>(run->from),
             static_cast<unsigned long>(run->from + run->want - 1));
    text += range;
  }
  text += "\r\n";
  if (!hal::tls::write(reinterpret_cast<const uint8_t *>(text.data()), text.size())) {
    if (run->reused) disconnect();  // the server had closed it: the next pass opens a new one
    else retry("the request could not be sent");
    return;
  }
  run->sent = true;
  run->lastByte = millis();
}

void rangeArrived();  // the bytes of the range in hand are complete

// A redirect or a status: true if the answer's headers are all that is needed.
bool statusOnly() { return run->phase == ASSET || run->phase == LATEST || run->phase == RESOLVE; }

void headersArrived() {
  Reply &r = run->reply;
  if (run->phase == ASSET) {
    disconnect();
    if (r.status == 302) checkDone(run->tags.best, run->tags.number, nullptr);
    else {
      note = "pre-releases could not be checked";
      askLatest();
    }
  } else if (run->phase == LATEST) {
    disconnect();
    const size_t at = r.location.rfind("/releases/tag/v");
    if (r.status == 302 && !r.longLocation && at != std::string::npos) {
      const std::string name = r.location.substr(at + 15);
      const RelVersion v = relVersion(name.c_str());
      if (v.ok && (v.number & 0xFF) == REL_PRE_FINAL) {
        checkDone(name.c_str(), v.number, nullptr);
        return;
      }
    }
    fail("could not check: GitHub did not name a release");
  } else if (run->phase == RESOLVE) {
    disconnect();
    if (r.status == 404) {
      fail("this release has no file for this dongle");
    } else if (r.status != 302 && r.status != 301 && r.status != 307) {
      retry("GitHub did not answer the download request");
    } else if (r.longLocation) {
      fail("the download address is too long");
    } else {
      std::string host, path;
      if (!allowedUrl(r.location, host, path)) {
        fail("the download is redirected to an address that is not GitHub's");
      } else if (host == "github.com") {
        if (++run->redirects > REDIRECTS) fail("too many redirects");
        else request(RESOLVE, host, path);
      } else {
        run->assetHost = host;
        run->assetPath = path;
        if (run->begun) nextPiece();  // a new address for the rest of the file
        else requestRange(FIRST, 0, PIECE);
      }
    }
  } else if (run->phase == TAGS) {
    if (r.status != 200 || r.nextPage) {
      disconnect();
      note = "pre-releases could not be checked";
      askLatest();
    }
  } else if (r.status != 206 || !r.hasRange || r.rangeFrom != run->from) {
    // A download address that has run out answers 403: ask for a new one.
    disconnect();
    const bool stale = r.status == 401 || r.status == 403 || r.status == 404;
    retry("a part of the file was not delivered");
    if (run && stale) {
      run->redirects = 0;
      request(RESOLVE, "github.com", downloadPath());
    }
  } else if (run->total && r.rangeTotal != run->total) {
    fail("the file changed during the download");
  } else {
    run->total = r.rangeTotal;
    if (run->want > run->total - run->from) run->want = run->total - run->from;
    if (r.length != static_cast<long>(run->want)) retry("a part of the file has the wrong length");
  }
}

void bodyArrived(const uint8_t *data, size_t n) {
  if (run->phase == TAGS) {
    run->tags.add(data, n);
  } else if (run->want && run->have + n <= run->want) {
    memcpy(run->piece + run->have, data, n);
    run->have += n;
  }
}

void answerComplete() {
  if (run->phase == TAGS) {
    disconnect();
    if (!run->tags.number) {
      note = "pre-releases could not be checked";
      askLatest();
      return;
    }
    run->version = run->tags.best;
    request(ASSET, "github.com", downloadPath());
  } else if (run->want) {
    if (run->have != run->want) {
      retry("a part of the file is cut short");
      return;
    }
    if (run->reply.closes) disconnect();
    run->attempts = 0;
    rangeArrived();
  }
}

// Hands bytes of the file to the upload; false after a refusal (the run is then over).
bool feed(uint8_t *data, size_t n) {
  uploadData(data, n);
  if (uploadError().length()) {
    fail("the file was refused");
    return false;
  }
  return true;
}

// A new file of the upload, as a download: it always has to be a signed release that is newer than the running one
// (upload.h), whatever "Require signed firmware" says.
void newDownload() {
  uploadNew();
  UploadSource from;
  from.online = true;
  from.offerPre = prefs.offerPre;
  from.expect = run->number;
  uploadSource(from);
}

bool begin() {
  newDownload();
  uploadBegin(run->total, false);
  run->begun = true;
  if (uploadError().length()) {
    fail("the update could not be started");
    return false;
  }
  diagPause(false);  // loop() keeps running during the download, so its stall watchdog does too
  return true;
}

void complete() {
  disconnect();  // its memory is free again for the checks of the stored image
  readJob();
  run->stackRead = true;
  uploadEnd();
  if (uploadError().length() || !uploadTake()) {
    fail("the file was refused");
    return;
  }
  installed = true;
  lastError.clear();
  scheduleReboot(1500);
  finish();
}

void rangeArrived() {
  if (run->phase == FIRST) {
    if (!begin() || !feed(run->piece, run->want)) return;
    run->offset = run->want;
  } else {
    if (!feed(run->piece, run->want)) return;
    run->offset += run->want;
  }
  if (run->offset >= run->total) complete();
  else nextPiece();
}

// One step of the job in hand.
void step() {
  const uint32_t now = millis();
  if (now - run->started >= (job == CHECK ? CHECK_MS : INSTALL_MS)) {
    fail(job == CHECK ? "could not check: GitHub did not answer in time" : "the download took too long");
    return;
  }
  if (run->waitMs) {
    if (now - run->waitFrom < run->waitMs) return;
    run->waitMs = 0;
  }
  if (!run->sent) {
    send();
    return;
  }
  uint8_t in[512];
  for (int round = 0; round < 8; round++) {
    const int got = hal::tls::read(in, sizeof(in));
    if (got == 0) break;
    if (got < 0) {
      if (hal::tls::fatal()) {
        fail("the server sends records larger than the dongle can take");
        return;
      }
      run->reply.closed();
      if (run->reply.done) {
        disconnect();
        answerComplete();
      } else if (run->reused && !run->got) {
        disconnect();
        run->sent = false;  // the kept connection was closed: the same request on a new one
      } else {
        retry("the connection broke off");
      }
      return;
    }
    run->got = true;
    run->lastByte = now;
    for (size_t at = 0; at < static_cast<size_t>(got);) {
      const bool before = run->reply.headersDone;
      const uint8_t *body = nullptr;
      size_t bodyLen = 0;
      at += run->reply.take(in + at, got - at, body, bodyLen);
      if (run->reply.bad) {
        retry("an answer that is not understood");
        return;
      }
      if (!before && run->reply.headersDone) {
        const bool only = statusOnly();
        const Phase phase = run->phase;
        headersArrived();
        // The run may be over, or on its next request.
        if (!run || only || run->phase != phase || !run->sent) return;
      }
      if (bodyLen) bodyArrived(body, bodyLen);
      if (run->reply.done) {
        answerComplete();
        return;
      }
    }
  }
  if (millis() - run->lastByte >= IDLE_MS) retry("the server stopped answering");
}

bool start(Job what) {
  run = new (std::nothrow) Run();
  if (!run) return false;
  run->line = static_cast<char *>(hal::tls::scratch(LINE_BYTES));
  if (!run->line) {
    delete run;
    run = nullptr;
    return false;
  }
  run->reply.buffer(run->line);
  job = what;
  run->started = millis();
  return true;
}

const char *startCheck() {
  cloudPause();  // the link's memory is free before the job looks for its own, and before it closes an event stream
  if (!start(CHECK)) return "not enough free memory";
  if (const char *why = hal::tls::reserve()) {  // with the run's own memory already taken
    finish();
    return why;
  }
  connectMs = stackBytes = lateBytes = 0;  // a refused job leaves the last one's readings
  tlsError = 0;
  room = Room();
  freeForOnlineJob();  // before the connection is opened, and only for a check that runs
  note.clear();
  lastError.clear();
  if (prefs.offerPre) request(TAGS, "api.github.com", API_TAGS);
  else askLatest();
  return nullptr;
}

void daily() {
  const uint32_t now = millis();
  if (static_cast<int32_t>(now - nextDaily) < 0) return;
  if (!prefs.daily || gBootMode != BOOT_NORMAL || crashBoot || flashWriteActive() ||
      !netStaConnected()) {
    // A check that is due stays due from now on: left in the past for more than 24.8 days (the check switched off,
    // no network), the signed difference above would turn and hold the check back for as long again.
    nextDaily = now;
    return;
  }
  nextDaily = now + DAY_MS;  // a failed one too waits a day
  if (const char *why = startCheck()) checkDone(nullptr, 0, why);
}

// The "online" member of /api/v1/info. Nothing here allocates: what out does with the text is its own matter.
template <class Out> void writeInfo(Out &j) {
  const char *state = installed ? "restarting"
                      : job == INSTALL ? "downloading"
                      : job == CHECK ? "checking"
                      : !lastError.empty() ? "error"
                                           : "idle";
  auto text = [&j](const std::string &s) {
    if (s.empty()) j.add("null");
    else jsonQuoted(j, s.c_str());
  };
  auto yes = [&j](bool v) { j.add(v ? "true" : "false"); };
  auto number = [&j](bool known, uint32_t n) {
    if (known) jsonNumber(j, n);
    else j.add("null");
  };
  j.add(",\"online\":{\"state\":");
  jsonQuoted(j, state);
  j.add(",\"latest\":");
  text(latest);
  j.add(",\"prerelease\":");
  yes(latestNumber && (latestNumber & 0xFF) != REL_PRE_FINAL);
  j.add(",\"installable\":");
  yes(latestNumber > releaseRunning());
  j.add(",\"checked_s_ago\":");
  number(checked, (millis() - checkedAt) / 1000);
  uint32_t percent = installed ? 100 : 0;
  if (job == INSTALL && run->total) percent = static_cast<uint32_t>(100ull * run->offset / run->total);
  j.add(",\"progress\":");
  number(job == INSTALL || installed, percent);
  j.add(",\"error\":");
  text(lastError);
  j.add(",\"note\":");
  text(note);
  j.add(",\"daily\":");
  yes(prefs.daily);
  j.add(",\"offer_pre\":");
  yes(prefs.offerPre);
  j.add(",\"connect_ms\":");
  number(connectMs, connectMs);
  j.add(",\"stack_used\":");
  number(stackBytes, stackBytes);
  j.add(",\"room\":");
  if (room.openBefore) {
    j.add("{\"free\":");
    jsonNumber(j, room.free);
    j.add(",\"block\":");
    jsonNumber(j, room.block);
    j.add(",\"streams_open\":");
    jsonNumber(j, room.openBefore);
    j.add(",\"streams_kept\":");
    jsonNumber(j, room.openAfter);
    j.add("}");
  } else {
    j.add("null");
  }
  j.add(",\"tls_error\":");
  if (tlsError) {
    char text_of[12];
    snprintf(text_of, sizeof(text_of), "%d", tlsError);
    j.add(text_of);
  } else {
    j.add("null");
  }
  j.add(",\"late_bytes\":");
  jsonNumber(j, lateBytes);
  j.add(",\"install_failed\":");
  yes(installFailed);
  j.add("}");
}
}  // namespace

void onlineBegin() {
  finish();
  prefs = onlinePrefsLoad();
  latest.clear();
  lastError.clear();
  note.clear();
  latestNumber = 0;
  checked = manualDone = installed = installFailed = false;
  connectMs = stackBytes = lateBytes = 0;
  tlsError = 0;
  room = Room();
  crashBoot = safeModeCrashCount() > 0;  // this boot followed a crash or watchdog reset
  nextDaily = millis() + FIRST_MS + hal::rng::next() % SPREAD_MS;
}

void onlineLoop() {
  if (job == NONE) {
    daily();
    return;
  }
  // A manual upload has begun: the check gives way.
  if (job == CHECK && flashWriteActive()) {
    checkDone(nullptr, 0, "an update was started");
    return;
  }
  step();
}

bool onlineActive() { return job == INSTALL || installed; }

int onlineCheck(const char *&why) {
  why = nullptr;
  if (job != NONE || installed || flashWriteActive()) why = "busy with an update or a check";
  if (why) return 409;
  if (manualDone && millis() - manualAt < MANUAL_MS) {
    why = "checked less than a minute ago";
    return 429;
  }
  why = startCheck();
  if (why) return 409;
  manualDone = true;
  manualAt = millis();
  return 200;
}

int onlineInstall(const char *version, const char *&why) {
  why = nullptr;
  const RelVersion v = relVersion(version);
  if (job != NONE || installed || flashWriteActive()) why = "busy with an update or a check";
  else if (!v.ok || latest.empty() || latest != version) why = "check for updates first: that is not the version found";
  else if (latestNumber <= releaseRunning()) why = "not newer than the running firmware";
  else if ((latestNumber & 0xFF) != REL_PRE_FINAL && !prefs.offerPre) why = "a pre-release, and \"Offer pre-releases\" is off";
  if (why) return 409;
  cloudPause();
  if (!start(INSTALL)) {
    why = "not enough free memory";
    return 409;
  }
  run->version = latest;
  run->number = latestNumber;
  uploadNew();  // a reason left by an earlier manual upload is not this download's
  lastError.clear();
  installFailed = false;
  // All the memory the download needs is taken or looked for before anything is stopped or erased: a refusal for
  // lack of it leaves everything running. Stopping the services then only frees more.
  // The room is looked at before the range buffer is taken: the second heap holds the frame log here, which
  // uploadPrepare() releases before the first connection (tls_budget.h, CHECK_IRAM).
  why = hal::tls::reserve();
  if (!why) {
    run->piece = static_cast<uint8_t *>(hal::tls::scratch(PIECE));
    if (!run->piece) why = "not enough free memory";
  }
  if (!why) why = uploadPrepare();
  if (why) {
    finish();
    return 409;
  }
  connectMs = stackBytes = lateBytes = 0;
  tlsError = 0;
  room = Room();
  request(RESOLVE, "github.com", downloadPath());
  return 200;
}

int onlineOptions(int daily, int offerPre, const char *&why) {
  why = nullptr;
  if (job != NONE || installed || flashWriteActive()) {
    why = "busy with an update or a check";
    return 409;
  }
  OnlinePrefs next = prefs;
  if (daily >= 0) next.daily = daily;
  if (offerPre >= 0) next.offerPre = offerPre;
  if (next.daily == prefs.daily && next.offerPre == prefs.offerPre) return 200;
  // The record holds signing.cpp's switch too: only these two fields are changed in it.
  OnlinePrefs stored = onlinePrefsLoad();
  stored.daily = next.daily;
  stored.offerPre = next.offerPre;
  if (!onlinePrefsSave(stored)) {
    why = "flash write failed";
    return 409;
  }
  if (next.offerPre != prefs.offerPre) {  // the last result was for the other choice
    latest.clear();
    note.clear();
    latestNumber = 0;
    checked = false;
  }
  prefs = next;
  return 200;
}

void onlineAppendInfo(std::string &j) {
  StringOut out{j};
  writeInfo(out);
}

void onlineStatusInfo(FixedOut &j) { writeInfo(j); }

bool onlineBusy() { return job != NONE || installed; }

void onlineCancel(const char *why) {
  if (job != NONE) fail(why);
}

void onlineNoteRoom(uint32_t free, uint32_t block, size_t openBefore, size_t openAfter) {
  room = {static_cast<uint16_t>(free), static_cast<uint16_t>(block), static_cast<uint8_t>(openBefore),
          static_cast<uint8_t>(openAfter)};
}
