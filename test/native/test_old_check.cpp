// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The image check of an earlier release (compiled by run.sh from that release's sources) has to take a file of today:
// a signed 4 MB file at a dongle from before the signed updates, which installs the first signed release with it. The
// published 1 MB build of v2.0.0 has to refuse a 4 MB file: run.sh expects the exit code 1 there.
// Use: test_old_check <gzip file> <chip size> <staging start>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "imagecheck.h"

uint32_t fake_ms = 0;
EspStub ESP;  // the flash reads of imagecheck.cpp, not called here

int main(int argc, char **argv) {
  if (argc != 4) return 2;
  const uint32_t chip = strtoul(argv[2], nullptr, 0), staging = strtoul(argv[3], nullptr, 0);
  std::vector<uint8_t> file;
  if (FILE *f = fopen(argv[1], "rb")) {
    for (int c; (c = fgetc(f)) != EOF;) file.push_back(static_cast<uint8_t>(c));
    fclose(f);
  }
  ImageCheck check;
  check.begin();
  const char *why = imageHeaderError(file.data(), file.size(), chip, 2);
  for (size_t at = 0; at < file.size(); at += 2048)
    check.add(&file[at], file.size() - at < 2048 ? file.size() - at : 2048);
  if (!why) why = check.finish(staging);
  printf("%s in the earlier release's check: %s\n", argv[1], why ? why : "accepted");
  return why ? 1 : 0;
}
