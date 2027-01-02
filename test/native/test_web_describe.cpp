// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Host-side test of GET /api/v1/settings (src/web.cpp, cut out by run.sh): the pieces of the description, and that a
// client which is gone or takes too long is closed and sent nothing more. Build and run: sh test/native/run.sh
#include <Arduino.h>
#include <memory>
#include <string>
#include <vector>

uint32_t fake_ms = 1000;
EspStub ESP;

static int fails = 0, checks = 0;
static void expect(bool ok, const std::string &what) {
  checks++;
  if (!ok) { fails++; printf("FAIL: %s\n", what.c_str()); }
}

#define CONTENT_LENGTH_UNKNOWN ((size_t)-1)
struct Config {};
struct LiveNet {};
enum { BOOT_NORMAL, BOOT_SAFE_DEFAULTS };
static int gBootMode = BOOT_NORMAL;
namespace hal::wifi { static String secondDnsText() { return String(); } }
static const size_t SETTINGS_NFIELDS = 48;
static std::string settingsDescribeGroups() { return "[]"; }
static std::string settingsDescribeField(size_t i) { return std::to_string(i); }
static std::string settingsDescribeTail(const Config &, const LiveNet &, const std::string &, bool) { return "]}"; }
static bool settingsAuthOk() { return true; }
static void settingsRecord(Config &) {}
static LiveNet liveNet() { return LiveNet(); }

static struct Server {
  struct Client {
    bool up = true;
    int stops = 0;
    bool connected() const { return up; }
    void stop() { up = false; stops++; }
  } peer;
  std::vector<std::string> pieces;
  uint32_t pieceMs = 0;  // what one piece takes to go out
  size_t goneAt = 0;     // the client is gone while this piece is sent, 0 = it stays
  Client &client() { return peer; }
  void setContentLength(size_t) {}
  void send(int, const String &, const char *) {}
  void sendContent(const char *piece) {
    fake_ms += pieceMs;
    pieces.push_back(piece);
    if (pieces.size() == goneAt) peer.up = false;
  }
} server;

#include "msb_describe.inc"

static void request(uint32_t pieceMs, size_t goneAt) {
  server = Server();
  server.pieceMs = pieceMs;
  server.goneAt = goneAt;
  handleSettingsDescription();
}

int main() {
  const size_t all = SETTINGS_NFIELDS + 3;  // the head, the fields, the tail and the closing chunk
  request(0, 0);
  std::string body;
  for (const std::string &p : server.pieces) body += p;
  expect(server.pieces.size() == all && server.pieces.back().empty() && server.peer.stops == 0, "the whole document");
  expect(body.rfind("{\"groups\":[],\"fields\":[0,1,2", 0) == 0 && body.substr(body.size() - 4) == "47]}",
         "in its order");
  request(100, 0);
  expect(server.pieces.size() == DESCRIBE_MS / 100 && server.peer.stops == 1, "given up after DESCRIBE_MS");
  request(DESCRIBE_MS, 0);
  expect(server.pieces.size() == 1 && server.peer.stops == 1, "one piece that waited out the socket is the last");
  request(0, 3);
  expect(server.pieces.size() == 3 && server.peer.stops == 1, "a client that is gone is sent nothing more");
  request(0, all - 1);
  expect(server.pieces.size() == all - 1, "gone at the tail: no closing chunk");

  printf("settings description: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
