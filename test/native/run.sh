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
# src/hal/ambz2/ (test_ambz2.cpp, test_ambz2_chip.cpp, guard.py, and web_ui.py through check_web_ambz2.py).
set -e
D=$(cd "$(dirname "$0")" && pwd)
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
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_config.cpp" "$D/../../src/config.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_settings_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_settings.cpp" "$D/../../src/settings.cpp" "$D/../../src/config.cpp" "$D/../../src/api_core.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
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
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_midea.cpp" "$D/../../src/proto/midea_frame.cpp" "$D/../../src/proto/proto_midea.cpp" "$D/../../src/api_core.cpp" "$D/../../src/cleansched.cpp" "$D/../../src/config.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_haier_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_haier.cpp" "$D/../../src/proto/haier_frame.cpp" "$D/../../src/proto/proto_haier.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_tcl_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_tcl.cpp" "$D/../../src/proto/tcl_frame.cpp" "$D/../../src/proto/proto_tcl.cpp" "$D/../../src/acaux.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_receivers_test
P="$D/../../src/proto"
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_receivers.cpp" "$D/../../src/acaux.cpp" "$P/midea_frame.cpp" "$P/haier_frame.cpp" "$P/tcl_frame.cpp" "$D/../../src/api_core.cpp" "$D/../../src/config.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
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
c++ -std=c++17 -Wall -Wno-unused-function -Wno-unused-variable -DTCP_MSS=536 -DFW_VERSION=\"2.0.0\" -I"$INC" -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_state.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT" "$OUT.json"
python3 -B -c 'import json, sys; json.load(open(sys.argv[1]))' "$OUT.json"
# The document in 64 configurations: each one a JSON parser reads.
"$OUT" "$OUT.json" dump | python3 -B -c 'import json, sys; assert len([json.loads(l) for l in sys.stdin]) == 64'

OUT=${TMPDIR:-/tmp}/msb_cleansched_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_cleansched.cpp" "$D/../../src/cleansched.cpp" "$D/../../src/config.cpp" "$D/../../src/tzrule.cpp" "$D/../../src/autoname.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_imagecheck_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" -I"$D/../../src/hal/esp8266" "$D/test_imagecheck.cpp" "$D/../../src/hal/esp8266/imagecheck.cpp" -o "$OUT"
python3 -B "$D/make_images.py" "$OUT.bin" "$OUT.bin.gz"
"$OUT" "$OUT.bin" "$OUT.bin.gz"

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
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -DMSB_LAYOUT_4M -DFAKE_FLASH_SIZE=0x400000 -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_upload.cpp" "$S/hal/esp8266/upload.cpp" "$S/boot.cpp" "$S/vault.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/hal/esp8266/imagecheck.cpp" -o "$OUTU4"
"$OUTU4" "$OUT.bin" "$OUT.bin.gz" "$OUT.4m.gz"
OUT4=${TMPDIR:-/tmp}/msb_layout4m_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -DMSB_LAYOUT_4M -DFAKE_FLASH_SIZE=0x400000 -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_layout4m.cpp" "$S/vault.cpp" "$S/config.cpp" "$S/boot.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/protodetect.cpp" "$S/bridge.cpp" "$S/acaux.cpp" "$P/registry.cpp" "$P/proto_aux.cpp" "$P/midea_frame.cpp" "$P/proto_midea.cpp" "$P/haier_frame.cpp" "$P/proto_haier.cpp" "$P/tcl_frame.cpp" "$P/proto_tcl.cpp" "$S/api_core.cpp" -o "$OUT4"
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
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub_ambz2" -I"$D/stub" -I"$S" -I"$S/hal/ambz2" "$D/test_ambz2.cpp" "$S/settings.cpp" "$S/api_core.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" -o "$OUTZ"
"$OUTZ"
OUTC=${TMPDIR:-/tmp}/msb_ambz2_chip_test
Z="$S/hal/ambz2"
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub_ambz2" -I"$D/stub" -I"$S" -I"$Z" "$D/test_ambz2_chip.cpp" "$Z/safemode.cpp" "$Z/diag.cpp" "$Z/wifi.cpp" -o "$OUTC"
"$OUTC"
python3 -B "$D/check_web_ambz2.py" "${TMPDIR:-/tmp}/msb_ambz2_web"
python3 -B "$S/hal/ambz2/guard.py" "$S"
rm -rf "$OUTZ.src"
mkdir -p "$OUTZ.src/hal/ambz2"
cp "$S/hal/ambz2/store_inl.h" "$OUTZ.src/hal/ambz2/"
for call in 'ESP.flashEraseSector(1)' 'hal_flash_sector_erase(0, 0)' 'fdb_kv_set(0, 0, 0)' 'lt_flash_write(0, 0, 4)'; do
  printf 'void f() { %s; }\n' "$call" > "$OUTZ.src/bad.cpp"
  if python3 -B "$S/hal/ambz2/guard.py" "$OUTZ.src" 2> /dev/null; then echo "FAIL: the flash guard let $call through"; exit 1; fi
done
rm -rf "$OUTZ.src"

# Every discovery template the tests above built.
python3 -B "$D/check_templates.py" "$MSB_TPL_DUMP"
