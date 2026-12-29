# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# For the host tests: signs the built UF2 of env rtl8720cf_testkeys with the TEST release key as release 2.4.1, a
# number above the one the tests run as. Use: sign_built.py <firmware.uf2> <signed.uf2>
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
sys.dont_write_bytecode = True
import relsign  # noqa: E402

with open(sys.argv[1], "rb") as source:
    data = source.read()
image = relsign.uf2_image(data, relsign.TARGET_RTL)
# What tools/sign_release.py reads from the built file, on a real one: one version behind the guard's mark.
print("sign_built: the built image is version %s" % relsign.mark_version(image, relsign.RTL_MARK))
head = relsign.statement_head(relsign.TARGET_RTL, relsign.version_number("2.4.1"), len(image),
                              relsign.rtl_digest(image))
statement = relsign.sign(head, os.path.join(HERE, "test_keys", "TEST-ONLY-release.pem"))
with open(sys.argv[2], "wb") as out:
    out.write(relsign.uf2_attach(data, statement))
