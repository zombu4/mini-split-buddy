// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// eboot_command.h stub for the host-side tests: the struct and the three functions of the core
// (cores/esp8266/eboot_command.h:19-30), with a variable in place of RTC memory. Read and clear behave as in
// core_esp8266_eboot_command.cpp:35-68; the CRC is replaced by a mark, which is all the callers can observe.
#pragma once
#include <cstdint>
#include <cstring>

enum action_t { ACTION_COPY_RAW = 0x00000001, ACTION_LOAD_APP = 0xffffffff };

struct eboot_command {
  uint32_t magic;
  enum action_t action;
  uint32_t args[29];
  uint32_t crc32;
};

inline eboot_command fakeRtcCommand{};

inline int eboot_command_read(struct eboot_command *cmd) {
  memcpy(cmd, &fakeRtcCommand, sizeof(*cmd));
  return (cmd->magic & 0xfffff000) == 0xeb001000 && cmd->crc32 == 1 ? 0 : 1;
}
inline void eboot_command_write(struct eboot_command *cmd) {
  cmd->magic = 0xeb001000;
  cmd->crc32 = 1;
  memcpy(&fakeRtcCommand, cmd, sizeof(*cmd));
}
inline void eboot_command_clear() {
  fakeRtcCommand.magic = 0;
  fakeRtcCommand.crc32 = 0;
}
