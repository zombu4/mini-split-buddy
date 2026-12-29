// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// tls_budget.h - what one TLS connection of tls.cpp needs of the two heaps of the signed 4 MB build (platformio.ini,
// [esp4m]: 16 KB flash cache, 48 KB IRAM, the part of the IRAM behind the code as a second heap). Free of the core, so
// that the host tests can hold it against measured figures.
#pragma once
#include <cstdint>
#include "../../online_sizes.h"

// tools/heap_budget.py reads the constants of online_sizes.h and those below (one "const uint32_t NAME = sum;" each) and
// fails the build when the linked firmware no longer leaves this room.
namespace tlsbudget {
const uint32_t IN = 4096;
const uint32_t OUT = 512;
const uint32_t IN_OVERHEAD = 325;  // the record overheads of setBufferSizes
const uint32_t OUT_OVERHEAD = 85;

// The main heap (DRAM). The second stack BearSSL runs on, which the core allocates nowhere else and aborts without
// (StackThunk.cpp): taken once at boot and held for the whole run (stack_hold.h); where the heap had no block for it
// then, each job takes it and keeps it until the job ends. What lwIP holds for one connection (a receive window of
// 4 x 536 bytes, the control block, packet headers, the name lookup, the request on its way out), and 8 KB that every
// update path leaves free.
const uint32_t THUNK = 6200;
const uint32_t LWIP = 3072;
const uint32_t MARGIN = 8192;
const uint32_t HELD_BOOT_NEED = LWIP + MARGIN;     // a job's first look with the stack held since boot
const uint32_t DRAM_NEED = THUNK + LWIP + MARGIN;  // and without it
const uint32_t DRAM_BLOCK = THUNK + 64;
// For a further connection of the same job: what lwIP takes and 1 KB for the request's text. It is less than the
// first look asks for because Updater.begin() may by then hold 4096 bytes, which it takes only while more than 8192
// are free (core Updater.cpp).
const uint32_t HELD_RESERVE = 1024;
const uint32_t HELD_NEED = LWIP + HELD_RESERVE;
const uint32_t HELD_BLOCK = 2048 + 256;

// The second heap (IRAM): the two record buffers, the client context, the certificate reader (a certificate decoder,
// three SHA-256 contexts and one SHA-1 context), 1 KB for the client objects, and 2 KB for what other code allocates
// while the connection is opened with this heap selected. The sizes are those of the build's BearSSL (tls.cpp).
const uint32_t CLIENT_CONTEXT = 3408;
const uint32_t DECODER = 1124;
const uint32_t SHA256 = 112;
const uint32_t SHA1 = 104;
const uint32_t OBJECTS = 1024;
const uint32_t OTHERS = 2048;
const uint32_t IRAM_NEED = IN + IN_OVERHEAD + OUT + OUT_OVERHEAD + CLIENT_CONTEXT + DECODER + SHA256 + SHA256 + SHA256 + SHA1 + OBJECTS + OTHERS;
const uint32_t IRAM_BLOCK = IN + IN_OVERHEAD + 64;
// What a job holds in the second heap beside the connection: the header line buffer and, for an install, the range
// piece, each with what its block takes beside it (a 4 byte header, rounded up to 8).
const uint32_t LINE_PAD = 6;
const uint32_t PIECE_PAD = 8;
const uint32_t JOB_BUFFERS = LINE_BYTES + LINE_PAD + PIECE + PIECE_PAD;
static_assert(JOB_BUFFERS == ((LINE_BYTES + 4 + 7) & ~7u) + ((PIECE + 4 + 7) & ~7u), "the blocks of the job's buffers");

// What the update paths take of the main heap beside the held stack, at the most. Updater.begin() takes a 4096 byte
// buffer while more than 8192 bytes are free. The web server answers without operator new (busyweb.h); what a client
// can still make it hold is one connection waiting to be accepted (a full receive window, its control block and the
// core's object for it) and the control blocks of closed connections, which lwIP holds to five
// (MEMP_NUM_TCP_PCB_TIME_WAIT). The web server takes one object for an upload (ESP8266WebServer.h, HTTPUpload) with its
// three names. With "Require signed firmware" off, a stored gzip file of another project is walked with one more object
// (imagecheck.cpp): over ArduinoOTA while Updater still holds its buffer; after a web upload only once Update.end() has
// freed that buffer (core Updater.cpp, _reset), so there the larger of the two counts. A download is always signed.
const uint32_t UPDATER = 4104;      // the buffer and its block header
const uint32_t WEB_WINDOW = 2144;   // TCP_WND
const uint32_t TCP_BLOCK = 200;     // a control block with its block header
const uint32_t CONTEXT = 64;        // the core's ClientContext with its block header
const uint32_t WEB_HELD = WEB_WINDOW + TCP_BLOCK + CONTEXT + TCP_BLOCK + TCP_BLOCK + TCP_BLOCK + TCP_BLOCK + TCP_BLOCK;
const uint32_t IMAGE_WALK = 1864;
const uint32_t UPLOAD_OBJECT = 2304;
const uint32_t RUN_ALLOWANCE = 512;  // a job's own block and short strings
// The four paths (tools/heap_budget.py holds each against the reading below, with MARGIN left over).
const uint32_t CHECK_HELD = LWIP + RUN_ALLOWANCE + WEB_HELD;
const uint32_t INSTALL_HELD = CHECK_HELD + UPDATER;
const uint32_t UPLOAD_HELD = CHECK_HELD + UPLOAD_OBJECT + UPDATER;
const uint32_t OTA_HELD = CHECK_HELD + UPDATER + IMAGE_WALK;
static_assert(IMAGE_WALK <= UPDATER, "UPLOAD_HELD counts the larger of the two");

// A settings save brings the vault up to date (vault.cpp): three of its records and one settings record at once, and
// one more settings record where the caller made one of its own (the install's preparation, a save over the web or
// MQTT, which are refused while a job runs). The firmware's own saves may come while a job's connection is open.
const uint32_t CONFIG_BYTES = 836;
const uint32_t VAULT_RECORD = 876;
const uint32_t SAVE_OWN = VAULT_RECORD + VAULT_RECORD + VAULT_RECORD + CONFIG_BYTES;
const uint32_t SAVE_UPDATE = SAVE_OWN + CONFIG_BYTES;
static_assert(SAVE_OWN <= MARGIN, "the firmware's own save with a job's connection open");
static_assert(SAVE_UPDATE <= LWIP + MARGIN, "the install's preparation, before its first connection");

// The reading the build holds the main heap against, with the stack held. 2.4.0-rc3 (6fc3ec6), which takes the stack
// per job, had 16784 bytes free on the dongle with the least free heap, MQTT connected, with MEASURED_STATIC bytes of
// .data, .rodata and .bss; MEASURED_FREE is that reading less the stack's block (THUNK and its 4 byte header, rounded
// up to 8: 6208). The two are a pair from one build: static RAM added or removed since counts against the reading. To
// take a new pair, read "free_heap" of GET /api/state on a dongle (the lowest of several) and the static RAM that
// build's heap_budget line names, and enter both here.
const uint32_t MEASURED_FREE = 10576;
const uint32_t MEASURED_STATIC = 51872;

// further: a connection of a job that has had its first look. stackHeld: the second stack is allocated already.
inline bool dramFits(uint32_t free, uint32_t block, bool further, bool stackHeld) {
  if (further) return free >= HELD_NEED && block >= HELD_BLOCK;
  if (stackHeld) return free >= HELD_BOOT_NEED && block >= HELD_BLOCK;
  return free >= DRAM_NEED && block >= DRAM_BLOCK;
}
inline bool iramFits(uint32_t free, uint32_t block) { return free >= IRAM_NEED && block >= IRAM_BLOCK; }
}
