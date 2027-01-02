# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The dongle's request with the token of a link line (design 5.3): at most 512 bytes in; "waiting", "done" with the
account, or "refused" with a reason out."""
import json
import re

from msbweb import claims as claimsmod

MAX_REQUEST = 512

_HEX32 = re.compile(r"[0-9a-f]{32}")
_HEX64 = re.compile(r"[0-9a-f]{64}")


class Enrol:
    def __init__(self, claims):
        self.claims = claims

    def handle(self, body):
        """Returns (status, answer or None). An error has no body of its own: the caller sends the reply text."""
        if len(body) > MAX_REQUEST:
            return 413, None
        try:
            request = json.loads(body.decode("ascii"))
            version, login = request["v"], request["id"]
            secret, token = request["secret"], request["token"]
        except (UnicodeDecodeError, ValueError, KeyError, TypeError, RecursionError):
            return 400, None
        hashed = claimsmod.token_hash(token)
        if (type(version) is not int or version != 2
                or not (isinstance(login, str) and _HEX32.fullmatch(login))
                or not (isinstance(secret, str) and _HEX64.fullmatch(secret))
                or hashed is None):
            return 400, None
        state, more = self.claims.match(login, secret, hashed)
        answer = {"state": state}
        if state == "done":
            answer["account"] = more
        elif state == "refused":
            answer["reason"] = more
        return 200, answer
