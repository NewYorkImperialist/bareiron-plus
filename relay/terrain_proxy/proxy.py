#!/usr/bin/env python3
"""
bareiron VM terrain proxy.

Sits between Velocity and the relay's backend port on the VM:

    client -> relay :25565 -> Velocity :25577 -> THIS :25567 -> relay :25566 -> ESP32

and forwards everything both ways. On connections where the board offers
its world (a "bareiron:sync" plugin message right after Login, and again
after the Respawn of every dimension change: raw seed, dimension, block
changes), the proxy checks that its library (libbareiron_terrain, built by
build.sh from the board's own C code) generates the board's terrain. Sync
version 3 carries the board's terrain fingerprint (a hash of the block
palette and of the terrain in 8 fixed columns, terrainFingerprint in
packets.c), which the library computes the same way: if they are equal,
the proxy answers with a "bareiron:terrain" plugin message right away and
the board never builds or uploads a chunk for that player. (Version 2
boards send their first chunk instead, which the proxy compares byte for
byte before answering; that is also the fallback when the fingerprint
differs: a v3 board that gets no answer sends its chunks itself after ~2 s.)
Once answered, the proxy generates the chunks and injects them into the
stream to Velocity, for a view distance it chooses (the Login packet's view
distance is rewritten to match). If the terrain differs (library built
from other sources than the firmware), it logs an ERROR and leaves the
chunks to the board. Block changes after the sync are learned from the
board's Block Update packets on the connection.
THE PROXY AND THE FIRMWARE ARE DEPLOYED TOGETHER: an old proxy ignores a v3
sync, and the board then falls back to sending every chunk itself.

Which chunks: the square of radius VIEW_DISTANCE around the board's Set
Center Chunk. The proxy also reads the player's position from their
movement packets (no round trip to the board): chunks go out nearest
first to a point up to a second ahead of the player along their movement,
the 3x3 around the player before anything else, and up to PREFETCH chunks
past the view square in the direction of travel (the client keeps chunks
up to VIEW_DISTANCE + 3 from its center), so terrain is there before the
board's next Set Center Chunk. A Respawn or "start waiting for chunks"
game event means the client starts over: everything is sent again around
the next Set Center Chunk, whose own chunk is injected right behind it.

If the library can't be loaded the proxy is a plain pass-through and
never answers the sync, so the board keeps sending chunks itself. Pointing
Velocity back at 127.0.0.1:25566 removes the proxy entirely.

Skins: with Velocity's player-info-forwarding-mode = "LEGACY", Velocity's
handshake carries host\\0ip\\0uuid\\0properties-json. The proxy strips it
(the board gets a plain handshake with just the host, as before), keeps the
player's "textures" property (value + signature, as Mojang signed them) and
puts it into every add_player entry for that player's UUID in the board's
Player Info Update packets, on every connection, so everyone sees everyone's
skin. It also sends the skin layers (Set Entity Metadata index 17, from the
client's Client Information) when the board spawns a player and to the
player itself, which the board doesn't. The board stores nothing for this.
Handshakes without forwarding data (mode "NONE") pass through unchanged.

Generation runs in worker processes (--workers, default 2: the board's
C code keeps its state in globals, so one process builds one chunk at a
time). Each worker is this file started with --worker; it gets the seed,
the dimension, the chunk and the block changes inside that chunk column,
and returns the framed packets. The workers run at a lower priority
(--worker-nice), so Velocity and the forwarding here always come first.
Chunks are kept in a shared cache (--cache-mb) keyed by seed, dimension,
chunk and the column's block changes, so a chunk built for one player is
reused for the next one and for rejoins. When nobody is waiting, idle
workers fill the cache with the ring just past each player's view
(--speculate), so the next row is ready when they cross a chunk border.
If no worker can run, chunks are built here, as before. A chunk that fails
is retried; the connection is never closed over it. A worker that dies or
hangs is restarted.

Python 3.8+, standard library only.
"""

import argparse
import asyncio
import collections
import ctypes
import functools
import hashlib
import json
import logging
import math
import os
import signal
import struct
import sys
import time
import uuid as uuidlib
import zlib

LOG = logging.getLogger("terrain-proxy")

# Protocol 772 (1.21.8) packet ids
CB_LOGIN_SET_COMPRESSION = 0x03
CB_LOGIN_SUCCESS = 0x02
CB_CONFIG_FINISH = 0x03
CB_PLAY_BLOCK_UPDATE = 0x08
CB_PLAY_CUSTOM_PAYLOAD = 0x18
CB_PLAY_GAME_EVENT = 0x22
CB_PLAY_CHUNK = 0x27
CB_PLAY_LIGHT = 0x2A
CB_PLAY_LOGIN = 0x2B
CB_PLAY_RESPAWN = 0x4B
CB_PLAY_SET_CENTER = 0x57
CB_PLAY_SET_RADIUS = 0x58
CB_PLAY_START_CONFIG = 0x6F
CB_PLAY_ADD_ENTITY = 0x01
CB_PLAY_PLAYER_INFO_UPDATE = 0x3F
CB_PLAY_SET_ENTITY_DATA = 0x5C
SB_PLAY_CUSTOM_PAYLOAD = 0x15
SB_CONFIG_CLIENT_INFORMATION = 0x00
SB_PLAY_CLIENT_INFORMATION = 0x0D
SB_PLAY_MOVE_POS = 0x1D
SB_PLAY_MOVE_POS_ROT = 0x1E
ENTITY_TYPE_PLAYER = 149
METADATA_SKIN_PARTS = 17      # Player: displayed skin parts (Byte)
GAME_EVENT_WAIT_FOR_CHUNKS = 13

SYNC_CHANNEL = b"bareiron:sync"
# bareiron:sync version 2: block changes are 7-byte entries (16-bit block IDs);
# version 3 adds the terrain fingerprint (u32) after the dimension
SYNC_VERSION = 2
SYNC_VERSION_FP = 3
SYNC_ENTRY_SIZE = 7
ACK_CHANNEL = b"bareiron:terrain"

S_HANDSHAKE, S_STATUS, S_LOGIN, S_CONFIG, S_PLAY = range(5)

# Stop injecting while this much is waiting to go out to Velocity
WRITE_HIGH_WATER = 256 * 1024

# Chunks sent past the view square toward where the player is heading. At
# most 2: the client keeps view + 3, and set_center forgets past view + 2.
PREFETCH = 2
# How far ahead (seconds of movement) the chunk order looks, at most
# LOOKAHEAD_MAX chunks; the velocity comes from the last VELOCITY_WINDOW s
LOOKAHEAD_S = 1.0
LOOKAHEAD_MAX = 4.0
VELOCITY_WINDOW = 0.5

# Longest frame either side may send (a VarInt length of 3 bytes, as in
# vanilla); a longer one closes the connection instead of buffering it
MAX_FRAME = (1 << 21) - 1
# Chunk requests a connection keeps in the worker queue at once (beyond
# these the feeder waits); a few, so the order still follows the player
PENDING_PER_WORKER = 1
PENDING_EXTRA = 2
# A chunk that failed is tried again after 0.25 s, then backing off to
# CHUNK_RETRY_S; from attempt CHUNK_ATTEMPTS on it is logged as an ERROR
CHUNK_ATTEMPTS = 3
CHUNK_RETRY_S = 10.0
# Worker restarts back off from 1 s to this
WORKER_BACKOFF_MAX = 30.0
# A worker still on one chunk after this long is stuck: it is killed (and
# the chunk tried again on another)
JOB_TIMEOUT = 30.0
STATS_INTERVAL = 300.0
# Idle workers build the ring of chunks just past what a player has
# (--speculate rings wide) into the cache, so the next row is ready when
# they cross into the next chunk, whichever way they turn
SPECULATE_MAX = 512


# ------------------------------------------------------------ VarInts

def enc_varint(value):
    value &= 0xFFFFFFFF
    out = bytearray()
    while True:
        b = value & 0x7F
        value >>= 7
        if value:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


def enc_string(data):
    return enc_varint(len(data)) + data


def read_varint(buf, pos):
    """(value, new_pos), or (None, pos) if buf ends first. Signed 32-bit."""
    result = shift = 0
    while True:
        if pos >= len(buf):
            return None, pos
        b = buf[pos]
        pos += 1
        result |= (b & 0x7F) << shift
        if not b & 0x80:
            break
        shift += 7
        if shift >= 35:
            raise ValueError("VarInt too long")
    if result >= 1 << 31:
        result -= 1 << 32
    return result, pos


# ------------------------------------------------------------ skins

class Profile:
    """What the proxy keeps about a logged-in player for skins."""

    def __init__(self, conn, props):
        self.conn = conn
        self.props = props          # encoded property array (count + entries), b"" if none
        self.skin_parts = None      # from the client's Client Information


