# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# For the host tests: signs a .bin.gz of tools/gzip_fw.py with the TEST release key as release 2.4.1, and checks that
# it still inflates to the same image. Use: sign_gz.py <built.bin.gz> <signed.bin.gz>
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
sys.dont_write_bytecode = True
import relsign  # noqa: E402

with open(sys.argv[1], "rb") as source:
    built = source.read()
relsign.esp_check_built(built)
head = relsign.statement_head(relsign.TARGET_ESP4M, relsign.version_number("2.4.1"), len(built),
                              relsign.esp_digest(built))
signed = relsign.esp_attach(built, relsign.sign(head, os.path.join(HERE, "test_keys", "TEST-ONLY-release.pem")))
if relsign.esp_image(signed) != relsign.esp_image(built):
    sys.exit("the signed file does not inflate to the built image")
with open(sys.argv[2], "wb") as out:
    out.write(signed)
