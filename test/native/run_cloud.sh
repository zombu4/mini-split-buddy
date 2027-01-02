#!/bin/sh
# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Host-side tests of the cloud link. Use: run_cloud.sh [id|tls|prefs|enrol|link]; without an argument all of them.
# run.sh calls it at its end and hands over its BearSSL library in MSB_BEARSSL.
#   id     src/cloud_id.cpp and the pinned key in a BearSSL handshake
#   tls    src/cloudtls_engine.c with p256_verify.c: the pinned key, against openssl s_server on 127.0.0.1
#   prefs  src/cloudprefs.cpp, the two bits of src/onlineprefs.cpp, the factory reset of src/boot.cpp
#   enrol  src/cloud_enrol.cpp
#   link   src/cloud.cpp with a fake transport and clock, and the command of src/apiv1.cpp
set -e
D=$(cd "$(dirname "$0")" && pwd)
S="$D/../../src"
P="$S/proto"
BINC="-I$D/../../third_party/bearssl/inc"
want=${1:-all}
T=${TMPDIR:-/tmp}

LIB=${MSB_BEARSSL:-}
if [ -z "$LIB" ]; then
  B="$T/msb_bearssl_cloud"
  rm -rf "$B"
  mkdir -p "$B"
  for f in "$D"/../../third_party/bearssl/src/*/*.c; do
    cc -O1 -w $BINC -I"$D/../../third_party/bearssl/src" -c "$f" -o "$B/$(basename "$f" .c).o"
  done
  ar rcs "$B/libbearssl.a" "$B"/*.o
  LIB="$B/libbearssl.a"
fi
FLAGS="-std=c++17 -Wall -Wno-unused-function -DNO_SITE_SECRETS -DMSB_TEST_KEYS"

if [ "$want" = all ] || [ "$want" = id ] || [ "$want" = tls ]; then
  # The handshake against the pinned key needs a TLS server, a PEM reader and the known-key check, which the part of
  # BearSSL in third_party does not hold: the whole library comes from the core the builds are made with.
  CORE="${PLATFORMIO_CORE_DIR:-$HOME/.platformio}/packages/framework-arduinoespressif8266"
  F="$CORE/tools/sdk/ssl/bearssl"
  if [ ! -f "$F/src/ssl/ssl_client_full.c" ]; then
    echo "FAIL: no BearSSL sources at $F (pio pkg install -e esp8266_4m)"
    exit 1
  fi
  B="$T/msb_bearssl_full"
  rm -rf "$B"
  mkdir -p "$B/inc"
  for f in "$F"/src/*.c "$F"/src/*/*.c; do
    [ -f "$f" ] || continue
    cc -O1 -w -I"$F/inc" -I"$F/src" -c "$f" -o "$B/$(basename "$f" .c).o"
  done
  ar rcs "$B/libbearssl.a" "$B"/*.o
  ln -s "$F/inc" "$B/inc/bearssl"  # the ESP8266 core's <bearssl/...> path
fi

if [ "$want" = all ] || [ "$want" = id ]; then
  OUT="$T/msb_cloud_id_test"
  c++ $FLAGS -DTEST_KEY_DIR=\"$D/test_keys\" -I"$F/inc" -I"$D" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" \
    "$D/test_cloud_id.cpp" "$S/cloud_id.cpp" "$B/libbearssl.a" -o "$OUT"
  "$OUT"
fi

if [ "$want" = all ] || [ "$want" = tls ]; then
  OUT="$T/msb_cloudtls_test"
  cc -O1 -Wall -Wno-strict-aliasing -I"$B/inc" -I"$F/inc" -I"$S/hal/esp8266" -c "$S/hal/esp8266/p256_verify.c" \
    -o "$OUT.p256.o"
  cc -O1 -Wall -I"$B/inc" -I"$F/inc" -c "$S/cloudtls_engine.c" -o "$OUT.engine.o"
  c++ -std=c++17 -Wall -I"$B/inc" -I"$F/inc" -I"$S" -I"$S/hal/esp8266" "$D/test_cloudtls.cpp" "$OUT.engine.o" \
    "$OUT.p256.o" "$B/libbearssl.a" -o "$OUT"
  "$OUT"
fi

if [ "$want" = all ] || [ "$want" = prefs ]; then
  OUT="$T/msb_cloudprefs_test"
  c++ $FLAGS -I"$D" -I"$D/stub_signing" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_cloudprefs.cpp" \
    "$S/cloudprefs.cpp" "$S/onlineprefs.cpp" "$S/boot.cpp" "$S/signing.cpp" "$S/vault.cpp" "$S/config.cpp" \
    "$S/tzrule.cpp" "$S/autoname.cpp" -o "$OUT"
  "$OUT"
fi

if [ "$want" = all ] || [ "$want" = enrol ]; then
  OUT="$T/msb_cloud_enrol_test"
  c++ $FLAGS $BINC -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_cloud_enrol.cpp" "$S/cloud_enrol.cpp" \
    "$S/cloud_id.cpp" "$S/api_core.cpp" "$LIB" -o "$OUT"
  "$OUT"
fi

if [ "$want" = all ] || [ "$want" = link ]; then
  # The command as apiv1.cpp applies it: its commands section, the failure watch and apiCapabilities / apiRunCommand.
  INC="$T/msb_cloud_inc"
  mkdir -p "$INC"
  awk '/^void observeFailures\(\) \{/{f=1} f{print} /^}/{f=0}' "$S/apiv1.cpp" > "$INC/msb_command.inc"
  awk '/^\/\/ -+ handlers/{f=0} /^\/\/ -+ commands/{f=1} f{print}' "$S/apiv1.cpp" >> "$INC/msb_command.inc"
  awk '/^std::string apiCapabilities\(\) \{|^int apiRunCommand\(/{f=1} f{print} /^}/{f=0}' "$S/apiv1.cpp" \
    > "$INC/msb_run.inc"
  OUT="$T/msb_cloud_test"
  c++ $FLAGS -Wno-unused-variable -DFW_VERSION=\"2.5.0-rc2\" $BINC -I"$INC" -I"$D" -I"$D/stub_cloud" \
    -I"$D/stub_signing" -I"$D/stub" -I"$S" -I"$S/hal/esp8266" "$D/test_cloud.cpp" "$S/cloud.cpp" "$S/cloud_enrol.cpp" \
    "$S/cloud_id.cpp" "$S/cloudprefs.cpp" "$S/onlineprefs.cpp" "$S/vault.cpp" "$S/config.cpp" "$S/tzrule.cpp" \
    "$S/autoname.cpp" "$S/api_core.cpp" "$LIB" -o "$OUT"
  "$OUT"
fi
