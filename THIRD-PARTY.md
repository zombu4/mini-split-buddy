# Third-party components

A firmware image built from this project also contains code written by others. Each part stays under its own license.
The files in `licenses/` are copies of the license files, or of the notice at the head of a source file, taken from the
packages the build uses: `framework-arduinoespressif8266` 3.30102.0 and `toolchain-xtensa` 2.100300.220621 (PlatformIO)
and `PubSubClient` 2.8 (`platformio.ini`). Paths below are relative to the framework package unless said otherwise.

The list follows what the build script compiles or hands to the linker (`tools/platformio-build.py`) and what the
sources include. Which object files end up in a particular image depends on the build.

The build also uses the Python package `zopfli` (pinned in `tools/requirements.txt`; the installed package states
`License: Apache-2.0`) to compress the images and the web pages. It is a build tool: no image holds any of its code.

The core and SoftwareSerial are under the LGPL 2.1. What a binary release attaches for them is listed under
[Releases in docs/updates.md](docs/updates.md#releases); what a recipient of an image may do is in [LICENSE](LICENSE), term 6.

## ESP8266 Arduino core

`cores/esp8266`, `variants`, and the libraries `ESP8266WiFi`, `ESP8266WebServer`, `ESP8266mDNS`, `ArduinoOTA` and
`Ticker`. The package declares `LGPL-2.1-or-later` (`package.json`); its `LICENSE` file is the LGPL 2.1:
[licenses/LGPL-2.1.txt](licenses/LGPL-2.1.txt). Single files carry their own notices, some of them other licenses
(below); some carry none.

`ESP8266WebServer` is not taken from the package: it is built from [lib/MsbWebServer](lib/MsbWebServer), a copy of that
library changed by the Mini Split Buddy authors on 2026-12-29 (each changed file says so under its header). The copy,
its changes and the files added to it are under the LGPL 2.1 or any later version,
[licenses/LGPL-2.1.txt](licenses/LGPL-2.1.txt). `lib/` is not under [LICENSE](LICENSE).

Copyright lines found in those sources:

- Copyright (c) 2005-2013 Arduino Team; Copyright (c) 2011-2014 Arduino LLC; Copyright (c) 2011-2014 Arduino;
  Copyright (c) 2014 Arduino
- Copyright (c) 2004-06, 2009-10, 2010 Hernando Barragan
- Copyright (c) 2005-2006, 2007, 2008, 2010 David A. Mellis
- Copyright (c) 2006 Nicholas Zambetti
- Copyright (c) 2008 Bjoern Hartmann
- Copyright (c) 2011 Adrian McEwen
- Copyright 2011, Paul Stoffregen
- Copyright (c) 2014, 2015, 2015-2016, 2016, 2018 Ivan Grokhotkov
- Copyright (c) 2015, and "Original Copyright (c) 2015", Hristo Gochkov
- Copyright (c) 2015, 2015-2020 Markus Sattler
- Copyright (c) 2015 Peter Dobler
- Original Copyright (c) 2016 Ben Pirt
- Copyright (c) 2016 Espressif
- Copyright (c) 2016 Thomas Pornin
- Copyright (c) 2017, 2018, 2020 Earle F. Philhower, III
- Copyright (c) 2018 Daniel Salazar
- Copyright (c) 2018, 2019, 2020, 2021 David Gauchard
- (c) 2018, LaborEtArs
- Copyright (C) 2019 Anders Löfgren
- Copyright (c) 2019 Herman Reintke
- Copyright (c) 2019 Mike Nix
- Copyright (c) 2020 Dirk O. Kaar
- Copyright (c) 2020 Juraj Andrassy
- Copyright (c) 2020, 2020-2022 esp8266 arduino; Copyright (c) 2020 esp8266/Arduino community
- Copyright 2020 Michael Hightower / M Hightower
- Copyright (c) 2021 Timo Wischer

### Files with other notices

| Part | Files | License and copyright as the files state them | Copy |
|---|---|---|---|
| MIT header of core files | for example `libraries/ESP8266mDNS/src/LEAmDNS.cpp` | MIT | [LEAmDNS.cpp header](licenses/core-MIT-header-LEAmDNS.cpp.txt) |
| Xtensa frames and exception handler | `cores/esp8266/exc-c-wrapper-handler.S`, `xtruntime-frames.h` | MIT; Copyright (c) 2002-2004, 2006-2007, 2010 and 2002-2012 Tensilica Inc. | [notice](licenses/Tensilica-notice.txt) |
| TWI definitions | `cores/esp8266/twi_util.h` | BSD; Copyright (c) 2002 Marek Michalkiewicz, 2005, 2007 Joerg Wunsch | [notice](licenses/twi_util.h-notice.txt) |
| AES key unwrap | `cores/esp8266/aes_unwrap.cpp` | GPL version 2, or alternatively BSD; Copyright (c) 2003-2007 Jouni Malinen | [notice](licenses/aes_unwrap.cpp-notice.txt) |
| Watchdog dump, IRAM helpers | `cores/esp8266/hwdt_app_entry.cpp`, `mmu_iram.cpp`, `mmu_iram.h` | Apache 2.0; Copyright 2020 Michael Hightower. The package holds no copy of the Apache license text; the notice points to <http://www.apache.org/licenses/LICENSE-2.0> | [notice](licenses/hwdt_app_entry.cpp-notice.txt), [license](licenses/Apache-2.0.txt) |
| umm_malloc | `cores/esp8266/umm_malloc` | MIT; Copyright (c) 2015 Ralph Hempel | [license](licenses/umm_malloc.txt) |
| dbglog | `cores/esp8266/umm_malloc/dbglog` | MIT; Copyright (c) 2016 Ralph Hempel | [license](licenses/dbglog.txt) |
| SPIFFS | `cores/esp8266/spiffs` | MIT; Copyright (c) 2013-2017 Peter Andersson | [license](licenses/spiffs.txt) |
| libb64 | `cores/esp8266/libb64` | public domain dedication | [license](licenses/libb64.txt) |
| eboot boot loader (part of the image) | `bootloaders/eboot` | 3-clause BSD; Copyright (c) 2015 Ivan Grokhotkov | [license](licenses/eboot.txt) |
| uzlib (used by eboot) | `tools/sdk/uzlib` | Zlib license; Copyright (c) 2003 Joergen Ibsen, 1997-2014 Simon Tatham, 2014-2020 Paul Sokolovsky | [license](licenses/uzlib.txt) |
| BearSSL | `tools/sdk/ssl/bearssl`, `libbearssl.a` | MIT; Copyright (c) 2016 Thomas Pornin | [license](licenses/BearSSL.txt) |

`src/hal/esp8266/p256_verify.c` (the signed ESP8266 build) is BearSSL's `ec_p256_m31.c` from the core package's sources,
as far as signature verification needs it, its tables moved to flash. The same MIT License; the notice is in the file.

`third_party/bearssl` holds the files of BearSSL (<https://www.bearssl.org>, commit
`7bea48e5e850ab4cafbe68d3765cdaba13a86d6f`) that a TLS 1.2 client and an ECDSA P-256 verification link, unchanged; its
license is in `third_party/bearssl/LICENSE.txt`. The host tests use it; no image holds it.

## SoftwareSerial (EspSoftwareSerial 8.0.1)

`libraries/SoftwareSerial`, used by `src/hal/esp8266/acuart.cpp`. License: LGPL 2.1 or any later version (the source file headers;
`library.json` says `LGPL-2.1+`). Its `LICENSE` file is the same text as the core's:
[licenses/LGPL-2.1.txt](licenses/LGPL-2.1.txt).

- Copyright (c) 2015-2016 Peter Lerup. All rights reserved.
- Copyright (c) 2018-2019 Dirk O. Kaar. All rights reserved.
- Copyright (c) 2019, 2019-2020 Dirk O. Kaar (`src/circular_queue`)

## PubSubClient 2.8

Library dependency (`platformio.ini`), used by `src/mqtt.cpp`. MIT; Copyright (c) 2008-2020 Nicholas O'Leary:
[licenses/PubSubClient-MIT.txt](licenses/PubSubClient-MIT.txt).

## Espressif NONOS SDK

Headers in `tools/sdk/include` and the prebuilt libraries in `tools/sdk/lib` (the build script's default is
`NONOSDK22x_190703`). `tools/sdk/License` is the "ESPRESSIF MIT License", Copyright (c) 2015 Espressif Systems
(Shanghai) Pte Ltd, which grants use on the Espressif ESP8266 only:
[licenses/Espressif-SDK.txt](licenses/Espressif-SDK.txt). The library folder holds no license file of its own.

## lwIP and its glue layer

`tools/sdk/lwip2/include` and the prebuilt `liblwip2` library. No license file is in `tools/sdk/lwip2`; the terms are
in the headers. Copies: [the notice of lwip/tcp.h](licenses/lwIP-tcp.h-notice.txt) and
[the notice of glue.h](licenses/lwIP-glue.h-notice.txt) (author: d. gauchard). Other headers carry their own notices.

Copyright lines found in those headers: Carnegie Mellon University (1984-2000); Regents of the University of California
(1989); Swedish Institute of Computer Science (2001-2004, 2018); Axon Digital Design B.V. (2001-2004); Leon Woestenberg
(2001-2004); CITEL Technologies Ltd. (2002); Adam Dunkels (2002-2003); Marc Boucher, Services Informatiques (MBSI) inc.
(2003); Global Election Systems Inc. (1997); Dominik Spies (2007); Frédéric Bernon and Simon Goldschmidt (2007-2009);
Inico Technologies Ltd. (2010); Verisure Innovation AB (2015); NeoCat (2016-2019); Dirk Ziegelmeier (2017); Joel
Cunningham, Garmin International, Inc. (2017); The MINIX 3 Project (2017); Simon Goldschmidt (2017, 2018).

## Compiler runtime libraries

The build links `libstdc++`, `libm`, `libc` and `libgcc` from `toolchain-xtensa`. Its `package.json` declares
`GPL-2.0-or-later`, and no license file was found in the package. The C++ headers state GPL version 3 or later with the
GCC Runtime Library Exception 3.1; one such notice: [licenses/libstdc++-new-notice.txt](licenses/libstdc++-new-notice.txt).

Copies of the runtime libraries' license files: [COPYING.NEWLIB](licenses/newlib-COPYING.NEWLIB.txt), and for libgcc the
[GCC Runtime Library Exception](licenses/libgcc-COPYING.RUNTIME.txt) and [GPL 3](licenses/libgcc-COPYING3.txt). These
copies came from `toolchain-gccarmnoneeabi` 1.100301.220327 (`distro-info/licenses`); the newlib text was not checked
against the newlib of the Xtensa toolchain.
