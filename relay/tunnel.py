#!/usr/bin/env python3
r"""bareiron tunnel relay (tunnel protocol v1).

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
    The relay takes the newest idle spare (waiting up to 10 s for one), sends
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
spare for 20 s, and closes the spare if it has received nothing for 60 s. A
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
            if self.buf[:len(MAGIC)] != MAGIC:
                self.start_player()
                return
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
            if len(self.buf) < MAC_LEN:
                return
            proof, rest = bytes(self.buf[:MAC_LEN]), bytes(self.buf[MAC_LEN:])
            self.buf = bytearray()
            expected = esp_mac(self.relay.key, self.esp_nonce, self.relay_nonce)
            if not hmac.compare_digest(proof, expected):
                self.relay.limiter.log(logging.WARNING, "auth rejected",
                                       "auth rejected from %s: wrong tunnel HMAC", self.addr)
                self.close("auth rejected")
                return
            self.cancel_timer()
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

    def on_closing(self):
        self.cancel_timer()
        if self.state == "idle":
            try:
                self.relay.idle.remove(self)
            except ValueError:
                pass

    def on_lost(self, exc):
        relay, state = self.relay, self.state
        if state == "idle":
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

    def connection_made(self, transport):
        super().connection_made(transport)
        self.relay.find_spare(self)

    def on_data(self, data):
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

    def on_closing(self):
        self.stop_waiting()

    def on_lost(self, exc):
        if self.peer is None and self.reason != "no spare available":
            log.debug("Velocity backend connection %s ended before pairing: %s",
                      self.addr, self.reason)


# ------------------------------------------------------------------- relay --

class Relay:
    def __init__(self, cfg: argparse.Namespace, key: bytes):
        self.cfg = cfg
        self.key = key
        self.loop = None
        self.idle = collections.deque()     # authenticated idle spares, oldest first
        self.waiters = collections.deque()  # BackendConns waiting for a spare, by deadline
        self.conns = set()                  # every open Conn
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
        tick = min(1.0, max(0.05, min(cfg.keepalive, cfg.idle_timeout) / 4))
        while True:
            await asyncio.sleep(tick)
            try:
                now = time.monotonic()
                for spare in list(self.idle):
                    if now - spare.last_rx >= cfg.idle_timeout:
                        spare.close(f"timed out, nothing received for {cfg.idle_timeout:g} s")
                    elif now - spare.last_tx >= cfg.keepalive:
                        spare.send_keepalive()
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
    opt("--spare-wait", "RELAY_SPARE_WAIT", 10, seconds,
        "seconds a backend connection waits for an idle spare")
    opt("--keepalive", "RELAY_KEEPALIVE", 20, seconds,
        "send 0x00 on an idle spare after this many seconds of sending nothing")
    opt("--idle-timeout", "RELAY_IDLE_TIMEOUT", 60, seconds,
        "close an idle spare after this many seconds of receiving nothing")
    opt("--close-timeout", "RELAY_CLOSE_TIMEOUT", 10, seconds,
        "seconds a closing socket may spend flushing before it is aborted")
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
