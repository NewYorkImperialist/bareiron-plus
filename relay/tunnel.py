#!/usr/bin/env python3
r"""bareiron tunnel relay (tunnel protocol v1, and the multiplexed link).

What this does
--------------
The bareiron Minecraft server runs on an ESP32 behind a home router, which
cannot accept connections from the internet. This relay runs on the public VM
(mc.jaydenlin.net) in front of Velocity. The ESP32 dials out to the relay and
leaves those TCP connections idle as "spares". When Velocity opens a backend
connection for a player, the relay hands it the oldest idle spare and pipes
the two together, so Velocity talks to the ESP32 as if it had connected to it.

The cloud firewall only lets TCP 25565 in, so players and the ESP32 share the
public port. The relay tells them apart by the first 4 bytes:

    player --> public :25565 --PROXY v1 + bytes--> Velocity 127.0.0.1:25577
                                                        | backend server
                                                        v
    ESP32  --> public :25565 "BIT1" (spare) <--pair-- backend 127.0.0.1:25566

Listeners
---------
public (default 0.0.0.0:25565)
    Reads the first 4 bytes, waiting at most 5 s. b"BIT1" starts the tunnel
    handshake below. Anything else (including fewer than 4 bytes after 5 s,
    even none) is a player or a scanner: the relay connects to Velocity
    (default 127.0.0.1:25577, which must have haproxy-protocol = true), sends
    a PROXY protocol v1 line with the client's real address
    "PROXY TCP4 <client ip> <local ip> <client port> <local port>\r\n"
    (TCP6 for real IPv6; IPv4-mapped IPv6 is sent as plain IPv4/TCP4), then
    the bytes already read, then pipes both ways.
backend (default 127.0.0.1:25566)
    Velocity's backend server address; Velocity connects once per player.
    The relay takes the newest idle spare (waiting up to 25 s for one), sends
    0x01 on it and pipes the two together. If no spare turns up in time, it
    closes Velocity's connection. If the spare dies before the ESP has sent a
    byte on it, the relay quietly moves Velocity's connection to another
    spare (see "Retry" below).

Tunnel protocol v1
------------------
Key: a 64-character ASCII hex string, read from the secret file (default
/etc/bareiron-tunnel/secret) with surrounding whitespace stripped. The HMAC
key is those 64 ASCII bytes as-is, NOT hex-decoded, so letter case matters.
HMAC is HMAC-SHA256 and "+" below is concatenation.

Handshake (the relay closes the connection unless this is done within 10 s of
connecting):
  1. ESP -> relay, 20 bytes: b"BIT1" + esp_nonce (16 random bytes)
  2. relay -> ESP, 48 bytes: relay_nonce (16 random bytes)
                             + HMAC(key, b"vm" + esp_nonce + relay_nonce)
  3. The ESP verifies that, then
     ESP -> relay, 32 bytes: HMAC(key, b"esp" + relay_nonce + esp_nonce)
  4. The relay checks it in constant time. On a mismatch it logs a warning
     and closes; otherwise the connection is now an authenticated idle spare.

Test vector: key = "0123456789abcdef" four times (64 ASCII bytes),
esp_nonce = 00 01 02 .. 0f, relay_nonce = 10 11 12 .. 1f:
  step 2 HMAC = 63d7c4cc3bda401c54a78231214809c584570b790f616bb2e6563820cc5a9148
  step 3 HMAC = 5d97cb794c8faa5b73245726ffda85ea3c8f3bd590b669f637b96c4ae56de764

Idle spare: each side sends one 0x00 byte whenever it has sent nothing on the
spare for a while (relay 8 s, ESP 8 s; both 20 s before 2026-11-27) and closes
it after hearing nothing for 60 s (ESP: 25 s since 2026-11-27). A
0x00 received while idle is a keepalive. (The relay also sends one extra 0x00
to the other idle spares whenever a new spare registers; see add_spare.) Any
other byte on an idle spare is a protocol error, and the relay closes it.

Pairing: the relay sends one 0x01 byte, then pipes raw bytes between the
Velocity backend connection and the spare in both directions. It never sends
a keepalive on that connection again. Velocity's first bytes (handshake and
login start) follow the 0x01 at once, often in the same TCP segment, so the
ESP must hand whatever follows the 0x01 to Minecraft. The ESP may have sent
0x00 keepalives just before it read the 0x01, so in the ESP -> Velocity
direction the relay drops 0x00 bytes until the first non-zero byte (the first
real byte is a Minecraft packet-length VarInt, never 0) and forwards
everything raw after it.

Retry: spares left over from before an ESP reboot are dead, and the relay
cannot tell until it uses one: the ESP's new TCP stack answers the 0x01 with
a reset. So until the ESP's first non-zero byte reaches Velocity, the relay
keeps a copy of everything Velocity has sent (up to 256 KB; past that it stops
copying and gives up on retrying). If the spare closes, resets or fails
before that byte, the relay puts Velocity's connection back in the queue for
the next spare and sends that spare 0x01 plus everything Velocity has sent so
far, so the live spare gets each byte exactly once and Velocity never
notices. All of this stays inside the same 10 s, counted from Velocity's
connect. After the ESP's first byte the session is live, and a dead spare
simply closes Velocity's connection.

Spare order: the relay hands out the newest idle spare first. A reboot makes
every older spare dead at the same moment, and newest-first skips them without
having to detect the reboot. The newest spare has also just proven itself
with a fresh handshake; older ones are kept alive by keepalives, so being old
earns no extra trust. When over the limit of 8 idle spares, the relay closes
the oldest.

The ESP keeps 2 spares connected and reconnects with backoff on failure.

Multiplexed link ("VM network fan-out", firmware built without
TUNNEL_LEGACY_SPARES)
------------------------------------------------------------------------
Instead of spares, the ESP keeps ONE connection, opened with b"BIM2" + nonce
instead of b"BIT1" + nonce; the handshake is otherwise identical. (b"BIM1",
the first version without credit, is still accepted.) Every
player then travels on that link as frames, and the relay turns each link id
into an ordinary backend connection from Velocity's point of view:

    Velocity -> terrain proxy -> backend :25566 --id n--> link --> ESP32

The relay accepts both kinds of ESP connection at any time, so old firmware
(spares) and new firmware (link) both work against this relay. When a link is
up, new backend connections use it; otherwise they wait for a spare (or a
link) as described above.

Frames (numbers big-endian):
  ESP -> relay   0x00                       keepalive
                 0x01 id len16 payload      bytes for player id
                 0x02 mask32 len16 payload  the same bytes for every id in mask
                 0x03 id                    close id, or ack of our close
                 0x05 n16                   credit: n more bytes may come
  relay -> ESP   0x00                       keepalive
                 0x01 id len16 payload      bytes from player id: whole
                                            Minecraft packets, payload <= 1024,
                                            a bigger packet in consecutive frames
                 0x03 id                    id is gone, or ack of the ESP's close
                 0x04 id                    new player id (backend connected)
Ids are 0-31. An id is free again once both sides have sent 0x03 for it.
Credit: the ESP must be able to read everything we send at once (lwIP drops
ACK-carrying segments while a socket has data the app can't take, which
stalls the ESP's own sends). So at most 4096 credit bytes of player data
are in flight; a data frame costs max(payload, 256) (so at most 16 frames,
few TCP segments for lwIP's 32-entry receive mailbox), and the ESP returns
credit with 0x05 as the game consumes frames. Player data waits here
meanwhile (ids take turns frame by frame); past 256 KB queued for one
player we stop reading that player until it drains. Keepalive, open and
close frames need no credit.
Each side sends a keepalive after a few seconds of silence (relay: 2 s,
--link-keepalive) and drops the TCP connection after hearing nothing for
a while (relay: 8 s, --link-timeout; the board keepalives every 3 s).

Resume (b"BIM3", firmware from LINKFIX on): the board may lose its TCP
connection without anyone being dropped. After the proof, the board sends
token (8) + rx offset (4) + busy ids (4) + rx credit (2), and the relay
answers status (1: resumed, 0: new session) + token (8) + its rx offset (4)
before any frame. Both sides number the bytes of their own frame stream
(mod 2^32) and acknowledge the other's with 0x06 off32 (both directions).
The relay keeps everything it wrote and the board hasn't acknowledged; the
board keeps the same in its send ring. When the connection dies, the
relay keeps the link (and every player's Velocity connection) for
--link-hold seconds. If the board comes back with the same token, each side
resends exactly what the other is missing and both frame parsers carry on
where they were, mid-frame if need be: nothing is lost or repeated. An
unknown token (relay restart, hold expired, board rebooted) starts a new
session and drops the old players; the busy ids are ids the board still
has from the old session, which are not reused until it closes them. 28c
firmware says b"BIM2" and gets the link exactly as before.

Keeping players (every link version): the relay forwards the board's bytes
to Velocity a whole Minecraft packet at a time (a partial packet waits
here), so the stream toward Velocity is always at a packet boundary. It
follows each player's stream far enough to know when it is in the play
state (Set Compression, Login Success, Finish Configuration). When the
board has sent a player in play nothing for --inject-after seconds (a
stalled uplink, a full send ring, or the link down), the relay sends the
player a Keep Alive of its own (id prefix "BIRELAY"), as often as that,
so neither the vanilla client nor Velocity (30 s read timeouts) gives up.
The client's answers to those are taken out of the stream to the board.

Per-player backpressure lives here, not on the ESP: the relay never stops
reading the link because of one player. Bytes for a player whose connection
is slow wait in that connection's buffer here. The player is dropped (the ESP
gets 0x03) when that buffer passes --session-buffer bytes or when it makes no
progress at all for --session-stall seconds, or when the client has left
--keepalive-missed of the ESP's keep-alives (1/s) unanswered for as many
seconds (a stalled client can hide behind megabytes of socket and Velocity
buffers before anything backs up here). If the link's own buffer toward
the ESP fills up (the ESP reads slowly), reading from every player pauses
until it drains. A new authenticated link replaces the old one (the ESP
rebooted), and the old link's players are disconnected.

Implementation
--------------
Python 3.12 stdlib only. Every socket is an asyncio Protocol, so keepalive
handling on an idle spare and the switch to piping run synchronously in the
same callbacks. There is no reader task to cancel at the moment of pairing,
so no byte can be lost or misread there. When either side of a pipe ends,
the other side is closed too, after it flushes what it still has to send (a
socket that cannot flush within 10 s is aborted). Warnings that strangers on
the internet can trigger are rate-limited.

Configuration: command-line options, each with an environment variable
fallback (RELAY_PUBLIC_PORT and so on). Run with --help for the list.
"""

