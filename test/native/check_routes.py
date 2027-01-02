# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# Every POST route of src/web.cpp and src/apiv1.cpp passes a login and address check before anything else: the checks
# themselves and some of the handlers are tested in C++ (test_web_update.cpp, test_signing.cpp); this reads the sources
# so that a new or changed route cannot go past them. Use: check_routes.py <src directory>
import os
import re
import sys

# The first statement of a handler. /update has its own checks (originAllowed, hostAllowed, login) on the upload and on
# the answer.
GUARDS = (r"if \(!authOk\(\)\) return;", r"if \(settingsAuthOk\(\)\) saveFromRequest\(\);",
          r"if \(!webAuthOk\(\)\) return;", r"if \(!onlineRequestOk\(\)( \|\| onlineRefuses\(\))?\) return;",
          r"handleOnlineSigningStep\(\w+\);")
UPLOAD = {"handleUpdateDone": ("if (!originAllowed())", "if (!hostAllowed())", "server.authenticate("),
          "handleUpdateUpload": ("if (!originAllowed())", "if (!hostAllowed())", "server.authenticate(")}
fails = total = 0


def body(source, name):
    """The statements of the function name: of a one-line definition, or up to the closing brace in column 1."""
    found = (re.search(r"^(?:static )?void %s\([^)]*\) \{(.*)\}$" % name, source, re.M)
             or re.search(r"^(?:static )?void %s\([^)]*\) \{\n(.*?)^\}" % name, source, re.M | re.S))
    return found.group(1).strip() if found else ""


def guarded(text):
    return any(re.match(guard, text) for guard in GUARDS)


for file in ("web.cpp", "apiv1.cpp"):
    with open(os.path.join(sys.argv[1], file), encoding="utf-8") as f:
        source = f.read()
    routes = 0
    for found in re.finditer(r"\.on\(\"([^\"]+)\", HTTP_POST, ([^\n]+)\);\n|\.on\(\"([^\"]+)\", HTTP_POST, "
                             r"\[\]\(\) \{\n((?:    [^\n]*\n|#[^\n]*\n)+)  \}\);", source):
        routes += 1
        path = found.group(1) or found.group(3)
        handler = found.group(2) or "[]() {" + found.group(4) + "}"
        if path == "/update":
            ok = all(check in body(source, name) for name, checks in UPLOAD.items() for check in checks)
        elif handler.startswith("[]"):
            ok = guarded(handler[handler.index("{") + 1:].strip())
        else:
            ok = guarded(body(source, handler))
        if not ok:
            fails += 1
            print("FAIL: %s: POST %s does not begin with a check" % (file, path))
    # /api/cloud is answered from the not-found handler, which takes GET and POST: its function begins with the check.
    if file == "web.cpp":
        total += 1
        if ('if (server.uri() == "/api/cloud"' not in source or
                not body(source, "handleCloud").startswith("if (!settingsAuthOk()) return;")):
            fails += 1
            print("FAIL: %s: /api/cloud does not begin with a check" % file)
    named = sum(1 for line in source.split("\n") if ".on(" in line and "HTTP_POST" in line)
    total += routes
    if routes != named:
        fails += 1
        print("FAIL: %s: %d POST routes named, %d looked at" % (file, named, routes))

print("POST routes: %d, %d failed" % (total, fails))
sys.exit(1 if fails else 0)
