// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// version.h - the copyright and library notice strings that are compiled into the firmware. The version number
// (FW_VERSION) comes from platformio.ini, the build id (BUILD_ID) from tools/build_id.py.
#pragma once

// Shown by GET /api/v1/info and on the update page, so the linker keeps it in the image.
#define FW_COPYRIGHT                                                        \
  "Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. " \
  "Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE)."

// The notice for the libraries in the image, shown wherever FW_COPYRIGHT is (LGPL 2.1 section 6,
// licenses/LGPL-2.1.txt:278-283: notice of use, the library's copyright notice, where the license copy is).
// Copyright lines: the core's cores/esp8266/Arduino.h:3 and THIRD-PARTY.md. Plain text for both HTML and JSON:
// keep it free of double quotes, backslashes, < and &. Put it in flash with F() or PSTR().
#define FW_LIBRARY_NOTICE                                                                                   \
  "This firmware uses the ESP8266 Arduino core and EspSoftwareSerial, both covered by the GNU Lesser "     \
  "General Public License 2.1, and PubSubClient (MIT License). Core: Copyright (c) 2005-2013 Arduino "     \
  "Team and other authors. EspSoftwareSerial: Copyright (c) 2015-2016 Peter Lerup, 2018-2020 Dirk O. "     \
  "Kaar. PubSubClient: Copyright (c) 2008-2020 Nicholas O'Leary. License texts: THIRD-PARTY.md and "       \
  "licenses/LGPL-2.1.txt, in the project's source repository and attached to each binary release."
