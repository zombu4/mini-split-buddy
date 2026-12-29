// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// sys.cpp - the size of the running image, from the section boundaries of the linker script
// (cores/realtek-ambz2/misc/rtl8710c_ram.ld): the sections that the image carries in flash.
#include <cstdint>

extern "C" {
extern const char __data_start__[], __data_end__[];
extern const char __ram_code_text_start__[], __ram_code_text_end__[];
extern const char __ram_code_rodata_start__[], __ram_code_rodata_end__[];
extern const char __xip_code_text_start__[], __xip_code_text_end__[];
extern const char __xip_code_rodata_start__[], __xip_code_rodata_end__[];
}

namespace hal::sys {
uint32_t imageBytes() {
  return (__data_end__ - __data_start__) + (__ram_code_text_end__ - __ram_code_text_start__) +
         (__ram_code_rodata_end__ - __ram_code_rodata_start__) + (__xip_code_text_end__ - __xip_code_text_start__) +
         (__xip_code_rodata_end__ - __xip_code_rodata_start__);
}
}
