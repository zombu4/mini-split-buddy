// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// registry.h - the set of protocol modules built into the firmware and the one that is running. Only the running module
// exists in memory: protoActivate() creates it and deletes the one before.
#pragma once
#include "protocol.h"

struct ProtoModule {
  ProtoId id;
  const char *name;           // as the module's name()
  AcProtocol *(*create)();    // on the heap; nullptr where there is no memory for it
};

// Add a module; call once per module before protoActivate. PROTO_NONE and ids outside ProtoId are not stored.
void protoRegister(const ProtoModule &m);

bool protoRegistered(ProtoId id);
const char *protoName(ProtoId id);  // nullptr for PROTO_NONE or an unregistered id
AcProtocol *protoActive();          // the running module, nullptr if none

// End the running module, create the new one, open the UART with its line() and call its begin(). The same id again
// starts the module that exists over. PROTO_NONE or an unregistered id leaves no module; so does a UART that cannot be
// opened (reason in acUartError()) and a module there is no memory for (protoError()).
void protoActivate(ProtoId id);
// The same with listen-only set for the module first, so that nothing can go out between begin() and the first loop().
void protoActivate(ProtoId id, bool listenOnly);

// Listen-only holds for the running module and every one activated later.
void protoSetListenOnly(bool on);

const char *protoError();  // why the last protoActivate() created no module, nullptr if it did not fail so

// The failedKeys() of the modules that protoActivate() has stopped since the last call, then forgotten: begin() clears
// a module's own, and the API still has to name them.
KeyMask protoDroppedKeys(KeyMask *replaced = nullptr);  // replaced: those of them that had been replaced