def parse_legacy_forwarding(address):
    """Velocity "LEGACY" handshake address host\\0ip\\0uuid[\\0properties-json]
    -> (host, uuid bytes, encoded textures property array), or None."""
    parts = address.split(b"\0")
    if len(parts) < 3:
        return None
    uid = uuidlib.UUID(parts[2].decode("ascii")).bytes
    props = []
    if len(parts) >= 4 and parts[3]:
        for prop in json.loads(parts[3].decode("utf-8")):
            if prop.get("name") == "textures" and prop.get("value"):
                props.append(prop)
    out = bytearray(enc_varint(len(props)))
    for prop in props:
        out += enc_string(b"textures") + enc_string(prop["value"].encode("utf-8"))
        sig = prop.get("signature")
        if sig:
            out += b"\x01" + enc_string(sig.encode("utf-8"))
        else:
            out += b"\x00"
    return parts[0], uid, bytes(out) if props else b""


def skip_properties(body, q):
    count, q = read_varint(body, q)
    for _ in range(count):
        for _ in range(2):
            n, q = read_varint(body, q)
            q += n
        has_sig = body[q]
        q += 1
        if has_sig:
            n, q = read_varint(body, q)
            q += n
    if q > len(body):
        raise ValueError("properties run past the packet")
    return count, q


def skip_info_actions(body, q, actions):
    """Skips one entry's fields after add_player. None if they can't be skipped
    (a display name: NBT)."""
    if actions & 0x02:                       # initialize chat
        if body[q]:
            q += 1 + 16 + 8
            for _ in range(2):
                n, q = read_varint(body, q)
                q += n
        else:
            q += 1
    if actions & 0x04:                       # game mode
        _, q = read_varint(body, q)
    if actions & 0x08:                       # listed
        q += 1
    if actions & 0x10:                       # latency
        _, q = read_varint(body, q)
    if actions & 0x20:                       # display name
        return None
    if actions & 0x40:                       # list priority
        _, q = read_varint(body, q)
    if actions & 0x80:                       # hat
        q += 1
    return q


def skin_parts_packet(entity_id, parts):
    return (enc_varint(CB_PLAY_SET_ENTITY_DATA) + enc_varint(entity_id)
            + bytes([METADATA_SKIN_PARTS, 0, parts & 0xFF, 0xFF]))


def frame_body(body, threshold):
    """One packet body framed for Velocity (after Set Compression: compressed
    only if it reaches the threshold, else data length 0)."""
    if threshold < 0:
        return enc_varint(len(body)) + body
    if len(body) >= threshold:
        comp = zlib.compress(body, 1)   # Velocity inflates it again anyway
        head = enc_varint(len(body))
        return enc_varint(len(head) + len(comp)) + head + comp
    return enc_varint(len(body) + 1) + b"\x00" + body


# --------------------------------------------------------- the library

