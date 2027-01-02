# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The broker's configuration, its dynamic security file and the refusal check (design 9.2)."""
import asyncio
import glob
import json
import os
import secrets
import socket
import ssl
import subprocess
import sys
import threading
import time
from dataclasses import dataclass

# The web app's login at the broker. Dongle logins are 32 hex characters, so no dongle can have this name.
WEB_USER = "msbweb"
# The client id that login is bound to. The dongle listener makes every client id the user name, so the web app's
# login cannot pass there; on the web app's own listener it sends this id.
APP_CLIENT_ID = "msb-web-local"
CONTROL = "$CONTROL/dynamic-security/v1"      # the plugin's commands
CONTROL_RESPONSE = CONTROL + "/response"     # and its replies


@dataclass
class Paths:
    plugin: str                                              # see find_plugin()
    dynsec: str = "/var/lib/mosquitto/dynamic-security.json"
    cert: str = "/etc/mosquitto/msb/dongle.crt"
    key: str = "/etc/mosquitto/msb/dongle.key"
    dongle_port: int = 18883                                 # reached from outside through nginx's port 8883
    local_port: int = 1883                                   # the web app's


def find_plugin(root="/"):
    """The dynamic security plugin of the installed mosquitto package."""
    for pattern in ("usr/lib/*/mosquitto_dynamic_security.so", "usr/lib/mosquitto_dynamic_security.so"):
        found = sorted(glob.glob(os.path.join(root, pattern)))
        if found:
            return found[0]
    raise FileNotFoundError("mosquitto_dynamic_security.so not found: is the mosquitto package installed?")


def render_conf(paths):
    """The whole of mosquitto.conf."""
    listeners = []
    for port, extra in ((paths.dongle_port, ["use_username_as_clientid true", "max_connections 4096"]),
                        (paths.local_port, [])):
        listeners += [f"listener {port} 127.0.0.1",
                      f"certfile {paths.cert}",
                      f"keyfile {paths.key}",
                      "tls_version tlsv1.2",
                      *extra, ""]
    return "\n".join([
        "# Mini Split Buddy cloud gateway. Written by the installer; the package's file is kept as mosquitto.conf.dist.",
        "per_listener_settings false",
        "persistence false",
        # A dongle's online flag is retained, in memory only: a web app that connects learns who was there.
        "retain_available true",
        "memory_limit 268435456",
        "message_size_limit 8192",
        "max_keepalive 120",
        "persistent_client_expiration 1h",
        "max_inflight_messages 10",
        "max_queued_messages 100",
        "allow_anonymous false",
        "sys_interval 0",
        f"plugin {paths.plugin}",
        f"plugin_opt_config_file {paths.dynsec}",
        "",
        *listeners,
    ])


def render_dropin():
    """The systemd drop-in of the mosquitto service."""
    return "[Service]\nMemoryMax=384M\nLimitNOFILE=8192\nRestart=on-failure\n"


def _acl(acltype, topic):
    return {"acltype": acltype, "topic": topic, "priority": 0, "allow": True}


def web_role():
    """All dongle topics and the plugin's own control topics: only the web app has this."""
    acls = []
    for topic in ("msb/#", "$CONTROL/dynamic-security/#"):
        acls += [_acl(kind, topic) for kind in
                 ("publishClientSend", "publishClientReceive", "subscribePattern", "unsubscribePattern")]
    return {"rolename": "web", "acls": acls}


def dongle_acls(login):
    """The role of one dongle (design 6.2): six topics up, its own down/ tree to receive."""
    base = f"msb/d/{login}"
    up = [_acl("publishClientSend", f"{base}/up/{kind}")
          for kind in ("online", "hello", "caps", "state", "result", "unlink")]
    down = [_acl(kind, f"{base}/down/#") for kind in
            ("publishClientReceive", "subscribePattern", "unsubscribePattern")]
    return up + down


