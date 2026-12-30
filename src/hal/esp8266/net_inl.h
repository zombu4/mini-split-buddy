// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// ESP8266 side of ../net.h.
#pragma once
#include <ESP8266WiFi.h>

namespace hal::net {
HAL_INLINE void setNoDelay(TcpServer &s, bool on) { s.setNoDelay(on); }
HAL_INLINE bool hasClient(TcpServer &s) { return s.hasClient(); }
HAL_INLINE TcpClient accept(TcpServer &s) { return s.accept(); }
HAL_INLINE void setNoDelay(TcpClient &c, bool on) { c.setNoDelay(on); }
HAL_INLINE void setSync(TcpClient &c, bool on) { c.setSync(on); }
HAL_INLINE void stopWithin(TcpClient &c, unsigned ms) { c.stop(ms); }
// stop() alone keeps unacknowledged data with the closing connection (ClientContext.h).
HAL_INLINE void closeFreeing(TcpClient &c, unsigned ms) {
  if (!c.flush(ms)) c.abort();
  else c.stop(ms);
}
HAL_INLINE void abortFreeing(TcpClient &c) { c.abort(); }
HAL_INLINE int availableForWrite(TcpClient &c) { return c.availableForWrite(); }
HAL_INLINE String peerText(TcpClient &c) { return c.remoteIP().toString(); }
}
