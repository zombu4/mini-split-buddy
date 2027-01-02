# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The web app's connection to the broker: dongle messages in, commands out, logins made and removed.

paho runs its network loop in a thread of its own; everything it reports is handed to the asyncio loop. Logins are
managed through the dynamic security plugin's control topic, one request at a time, each matched by correlationData.
"""
import asyncio
import itertools
import json
import logging
import secrets
import ssl

import paho.mqtt.client as mqtt

log = logging.getLogger("msbweb.broker")

WEB_USER = "msbweb"
# The broker lets that login in with this client id only (msbsetup.mosquitto.APP_CLIENT_ID).
APP_CLIENT_ID = "msb-web-local"
CONTROL = "$CONTROL/dynamic-security/v1"
RESPONSE = CONTROL + "/response"
UP = "msb/d/+/up/#"
REQUEST_TIMEOUT = 10
SUBSCRIBE_AGAIN = 5      # seconds before refused subscriptions are asked for again


class BrokerError(Exception):
    """The broker could not be reached or refused a request."""


def role_name(login):
    return f"d-{login}"


def dongle_acls(login):
    """The role of one dongle (design 6.2), the same list mosquitto.py gives the installer."""
    def acl(kind, topic):
        return {"acltype": kind, "topic": topic, "priority": 0, "allow": True}

    base = f"msb/d/{login}"
    up = [acl("publishClientSend", f"{base}/up/{kind}")
          for kind in ("online", "hello", "caps", "state", "result", "unlink")]
    down = [acl(kind, f"{base}/down/#") for kind in
            ("publishClientReceive", "subscribePattern", "unsubscribePattern")]
    return up + down


def tls_context(ca):
    """Trusts the dongle certificate alone and checks the name 127.0.0.1.

    That certificate has an empty subject, which the strict X.509 mode of newer Python versions refuses.
    """
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_verify_locations(cafile=ca)
    context.verify_flags &= ~ssl.VERIFY_X509_STRICT
    return context


class Broker:
    def __init__(self, settings):
        self.settings = settings
        self.connected = None            # asyncio.Event, made in start()
        self._client = None
        self._loop = None
        self._message_callbacks = []
        self._connect_callbacks = []
        self._disconnect_callbacks = []
        self._credential_callbacks = []
        self._order = itertools.count(1)   # stamp(); next() is safe from paho's thread and the loop alike
        self._subscription = None        # the message id of the SUBSCRIBE that is not acknowledged yet
        self._connection = 0             # counts the connections lost: what was scheduled for an earlier one is void
        self._retry = None               # the timer that asks for refused subscriptions again
        self._acks = {}                  # message id of a QoS 1 publish -> its future
        self._request_lock = None
        self._waiting = None             # (correlation, future) of the one request in flight

    def stamp(self):
        """The next number of the order in which reports are received and commands leave."""
        return next(self._order)

    def on_credentials(self, callback):
        """callback(login) when that login's client has been given a new password or removed, or may have been (no
        answer). It is called as the answer is read, ahead of every message that follows it."""
        self._credential_callbacks.append(callback)

    def on_message(self, callback):
        """callback(topic, payload, retain, stamp) for every message of a dongle, on the asyncio loop. retain is True
        for a message the broker had kept and replays at a subscription; stamp was taken as the message was received."""
        self._message_callbacks.append(callback)

    def on_connected(self, callback):
        """callback() each time the broker is (re)gained."""
        self._connect_callbacks.append(callback)

    def on_disconnected(self, callback):
        """callback() each time a connection to the broker is lost, also one whose subscriptions were not
        acknowledged yet: what arrived over it says nothing about the next one."""
        self._disconnect_callbacks.append(callback)

    async def start(self):
        self._loop = asyncio.get_running_loop()
        self.connected = asyncio.Event()
        self._request_lock = asyncio.Lock()
        client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=APP_CLIENT_ID)
        client.username_pw_set(WEB_USER, self.settings.broker_password)
        client.reconnect_delay_set(1, 30)
        client.on_connect = self._on_connect
        client.on_subscribe = self._on_subscribe
        client.on_disconnect = self._on_disconnect
        client.on_message = self._on_message
        client.on_publish = self._on_publish
        self._client = client
        self._starter = asyncio.create_task(self._start_client())

    async def _start_client(self):
        # The certificate file may not be readable yet, and the broker may start after the web app.
        while True:
            try:
                self._client.tls_set_context(tls_context(self.settings.broker_ca))
                break
            except OSError as error:
                log.warning("broker certificate not readable: %s", error.__class__.__name__)
                await asyncio.sleep(5)
        self._client.connect_async(self.settings.broker_host, self.settings.broker_port, keepalive=60)
        self._client.loop_start()

    async def stop(self):
        if self._client is None:
            return
        self._starter.cancel()
        self._cancel_retry()
        self._client.disconnect()
        await asyncio.to_thread(self._client.loop_stop)
        self._client = None

    # --- called in paho's thread ---
    def _on_connect(self, client, userdata, flags, reason, properties=None):
        if reason.is_failure:
            log.warning("broker refused the web app: %s", reason)
            return
        self._subscribe(client)

    def _subscribe(self, client):
        # Connected counts only once both subscriptions are acknowledged.
        _, self._subscription = client.subscribe([(UP, 0), (RESPONSE, 0)])

    def _on_subscribe(self, client, userdata, mid, reasons, properties=None):
        if mid != self._subscription:
            return
        self._subscription = None
        if len(reasons) != 2 or any(reason.is_failure for reason in reasons):
            log.warning("broker refused a subscription of the web app, asking again")
            self._loop.call_soon_threadsafe(self._schedule_retry, client, self._connection)
            return

        def ready():
            self._cancel_retry()
            if self.connected.is_set():      # once for each session
                return
            self.connected.set()
            for callback in self._connect_callbacks:
                callback()

        self._loop.call_soon_threadsafe(ready)

    def _schedule_retry(self, client, connection):
        """On the loop."""
        self._cancel_retry()
        self._retry = self._loop.call_later(SUBSCRIBE_AGAIN, self._subscribe_again, client, connection)

    def _subscribe_again(self, client, connection):
        self._retry = None
        if connection == self._connection and not self.connected.is_set():
            self._subscribe(client)

    def _cancel_retry(self):
        if self._retry:
            self._retry.cancel()
            self._retry = None

    def _on_disconnect(self, client, userdata, flags, reason, properties=None):
        self._connection += 1

        def lost():
            self._cancel_retry()
            self.connected.clear()
            if self._waiting and not self._waiting[1].done():
                self._waiting[1].set_exception(BrokerError("connection to the broker lost"))
            for future in self._acks.values():
                if not future.done():
                    future.set_exception(BrokerError("connection to the broker lost"))
            for callback in self._disconnect_callbacks:
                callback()

        if not self._loop.is_closed():
            self._loop.call_soon_threadsafe(lost)

    def _on_message(self, client, userdata, message):
        if not self._loop.is_closed():
            # Numbered here, as it is received: on the loop it may come after a command that left in the meantime.
            self._loop.call_soon_threadsafe(self._deliver, message.topic, message.payload, message.retain,
                                            self.stamp())

    def _on_publish(self, client, userdata, mid, reason=None, properties=None):
        if not self._loop.is_closed():
            self._loop.call_soon_threadsafe(self._acknowledged, mid)

    # --- on the asyncio loop ---
    def _acknowledged(self, mid):
        future = self._acks.get(mid)
        if future and not future.done():
            future.set_result(None)

    def _deliver(self, topic, payload, retain, stamp):
        if topic == RESPONSE:
            self._response(payload)
            return
        for callback in self._message_callbacks:
            callback(topic, payload, bool(retain), stamp)

    def _response(self, payload):
        try:
            responses = json.loads(payload)["responses"]
        except (ValueError, KeyError, TypeError):
            return
        for response in responses:
            if self._waiting and response.get("correlationData") == self._waiting[0] and not self._waiting[1].done():
                if self._waiting[2]:
                    self._waiting[2]()
                self._waiting[1].set_result(response)

    def publish(self, topic, payload):
        """QoS 0, never retained."""
        if self._client is None or not self.connected.is_set():
            raise BrokerError("broker not connected")
        # paho can know of the loss before the callback has cleared the flag: then nothing was handed over.
        sent = self._client.publish(topic, payload, qos=0, retain=False)
        if sent.rc != mqtt.MQTT_ERR_SUCCESS:
            raise BrokerError("broker not connected")

    async def clear_online(self, login):
        """Removes the online flag the broker keeps for a dongle's name: an empty retained publish at QoS 1. Returns
        once the broker has acknowledged it."""
        if self._client is None or not self.connected.is_set():
            raise BrokerError("broker not connected")
        sent = self._client.publish(f"msb/d/{login}/up/online", b"", qos=1, retain=True)
        if sent.rc != mqtt.MQTT_ERR_SUCCESS:
            raise BrokerError("broker not connected")
        # The acknowledgment is handed to the loop, so it cannot be taken before this future is listed.
        future = self._acks[sent.mid] = self._loop.create_future()
        try:
            await asyncio.wait_for(future, REQUEST_TIMEOUT)
        except asyncio.TimeoutError:
            raise BrokerError("no acknowledgment of the cleared online flag") from None
        finally:
            self._acks.pop(sent.mid, None)

    def _credentials_changed(self, login):
        for callback in self._credential_callbacks:
            callback(login)

    async def _request(self, command, ignore_missing=False, changes=None, **fields):
        """One plugin command; returns the reply's data. changes: the login whose credential this command ends."""
        def changed():
            if changes is not None:
                self._credentials_changed(changes)
        async with self._request_lock:
            correlation = secrets.token_hex(8)
            future = self._loop.create_future()
            self._waiting = (correlation, future, changed)
            try:
                self.publish(CONTROL, json.dumps(
                    {"commands": [{"command": command, "correlationData": correlation, **fields}]}))
                try:
                    response = await asyncio.wait_for(future, REQUEST_TIMEOUT)
                except asyncio.TimeoutError:
                    changed()
                    raise BrokerError(f"no answer to {command}") from None
                except BrokerError:
                    changed()
                    raise
            finally:
                self._waiting = None
        error = response.get("error")
        if error:
            if ignore_missing and "not found" in error.lower():
                return None
            raise BrokerError(f"{command}: {error}")
        return response.get("data")

    async def add_dongle(self, login, password):
        """A fresh role and client. What a half finished earlier step left is removed first."""
        await self.delete_dongle(login)
        await self._request("createRole", rolename=role_name(login), acls=dongle_acls(login))
        await self._request("createClient", username=login, password=password,
                            roles=[{"rolename": role_name(login)}])

    async def set_password(self, login, password):
        """A new password for a client that is there; False if there is none. The plugin disconnects whoever is
        logged in with the old one; the role stays."""
        try:
            await self._request("setClientPassword", changes=login, username=login, password=password)
        except BrokerError as refused:
            if "not found" in str(refused).lower():
                return False
            raise
        return True

    async def delete_dongle(self, login):
        """Returns once the plugin has answered: the client is disconnected and gone."""
        await self._request("deleteClient", ignore_missing=True, changes=login, username=login)
        await self._request("deleteRole", ignore_missing=True, rolename=role_name(login))

    async def enable(self, login):
        await self._request("enableClient", username=login)

    async def disable(self, login, ignore_missing=False):
        """Also disconnects whoever is logged in with it."""
        await self._request("disableClient", ignore_missing=ignore_missing, username=login)

    async def list_clients(self):
        data = await self._request("listClients", count=-1, offset=0, verbose=False)
        return list(data["clients"])

    async def list_roles(self):
        data = await self._request("listRoles", count=-1, offset=0, verbose=False)
        return list(data["roles"])