def init_dynsec(path, web_password, run=subprocess.run):
    """Makes the plugin's file with "mosquitto_ctrl dynsec init", then sets our roles and denies all defaults.

    The password is given on standard input (asked twice), never as an argument that other users could see.
    """
    if os.path.exists(path):
        os.remove(path)
    run(["mosquitto_ctrl", "dynsec", "init", path, WEB_USER], input=f"{web_password}\n{web_password}\n",
        text=True, check=True, capture_output=True, timeout=30)
    with open(path, encoding="utf-8") as handle:
        content = json.load(handle)
    clients = [c for c in content.get("clients", []) if c.get("username") == WEB_USER]
    if len(clients) != 1:
        raise RuntimeError("mosquitto_ctrl did not make the web app's client")
    clients[0]["roles"] = [{"rolename": "web"}]
    clients[0]["clientid"] = APP_CLIENT_ID
    content = {
        "defaultACLAccess": {"publishClientSend": False, "publishClientReceive": False, "subscribe": False,
                             "unsubscribe": False},
        "clients": clients,
        "groups": [],          # no anonymous group
        "roles": [web_role()],
    }
    with open(path, "w", encoding="utf-8") as handle:
        json.dump(content, handle, indent=2)
    os.chmod(path, 0o600)


def bind_web_client(path, client_id):
    """Binds the web app's login in the plugin's file to a client id (None: to none) and returns what it was bound to.
    Only while the broker is stopped: a running one holds the list in memory and may write it over the file."""
    with open(path, encoding="utf-8") as handle:
        content = json.load(handle)
    clients = [c for c in content.get("clients", []) if c.get("username") == WEB_USER]
    if len(clients) != 1:
        raise RuntimeError("%s holds no single client for the web app" % path)
    previous = clients[0].get("clientid")
    if previous == client_id:
        return previous
    if client_id is None:
        del clients[0]["clientid"]
    else:
        clients[0]["clientid"] = client_id
    held = os.stat(path)
    temp = path + ".msb-tmp"
    if os.path.lexists(temp):
        os.unlink(temp)
    fd = os.open(temp, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, "w", encoding="utf-8") as handle:
        json.dump(content, handle, indent=2)
        handle.flush()
        os.fsync(handle.fileno())
    os.chown(temp, held.st_uid, held.st_gid)
    os.chmod(temp, held.st_mode & 0o7777)
    os.replace(temp, path)
    return previous


def tls_context(ca):
    """Trusts that one certificate file and checks the name.

    The dongle certificate has an empty subject (it names neither server nor operator), which the strict X.509 mode
    of newer Python versions refuses, so that mode is off here; the chain and the name are still checked.
    """
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_verify_locations(cafile=ca)
    context.verify_flags &= ~ssl.VERIFY_X509_STRICT
    return context


class _Probe:
    """One throwaway MQTT client, used synchronously."""

    def __init__(self, host, port, ca, user=None, password=None, will=None, client_id=None):
        import paho.mqtt.client as mqtt  # installed with the server's packages
        self.client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,
                                  client_id=client_id or user or "msb-probe-" + secrets.token_hex(4))
        self.client.tls_set_context(tls_context(ca))
        if user is not None:
            self.client.username_pw_set(user, password)
        if will is not None:
            self.client.will_set(will, b"0", qos=0, retain=True)
        self.messages, self.connected = [], None
        self.retained = []                          # topics of what came as a kept, replayed message
        self._answered = threading.Event()
        self._acknowledged, self._granted = threading.Event(), False
        self.client.on_connect = self._on_connect
        self.client.on_disconnect = lambda *args: self._answered.set()
        self.client.on_message = self._on_message
        self.client.on_subscribe = self._on_subscribe
        self.client.connect(host, port, keepalive=30)
        self.client.loop_start()
        self._answered.wait(5)

    def _on_connect(self, client, userdata, flags, reason, properties=None):
        self.connected = not reason.is_failure
        self._answered.set()

    def _on_message(self, client, userdata, message):
        self.messages.append((message.topic, message.payload))
        if message.retain:
            self.retained.append(message.topic)

    def _on_subscribe(self, client, userdata, mid, reasons, properties=None):
        self._granted = bool(reasons) and not any(reason.is_failure for reason in reasons)
        self._acknowledged.set()

    def publish(self, topic, payload, retain=False):
        self.client.publish(topic, payload, qos=0, retain=retain)

    def publish_acknowledged(self, topic, payload, retain=False):
        """A QoS 1 publish; True once the broker has acknowledged it."""
        sent = self.client.publish(topic, payload, qos=1, retain=retain)
        try:
            sent.wait_for_publish(5)
            return sent.is_published()
        except (RuntimeError, ValueError):
            return False

    def subscribe(self, *topics):
        """True once the broker has acknowledged and granted every one of them."""
        self._acknowledged.clear()
        self._granted = False
        self.client.subscribe([(topic, 0) for topic in topics])
        return self._acknowledged.wait(5) and self._granted

    def wait_for(self, topic, seconds=5):
        """True once a message of that topic has come."""
        until = time.monotonic() + seconds
        while time.monotonic() < until:
            if any(t == topic for t, _ in list(self.messages)):
                return True
            time.sleep(0.02)
        return False

    def close(self):
        self.client.disconnect()
        self.client.loop_stop()


