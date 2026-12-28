#!/bin/sh
# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Host-side tests with stubs: src/acaux.cpp and src/proto/proto_aux.cpp against captured / README frames,
# src/tzrule.cpp (time zone rules), src/config.cpp (defaults, save / load, migration), src/settings.cpp (/api/config values, the settings description,
# raw frame request), the pages of web/ as tools/web_embed.py packs them and the update room guard of
# tools/gzip_fw.py (needs python3), web/settings.js and web/common.js against a stub page (needs node),
# src/proto/registry.cpp (module lookup and switching),
# src/proto/midea_frame.cpp and src/proto/proto_midea.cpp (Midea frames and link driver),
# src/proto/haier_frame.cpp and src/proto/proto_haier.cpp (Haier frames and link driver),
# src/proto/tcl_frame.cpp and src/proto/proto_tcl.cpp (TCL frames and link driver),
# src/protodetect.cpp and src/bridge.cpp (protocol detection and the TCP bridge with all four modules),
# src/api_core.cpp (v1 API state document, command parsing, discovery),
# src/cleansched.cpp (weekly self clean),
# src/imagecheck.cpp (update images, with images written by tools/gzip_fw.py; needs python3).
set -e
D=$(cd "$(dirname "$0")" && pwd)
OUT=${TMPDIR:-/tmp}/msb_aux_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" "$D/test_aux.cpp" "$D/../../src/acaux.cpp" "$D/../../src/proto/proto_aux.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_tzrule_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" "$D/test_tzrule.cpp" "$D/../../src/tzrule.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_config_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" "$D/test_config.cpp" "$D/../../src/config.cpp" "$D/../../src/tzrule.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_settings_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" "$D/test_settings.cpp" "$D/../../src/settings.cpp" "$D/../../src/config.cpp" "$D/../../src/api_core.cpp" "$D/../../src/tzrule.cpp" -o "$OUT"
"$OUT" "$OUT.json" "$OUT.config.json"
python3 -B "$D/check_web.py" "$OUT.json" "$OUT.config.json"
node "$D/check_settings_page.js" "$OUT.json"

OUT=${TMPDIR:-/tmp}/msb_registry_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" "$D/test_registry.cpp" "$D/../../src/proto/registry.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_midea_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" "$D/test_midea.cpp" "$D/../../src/proto/midea_frame.cpp" "$D/../../src/proto/proto_midea.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_haier_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" "$D/test_haier.cpp" "$D/../../src/proto/haier_frame.cpp" "$D/../../src/proto/proto_haier.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_tcl_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" "$D/test_tcl.cpp" "$D/../../src/proto/tcl_frame.cpp" "$D/../../src/proto/proto_tcl.cpp" "$D/../../src/acaux.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_detect_test
P="$D/../../src/proto"
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" "$D/test_detect.cpp" "$D/../../src/protodetect.cpp" "$D/../../src/bridge.cpp" "$D/../../src/acaux.cpp" "$P/registry.cpp" "$P/proto_aux.cpp" "$P/midea_frame.cpp" "$P/proto_midea.cpp" "$P/haier_frame.cpp" "$P/proto_haier.cpp" "$P/tcl_frame.cpp" "$P/proto_tcl.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_api_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" "$D/test_api.cpp" "$D/../../src/api_core.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_cleansched_test
c++ -std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -I"$D/stub" -I"$D/../../src" "$D/test_cleansched.cpp" "$D/../../src/cleansched.cpp" "$D/../../src/config.cpp" "$D/../../src/tzrule.cpp" -o "$OUT"
"$OUT"

OUT=${TMPDIR:-/tmp}/msb_imagecheck_test
c++ -std=c++17 -Wall -Wno-unused-function -I"$D/stub" -I"$D/../../src" "$D/test_imagecheck.cpp" "$D/../../src/imagecheck.cpp" -o "$OUT"
python3 -B "$D/make_images.py" "$OUT.bin" "$OUT.bin.gz"
"$OUT" "$OUT.bin" "$OUT.bin.gz"
