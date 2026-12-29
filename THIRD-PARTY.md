# Third-party components

A firmware image built from this project also contains code written by others. Each part stays under its own license.
The files in `licenses/` are copies of the license files, or of the notice at the head of a source file, taken from the
packages the build uses: `framework-arduinoespressif8266` 3.30102.0 and `toolchain-xtensa` 2.100300.220621 (PlatformIO)
and `PubSubClient` 2.8 (`platformio.ini`). Paths below are relative to the framework package unless said otherwise.

Everything up to the last section is about the ESP8266 images. The RTL8720CF image is built from other packages:
see [RTL8720CF images](#rtl8720cf-images-libretiny).

The list follows what the build script compiles or hands to the linker (`tools/platformio-build.py`) and what the
sources include. Which object files end up in a particular image depends on the build.

The core and SoftwareSerial are under the LGPL 2.1. What a binary release attaches for them is listed under
[Releases in README.md](README.md#releases); what a recipient of an image may do is in [LICENSE](LICENSE), term 6.

## ESP8266 Arduino core

`cores/esp8266`, `variants`, and the libraries `ESP8266WiFi`, `ESP8266WebServer`, `ESP8266mDNS`, `ArduinoOTA` and
`Ticker`. The package declares `LGPL-2.1-or-later` (`package.json`); its `LICENSE` file is the LGPL 2.1:
[licenses/LGPL-2.1.txt](licenses/LGPL-2.1.txt). Single files carry their own notices, some of them other licenses
(below); some carry none.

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
| Watchdog dump, IRAM helpers | `cores/esp8266/hwdt_app_entry.cpp`, `mmu_iram.cpp`, `mmu_iram.h` | Apache 2.0; Copyright 2020 Michael Hightower. The package holds no copy of the Apache license text; the notice points to <http://www.apache.org/licenses/LICENSE-2.0> | [notice](licenses/hwdt_app_entry.cpp-notice.txt) |
| umm_malloc | `cores/esp8266/umm_malloc` | MIT; Copyright (c) 2015 Ralph Hempel | [license](licenses/umm_malloc.txt) |
| dbglog | `cores/esp8266/umm_malloc/dbglog` | MIT; Copyright (c) 2016 Ralph Hempel | [license](licenses/dbglog.txt) |
| SPIFFS | `cores/esp8266/spiffs` | MIT; Copyright (c) 2013-2017 Peter Andersson | [license](licenses/spiffs.txt) |
| libb64 | `cores/esp8266/libb64` | public domain dedication | [license](licenses/libb64.txt) |
| eboot boot loader (part of the image) | `bootloaders/eboot` | 3-clause BSD; Copyright (c) 2015 Ivan Grokhotkov | [license](licenses/eboot.txt) |
| uzlib (used by eboot) | `tools/sdk/uzlib` | Zlib license; Copyright (c) 2003 Joergen Ibsen, 1997-2014 Simon Tatham, 2014-2020 Paul Sokolovsky | [license](licenses/uzlib.txt) |
| BearSSL | `tools/sdk/ssl/bearssl`, `libbearssl.a` | MIT; Copyright (c) 2016 Thomas Pornin | [license](licenses/BearSSL.txt) |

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

## RTL8720CF images (LibreTiny)

A binary built with LibreTiny for the RTL8720CF (`[env:rtl8720cf]` in `platformio.ini`) carries the notices of this
section. None of the ESP8266 sections above applies to it, except PubSubClient. The list follows the archives in the
link map of the build.

### LibreTiny

Platform `libretiny` 1.14.0, <https://github.com/libretiny-eu/libretiny>. MIT License, Copyright (c) 2022 Kuba
Szczodrzyński. Also from the same project: `library-uf2ota` 5.0.0 (the package holds no license file).

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

### Realtek AmebaZ2 SDK

Package `framework-realtek-ambz2` v2022.11.17, bundled by LibreTiny: sources and prebuilt libraries (among them
`lib_wlan.a`, `lib_soc_is.a`, `lib_wps.a`). The package's `Realtek_Disclaimer-2019.pdf`, (c) Realtek 2019, says of
Realtek's "reference designs" (it names software and development kits among what it covers):

- Customers may use, copy and modify them only in connection with the development of end products that include
  Realtek's products. No other license is granted.
- They are provided "as is" and with all faults, without warranties, and Realtek is not liable for damages from their
  use.
- They may not be used in life-critical medical equipment without a special signed contract.

The document does not mention redistribution of the prebuilt libraries or of binaries that contain them. Single source
files in the package may carry their own notices.

### BearSSL

`third_party/bearssl`: the files of BearSSL (<https://www.bearssl.org>, commit
`7bea48e5e850ab4cafbe68d3765cdaba13a86d6f`) that a TLS 1.2 client and an ECDSA P-256 verification link, unchanged.
MIT License, Copyright (c) 2016 Thomas Pornin; [license](licenses/BearSSL.txt), also in
`third_party/bearssl/LICENSE.txt`.

`src/hal/esp8266/p256_verify.c` (the signed ESP8266 build): BearSSL's `ec_p256_m31.c` from the core package's sources,
as far as signature verification needs it, its tables moved to flash. The same MIT License; the notice is in the file.

### Other parts in the image

| Part | License as stated in the package | Copyright |
|---|---|---|
| LibreTiny Arduino libraries taken from the ESP32 core, among them `WebServer`, `FS`, `IPv6Address` | LGPL 2.1 or later (file headers), [text](licenses/LGPL-2.1.txt) | see the file headers, for example (c) 2014 Ivan Grokhotkov |
| `framework-arduino-api` 2022.08.24 (`String`, `Print`, `Stream`, `IPAddress`) | LGPL 2.1 or later (file headers), [text](licenses/LGPL-2.1.txt) | (c) 2014 Arduino |
| lwIP 2.1.3 (`library-lwip`), with its mDNS responder and SNTP | BSD (`COPYING`), [text](licenses/lwIP-2.1.3-COPYING.txt) | (c) 2001, 2002 Swedish Institute of Computer Science, and the file headers |
| FreeRTOS kernel 10.0.1 (`library-freertos`, `library-freertos-port`) | MIT (file headers), [text](licenses/FreeRTOS-10.0.1.txt) | (C) 2017 Amazon.com, Inc. or its affiliates |
| FlashDB 1.2.0 (`library-flashdb`; its flash abstraction layer) | Apache 2.0 (`LICENSE`), [text](licenses/FlashDB-Apache-2.0.txt) | see the package |
| printf 6.1.0 (`library-printf`) | MIT (`LICENSE`), [text](licenses/printf-MIT.txt) | (c) 2014 Marco Paland, (c) 2021 Eyal Rozenberg |
| PubSubClient 2.8 | MIT, [text](licenses/PubSubClient-MIT.txt) | (c) 2008-2020 Nicholas O'Leary |
| `libc` (newlib nano), `libm`, `libgcc`, `libnosys` | newlib: [COPYING.NEWLIB](licenses/newlib-COPYING.NEWLIB.txt); libgcc: GPL 3 with the GCC Runtime Library Exception, [exception](licenses/libgcc-COPYING.RUNTIME.txt), [GPL 3](licenses/libgcc-COPYING3.txt) (from `toolchain-gccarmnoneeabi` 1.100301.220327, `distro-info/licenses`) | see the toolchain |

RTL8720CF images are published as release files on this reading of Realtek's terms: the image is used only in end
products that include Realtek's product, the dongle's own RTL8720CF. The license texts of every part above are in
`licenses/` and in each release's `licenses.zip`. What a recipient of an image may do with the LGPL parts is in
[LICENSE](LICENSE), term 6, as for the ESP8266 images.
