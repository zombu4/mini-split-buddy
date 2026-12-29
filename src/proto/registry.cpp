// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// registry.cpp - protocol module table and switching (see registry.h).
#include "registry.h"
#include "../acuart.h"
#include "../bridge.h"

static AcProtocol *table[PROTO_TCL + 1];  // indexed by ProtoId; entry PROTO_NONE stays empty
static AcProtocol *active = nullptr;
static uint32_t dropped = 0, droppedReplaced = 0;  // protoDroppedKeys()

void protoRegister(AcProtocol &p) {
  ProtoId id = p.id();
  if (id == PROTO_NONE || id > PROTO_TCL) return;
  table[id] = &p;
}

AcProtocol *protoById(ProtoId id) { return id <= PROTO_TCL ? table[id] : nullptr; }

AcProtocol *protoActive() { return active; }

uint32_t protoDroppedKeys(uint32_t *replaced) {
  const uint32_t keys = dropped;
  if (replaced) *replaced = droppedReplaced;
  dropped = droppedReplaced = 0;
  return keys;
}

void protoActivate(ProtoId id) {
  // The old module stops first: the line settings are about to change under it.
  if (active) {
    active->end();
    const uint32_t failed = active->failedKeys();
    dropped |= failed;
    droppedReplaced = (droppedReplaced & ~failed) | active->replacedKeys();
    active = nullptr;
  }
  AcProtocol *p = protoById(id);
  if (!p || !acUartOpen(p->line())) return;
  active = p;
  // The module takes over the bridge pause before its first loop(): a client that owns the line keeps it across a
  // switch of module.
  active->setPaused(bridgeEnginePaused());
  active->begin();
}
