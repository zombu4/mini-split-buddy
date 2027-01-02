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
# stateJson() of src/web.cpp and the event stream writer of src/apiv1.cpp with the longest state document, and which
# event streams an online check keeps (apiMakeRoom), what a pass does with them during a check and an install
# (apiLoop) and that the web server lets go of a new one (handleEvents),
# the packed pages against their sources: JavaScript tokens (check_packed.js) and, with MSB_PLAYWRIGHT set to a
# playwright-core directory, what a browser makes of them (check_render.js),
# src/hal/esp8266/imagecheck.cpp (update images, with images written by tools/gzip_fw.py; needs python3),
# src/vault.cpp and src/config.cpp on the flash the transition firmware of release v2.1.0 leaves (the layout change),
# src/hal/esp8266/upload.cpp and src/boot.cpp,
# the Jinja templates of the discovery payloads (check_templates.py; needs the python3 jinja2 package),
# "Require signed firmware" (test_signing.cpp: src/signing.cpp, its record, the factory reset and web.cpp's requests),
# who may upload, on the handlers of src/web.cpp (test_web_update.cpp),
# the request parser of lib/MsbWebServer (test_webparser.cpp).
set -e
D=$(cd "$(dirname "$0")" && pwd)
S="$D/../../src"
# BearSSL as third_party/bearssl vendors it, for the tests of what is signed.
BINC="-I$D/../../third_party/bearssl/inc"
B=${TMPDIR:-/tmp}/msb_bearssl
rm -rf "$B"
mkdir -p "$B"
for f in "$D"/../../third_party/bearssl/src/*/*.c; do
  cc -O1 -w $BINC -I"$D/../../third_party/bearssl/src" -c "$f" -o "$B/$(basename "$f" .c).o"
done
ar rcs "$B/libbearssl.a" "$B"/*.o
export MSB_BEARSSL="$B/libbearssl.a"
# The handshake's P-256 check of the ESP8266 build (p256_verify.c) against br_ec_p256_m15 and openssl.
OUTP=${TMPDIR:-/tmp}/msb_p256_test
cc -O1 -Wall -Wno-strict-aliasing $BINC -I"$D/stub" -I"$S/hal/esp8266" -c "$S/hal/esp8266/p256_verify.c" -o "$OUTP.o"
c++ -std=c++17 -Wall -DTEST_KEY_DIR=\"$D/test_keys\" $BINC -I"$D" -I"$D/stub" -I"$S/hal/esp8266" "$D/test_p256.cpp" "$OUTP.o" "$B/libbearssl.a" -o "$OUTP"
"$OUTP" "${TMPDIR:-/tmp}"
# What checks signatures, as the tests compile it: with the TEST keys, as release 2.4.0-rc1.
SIGNED='-DMSB_TEST_KEYS -DFW_VERSION=\"2.4.0-rc1\" -DTEST_KEY_DIR=\"$D/test_keys\"'
export MSB_TPL_DUMP="${TMPDIR:-/tmp}/msb_templates.tsv"
rm -f "$MSB_TPL_DUMP"

OUT=${TMPDIR:-/tmp}/msb_aux_test
INC=${TMPDIR:-/tmp}/msb_inc
mkdir -p "$INC"
awk '/^static int parseBool\(|^bool parseCommandField\(/{f=1} f{print} /^}/{f=0}' "$D/../../src/web.cpp" > "$INC/msb_web_fields.inc"
c++ -std=c++17 -Wall -Wno-unused-function -I"$INC" -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_aux.cpp" "$D/../../src/acaux.cpp" "$D/../../src/proto/proto_aux.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_tzrule_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_tzrule.cpp" "$D/../../src/tzrule.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_config_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_config.cpp" "$D/../../src/vault.cpp" "$D/../../src/config.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
"$OUT"
# The compiled site values at their longest, with made-up values: a time zone rule that is taken and one that is refused.
for zone in 'ABCDEFGHIJ-13:45:00KLMNOPQRST-14:00:00,M10.5.0/100:00,M3.5.0/02' \
    'AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA'; do
  c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -DMSB_TEST_SITE \
    -DDEFAULT_WIFI_SSID='"made-up-network-name-of-32-chars"' \
    -DDEFAULT_WIFI_PASS='"made-up-password-made-up-password-made-up-password-made-up-63ch"' \
    -DDEFAULT_HOSTNAME='"made-up-host-name-of-32-letters-"' \
    -DDEFAULT_NTP_SERVER='"made-up-time-server-name-of-64-characters.example.invalid-abcdef"' \
    -DDEFAULT_TIME_ZONE="\"$zone\"" \
    -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_config.cpp" "$D/../../src/vault.cpp" "$D/../../src/config.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT.site"
  "$OUT.site"
done

OUT=${TMPDIR:-/tmp}/msb_settings_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_settings.cpp" "$D/../../src/settings.cpp" "$D/../../src/vault.cpp" "$D/../../src/config.cpp" "$D/../../src/api_core.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
"$OUT" "$OUT.json" "$OUT.config.json"
rm -rf "$OUT.web"
python3 -B "$D/check_web.py" "$OUT.json" "$OUT.config.json" "$OUT.web"
# The page checks run on the files as they are packed; then the packed files are compared with web/.
node "$D/check_settings_page.js" "$OUT.json" "$OUT.web"
node "$D/check_app_page.js" "$OUT.web"
node --expose-internals "$D/check_packed.js" "$D/../../web" "$OUT.web"
if [ -n "${MSB_PLAYWRIGHT:-}" ]; then
  node "$D/check_render.js" "$D/../../web" "$OUT.web" "$OUT.json" "$OUT.config.json"
else
  echo "rendering (style sheet, document and pixel comparison): not run, MSB_PLAYWRIGHT is not set"
fi

OUT=${TMPDIR:-/tmp}/msb_registry_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_registry.cpp" "$D/../../src/proto/registry.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_midea_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_midea.cpp" "$D/../../src/proto/midea_frame.cpp" "$D/../../src/proto/proto_midea.cpp" "$D/../../src/api_core.cpp" "$D/../../src/cleansched.cpp" "$D/../../src/vault.cpp" "$D/../../src/config.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_haier_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_haier.cpp" "$D/../../src/proto/haier_frame.cpp" "$D/../../src/proto/proto_haier.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_tcl_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_tcl.cpp" "$D/../../src/proto/tcl_frame.cpp" "$D/../../src/proto/proto_tcl.cpp" "$D/../../src/acaux.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_receivers_test
P="$D/../../src/proto"
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_receivers.cpp" "$D/../../src/acaux.cpp" "$P/midea_frame.cpp" "$P/haier_frame.cpp" "$P/tcl_frame.cpp" "$D/../../src/api_core.cpp" "$D/../../src/vault.cpp" "$D/../../src/config.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_detect_test
P="$D/../../src/proto"
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_detect.cpp" "$D/../../src/protodetect.cpp" "$D/../../src/bridge.cpp" "$D/../../src/acaux.cpp" "$P/registry.cpp" "$P/proto_aux.cpp" "$P/midea_frame.cpp" "$P/proto_midea.cpp" "$P/haier_frame.cpp" "$P/proto_haier.cpp" "$P/tcl_frame.cpp" "$P/proto_tcl.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_acuart_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_acuart.cpp" "$D/../../src/hal/esp8266/acuart.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_api_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_api.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_state_test
awk '/^static int parseBool\(/{f=0} /^static String jsonEsc\(/{f=1} /^\/\/ -+ commands/{f=0} /^\/\/ -+ state JSON/{f=1} f{print}' "$D/../../src/web.cpp" > "$INC/msb_state.inc"
awk '/^\/\/ -+ commands/{f=0} /^const size_t SSE_MAX/{f=1} f{print}' "$D/../../src/apiv1.cpp" >> "$INC/msb_state.inc"
awk '/^void (handleEvents|api(Loop|Stop|MakeRoom))\(\) \{/{f=1} f{print} /^}/{f=0}' "$D/../../src/apiv1.cpp" >> "$INC/msb_state.inc"
c++ -std=c++17 -Wall -Wno-unused-function -Wno-unused-variable -DTCP_MSS=536 -DFW_VERSION=\"2.0.0\" -I"$INC" -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_state.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT" "$OUT.json"
python3 -B -c 'import json, sys; assert json.load(open(sys.argv[1]))["max_free_block"] == 4294967295' "$OUT.json"
# The document in 64 configurations: each one a JSON parser reads.
"$OUT" "$OUT.json" dump | python3 -B -c 'import json, sys; assert len([json.loads(l) for l in sys.stdin]) == 64'

# What MQTT does while an online job runs: onMessage() and mqttLoop() of src/mqtt.cpp; mqttBegin()'s keep-alive; and
# how long one pass publishes (passSpent(), emitDiscovery(), discoveryLoop()).
awk '/^static const (uint32_t PASS_MS|size_t DISCOVERY_PER_PASS)/{print} /^static bool passSpent\(\) .*}$/{print; next} /^static void (onMessage|emitDiscovery|discoveryLoop|mqttLoop)\(|^void mqtt(Loop|Begin)\(/{f=1} f{print} /^}/{f=0}' "$D/../../src/mqtt.cpp" > "$INC/msb_mqtt.inc"
OUT=${TMPDIR:-/tmp}/msb_mqtt_test
c++ -std=c++17 -Wall -Wno-unused-function -DFW_VERSION=\"2.0.0\" -I"$INC" -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_mqtt.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_cleansched_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_cleansched.cpp" "$D/../../src/cleansched.cpp" "$D/../../src/vault.cpp" "$D/../../src/config.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_imagecheck_test
eval "c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS $SIGNED $BINC"' -I"$D" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_imagecheck.cpp" "$S/hal/esp8266/imagecheck.cpp" "$S/hal/esp8266/verify.cpp" "$B/libbearssl.a" -o "$OUT"'
python3 -B "$D/make_images.py" "$OUT.bin" "$OUT.bin.gz"
"$OUT" "$OUT.bin" "$OUT.bin.gz"

# Release versions, the signed statement and its rules.
OUTR=${TMPDIR:-/tmp}/msb_release_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -DMSB_TEST_KEYS -DTEST_KEY_DIR=\"$D/test_keys\" $BINC -I"$D" -I"$S" -I"$D/stub" -I"$S/hal/esp8266" "$D/test_release.cpp" "$S/hal/esp8266/verify.cpp" "$B/libbearssl.a" -o "$OUTR"
"$OUTR"

# The layout change (src/vault.h). The flash a dongle moved from the 1 MB layout holds is written by the writer such
# dongles got: the transition suite of release v2.1.0, built from that tag's own sources and stubs with that tag's compile
# line. The 4 MB build of this tree then starts from that flash. Without the tag nothing tests this, so a git checkout
# without it fails; only a tree without .git skips.
OUT=${TMPDIR:-/tmp}/msb_transition_test
S="$D/../../src"
python3 -B "$D/make_images.py" "$OUT.bin" "$OUT.bin.gz" "$OUT.4m.gz"
OLDT=${TMPDIR:-/tmp}/msb_v210_transition
rm -rf "$OLDT"
mkdir -p "$OLDT"
rm -f "$OUT.writer" "$OUT.flash" "$OUT.flash4" "$OUT.flash1m" "$OUT.flash4m" "$OUT.reset" "$OUT.resetset"
if git -C "$D" cat-file -e v2.1.0 2>/dev/null; then
  git -C "$D/../.." archive v2.1.0 src tools test/native | tar -x -C "$OLDT"
  O="$OLDT/src"
  c++ -std=c++17 -w -DNO_SITE_SECRETS -DMSB_TRANSITION -DFAKE_FLASH_SIZE=0x400000 -I"$OLDT/test/native/stub" -I"$O" -I"$O/hal/esp8266" "$OLDT/test/native/test_transition.cpp" "$O/vault.cpp" "$O/config.cpp" "$O/tzrule.cpp" "$O/autoname.cpp" "$O/hal/esp8266/imagecheck.cpp" "$O/transition/policy.cpp" -o "$OUT.writer"
  python3 -B "$OLDT/test/native/make_images.py" "$OUT.old.bin" "$OUT.old.bin.gz" "$OUT.old.4m.gz"
  "$OUT.writer" "$OUT.old.bin" "$OUT.old.bin.gz" "$OUT.old.4m.gz" "$OUT.flash"
elif [ -e "$D/../../.git" ]; then
  echo "FAIL: this checkout has no tag v2.1.0, so the transition's flash cannot be written"
  exit 1
else
  echo "the layout change from the transition's flash: not run, this tree has no .git"
fi
# upload.cpp and boot.cpp: unsigned files with "Require signed firmware" off, and the refusals with it on.
OUTU=${TMPDIR:-/tmp}/msb_upload_test
eval "c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS $SIGNED $BINC"' -I"$D" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_upload.cpp" "$S/hal/esp8266/upload.cpp" "$S/hal/esp8266/verify.cpp" "$S/boot.cpp" "$S/signing.cpp" "$S/onlineprefs.cpp" "$S/cloudprefs.cpp" "$S/vault.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/hal/esp8266/imagecheck.cpp" "$B/libbearssl.a" -o "$OUTU"'
"$OUTU" "$OUT.bin" "$OUT.bin.gz" "$OUT.4m.gz"
# Signed updates, and a signed file in the image check of the release before the signatures.
OUTS=${TMPDIR:-/tmp}/msb_signed_esp_test
python3 -B "$D/sign_gz.py" "$OUT.4m.gz" "$OUT.4m.signed.gz"
eval "c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS $SIGNED $BINC"' -I"$D" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_signed_esp.cpp" "$S/hal/esp8266/upload.cpp" "$S/hal/esp8266/verify.cpp" "$S/signing.cpp" "$S/onlineprefs.cpp" "$S/cloudprefs.cpp" "$S/vault.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/hal/esp8266/imagecheck.cpp" "$B/libbearssl.a" -o "$OUTS"'
python3 -B "$D/make_foreign.py" "$OUTS.foreign"
REAL="$D/../../.pio/build/esp8266_4m_testkeys/firmware.bin"
if [ ! -f "$REAL" ]; then
  if [ -n "${CI:-}" ]; then
    echo "FAIL: CI without the built esp8266_4m_testkeys image"
    exit 1
  fi
  REAL=
fi
"$OUTS" "$OUT.4m.gz" "$OUT.4m.signed.gz" "$OUTS.foreign" ${REAL:+"$REAL"}
OLD=${TMPDIR:-/tmp}/msb_old_check
rm -rf "$OLD"
mkdir -p "$OLD/hal/esp8266"
if git -C "$D" cat-file -e v2.1.0 2>/dev/null; then
  git -C "$D" show v2.1.0:src/imagecheck.h > "$OLD/imagecheck.h"
  git -C "$D" show v2.1.0:src/hal/esp8266/imagecheck.cpp > "$OLD/hal/esp8266/imagecheck.cpp" 2>/dev/null ||
    { git -C "$D" show v2.1.0:src/imagecheck.cpp > "$OLD/hal/esp8266/imagecheck.cpp"; }
  # -DMSB_LAYOUT_4M is what the tag's source needs to build its 4 MB form; this tree's sources have no such flag. The
  # staging start of a 1 MB stay, 0xEB000, is lower than any 4 MB one, so this is the stricter case.
  c++ -std=c++17 -w -DMSB_LAYOUT_4M -I"$OLD" -I"$OLD/hal/esp8266" -I"$D/stub" "$D/test_old_check.cpp" "$OLD/hal/esp8266/imagecheck.cpp" -o "$OLD/check"
  "$OLD/check" "$OUT.4m.signed.gz" 0x400000 0xEB000
else
  echo "the earlier release's image check: not run, this checkout has no tag v2.1.0"
fi
# The 1 MB build of v2.0.0 refuses today's 4 MB file, by the name "M4" of its gzip extra field (tools/gzip_fw.py, pack):
# that firmware keeps no vault.
OLD=${TMPDIR:-/tmp}/msb_v200_check
rm -rf "$OLD"
mkdir -p "$OLD"
if git -C "$D" cat-file -e v2.0.0 2>/dev/null; then
  git -C "$D" show v2.0.0:src/imagecheck.h > "$OLD/imagecheck.h"
  git -C "$D" show v2.0.0:src/imagecheck.cpp > "$OLD/imagecheck.cpp"
  c++ -std=c++17 -w -I"$OLD" -I"$D/stub" "$D/test_old_check.cpp" "$OLD/imagecheck.cpp" -o "$OLD/check"
  # The chip size is 4 MB, the dongle at risk: with a smaller one the size code in the file's header refuses it, whatever
  # its name. Only exit 1 is a refusal.
  rc=0
  "$OLD/check" "$OUT.4m.signed.gz" 0x400000 0x80000 || rc=$?
  if [ "$rc" != 1 ]; then
    echo "FAIL: the image check of v2.0.0 did not refuse a 4 MB file (exit $rc)"
    exit 1
  fi
else
  echo "the v2.0.0 image check: not run, this checkout has no tag v2.0.0"
fi
BUILT="$D/../../.pio/build"
# The bootloader's inflate (test_eboot_inflate.cpp), on uzlib of the core the builds are made with: on the images of
# make_images.py, the signed test file and every ESP8266 file that has been built.
CORE="${PLATFORMIO_CORE_DIR:-$HOME/.platformio}/packages/framework-arduinoespressif8266"
if ! grep -q '"version": "3.30102.0"' "$CORE/package.json" 2>/dev/null; then
  echo "FAIL: $CORE is not framework-arduinoespressif8266 3.30102.0 (pio pkg install -e esp8266_4m)"
  exit 1
fi
EB=${TMPDIR:-/tmp}/msb_eboot
rm -rf "$EB"
mkdir -p "$EB"
for f in tinflate tinfgzip adler32 crc32; do
  cc -O1 -w -DRUNTIME_BITS_TABLES -I"$CORE/tools/sdk/uzlib/src" -c "$CORE/tools/sdk/uzlib/src/$f.c" -o "$EB/$f.o"
done
c++ -std=c++17 -Wall -I"$CORE/tools/sdk/uzlib/src" "$D/test_eboot_inflate.cpp" "$EB"/*.o -o "$EB/inflate"
python3 -B -c 'import gzip, sys; open(sys.argv[2], "wb").write(gzip.decompress(open(sys.argv[1], "rb").read()))' "$OUT.4m.gz" "$EB/4m.bin"
"$EB/inflate" "$OUT.bin" "$OUT.bin.gz" "$EB/4m.bin" "$OUT.4m.gz" "$EB/4m.bin" "$OUT.4m.signed.gz"
if [ -f "$BUILT/esp8266_4m/firmware.bin.gz" ]; then
  "$EB/inflate" "$BUILT/esp8266_4m/firmware.bin" "$BUILT/esp8266_4m/firmware.bin.gz"
  python3 -B "$D/sign_gz.py" "$BUILT/esp8266_4m/firmware.bin.gz" "$EB/built.signed.gz"
  "$EB/inflate" "$BUILT/esp8266_4m/firmware.bin" "$EB/built.signed.gz"
elif [ -n "${CI:-}" ]; then
  echo "FAIL: CI without the built esp8266_4m image"
  exit 1
fi
# The online update and its two switches against a model of GitHub, and the factory-reset button (main.cpp) during it.
awk '/^static void buttonLoop\(/{f=1} f{print} /^}/{f=0}' "$S/main.cpp" > "$INC/msb_button.inc"
OUTN=${TMPDIR:-/tmp}/msb_online_test
eval "c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS $SIGNED $BINC"' -I"$INC" -I"$D" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_online.cpp" "$S/online.cpp" "$S/boot.cpp" "$S/onlineprefs.cpp" "$S/cloudprefs.cpp" "$S/signing.cpp" "$S/hal/esp8266/verify.cpp" "$S/vault.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$B/libbearssl.a" -o "$OUTN"'
"$OUTN" "$D/fixtures"
# The same with the fault of env esp8266_4m_test_nomem built in: only its own case runs.
eval "c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS $SIGNED -DMSB_TEST_NOMEM $BINC"' -I"$INC" -I"$D" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_online.cpp" "$S/online.cpp" "$S/boot.cpp" "$S/onlineprefs.cpp" "$S/cloudprefs.cpp" "$S/signing.cpp" "$S/hal/esp8266/verify.cpp" "$S/vault.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$B/libbearssl.a" -o "$OUTN.nomem"'
"$OUTN.nomem" "$D/fixtures"
OUT4=${TMPDIR:-/tmp}/msb_layout4m_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_layout4m.cpp" "$S/vault.cpp" "$S/config.cpp" "$S/boot.cpp" "$S/signing.cpp" "$S/onlineprefs.cpp" "$S/cloudprefs.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/protodetect.cpp" "$S/bridge.cpp" "$S/acaux.cpp" "$P/registry.cpp" "$P/proto_aux.cpp" "$P/midea_frame.cpp" "$P/proto_midea.cpp" "$P/haier_frame.cpp" "$P/proto_haier.cpp" "$P/tcl_frame.cpp" "$P/proto_tcl.cpp" "$S/api_core.cpp" -o "$OUT4"
if [ -f "$OUT.flash" ]; then
  "$OUT4" "$OUT.flash" "$OUT.flash4" "$OUT.reset" "$OUT.resetset"
  # The move again after a factory reset in the 4 MB build.
  "$OUT.writer" --reset "$OUT.reset" "$OUT.resetset"
  # Back to the 1 MB layout, a save there, and the move again with each choice.
  "$OUT.writer" --back "$OUT.flash4" "$OUT.flash1m" "$OUT.flash4m"
  "$OUT4" --chosen "$OUT.flash1m" rolled
  "$OUT4" --chosen "$OUT.flash4m" four
  rm -f "$OUT.flash" "$OUT.flash4" "$OUT.flash1m" "$OUT.flash4m" "$OUT.reset" "$OUT.resetset"
fi

awk '/^static bool originAllowed\(/||/^static bool originOk\(/||/^static bool authOk\(/||/^static String jsonEsc\(/||/^static std::unique_ptr<Config> storedLogin\(/||/^static String hostRefusal\(/||/^static bool hostAllowed\(/||/^static bool onlineRefuses\(/||/^static void handleUpdateUpload\(/||/^static void sendResult\(/||/^static void handleUpdateDone\(/||/^static void handle(Reboot|SafeMode|Factory)\(/||/^static bool settingsAuthOk\(/||/^static void (sendSaveError|handleCloud)\(/{f=1} f{print} /^}/{f=0}' "$S/web.cpp" > "$INC/msb_update.inc"
# GET /api/v1/settings: a browser that stops reading is closed, on the handler of src/web.cpp.
awk '/^static const uint32_t DESCRIBE_MS/{print} /^static (bool sendDescriptionPiece|void handleSettingsDescription)\(/{f=1} f{print} /^}/{f=0}' "$S/web.cpp" > "$INC/msb_describe.inc"
OUTD=${TMPDIR:-/tmp}/msb_web_describe_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$INC" -I"$D/stub" "$D/test_web_describe.cpp" -o "$OUTD"
"$OUTD"
# Every POST route of the web server and of the v1 API passes one of the checks before it does anything.
python3 -B "$D/check_routes.py" "$S"
OUTG=${TMPDIR:-/tmp}/msb_web_update_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$INC" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_web_update.cpp" "$S/vault.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/api_core.cpp" -o "$OUTG"
"$OUTG"
awk '/^static int parseBool\(/{f=1} f{print} /^}/{f=0}' "$S/web.cpp" > "$INC/msb_bool.inc"
awk '/^static bool onlineRequestOk\(|^static void answerOnline\(|^static void handleOnline(Check|Install|Options)\(/{f=1} f{print} /^}/{f=0}' "$S/web.cpp" > "$INC/msb_online.inc"
awk '/^static bool originAllowed\(/||/^static String jsonEsc\(/||/^static std::unique_ptr<Config> storedLogin\(/||/^static String hostRefusal\(/||/^static bool hostAllowed\(/||/^static void handleUpdateUpload\(/||/^static void sendResult\(/||/^static void handleUpdateDone\(/{f=1} f{print} /^}/{f=0}' "$S/web.cpp" > "$INC/msb_update.inc"
eval "c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS $SIGNED $BINC"' -I"$INC" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_web_online.cpp" "$S/vault.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/api_core.cpp" -o "$OUTG"'
"$OUTG"
# "Require signed firmware": the three steps and every refusal, on the handlers and login checks of src/web.cpp.
awk '/^static bool originAllowed\(/||/^static bool originOk\(/||/^static bool authOk\(/||/^static std::unique_ptr<Config> storedLogin\(/||/^static bool settingsAuthOk\(/||/^static String hostRefusal\(/||/^static bool hostAllowed\(/||/^static bool onlineRequestOk\(/||/^static String jsonEsc\(/||/^static void sendResult\(/||/^static bool onlineRefuses\(/||/^static void answerOnline\(/||/^static void handleOnlineSigning/{f=1} f{print} /^}/{f=0}' "$S/web.cpp" > "$INC/msb_signing.inc"
OUTK=${TMPDIR:-/tmp}/msb_signing_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$INC" -I"$D" -I"$D/stub_signing" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_signing.cpp" "$S/signing.cpp" "$S/onlineprefs.cpp" "$S/cloudprefs.cpp" "$S/boot.cpp" "$S/vault.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/api_core.cpp" -o "$OUTK"
"$OUTK"
python3 -B "$D/test_release_tools.py" "${TMPDIR:-/tmp}"

# The request parser of the project's web server copy (lib/MsbWebServer), with the limit of platformio.ini for a
# refused upload.
grep -q -- '^    -DMSB_FILE_MS=10000$' "$D/../../platformio.ini"
W="$D/stub_webserver"
OUTW=${TMPDIR:-/tmp}/msb_webparser_test
c++ -std=c++17 -g -Wall -Wno-unused-function -Wno-unused-variable -fsanitize=address -DMSB_FILE_MS=10000 -I"$W/esp" -I"$W" -I"$D/../../lib/MsbWebServer/src" "$D/test_webparser.cpp" -o "$OUTW"
"$OUTW"
c++ -std=c++17 -g -Wall -Wno-unused-function -Wno-unused-variable -fsanitize=address -DWEBSERVER_MAX_POST_ARGS=4 -I"$W/esp" -I"$W" -I"$D/../../lib/MsbWebServer/src" "$D/test_webparser.cpp" -o "$OUTW.four"
"$OUTW.four"

# Every discovery template the tests above built.
python3 -B "$D/check_templates.py" "$MSB_TPL_DUMP"

# The cloud link.
sh "$D/run_cloud.sh"

# The two checks that need tools from outside this tree: a skip is named again here, at the end of the run.
if [ -z "${MSB_PLAYWRIGHT:-}" ] || [ -z "${JINJAVA_CP:-}" ]; then
  echo "SKIPPED CHECKS, this run does not cover them:"
  [ -n "${MSB_PLAYWRIGHT:-}" ] || echo "  page rendering (check_render.js): MSB_PLAYWRIGHT is not set to a playwright-core folder"
  [ -n "${JINJAVA_CP:-}" ] || echo "  discovery templates in Jinjava, as openHAB reads them (check_templates.py): JINJAVA_CP is not set"
fi
