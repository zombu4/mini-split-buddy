# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Web Push: the message encryption of RFC 8291, the server's token of RFC 8292 (VAPID), and the sending.

The address of a subscription comes from a browser and is not trusted: it is taken only at one of the push services
below, checked when it is saved and again before each send, with the URL library that sends it. The server's private
key lives in the database (the settings row "vapid_key") and is never put into a reply or a log.
"""
import asyncio
import base64
import binascii
import hashlib
import hmac
import json
import logging
import os
import time

import aiohttp
import yarl
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature
from cryptography.hazmat.primitives.ciphers.aead import AESGCM

log = logging.getLogger("msbweb.webpush")

# The push services of the browser makers: Google (Chrome), Mozilla (Firefox), Apple (Safari), Microsoft (Edge). A host
# is one of these or ends in "." and one of these. Apple: webkit.org "Web Push for Web Apps on iOS and iPadOS";
# Microsoft: learn.microsoft.com, WNS firewall allow list; Mozilla: the autopush documentation.
PUSH_HOSTS = ("fcm.googleapis.com", "push.services.mozilla.com", "push.apple.com", "notify.windows.com")
TIMEOUT = 10.0
REPLY_LIMIT = 4096       # bytes of a reply that are read
PAYLOAD_LIMIT = 3000
TOKEN_LIFE = 12 * 3600
KEY_ROW = "vapid_key"


def encode(data):
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")


def decode(text):
    """base64url without padding (padding is taken too); ValueError for anything else."""
    if not isinstance(text, str):
        raise ValueError("not text")
    text = text.rstrip("=")
    try:
        return base64.b64decode(text + "=" * (-len(text) % 4), altchars=b"-_", validate=True)
    except binascii.Error as error:
        raise ValueError(str(error))


def _point(public):
    return public.public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)


def _private(text):
    return ec.derive_private_key(int.from_bytes(decode(text), "big"), ec.SECP256R1())


def new_private_key():
    """A new P-256 private key as 43 characters of base64url: the value of the settings row."""
    number = ec.generate_private_key(ec.SECP256R1()).private_numbers().private_value
    return encode(number.to_bytes(32, "big"))


def public_key(private):
    """The application server key a browser subscribes with."""
    return encode(_point(_private(private).public_key()))


def check_endpoint(endpoint):
    """The yarl.URL of a push address that may be sent to, or None."""
    if not isinstance(endpoint, str) or not 0 < len(endpoint) <= 512 or not endpoint.isascii() \
            or not endpoint.isprintable() or " " in endpoint or "\\" in endpoint:
        return None
    try:
        url = yarl.URL(endpoint)
        host, port = url.raw_host, url.explicit_port
        user, password = url.raw_user, url.raw_password
    except ValueError:
        return None
    if url.scheme != "https" or not host or user is not None or password is not None or port not in (None, 443):
        return None
    host = host.lower()
    if not any(host == allowed or host.endswith("." + allowed) for allowed in PUSH_HOSTS):
        return None
    return url


def check_keys(p256dh, auth):
    """Whether a subscription's public key and secret are what RFC 8291 takes."""
    try:
        point, secret = decode(p256dh), decode(auth)
        if len(point) != 65 or point[0] != 4 or len(secret) != 16:
            return False
        ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(), point)
    except ValueError:
        return False
    return True


def _mac(key, data):
    return hmac.new(key, data, hashlib.sha256).digest()


def encrypt(payload, p256dh, auth, salt=None, sender=None):
    """The body of a push message: content coding aes128gcm (RFC 8188) keyed as RFC 8291 says. salt and sender (the
    ephemeral private key) are made anew for each message; a check against the RFC's example gives them."""
    receiver_point, secret = decode(p256dh), decode(auth)
    receiver = ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(), receiver_point)
    sender = sender or ec.generate_private_key(ec.SECP256R1())
    salt = salt or os.urandom(16)
    sender_point = _point(sender.public_key())
    shared = sender.exchange(ec.ECDH(), receiver)
    info = b"WebPush: info\x00" + receiver_point + sender_point
    material = _mac(_mac(secret, shared), info + b"\x01")
    pseudo = _mac(salt, material)
    key = _mac(pseudo, b"Content-Encoding: aes128gcm\x00\x01")[:16]
    nonce = _mac(pseudo, b"Content-Encoding: nonce\x00\x01")[:12]
    sealed = AESGCM(key).encrypt(nonce, payload + b"\x02", None)     # 02: the last record
    return salt + (4096).to_bytes(4, "big") + bytes([len(sender_point)]) + sender_point + sealed


def token(private, url, subject, now):
    """The VAPID token for one push service (the origin of url)."""
    origin = f"{url.scheme}://{url.raw_host}"
    head = encode(json.dumps({"typ": "JWT", "alg": "ES256"}, separators=(",", ":")).encode())
    claims = encode(json.dumps({"aud": origin, "exp": int(now) + TOKEN_LIFE, "sub": subject},
                               separators=(",", ":")).encode())
    signed = f"{head}.{claims}".encode("ascii")
    r, s = decode_dss_signature(_private(private).sign(signed, ec.ECDSA(hashes.SHA256())))
    return f"{head}.{claims}.{encode(r.to_bytes(32, 'big') + s.to_bytes(32, 'big'))}"


async def post(url, body, headers):
    """One request to a push service: no proxy from the environment, no redirect followed, bounded time and reply."""
    async with aiohttp.ClientSession(trust_env=False, timeout=aiohttp.ClientTimeout(total=TIMEOUT)) as session:
        async with session.post(url, data=body, headers=headers, allow_redirects=False) as reply:
            await reply.content.read(REPLY_LIMIT)
            return reply.status


class WebPush:
    def __init__(self, db, web_name):
        self.db, self.subject = db, f"https://{web_name}"
        self.post = post

    async def key(self):
        """The server's private key. Made at first need; of two first requests both get the one that was stored."""
        row = await self.db.fetchone("SELECT value FROM settings WHERE name = %s", (KEY_ROW,))
        if not row:
            await self.db.execute("INSERT IGNORE INTO settings (name, value) VALUES (%s, %s)",
                                  (KEY_ROW, new_private_key()))
            row = await self.db.fetchone("SELECT value FROM settings WHERE name = %s", (KEY_ROW,))
        return row["value"]

    async def send(self, endpoint, p256dh, auth, message):
        """Sends one notice. Returns "sent", "gone" (the subscription is to be removed), "retry" (the service could
        not take it now) or "failed" (refused: sending it again would not help)."""
        url = check_endpoint(endpoint)
        if url is None or not check_keys(p256dh, auth):
            return "gone"
        payload = json.dumps(message, separators=(",", ":"), ensure_ascii=False).encode("utf-8")[:PAYLOAD_LIMIT]
        private = await self.key()
        headers = {"Authorization": f"vapid t={token(private, url, self.subject, time.time())}, "
                                    f"k={public_key(private)}",
                   "Content-Encoding": "aes128gcm", "Content-Type": "application/octet-stream", "TTL": "86400",
                   "Urgency": "normal"}
        try:
            status = await self.post(url, encrypt(payload, p256dh, auth), headers)
        except (aiohttp.ClientError, asyncio.TimeoutError, OSError) as error:
            log.warning("push not sent: %s", error.__class__.__name__)
            return "retry"
        if status in (404, 410):
            return "gone"
        if not 200 <= status < 300:
            log.warning("push not taken: status %d", status)
            return "retry" if status in (408, 425, 429) or status >= 500 else "failed"
        return "sent"
