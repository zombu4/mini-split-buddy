// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The image check of a release before the signed updates (compiled by run.sh from that release's sources) has to
// take a signed file: a dongle that runs it installs the first signed release. Use: test_old_check <signed 4 MB gzip>
#include <cstdio>
#include <vector>
#include "imagecheck.h"

uint32_t fake_ms = 0;
EspStub ESP;  // the flash reads of imagecheck.cpp, not called here

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  std::vector<uint8_t> file;
  if (FILE *f = fopen(argv[1], "rb")) {
    for (int c; (c = fgetc(f)) != EOF;) file.push_back(static_cast<uint8_t>(c));
    fclose(f);
  }
  ImageCheck check;
  check.begin();
  const char *why = imageHeaderError(file.data(), file.size(), 0x400000, 2);
  for (size_t at = 0; at < file.size(); at += 2048)
    check.add(&file[at], file.size() - at < 2048 ? file.size() - at : 2048);
  if (!why) why = check.finish(0xEB000);
  printf("signed file in the earlier release's check: %s\n", why ? why : "accepted");
  return why ? 1 : 0;
}
