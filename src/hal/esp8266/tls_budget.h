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
// (imagecheck.cpp): over ArduinoOTA while Updater still holds its buffer, and after a web upload, whose Updater buffer is
// in the second heap (upload.cpp, uploadBegin) and not counted here. A download is always signed. Event streams are reset
// before every update (apiv1.cpp, apiStop) and take nothing, not even a closing control block. An online check resets them
// only where the free memory asks for it (streamsFit below, apiv1.cpp, apiMakeRoom) and holds the kept ones, on which
// nothing is put together or written while it runs. An update
// closes the bridge client (main.cpp, prepareForFlashWrite), whose control block stays until the peer has answered
// (BRIDGE_CLOSING), and resets the connections that wait to be accepted by the bridge; the online check writes nothing
// and keeps the client.
const uint32_t UPDATER = 4104;      // the buffer and its block header
const uint32_t WEB_WINDOW = 2144;   // TCP_WND
const uint32_t TCP_BLOCK = 200;     // a control block with its block header
const uint32_t CONTEXT = 64;        // the core's ClientContext with its block header
const uint32_t WEB_HELD = WEB_WINDOW + TCP_BLOCK + CONTEXT + TCP_BLOCK + TCP_BLOCK + TCP_BLOCK + TCP_BLOCK + TCP_BLOCK;
const uint32_t IMAGE_WALK = 1864;
// The bridge client an online check keeps: a full receive window, its control block, the core's object, and two segments
// of 536 bytes on the way out with their headers (TCP_SND_BUF, lwipopts.h).
const uint32_t BRIDGE_SEND = 1280;
const uint32_t BRIDGE_HELD = WEB_WINDOW + TCP_BLOCK + CONTEXT + BRIDGE_SEND;
// What an update leaves of the bridge client it has closed: the control block that waits for the peer's answer.
const uint32_t BRIDGE_CLOSING = TCP_BLOCK;
// ---- the cloud link's connection (cloudtls.cpp, cloud.cpp)
// Record buffers of 512 bytes each way: the client asks the server for that fragment length.
const uint32_t CLOUD_IN = 512;
const uint32_t CLOUD_OUT = 512;
// The connection's four blocks of the second heap, each as the heap gives it (a 4 byte header, rounded up to 8;
// cloudtls.cpp checks them): the TLS client context, the two record buffers with their overheads, the client object.
const uint32_t CLOUD_TLS = 3416;
const uint32_t CLOUD_IN_BLOCK = 848;
const uint32_t CLOUD_OUT_BLOCK = 608;
const uint32_t CLOUD_CONN = 72;
// The second heap while the connection is opened and held: nothing else is allocated there for it.
const uint32_t CLOUD_HELD_IRAM = CLOUD_TLS + CLOUD_IN_BLOCK + CLOUD_OUT_BLOCK + CLOUD_CONN;
// The main heap while the link is held: what lwIP holds for the connection, the link's own block (cloud.cpp) and the
// MQTT client's buffer of 512 bytes with its block header.
const uint32_t CLOUD_LWIP = TCP_BLOCK + CONTEXT + WEB_WINDOW + BRIDGE_SEND;
const uint32_t CLOUD_MODULE = 648;  // with the 400 byte record and the 33 byte login name; a waiting link line is held apart, while asked about
const uint32_t CLOUD_MQTT = 520;
const uint32_t CLOUD_HELD_DRAM = CLOUD_LWIP + CLOUD_MODULE + CLOUD_MQTT;
// What a document to publish (state, capabilities) and a command may take on top of MARGIN.
const uint32_t CLOUD_DOC = 4096;
const uint32_t CLOUD_CMD = 3072;

