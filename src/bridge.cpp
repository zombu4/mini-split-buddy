// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// bridge.cpp - raw TCP bridge. While a client is connected and bridge_pause_engine is set, the running protocol
// module sends nothing (no replies, no polls, no commands), so the client owns the line; received frames are still
// decoded. While protocol detection sweeps the line settings, client bytes are dropped.
// With a web login set, a client first sends "AUTH <user>:<password>" and a newline (a carriage return before it is
// allowed). Until then nothing passes in either direction and the module is not paused. The answer comes at the newline
// or after LOGIN_WAIT_MS, never earlier, and the line is compared in full, so that neither what is answered nor when
// tells how much of a line was right. After a failed login every client is turned away for LOGIN_PAUSE_MS.
#include "bridge.h"
#include "acaux.h"
#include "acuart.h"
#include "config.h"
#include "diag.h"
#include "protodetect.h"
#include "proto/registry.h"
#include "hal/net.h"

static hal::net::TcpServer *server = nullptr;
static hal::net::TcpClient client;
static uint32_t toAc = 0, fromAc = 0, dropped = 0;
// Bytes of the unit on their way to the client. The size of the hardware UART's receive buffer, 256 bytes (cores/
// esp8266/HardwareSerial.cpp:41), so that one pass of a module's receive loop fits. It is emptied once per
// bridgeLoop() pass only, so that a slow client costs loop() one write per pass at most.
static uint8_t outBuf[256];
static size_t outLen = 0;
static bool enginePaused = false;
static bool loggedIn = false;    // the client may use the line
static size_t loginAt = 0;       // bytes of the login line received so far, at most one past the longest right line
static uint8_t loginDiff = 0;    // not 0: one of them differs from the right line
static uint32_t loginSince = 0;  // when the client was accepted
static const uint32_t LOGIN_WAIT_MS = 10000;
static const uint32_t LOGIN_PAUSE_MS = 2000;
static bool loginFailed = false;  // a login failed at loginFailedAt and the pause behind it runs
static uint32_t loginFailedAt = 0;

void bridgeBegin() {
  bridgeStop();
  if (!cfg.bridge_enabled) return;
  server = new hal::net::TcpServer(cfg.bridge_port);
  server->begin();
  hal::net::setNoDelay(*server, true);
}

void bridgeStop() {
  if (client) client.stop();
  if (server) {
    server->stop();
    delete server;
    server = nullptr;
  }
  dropped += outLen;
  outLen = 0;
  enginePaused = false;
  loggedIn = false;
  loginAt = 0;
  loginDiff = 0;  // loginFailed stays: a settings save does not end the pause
  // Only the running module can be paused: one that starts takes the pause over from bridgeEnginePaused().
  if (AcProtocol *p = protoActive()) p->setPaused(false);
}

// The longest a write to the client may wait. WiFiClient::write hands the client's Stream timeout to the connection
// (WiFiClient.cpp:219-220; 5000 ms unless set, :80,87); ClientContext.h:471-489 waits that long without progress when
// lwIP does not take data, and returns what it took.
static const uint32_t WRITE_WAIT_MS = 50;

// Hand the client at most what its TCP send buffer has room for. lwIP can refuse data even then (ClientContext.h:
// 529-539, ERR_MEM); the write then waits, at most WRITE_WAIT_MS without progress, and what was not taken stays here.
static void flushToClient() {
  if (!outLen) return;
  const int room = hal::net::availableForWrite(client);  // WiFiClient.cpp:203-206
  if (room <= 0) return;
  const size_t n = static_cast<size_t>(room) < outLen ? static_cast<size_t>(room) : outLen;
  const size_t sent = client.write(outBuf, n);
  memmove(outBuf, outBuf + sent, outLen - sent);
  outLen -= sent;
}

// n bytes of the client for the unit. A sweep is changing the line settings and only listens, and a receive-only wiring
// has no way to the unit: the bytes are counted as dropped and never written later.
static void forwardToAc(const uint8_t *buf, int n) {
  if (detectRunning() || !acUartCanSend()) {
    dropped += n;
  } else {
    acUartWrite(buf, n);
    toAc += n;
    auxLogRaw('B', buf, n);
  }
}

// Byte i of the login line without its newline, "AUTH <user>:<password>"; 0 behind its end.
static char loginByte(size_t i) {
  static const char WORD[] = "AUTH ";
  if (i < sizeof(WORD) - 1) return WORD[i];
  i -= sizeof(WORD) - 1;
  const size_t user = strlen(cfg.web_user);
  if (i < user) return cfg.web_user[i];
  if (i == user) return ':';
  i -= user + 1;
  return i < strlen(cfg.web_pass) ? cfg.web_pass[i] : 0;
}

// Takes the login line from the client, a byte at a time against cfg, so that no line is buffered; what follows the
// newline stays in the receive buffer. A wrong byte is only noted: every line is read to its newline and answered
// there, and a line without one after LOGIN_WAIT_MS. One pass reads at most 64 bytes, so that a client that keeps
// sending does not hold up loop().
static void takeLogin() {
  const size_t len = 5 + strlen(cfg.web_user) + 1 + strlen(cfg.web_pass);
  bool ended = false;
  uint8_t c;
  for (int n = 0; n < 64 && !ended && client.available() > 0 && client.read(&c, 1) == 1; n++) {
    if (c == '\n') {
      ended = true;
      continue;
    }
    // Behind the right line's end only one carriage return may stand.
    const uint8_t want = loginAt < len ? static_cast<uint8_t>(loginByte(loginAt)) : '\r';
    loginDiff |= static_cast<uint8_t>(c ^ want) | static_cast<uint8_t>(loginAt > len);
    if (loginAt <= len) loginAt++;
  }
  // A carriage return taken one past the end with loginDiff 0 leaves loginAt at len + 1.
  if (ended && !loginDiff && loginAt >= len) {
    loggedIn = true;
    client.print(F("OK\r\n"));
  } else if (ended || millis() - loginSince >= LOGIN_WAIT_MS) {
    client.print(F("ERR auth\r\n"));
    client.stop();
    loginFailed = true;
    loginFailedAt = millis();
  }
}

