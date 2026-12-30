#!/bin/sh
# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Host-side tests with stubs: src/acaux.cpp and src/proto/proto_aux.cpp against captured / README frames,
# src/tzrule.cpp (time zone rules), src/config.cpp (defaults, save / load, migration), src/settings.cpp (/api/config values, the settings description,
# raw frame request), the pages of web/ as tools/web_embed.py packs them and the update room guard of
# tools/gzip_fw.py (needs python3), web/settings.js and web/common.js against a stub page (needs node), the sliders of
# web/app.js against a stub page,
# the UART receivers of src/acaux.cpp and the Midea, TCL and Haier modules against those of commit 85064ba,
# src/proto/registry.cpp (module lookup and switching),
# src/proto/midea_frame.cpp and src/proto/proto_midea.cpp (Midea frames and link driver),
# src/proto/haier_frame.cpp and src/proto/proto_haier.cpp (Haier frames and link driver),
# src/proto/tcl_frame.cpp and src/proto/proto_tcl.cpp (TCL frames and link driver),
# src/protodetect.cpp and src/bridge.cpp (protocol detection and the TCP bridge with all four modules),
# src/hal/esp8266/acuart.cpp (flush with software serial keeps the received bytes),
# src/api_core.cpp (v1 API state document, command parsing, discovery),
# src/cleansched.cpp (weekly self clean),
# stateJson() of src/web.cpp and the event stream writer of src/apiv1.cpp with the longest state document,
# the packed pages against their sources: JavaScript tokens (check_packed.js) and, with MSB_PLAYWRIGHT set to a
# playwright-core directory, what a browser makes of them (check_render.js),
# src/hal/esp8266/imagecheck.cpp (update images, with images written by tools/gzip_fw.py; needs python3),
# src/vault.cpp, src/transition/policy.cpp and src/config.cpp of the 4 MB layout (the layout change),
# src/transition/main.cpp with its handlers and OTA hooks, src/hal/esp8266/upload.cpp and src/boot.cpp,
# the Jinja templates of the discovery payloads (check_templates.py; needs the python3 jinja2 package),
# "Require signed firmware" (test_signing.cpp: src/signing.cpp, its record, the factory reset and web.cpp's requests),
# src/hal/ambz2/ (test_ambz2.cpp, test_ambz2_chip.cpp, guard.py, and web_ui.py through check_web_ambz2.py), its network
# updates (test_ambz2_ota.cpp; with the built UF2 if env rtl8720cf has been built) and who may upload, on the handlers
# of src/web.cpp for both platforms (test_web_update.cpp).
set -e
D=$(cd "$(dirname "$0")" && pwd)
# The flag of envs esp8266_4m and rtl8720cf (platformio.ini), for the tests of what those builds have. The regular
# build's side is compiled by the transition and upload tests below, and its web documents are compared by
# state_compare.sh.
T=-DMSB_TELEMETRY
S="$D/../../src"
# BearSSL as the builds vendor it (third_party/bearssl), for the tests of what is signed and for the TLS client.
BINC="-I$D/../../third_party/bearssl/inc"
B=${TMPDIR:-/tmp}/msb_bearssl
rm -rf "$B"
mkdir -p "$B"
for f in "$D"/../../third_party/bearssl/src/*/*.c; do
  cc -O1 -w $BINC -I"$D/../../third_party/bearssl/src" -c "$f" -o "$B/$(basename "$f" .c).o"
done
ar rcs "$B/libbearssl.a" "$B"/*.o
# The handshake's P-256 check of the signed 4 MB ESP8266 build (p256_verify.c) against br_ec_p256_m15 and openssl.
OUTP=${TMPDIR:-/tmp}/msb_p256_test
cc -O1 -Wall -Wno-strict-aliasing -DMSB_ONLINE_UPDATE $BINC -I"$D/stub" -I"$S/hal/esp8266" -c "$S/hal/esp8266/p256_verify.c" -o "$OUTP.o"
c++ -std=c++17 -Wall -DTEST_KEY_DIR=\"$D/test_keys\" $BINC -I"$D" -I"$D/stub" -I"$S/hal/esp8266" "$D/test_p256.cpp" "$OUTP.o" "$B/libbearssl.a" -o "$OUTP"
"$OUTP" "${TMPDIR:-/tmp}"
# The signed builds as the tests compile them: with the TEST keys, as release 2.4.0-rc1.
SIGNED='-DMSB_ONLINE_UPDATE -DMSB_TEST_KEYS -DFW_VERSION=\"2.4.0-rc1\" -DTEST_KEY_DIR=\"$D/test_keys\"'
export MSB_TPL_DUMP="${TMPDIR:-/tmp}/msb_templates.tsv"
rm -f "$MSB_TPL_DUMP"

OUT=${TMPDIR:-/tmp}/msb_aux_test
INC=${TMPDIR:-/tmp}/msb_inc
mkdir -p "$INC"
awk '/^static int parseBool\(|^bool parseCommandField\(/{f=1} f{print} /^}/{f=0}' "$D/../../src/web.cpp" > "$INC/msb_web_fields.inc"
c++ -std=c++17 $T -Wall -Wno-unused-function -I"$INC" -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_aux.cpp" "$D/../../src/acaux.cpp" "$D/../../src/proto/proto_aux.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_tzrule_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_tzrule.cpp" "$D/../../src/tzrule.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_config_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_config.cpp" "$D/../../src/config.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_settings_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_settings.cpp" "$D/../../src/settings.cpp" "$D/../../src/config.cpp" "$D/../../src/api_core.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
"$OUT" "$OUT.json" "$OUT.config.json"
# As the 4 MB and RTL8720CF builds have the settings, with documents of its own for the page checks below.
c++ -std=c++17 $T -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_settings.cpp" "$D/../../src/settings.cpp" "$D/../../src/config.cpp" "$D/../../src/api_core.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT.t"
"$OUT.t" "$OUT.t.json" "$OUT.t.config.json"
rm -rf "$OUT.web" "$OUT.t.web"
python3 -B "$D/check_web.py" "$OUT.json" "$OUT.config.json" "$OUT.web"
# The page checks run on the files as they are packed; then the packed files are compared with web/.
node "$D/check_settings_page.js" "$OUT.json" "$OUT.web"
node "$D/check_app_page.js" "$OUT.web"
python3 -B "$D/check_web.py" "$OUT.t.json" "$OUT.t.config.json" "$OUT.t.web"
node "$D/check_settings_page.js" "$OUT.t.json" "$OUT.t.web"
node --expose-internals "$D/check_packed.js" "$D/../../web" "$OUT.web"
if [ -n "${MSB_PLAYWRIGHT:-}" ]; then
  node "$D/check_render.js" "$D/../../web" "$OUT.web" "$OUT.json" "$OUT.config.json"
else
  echo "rendering (style sheet, document and pixel comparison): not run, MSB_PLAYWRIGHT is not set"
fi

OUT=${TMPDIR:-/tmp}/msb_registry_test
c++ -std=c++17 $T -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_registry.cpp" "$D/../../src/proto/registry.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_midea_test
c++ -std=c++17 $T -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_midea.cpp" "$D/../../src/proto/midea_frame.cpp" "$D/../../src/proto/proto_midea.cpp" "$D/../../src/api_core.cpp" "$D/../../src/cleansched.cpp" "$D/../../src/config.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_haier_test
c++ -std=c++17 $T -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_haier.cpp" "$D/../../src/proto/haier_frame.cpp" "$D/../../src/proto/proto_haier.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_tcl_test
c++ -std=c++17 $T -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_tcl.cpp" "$D/../../src/proto/tcl_frame.cpp" "$D/../../src/proto/proto_tcl.cpp" "$D/../../src/acaux.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_receivers_test
P="$D/../../src/proto"
c++ -std=c++17 $T -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_receivers.cpp" "$D/../../src/acaux.cpp" "$P/midea_frame.cpp" "$P/haier_frame.cpp" "$P/tcl_frame.cpp" "$D/../../src/api_core.cpp" "$D/../../src/config.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_detect_test
P="$D/../../src/proto"
c++ -std=c++17 $T -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_detect.cpp" "$D/../../src/protodetect.cpp" "$D/../../src/bridge.cpp" "$D/../../src/acaux.cpp" "$P/registry.cpp" "$P/proto_aux.cpp" "$P/midea_frame.cpp" "$P/proto_midea.cpp" "$P/haier_frame.cpp" "$P/proto_haier.cpp" "$P/tcl_frame.cpp" "$P/proto_tcl.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_acuart_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_acuart.cpp" "$D/../../src/hal/esp8266/acuart.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_api_test
c++ -std=c++17 $T -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_api.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_state_test
awk '/^static int parseBool\(/{f=0} /^static String jsonEsc\(/{f=1} /^\/\/ -+ commands/{f=0} /^\/\/ -+ state JSON/{f=1} f{print}' "$D/../../src/web.cpp" > "$INC/msb_state.inc"
awk '/^\/\/ -+ commands/{f=0} /^const size_t SSE_MAX/{f=1} f{print}' "$D/../../src/apiv1.cpp" >> "$INC/msb_state.inc"
c++ -std=c++17 $T -Wall -Wno-unused-function -Wno-unused-variable -DTCP_MSS=536 -DFW_VERSION=\"2.0.0\" -I"$INC" -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_state.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT" "$OUT.json"
python3 -B -c 'import json, sys; json.load(open(sys.argv[1]))' "$OUT.json"
# As the signed 4 MB build writes it: with the heap's largest free block.
c++ -std=c++17 $T -Wall -Wno-unused-function -Wno-unused-variable -DMSB_ONLINE_UPDATE -DTCP_MSS=536 -DFW_VERSION=\"2.0.0\" -I"$INC" -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_state.cpp" "$D/../../src/api_core.cpp" -o "$OUT.signed"
"$OUT.signed" "$OUT.signed.json"
python3 -B -c 'import json, sys; assert json.load(open(sys.argv[1]))["max_free_block"] == 4294967295; assert "max_free_block" not in json.load(open(sys.argv[2]))' "$OUT.signed.json" "$OUT.json"
# The document in 64 configurations: each one a JSON parser reads.
"$OUT" "$OUT.json" dump | python3 -B -c 'import json, sys; assert len([json.loads(l) for l in sys.stdin]) == 64'

OUT=${TMPDIR:-/tmp}/msb_cleansched_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_cleansched.cpp" "$D/../../src/cleansched.cpp" "$D/../../src/config.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_imagecheck_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_imagecheck.cpp" "$D/../../src/hal/esp8266/imagecheck.cpp" -o "$OUT"
python3 -B "$D/make_images.py" "$OUT.bin" "$OUT.bin.gz"
"$OUT" "$OUT.bin" "$OUT.bin.gz"

# Release versions, the signed statement and its rules; the TLS client of the RTL8720CF against a local server.
OUTR=${TMPDIR:-/tmp}/msb_release_test
c++ -std=c++17 -Wall -Wno-unused-function -DMSB_TEST_KEYS -DTEST_KEY_DIR=\"$D/test_keys\" $BINC -I"$D" -I"$S" -I"$D/stub" -I"$S/hal/ambz2" "$D/test_release.cpp" "$B/libbearssl.a" -o "$OUTR"
"$OUTR"
OUTT=${TMPDIR:-/tmp}/msb_bearclient_test
c++ -std=c++17 -Wall -Wno-unused-function $BINC -I"$S/hal/ambz2" "$D/test_bearclient.cpp" "$B/libbearssl.a" -o "$OUTT"
python3 -B "$D/test_bearclient.py" "$OUTT" "${TMPDIR:-/tmp}"

# The layout change (src/vault.h): the transition firmware's side on a 4 MB chip in RAM, then the 4 MB build's side
# starting from the flash that leaves.
OUT=${TMPDIR:-/tmp}/msb_transition_test
S="$D/../../src"
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -DMSB_TRANSITION -DFAKE_FLASH_SIZE=0x400000 -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_transition.cpp" "$S/vault.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/hal/esp8266/imagecheck.cpp" "$S/transition/policy.cpp" -o "$OUT"
python3 -B "$D/make_images.py" "$OUT.bin" "$OUT.bin.gz" "$OUT.4m.gz"
"$OUT" "$OUT.bin" "$OUT.bin.gz" "$OUT.4m.gz" "$OUT.flash"
OUTM=${TMPDIR:-/tmp}/msb_transition_main_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -DMSB_TRANSITION -DFAKE_FLASH_SIZE=0x400000 -DFW_VERSION=\"2.0.0\" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_transition_main.cpp" "$S/transition/main.cpp" "$S/transition/policy.cpp" "$S/hal/esp8266/upload.cpp" "$S/vault.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/hal/esp8266/imagecheck.cpp" "$S/api_core.cpp" -o "$OUTM"
"$OUTM" "$OUT.bin" "$OUT.bin.gz" "$OUT.4m.gz"
# upload.cpp and boot.cpp as the regular and the 4 MB build have them.
OUTU=${TMPDIR:-/tmp}/msb_upload_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -DFAKE_FLASH_SIZE=0x400000 -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_upload.cpp" "$S/hal/esp8266/upload.cpp" "$S/boot.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/hal/esp8266/imagecheck.cpp" -o "$OUTU"
"$OUTU" "$OUT.bin" "$OUT.bin.gz" "$OUT.4m.gz"
OUTU4=${TMPDIR:-/tmp}/msb_upload4m_test
c++ -std=c++17 $T -Wall -Wno-unused-function -DNO_SITE_SECRETS -DMSB_LAYOUT_4M -DFAKE_FLASH_SIZE=0x400000 -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_upload.cpp" "$S/hal/esp8266/upload.cpp" "$S/boot.cpp" "$S/vault.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/hal/esp8266/imagecheck.cpp" -o "$OUTU4"
"$OUTU4" "$OUT.bin" "$OUT.bin.gz" "$OUT.4m.gz"
# The signed 4 MB build's updates, and a signed file in the image check of the release before the signatures.
OUTS=${TMPDIR:-/tmp}/msb_signed_esp_test
python3 -B "$D/sign_gz.py" "$OUT.4m.gz" "$OUT.4m.signed.gz"
eval "c++ -std=c++17 $T -Wall -Wno-unused-function -DNO_SITE_SECRETS -DMSB_LAYOUT_4M -DFAKE_FLASH_SIZE=0x400000 $SIGNED $BINC"' -I"$D" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_signed_esp.cpp" "$S/hal/esp8266/upload.cpp" "$S/hal/esp8266/verify.cpp" "$S/signing.cpp" "$S/onlineprefs.cpp" "$S/vault.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/hal/esp8266/imagecheck.cpp" "$B/libbearssl.a" -o "$OUTS"'
python3 -B "$D/make_foreign.py" "$OUTS.foreign"
REAL="$D/../../.pio/build/esp8266_4m_testkeys/firmware.bin"
[ -f "$REAL" ] || REAL=
"$OUTS" "$OUT.4m.gz" "$OUT.4m.signed.gz" "$OUTS.foreign" ${REAL:+"$REAL"}
OLD=${TMPDIR:-/tmp}/msb_old_check
rm -rf "$OLD"
mkdir -p "$OLD/hal/esp8266"
if git -C "$D" cat-file -e v2.1.0 2>/dev/null; then
  git -C "$D" show v2.1.0:src/imagecheck.h > "$OLD/imagecheck.h"
  git -C "$D" show v2.1.0:src/hal/esp8266/imagecheck.cpp > "$OLD/hal/esp8266/imagecheck.cpp" 2>/dev/null ||
    { git -C "$D" show v2.1.0:src/imagecheck.cpp > "$OLD/hal/esp8266/imagecheck.cpp"; }
  c++ -std=c++17 -w -DMSB_LAYOUT_4M -I"$OLD" -I"$OLD/hal/esp8266" -I"$D/stub" "$D/test_old_check.cpp" "$OLD/hal/esp8266/imagecheck.cpp" -o "$OLD/check"
  "$OLD/check" "$OUT.4m.signed.gz"
else
  echo "the earlier release's image check: not run, this checkout has no tag v2.1.0"
fi
# The online update and its two switches against a model of GitHub.
OUTN=${TMPDIR:-/tmp}/msb_online_test
eval "c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -DFAKE_FLASH_SIZE=0x400000 $SIGNED $BINC"' -I"$D" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_online.cpp" "$S/online.cpp" "$S/onlineprefs.cpp" "$S/signing.cpp" "$S/hal/esp8266/verify.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$B/libbearssl.a" -o "$OUTN"'
"$OUTN" "$D/fixtures"
OUT4=${TMPDIR:-/tmp}/msb_layout4m_test
c++ -std=c++17 $T -Wall -Wno-unused-function -DNO_SITE_SECRETS -DMSB_LAYOUT_4M -DFAKE_FLASH_SIZE=0x400000 -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_layout4m.cpp" "$S/vault.cpp" "$S/config.cpp" "$S/boot.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/protodetect.cpp" "$S/bridge.cpp" "$S/acaux.cpp" "$P/registry.cpp" "$P/proto_aux.cpp" "$P/midea_frame.cpp" "$P/proto_midea.cpp" "$P/haier_frame.cpp" "$P/proto_haier.cpp" "$P/tcl_frame.cpp" "$P/proto_tcl.cpp" "$S/api_core.cpp" -o "$OUT4"
"$OUT4" "$OUT.flash" "$OUT.flash4" "$OUT.reset" "$OUT.resetset"
# The move again after a factory reset in the 4 MB build.
"$OUT" --reset "$OUT.reset" "$OUT.resetset"
# Back to the 1 MB layout, a save there, and the move again with each choice.
"$OUT" --back "$OUT.flash4" "$OUT.flash1m" "$OUT.flash4m"
"$OUT4" --chosen "$OUT.flash1m" rolled
"$OUT4" --chosen "$OUT.flash4m" four
rm -f "$OUT.flash" "$OUT.flash4" "$OUT.flash1m" "$OUT.flash4m" "$OUT.reset" "$OUT.resetset"

# The AmebaZ2 side: src/config.cpp on its settings store, the store's address limits, the boot-state rules, and the
# build guard against other flash calls (on the sources as they are, and on a copy with such a call added).
OUTZ=${TMPDIR:-/tmp}/msb_ambz2_test
c++ -std=c++17 $T -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub_ambz2" -I"$D/stub" -I"$S" -I"$S/hal/ambz2" "$D/test_ambz2.cpp" "$S/settings.cpp" "$S/api_core.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" -o "$OUTZ"
"$OUTZ"
OUTC=${TMPDIR:-/tmp}/msb_ambz2_chip_test
Z="$S/hal/ambz2"
c++ -std=c++17 $T -Wall -Wno-unused-function -I"$D/stub_ambz2" -I"$D/stub" -I"$S" -I"$Z" "$D/test_ambz2_chip.cpp" "$Z/safemode.cpp" "$Z/diag.cpp" "$Z/wifi.cpp" -o "$OUTC"
"$OUTC"
# The network updates. The public key is the one of the board's image keys (boards/_base/realtek-ambz2-image.json), as
# the platform passes it to the build.
PUB=0x68,0x51,0x3e,0xf8,0x3e,0x39,0x6b,0x12,0xba,0x05,0x9a,0x90,0x0f,0x36,0xb6,0xd3,0x1d,0x11,0xfe,0x1c,0x5d,0x25,0xeb,0x8a,0xa7,0xc5,0x50,0x30,0x7f,0x9c,0x24,0x05
OUTO=${TMPDIR:-/tmp}/msb_ambz2_ota_test
cc -Wall -c "$Z/boot_flash.c" -o "$OUTO.flash.o"
eval "c++ -std=c++17 $T -Wall -Wno-unused-function -DNO_SITE_SECRETS -DIMAGE_PUBLIC_KEY=$PUB $SIGNED $BINC"' -I"$D" -I"$D/stub_ambz2" -I"$D/stub" -I"$S" -I"$Z" "$D/test_ambz2_ota.cpp" "$OUTO.flash.o" "$Z/safemode.cpp" "$S/boot.cpp" "$S/onlineprefs.cpp" "$S/signing.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$B/libbearssl.a" -o "$OUTO"'
R="$D/../../.pio/build/rtl8720cf_testkeys"
if [ -f "$R/firmware.uf2" ]; then
  python3 -B "$D/sign_built.py" "$R/firmware.uf2" "$OUTO.signed.uf2"
  "$OUTO" "$OUTO.signed.uf2" "$R/image_firmware_is.0x010000.bin"
else
  "$OUTO"
fi
awk '/^static bool originAllowed\(/||/^static String jsonEsc\(/||/^static std::unique_ptr<Config> storedLogin\(/||/^static String hostRefusal\(/||/^static bool hostAllowed\(/||/^static void handleUpdateUpload\(/||/^static void sendResult\(/||/^static void handleUpdateDone\(/{f=1} f{print} /^}/{f=0}' "$S/web.cpp" > "$INC/msb_update.inc"
OUTG=${TMPDIR:-/tmp}/msb_web_update_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$INC" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_web_update.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/api_core.cpp" -o "$OUTG"
"$OUTG"
# As the RTL8720CF is built: always with the online update (platformio.ini, [rtl]).
c++ -std=c++17 $T -Wall -Wno-unused-function -DNO_SITE_SECRETS -DMSB_AMBZ2 -DMSB_ONLINE_UPDATE -DIMAGE_PUBLIC_KEY=$PUB -I"$INC" -I"$D/stub_ambz2" -I"$D/stub" -I"$S" -I"$S/hal/ambz2" "$D/test_web_update.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/api_core.cpp" -o "$OUTG"
"$OUTG"
awk '/^static int parseBool\(/{f=1} f{print} /^}/{f=0}' "$S/web.cpp" > "$INC/msb_bool.inc"
awk '/^static bool onlineRequestOk\(|^static void answerOnline\(|^static void handleOnline(Check|Install|Options)\(/{f=1} f{print} /^}/{f=0}' "$S/web.cpp" > "$INC/msb_online.inc"
awk '/^static bool originAllowed\(/||/^static String jsonEsc\(/||/^static std::unique_ptr<Config> storedLogin\(/||/^static String hostRefusal\(/||/^static bool hostAllowed\(/||/^static void handleUpdateUpload\(/||/^static void sendResult\(/||/^static void handleUpdateDone\(/{f=1} f{print} /^}/{f=0}' "$S/web.cpp" > "$INC/msb_update.inc"
eval "c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS $SIGNED $BINC"' -I"$INC" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_web_online.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/api_core.cpp" -o "$OUTG"'
"$OUTG"
# "Require signed firmware": the three steps and every refusal, on the handlers and login checks of src/web.cpp.
awk '/^static bool originAllowed\(/||/^static bool originOk\(/||/^static bool authOk\(/||/^static std::unique_ptr<Config> storedLogin\(/||/^static bool settingsAuthOk\(/||/^static String hostRefusal\(/||/^static bool hostAllowed\(/||/^static bool onlineRequestOk\(/||/^static String jsonEsc\(/||/^static void sendResult\(/||/^static bool onlineRefuses\(/||/^static void answerOnline\(/||/^static void handleOnlineSigning/{f=1} f{print} /^}/{f=0}' "$S/web.cpp" > "$INC/msb_signing.inc"
OUTK=${TMPDIR:-/tmp}/msb_signing_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -DMSB_ONLINE_UPDATE -DFAKE_FLASH_SIZE=0x400000 -I"$INC" -I"$D" -I"$D/stub_signing" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_signing.cpp" "$S/signing.cpp" "$S/onlineprefs.cpp" "$S/boot.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/api_core.cpp" -o "$OUTK"
"$OUTK"
python3 -B "$D/test_release_tools.py" "${TMPDIR:-/tmp}"
python3 -B "$D/check_web_ambz2.py" "${TMPDIR:-/tmp}/msb_ambz2_web"
python3 -B "$S/hal/ambz2/guard.py" "$S"
rm -rf "$OUTZ.src"
mkdir -p "$OUTZ.src/hal/ambz2"
cp "$S/hal/ambz2/store_inl.h" "$OUTZ.src/hal/ambz2/"
for call in 'ESP.flashEraseSector(1)' 'hal_flash_sector_erase(0, 0)' 'fdb_kv_set(0, 0, 0)' 'lt_flash_write(0, 0, 4)' \
  'flash_erase_sector(0, 0)' 'flash_stream_write(0, 0, 4, 0)' 'lt_ota_switch(false)'; do
  printf 'void f() { %s; }\n' "$call" > "$OUTZ.src/bad.cpp"
  if python3 -B "$S/hal/ambz2/guard.py" "$OUTZ.src" 2> /dev/null; then echo "FAIL: the flash guard let $call through"; exit 1; fi
done
rm -rf "$OUTZ.src"

# Every discovery template the tests above built.
python3 -B "$D/check_templates.py" "$MSB_TPL_DUMP"