def _wait_for_listener(host, port, seconds=10):
    """A broker that was just restarted may not listen yet."""
    until = time.monotonic() + seconds
    while True:
        try:
            socket.create_connection((host, port), 1).close()
            return
        except OSError:
            if time.monotonic() >= until:
                raise
            time.sleep(0.2)


def app_drops_replay(topic, payload):
    """True when the installed web app's intake does nothing with a replayed message of that topic."""
    app = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.realpath(__file__)))), "app")
    if app not in sys.path:
        sys.path.append(app)
    from msbweb import messages
    store = messages.Store(None, None, None)
    store._queues = [asyncio.Queue() for _ in range(messages.WORKERS)]
    try:
        store.receive(topic, payload, True)
    except Exception:       # it went past the replay filter, into parts that are not there
        return False
    return store.queued() == 0 and not store._minute


def check_refusals(host, port, ca, web_password=None, web_port=1883):
    """Returns what did not behave; an empty list means all did.

    Always: a connect without a login and with an unknown one is refused. With web_password also, using a dongle login
    and an observer login made for the check and removed again: another dongle's topics are refused; a retained online
    will is accepted; a retained online flag is replayed to a later subscriber, and no more once a clear of it has been
    acknowledged; a retained state of the dongle is replayed too, and the web app's intake drops it.

    The web app must not be running: the check logs in as the web app, whose one client id the broker then takes over.
    """
    _wait_for_listener(host, port)
    failed = []
    for label, login in (("connect without a login", None), ("connect with an unknown login", "nobody")):
        probe = _Probe(host, port, ca, login, None if login is None else "wrong")
        if probe.connected:
            failed.append(label)
        probe.close()
    if web_password is None:
        return failed
    outside = _Probe(host, port, ca, WEB_USER, web_password, client_id=APP_CLIENT_ID)
    if outside.connected:
        failed.append("the web app's login works on the dongle listener")
    outside.close()
    web = _Probe(host, web_port, ca, WEB_USER, web_password, client_id=APP_CLIENT_ID)
    if not web.connected:
        web.close()
        return failed + ["the web app's login was refused"]
    mine, other, password = secrets.token_hex(16), secrets.token_hex(16), secrets.token_hex(32)
    watcher, watcher_password = "msb-check-" + secrets.token_hex(8), secrets.token_hex(32)
    role = f"d-{mine}"
    flag, state, marker = (f"msb/d/{mine}/up/{kind}" for kind in ("online", "state", "result"))
    own_down, other_down, other_up = f"msb/d/{mine}/down/hello", f"msb/d/{other}/down/hello", f"msb/d/{other}/up/state"
    state_payload = b'{"valid":true,"link":true}'

    def control(commands):
        """The plugin's replies to these commands, one for each in their order; None where not all of them came."""
        for command in commands:
            command["correlationData"] = secrets.token_hex(8)
        wanted = [command["correlationData"] for command in commands]
        web.publish(CONTROL, json.dumps({"commands": commands}))
        until = time.monotonic() + 5
        while time.monotonic() < until:
            replies = {}
            for topic, payload in list(web.messages):
                if topic != CONTROL_RESPONSE:
                    continue
                for reply in json.loads(payload).get("responses", []):
                    replies[reply.get("correlationData")] = reply
            if all(one in replies for one in wanted):
                return [replies[one] for one in wanted]
            time.sleep(0.02)
        return None

    def observe():
        """What a login that subscribes now is handed as kept, as {topic: payload}; None where the observer could not
        be shown to receive. It is a login of its own, and a message sent after its SUBACK has to reach it: the kept
        ones are sent ahead of that."""
        observer = _Probe(host, web_port, ca, watcher, watcher_password)
        try:
            if not observer.connected or not observer.subscribe(flag, state, marker):
                return None
            web.publish(marker, b"{}")
            if not observer.wait_for(marker):
                return None
            return {t: p for t, p in list(observer.messages) if t in observer.retained}
        finally:
            observer.close()

    def separation():
        """Silence means a refusal only where a permitted message, sent after the other one on the same connection,
        has arrived."""
        dongle = _Probe(host, port, ca, mine, password)
        try:
            if not dongle.connected:
                failed.append("the check's dongle login was refused")
                return
            if not dongle.subscribe(f"msb/d/{mine}/down/#"):
                failed.append("the check's dongle could not subscribe to its own topics")
                return
            dongle.subscribe(f"msb/d/{other}/down/#")
            web.publish(other_down, b"{}")
            web.publish(own_down, b"{}")
            if not dongle.wait_for(own_down):
                failed.append("the check's dongle does not receive its own topics")
            elif any(t == other_down for t, _ in list(dongle.messages)):
                failed.append("another dongle's topics could be received")
            live = json.dumps({"valid": True, "check": secrets.token_hex(8)}).encode()
            dongle.publish(other_up, b"{}")
            dongle.publish(state, live)
            dongle.publish(marker, b"{}")
            if not web.wait_for(marker):
                failed.append("what the check's dongle publishes does not reach the web app")
            elif any(t == other_up for t, _ in list(web.messages)):
                failed.append("another dongle's topics could be published")
            # The state is what the web app shows: its own login has to be handed it.
            if not web.wait_for(state) or (state, live) not in list(web.messages):
                failed.append("the dongle's state does not reach the web app")
        finally:
            dongle.close()

    def retained():
        willed = _Probe(host, port, ca, mine, password, will=flag)
        try:
            if not willed.connected:
                failed.append("a retained online will was refused")
                return
            willed.publish(flag, b"1", retain=True)
            willed.publish(state, state_payload, retain=True)
            time.sleep(0.5)
            kept = observe()
            if kept is None:
                failed.append("the check's observer could not subscribe and receive")
            else:
                if kept.get(flag) != b"1":
                    failed.append("a retained online flag is not replayed")
                if kept.get(state) != state_payload:
                    failed.append("a retained state of the dongle is not replayed")
                elif not app_drops_replay(state, kept[state]):
                    failed.append("the web app takes a replayed state")
            for topic in (flag, state):
                if not web.publish_acknowledged(topic, b"", retain=True):
                    failed.append("a clear of a retained message was not acknowledged")
            left = observe()
            if left is None:
                failed.append("the check's observer could not subscribe and receive")
            else:
                if flag in left:
                    failed.append("a cleared online flag is still replayed")
                if state in left:
                    failed.append("a cleared state is still replayed")
        finally:
            willed.close()

    def remove():
        """The temporary logins and roles go, and the broker's own lists have to say so."""
        control([{"command": "deleteClient", "username": mine}, {"command": "deleteRole", "rolename": role},
                 {"command": "deleteClient", "username": watcher}, {"command": "deleteRole", "rolename": watcher}])
        listed = control([{"command": "listClients", "count": -1, "offset": 0, "verbose": False},
                          {"command": "listRoles", "count": -1, "offset": 0, "verbose": False}])
        try:
            clients, roles = set(listed[0]["data"]["clients"]), set(listed[1]["data"]["roles"])
        except (TypeError, KeyError):
            failed.append("the removal of the check's logins could not be confirmed: clients %s, %s; roles %s, %s"
                          % (mine, watcher, role, watcher))
            return
        left = (["client " + name for name in (mine, watcher) if name in clients]
                + ["role " + name for name in (role, watcher) if name in roles])
        if left:
            failed.append("the check's temporary logins are still there: " + ", ".join(left))

    try:
        if not web.subscribe("msb/#", CONTROL_RESPONSE):
            failed.append("the web app's subscription was refused")
            return failed
        seeing = [_acl(kind, topic) for topic in (flag, state, marker)
                  for kind in ("subscribePattern", "publishClientReceive", "unsubscribePattern")]
        try:
            made = control([{"command": "createRole", "rolename": role, "acls": dongle_acls(mine)},
                            {"command": "createClient", "username": mine, "password": password,
                             "roles": [{"rolename": role}]},
                            {"command": "createRole", "rolename": watcher, "acls": seeing},
                            {"command": "createClient", "username": watcher, "password": watcher_password,
                             "roles": [{"rolename": watcher}]}])
            if made is None or any(reply.get("error") for reply in made):
                failed.append("the check's temporary logins could not be made")
            else:
                separation()
                retained()
        finally:
            remove()
    finally:
        web.close()
    return failed
