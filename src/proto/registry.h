// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// registry.h - the set of protocol modules built into the firmware and the one that is running.
#pragma once
#include "protocol.h"

// Add a module under its id(); call once per module before protoActivate. PROTO_NONE and ids outside
// ProtoId are not stored.
void protoRegister(AcProtocol &p);

AcProtocol *protoById(ProtoId id);  // nullptr for PROTO_NONE or an unregistered id
AcProtocol *protoActive();          // the running module, nullptr if none

// End the running module, open the UART with the new module's line() and call its begin().
// PROTO_NONE or an unregistered id leaves no module running; so does a UART that cannot be opened
// (reason in acUartError()).
void protoActivate(ProtoId id);

// The failedKeys() of the modules that protoActivate() has stopped since the last call, then forgotten: begin() clears
// a module's own, and the API still has to name them.
uint32_t protoDroppedKeys(uint32_t *replaced = nullptr);  // replaced: those of them that had been replaced