void bridgeForward(uint8_t b) {
  if (!loggedIn || !client || !client.connected()) return;
  if (outLen == sizeof(outBuf)) {  // no room until bridgeLoop() has written: the byte is lost and counted
    dropped++;
    return;
  }
  outBuf[outLen++] = b;
  fromAc++;
}

void bridgeLoop() {
  if (!server) return;
  if (loginFailed && millis() - loginFailedAt >= LOGIN_PAUSE_MS) loginFailed = false;
  if (hal::net::hasClient(*server)) {
    hal::net::TcpClient incoming = hal::net::accept(*server);
    // Taken and turned away, not left waiting: a waiting connection holds memory.
    if ((client && client.connected()) || loginFailed) {
      incoming.print(F("ERR busy\r\n"));  // one client at a time, and none in the pause after a failed login
      incoming.stop();
    } else {
      client = incoming;
      hal::net::setNoDelay(client, true);
      client.setTimeout(WRITE_WAIT_MS);  // Stream::setTimeout, see flushToClient()
      dropped += outLen;  // left over from the client before
      outLen = 0;
      loggedIn = !cfg.web_user[0];
      loginAt = 0;
      loginDiff = 0;
      loginSince = millis();
    }
  }
  if (client && client.connected() && !loggedIn) takeLogin();
  bool connected = client && client.connected() && loggedIn;
  enginePaused = connected && cfg.bridge_pause_engine;
  if (AcProtocol *p = protoActive()) p->setPaused(enginePaused);
  if (!connected) return;

  // client -> AC: one chunk per pass, so that a client that keeps sending does not hold up loop(). The rest waits in
  // the TCP receive buffer.
  uint8_t buf[64];
  if (client.available() > 0) {
    int n = client.read(buf, sizeof(buf));
    if (n > 0) forwardToAc(buf, n);
  }
  // AC -> client
  flushToClient();
}

// Before the close: the client's bytes are forwarded until it has been quiet this long, but no longer than
// BRIDGE_DRAIN_MS. A raw bridge does not know where a client's frame ends; the quiet time is that of the longest partial
// frame a receiver of this firmware allows (proto_haier.cpp, RX_GAP_MS). The module is kept silent as long after it.
static const uint32_t BRIDGE_QUIET_MS = 300;
static const uint32_t BRIDGE_DRAIN_MS = 1000;
static const unsigned BRIDGE_CLOSE_MS = 500;
static const int BRIDGE_PENDING_MAX = 5;       // the listener's backlog (WiFiServer.h, MAX_PENDING_CLIENTS_PER_PORT)

void bridgeDropForUpdate() {
  const bool had = client && client.connected();
  if (had) {
    uint8_t buf[64];
    if (loggedIn) {
      const uint32_t start = millis();
      uint32_t last = start;
      while (millis() - start < BRIDGE_DRAIN_MS && millis() - last < BRIDGE_QUIET_MS) {
        diagFeed();
        const int n = client.available() > 0 ? client.read(buf, sizeof(buf)) : 0;
        if (n > 0) {
          forwardToAc(buf, n);
          last = millis();
          yield();
        } else {
          delay(1);
        }
      }
      acUartFlush();  // the last byte is on the line
      flushToClient();
    }
    client.print(F("ERR update\r\n"));
    // Unread bytes would turn the close into a reset. At the end of the drain time they are read and counted.
    while (client.available() > 0) {
      const int n = client.read(buf, sizeof(buf));
      if (n <= 0) break;
      if (loggedIn) dropped += n;
    }
    hal::net::closeFreeing(client, BRIDGE_CLOSE_MS);
  }
  client = hal::net::TcpClient();
  // A connection that waits to be accepted holds memory too.
  for (int i = 0; server && i < BRIDGE_PENDING_MAX && hal::net::hasClient(*server); i++) {
    hal::net::TcpClient waiting = hal::net::accept(*server);
    waiting.print(F("ERR update\r\n"));
    hal::net::abortFreeing(waiting);  // never a client: reset, so that no control block waits (tls_budget.h)
  }
  dropped += outLen;
  outLen = 0;
  loggedIn = false;
  loginAt = 0;
  loginDiff = 0;
  if (had) {
    // Where the update does not start after all, the module goes on: not at once behind a frame that may be cut.
    for (uint32_t start = millis(); millis() - start < BRIDGE_QUIET_MS;) {
      diagFeed();
      delay(1);
    }
  }
  enginePaused = false;
  if (AcProtocol *p = protoActive()) p->setPaused(false);
}

bool bridgeEnginePaused() { return enginePaused; }
bool bridgeClientConnected() { return client && client.connected(); }
String bridgeClientIp() { return bridgeClientConnected() ? hal::net::peerText(client) : String(); }
uint32_t bridgeBytesToAc() { return toAc; }
uint32_t bridgeBytesFromAc() { return fromAc; }
uint32_t bridgeBytesDropped() { return dropped; }