from __future__ import annotations

import argparse
import asyncio
import collections
import hashlib
import hmac
import ipaddress
import logging
import math
import os
import re
import secrets
import signal
import socket
import sys
import time

log = logging.getLogger("relay")

MAGIC = b"BIT1"
MAGIC_MUX3 = b"BIM3"    # the multiplexed link with resume (see below)
MAGIC_MUX = b"BIM2"     # the multiplexed link, with credit: still accepted (28c)
MAGIC_MUX_V1 = b"BIM1"  # first version, no credit: still accepted
RESUME_LEN = 18         # BIM3: token 8, rx offset 4, busy ids 4, rx credit 2
NONCE_LEN = 16
MAC_LEN = 32
HELLO_LEN = len(MAGIC) + NONCE_LEN  # step 1 is 20 bytes
KEEPALIVE = b"\x00"
PAIR = b"\x01"

# A player's first bytes, which arrive while we connect to Velocity, are held
# in memory up to this size; past it we stop reading until the pipe exists.
PENDING_LIMIT = 256 * 1024
# Velocity's bytes are copied until the ESP answers, so they can be replayed
# on another spare (see Retry). Past this size the copy is dropped and there is
# no retry; while no spare is attached we stop reading at this size instead.
REPLAY_LIMIT = 256 * 1024
VELOCITY_CONNECT_TIMEOUT = 5.0

# Multiplexed link frames
F_KEEPALIVE, F_DATA, F_BCAST, F_CLOSE, F_OPEN, F_CREDIT, F_ACK = 0, 1, 2, 3, 4, 5, 6
# Credit: the ESP can hold this many bytes of player data; each data frame we
# send costs max(payload, ESP_FRAME_COST_MIN) until the ESP returns it
ESP_RX_CREDIT = 4096
ESP_FRAME_COST_MIN = 256   # must match MUX_FRAME_COST_MIN in mux.c
# Velocity -> ESP bytes queued here for one player beyond which we stop
# reading that player (resumed below the low mark)
UP_HIGH_WATER = 256 * 1024
UP_LOW_WATER = 64 * 1024
LINK_IDS = 32
TO_ESP_FRAME_MAX = 1024        # payload of one relay -> ESP data frame
MAX_INBOUND_PACKET = 1 << 16   # a bigger packet from Velocity drops the player
LINK_HIGH_WATER = 256 * 1024   # pause reading players while this much waits for the ESP
LINK_LOW_WATER = 64 * 1024
# The board's play Keep Alive (always id 0) and the client's answer, as framed
# on the compressed connection: [length 10] [data length 0] [packet id] [id 0]
KEEPALIVE_REQUEST = bytes((10, 0, 0x26)) + bytes(8)
KEEPALIVE_REPLY = bytes((10, 0, 0x1B)) + bytes(8)
# Keep-alives the relay sends a player itself while the board is silent
# (see "Keeping players" below): this id prefix + a counter byte. The
# client's answers carry it back and are swallowed here.
INJECT_PREFIX = b"BIRELAY"
# Protocol 772 (1.21.8) packet ids the relay follows to know when a
# player's stream is in the play state
CB_LOGIN_SUCCESS, CB_LOGIN_SET_COMPRESSION = 0x02, 0x03
CB_CONFIG_FINISH = 0x03
CB_PLAY_KEEPALIVE, CB_PLAY_START_CONFIG = 0x26, 0x6F
SB_PLAY_KEEPALIVE = 0x1B
MAX_DOWN_PACKET = 1 << 21      # a bigger "packet" from the board: stop parsing (raw)
ACK_BATCH = 1024               # BIM3: ack the board's stream every KB...
ACK_DELAY = 0.02               # ...or this long after the first unacked byte


def read_varint(buf, pos):
    """(value, new_pos) of the VarInt at buf[pos:], or (None, pos) if
    incomplete. Raises ValueError if longer than 5 bytes."""
    value = shift = 0
    while True:
        if pos >= len(buf):
            return None, pos
        b = buf[pos]
        pos += 1
        value |= (b & 0x7F) << shift
        if not b & 0x80:
            return value, pos
        shift += 7
        if shift >= 35:
            raise ValueError("VarInt too long")


# ---------------------------------------------------------------- protocol --

def vm_mac(key: bytes, esp_nonce: bytes, relay_nonce: bytes) -> bytes:
    """Step 2: proves to the ESP that the relay knows the key."""
    return hmac.new(key, b"vm" + esp_nonce + relay_nonce, hashlib.sha256).digest()


def esp_mac(key: bytes, esp_nonce: bytes, relay_nonce: bytes) -> bytes:
    """Step 3: proves to the relay that the ESP knows the key."""
    return hmac.new(key, b"esp" + relay_nonce + esp_nonce, hashlib.sha256).digest()


def load_key(path: str) -> bytes:
    """The HMAC key: the file's 64 hex characters as ASCII bytes."""
    with open(path, "rb") as f:
        key = f.read().strip()
    if not re.fullmatch(rb"[0-9A-Fa-f]{64}", key):
        raise ValueError(f"{path} must hold exactly 64 hex characters "
                         f"(found {len(key)} bytes after stripping whitespace)")
    return key


def plain_ip(host: str):
    """IP address of a socket address host: zone id dropped, IPv4-mapped IPv6
    (::ffff:1.2.3.4) turned back into plain IPv4."""
    ip = ipaddress.ip_address(host.split("%", 1)[0])
    if ip.version == 6 and ip.ipv4_mapped is not None:
        return ip.ipv4_mapped
    return ip


def proxy_v1_header(peer, local) -> bytes:
    """PROXY protocol v1 line for a TCP connection from `peer` to `local`
    (addresses as returned by getpeername() and getsockname())."""
    src, dst = plain_ip(peer[0]), plain_ip(local[0])
    if src.version != dst.version:
        # Impossible for a real socket, but v1 needs a single address family.
        src, dst = (ipaddress.IPv6Address(f"::ffff:{ip}") if ip.version == 4 else ip
                    for ip in (src, dst))
    family = "TCP4" if src.version == 4 else "TCP6"
    return f"PROXY {family} {src} {dst} {peer[1]} {local[1]}\r\n".encode("ascii")


# ----------------------------------------------------------------- helpers --

def fmt_addr(addr) -> str:
    if not addr:
        return "?"
    host = addr[0]
    try:
        host = str(plain_ip(host))
    except ValueError:
        pass
    return f"[{host}]:{addr[1]}" if ":" in host else f"{host}:{addr[1]}"


def describe(exc) -> str:
    if exc is None:
        return "closed"
    if isinstance(exc, OSError) and exc.strerror:
        return exc.strerror
    text = str(exc)
    return f"{type(exc).__name__}: {text}" if text else type(exc).__name__


def fmt_bytes(n: float) -> str:
    for unit in ("B", "KB", "MB"):
        if n < 1024:
            return f"{n:.0f} {unit}" if unit == "B" else f"{n:.1f} {unit}"
        n /= 1024
    return f"{n:.1f} GB"


def fmt_duration(seconds: float) -> str:
    m, s = divmod(int(seconds), 60)
    h, m = divmod(m, 60)
    return f"{h}h{m:02d}m{s:02d}s" if h else f"{m}m{s:02d}s"


class LogLimiter:
    """Rate limit for log messages that outsiders can trigger at will.

    For each key, the first `burst` messages in a window are logged; the rest
    are counted and reported in one line once the window has passed."""

    def __init__(self, window: float, burst: int = 5):
        self.window = window
        self.burst = burst
        self.windows = {}  # key -> [start, logged, suppressed, level]

    def log(self, level, key, msg, *args, **kwargs):
        now = time.monotonic()
        w = self.windows.get(key)
        if w is None or now - w[0] >= self.window:
            if w is not None:
                self._report(key, w)
            w = self.windows[key] = [now, 0, 0, level]
        if w[1] < self.burst:
            w[1] += 1
            log.log(level, msg, *args, **kwargs)
        else:
            w[2] += 1

    def flush(self):
        """Report and forget finished windows (called periodically)."""
        now = time.monotonic()
        for key, w in list(self.windows.items()):
            if now - w[0] >= self.window:
                self._report(key, w)
                del self.windows[key]

    def _report(self, key, w):
        if w[2]:
            log.log(w[3], "suppressed %d more '%s' messages (%g s window)",
                    w[2], key, self.window)


