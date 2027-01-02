# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""Puts the web app together and serves it on a unix socket that only nginx reaches.

Use: python3 -m msbweb.app --env /etc/msb-cloud/web.env --socket /run/msb-web/web.sock
"""
import argparse
import asyncio
import logging
import os
import shutil
import signal

from aiohttp import web

from msbweb import (admin_api, api, auto_api, automations, claims, commands, config, db as dbmod, devices, enrol,
                    limits, mail, messages, notify, security, sockets, webpush)
from msbweb.broker import Broker, BrokerError

log = logging.getLogger("msbweb.app")

PURGE_EVERY = 3600
RECHECK_EVERY = 60     # open sockets are checked against their session or app token
SOCKET_GROUP = "www-data"   # nginx's group; the service's user must be a member of it


class Services:
    """Everything the request handlers use."""

    def __init__(self, settings, db, broker, mailer):
        self.settings, self.db, self.broker, self.mailer = settings, db, broker, mailer
        self.accounts = mail.Accounts(settings.web_name)
        self.devices = devices.Devices(db, broker)
        self.store = messages.Store(db, broker, self.devices)
        self.commands = commands.Commands(db, broker, self.store)
        self.hub = sockets.Hub(db, self.store)
        self.store.commands, self.store.hub = self.commands, self.hub
        self.claims = claims.Claims(db, self.devices, mailer, self.accounts)
        self.enrol = enrol.Enrol(self.claims)
        self.devices.refuse_claims = self.claims.end_for_account
        self.devices.forget_listeners += [self.store.forget, self.commands.offline, self.claims.forget]
        self.devices.removed_listeners.append(self.hub.removed)
        self.devices.account_listeners.append(self.hub.close_for)
        self.signin_address = limits.new("signin_address")
        self.signin_account = limits.new("signin_account_address")
        self.slowdown = limits.Slowdown()
        self.device_wrong = limits.new("device_wrong")
        self.known_address = limits.Recent(30 * 86400, 10000)   # (account id, address) of good sign-ins
        self.signup_address = limits.new("signup_address")
        self.add_address = limits.new("add_address")
        self.reset_account = limits.new("reset_mail_account")
        self.reset_address = limits.new("reset_mail_address")
        self.confirm_account = limits.new("confirm_mail_account")
        self.api_limit = limits.new("api_per_credential")
        self.watch_limit = limits.new("watch_per_credential")
        self.reset_token_address = limits.new("reset_token_address")
        self.password_credential = limits.new("password_credential")
        self.password_account = limits.new("password_account")
        self.second_factor = limits.new("second_factor_account")
        self.second_factor_lock = asyncio.Lock()
        self.email_change = limits.new("email_change_account")
        self.totp_pending = {}   # account id -> (secret, expiry on the monotonic clock), until its code is confirmed
        # A sign-in that names no account is checked against this hash, so both answers take the same time.
        self.dummy_hash = security.hash_password(os.urandom(16).hex())
        self._tasks = set()
        self.ready = False           # the start-up work is done
        self.startup_failure = None  # the name of what stopped its last try
        self.webpush = webpush.WebPush(db, settings.web_name)
        self.notifier = notify.Notifier(db, self.hub, mailer, self.webpush, self.spawn)
        self.automations = automations.Automations(db, self.store, self.commands, self.notifier)
        self.automations.held_back = self.store.held_back = self.maintenance
        self.store.automations = self.automations
        self.devices.forget_listeners.append(self.automations.forget)
        self.push_test = limits.new("push_test_account")

    def maintenance(self):
        """An upgrade is checking this version: what it would change could still be rolled back."""
        return os.path.exists(self.settings.maintenance)

    def spawn(self, coroutine):
        async def guarded():
            try:
                await coroutine
            except Exception:
                log.exception("a background step failed")

        task = asyncio.create_task(guarded())
        self._tasks.add(task)
        task.add_done_callback(self._tasks.discard)
        return task

    async def settle(self):
        while self._tasks:
            await asyncio.gather(*list(self._tasks), return_exceptions=True)

    async def startup(self):
        """What a start has to finish. It runs beside serving: database and broker may come up later."""
        while True:
            try:
                await self.db.connect()
                await self.broker.connected.wait()
                await self.devices.finish_deleting()
                await self.devices.resume_blocks()
                await self.devices.reconcile()
                await self.claims.drop_leftovers()
                self.ready, self.startup_failure = True, None
                break
            except (BrokerError, *dbmod.Unavailable) as error:
                self.startup_failure = error.__class__.__name__
                log.warning("start-up work not finished (%s), trying again", error.__class__.__name__)
                await asyncio.sleep(5)
            except Exception as error:
                self.startup_failure = error.__class__.__name__
                log.exception("start-up work not finished, trying again")
                await asyncio.sleep(5)

    async def recheck_sockets(self):
        while True:
            await asyncio.sleep(RECHECK_EVERY)
            try:
                await self.hub.recheck()
            except dbmod.Unavailable as error:
                log.warning("open sockets not checked: %s", error.__class__.__name__)
            except Exception:
                # The task goes on: ended, it would leave sockets open until the next restart.
                log.exception("open sockets not checked")

    async def purge_hourly(self):
        while True:
            try:
                await security.purge(self.db)
                await self.claims.drop_leftovers()
                await self.notifier.reconcile()     # after the purge: it forgets the notices that are gone
            except dbmod.Unavailable as error:
                log.warning("purge not done: %s", error.__class__.__name__)
            await asyncio.sleep(PURGE_EVERY)


async def _lifetime(app):
    services = app[api.APP]
    await services.broker.start()
    services.store.start()

    # The first connect is covered by startup(). A broker that was lost and is back may have lost logins made
    # meanwhile: the rows are brought into step again. (The store sends down/hello on every connect.)
    started = asyncio.create_task(services.startup())

    def regained():
        if started.done():
            services.devices.reconcile_soon(services.spawn)

    services.broker.on_connected(regained)
    background = [started, asyncio.create_task(services.purge_hourly()),
                  asyncio.create_task(services.store.repeat_watch()),
                  asyncio.create_task(services.recheck_sockets()),
                  asyncio.create_task(services.automations.run(started))]
    yield
    for task in background:
        task.cancel()
    await asyncio.gather(*background, return_exceptions=True)
    await services.automations.stop()
    await services.settle()
    await services.store.stop()
    await services.devices.stop()
    await services.claims.settle()
    await services.broker.stop()
    await services.db.close()


def make_app(settings, db, broker, mailer):
    app = web.Application(middlewares=[api.guard], client_max_size=limits.number("body_bytes"))
    app[api.APP] = Services(settings, db, broker, mailer)
    api.add_routes(app, settings.web_root)
    admin_api.add_routes(app)
    auto_api.add_routes(app)
    app.on_response_prepare.append(api.finish_headers)
    app.cleanup_ctx.append(_lifetime)
    return app


async def serve(settings, path):
    app = make_app(settings, dbmod.Database(settings), Broker(settings), mail.Mailer(settings.mail))
    runner = web.AppRunner(app, access_log=None)   # no access log (design 12)
    await runner.setup()
    if os.path.exists(path):
        os.remove(path)
    await web.UnixSite(runner, path).start()
    shutil.chown(path, group=SOCKET_GROUP)
    os.chmod(path, 0o660)
    stop = asyncio.Event()
    for number in (signal.SIGTERM, signal.SIGINT):
        asyncio.get_running_loop().add_signal_handler(number, stop.set)
    await stop.wait()
    await runner.cleanup()


def main(argv=None):
    parser = argparse.ArgumentParser(description="Web app of the Mini Split Buddy cloud gateway.")
    parser.add_argument("--env", required=True, help="settings file (web.env)")
    parser.add_argument("--socket", required=True, help="unix socket to serve on")
    args = parser.parse_args(argv)
    logging.basicConfig(level=logging.INFO, format="%(name)s: %(message)s")
    # aiohttp's server log would print request lines of malformed requests, tokens in paths included.
    logging.getLogger("aiohttp").setLevel(logging.CRITICAL)
    asyncio.run(serve(config.load(args.env), args.socket))


if __name__ == "__main__":
    main()
