#!/bin/sh
# Compares the documents of the web server (GET /api/state, /api/v1/*, the event stream, /api/config, /api/v1/settings,
# the frame log and the answers of the POSTs, the settings refusals among them; compare_docs.cpp) as a git revision and
# the working tree give them. Each side is built from its own src/ and web/; only the test files and stubs are the
# working tree's. For a change that is meant to leave the documents as they are. The regular 1 MB build is compared.
# Use: sh test/native/state_compare.sh <revision>; exit 0 = no difference.
set -e
D=$(cd "$(dirname "$0")" && pwd)
ROOT="$D/../.."
REV=${1:?revision}
T=$(mktemp -d "${TMPDIR:-/tmp}/msb_state_cmp.XXXXXX")
mkdir "$T/old" "$T/new"
git -C "$ROOT" archive -o "$T/old.tar" "$REV" src web tools
tar -xf "$T/old.tar" -C "$T/old"
cp -R "$ROOT/src" "$ROOT/web" "$ROOT/tools" "$T/new/"
for side in old new; do
  S="$T/$side/src"
  python3 -B -c 'import importlib.util, sys
spec = importlib.util.spec_from_file_location("web_embed", sys.argv[1] + "/tools/web_embed.py")
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)
open(sys.argv[1] + "/web_assets.h", "w").write(m.generate(sys.argv[1] + "/web")[0])' "$T/$side"
  # BUILD_ID and FW_VERSION fixed, so that only the sources can differ. src/hal/esp8266 is absent before the HAL.
  c++ -std=c++17 -w -DNO_SITE_SECRETS -DTCP_MSS=536 -DFW_VERSION=\"2.0.0\" -DBUILD_ID=\"compare\" \
    -I"$D/stub" -I"$T/$side" -I"$S" -I"$S/hal/esp8266" "$D/compare_docs.cpp" "$S/web.cpp" "$S/apiv1.cpp" \
    "$S/api_core.cpp" "$S/settings.cpp" "$S/config.cpp" "$S/tzrule.cpp" "$S/autoname.cpp" "$S/cleansched.cpp" \
    -o "$T/$side/dump"
  "$T/$side/dump" > "$T/$side.txt"
done
if cmp "$T/old.txt" "$T/new.txt"; then
  echo "web documents: no difference from $REV: $(grep -c '^-> ' "$T/new.txt") answers and the event stream," \
    "$(wc -c < "$T/new.txt" | tr -d ' ') bytes"
  rm -r "$T"
else
  echo "web documents differ: $T/old.txt $T/new.txt"
  exit 1
fi
