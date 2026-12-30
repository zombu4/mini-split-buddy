// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// net.h - TCP server and client. TcpServer and TcpClient have the Arduino methods begin, stop, connected, available,
// read, write, print and setTimeout; what differs between the platforms' classes goes through the functions here.
#pragma once
#include "inline.h"
#include "net_types.h"

namespace hal::net {
HAL_INLINE void setNoDelay(TcpServer &s, bool on);
HAL_INLINE bool hasClient(TcpServer &s);
HAL_INLINE TcpClient accept(TcpServer &s);
HAL_INLINE void setNoDelay(TcpClient &c, bool on);
HAL_INLINE void setSync(TcpClient &c, bool on);     // off: a write returns without waiting for the acknowledgement
HAL_INLINE void stopWithin(TcpClient &c, unsigned ms);  // close, waiting at most ms for unacknowledged data
// Close and give the connection's memory back: what was written is sent first, waiting at most ms without progress; where
// it does not get out, the connection is aborted as by abortFreeing.
HAL_INLINE void closeFreeing(TcpClient &c, unsigned ms);
// Reset the connection: its control block and whatever it still had to send are freed at once, so that nothing of it
// waits for the peer. ESP8266: what was written is given 300 ms without progress to be acknowledged first
// (WiFiClient::abort).
HAL_INLINE void abortFreeing(TcpClient &c);
HAL_INLINE int availableForWrite(TcpClient &c);     // bytes a write takes without waiting
HAL_INLINE String peerText(TcpClient &c);           // the far end's address
}

#include "net_inl.h"
