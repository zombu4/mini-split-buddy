# Layout

```
src/main.cpp      setup/loop, OTA, reboot scheduling, LED and button
src/config.*      settings struct, two-copy flash storage with CRC32, defaults
src/settings.*    settings fields, parsing and checks
src/safemode.h    crash-loop counter and forced safe mode
src/diag.h        run record across resets, loop-stall watchdog
src/netmgr.*      WiFi station, fallback AP, static IP, NTP
src/acuart.h      UART link to the AC
src/hal/*.h       hardware abstraction: one interface per header, resolved at compile time
src/hal/esp8266/  its ESP8266 side: inline definitions, and acuart (hardware UART0 variants, software serial),
                  safemode (RTC memory), diag (RTC memory), upload and imagecheck (Updater, eboot)
src/acaux.*       AUX protocol engine
src/proto/*       protocol interface, registry and modules (AUX, Midea, Haier, TCL)
src/protodetect.* protocol detection
src/bridge.*      raw TCP bridge
src/cleansched.*  weekly self clean at night, and the restore afterwards
src/autoname.h    host name after the detected protocol
src/api_core.*    v1 API documents, command parsing, discovery documents
src/apiv1.*       v1 API routes and event stream
src/mqtt.*        MQTT and Home Assistant discovery
src/web.*         web UI and the other JSON endpoints
src/imagecheck.h  checks of an uploaded firmware image
src/upload.h      what decides whether an uploaded file is installed (web and ArduinoOTA)
src/relsig.h      release versions and the signature a release file carries
src/release_key.h the public keys those signatures are checked with
src/online.*      update check and download from the GitHub releases
src/cloud*        the cloud link: state machine, stored record (flash `0x3F9000`, `0x3FA000`), login name and key,
                  sign-up request
server/           the cloud gateway server: installer, web app and pages (see server/README.md)
src/onlineprefs.* the two switches of the online update
third_party/      BearSSL, for the host tests
lib/              changed copy of the web server library (LGPL 2.1 or later, not under LICENSE)
src/boot.*        the stored settings at boot and at a factory reset
src/vault.*       copy of the settings above 1 MB
src/flashwide.h   flash access above the size the running image's header names
ld/               linker script
src/version.h     compiled-in copyright and library notice strings
web/              the web pages (HTML, CSS, JavaScript); the build packs only their code and licence comment
reference/        the extracted AUX protocol spec (AUX_SPEC.md), citing the upstream sources by git blob
docs/             documentation
test/native/      host-side tests
tools/            build_id.py (build id), web_embed.py (packs web/), gzip_fw.py (writes firmware.bin.gz),
                  make_release_keys.py and sign_release.py (keys and signed release files), release_key_guard.py
                  (no release build with test keys), relsign.py (the signed file's format), web_online.py (the update
                  page's signed-update parts), rodata_flash.py (constants to flash), heap_budget.py (heap check after the link),
                  requirements.txt (Python packages of the build and the tests),
                  make_cloud_key.py, set_cloud_server.py, cloud_server_guard.py (keys and public values of the cloud
                  server), make_server_key.py, pack_server.py, sign_server.py (server releases)
hardware/case/    printable case
```