# ------------------------------------------------------------- connections --

class Conn(asyncio.Protocol):
    """One TCP connection handled by the relay.

    Once linked to a peer Conn, whatever arrives here is written to the peer,
    and reading pauses while the peer's write buffer is full (both ways).
    Closing either side closes the other; pending writes are flushed first,
    and a socket that cannot flush within --close-timeout is aborted."""

    who = "peer"  # names the remote end in log messages

    def __init__(self, relay: Relay):
        self.relay = relay
        self.loop = relay.loop
        self.transport = None
        self.peer = None             # linked Conn
        self.addr = "?"
        self.closing = False
        self.reason = None           # why the connection ended, for the log
        self.remote_closed = False   # the remote end hung up (EOF or reset)
        self.rx_bytes = 0
        self.pending = bytearray()   # received before a peer exists
        self.held = False            # reading paused because pending is full
        self.abort_timer = None

    @property
    def eof_reason(self) -> str:
        return f"{self.who} closed the connection"

    # asyncio callbacks

    def connection_made(self, transport):
        self.transport = transport
        self.addr = fmt_addr(transport.get_extra_info("peername"))
        sock = transport.get_extra_info("socket")
        if sock is not None:
            try:
                sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            except OSError:
                pass
        self.relay.conns.add(self)

    def data_received(self, data):
        self.rx_bytes += len(data)
        if not self.closing:
            self.on_data(data)

    def eof_received(self):
        self.close(self.eof_reason, remote=True)
        return False

    def connection_lost(self, exc):
        if self.abort_timer is not None:
            self.abort_timer.cancel()
            self.abort_timer = None
        if not self.closing:  # reset by the remote end, or a transport error
            self.closing = True
            self.remote_closed = True
            self.reason = f"{describe(exc)} ({self.who})" if exc else self.eof_reason
            self.on_closing()
        self.relay.conns.discard(self)
        try:
            # Tell the peer first, so the log line below knows if it retried.
            if self.peer is not None:
                self.peer.peer_ended(self)
        finally:
            if not self.relay.stopping:
                self.on_lost(exc)

    def pause_writing(self):
        # Our outgoing buffer is full: stop reading from the side that fills it.
        if self.peer is not None:
            self.peer.transport.pause_reading()

    def resume_writing(self):
        if self.peer is not None:
            self.peer.transport.resume_reading()

    # relay logic

    def on_data(self, data):
        if self.peer is not None:
            self.forward(data)
        else:
            self.hold(data)

    def forward(self, data):
        if not self.peer.closing:
            self.peer.transport.write(data)

    def hold(self, data):
        self.pending += data
        if len(self.pending) >= PENDING_LIMIT and not self.held:
            self.held = True
            self.transport.pause_reading()

    def link(self, other: Conn):
        """Start piping between self and other, starting with anything held."""
        self.peer, other.peer = other, self
        # Resume before flushing, so that a full buffer can pause us again.
        for conn in (self, other):
            if conn.held:
                conn.held = False
                conn.transport.resume_reading()
        for conn in (self, other):
            if conn.pending:
                data = bytes(conn.pending)
                conn.pending.clear()
                conn.on_data(data)

    def close(self, reason=None, remote=False):
        """Close gracefully (after flushing pending writes), and the peer too."""
        if self.closing:
            return
        self.closing = True
        self.remote_closed = remote
        if self.reason is None:
            self.reason = reason
        self.on_closing()
        if self.transport is not None:
            self.transport.close()
            self.abort_timer = self.loop.call_later(
                self.relay.cfg.close_timeout, self.abort_stuck_close)
        if self.peer is not None:
            self.peer.peer_ended(self)

    def peer_ended(self, peer: Conn):
        """The Conn linked to this one is closing; by default close too."""
        self.close(peer.reason)

    def abort_stuck_close(self):
        self.abort_timer = None
        log.debug("%s %s did not take its last %d buffered bytes within %g s; aborting",
                  self.who, self.addr, self.transport.get_write_buffer_size(),
                  self.relay.cfg.close_timeout)
        self.transport.abort()

    def on_closing(self):
        """Hook, runs once when closing starts: leave queues, cancel timers."""

    def on_lost(self, exc):
        """Hook, runs once the socket is gone: log the end of the connection."""


class PublicConn(Conn):
    """A connection to the public port: a player (or scanner) that is piped to
    Velocity, or an ESP tunnel connection that becomes a spare.

    States: sniff -> connecting -> player
            sniff -> hello -> proof -> idle -> paired"""

    def __init__(self, relay: Relay):
        super().__init__(relay)
        self.state = "sniff"
        self.buf = bytearray()       # bytes not yet consumed by sniff/handshake
        self.timer = None            # sniff or handshake deadline
        self.accepted = self.last_rx = self.last_tx = time.monotonic()
        self.esp_nonce = self.relay_nonce = None
        self.paired_at = 0.0
        self.rx_at_pair = 0
        self.seen_real = False       # paired: first non-zero byte from the ESP seen
        self.zeros_dropped = 0
        self.velocity_task = None
        self.is_link = False         # said b"BIM1"/"BIM2"/"BIM3": becomes the multiplexed link
        self.credited = False
        self.resumable = False       # said b"BIM3"
        self.mux_link = None             # its MuxLink once authenticated

    @property
    def who(self) -> str:
        return "client" if self.state in ("sniff", "connecting", "player") else "ESP"

    def connection_made(self, transport):
        super().connection_made(transport)
        self.timer = self.loop.call_later(self.relay.cfg.sniff_timeout, self.sniff_expired)

    def data_received(self, data):
        self.last_rx = time.monotonic()
        super().data_received(data)

    def on_data(self, data):
        state = self.state
        if state in ("sniff", "hello", "proof"):
            self.buf += data
            self.advance()
        elif state == "link":
            self.mux_link.feed(data)
        elif state == "replaced":
            pass  # a link connection a resume took over: its bytes are stale
        elif state == "idle":
            if data.strip(KEEPALIVE):
                self.idle_violation()
            # else: keepalives; last_rx is already updated
        elif state == "paired":
            if not self.seen_real:
                # 0x00 keepalives the ESP sent before it read our 0x01.
                real = data.lstrip(KEEPALIVE)
                self.zeros_dropped += len(data) - len(real)
                if not real:
                    return
                self.seen_real = True
                if self.zeros_dropped:
                    log.debug("spare %s: dropped %d keepalive byte(s) after pairing",
                              self.addr, self.zeros_dropped)
                data = real
                self.peer.esp_answered()  # the session is live: no more retries
            self.forward(data)
        else:  # connecting, player
            super().on_data(data)

    def advance(self):
        """Classify the connection, then run the tunnel handshake."""
        cfg = self.relay.cfg
        if self.state == "sniff":
            if len(self.buf) < len(MAGIC):
                return
            self.cancel_timer()
            magic = bytes(self.buf[:len(MAGIC)])
            if magic not in (MAGIC, MAGIC_MUX3, MAGIC_MUX, MAGIC_MUX_V1):
                self.start_player()
                return
            self.is_link = magic in (MAGIC_MUX3, MAGIC_MUX, MAGIC_MUX_V1)
            self.credited = magic in (MAGIC_MUX3, MAGIC_MUX)
            self.resumable = magic == MAGIC_MUX3
            self.state = "hello"
            left = cfg.handshake_timeout - (time.monotonic() - self.accepted)
            self.timer = self.loop.call_later(max(left, 0.0), self.handshake_expired)
        if self.state == "hello":
            if len(self.buf) < HELLO_LEN:
                return
            self.esp_nonce = bytes(self.buf[len(MAGIC):HELLO_LEN])
            del self.buf[:HELLO_LEN]
            self.relay_nonce = secrets.token_bytes(NONCE_LEN)
            self.transport.write(self.relay_nonce
                                 + vm_mac(self.relay.key, self.esp_nonce, self.relay_nonce))
            self.last_tx = time.monotonic()
            self.state = "proof"
        if self.state == "proof":
            need = MAC_LEN + (RESUME_LEN if self.resumable else 0)
            if len(self.buf) < need:
                return
            proof, resume = bytes(self.buf[:MAC_LEN]), bytes(self.buf[MAC_LEN:need])
            rest = bytes(self.buf[need:])
            self.buf = bytearray()
            expected = esp_mac(self.relay.key, self.esp_nonce, self.relay_nonce)
            if not hmac.compare_digest(proof, expected):
                self.relay.limiter.log(logging.WARNING, "auth rejected",
                                       "auth rejected from %s: wrong tunnel HMAC", self.addr)
                self.close("auth rejected")
                return
            self.cancel_timer()
            if self.resumable:
                self.state = "link"
                self.mux_link = self.relay.add_link3(self, resume)
                if rest and self.state == "link":
                    self.mux_link.feed(rest)
                return
            if self.is_link:
                self.state = "link"
                self.mux_link = MuxLink(self.relay, self, self.credited)
                self.relay.add_link(self.mux_link)
                if rest:
                    self.mux_link.feed(rest)
                return
            self.state = "idle"
            # Anything sent right after the proof was sent while idle.
            if rest.strip(KEEPALIVE):
                self.idle_violation()
                return
            self.relay.add_spare(self)

    def idle_violation(self):
        self.relay.limiter.log(logging.WARNING, "bad idle data",
                               "spare %s sent a byte other than 0x00 while idle; closing it",
                               self.addr)
        self.close("protocol error: non-keepalive byte while idle")

    def send_keepalive(self):
        if not self.closing:
            self.transport.write(KEEPALIVE)
            self.last_tx = time.monotonic()

    def cancel_timer(self):
        if self.timer is not None:
            self.timer.cancel()
            self.timer = None

    def sniff_expired(self):
        self.timer = None
        if self.state == "sniff" and not self.closing:
            self.start_player()  # fewer than 4 bytes in time: a player after all

    def handshake_expired(self):
        self.timer = None
        if self.state in ("hello", "proof") and not self.closing:
            self.relay.limiter.log(logging.WARNING, "handshake timeout",
                                   "tunnel handshake from %s timed out", self.addr)
            self.close("handshake timed out")

    def start_player(self):
        self.state = "connecting"
        data, self.buf = bytes(self.buf), bytearray()
        if data:
            self.hold(data)
        self.velocity_task = self.loop.create_task(self.connect_velocity())

    async def connect_velocity(self):
        cfg = self.relay.cfg
        try:
            _, velocity = await asyncio.wait_for(
                self.loop.create_connection(lambda: VelocityConn(self.relay),
                                            cfg.velocity_host, cfg.velocity_port),
                VELOCITY_CONNECT_TIMEOUT)
        except Exception as exc:  # refused, timed out, ...
            if not self.closing:
                self.relay.limiter.log(logging.WARNING, "velocity unreachable",
                                       "cannot reach Velocity at %s:%d (%s); dropping %s",
                                       cfg.velocity_host, cfg.velocity_port,
                                       describe(exc), self.addr)
                self.close("Velocity unreachable")
            return
        if self.closing:  # the client left while we were connecting
            velocity.close(self.reason)
            return
        try:
            header = proxy_v1_header(self.transport.get_extra_info("peername"),
                                     self.transport.get_extra_info("sockname"))
        except (TypeError, ValueError, IndexError) as exc:
            log.debug("no usable address for %s (%s); closing", self.addr, exc)
            velocity.close("no client address")
            self.close("no client address")
            return
        velocity.transport.write(header)
        self.state = "player"
        self.link(velocity)  # sends the bytes already read, then pipes
        log.debug("client %s piped to Velocity (local %s)", self.addr, velocity.addr)

    def pause_writing(self):
        if self.state == "link":
            self.mux_link.pause_players(self)
        elif self.state != "replaced":
            super().pause_writing()

    def resume_writing(self):
        if self.state == "link":
            self.mux_link.resume_players(self)
        elif self.state != "replaced":
            super().resume_writing()

    def on_closing(self):
        self.cancel_timer()
        if self.state == "link":
            self.mux_link.conn_lost(self, self.reason)
        if self.state == "idle":
            try:
                self.relay.idle.remove(self)
            except ValueError:
                pass

    def on_lost(self, exc):
        relay, state = self.relay, self.state
        if state in ("link", "replaced"):
            pass  # MuxLink logged it
        elif state == "idle":
            log.info("spare %s closed: %s (idle spares: %d)",
                     self.addr, self.reason, len(relay.idle))
        elif state == "paired":
            velocity = self.peer
            log.info("session ended after %s: Velocity %s <-> spare %s, %s to ESP, "
                     "%s from ESP (%s)",
                     fmt_duration(time.monotonic() - self.paired_at),
                     velocity.addr if velocity else "?", self.addr,
                     fmt_bytes(velocity.rx_bytes if velocity else 0),
                     fmt_bytes(self.rx_bytes - self.rx_at_pair - self.zeros_dropped),
                     self.reason)
        elif state == "failed":  # died before the ESP answered; Velocity was moved on
            log.debug("spare %s gone: %s%s", self.addr, self.reason,
                      f" (it sent {self.zeros_dropped} keepalive byte(s) after 0x01)"
                      if self.zeros_dropped else "")
        elif state == "proof" and self.remote_closed:
            # It hung up after reading our HMAC: usually an ESP with another secret.
            relay.limiter.log(logging.WARNING, "handshake aborted",
                              "%s hung up during the tunnel handshake (%s); "
                              "if that was the ESP, its secret does not match",
                              self.addr, self.reason)
        else:
            log.debug("public connection %s ended (%s): %s", self.addr, state, self.reason)


