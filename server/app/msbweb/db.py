# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""A small pool over aiomysql. Every query takes its values as parameters; none is ever built from them."""
import asyncio
import contextlib
import logging

import aiomysql
import pymysql
from pymysql.constants import CLIENT

log = logging.getLogger("msbweb.db")

# Raised for a user name, e-mail address or other unique value that is there already.
Duplicate = pymysql.err.IntegrityError
# Raised while the database cannot be reached.
Unavailable = (pymysql.err.OperationalError, pymysql.err.InterfaceError, ConnectionError)


class _Queries:
    """The query calls, on a cursor that _cursor() hands out."""

    async def fetch(self, sql, args=()):
        async with self._cursor() as cursor:
            await cursor.execute(sql, args)
            return list(await cursor.fetchall())

    async def fetchone(self, sql, args=()):
        rows = await self.fetch(sql, args)
        return rows[0] if rows else None

    async def execute(self, sql, args=()):
        """Runs a change and returns the number of rows it matched."""
        async with self._cursor() as cursor:
            await cursor.execute(sql, args)
            return cursor.rowcount

    async def insert(self, sql, args=()):
        """Runs an insert and returns the new row's number."""
        async with self._cursor() as cursor:
            await cursor.execute(sql, args)
            return cursor.lastrowid


class _Transaction(_Queries):
    def __init__(self, connection):
        self._connection = connection

    @contextlib.asynccontextmanager
    async def _cursor(self):
        async with self._connection.cursor(aiomysql.DictCursor) as cursor:
            yield cursor


class Database(_Queries):
    def __init__(self, settings):
        self._settings = settings
        self._pool = None
        self._opening = asyncio.Lock()

    async def _open(self):
        async with self._opening:
            if self._pool is None:
                s = self._settings
                # FOUND_ROWS: an update that sets the value a row already has still counts the row.
                self._pool = await aiomysql.create_pool(
                    unix_socket=s.db_socket, user=s.db_user, password=s.db_password, db=s.db_name,
                    charset="utf8mb4", autocommit=True, minsize=1, maxsize=8, pool_recycle=3600,
                    client_flag=CLIENT.FOUND_ROWS)
        return self._pool

    async def connect(self, first_wait=1.0, longest_wait=30.0):
        """Returns once the database answers. After a restart of the machine it may start after the web app."""
        wait = first_wait
        while True:
            try:
                await self.fetch("SELECT 1")
                return
            except Unavailable as error:
                log.warning("database not reachable (%s), next try in %.0f s", error.__class__.__name__, wait)
                await asyncio.sleep(wait)
                wait = min(wait * 2, longest_wait)

    @contextlib.asynccontextmanager
    async def _cursor(self):
        pool = await self._open()
        async with pool.acquire() as connection:
            async with connection.cursor(aiomysql.DictCursor) as cursor:
                yield cursor

    @contextlib.asynccontextmanager
    async def transaction(self):
        """All queries on the object it gives are committed together, or none of them."""
        pool = await self._open()
        async with pool.acquire() as connection:
            await connection.begin()
            try:
                yield _Transaction(connection)
                await connection.commit()
            except BaseException:
                await connection.rollback()
                raise

    async def close(self):
        if self._pool is not None:
            self._pool.close()
            await self._pool.wait_closed()
            self._pool = None