class Terrain:
    """ctypes wrapper of libbareiron_terrain."""

    def __init__(self, path):
        lib = ctypes.CDLL(path)
        lib.tp_world_new.restype = ctypes.c_void_p
        lib.tp_world_free.argtypes = [ctypes.c_void_p]
        lib.tp_world_sync.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_int, ctypes.c_char_p, ctypes.c_int]
        lib.tp_world_block_update.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int]
        lib.tp_world_block_at.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_int]
        lib.tp_world_change_count.argtypes = [ctypes.c_void_p]
        lib.tp_chunk.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_char_p, ctypes.c_int]
        self.has_fingerprint = hasattr(lib, "tp_world_fingerprint")
        if self.has_fingerprint:
            lib.tp_world_fingerprint.argtypes = [ctypes.c_void_p]
            lib.tp_world_fingerprint.restype = ctypes.c_uint32
        else:
            LOG.warning("terrain library has no tp_world_fingerprint (built from older sources): "
                        "sync v3 boards will send their own chunks")
        # Since PROXYPERF: the block changes of one chunk column (workers, cache)
        self.has_columns = hasattr(lib, "tp_world_column_changes")
        if self.has_columns:
            lib.tp_world_column_changes.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int,
                                                    ctypes.c_char_p, ctypes.c_int]
            self.col_cap = lib.tp_max_block_changes()
            self.col_buf = ctypes.create_string_buffer(self.col_cap * SYNC_ENTRY_SIZE)
        self.lib = lib
        self.entry_size = lib.tp_entry_size()
        if self.entry_size != SYNC_ENTRY_SIZE:
            raise RuntimeError("BlockChange is %d bytes, the board sends %d" % (self.entry_size, SYNC_ENTRY_SIZE))
        self.cap = 1 << 20
        self.buf = ctypes.create_string_buffer(self.cap)
        dup = lib.tp_palette_duplicates()
        if dup:
            LOG.warning("block palette has %d duplicate states: some Block Updates are ambiguous", dup)

    def new_world(self):
        return ctypes.c_void_p(self.lib.tp_world_new())

    def free_world(self, world):
        self.lib.tp_world_free(world)

    def sync(self, world, seed_raw, dimension, entries):
        return self.lib.tp_world_sync(world, seed_raw, dimension, entries, len(entries) // SYNC_ENTRY_SIZE)

    def block_update(self, world, x, y, z, state):
        return self.lib.tp_world_block_update(world, x, y, z, state)

    def fingerprint(self, world):
        """The board's terrainFingerprint for this world, or None if the library has none."""
        return self.lib.tp_world_fingerprint(world) if self.has_fingerprint else None

    def change_count(self, world):
        return self.lib.tp_world_change_count(world)

    def chunk(self, world, cx, cz):
        """The board's packets for this chunk, each with its VarInt length prefix."""
        n = self.lib.tp_chunk(world, cx, cz, self.buf, self.cap)
        if n < 0:
            raise RuntimeError("chunk %d,%d does not fit in %d bytes" % (cx, cz, self.cap))
        return ctypes.string_at(self.buf, n)

    def column_changes(self, world, cx, cz):
        """The world's block changes in chunk column cx, cz as sync entries."""
        n = self.lib.tp_world_column_changes(world, cx, cz, self.col_buf, self.col_cap)
        if n < 0:
            raise RuntimeError("column %d,%d: too many block changes" % (cx, cz))
        return ctypes.string_at(self.col_buf, n * SYNC_ENTRY_SIZE)


def split_packets(data):
    """Splits length-prefixed packets into a list of packet bodies."""
    out, pos = [], 0
    while pos < len(data):
        length, pos = read_varint(data, pos)
        if length is None or pos + length > len(data):
            raise ValueError("truncated packet in generated data")
        out.append(data[pos:pos + length])
        pos += length
    return out


# ------------------------------------------------------------ workers

# Worker pipe protocol (little-endian). Request: REQ + the column's sync
# entries. Reply: REP + payload (the framed packets, or an error message).
# A worker says it's ready with a reply for job 0.
REQ = struct.Struct("<IIBiiiI")    # job id, raw seed, dimension, cx, cz, threshold, entry count
REP = struct.Struct("<IBId")       # job id, status (0 ok, 1 error), payload length, build seconds
WORKER_DEPTH = 2                   # requests in a worker's pipe at once (one building, one waiting)
CACHE_ENTRY_OVERHEAD = 300         # bytes of Python objects per cached chunk, roughly


def read_exact(f, n):
    data = b""
    while len(data) < n:
        part = f.read(n - len(data))
        if not part:
            return None
        data += part
    return data


def worker_fault(cx, cz):
    """Test hook (TP_FAULT=crash:CX,CZ / fail:CX,CZ / slow:MS): the
    hardening tests make a worker die, fail or lag. Unset in production."""
    spec = os.environ.get("TP_FAULT")
    if not spec:
        return
    kind, _, arg = spec.partition(":")
    if kind == "slow":
        time.sleep(int(arg) / 1000)
    elif arg == "%d,%d" % (cx, cz):
        if kind == "crash":
            os._exit(70)
        if kind == "fail":
            raise RuntimeError("TP_FAULT")


def worker_main(lib_path, nice):
    """--worker: builds chunks for the proxy, one at a time, over stdin/stdout."""
    signal.signal(signal.SIGINT, signal.SIG_IGN)   # the proxy stops us by closing the pipe
    # The replies get their own descriptor: anything printed (also by the
    # board's C code) goes to stderr, the journal
    out = os.fdopen(os.dup(1), "wb")
    os.dup2(2, 1)
    logging.basicConfig(level=logging.INFO, stream=sys.stderr,
                        format="%(asctime)s %(levelname)s worker " + str(os.getpid()) + ": %(message)s")
    try:
        os.nice(nice)
    except (OSError, AttributeError):
        pass
    try:
        terrain = Terrain(lib_path)
        if not terrain.has_columns:
            raise RuntimeError("no tp_world_column_changes (built from older sources)")
    except Exception as exc:
        LOG.error("terrain library %s not usable: %s", lib_path, exc)
        return 3
    world = terrain.new_world()
    inp = sys.stdin.buffer
    out.write(REP.pack(0, 0, 0, 0.0))
    out.flush()
    while True:
        head = read_exact(inp, REQ.size)
        if head is None:
            return 0
        job, seed, dim, cx, cz, threshold, n = REQ.unpack(head)
        entries = read_exact(inp, n * SYNC_ENTRY_SIZE) if n else b""
        if entries is None:
            return 0
        t = time.perf_counter()
        try:
            worker_fault(cx, cz)
            if terrain.sync(world, seed, dim, entries) != 0:
                raise RuntimeError("column block changes didn't fit")
            raw = terrain.chunk(world, cx, cz)
            payload = b"".join(frame_body(body, threshold) for body in split_packets(raw))
            status = 0
        except Exception as exc:
            payload = repr(exc).encode("utf-8", "replace")
            status = 1
        out.write(REP.pack(job, status, len(payload), time.perf_counter() - t))
        out.write(payload)
        out.flush()


class GenError(Exception):
    """A chunk the workers couldn't build."""


class Job:
    __slots__ = ("id", "key", "params", "future", "owners", "crashes", "sent_at")

    def __init__(self, job_id, key, params, future, owner):
        self.id, self.key, self.params, self.future = job_id, key, params, future
        self.owners = {owner} if owner is not None else set()
        self.crashes = 0
        self.sent_at = 0.0


class Worker:
    def __init__(self, index):
        self.index = index
        self.proc = None
        self.alive = False            # said it's ready, not exited since
        self.inflight = {}            # job id -> Job
        self.failures = 0             # exits in a row, for the restart backoff


class GenPool:
    """Chunk generation in worker processes, with a shared chunk cache.

    Connections ask for a chunk by key (seed, dimension, cx, cz, threshold,
    column block changes): the same chunk asked twice is built once. Each
    connection has its own queue and the workers take from the queues in
    turn, so one player's join doesn't hold up everyone else's chunks."""

    def __init__(self, lib_path, size, nice, cache_bytes):
        self.lib_path, self.nice = lib_path, nice
        self.workers = [Worker(i) for i in range(size)]
        self.queues = collections.OrderedDict()   # owner -> deque of Jobs, in turn order
        self.jobs = {}                # key -> queued or running Job
        self.cache = collections.OrderedDict()    # key -> framed packets, least recently used first
        self.cache_bytes = 0
        self.cache_max = cache_bytes
        self.suspect = set()          # keys whose job was running when a worker died
        self.spec = collections.OrderedDict()     # owner -> [(key, params)] worth having, nearest last
        self.next_id = 1
        self.closed = False
        self.built = self.failed = self.exits = self.hits = self.misses = self.speculated = 0
        self.build_seconds = 0.0

    # ---------------------------------------------------------- workers

    def usable(self):
        return any(w.alive for w in self.workers)

    async def start(self, timeout=10.0):
        """Starts the workers; True once at least one is ready."""
        asyncio.ensure_future(self.watchdog())
        for w in self.workers:
            await self.spawn(w)
        deadline = time.monotonic() + timeout
        while self.workers and not all(w.alive for w in self.workers) and time.monotonic() < deadline:
            await asyncio.sleep(0.05)
        return self.usable()

    async def spawn(self, w):
        if self.closed:
            return
        cmd = [sys.executable, "-I", os.path.abspath(__file__), "--worker", "--lib", self.lib_path,
               "--worker-nice", str(self.nice)]
        try:
            proc = await asyncio.create_subprocess_exec(*cmd, stdin=asyncio.subprocess.PIPE,
                                                        stdout=asyncio.subprocess.PIPE)
        except Exception as exc:
            LOG.error("worker %d: can't start (%r)", w.index, exc)
            self.restart_later(w)
            return
        w.proc = proc
        asyncio.ensure_future(self.read_loop(w, proc))

    async def watchdog(self):
        """Kills a worker stuck on a chunk (read_loop then restarts it)."""
        while not self.closed:
            await asyncio.sleep(1.0)
            now = time.monotonic()
            for w in self.workers:
                if not w.alive or not w.inflight or w.proc is None:
                    continue
                # Requests are answered in order: the oldest is being built
                oldest = min(job.sent_at for job in w.inflight.values())
                if now - oldest > JOB_TIMEOUT and w.proc.returncode is None:
                    LOG.error("worker %d (pid %d) stuck on a chunk for %.0f s: killing it", w.index, w.proc.pid,
                              now - oldest)
                    try:
                        w.proc.kill()
                    except ProcessLookupError:
                        pass

    def restart_later(self, w):
        w.failures += 1
        delay = min(WORKER_BACKOFF_MAX, 2.0 ** (w.failures - 1))
        asyncio.get_running_loop().call_later(delay, lambda: asyncio.ensure_future(self.spawn(w)))

    async def read_loop(self, w, proc):
        stdout = proc.stdout
        try:
            job_id, _status, n, _dt = REP.unpack(await stdout.readexactly(REP.size))
            if job_id != 0 or n:
                raise ValueError("bad hello")
            w.alive = True
            LOG.info("worker %d ready (pid %d)", w.index, proc.pid)
            self.dispatch()
            while True:
                job_id, status, n, dt = REP.unpack(await stdout.readexactly(REP.size))
                payload = await stdout.readexactly(n) if n else b""
                job = w.inflight.pop(job_id, None)
                if job is not None:
                    w.failures = 0
                    self.finish(job, status, payload, dt)
                self.dispatch()
        except asyncio.CancelledError:
            raise
        except Exception as exc:   # EOF (the worker exited) or garbage
            reason = exc
        w.alive = False
        if proc.returncode is None:
            try:
                proc.kill()
            except ProcessLookupError:
                pass
        try:
            await asyncio.wait_for(proc.wait(), 5)
        except Exception:
            pass
        if self.closed:
            return
        self.exits += 1
        lost = list(w.inflight.values())
        w.inflight.clear()
        LOG.error("worker %d (pid %d) exited (code %s, %r) with %d chunk(s) in progress", w.index, proc.pid,
                  proc.returncode, reason, len(lost))
        for job in lost:
            job.crashes += 1
            if len(self.suspect) < 10000:
                self.suspect.add(job.key)
            if job.crashes >= 2:
                self.drop(job, GenError("a worker died building it, twice"))
            else:
                self.enqueue(job, front=True)
        self.restart_later(w)
        if not self.usable():
            # Nobody to build them: the connections build their chunks
            # themselves until a worker is back
            for q in list(self.queues.values()):
                for job in list(q):
                    self.drop(job, GenError("no worker running"))
            self.queues.clear()
        self.dispatch()

    def dispatch(self):
        while (self.queues or self.spec) and not self.closed:
            w = min((w for w in self.workers if w.alive), key=lambda w: len(w.inflight), default=None)
            if w is None or len(w.inflight) >= WORKER_DEPTH:
                return
            job = self.next_job()
            if job is None:
                # Nobody waits: an idle worker builds a chunk worth having
                if w.inflight or not self.spec:
                    return
                owner, offers = next(iter(self.spec.items()))
                self.spec.move_to_end(owner)
                key, params = offers.pop()
                if not offers:
                    del self.spec[owner]
                if key in self.cache or key in self.jobs:
                    continue
                job = Job(self.next_id, key, params, asyncio.get_running_loop().create_future(), None)
                self.next_id = (self.next_id % 0xFFFFFFFE) + 1
                self.jobs[key] = job
                self.speculated += 1
            seed, dim, cx, cz, threshold, entries = job.params
            job.sent_at = time.monotonic()
            w.inflight[job.id] = job
            try:
                w.proc.stdin.write(REQ.pack(job.id, seed, dim, cx, cz, threshold, len(entries) // SYNC_ENTRY_SIZE)
                                   + entries)
            except Exception:
                pass   # it's gone: read_loop sees the EOF and puts the job back

    def next_job(self):
        """The first job of the next queue in turn."""
        while self.queues:
            owner, q = next(iter(self.queues.items()))
            self.queues.move_to_end(owner)
            if q:
                job = q.popleft()
                if not q:
                    del self.queues[owner]
                return job
            del self.queues[owner]
        return None

    def enqueue(self, job, front=False):
        owner = next(iter(job.owners), None)
        if owner is None:
            self.drop(job, None)
            return
        q = self.queues.get(owner)
        if q is None:
            q = self.queues[owner] = collections.deque()
        if front:
            q.appendleft(job)
        else:
            q.append(job)

    def drop(self, job, exc):
        """Ends a job without a result: exc for its connections, or None to cancel."""
        if self.jobs.get(job.key) is job:
            del self.jobs[job.key]
        if job.future.done():
            return
        if exc is None or not job.owners:
            job.future.cancel()
        else:
            self.failed += 1
            job.future.set_exception(exc)

    def finish(self, job, status, payload, dt):
        if self.jobs.get(job.key) is job:
            del self.jobs[job.key]
        self.build_seconds += dt
        if status == 0:
            self.built += 1
            self.suspect.discard(job.key)
            self.cache_put(job.key, payload)
            if not job.future.done():
                job.future.set_result((payload, dt))
        else:
            msg = payload.decode("utf-8", "replace")
            LOG.error("chunk %d,%d (dimension %d): %s", job.params[2], job.params[3], job.params[1], msg)
            self.drop(job, GenError(msg))

    # ---------------------------------------------------------- requests

    def request(self, owner, key, params, front=False):
        """A future for (framed packets, build seconds) of this chunk."""
        job = self.jobs.get(key)
        if job is not None:
            job.owners.add(owner)
            return job.future
        job = Job(self.next_id, key, params, asyncio.get_running_loop().create_future(), owner)
        self.next_id = (self.next_id % 0xFFFFFFFE) + 1
        self.jobs[key] = job
        self.misses += 1
        self.enqueue(job, front)
        self.dispatch()
        return job.future

    def speculate(self, owner, offers):
        """Chunks idle workers may build into the cache for this owner,
        [(key, params)] with the most wanted last (replaces its last offers)."""
        if self.cache_max <= 0:
            return
        offers = [o for o in offers[-SPECULATE_MAX:] if o[0] not in self.cache and o[0] not in self.jobs]
        self.spec.pop(owner, None)
        if offers:
            self.spec[owner] = offers
            self.dispatch()

    def forget(self, owner):
        """The connection is gone or starts over: its waiting jobs go (the
        ones being built still go into the cache)."""
        self.spec.pop(owner, None)
        q = self.queues.pop(owner, None)
        for job in list(self.jobs.values()):
            job.owners.discard(owner)
        if q:
            for job in q:
                if job.owners:
                    self.enqueue(job)
                else:
                    self.drop(job, None)

    # ------------------------------------------------------------- cache

    def cache_get(self, key):
        data = self.cache.get(key)
        if data is not None:
            self.cache.move_to_end(key)
            self.hits += 1
        return data

    def cache_put(self, key, data):
        if self.cache_max <= 0 or key in self.cache:
            return
        self.cache[key] = data
        self.cache_bytes += len(data) + CACHE_ENTRY_OVERHEAD
        while self.cache_bytes > self.cache_max and self.cache:
            _, old = self.cache.popitem(last=False)
            self.cache_bytes -= len(old) + CACHE_ENTRY_OVERHEAD

    # ------------------------------------------------------------- misc

    def stats_line(self):
        return ("pool: workers %d/%d up, queued %d, building %d, built %d (%.1f s), failed %d, worker exits %d, "
                "cache %d chunks %.1f MB, hits %d, misses %d, speculated %d" % (
                    sum(w.alive for w in self.workers), len(self.workers),
                    sum(len(q) for q in self.queues.values()), sum(len(w.inflight) for w in self.workers),
                    self.built, self.build_seconds, self.failed, self.exits, len(self.cache),
                    self.cache_bytes / 1e6, self.hits, self.misses, self.speculated))

    def close(self):
        self.closed = True
        self.spec.clear()
        for w in self.workers:
            w.alive = False
            if w.proc is not None and w.proc.returncode is None:
                try:
                    w.proc.stdin.close()
                except Exception:
                    pass

# ---------------------------------------------------------- connection

class Stats:
    def __init__(self):
        self.board_bytes = 0          # board -> proxy
        self.velocity_bytes = 0       # proxy -> Velocity
        self.upstream_bytes = 0       # Velocity -> board
        self.injected_chunks = 0
        self.injected_bytes = 0       # framed bytes of injected packets
        self.dropped_board_chunks = 0
        self.dropped_board_bytes = 0
        self.gen_seconds = 0.0
        self.syncs = 0
        self.block_updates = 0
        self.verified = 0
        self.mismatches = 0
        self.cache_hits = 0           # chunks from the shared cache, or built once for several players
        self.worker_chunks = 0        # chunks a worker built for us
        self.chunk_errors = 0


class Connection:
    next_id = 1

    def __init__(self, proxy, v_reader, v_writer):
        self.proxy = proxy
        self.terrain = proxy.terrain
        self.pool = proxy.pool
        self.view = proxy.view_distance
        self.id = Connection.next_id
        Connection.next_id += 1
        self.v_reader, self.v_writer = v_reader, v_writer
        self.b_reader = self.b_writer = None
        self.state = S_HANDSHAKE
        self.threshold = -1           # set by the board's Set Compression
        self.stats = Stats()
        self.t0 = time.monotonic()
        self.name = "?"
        # Terrain
        self.world = None
        self.world_dim = None
        self.world_seed = None
        self.board_view = self.client_view = None
        self.serving = False          # we send the chunks (the board was answered)
        self.pending_verify = False   # synced: waiting for the board's first chunk to compare
        self.center = None            # (cx, cz) of the last Set Center Chunk
        self.need_center = True       # waiting for a Set Center Chunk after a reset
        self.sent = set()             # chunks the client has from us
        self.pending = {}             # chunk -> (cache key, epoch) asked of the workers
        self.failed = {}              # chunk -> (attempts, time to try again)
        self.epoch = 0                # +1 when the client starts over (results for before are dropped)
        self.local_warned = False
        self.spec_done = None         # (center, epoch) the ring was last offered for
        self.moves = collections.deque()   # (time, x, z) from the player's movement packets
        self.wake = asyncio.Event()
        self.closed = False
        self.first_chunk_time = None
        self.full_view_time = None
        # Skins
        self.fwd_uuid = self.fwd_props = None   # from Velocity's LEGACY handshake
        self.uuid = None              # the board's UUID for this player (Login Success)
        self.profile = None
        self.own_entity = None        # entity id from Login (play)
        self.player_entities = {}     # uuid -> entity id of players the board spawned here

    def log(self, level, msg, *args):
        LOG.log(level, "[%d %s] " + msg, self.id, self.name, *args)

    # -------------------------------------------------------- framing

    def frame(self, body):
        """One packet body framed for Velocity (see frame_body)."""
        return frame_body(body, self.threshold)

    def write_velocity(self, data):
        self.stats.velocity_bytes += len(data)
        self.v_writer.write(data)

    def write_board(self, body):
        """Injects a serverbound packet (always small, so uncompressed)."""
        if self.threshold < 0:
            data = enc_varint(len(body)) + body
        else:
            data = enc_varint(len(body) + 1) + b"\x00" + body
        self.b_writer.write(data)

    # ------------------------------------------------------------ run

    async def run(self):
        peer = self.v_writer.get_extra_info("peername")
        try:
            self.b_reader, self.b_writer = await asyncio.open_connection(*self.proxy.backend)
        except OSError as exc:
            self.log(logging.WARNING, "backend %s:%d unreachable: %s", *self.proxy.backend, exc)
            self.v_writer.close()
            return
        self.log(logging.INFO, "connected from %s", peer)
        tasks = [asyncio.ensure_future(self.upstream()), asyncio.ensure_future(self.downstream())]
        feeder = asyncio.ensure_future(self.feeder())
        try:
            done, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
            for t in done:
                exc = t.exception()
                if exc is not None:   # a reset connection, or a frame we won't take
                    self.log(logging.INFO, "connection ended: %r", exc)
        finally:
            self.closed = True
            self.wake.set()
            for t in tasks + [feeder]:
                t.cancel()
            for w in (self.v_writer, self.b_writer):
                try:
                    w.close()
                except Exception:
                    pass
            if self.pool is not None:
                self.pool.forget(self)
            self.pending.clear()
            if self.world is not None:
                self.terrain.free_world(self.world)
                self.world = None
            profiles = self.proxy.profiles
            if self.uuid is not None and self.uuid in profiles and profiles[self.uuid].conn is self:
                del profiles[self.uuid]
            self.log_summary()

    def log_summary(self):
        s = self.stats
        if self.state < S_LOGIN:
            return
        self.log(logging.INFO,
                 "closed after %.1f s: board->proxy %d B, proxy->Velocity %d B, injected %d chunks (%d B, "
                 "gen %.2f s), dropped %d board chunk packets (%d B), syncs %d, block updates %d, "
                 "verified %d, MISMATCHES %d, first chunk %s, full view %s, cache hits %d, worker chunks %d, "
                 "chunk errors %d",
                 time.monotonic() - self.t0, s.board_bytes, s.velocity_bytes, s.injected_chunks,
                 s.injected_bytes, s.gen_seconds, s.dropped_board_chunks, s.dropped_board_bytes, s.syncs,
                 s.block_updates, s.verified, s.mismatches,
                 "%.2f s" % self.first_chunk_time if self.first_chunk_time is not None else "-",
                 "%.2f s" % self.full_view_time if self.full_view_time is not None else "-",
                 s.cache_hits, s.worker_chunks, s.chunk_errors)

    # ------------------------------------------- Velocity -> board

    async def upstream(self):
        buf = bytearray()
        while True:
            data = await self.v_reader.read(65536)
            if not data:
                return
            self.stats.upstream_bytes += len(data)
            if self.state == S_STATUS:
                self.b_writer.write(data)
                continue
            buf += data
            # Forward complete frames only, so injected packets land between frames
            pos, end = 0, 0
            while True:
                length, p = read_varint(buf, pos)
                if length is not None and not 0 <= length <= MAX_FRAME:
                    raise ValueError("Velocity sent a %d-byte frame" % length)
                if length is None or p + length > len(buf):
                    break
                if self.state == S_HANDSHAKE:
                    plain = self.handshake(bytes(buf[p:p + length]))
                    if plain is not None:   # forwarding data stripped
                        buf[pos:p + length] = enc_varint(len(plain)) + plain
                        length, p = read_varint(buf, pos)
                elif self.state in (S_CONFIG, S_PLAY):
                    if self.profile is not None:
                        self.client_packet(buf, p, p + length)
                    if self.state == S_PLAY and self.serving:
                        self.track_movement(buf, p, p + length)
                pos = end = p + length
                if self.state == S_STATUS:
                    end = len(buf)
                    break
            if end:
                self.b_writer.write(bytes(buf[:end]))
                del buf[:end]
            await self.b_writer.drain()

    def handshake(self, body):
        """Sets the state from the intent. Returns the handshake without
        Velocity's LEGACY forwarding data (remembered), or None to forward
        it as it is."""
        plain = None
        try:
            pid, p = read_varint(body, 0)
            if pid != 0:
                self.state = S_LOGIN
                return None
            _proto, astart = read_varint(body, p)
            alen, a = read_varint(body, astart)
            address = body[a:a + alen]
            p = a + alen + 2
            nxt, p = read_varint(body, p)
            if b"\0" in address:
                try:
                    host, self.fwd_uuid, self.fwd_props = parse_legacy_forwarding(address)
                except Exception as exc:
                    self.log(logging.WARNING, "forwarding data not understood (%r): no skin", exc)
                    host = address.split(b"\0", 1)[0]
                plain = body[:astart] + enc_string(host) + body[a + alen:]
        except Exception:
            nxt = 2
        self.state = S_STATUS if nxt == 1 else S_LOGIN
        return plain

    def client_packet(self, buf, p, end):
        """Velocity -> board packet in config/play: picks up the skin layers
        from Client Information (never compressed: under the threshold)."""
        q = p
        if self.threshold >= 0:
            data_len, q = read_varint(buf, q)
            if data_len:
                return
        pid, q = read_varint(buf, q)
        if pid != (SB_CONFIG_CLIENT_INFORMATION if self.state == S_CONFIG else SB_PLAY_CLIENT_INFORMATION):
            return
        try:
            n, q = read_varint(buf, q)
            q += n + 1                     # locale, view distance
            _, q = read_varint(buf, q)     # chat mode
            q += 1                         # chat colors
            if q >= end:
                return
            parts = buf[q]
        except Exception:
            return
        old = self.profile.skin_parts
        self.profile.skin_parts = parts
        if old is not None and old != parts and self.state == S_PLAY:
            self.broadcast_skin_parts()

    def track_movement(self, buf, p, end):
        """Velocity -> board Set Player Position (and Rotation): remembers
        where the player is and wakes the feeder when they enter a chunk."""
        q = p
        if self.threshold >= 0:
            data_len, q = read_varint(buf, q)
            if data_len:
                return
        pid, q = read_varint(buf, q)
        if pid not in (SB_PLAY_MOVE_POS, SB_PLAY_MOVE_POS_ROT) or q + 24 > end:
            return
        x, _y, z = struct.unpack_from(">ddd", buf, q)
        if not (abs(x) < 3e7 and abs(z) < 3e7):   # also NaN
            return
        now = time.monotonic()
        moves = self.moves
        if moves:
            _t, lx, lz = moves[-1]
            if (x - lx) ** 2 + (z - lz) ** 2 > 16 * 16:
                moves.clear()               # a teleport, not movement
            old = (math.floor(lx) >> 4, math.floor(lz) >> 4)
        else:
            old = None
        moves.append((now, x, z))
        while len(moves) > 2 and now - moves[1][0] >= VELOCITY_WINDOW:
            moves.popleft()
        if old != (math.floor(x) >> 4, math.floor(z) >> 4):
            self.wake.set()

    def player_motion(self):
        """(x, z) of the player in chunks and their velocity in chunks per
        second, or None before any movement packet."""
        if not self.moves:
            return None
        t1, x1, z1 = self.moves[-1]
        t0, x0, z0 = self.moves[0]
        vx = vz = 0.0
        if t1 - t0 >= 0.1 and time.monotonic() - t1 < 0.5:
            vx, vz = (x1 - x0) / (t1 - t0) / 16, (z1 - z0) / (t1 - t0) / 16
        return x1 / 16, z1 / 16, vx, vz

    def broadcast_skin_parts(self):
        """The player changed their skin layers: tell everyone who sees them."""
        parts = self.profile.skin_parts
        for conn in list(self.proxy.connections):
            if conn.closed or conn.state != S_PLAY:
                continue
            eid = conn.own_entity if conn is self else conn.player_entities.get(self.uuid)
            if eid is not None:
                conn.write_velocity(conn.frame(skin_parts_packet(eid, parts)))

    # ------------------------------------------- board -> Velocity

    async def downstream(self):
        buf = bytearray()
        while True:
            data = await self.b_reader.read(262144)
            if not data:
                return
            self.stats.board_bytes += len(data)
            if self.state in (S_HANDSHAKE, S_STATUS):
                self.write_velocity(data)
                await self.v_writer.drain()
                continue
            buf += data
            pos = 0
            out = []
            while True:
                length, p = read_varint(buf, pos)
                if length is not None and not 0 <= length <= MAX_FRAME:
                    raise ValueError("the board sent a %d-byte frame" % length)
                if length is None or p + length > len(buf):
                    break
                raw = bytes(buf[pos:p + length])
                frame_body = buf[p:p + length]
                pos = p + length
                try:
                    replaced = self.board_packet(raw, frame_body)
                except Exception as exc:   # never kick a player over our own parsing
                    self.log(logging.ERROR, "board packet not understood (%r), forwarded as is", exc)
                    replaced = None
                if replaced is None:
                    out.append(raw)
                else:
                    out.extend(replaced)
                if self.state in (S_HANDSHAKE, S_STATUS):
                    break
            if pos:
                del buf[:pos]
            if out:
                self.write_velocity(b"".join(out))
            if self.state == S_STATUS and buf:
                self.write_velocity(bytes(buf))
                buf.clear()
            await self.v_writer.drain()

    def decode_body(self, frame_body):
        """The packet (id + data) inside a frame."""
        if self.threshold < 0:
            return bytes(frame_body)
        data_len, p = read_varint(frame_body, 0)
        if data_len == 0:
            return bytes(frame_body[p:])
        body = zlib.decompress(bytes(frame_body[p:]))
        if len(body) != data_len:
            raise ValueError("compressed packet inflates to %d, claims %d" % (len(body), data_len))
        return body

    def board_packet(self, raw, frame_body):
        """Looks at one board packet. Returns None to forward it unchanged, or
        a list of byte strings to send instead (empty list = drop)."""
        # Cheap peek at the packet id without inflating big packets we don't need
        if self.threshold >= 0:
            data_len, p = read_varint(frame_body, 0)
            if data_len == 0:
                pid, _ = read_varint(frame_body, p)
            else:
                pid = None   # compressed: inflate below if we care
        else:
            pid, _ = read_varint(frame_body, 0)

        if self.state == S_LOGIN:
            body = self.decode_body(frame_body)
            pid, p = read_varint(body, 0)
            if pid == CB_LOGIN_SET_COMPRESSION:
                self.threshold, _ = read_varint(body, p)
                return [raw]   # sent with the old framing; everything after uses the new one
            if pid == CB_LOGIN_SUCCESS:
                try:
                    p2 = p + 16
                    nlen, p2 = read_varint(body, p2)
                    self.name = body[p2:p2 + nlen].decode("utf-8", "replace")
                except Exception:
                    pass
                self.state = S_CONFIG
                self.on_login_success(bytes(body[p:p + 16]))
            return None
        if self.state == S_CONFIG:
            if pid == CB_CONFIG_FINISH:
                self.state = S_PLAY
            return None
        if self.state != S_PLAY:
            return None

        interesting = (CB_PLAY_BLOCK_UPDATE, CB_PLAY_CUSTOM_PAYLOAD, CB_PLAY_GAME_EVENT, CB_PLAY_CHUNK,
                       CB_PLAY_LIGHT, CB_PLAY_LOGIN, CB_PLAY_RESPAWN, CB_PLAY_SET_CENTER, CB_PLAY_START_CONFIG,
                       CB_PLAY_PLAYER_INFO_UPDATE, CB_PLAY_ADD_ENTITY)
        if pid is not None and pid not in interesting:
            return None
        body = self.decode_body(frame_body)
        pid, p = read_varint(body, 0)

        # Skins
        if pid == CB_PLAY_PLAYER_INFO_UPDATE:
            new = self.add_textures(body, p)
            return None if new is None else [self.frame(new)]
        if pid == CB_PLAY_ADD_ENTITY:
            eid, q = read_varint(body, p)
            uid = bytes(body[q:q + 16])
            etype, _ = read_varint(body, q + 16)
            if etype != ENTITY_TYPE_PLAYER:
                return None
            self.player_entities[uid] = eid
            prof = self.proxy.profiles.get(uid)
            if prof is None or prof.skin_parts is None:
                return None
            return [raw, self.frame(skin_parts_packet(eid, prof.skin_parts))]
        if pid in (CB_PLAY_LOGIN, CB_PLAY_RESPAWN):
            if pid == CB_PLAY_LOGIN:
                (self.own_entity,) = struct.unpack_from(">i", body, p)
            self.player_entities.clear()   # a new world: the board spawns everyone again
            out = self.terrain_packet(raw, body, p, pid)
            if self.profile is not None and self.profile.skin_parts is not None and self.own_entity is not None:
                # The player's own layers come from the server too
                out = ([raw] if out is None else out) + [
                    self.frame(skin_parts_packet(self.own_entity, self.profile.skin_parts))]
            return out
        return self.terrain_packet(raw, body, p, pid)

    def on_login_success(self, uid):
        """The board accepted the player under `uid`: their skin goes with it."""
        self.uuid = uid
        if self.fwd_uuid is None:
            return   # no forwarding (Velocity mode NONE): no skin
        if self.fwd_uuid != uid:
            self.log(logging.WARNING, "the board uses UUID %s, Velocity forwarded %s: skin kept under the "
                     "board's", uid.hex(), self.fwd_uuid.hex())
        self.profile = Profile(self, self.fwd_props)
        self.proxy.profiles[uid] = self.profile
        self.log(logging.INFO, "profile %s: %s", uid.hex(), "textures" if self.fwd_props else "no textures")

    def add_textures(self, body, p):
        """Player Info Update with the forwarded textures in every add_player
        entry the board sent without properties. None if nothing changes."""
        actions = body[p]
        if not actions & 0x01:
            return None
        count, q = read_varint(body, p + 1)
        out, last, changed = [], 0, False
        profiles = self.proxy.profiles
        for i in range(count):
            uid = bytes(body[q:q + 16])
            nlen, q = read_varint(body, q + 16)
            q += nlen
            props_start = q
            pcount, q = skip_properties(body, q)
            prof = profiles.get(uid)
            if pcount == 0 and prof is not None and prof.props:
                out += [body[last:props_start], prof.props]
                last, changed = q, True
            if i + 1 < count:
                q = skip_info_actions(body, q, actions)
                if q is None:
                    return None
        if not changed:
            return None
        out.append(body[last:])
        return b"".join(bytes(x) for x in out)

    def terrain_packet(self, raw, body, p, pid):
        """board_packet for the terrain's play packets (body decoded)."""
        if pid == CB_PLAY_CUSTOM_PAYLOAD:
            clen, q = read_varint(body, p)
            if body[q:q + clen] == SYNC_CHANNEL:
                return self.on_sync(body[q + clen:])
            return None
        if pid == CB_PLAY_LOGIN:
            if self.terrain is None:
                return None
            return [self.frame(self.rewrite_login(body, p))]
        if pid == CB_PLAY_START_CONFIG:
            self.state = S_CONFIG
            self.reset_view()
            return None
        if self.world is None:
            return None
        if pid in (CB_PLAY_CHUNK, CB_PLAY_LIGHT):
            if pid == CB_PLAY_CHUNK and self.pending_verify:
                # The first chunk the board sends after a sync: if ours is the
                # same, take over (answer the board); if not, leave it to the board
                if self.verify_board_chunk(body, p):
                    self.pending_verify = False
                    self.serving = True
                    self.write_board(enc_varint(SB_PLAY_CUSTOM_PAYLOAD) + enc_varint(len(ACK_CHANNEL)) + ACK_CHANNEL)
                    self.wake.set()
                    cx, cz = struct.unpack_from(">ii", body, p)
                    self.stats.dropped_board_chunks += 1
                    self.stats.dropped_board_bytes += len(raw)
                    out = [self.make_chunk(cx, cz)]   # the same chunk, with its light (built here: rare)
                    if self.client_view != self.view:
                        out.insert(0, self.set_radius(self.view))
                    return out
                self.pending_verify = False
                self.log(logging.ERROR, "the board's terrain differs from ours: the board keeps sending "
                         "chunks on this connection (rebuild the proxy library from the flashed sources)")
                # The client sees as far as the board sends
                if self.client_view != self.board_view:
                    return [self.set_radius(self.board_view), raw]
                return None
            if not self.serving:
                return None
            # Sent by the board before our answer reached it: ours are the same
            self.stats.dropped_board_chunks += 1
            self.stats.dropped_board_bytes += len(raw)
            return []
        if pid == CB_PLAY_BLOCK_UPDATE:
            (pos,) = struct.unpack_from(">q", body, p)
            state, _ = read_varint(body, p + 8)
            x = pos >> 38
            z = (pos >> 12) & 0x3FFFFFF
            if z >= 1 << 25:
                z -= 1 << 26
            y = pos & 0xFFF
            if y >= 1 << 11:
                y -= 1 << 12
            r = self.terrain.block_update(self.world, x, y, z, state)
            self.stats.block_updates += 1
            if r < 0:
                self.log(logging.WARNING, "Block Update with unknown state %d at %d %d %d", state, x, y, z)
            return None
        if pid == CB_PLAY_RESPAWN:
            self.reset_view()
            dim, _ = read_varint(body, p)
            if dim != self.world_dim:
                # Another dimension without a sync (VM terrain switched off on
                # the board): the board sends the chunks
                self.serving = self.pending_verify = False
            return None
        if pid == CB_PLAY_GAME_EVENT:
            if body[p] == GAME_EVENT_WAIT_FOR_CHUNKS:
                self.reset_view()
            return None
        if pid == CB_PLAY_SET_CENTER:
            cx, q = read_varint(body, p)
            cz, q = read_varint(body, q)
            out = [raw]
            self.set_center(cx, cz)
            # The chunk under the player right behind it, like the board does
            # (from the cache, else first in line for the workers)
            if self.serving and (cx, cz) not in self.sent and (cx, cz) not in self.pending:
                data = self.take_chunk((cx, cz), front=True)
                if data is not None:
                    out.append(data)
            return out
        return None

    def rewrite_login(self, body, p):
        """Login (play) with our view distance instead of the board's."""
        q = p + 4 + 1                      # entity id, hardcore
        count, q = read_varint(body, q)
        for _ in range(count):             # dimension names
            n, q = read_varint(body, q)
            q += n
        _maxp, q = read_varint(body, q)
        start = q
        board_view, q = read_varint(body, q)
        self.board_view = board_view
        self.client_view = self.view
        return body[:start] + enc_varint(self.view) + body[q:]

    def set_radius(self, radius):
        """Set Chunk Cache Radius: the client's view distance."""
        self.client_view = radius
        return self.frame(enc_varint(CB_PLAY_SET_RADIUS) + enc_varint(radius))

    def on_sync(self, data):
        """A bareiron:sync from the board (consumed). Returns the packets to
        send Velocity in its place."""
        try:
            version = data[0]
            fingerprint = None
            if version == SYNC_VERSION:
                seed_raw, dimension, count = struct.unpack_from(">IBI", data, 1)
                start = 10
            elif version == SYNC_VERSION_FP:
                seed_raw, dimension, fingerprint, count = struct.unpack_from(">IBII", data, 1)
                start = 14
            else:
                # (version 1: a board from before 16-bit block IDs; it
                # keeps sending its own chunks)
                self.log(logging.WARNING, "unknown bareiron:sync version %d, passing through", version)
                return []
            entries = bytes(data[start:start + count * SYNC_ENTRY_SIZE])
            if len(entries) != count * SYNC_ENTRY_SIZE:
                raise ValueError("sync claims %d entries, has %d bytes" % (count, len(entries)))
        except Exception as exc:
            self.log(logging.WARNING, "bad bareiron:sync: %s", exc)
            return []
        self.stats.syncs += 1
        if self.terrain is None:
            return []   # no library: the board keeps sending chunks
        if self.world is None:
            self.world = self.terrain.new_world()
        if self.terrain.sync(self.world, seed_raw, dimension, entries) != 0:
            self.log(logging.WARNING, "block change list didn't fit")
        # The board stopped counting on us: it sends the next chunk itself,
        # which we check before answering (see board_packet)
        self.world_dim = dimension
        self.world_seed = seed_raw
        self.serving = False
        self.pending_verify = True
        self.reset_view()
        self.log(logging.INFO, "sync v%d: seed %d, dimension %d, %d block changes", version, seed_raw, dimension, count)
        if fingerprint is None:
            return []
        ours = self.terrain.fingerprint(self.world)
        if ours != fingerprint:
            # The board sends its own chunks when we don't answer; the first
            # one is still compared byte for byte (pending_verify)
            self.stats.mismatches += 1
            self.log(logging.ERROR, "the board's terrain fingerprint %08x differs from ours %s: the board sends "
                     "the chunks (rebuild the proxy library from the flashed sources)", fingerprint,
                     "%08x" % ours if ours is not None else "(none)")
            return []
        # Same terrain: take over now, the board builds no chunk at all
        self.stats.verified += 1
        self.pending_verify = False
        self.serving = True
        self.write_board(enc_varint(SB_PLAY_CUSTOM_PAYLOAD) + enc_varint(len(ACK_CHANNEL)) + ACK_CHANNEL)
        self.wake.set()
        return [self.set_radius(self.view)] if self.client_view != self.view else []

    # ------------------------------------------------------- chunks

    def reset_view(self):
        self.sent.clear()
        self.moves.clear()
        self.need_center = True
        self.full_view_time = None
        # Chunks asked for before are for the old view (or world): dropped
        # when they come back (they still go into the cache)
        self.epoch += 1
        self.pending.clear()
        self.failed.clear()
        if self.pool is not None:
            self.pool.forget(self)

    def set_center(self, cx, cz):
        self.center = (cx, cz)
        self.need_center = False
        keep = self.view + 2   # the client keeps view + 3 (ClientChunkCache)
        self.sent = {c for c in self.sent if max(abs(c[0] - cx), abs(c[1] - cz)) <= keep}
        if self.failed:
            self.failed = {c: v for c, v in self.failed.items() if max(abs(c[0] - cx), abs(c[1] - cz)) <= keep}
        self.wake.set()

    def wanted(self, c):
        """Whether chunk c is still one the feeder would send."""
        if self.center is None or self.need_center:
            return False
        return max(abs(c[0] - self.center[0]), abs(c[1] - self.center[1])) <= self.view + PREFETCH

    def chunk_key(self, cx, cz):
        """(cache key, the column's block changes as sync entries)."""
        entries = self.terrain.column_changes(self.world, cx, cz)
        ek = entries if len(entries) <= 70 else hashlib.blake2b(entries, digest_size=16).digest()
        return (self.world_seed, self.world_dim, cx, cz, self.threshold, ek), entries

    def account(self, c, data):
        """Chunk c's packets go to the client now (the caller writes them)."""
        self.stats.injected_chunks += 1
        self.stats.injected_bytes += len(data)
        self.sent.add(c)
        self.failed.pop(c, None)
        if self.first_chunk_time is None:
            self.first_chunk_time = time.monotonic() - self.t0

    def make_chunk(self, cx, cz):
        """Builds a chunk in this process (blocks the event loop: only when no
        worker runs, and for the v2 verify)."""
        t = time.perf_counter()
        packets = split_packets(self.terrain.chunk(self.world, cx, cz))
        data = b"".join(self.frame(body) for body in packets)
        self.stats.gen_seconds += time.perf_counter() - t
        if self.pool is not None and self.terrain.has_columns:
            self.pool.cache_put(self.chunk_key(cx, cz)[0], data)
        self.account((cx, cz), data)
        return data

    def take_chunk(self, c, front=False):
        """Chunk c's packets to send now (the caller writes them), or None
        once it's asked of the workers (chunk_done sends it) or failed."""
        cx, cz = c
        pool = self.pool
        if pool is None or not self.terrain.has_columns:
            return self.make_local(c)
        key, entries = self.chunk_key(cx, cz)
        data = pool.cache_get(key)
        if data is not None:
            self.stats.cache_hits += 1
            self.account(c, data)
            return data
        if pool.usable():
            if key in pool.jobs:
                self.stats.cache_hits += 1   # already being built (for someone else, or as idle work)
            fut = pool.request(self, key, (self.world_seed, self.world_dim, cx, cz, self.threshold, entries), front)
            self.pending[c] = (key, self.epoch)
            fut.add_done_callback(functools.partial(self.chunk_done, c, key, self.epoch))
            return None
        if key in pool.suspect:
            # It was being built when a worker died: not in this process
            self.chunk_failed(c, GenError("waiting for a worker (it crashed one)"))
            return None
        return self.make_local(c)

    def make_local(self, c):
        if not self.local_warned and self.pool is not None:
            self.local_warned = True
            self.log(logging.WARNING, "no worker running: building chunks in the proxy process")
        try:
            return self.make_chunk(*c)
        except Exception as exc:
            self.chunk_failed(c, exc)
            return None

    def chunk_done(self, c, key, epoch, fut):
        """A worker's answer for chunk c (asked by take_chunk)."""
        try:
            if self.pending.get(c) != (key, epoch):
                return   # dropped (the view started over) or asked again since
            del self.pending[c]
            self.wake.set()
            if fut.cancelled() or self.closed:
                return
            exc = fut.exception()
            if exc is not None:
                self.chunk_failed(c, exc)
                return
            data, dt = fut.result()
            self.stats.gen_seconds += dt
            self.stats.worker_chunks += 1
            if not self.serving or c in self.sent or not self.wanted(c):
                return
            if self.chunk_key(*c)[0] != key:
                return   # a block changed in it meanwhile: the feeder asks again
            self.account(c, data)
            self.write_velocity(data)
        except Exception as exc:
            self.log(logging.ERROR, "chunk %s: %r", c, exc)

    def chunk_failed(self, c, exc):
        self.stats.chunk_errors += 1
        attempts = self.failed.get(c, (0, 0))[0] + 1
        delay = min(CHUNK_RETRY_S, 0.25 * 2 ** (attempts - 1))
        self.failed[c] = (attempts, time.monotonic() + delay)
        self.log(logging.ERROR if attempts >= CHUNK_ATTEMPTS else logging.WARNING,
                 "chunk %d,%d failed (attempt %d): %s, trying again in %.2g s", c[0], c[1], attempts, exc, delay)
        self.wake.set()

    def next_missing(self):
        """The chunk to send next, or None when the client has them all.
        Candidates: the view square around the board's center, plus up to
        PREFETCH chunks beyond it on the side the player is heading to.
        Order: the 3x3 around the player first, then by distance from a
        point up to LOOKAHEAD_S of movement ahead of the player."""
        cx, cz = self.center
        view = self.view
        motion = self.player_motion()
        if motion is None:
            px, pz, vx, vz = cx + 0.5, cz + 0.5, 0.0, 0.0
        else:
            px, pz, vx, vz = motion
            # A position far from the board's center (just teleported):
            # order around the center until the board catches up
            if max(abs(math.floor(px) - cx), abs(math.floor(pz) - cz)) > PREFETCH:
                px, pz, vx, vz = cx + 0.5, cz + 0.5, 0.0, 0.0
        pcx, pcz = math.floor(px), math.floor(pz)
        ax, az = vx * LOOKAHEAD_S, vz * LOOKAHEAD_S
        ahead = math.hypot(ax, az)
        if ahead > LOOKAHEAD_MAX:
            ax, az = ax * LOOKAHEAD_MAX / ahead, az * LOOKAHEAD_MAX / ahead
        lx, lz = px + ax, pz + az
        # Prefetch: the view square of the chunk the player is heading into
        fx = pcx + max(-PREFETCH, min(PREFETCH, round(ax)))
        fz = pcz + max(-PREFETCH, min(PREFETCH, round(az)))
        x_lo, x_hi = min(cx, fx) - view, max(cx, fx) + view
        z_lo, z_hi = min(cz, fz) - view, max(cz, fz) + view
        sent, pending, failed = self.sent, self.pending, self.failed
        now = time.monotonic() if failed else 0.0
        best = best_key = None
        for x in range(x_lo, x_hi + 1):
            in_x = abs(x - cx) <= view
            far_x = abs(x - fx) <= view
            for z in range(z_lo, z_hi + 1):
                if (x, z) in sent or (x, z) in pending:
                    continue
                if failed and (x, z) in failed and failed[(x, z)][1] > now:
                    continue
                if not ((in_x and abs(z - cz) <= view) or (far_x and abs(z - fz) <= view)):
                    continue
                if max(abs(x - cx), abs(z - cz)) > view + PREFETCH:
                    continue
                if abs(x - pcx) <= 1 and abs(z - pcz) <= 1:
                    key = -1.0 + 0.1 * ((x - pcx) ** 2 + (z - pcz) ** 2)
                else:
                    key = (x + 0.5 - lx) ** 2 + (z + 0.5 - lz) ** 2
                if best_key is None or key < best_key:
                    best, best_key = (x, z), key
        return best

    def speculate(self):
        """Offers the pool the ring of chunks just past the view (once per center)."""
        ring = self.proxy.speculate
        state = (self.center, self.epoch)
        if not ring or self.pool is None or not self.terrain.has_columns or self.spec_done == state:
            return
        self.spec_done = state
        cx, cz = self.center
        lo, hi = self.view + 1, self.view + ring
        motion = self.player_motion()
        px, pz = (motion[0], motion[1]) if motion else (cx + 0.5, cz + 0.5)
        if motion:
            px, pz = px + motion[2] * LOOKAHEAD_S, pz + motion[3] * LOOKAHEAD_S
        ring_chunks = [(x, z) for x in range(cx - hi, cx + hi + 1) for z in range(cz - hi, cz + hi + 1)
                       if lo <= max(abs(x - cx), abs(z - cz)) and (x, z) not in self.sent]
        # The farthest first: the pool builds the newest offers first
        ring_chunks.sort(key=lambda c: -((c[0] + 0.5 - px) ** 2 + (c[1] + 0.5 - pz) ** 2))
        offers = []
        for x, z in ring_chunks:
            key, entries = self.chunk_key(x, z)
            offers.append((key, (self.world_seed, self.world_dim, x, z, self.threshold, entries)))
        self.pool.speculate(self, offers)

    def max_pending(self):
        workers = len(self.pool.workers) if self.pool is not None else 0
        return workers * PENDING_PER_WORKER + PENDING_EXTRA

    async def wait_wake(self, timeout=None):
        self.wake.clear()
        try:
            await asyncio.wait_for(self.wake.wait(), timeout)
        except asyncio.TimeoutError:
            pass

    async def feeder(self):
        """Sends the missing chunks of the view square, nearest first, while
        Velocity keeps up. A bug here is logged, never the end of the chunks."""
        while not self.closed:
            try:
                await self.feed_once()
            except asyncio.CancelledError:
                raise
            except Exception as exc:
                self.log(logging.ERROR, "chunk feeder: %r", exc)
                LOG.debug("traceback", exc_info=True)
                await asyncio.sleep(0.5)

    async def feed_once(self):
        if not self.serving or self.need_center or self.center is None:
            await self.wait_wake()
            return
        transport = self.v_writer.transport
        if transport.get_write_buffer_size() > WRITE_HIGH_WATER:
            await self.v_writer.drain()
            await asyncio.sleep(0.005)
            return
        if len(self.pending) >= self.max_pending():
            await self.wait_wake()
            return
        nxt = self.next_missing()
        if nxt is None:
            if not self.pending and self.full_view_time is None and not self.failed:
                self.full_view_time = time.monotonic() - self.t0
            if not self.pending:
                self.speculate()
            # Failed chunks come back after a while
            await self.wait_wake(0.25 if self.failed else None)
            return
        data = self.take_chunk(nxt)
        if data is not None:
            self.write_velocity(data)
        await asyncio.sleep(0)

    def verify_board_chunk(self, body, p):
        """Whether a Chunk Data packet from the board is the same as ours (logged)."""
        cx, cz = struct.unpack_from(">ii", body, p)
        try:
            ours = split_packets(self.terrain.chunk(self.world, cx, cz))[0]
        except Exception as exc:
            self.log(logging.ERROR, "verify %d,%d failed: %s", cx, cz, exc)
            return False
        if ours == bytes(body):
            self.stats.verified += 1
            self.log(logging.INFO, "verify: chunk %d,%d from the board matches ours (%d B)", cx, cz, len(ours))
            return True
        self.stats.mismatches += 1
        self.log(logging.ERROR, "verify: chunk %d,%d from the board DIFFERS from ours (%d vs %d B)",
                 cx, cz, len(body), len(ours))
        return False


class Proxy:
    def __init__(self, args):
        self.listen = parse_hostport(args.listen)
        self.backend = parse_hostport(args.backend)
        self.view_distance = args.view_distance
        self.terrain = None
        try:
            self.terrain = Terrain(args.lib)
            LOG.info("terrain library %s loaded, view distance %d", args.lib, self.view_distance)
        except Exception as exc:
            LOG.error("terrain library %s not usable (%s): pass-through only, the board sends chunks",
                      args.lib, exc)
        self.connections = set()
        self.profiles = {}            # board UUID -> Profile, for skins
        self.pool = None
        self.speculate = args.speculate
        if self.terrain is not None and self.terrain.has_columns:
            self.pool = GenPool(args.lib, args.workers, args.worker_nice, args.cache_mb * 1024 * 1024)
        elif self.terrain is not None:
            LOG.warning("terrain library has no tp_world_column_changes (built from older sources): "
                        "no workers, no chunk cache")

    async def handle(self, reader, writer):
        try:
            sock = writer.get_extra_info("socket")
            if sock is not None:
                import socket
                sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        except Exception:
            pass
        conn = Connection(self, reader, writer)
        self.connections.add(conn)
        try:
            await conn.run()
        except Exception as exc:
            conn.log(logging.ERROR, "connection failed: %r", exc)
            LOG.debug("traceback", exc_info=True)
        finally:
            self.connections.discard(conn)

    async def serve(self):
        if self.pool is not None:
            if self.pool.workers:
                ready = await self.pool.start()
                LOG.info("%d chunk worker(s) %s, chunk cache %d MB", len(self.pool.workers),
                         "ready" if ready else "NOT ready (chunks are built in this process until one is)",
                         self.pool.cache_max // (1024 * 1024))
            else:
                LOG.info("no chunk workers (--workers 0): chunks are built in this process, cache %d MB",
                         self.pool.cache_max // (1024 * 1024))
            asyncio.ensure_future(self.log_stats())
        server = await asyncio.start_server(self.handle, *self.listen)
        LOG.info("listening on %s:%d, backend %s:%d", *self.listen, *self.backend)
        try:
            async with server:
                await server.serve_forever()
        finally:
            if self.pool is not None:
                self.pool.close()

    async def log_stats(self):
        """A pool line now and then, when something happened."""
        last = None
        while True:
            await asyncio.sleep(STATS_INTERVAL)
            line = self.pool.stats_line()
            if line != last:
                LOG.info("%s, connections %d", line, len(self.connections))
                last = line


def parse_hostport(text):
    host, _, port = text.rpartition(":")
    return host or "127.0.0.1", int(port)


def main(argv=None):
    here = os.path.dirname(os.path.abspath(__file__))
    default_lib = os.path.join(here, "libbareiron_terrain.dylib" if sys.platform == "darwin"
                               else "libbareiron_terrain.so")
    env = os.environ.get
    parser = argparse.ArgumentParser(description="bareiron VM terrain proxy")
    parser.add_argument("--listen", default=env("TP_LISTEN", "127.0.0.1:25567"))
    parser.add_argument("--backend", default=env("TP_BACKEND", "127.0.0.1:25566"))
    parser.add_argument("--lib", default=env("TP_LIB", default_lib))
    parser.add_argument("--view-distance", type=int, default=int(env("TP_VIEW_DISTANCE", "6")))
    parser.add_argument("--log-level", default=env("TP_LOG_LEVEL", "INFO"))
    parser.add_argument("--workers", type=int, default=int(env("TP_WORKERS", "2")),
                        help="chunk worker processes (0: build chunks in the proxy process, as before)")
    parser.add_argument("--worker-nice", type=int, default=int(env("TP_WORKER_NICE", "10")),
                        help="niceness of the workers (Velocity and the forwarding come first)")
    parser.add_argument("--cache-mb", type=int, default=int(env("TP_CACHE_MB", "96")),
                        help="shared chunk cache size (0: none)")
    parser.add_argument("--speculate", type=int, default=int(env("TP_SPECULATE", "1")),
                        help="rings of chunks past the view idle workers build into the cache (0: none)")
    parser.add_argument("--worker", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    if args.worker:
        sys.exit(worker_main(args.lib, args.worker_nice))
    logging.basicConfig(level=getattr(logging, args.log_level.upper(), logging.INFO),
                        format="%(asctime)s %(levelname)s %(message)s", stream=sys.stdout)
    if not 2 <= args.view_distance <= 32:
        parser.error("view distance must be 2 to 32")
    if not 0 <= args.workers <= 16 or args.cache_mb < 0 or not 0 <= args.speculate <= 4:
        parser.error("workers must be 0 to 16, cache-mb 0 or more, speculate 0 to 4")
    try:
        asyncio.run(Proxy(args).serve())
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