class VelocityConn(Conn):
    """The relay's connection to Velocity on behalf of one public client."""
    who = "Velocity"


class BackendConn(Conn):
    """A connection from Velocity to the backend listener: one player who
    needs a spare to reach the ESP.

    Until the ESP's first byte arrives, everything Velocity sends is also kept
    in `replay`. If the spare dies before that, this connection goes back to
    waiting, and the next spare gets 0x01 plus the whole replay. Waiting and
    retries share one deadline: --spare-wait after Velocity connected."""
    who = "Velocity"

    def __init__(self, relay: Relay):
        super().__init__(relay)
        self.timer = None
        self.deadline = time.monotonic() + relay.cfg.spare_wait
        self.replay = bytearray()  # None once the ESP answered or the copy outgrew REPLAY_LIMIT
        self.answered = False      # the ESP's first byte went to Velocity: no more retries
        self.attempts = 0          # spares paired with so far
        self.dead_spares = 0       # of those, how many died before the ESP answered
        # On the multiplexed link
        self.mux_link = None           # MuxLink once attached
        self.mux_id = None
        self.inbuf = bytearray()   # Velocity's bytes not yet framed (partial packet)
        self.board_closed = False  # the ESP closed this id: no 0x03 back
        self.tx_total = 0          # bytes queued toward Velocity
        self.progress_at = 0.0     # last time Velocity took any of them
        self.written = 0
        self.peak_buffer = 0
        self.up_pending = 0        # bytes queued for the ESP (waiting for credit)
        self.up_held = False       # reading paused because up_pending is high
        self.ka_unanswered = 0     # the ESP's keep-alives since the client last answered
        self.ka_answered_at = time.monotonic()
        self.ka_sent_at = 0.0      # when the ESP last sent this player a keep-alive
        self.ka_gap_max = 0.0
        self.attached_at = 0.0
        # The board's stream to this player (see "Keeping players")
        self.down_buf = bytearray()  # the start of a packet not complete yet
        self.down_raw = False        # framing not understood: forward as it comes
        self.down_state = "login"    # login, config, play
        self.compressed = False      # the board sent Set Compression
        self.down_at = time.monotonic()  # last write toward Velocity
        self.injected = 0            # keep-alives we sent this player
        self.answers_swallowed = 0

    def connection_made(self, transport):
        super().connection_made(transport)
        self.relay.find_spare(self)

    def on_data(self, data):
        if self.mux_link is not None:
            self.mux_upstream(data)
            return
        if self.replay is not None:
            self.replay += data
            if self.peer is None:  # waiting for a spare: pair() sends it all
                if len(self.replay) >= REPLAY_LIMIT and not self.held:
                    self.held = True
                    self.transport.pause_reading()
                return
            if len(self.replay) > REPLAY_LIMIT:
                self.replay = None
                log.debug("Velocity %s sent more than %d KB before the ESP answered; "
                          "it can no longer move to another spare",
                          self.addr, REPLAY_LIMIT // 1024)
        self.forward(data)

    def esp_answered(self):
        self.answered = True
        self.replay = None

    def peer_ended(self, spare: Conn):
        if self.closing or spare is not self.peer:
            return
        relay = self.relay
        if self.answered or relay.stopping:
            self.close(spare.reason)
            return
        self.dead_spares += 1
        left = self.deadline - time.monotonic()
        if self.replay is None:
            log.info("spare %s closed before the ESP answered (%s); cannot move Velocity "
                     "%s to another spare: it sent more than %d KB", spare.addr, spare.reason,
                     self.addr, REPLAY_LIMIT // 1024)
            self.close(spare.reason)
            return
        if left <= 0:
            relay.limiter.log(logging.WARNING, "no spare",
                              "spare %s closed before the ESP answered (%s) and the %g s wait "
                              "is used up; closing Velocity's backend connection %s",
                              spare.addr, spare.reason, relay.cfg.spare_wait, self.addr)
            self.close(spare.reason)
            return
        # Nothing reached Velocity from this spare, so start over on another.
        spare.peer = None
        spare.state = "failed"
        self.peer = None
        self.held = len(self.replay) >= REPLAY_LIMIT
        if self.held:
            self.transport.pause_reading()
        else:
            self.transport.resume_reading()  # the dead spare may have paused us
        log.info("spare %s closed before the ESP answered (%s); moving Velocity %s to "
                 "another spare with its %d bytes so far (%.1f s left)", spare.addr,
                 spare.reason, self.addr, len(self.replay), left)
        relay.find_spare(self)

    def wait_expired(self):
        self.timer = None
        if self.peer is None and not self.closing:
            n = self.dead_spares
            tried = f" ({n} spare{'s' if n > 1 else ''} died before the ESP answered)" if n else ""
            self.relay.limiter.log(logging.WARNING, "no spare",
                                   "no idle spare within %g s%s; closing Velocity's "
                                   "backend connection %s", self.relay.cfg.spare_wait,
                                   tried, self.addr)
            self.close("no spare available")

    def stop_waiting(self):
        if self.timer is not None:
            self.timer.cancel()
            self.timer = None
        try:
            self.relay.waiters.remove(self)
        except ValueError:
            pass

    # multiplexed link

    def attach(self, link: MuxLink, mux_id: int):
        """Use link id mux_id: tell the ESP, then send what Velocity sent so far."""
        self.stop_waiting()
        self.mux_link, self.mux_id = link, mux_id
        self.attached_at = self.progress_at = time.monotonic()
        held, self.replay = bytes(self.replay or b""), None
        self.answered = True
        if self.held:
            self.held = False
            self.transport.resume_reading()
        if link.players_paused:
            self.transport.pause_reading()
        link.send(bytes((F_OPEN, mux_id)))
        log.info("player attached: Velocity %s <-> link id %d (%d on the link)",
                 self.addr, mux_id, len(link.sessions))
        if held:
            self.mux_upstream(held)

    def mux_upstream(self, data):
        """Velocity -> ESP: whole packets, in frames of at most 1024 bytes."""
        if self.closing:
            return
        buf = self.inbuf
        buf += data
        pos = end = 0
        try:
            while True:
                length, body = read_varint(buf, pos)
                if length is None:
                    break
                if length > MAX_INBOUND_PACKET:
                    raise ValueError("a %d byte packet" % length)
                if body + length > len(buf):
                    break
                pos = end = body + length
        except ValueError as exc:
            log.warning("link id %d: Velocity %s sent %s; dropping the player",
                        self.mux_id, self.addr, exc)
            self.close("bad packet from Velocity")
            return
        if end == 0:
            return
        chunk = bytes(buf[:end])
        del buf[:end]
        if self.injected and INJECT_PREFIX in chunk:
            chunk = self.swallow_answers(chunk)
            if not chunk:
                return
        if KEEPALIVE_REPLY in chunk:
            self.ka_unanswered = 0
            self.ka_answered_at = time.monotonic()
        self.mux_link.send_data(self.mux_id, chunk)

    def swallow_answers(self, chunk):
        """Takes the client's answers to our own keep-alives out of chunk
        (whole packets): the board never sent them."""
        out, pos = [], 0
        while pos < len(chunk):
            length, body = read_varint(chunk, pos)
            end = body + length
            q = body + 1 if self.compressed else body
            if (length == (10 if self.compressed else 9) and (not self.compressed or chunk[body] == 0)
                    and chunk[q] == SB_PLAY_KEEPALIVE and chunk[q + 1:q + 8] == INJECT_PREFIX):
                self.answers_swallowed += 1
                # The client is alive: don't count the board's keep-alives
                # that were stuck on the board meanwhile against it
                self.ka_unanswered = 0
                self.ka_answered_at = time.monotonic()
            else:
                out.append(chunk[pos:end])
            pos = end
        return b"".join(out)

    def mux_downstream(self, payload):
        """ESP -> Velocity for this player, buffered here as long as needed,
        a whole packet at a time (see "Keeping players")."""
        if self.closing:
            return
        if not self.down_raw:
            buf = self.down_buf
            buf += payload
            pos = 0
            try:
                while True:
                    length, body = read_varint(buf, pos)
                    if length is None or body + length > len(buf):
                        if length is not None and length > MAX_DOWN_PACKET:
                            raise ValueError("a %d byte packet" % length)
                        break
                    self.follow_state(buf, body, length)
                    pos = body + length
            except (ValueError, IndexError) as exc:
                log.warning("link id %d: the board's stream to %s is not understood (%s); "
                            "forwarding it raw, no keep-alives from the relay",
                            self.mux_id, self.addr, exc)
                self.down_raw = True
                pos = len(buf)
            if pos == 0:
                return
            payload = bytes(buf[:pos])
            del buf[:pos]
        requests = payload.count(KEEPALIVE_REQUEST)
        if requests:
            # The ESP sends one per second: the gaps show how smoothly it ticks
            now = time.monotonic()
            if self.ka_sent_at and now - self.ka_sent_at > self.ka_gap_max:
                self.ka_gap_max = now - self.ka_sent_at
            self.ka_sent_at = now
            self.ka_unanswered += requests
        self.write_down(payload)

    def follow_state(self, buf, body, length):
        """Notes the state changes in one whole packet from the board."""
        q = body
        if self.compressed:
            data_len, q = read_varint(buf, q)
            if data_len:
                return  # compressed: never one of the packets below
        if q >= body + length:
            return
        pid, q = read_varint(buf, q)
        state = self.down_state
        if state == "login":
            if pid == CB_LOGIN_SET_COMPRESSION and not self.compressed:
                threshold, _ = read_varint(buf, q)
                self.compressed = threshold is not None and threshold >= 0
            elif pid == CB_LOGIN_SUCCESS:
                self.down_state = "config"
        elif state == "config":
            if pid == CB_CONFIG_FINISH:
                self.down_state = "play"
        elif pid == CB_PLAY_START_CONFIG:
            self.down_state = "config"

    def write_down(self, data):
        self.down_at = time.monotonic()
        self.transport.write(data)
        self.tx_total += len(data)
        size = self.transport.get_write_buffer_size()
        if size > self.peak_buffer:
            self.peak_buffer = size
        if size > self.relay.cfg.session_buffer:
            self.drop("%s waiting for Velocity (over --session-buffer)" % fmt_bytes(size))

    def keep_alive(self, now):
        """The board has sent this player nothing for --inject-after seconds
        (stalled, or the link is down): send a Keep Alive ourselves, so the
        client and Velocity don't time out (see "Keeping players")."""
        after = self.relay.cfg.inject_after
        if (not after or self.closing or self.down_raw or self.down_state != "play"
                or now - self.down_at < after):
            return
        self.injected += 1
        body = bytes((CB_PLAY_KEEPALIVE,)) + INJECT_PREFIX + bytes((self.injected & 0xFF,))
        if self.compressed:
            frame = bytes((len(body) + 1, 0)) + body
        else:
            frame = bytes((len(body),)) + body
        if self.injected == 1 or self.injected % 10 == 0:
            log.info("link id %d: nothing from the board for %.0f s; keeping %s alive "
                     "(%d keep-alives from the relay so far)", self.mux_id, now - self.down_at,
                     self.addr, self.injected)
        self.write_down(frame)

    def check_progress(self, now):
        """Housekeeping: drop a player whose connection took nothing for too long."""
        size = self.transport.get_write_buffer_size()
        written = self.tx_total - size
        if size == 0 or written > self.written:
            self.written = written
            self.progress_at = now
        elif now - self.progress_at > self.relay.cfg.session_stall:
            self.drop("no progress for %.0f s with %s waiting"
                      % (now - self.progress_at, fmt_bytes(size)))
            return
        # A client that stops reading may sit behind megabytes of socket and
        # Velocity buffers before anything backs up to here. It also stops
        # answering keep-alives: like a vanilla server, drop it then. Counting
        # the ESP's requests (1/s) means a stalled ESP never gets players
        # dropped this way.
        missed = self.relay.cfg.keepalive_missed
        if missed and self.ka_unanswered >= missed and now - self.ka_answered_at >= missed:
            self.drop("%d keep-alives unanswered for %.0f s" % (self.ka_unanswered, now - self.ka_answered_at))

    def drop(self, why):
        """Hopelessly behind: close now. With bytes still waiting here, abort
        (flushing would never finish); otherwise a normal close, so Velocity
        sees a clean end instead of a reset."""
        if self.closing:
            return
        log.warning("link id %d: dropping Velocity %s: %s", self.mux_id, self.addr, why)
        waiting = self.transport.get_write_buffer_size()
        self.close("dropped by the relay: " + why)
        if waiting:
            self.transport.abort()

    def on_closing(self):
        self.stop_waiting()
        if self.mux_link is not None:
            self.mux_link.session_ended(self)

    def on_lost(self, exc):
        if self.mux_link is not None:
            log.info("link id %d ended after %s: Velocity %s, %s to the ESP, %s from it, "
                     "peak buffer %s, longest gap between the ESP's keep-alives %.2f s, "
                     "%d keep-alives from the relay (%d answers swallowed) (%s)",
                     self.mux_id, fmt_duration(time.monotonic() - self.attached_at), self.addr,
                     fmt_bytes(self.rx_bytes), fmt_bytes(self.tx_total),
                     fmt_bytes(self.peak_buffer), self.ka_gap_max, self.injected,
                     self.answers_swallowed, self.reason)
            return
        if self.peer is None and self.reason != "no spare available":
            log.debug("Velocity backend connection %s ended before pairing: %s",
                      self.addr, self.reason)


class MuxLink:
    """The ESP's multiplexed link: parses its frames and owns the link ids.
    Each id is a BackendConn (Velocity). The TCP connection (a PublicConn in
    state "link") is self.conn; with BIM3 it may be replaced by a new one
    (resume), and while there is none the link is "held": the players stay
    and the relay keeps them alive (see "Resume" at the top)."""

    def __init__(self, relay: Relay, conn: PublicConn, credited: bool = True,
                 resumable: bool = False, credit: int = ESP_RX_CREDIT):
        self.relay = relay
        self.conn = conn
        self.resumable = resumable
        # Player data toward the ESP waits here for credit: per id, frames in
        # order; ids take turns, one frame each
        self.credit = credit if credited else math.inf
        self.queues = {}            # id -> deque of payload pieces
        self.turns = collections.deque()  # ids with queued pieces
        self.credit_waits = 0
        self.addr = conn.addr
        self.sessions = {}          # id -> BackendConn, while the ESP has it open
        self.closing_ids = set()    # we sent 0x03, waiting for the ESP's
        self.buf = bytearray()
        self.closed = False
        self.players_paused = False
        self.up_at = time.monotonic()
        self.last_tx = self.up_at
        self.from_esp = 0           # payload bytes received from the ESP
        self.delivered = 0          # payload bytes handed to players (after copying)
        self.bcast_frames = 0
        self.data_frames = 0
        # BIM3 streams. Ours: everything from out_base on is kept in out_log
        # until the ESP acknowledges it. Theirs: rx_off bytes received.
        self.token = secrets.token_bytes(8) if resumable else None
        self.out_log = bytearray()
        self.out_base = 0
        self.rx_off = 0
        self.rx_acked = 0
        self.ack_due = False        # the ESP sent more than acks since our last ack
        self.ack_timer = None
        self.held_at = None         # the connection is gone, players kept since
        self.resumes = 0

    # sending

    def send(self, frame: bytes):
        if self.closed:
            return
        if self.resumable:
            self.out_log += frame   # kept until acknowledged, for a resume
        if self.conn is not None and not self.conn.closing:
            self.conn.transport.write(frame)
            self.last_tx = time.monotonic()

    def send_ack(self):
        if self.ack_timer is not None:
            self.ack_timer.cancel()
            self.ack_timer = None
        self.ack_due = False
        if self.closed or self.conn is None or self.rx_off == self.rx_acked:
            return
        self.rx_acked = self.rx_off
        self.send(bytes((F_ACK,)) + (self.rx_off & 0xFFFFFFFF).to_bytes(4, "big"))

    def send_data(self, mux_id: int, data: bytes):
        """Queues Velocity's bytes for player mux_id; pump() sends them as
        the ESP's credit allows. The ESP must never get more than it can
        hold: it has to read the link dry at all times (see mux.c)."""
        queue = self.queues.get(mux_id)
        if queue is None:
            queue = self.queues[mux_id] = collections.deque()
        if not queue:
            self.turns.append(mux_id)
        for i in range(0, len(data), TO_ESP_FRAME_MAX):
            queue.append(data[i:i + TO_ESP_FRAME_MAX])
        session = self.sessions.get(mux_id)
        if session is not None:
            session.up_pending += len(data)
            if session.up_pending > UP_HIGH_WATER and not session.up_held:
                session.up_held = True
                session.transport.pause_reading()
        self.pump()

    def pump(self):
        """Sends queued player data within the ESP's credit: per turn, one
        frame of a player's queued pieces merged up to 1024 bytes; all of
        it in a single write (few TCP segments)."""
        out = bytearray()
        while self.turns:
            mux_id = self.turns[0]
            queue = self.queues[mux_id]
            size = len(queue[0])
            count = 1
            while count < len(queue) and size + len(queue[count]) <= TO_ESP_FRAME_MAX:
                size += len(queue[count])
                count += 1
            cost = max(size, ESP_FRAME_COST_MIN)
            if cost > self.credit:
                self.credit_waits += 1
                break
            self.credit -= cost
            payload = b"".join(queue.popleft() for _ in range(count))
            out += bytes((F_DATA, mux_id, size >> 8, size & 0xFF)) + payload
            self.turns.popleft()
            if queue:
                self.turns.append(mux_id)
            session = self.sessions.get(mux_id)
            if session is not None:
                session.up_pending -= size
                if session.up_held and session.up_pending < UP_LOW_WATER:
                    session.up_held = False
                    if not self.players_paused and not session.closing:
                        session.transport.resume_reading()
        if out:
            self.send(bytes(out))

    def drop_queue(self, mux_id):
        if self.queues.pop(mux_id, None) is not None:
            try:
                self.turns.remove(mux_id)
            except ValueError:
                pass

    def free_id(self):
        for i in range(LINK_IDS):
            if i not in self.sessions and i not in self.closing_ids:
                return i
        return None

    # receiving

    def feed(self, data):
        if self.resumable:
            self.rx_off += len(data)
        buf = self.buf
        buf += data
        pos, n = 0, len(buf)
        while pos < n:
            t = buf[pos]
            if t != F_ACK:
                self.ack_due = True
            if t == F_KEEPALIVE:
                pos += 1
            elif t == F_DATA:
                if pos + 4 > n:
                    break
                mux_id, length = buf[pos + 1], buf[pos + 2] << 8 | buf[pos + 3]
                if pos + 4 + length > n:
                    break
                self.data_frames += 1
                self.deliver(1 << mux_id if mux_id < LINK_IDS else 0,
                             bytes(buf[pos + 4:pos + 4 + length]))
                pos += 4 + length
            elif t == F_BCAST:
                if pos + 7 > n:
                    break
                mask = int.from_bytes(buf[pos + 1:pos + 5], "big")
                length = buf[pos + 5] << 8 | buf[pos + 6]
                if pos + 7 + length > n:
                    break
                self.bcast_frames += 1
                self.deliver(mask, bytes(buf[pos + 7:pos + 7 + length]))
                pos += 7 + length
            elif t == F_CLOSE:
                if pos + 2 > n:
                    break
                self.esp_closed(buf[pos + 1])
                pos += 2
            elif t == F_CREDIT:
                if pos + 3 > n:
                    break
                self.credit += buf[pos + 1] << 8 | buf[pos + 2]
                pos += 3
                self.pump()
            elif t == F_ACK and self.resumable:
                if pos + 5 > n:
                    break
                self.esp_acked(int.from_bytes(buf[pos + 1:pos + 5], "big"))
                pos += 5
            else:
                log.warning("link %s sent unknown frame type 0x%02x; closing it", self.addr, t)
                del buf[:]
                self.end("protocol error on the link")
                return
            if self.closed:
                return
        del buf[:pos]
        if self.ack_due and self.ack_timer is None and not self.closed:
            if self.rx_off - self.rx_acked >= ACK_BATCH:
                self.send_ack()
            elif self.resumable:
                self.ack_timer = self.relay.loop.call_later(ACK_DELAY, self.send_ack)

    def esp_acked(self, off):
        """The ESP has our stream up to off (mod 2^32): let go of it."""
        delta = (off - self.out_base) & 0xFFFFFFFF
        if delta >= 1 << 31:
            return  # an old ack, resent after a resume
        if delta > len(self.out_log):
            log.warning("link %s acknowledged %d bytes we never sent; ignoring",
                        self.addr, delta - len(self.out_log))
            return
        del self.out_log[:delta]
        self.out_base += delta

    def deliver(self, mask, payload):
        self.from_esp += len(payload)
        while mask:
            low = mask & -mask
            mux_id = low.bit_length() - 1
            mask ^= low
            session = self.sessions.get(mux_id)
            if session is not None:
                session.mux_downstream(payload)
                self.delivered += len(payload)

    def esp_closed(self, mux_id):
        if mux_id in self.closing_ids:
            self.closing_ids.discard(mux_id)  # the ack of our close
            return
        session = self.sessions.pop(mux_id, None)
        if session is None:
            return
        self.drop_queue(mux_id)
        self.send(bytes((F_CLOSE, mux_id)))   # ack: the id is free on both sides
        session.board_closed = True
        session.close("the ESP closed it")    # after flushing what it still has

    # players

    def session_ended(self, session: BackendConn):
        """A player's backend connection is closing (any reason)."""
        mux_id = session.mux_id
        if self.sessions.get(mux_id) is session:
            del self.sessions[mux_id]
            self.drop_queue(mux_id)
            if not session.board_closed and not self.closed:
                self.closing_ids.add(mux_id)
                self.send(bytes((F_CLOSE, mux_id)))

    def pause_players(self, conn=None):
        """The ESP isn't keeping up with what we send it: stop reading players."""
        if conn is not None and conn is not self.conn:
            return
        self.players_paused = True
        for session in self.sessions.values():
            if not session.closing:
                session.transport.pause_reading()

    def resume_players(self, conn=None):
        if conn is not None and conn is not self.conn:
            return
        self.players_paused = False
        for session in self.sessions.values():
            if not session.closing and not session.up_held:
                session.transport.resume_reading()

    # the connection

    def conn_lost(self, conn, reason):
        """The link's TCP connection is closing. BIM3: hold the players for a
        resume; otherwise every player on the link goes too."""
        if conn is not self.conn or self.closed:
            return
        if not self.resumable or self.relay.stopping:
            self.end(reason)
            return
        self.conn = None
        self.held_at = time.monotonic()
        if self.ack_timer is not None:
            self.ack_timer.cancel()
            self.ack_timer = None
        if self.players_paused:
            self.resume_players()  # the old socket's full buffer is gone
        log.info("link %s connection lost (%s): holding %d player(s) for up to %g s",
                 self.addr, reason, len(self.sessions), self.relay.cfg.link_hold)

    def can_resume(self, token, board_rx):
        if not self.resumable or self.closed or token != self.token:
            return False
        delta = (board_rx - self.out_base) & 0xFFFFFFFF
        return delta <= len(self.out_log)

    def resume(self, conn: PublicConn, board_rx: int):
        """The ESP is back with our token: carry on over conn, resending
        what it is missing. Returns the reply for the handshake."""
        old = self.conn
        if old is not None and not old.closing:
            # Still open here (half-open: the ESP saw it die first)
            old.state = "replaced"
            old.close("replaced by a resumed connection from the ESP")
            old.transport.abort()
        delta = (board_rx - self.out_base) & 0xFFFFFFFF
        del self.out_log[:delta]
        self.out_base += delta
        held = time.monotonic() - self.held_at if self.held_at else 0.0
        self.conn, self.addr, self.held_at = conn, conn.addr, None
        self.resumes += 1
        conn.transport.write(bytes((1,)) + self.token + (self.rx_off & 0xFFFFFFFF).to_bytes(4, "big"))
        if self.out_log:
            conn.transport.write(bytes(self.out_log))
        self.last_tx = time.monotonic()
        log.info("link resumed from %s after %.1f s: %d player(s) kept, %d bytes resent to the ESP",
                 conn.addr, held, len(self.sessions), len(self.out_log))
        if self.players_paused:
            self.resume_players()
        self.pump()
        self.send_ack()

    def end(self, reason):
        """The link is over: every player on it goes."""
        if self.closed:
            return
        self.closed = True
        if self.ack_timer is not None:
            self.ack_timer.cancel()
            self.ack_timer = None
        if self.relay.link is self:
            self.relay.link = None
        conn, self.conn = self.conn, None
        if conn is not None and not conn.closing:
            conn.close(reason)
        sessions = list(self.sessions.values())
        self.sessions.clear()
        self.closing_ids.clear()
        self.queues.clear()
        self.turns.clear()
        self.out_log = bytearray()
        log.info("link %s closed after %s (%s): %d player(s) dropped; %s from the ESP "
                 "(%d data + %d broadcast frames), %s delivered to players; "
                 "%d waits for the ESP's credit; %d resume(s)",
                 self.addr, fmt_duration(time.monotonic() - self.up_at), reason, len(sessions),
                 fmt_bytes(self.from_esp), self.data_frames, self.bcast_frames,
                 fmt_bytes(self.delivered), self.credit_waits, self.resumes)
        for session in sessions:
            session.board_closed = True
            session.close("the ESP link closed")

    def housekeeping(self, now):
        cfg = self.relay.cfg
        if self.conn is None:
            if now - self.held_at >= cfg.link_hold:
                self.end(f"the ESP did not come back within {cfg.link_hold:g} s")
                return
        elif now - self.conn.last_rx >= cfg.link_timeout:
            self.conn.close(f"link timed out, nothing received for {cfg.link_timeout:g} s")
            if self.closed:
                return
        elif now - self.last_tx >= cfg.link_keepalive:
            if self.resumable and self.rx_off != self.rx_acked:
                self.send_ack()   # an ack is a keepalive too
            else:
                self.send(bytes((F_KEEPALIVE,)))
        for session in list(self.sessions.values()):
            session.check_progress(now)
            session.keep_alive(now)


# ------------------------------------------------------------------- relay --

class Relay:
    def __init__(self, cfg: argparse.Namespace, key: bytes):
        self.cfg = cfg
        self.key = key
        self.loop = None
        self.idle = collections.deque()     # authenticated idle spares, oldest first
        self.waiters = collections.deque()  # BackendConns waiting for a spare, by deadline
        self.conns = set()                  # every open Conn
        self.link = None                    # the ESP's multiplexed link, if up
        self.stopping = False
        self.limiter = LogLimiter(cfg.warn_interval)

    def add_spare(self, spare: PublicConn):
        """A tunnel connection finished the handshake."""
        while self.waiters:
            backend = self.waiters.popleft()
            if not backend.closing:
                log.info("spare registered from %s; handing it to a waiting player", spare.addr)
                self.pair(backend, spare)
                return
        # Poke the other idle spares. If the ESP rebooted, the spares it had
        # before are dead, and its new TCP stack answers this byte with a
        # reset, so they get dropped now instead of handed to a player. A live
        # spare just sees one more keepalive.
        for other in self.idle:
            other.send_keepalive()
        self.idle.append(spare)
        log.info("spare registered from %s (idle spares: %d)", spare.addr, len(self.idle))
        while len(self.idle) > self.cfg.max_spares:
            oldest = self.idle.popleft()
            oldest.close(f"over the limit of {self.cfg.max_spares} idle spares, "
                         "closed the oldest")

    def add_link(self, link: MuxLink):
        """An ESP finished the handshake with b"BIM1"/"BIM2" (or started a
        new BIM3 session): it is the link now."""
        old = self.link
        self.link = link
        if old is not None and not old.closed:
            # Only one board: a new link means it rebooted or reconnected
            old.end("replaced by a new link from the ESP")
        log.info("link registered from %s%s (idle spares: %d)", link.addr,
                 " (resumable)" if link.resumable else "", len(self.idle))
        while self.waiters:
            backend = self.waiters.popleft()
            if not backend.closing:
                self.attach_link(backend)

    def add_link3(self, conn: PublicConn, resume: bytes) -> MuxLink:
        """A BIM3 link connection: resume the held link if the ESP names it,
        else start a new session. Answers the ESP before any frame."""
        token, board_rx = resume[:8], int.from_bytes(resume[8:12], "big")
        busy = int.from_bytes(resume[12:16], "big")
        credit = int.from_bytes(resume[16:18], "big") or ESP_RX_CREDIT
        old = self.link
        if old is not None and old.can_resume(token, board_rx):
            old.resume(conn, board_rx)
            return old
        if old is not None and not old.closed and any(token):
            log.info("link from %s could not resume (%s); new session", conn.addr,
                     "unknown session" if token != old.token else "offset not kept")
        link = MuxLink(self, conn, True, resumable=True, credit=credit)
        # Ids the board still holds from its old session: not reused until
        # it closes them (its 0x03 then counts as the ack)
        link.closing_ids = {i for i in range(LINK_IDS) if busy >> i & 1}
        conn.transport.write(bytes((0,)) + link.token + bytes(4))
        self.add_link(link)
        return link

    def attach_link(self, backend: BackendConn):
        mux_id = self.link.free_id()
        if mux_id is None:
            log.warning("all %d link ids in use; closing Velocity's backend connection %s",
                        LINK_IDS, backend.addr)
            backend.close("no free link id")
            return
        self.link.sessions[mux_id] = backend
        backend.attach(self.link, mux_id)

    def claim_spare(self):
        """The newest idle spare (see "Spare order" at the top), or None."""
        while self.idle:
            spare = self.idle.pop()
            if not spare.closing:
                return spare
        return None

    def find_spare(self, backend: BackendConn):
        """Pair backend with a spare now, or queue it until one registers or
        its deadline passes."""
        if self.link is not None and not self.link.closed:
            self.attach_link(backend)
            return
        spare = self.claim_spare()
        if spare is not None:
            self.pair(backend, spare)
            return
        # Earliest deadline first: a connection back from a dead spare has
        # usually waited longest.
        i = len(self.waiters)
        while i > 0 and self.waiters[i - 1].deadline > backend.deadline:
            i -= 1
        self.waiters.insert(i, backend)
        backend.timer = self.loop.call_later(max(0.0, backend.deadline - time.monotonic()),
                                             backend.wait_expired)
        log.debug("Velocity backend connection %s is waiting for a spare", backend.addr)

    def pair(self, backend: BackendConn, spare: PublicConn):
        backend.stop_waiting()
        spare.state = "paired"
        spare.paired_at = time.monotonic()
        spare.rx_at_pair = spare.rx_bytes
        backend.link(spare)  # first, so flow control works for the write below
        spare.transport.write(PAIR + bytes(backend.replay or b""))  # all Velocity sent so far
        backend.attempts += 1
        log.info("player attached: Velocity %s <-> spare %s (idle spares left: %d%s)",
                 backend.addr, spare.addr, len(self.idle),
                 f", attempt {backend.attempts}" if backend.attempts > 1 else "")

    async def housekeeping(self):
        """Keepalives and idle timeouts for spares; rate-limited log summaries."""
        cfg = self.cfg
        tick = min(1.0, max(0.05, min(cfg.keepalive, cfg.idle_timeout, cfg.link_keepalive) / 4))
        while True:
            await asyncio.sleep(tick)
            try:
                now = time.monotonic()
                for spare in list(self.idle):
                    if now - spare.last_rx >= cfg.idle_timeout:
                        spare.close(f"timed out, nothing received for {cfg.idle_timeout:g} s")
                    elif now - spare.last_tx >= cfg.keepalive:
                        spare.send_keepalive()
                if self.link is not None and not self.link.closed:
                    self.link.housekeeping(now)
                # A player's spare that has gone silent: the ESP answers a
                # login at once and sends keep-alives every second in play, so
                # this long without a byte means the ESP's side is dead or
                # stuck. Close it, so the player gets an error instead of
                # hanging at login (seen 2026-11-27 after relay restarts).
                if cfg.paired_silence:
                    for conn in list(self.conns):
                        heard = max(conn.last_rx, conn.paired_at) if isinstance(conn, PublicConn) else now
                        if (isinstance(conn, PublicConn) and conn.state == "paired" and not conn.closing
                                and now - heard >= cfg.paired_silence):
                            log.warning("spare %s: nothing from the ESP for %.0f s while a player is on it; "
                                        "closing", conn.addr, now - heard)
                            conn.close(f"ESP silent for {cfg.paired_silence:g} s")
                self.limiter.flush()
            except Exception:
                log.exception("housekeeping failed")

    def on_loop_error(self, loop, context):
        exc = context.get("exception")
        self.limiter.log(logging.ERROR, "internal error", "internal error: %s",
                         context.get("message", "unexpected error"), exc_info=exc)

    async def run(self):
        cfg = self.cfg
        self.loop = asyncio.get_running_loop()
        self.loop.set_exception_handler(self.on_loop_error)
        public = await self.loop.create_server(
            lambda: PublicConn(self), cfg.public_host, cfg.public_port, backlog=256)
        backend = await self.loop.create_server(
            lambda: BackendConn(self), cfg.backend_host, cfg.backend_port, backlog=64)
        log.info("listening: public %s (players and ESP tunnels), backend %s; "
                 "players go to Velocity at %s with a PROXY v1 header",
                 fmt_addr((cfg.public_host, cfg.public_port)),
                 fmt_addr((cfg.backend_host, cfg.backend_port)),
                 fmt_addr((cfg.velocity_host, cfg.velocity_port)))
        log.debug("timeouts: sniff %g s, handshake %g s, spare wait %g s, keepalive %g s, "
                  "idle %g s, close %g s; max idle spares %d", cfg.sniff_timeout,
                  cfg.handshake_timeout, cfg.spare_wait, cfg.keepalive, cfg.idle_timeout,
                  cfg.close_timeout, cfg.max_spares)
        stop = asyncio.Event()
        for sig in (signal.SIGTERM, signal.SIGINT):
            self.loop.add_signal_handler(sig, stop.set)
        housekeeping = asyncio.create_task(self.housekeeping())
        try:
            await stop.wait()
            log.info("shutting down (%d idle spares, %d open connections)",
                     len(self.idle), len(self.conns))
        finally:
            self.stopping = True
            housekeeping.cancel()
            public.close()
            backend.close()
            for conn in list(self.conns):
                conn.transport.abort()
            await asyncio.sleep(0)


# ------------------------------------------------------------------ config --

def port_number(text: str) -> int:
    value = int(text)
    if not 0 < value < 65536:
        raise argparse.ArgumentTypeError(f"port out of range: {text}")
    return value


def positive_int(text: str) -> int:
    value = int(text)
    if value < 1:
        raise argparse.ArgumentTypeError(f"must be at least 1: {text}")
    return value


def seconds(text: str) -> float:
    value = float(text)
    if not (value > 0 and math.isfinite(value)):
        raise argparse.ArgumentTypeError(f"must be a positive number of seconds: {text}")
    return value


def log_level(text: str) -> str:
    level = text.upper()
    if level not in ("DEBUG", "INFO", "WARNING", "ERROR"):
        raise argparse.ArgumentTypeError(f"unknown log level: {text}")
    return level


def parse_args(argv=None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="bareiron tunnel relay: pairs ESP32 tunnel connections with "
                    "Velocity backend connections. Every option can also be set "
                    "with the environment variable shown.")

    def opt(flag, env, default, kind, text):
        # argparse runs `kind` on string defaults, so bad env values are reported cleanly.
        parser.add_argument(flag, type=kind, default=os.environ.get(env, str(default)),
                            help=f"{text} [{env}, default {default}]")

    opt("--public-host", "RELAY_PUBLIC_HOST", "0.0.0.0", str,
        "address for players and ESP tunnel connections")
    opt("--public-port", "RELAY_PUBLIC_PORT", 25565, port_number, "public port")
    opt("--backend-host", "RELAY_BACKEND_HOST", "127.0.0.1", str,
        "address Velocity connects to as its backend server")
    opt("--backend-port", "RELAY_BACKEND_PORT", 25566, port_number, "backend port")
    opt("--velocity-host", "RELAY_VELOCITY_HOST", "127.0.0.1", str,
        "Velocity's listener (it must have haproxy-protocol = true)")
    opt("--velocity-port", "RELAY_VELOCITY_PORT", 25577, port_number, "Velocity's port")
    opt("--secret-file", "RELAY_SECRET_FILE", "/etc/bareiron-tunnel/secret", str,
        "file holding the 64-hex-character tunnel key")
    opt("--max-spares", "RELAY_MAX_SPARES", 8, positive_int,
        "most idle spares kept; the oldest beyond this is closed")
    opt("--sniff-timeout", "RELAY_SNIFF_TIMEOUT", 5, seconds,
        "seconds to wait for the first 4 bytes on the public port")
    opt("--handshake-timeout", "RELAY_HANDSHAKE_TIMEOUT", 10, seconds,
        "seconds a tunnel connection has to finish the handshake")
    # Long enough for an ESP whose old connections were left half-open by a
    # relay restart (lost reset) to notice and reconnect (link 15 s, spares
    # 25 s), short of Velocity's 30 s read timeout
    opt("--spare-wait", "RELAY_SPARE_WAIT", 25, seconds,
        "seconds a backend connection waits for an idle spare")
    opt("--keepalive", "RELAY_KEEPALIVE", 8, seconds,
        "send 0x00 on an idle spare after this many seconds of sending nothing")
    opt("--idle-timeout", "RELAY_IDLE_TIMEOUT", 60, seconds,
        "close an idle spare after this many seconds of receiving nothing")
    opt("--close-timeout", "RELAY_CLOSE_TIMEOUT", 10, seconds,
        "seconds a closing socket may spend flushing before it is aborted")
    opt("--paired-silence", "RELAY_PAIRED_SILENCE", 20, float,
        "close a player's spare after this many seconds without a byte from the ESP; 0 = off")
    opt("--link-keepalive", "RELAY_LINK_KEEPALIVE", 2, seconds,
        "multiplexed link: send a keepalive after this many seconds of sending nothing")
    opt("--link-hold", "RELAY_LINK_HOLD", 75, seconds,
        "multiplexed link (BIM3): keep the players this long after the link's connection "
        "dies, for the ESP to resume (it gives up after 60 s)")
    opt("--inject-after", "RELAY_INJECT_AFTER", 4, float,
        "send a player in play a keep-alive of our own after this many seconds without "
        "anything from the ESP for them (stalls, link down); 0 = off")
    opt("--link-timeout", "RELAY_LINK_TIMEOUT", 8, seconds,
        "multiplexed link: close it after this many seconds of receiving nothing")
    opt("--session-buffer", "RELAY_SESSION_BUFFER", 16 * 1024 * 1024, positive_int,
        "multiplexed link: drop a player with more than this many bytes waiting for Velocity")
    opt("--keepalive-missed", "RELAY_KEEPALIVE_MISSED", 20, int,
        "multiplexed link: drop a player who left this many of the ESP's keep-alives "
        "(sent 1/s) unanswered for as many seconds; 0 = off")
    opt("--session-stall", "RELAY_SESSION_STALL", 20, seconds,
        "multiplexed link: drop a player whose connection takes nothing for this long")
    opt("--warn-interval", "RELAY_WARN_INTERVAL", 60, seconds,
        "window for rate-limiting repeated warnings (5 per window per kind)")
    opt("--log-level", "RELAY_LOG_LEVEL", "INFO", log_level, "DEBUG, INFO, WARNING or ERROR")
    return parser.parse_args(argv)


class JournalFormatter(logging.Formatter):
    """Prefixes lines with <priority> so journald records the log level."""
    PRIORITY = {logging.DEBUG: 7, logging.INFO: 6, logging.WARNING: 4,
                logging.ERROR: 3, logging.CRITICAL: 2}

    def format(self, record):
        return f"<{self.PRIORITY.get(record.levelno, 6)}>{super().format(record)}"


def stderr_is_journal() -> bool:
    try:
        dev, ino = (int(x) for x in os.environ["JOURNAL_STREAM"].split(":"))
        st = os.fstat(sys.stderr.fileno())
        return (st.st_dev, st.st_ino) == (dev, ino)
    except (KeyError, ValueError, OSError):
        return False


def setup_logging(level: str):
    handler = logging.StreamHandler(sys.stderr)
    if stderr_is_journal():  # journald adds its own timestamps
        handler.setFormatter(JournalFormatter("%(levelname)s %(message)s"))
    else:
        handler.setFormatter(logging.Formatter("%(asctime)s %(levelname)s %(message)s"))
    root = logging.getLogger()
    root.addHandler(handler)
    root.setLevel(level)


def main(argv=None) -> int:
    cfg = parse_args(argv)
    setup_logging(cfg.log_level)
    try:
        key = load_key(cfg.secret_file)
    except (OSError, ValueError) as exc:
        log.critical("cannot load the tunnel secret: %s", exc)
        return 2
    try:
        asyncio.run(Relay(cfg, key).run())
    except OSError as exc:  # e.g. a port already in use
        log.critical("cannot start: %s", exc)
        return 1
    except KeyboardInterrupt:
        return 130
    return 0


if __name__ == "__main__":
    sys.exit(main())
