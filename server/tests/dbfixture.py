# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""A throwaway database on the development machine's MariaDB, made from the schema files, dropped afterwards.

MSB_TEST_DB_SOCKET (default /tmp/mysql.sock) and MSB_TEST_DB_ADMIN (default: the login name, as a Homebrew MariaDB
allows over its socket) say how to reach it; MSB_TEST_DB_ADMIN_PASSWORD where that login needs one.
"""
import getpass
import os
import secrets
import time

import aiomysql

from tests import SERVER
from msbweb import config, db as dbmod, security


def statements(text):
    """The statements of a schema file: comments removed, split at ";"."""
    lines = [line.split("--")[0] for line in text.splitlines()]
    return [s.strip() for s in "\n".join(lines).split(";") if s.strip()]


class Fixture:
    async def start(self, signup=True):
        """signup: the administrator's switch; the schema leaves it off."""
        self.socket = os.environ.get("MSB_TEST_DB_SOCKET", "/tmp/mysql.sock")
        self.name = "msbtest_" + secrets.token_hex(4)
        self.password = secrets.token_hex(16)
        self.admin = await aiomysql.connect(
            unix_socket=self.socket, user=os.environ.get("MSB_TEST_DB_ADMIN", getpass.getuser()),
            password=os.environ.get("MSB_TEST_DB_ADMIN_PASSWORD", ""), autocommit=True)
        async with self.admin.cursor() as cursor:
            await cursor.execute(f"CREATE DATABASE {self.name}")
            await cursor.execute(f"USE {self.name}")
            for path in sorted((SERVER / "schema").glob("*.sql")):
                for statement in statements(path.read_text(encoding="utf-8")):
                    await cursor.execute(statement)
            if signup:
                await cursor.execute("UPDATE settings SET value = 'on' WHERE name = 'signup'")
            await cursor.execute(f"CREATE USER '{self.name}'@'localhost' IDENTIFIED BY %s", (self.password,))
            await cursor.execute(f"GRANT SELECT, INSERT, UPDATE, DELETE ON {self.name}.* "
                                 f"TO '{self.name}'@'localhost'")
        self.settings = config.Settings(
            db_password=self.password, broker_password="unused", web_name="web.example.org",
            connection_line="msb1;dongle.example.org;8883;8884;AAAA", reply_text="web", db_user=self.name,
            db_name=self.name, db_socket=self.socket)
        self.db = dbmod.Database(self.settings)
        return self

    async def stop(self):
        await self.db.close()
        async with self.admin.cursor() as cursor:
            await cursor.execute(f"DROP DATABASE {self.name}")
            await cursor.execute(f"DROP USER '{self.name}'@'localhost'")
        self.admin.close()

    async def account(self, user, password="correct horse battery", admin=False, confirmed=False):
        """Inserts an account and returns its id."""
        return await self.db.insert(
            "INSERT INTO accounts (username, email, email_confirmed, password_hash, is_admin, created) "
            "VALUES (%s, %s, %s, %s, %s, %s)",
            (user, f"{user.lower()}@example.org", confirmed, security.hash_password(password), admin,
             int(time.time())))

    async def dongle(self, account_id, name="unit", state="linked", login=None):
        """Inserts a dongle row and returns (login, ref)."""
        login, ref = login or secrets.token_hex(16), secrets.token_hex(8)
        await self.db.execute(
            "INSERT INTO devices (id, ref, account_id, state, name, created) VALUES (UNHEX(%s), %s, %s, %s, %s, %s)",
            (login, ref, account_id, state, name, int(time.time())))
        return login, ref
