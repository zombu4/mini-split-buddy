// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// bridge.cpp - raw TCP bridge. While a client is connected and bridge_pause_engine is set, the running protocol
// module sends nothing (no replies, no polls, no commands), so the client owns the line; received frames are still
// decoded. While protocol detection sweeps the line settings, client bytes are dropped.
#include "bridge.h"
#include "acaux.h"
#include "acuart.h"
#include "config.h"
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
  // Every module, not only the running one: the protocol may have changed while a client was connected.
  for (uint8_t id = PROTO_AUX; id <= PROTO_TCL; id++) {
    if (AcProtocol *p = protoById(static_cast<ProtoId>(id))) p->setPaused(false);
  }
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

void bridgeForward(uint8_t b) {
  if (!client || !client.connected()) return;
  if (outLen == sizeof(outBuf)) {  // no room until bridgeLoop() has written: the byte is lost and counted
    dropped++;
    return;
  }
  outBuf[outLen++] = b;
  fromAc++;
}

void bridgeLoop() {
  if (!server) return;
  if (hal::net::hasClient(*server)) {
    hal::net::TcpClient incoming = hal::net::accept(*server);
    if (client && client.connected()) {
      incoming.print(F("ERR busy\r\n"));  // one client at a time
      incoming.stop();
    } else {
      client = incoming;
      hal::net::setNoDelay(client, true);
      client.setTimeout(WRITE_WAIT_MS);  // Stream::setTimeout, see flushToClient()
      dropped += outLen;  // left over from the client before
      outLen = 0;
    }
  }
  bool connected = client && client.connected();
  enginePaused = connected && cfg.bridge_pause_engine;
  if (AcProtocol *p = protoActive()) p->setPaused(enginePaused);
  if (!connected) return;

  // client -> AC: one chunk per pass, so that a client that keeps sending does not hold up loop(). The rest waits in
  // the TCP receive buffer.
  uint8_t buf[64];
  if (client.available() > 0) {
    int n = client.read(buf, sizeof(buf));
    if (n > 0) {
      // A sweep is changing the line settings and only listens, and a receive-only wiring has no way to the unit: the
      // bytes are read, counted as dropped and never written later.
      if (detectRunning() || !acUartCanSend()) {
        dropped += n;
      } else {
        acUartWrite(buf, n);
        toAc += n;
        auxLogRaw('B', buf, n);
      }
    }
  }
  // AC -> client
  flushToClient();
}

bool bridgeEnginePaused() { return enginePaused; }
bool bridgeClientConnected() { return client && client.connected(); }
String bridgeClientIp() { return bridgeClientConnected() ? hal::net::peerText(client) : String(); }
uint32_t bridgeBytesToAc() { return toAc; }
uint32_t bridgeBytesFromAc() { return fromAc; }
uint32_t bridgeBytesDropped() { return dropped; }