// The web server's upload object: HTTP_UPLOAD_BUFLEN bytes (platformio.ini, checked in upload.cpp) and its other members.
const uint32_t UPLOAD_CHUNK = 1024;
const uint32_t UPLOAD_EXTRA = 256;
const uint32_t UPLOAD_OBJECT = UPLOAD_CHUNK + UPLOAD_EXTRA;
// The array of multipart fields: WEBSERVER_MAX_POST_ARGS (4, platformio.ini) entries of two 12 byte Strings, the array's
// count and the block header (checked in upload.cpp). The web server allocates it for every upload.
const uint32_t POST_ARGS = 104;
const uint32_t RUN_ALLOWANCE = 512;  // a job's own block and short strings
// What an update releases of the main heap before it writes (main.cpp, prepareForFlashWrite): the MQTT client's buffer,
// shrunk from 1536 bytes (mqtt.cpp), and the running protocol module (proto/registry.cpp). The online check releases
// neither.
const uint32_t MQTT_RELEASED = 1528;
// The largest protocol module with its block header (checked in the modules' .cpp files).
const uint32_t MODULE_HEAP = 1480;  // also what it takes beside a reading of a build that had the modules in static RAM
const uint32_t RELEASED = MQTT_RELEASED + MODULE_HEAP;
// The frame log, 48 entries of 44 bytes with the block header (acaux.cpp, checked in tls.cpp), is in the second heap, so
// that an online check, which releases nothing, has its room. An update releases it (main.cpp); a check and an install's
// first look hold it beside the job's line buffer.
const uint32_t LOG_BLOCK = 2120;
const uint32_t CHECK_IRAM = LOG_BLOCK + LINE_BYTES + LINE_PAD;
// What every update path has to leave free of the reading below, in the build and the host test. MARGIN stays what the
// dongle's own first looks ask for.
const uint32_t SPARE = 12000;
// The four paths (tools/heap_budget.py holds each against the reading below, with SPARE left over).
const uint32_t JOB_HELD = LWIP + RUN_ALLOWANCE + WEB_HELD;
const uint32_t CHECK_HELD = JOB_HELD + BRIDGE_HELD;
const uint32_t INSTALL_HELD = JOB_HELD + BRIDGE_CLOSING + UPDATER;
const uint32_t UPLOAD_HELD = JOB_HELD + BRIDGE_CLOSING + UPLOAD_OBJECT + POST_ARGS + IMAGE_WALK;
const uint32_t OTA_HELD = JOB_HELD + BRIDGE_CLOSING + UPDATER + IMAGE_WALK;
// An online check keeps an event stream only while, with every kept one, SPARE stays free. What a held stream can still
// take is what its peer sends and nobody reads: a full receive window.
const uint32_t STREAM_HELD = WEB_WINDOW;
const uint32_t KEPT_BLOCK = 10440;  // the largest free block asked for before a stream is kept, a look before the job
// The control block and the context of BRIDGE_HELD: a connected bridge client has both allocated, so they are off the
// free reading already.
const uint32_t BRIDGE_OPEN = TCP_BLOCK + CONTEXT;

// A settings save brings the vault up to date (vault.cpp): three of its records and one settings record at once, and
// one more settings record where the caller made one of its own (the install's preparation, a save over the web or
// MQTT, which are refused while a job runs). The firmware's own saves may come while a job's connection is open.
const uint32_t CONFIG_BYTES = 836;
const uint32_t VAULT_RECORD = 876;
const uint32_t SAVE_OWN = VAULT_RECORD + VAULT_RECORD + VAULT_RECORD + CONFIG_BYTES;
const uint32_t SAVE_UPDATE = SAVE_OWN + CONFIG_BYTES;
static_assert(SAVE_OWN <= MARGIN, "the firmware's own save with a job's connection open");
static_assert(SAVE_UPDATE <= LWIP + MARGIN, "the install's preparation, before its first connection");

// The reading the build holds the main heap against, with the stack held. 2.4.0-rc7 (f85d789), which holds the stack
// from boot, had MEASURED_FREE bytes free on the dongle with the least free heap, MQTT connected, after two event streams
// and a TCP bridge client had been closed, with MEASURED_STATIC bytes of .data, .rodata and .bss: the state the firmware
// makes before an update. The stack's block is already taken in that reading, so nothing is subtracted for it. The two
// are a pair from one build: static RAM added or removed since counts against the reading. To take a new pair, read
// "free_heap" of GET /api/state on a dongle (the lowest of several) and the static RAM that build's heap_budget line
// names, and enter both here. The build of this pair had the frame log and the protocol modules in static RAM: the log
// is now in the second heap and only counts as static RAM less, and MODULE_HEAP is taken off the reading. A pair from a
// build with the modules on the heap takes MODULE_HEAP out of that subtraction (heap_budget.py) in the same edit.
// With the streams and the client open the lowest of 30 readings on the same build was 16936 (2026-12-29): that is what
// closing them avoids.
const uint32_t MEASURED_FREE = 21136;
const uint32_t MEASURED_STATIC = 40464;
// The lowest idle reading of the same build in the session of the loaded one (2026-12-29), before the streams and the
// client were opened. tools/heap_budget.py and the host test hold every gate against this one too.
const uint32_t MEASURED_FREE_LOW = 20848;

// further: a connection of a job that has had its first look. stackHeld: the second stack is allocated already.
inline bool dramFits(uint32_t free, uint32_t block, bool further, bool stackHeld) {
  if (further) return free >= HELD_NEED && block >= HELD_BLOCK;
  if (stackHeld) return free >= HELD_BOOT_NEED && block >= HELD_BLOCK;
  return free >= DRAM_NEED && block >= DRAM_BLOCK;
}
inline bool iramFits(uint32_t free, uint32_t block) { return free >= IRAM_NEED && block >= IRAM_BLOCK; }
// free and block of the main heap as an online check finds them, with streams event streams open.
inline bool streamsFit(uint32_t free, uint32_t block, uint32_t streams, bool bridgeOpen) {
  const uint32_t need = CHECK_HELD - (bridgeOpen ? BRIDGE_OPEN : 0) + streams * STREAM_HELD + SPARE;
  return free >= need && block >= KEPT_BLOCK;
}
}
