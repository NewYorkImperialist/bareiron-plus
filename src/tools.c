#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>

#ifdef ESP_PLATFORM
  #include "lwip/sockets.h"
  #include "lwip/netdb.h"
  #include "esp_timer.h"
  #include "esp_heap_caps.h"
#else
  #ifdef _WIN32
    #include <winsock2.h>
    #include <ws2tcpip.h>
  #else
    #include <sys/socket.h>
    #include <arpa/inet.h>
  #endif
  #include <unistd.h>
  #include <time.h>
  #ifndef CLOCK_MONOTONIC
    #define CLOCK_MONOTONIC 1
  #endif
#endif

#include "globals.h"
#include "varnum.h"
#include "procedures.h"
#include "tools.h"
#include "mux.h"

#ifndef htonll
  static uint64_t htonll (uint64_t value) {
  #if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return ((uint64_t)htonl((uint32_t)(value >> 32))) |
           ((uint64_t)htonl((uint32_t)(value & 0xFFFFFFFF)) << 32);
  #else
    return value;
  #endif
  }
#endif

/*
 * Receive stash. While send_raw waits for room to send, it keeps reading
 * that same client's incoming bytes into this buffer. Without it there is
 * a deadlock: lwIP drops whole incoming data segments, including the ACKs
 * they carry, once a socket's inbox is full. A player who keeps sending
 * movement while we wait to send them chunks fills that inbox, our sends
 * are never acknowledged, and the connection times out after 15 s. This
 * showed up as soon as a single packet was lost on the relay tunnel.
 * recv_all and peek_recv read stashed bytes first, so nothing is lost.
 * It holds one client's bytes at a time (sends block one client at a time).
 */
#define STASH_SIZE 4096
static uint8_t *stash = NULL; // allocated on first use, not at boot
static int stash_fd = -1;
static int stash_start = 0, stash_end = 0; // unread bytes are [start, end)

static void stashFill (int client_fd) {
  // Still holding unread bytes of another client: leave them alone
  if (stash_fd != client_fd && stash_end > stash_start) return;
  if (stash == NULL) {
    stash = malloc(STASH_SIZE);
    if (stash == NULL) return;
  }
  if (stash_fd != client_fd || stash_start == stash_end) {
    stash_fd = client_fd;
    stash_start = stash_end = 0;
  } else if (stash_start > 0) {
    memmove(stash, stash + stash_start, stash_end - stash_start);
    stash_end -= stash_start;
    stash_start = 0;
  }
  while (stash_end < STASH_SIZE) {
    ssize_t r = recv(client_fd, (char *)stash + stash_end, STASH_SIZE - stash_end, 0);
    if (r <= 0) break; // nothing more right now (EOF/errors show up on the next real read)
    stash_end += r;
  }
}

// Moves up to n stashed bytes of this client into buf
static size_t stashTake (int client_fd, void *buf, size_t n) {
  if (stash_fd != client_fd || stash_end <= stash_start) return 0;
  size_t have = stash_end - stash_start;
  if (have > n) have = n;
  memcpy(buf, stash + stash_start, have);
  stash_start += have;
  return have;
}

// recv() that also understands the virtual fds of players on the
// multiplexed link (see mux.c)
static ssize_t sockRecv (int fd, void *buf, size_t n, int peek) {
  #ifdef TUNNEL_MUX
  if (isVirtualFd(fd)) return muxRecv(fd, buf, n, peek);
  #endif
  return recv(fd, (char *)buf, n, peek ? MSG_PEEK : 0);
}

// Like recv(client_fd, buf, n, MSG_PEEK), but includes stashed bytes.
// If the connection is closed before n bytes are available, returns 0.
ssize_t peek_recv (int client_fd, void *buf, size_t n) {
  #ifdef TUNNEL_MUX
  // Link players: report nothing until a whole packet is queued, so the
  // packet handlers never wait inside recv_all for the rest of one
  if (isVirtualFd(client_fd)) {
    ssize_t r = muxRecv(client_fd, buf, n, 1);
    if (r > 0 && !muxPacketReady(client_fd)) { errno = EAGAIN; return -1; }
    return r;
  }
  #endif
  size_t have = 0;
  if (stash_fd == client_fd && stash_end > stash_start) {
    have = stash_end - stash_start;
    if (have > n) have = n;
    memcpy(buf, stash + stash_start, have);
    if (have == n) return have;
  }
  ssize_t r = sockRecv(client_fd, (char *)buf + have, n - have, 1);
  if (r == 0) return 0; // closed: a partial packet can never complete
  if (r < 0) return have > 0 ? (ssize_t)have : r; // errno stays set for the caller
  return have + r;
}

// Keep track of the total amount of bytes received with recv_all
// Helps notice misread packets and clean up after errors
uint64_t total_bytes_received = 0;

// Where the packet being handled ends (in total_bytes_received), set by
// the main loop. Reads never go past it: a field that claims more bytes
// than its packet has (a bad string or array length) gets zeros instead
// of the next packets' bytes, so it can't wait on the connection for more
// (stalling everyone) or knock the stream out of step.
uint64_t recv_limit = UINT64_MAX;
uint8_t recv_overread = false;

ssize_t recv_all (int client_fd, void *buf, size_t n, uint8_t require_first) {
  if (total_bytes_received + n > recv_limit) {
    size_t allowed = total_bytes_received < recv_limit ? recv_limit - total_bytes_received : 0;
    memset((char *)buf + allowed, 0, n - allowed);
    recv_overread = true;
    if (allowed == 0) return n;
    ssize_t r = recv_all(client_fd, buf, allowed, require_first);
    return r == (ssize_t)allowed ? (ssize_t)n : r;
  }
  flush_send();
  char *p = buf;
  size_t total = 0;

  // Track time of last meaningful network update
  // Used to handle timeout when client is stalling
  int64_t last_update_time = get_program_time();

  // Bytes stashed while we were sending to this client come first
  total += stashTake(client_fd, p, n);

  // If requested, exit early when first byte not immediately available
  if (require_first && total == 0) {
    ssize_t r = sockRecv(client_fd, p, 1, 1);
    if (r <= 0) {
      if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        return 0; // no first byte available yet
      }
      return -1; // error or connection closed
    }
  }

  // Busy-wait (with task yielding) until we get exactly n bytes
  while (total < n) {
    ssize_t r = sockRecv(client_fd, p + total, n - total, 0);
    if (r < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        // handle network timeout
        if (get_program_time() - last_update_time > NETWORK_TIMEOUT_TIME) {
          disconnectClient(&client_fd, -1);
          return -1;
        }
        task_yield();
        continue;
      } else {
        total_bytes_received += total;
        return -1; // real error
      }
    } else if (r == 0) {
      // connection closed before full read
      total_bytes_received += total;
      return total;
    }
    total += r;
    last_update_time = get_program_time();
  }

  total_bytes_received += total;
  return total; // got exactly n bytes
}

/*
 * How long a send may make no progress at all before the client is
 * dropped (cause -2). Longer than NETWORK_TIMEOUT_TIME (15 s), so a slow
 * or briefly stalled uplink (WiFi retries, TCP retransmit backoff) loads
 * slowly instead of kicking the player. It can't be much longer, though:
 * a blocked send stalls the whole game loop, so nobody else gets anything
 * meanwhile (no keep-alives, no ticks), and Velocity (read-timeout 30 s)
 * and the vanilla client (30 s read timeout) drop any connection that has
 * been silent for 30 s. Waiting past that can't save the stalled player
 * (Velocity has given up on them too) and gets everyone else dropped.
 * 25 s leaves a few seconds for the loop to get back to the others.
 */
#define SEND_TIMEOUT_TIME 25000000

/*
 * While a send waits, everyone else's input and unsent data keeps piling
 * up in heap. With 3-4 players this ran the board out of memory (free
 * heap at ~1.5 KB), and then every connection failed together. So when
 * free heap is this low and the send has made no progress for
 * SEND_STALL_LOW_HEAP_TIME, drop just the stalled player early.
 */
#define SEND_LOW_HEAP_BYTES 12000
#define SEND_STALL_LOW_HEAP_TIME 3000000
static uint8_t heapIsLow (void) {
  #ifdef ESP_PLATFORM
    return heap_caps_get_free_size(MALLOC_CAP_8BIT) < SEND_LOW_HEAP_BYTES;
  #else
    return 0;
  #endif
}

// Drops a client whose send stalled. Inside another client's disconnect
// (telling the others it left), a whole nested disconnect would stack up
// once per stalled player (a relay outage stalls them all) on the 6 KB
// game task stack: there the connection is only shut down, so sends to it
// fail at once, and the main loop cleans it up when it reads it next.
static void dropStalledClient (int client_fd, int cause) {
  if (disconnect_depth) {
    discard_send(client_fd);
    shutdownClient(client_fd);
    return;
  }
  disconnectClient(&client_fd, cause);
}

int64_t send_wait_us = 0; // time spent waiting on the network, for stats
static uint32_t bcast_mask = 0; // see bcastStart
static ssize_t send_raw (int client_fd, const void *buf, ssize_t len) {
  #ifdef TUNNEL_MUX
  // Players on the multiplexed link: queued for the VM, never a wait on
  // this one player (see mux.c)
  if (isVirtualFd(client_fd)) return muxSend(client_fd, 0, buf, len);
  if (client_fd == MUXCAST_FD) return muxSend(MUXCAST_FD, bcast_mask, buf, len);
  #endif

  // Treat any input buffer as *uint8_t for simplicity
  const uint8_t *p = (const uint8_t *)buf;
  ssize_t sent = 0;

  // Track time of last meaningful network update
  // Used to handle timeout when client is stalling
  int64_t last_update_time = get_program_time();

  // Busy-wait (with task yielding) until all data has been sent
  while (sent < len) {
    #ifdef _WIN32
      ssize_t n = send(client_fd, p + sent, len - sent, 0);
    #else
      ssize_t n = send(client_fd, p + sent, len - sent, MSG_NOSIGNAL);
    #endif
    if (n > 0) { // some data was sent, log it
      sent += n;
      last_update_time = get_program_time();
      continue;
    }
    if (n == 0) { // connection was closed, treat this as an error
      errno = ECONNRESET;
      return -1;
    }
    // not yet ready to transmit, try again
    #ifdef _WIN32 //handles windows socket timeout
      int err = WSAGetLastError();
      if (err == WSAEWOULDBLOCK || err == WSAEINTR) {
    #else
    if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
    #endif
      // handle network timeout
      int64_t stalled = get_program_time() - last_update_time;
      if (stalled > SEND_TIMEOUT_TIME) {
        dropStalledClient(client_fd, -2);
        return -1;
      }
      if (stalled > SEND_STALL_LOW_HEAP_TIME && heapIsLow()) {
        dropStalledClient(client_fd, -3);
        return -1;
      }
      // Keep reading this client's input while we wait (see stashFill)
      stashFill(client_fd);
      task_yield();
      continue;
    }
    return -1; // real error
  }

  return sent;
}

/*
 * Outgoing data is collected in one buffer and sent in large pieces.
 * Packets are built from many tiny writes (one byte, one int), and
 * sending each one separately made a 150 KB chunk take over a second.
 * The buffer belongs to one client at a time and is flushed when a
 * different client is written to, when it fills up, before reading,
 * and once per main loop iteration.
 * 2 KB is plenty for that: what costs time is the per-write overhead of
 * tiny writes, and a piece of 2 KB is already more than one TCP segment
 * (1440) and one link frame's worth of header overhead (4 bytes) is 0.2%.
 * Writes of 2 KB or more (chunk data, light arrays) skip the buffer.
 */
#define SEND_BUF_LEN 2048
static uint8_t send_buf[SEND_BUF_LEN];
static int send_buf_len = 0;
static int send_buf_fd = -1;

void flush_send () {
  if (send_buf_len == 0) return;
  // Reset first, so a disconnect triggered inside send_raw can't re-flush
  int fd = send_buf_fd, len = send_buf_len;
  send_buf_len = 0;
  send_buf_fd = -1;
  int64_t t0 = get_program_time();
  send_raw(fd, send_buf, len);
  send_wait_us += get_program_time() - t0;
}

void discard_send (int client_fd) {
  if (stash_fd == client_fd) {
    stash_fd = -1;
    stash_start = stash_end = 0;
  }
  if (send_buf_fd == client_fd) { send_buf_len = 0; send_buf_fd = -1; }
}

static ssize_t send_buffered (int client_fd, const void *buf, ssize_t len) {
  // A flush can drop a stalled client (send_raw -> disconnectClient), and
  // the leave messages that sends to everyone else land in this buffer.
  // So check again after every flush: appending to another client's bytes
  // would hand their packets to this connection (play packets reaching a
  // client Velocity still has in the login state: "did not decode
  // successfully"), and could overflow send_buf.
  while (send_buf_len > 0 && (send_buf_fd != client_fd || send_buf_len + len > SEND_BUF_LEN)) {
    flush_send();
  }
  if (len >= SEND_BUF_LEN) return send_raw(client_fd, buf, len);
  memcpy(send_buf + send_buf_len, buf, len);
  send_buf_len += len;
  send_buf_fd = client_fd;
  return len;
}

/*
 * Compression framing, used only on connections from Velocity.
 * After Set Compression, every packet must be framed as
 *   [length] [uncompressed length, 0 = not compressed] [data]
 * Rather than touch the ~100 places that write packets, the outgoing
 * byte stream is rewritten here: each packet's length prefix is parsed
 * and replaced with (length + 1) followed by a 0 byte.
 * Velocity drops the connection when a packet sent that way is as big as
 * the threshold, and also when a compressed one is smaller. So packets of
 * COMPRESSION_THRESHOLD bytes or more (big Nether chunks) are wrapped in
 * zlib as "stored" deflate blocks: the raw bytes behind a 5-byte header
 * per 65535 bytes, and an Adler-32 checksum computed on the way through.
 * Only the light data is really compressed (see sendCompressedPacket).
 */
#define COMPRESSION_THRESHOLD 32768 // sent in Set Compression (main.c)
#define STORED_BLOCK_MAX 65535
static struct {
  int fd;            // -1 = unused slot
  int remaining;     // bytes left in the current packet's body
  union {
    // Between packets: the length prefix being parsed
    struct { uint32_t acc; uint8_t shift; } len;
    // Inside a packet: whether it's zlib-wrapped, and its Adler-32 so far
    struct { uint32_t adler; uint8_t on; } zlib;
  } u;
} framed[MAX_PLAYERS + 1]; // + 1 for MUXCAST_FD
static int framed_init = 0;

static int framedSlot (int client_fd) {
  if (!framed_init) {
    for (int i = 0; i < MAX_PLAYERS + 1; i ++) framed[i].fd = -1;
    framed_init = 1;
  }
  for (int i = 0; i < MAX_PLAYERS + 1; i ++) if (framed[i].fd == client_fd) return i;
  return -1;
}

int isFramed (int client_fd) {
  return client_fd != -1 && framedSlot(client_fd) != -1;
}

void setFramed (int client_fd, int on) {
  int i = framedSlot(client_fd);
  if (!on) { if (i != -1) framed[i].fd = -1; return; }
  if (i == -1) i = framedSlot(-1);
  if (i == -1) return;
  framed[i].fd = client_fd;
  framed[i].remaining = 0;
  framed[i].u.len.acc = 0;
  framed[i].u.len.shift = 0;
}

static void sendVarIntBuffered (int client_fd, uint32_t value) {
  uint8_t tmp[5]; int n = 0;
  while (value & ~0x7Fu) { tmp[n ++] = (value & 0x7F) | 0x80; value >>= 7; }
  tmp[n ++] = value;
  send_buffered(client_fd, tmp, n);
}

// zlib's checksum, reduced every 5552 bytes like zlib does (no overflow)
static uint32_t adler32Update (uint32_t adler, const uint8_t *p, size_t n) {
  uint32_t a = adler & 0xFFFF, b = adler >> 16;
  while (n > 0) {
    size_t k = n < 5552 ? n : 5552;
    n -= k;
    while (k --) { a += *p ++; b += a; }
    a %= 65521;
    b %= 65521;
  }
  return (b << 16) | a;
}

// Header of the stored block that starts `left` bytes before the end of a
// packet. Blocks are counted from the end (the first one takes the odd
// size), so `remaining` alone says where each block starts.
static void sendStoredBlockHeader (int client_fd, uint32_t left) {
  uint32_t n = left % STORED_BLOCK_MAX;
  if (n == 0) n = STORED_BLOCK_MAX;
  uint8_t header[5] = { left <= STORED_BLOCK_MAX, n & 0xFF, n >> 8, ~n & 0xFF, (~n >> 8) & 0xFF };
  send_buffered(client_fd, header, 5);
}

static void bcastWrite (const uint8_t *p, ssize_t len);

ssize_t send_all (int client_fd, const void *buf, ssize_t len) {
  if (client_fd == BCAST_FD) { bcastWrite(buf, len); return len; }
  int slot = framed_init ? framedSlot(client_fd) : -1;
  if (slot == -1) return send_buffered(client_fd, buf, len);
  const uint8_t *p = buf;
  ssize_t i = 0;
  while (i < len) {
    if (framed[slot].remaining > 0) {
      ssize_t n = len - i;
      if (n > framed[slot].remaining) n = framed[slot].remaining;
      if (framed[slot].u.zlib.on) {
        uint32_t in_block = framed[slot].remaining % STORED_BLOCK_MAX;
        if (in_block == 0) {
          sendStoredBlockHeader(client_fd, framed[slot].remaining);
          in_block = STORED_BLOCK_MAX;
        }
        if (n > in_block) n = in_block;
        framed[slot].u.zlib.adler = adler32Update(framed[slot].u.zlib.adler, p + i, n);
      }
      send_buffered(client_fd, p + i, n);
      framed[slot].remaining -= n;
      i += n;
      if (framed[slot].remaining > 0) continue;
      if (framed[slot].u.zlib.on) {
        uint32_t adler = framed[slot].u.zlib.adler;
        uint8_t trailer[4] = { adler >> 24, adler >> 16, adler >> 8, adler };
        send_buffered(client_fd, trailer, 4);
      }
      framed[slot].u.len.acc = 0;
      framed[slot].u.len.shift = 0;
      continue;
    }
    // Parsing a packet length prefix
    uint8_t b = p[i ++];
    framed[slot].u.len.acc |= (uint32_t)(b & 0x7F) << framed[slot].u.len.shift;
    framed[slot].u.len.shift += 7;
    if (b & 0x80) continue;
    uint32_t packet_len = framed[slot].u.len.acc;
    framed[slot].u.len.acc = 0;
    framed[slot].u.len.shift = 0;
    framed[slot].remaining = packet_len;
    if (packet_len < COMPRESSION_THRESHOLD) {
      sendVarIntBuffered(client_fd, packet_len + 1);
      uint8_t zero = 0;
      send_buffered(client_fd, &zero, 1);
      framed[slot].u.zlib.on = 0;
      continue;
    }
    // [length] [uncompressed length] [zlib header] [blocks] [Adler-32]
    uint32_t blocks = (packet_len + STORED_BLOCK_MAX - 1) / STORED_BLOCK_MAX;
    uint32_t zlib_len = 2 + 5 * blocks + packet_len + 4;
    sendVarIntBuffered(client_fd, sizeVarInt(packet_len) + zlib_len);
    sendVarIntBuffered(client_fd, packet_len);
    static const uint8_t zlib_header[2] = { 0x78, 0x01 };
    send_buffered(client_fd, zlib_header, 2);
    framed[slot].u.zlib.adler = 1;
    framed[slot].u.zlib.on = 1;
    // A full-size first block gets its header with its first byte, above
    if (packet_len % STORED_BLOCK_MAX) sendStoredBlockHeader(client_fd, packet_len);
  }
  return len;
}

// Sends an already zlib-compressed packet on a framed connection.
// Must be called between packets, not in the middle of one, with an
// uncompressed_len of at least COMPRESSION_THRESHOLD (Velocity rejects
// smaller compressed packets).
void sendCompressedPacket (int client_fd, const uint8_t *data, int data_len, int uncompressed_len) {
  int n = 0; uint32_t v = uncompressed_len;
  do { n ++; v >>= 7; } while (v);
  sendVarIntBuffered(client_fd, n + data_len);
  sendVarIntBuffered(client_fd, uncompressed_len);
  send_buffered(client_fd, data, data_len);
}

/*
 * Connections that arrived through the relay tunnel (see tunnel.c). They
 * come from Velocity, which has verified the player's account (online
 * mode), so isTrustedProxy treats them like the proxy itself.
 */
static int trusted_fds[MAX_PLAYERS] = { [0 ... MAX_PLAYERS - 1] = -1 };

void setTrusted (int fd, int on) {
  if (fd == -1) return;
  int free_slot = -1;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (trusted_fds[i] == fd) {
      if (!on) trusted_fds[i] = -1;
      return;
    }
    if (trusted_fds[i] == -1 && free_slot == -1) free_slot = i;
  }
  if (on && free_slot != -1) trusted_fds[free_slot] = fd;
}

int isTrusted (int fd) {
  if (fd == -1) return 0;
  for (int i = 0; i < MAX_PLAYERS; i ++) if (trusted_fds[i] == fd) return 1;
  return 0;
}

/*
 * Broadcasts. Many packets go to every player (mob and player movement):
 *
 *   bcastStart();
 *   for (...) bcastAdd(player_data[i].client_fd);    // recipients
 *   sc_teleportEntity(BCAST_FD, ...);                // the packet(s), once
 *   bcastEnd();
 *
 * Players on the multiplexed link get ONE framed copy on the link with a
 * mask of their ids, and the VM copies it to each of them. Everyone else
 * (direct connections, legacy tunnel spares) gets their own copy as before.
 * The packets are collected in bcast_buf and passed on at bcastEnd, or
 * when it fills up: then the whole packets so far go out, so a recipient's
 * stream never stops mid-packet (a disconnect in between sends to others).
 * Only whole packets that are identical for every recipient belong in a
 * broadcast.
 */
#define BCAST_BUF_LEN 1024
static uint8_t bcast_buf[BCAST_BUF_LEN];
static int bcast_len = 0;
static int bcast_fds[MAX_PLAYERS];
static int bcast_count = 0;
static uint8_t bcast_active = 0;
// Packet boundaries in bcast_buf: where the last whole packet ends, and the
// parser state for the packet after it
static int bcast_whole = 0;
static uint32_t bcast_rem = 0, bcast_acc = 0;
static uint8_t bcast_shift = 0;

// Passes on the first len bytes of bcast_buf
static void bcastFlush (int len) {
  if (len == 0) return;
  for (int i = 0; i < bcast_count; i ++) send_all(bcast_fds[i], bcast_buf, len);
  if (bcast_mask) send_all(MUXCAST_FD, bcast_buf, len);
  memmove(bcast_buf, bcast_buf + len, bcast_len - len);
  bcast_len -= len;
  bcast_whole -= len;
}

static void bcastWrite (const uint8_t *p, ssize_t len) {
  if (!bcast_active) return;
  while (len > 0) {
    if (bcast_len == BCAST_BUF_LEN) {
      // Whole packets only, unless a single packet is bigger than the buffer
      bcastFlush(bcast_whole > 0 ? bcast_whole : bcast_len);
      if (bcast_whole < 0) bcast_whole = 0;
    }
    uint8_t b = *p ++;
    len --;
    bcast_buf[bcast_len ++] = b;
    if (bcast_rem > 0) {
      if (-- bcast_rem == 0) bcast_whole = bcast_len;
      continue;
    }
    // Length prefix of the next packet
    bcast_acc |= (uint32_t)(b & 0x7F) << bcast_shift;
    bcast_shift += 7;
    if (b & 0x80) continue;
    bcast_rem = bcast_acc;
    bcast_acc = 0;
    bcast_shift = 0;
    if (bcast_rem == 0) bcast_whole = bcast_len;
  }
}

void bcastStart (void) {
  if (bcast_active) bcastEnd();
  bcast_active = 1;
  bcast_count = 0;
  bcast_mask = 0;
  bcast_len = 0;
  bcast_whole = 0;
  bcast_rem = bcast_acc = 0;
  bcast_shift = 0;
  #ifdef TUNNEL_MUX
  // The link copy gets the same compression framing as every link player
  if (!isFramed(MUXCAST_FD)) setFramed(MUXCAST_FD, true);
  #endif
}

void bcastAdd (int client_fd) {
  if (!bcast_active || client_fd == -1) return;
  #if defined(TUNNEL_MUX) && !defined(MUX_NO_BCAST)
  if (isVirtualFd(client_fd) && isFramed(client_fd) && muxIsOpen(client_fd)) {
    bcast_mask |= 1u << (client_fd - VFD_BASE);
    return;
  }
  #endif
  for (int i = 0; i < bcast_count; i ++) if (bcast_fds[i] == client_fd) return;
  if (bcast_count < MAX_PLAYERS) bcast_fds[bcast_count ++] = client_fd;
}

void bcastEnd (void) {
  if (!bcast_active) return;
  bcastFlush(bcast_len);
  // The link copy goes out with this broadcast's mask
  if (send_buf_fd == MUXCAST_FD) flush_send();
  bcast_active = 0;
  bcast_mask = 0;
}

// Closes a client connection (disconnectClient). reset drops unsent data
// at once instead of letting TCP retry it.
void closeClientSocket (int client_fd, int reset) {
  #ifdef TUNNEL_MUX
  if (isVirtualFd(client_fd)) { muxClose(client_fd); return; }
  #endif
  if (reset) {
    struct linger lg = { 1, 0 };
    setsockopt(client_fd, SOL_SOCKET, SO_LINGER, (const char *)&lg, sizeof lg);
  }
  #ifdef _WIN32
  closesocket(client_fd);
  #else
  close(client_fd);
  #endif
}

// Ends a connection after what was sent so far; the main loop then sees
// it closed and cleans up (kicks, whitelist rejects)
void shutdownClient (int client_fd) {
  #ifdef TUNNEL_MUX
  if (isVirtualFd(client_fd)) { muxShutdown(client_fd); return; }
  #endif
  shutdown(client_fd, SHUT_RDWR);
}

// flush_send, and on the multiplexed link also wait (up to 2 s) until
// the queued data has left the board (before a restart)
void flush_all_out (void) {
  flush_send();
  #ifdef TUNNEL_MUX
  muxDrain(2000000);
  #endif
}

void discard_all (int client_fd, size_t remaining, uint8_t require_first) {
  while (remaining > 0) {
    size_t recv_n = remaining > MAX_RECV_BUF_LEN ? MAX_RECV_BUF_LEN : remaining;
    ssize_t received = recv_all(client_fd, recv_buffer, recv_n, require_first);
    // 0: the connection closed (recv_all returns at once from then on), so
    // looping on would never end
    if (received <= 0) return;
    if (received > remaining) return;
    remaining -= received;
    require_first = false;
  }
}

ssize_t writeByte (int client_fd, uint8_t byte) {
  return send_all(client_fd, &byte, 1);
}
ssize_t writeUint16 (int client_fd, uint16_t num) {
  uint16_t be = htons(num);
  return send_all(client_fd, &be, sizeof(be));
}
ssize_t writeUint32 (int client_fd, uint32_t num) {
  uint32_t be = htonl(num);
  return send_all(client_fd, &be, sizeof(be));
}
ssize_t writeUint64 (int client_fd, uint64_t num) {
  uint64_t be = htonll(num);
  return send_all(client_fd, &be, sizeof(be));
}
ssize_t writeFloat (int client_fd, float num) {
  uint32_t bits;
  memcpy(&bits, &num, sizeof(bits));
  bits = htonl(bits);
  return send_all(client_fd, &bits, sizeof(bits));
}
ssize_t writeDouble (int client_fd, double num) {
  uint64_t bits;
  memcpy(&bits, &num, sizeof(bits));
  bits = htonll(bits);
  return send_all(client_fd, &bits, sizeof(bits));
}

uint8_t readByte (int client_fd) {
  recv_count = recv_all(client_fd, recv_buffer, 1, false);
  return recv_buffer[0];
}
uint16_t readUint16 (int client_fd) {
  recv_count = recv_all(client_fd, recv_buffer, 2, false);
  return ((uint16_t)recv_buffer[0] << 8) | recv_buffer[1];
}
int16_t readInt16 (int client_fd) {
  recv_count = recv_all(client_fd, recv_buffer, 2, false);
  return ((int16_t)recv_buffer[0] << 8) | (int16_t)recv_buffer[1];
}
uint32_t readUint32 (int client_fd) {
  recv_count = recv_all(client_fd, recv_buffer, 4, false);
  return ((uint32_t)recv_buffer[0] << 24) |
         ((uint32_t)recv_buffer[1] << 16) |
         ((uint32_t)recv_buffer[2] << 8) |
         ((uint32_t)recv_buffer[3]);
}
uint64_t readUint64 (int client_fd) {
  recv_count = recv_all(client_fd, recv_buffer, 8, false);
  return ((uint64_t)recv_buffer[0] << 56) |
         ((uint64_t)recv_buffer[1] << 48) |
         ((uint64_t)recv_buffer[2] << 40) |
         ((uint64_t)recv_buffer[3] << 32) |
         ((uint64_t)recv_buffer[4] << 24) |
         ((uint64_t)recv_buffer[5] << 16) |
         ((uint64_t)recv_buffer[6] << 8) |
         ((uint64_t)recv_buffer[7]);
}
int64_t readInt64 (int client_fd) {
  // (shifting a byte of 128 or more into the sign bit of a signed value is
  // undefined, so go through the unsigned read)
  return (int64_t)readUint64(client_fd);
}
float readFloat (int client_fd) {
  uint32_t bytes = readUint32(client_fd);
  float output;
  memcpy(&output, &bytes, sizeof(output));
  return output;
}
double readDouble (int client_fd) {
  uint64_t bytes = readUint64(client_fd);
  double output;
  memcpy(&output, &bytes, sizeof(output));
  return output;
}

// Receive length prefixed data with bounds checking
ssize_t readLengthPrefixedData (int client_fd) {
  uint32_t length = readVarInt(client_fd);
  if (length >= MAX_RECV_BUF_LEN) {
    printf("ERROR: Received length (%lu) exceeds maximum (%u)\n", length, MAX_RECV_BUF_LEN);
    disconnectClient(&client_fd, -1);
    recv_count = -1; // callers stop on -1
    return -1;
  }
  return recv_all(client_fd, recv_buffer, length, false);
}

// Reads a networked string into recv_buffer
void readString (int client_fd) {
  recv_count = readLengthPrefixedData(client_fd);
  // recv_count is -1 after an error (callers check that)
  recv_buffer[recv_count > 0 ? recv_count : 0] = '\0';
}
// Reads a networked string of up to N bytes into recv_buffer
void readStringN (int client_fd, uint32_t max_length) {
  // Forward to readString if max length is invalid
  if (max_length >= MAX_RECV_BUF_LEN) {
    readString(client_fd);
    return;
  }
  // Attempt to read full string within maximum
  uint32_t length = readVarInt(client_fd);
  if (length == VARNUM_ERROR) { recv_count = -1; recv_buffer[0] = '\0'; return; }
  if (max_length > length) {
    recv_count = recv_all(client_fd, recv_buffer, length, false);
    recv_buffer[recv_count > 0 ? recv_count : 0] = '\0';
    return;
  }
  // Read string up to maximum, dump the rest
  recv_count = recv_all(client_fd, recv_buffer, max_length, false);
  recv_buffer[recv_count > 0 ? recv_count : 0] = '\0';
  // Stops when the connection closes or times out instead of looping on
  // (up to 4 billion times for a bad length)
  uint8_t dummy;
  for (uint32_t i = max_length; i < length; i ++) {
    if (recv_all(client_fd, &dummy, 1, false) != 1 || recv_overread) break;
  }
}

uint32_t fast_rand () {
  rng_seed ^= rng_seed << 13;
  rng_seed ^= rng_seed >> 17;
  rng_seed ^= rng_seed << 5;
  return rng_seed;
}

uint64_t splitmix64 (uint64_t state) {
  uint64_t z = state + 0x9e3779b97f4a7c15;
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9;
  z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
  return z ^ (z >> 31);
}

#ifndef ESP_PLATFORM
// Returns system time in microseconds.
// On ESP-IDF, this is available in "esp_timer.h", and returns time *since
// the start of the program*, and NOT wall clock time. To ensure
// compatibility, this should only be used to measure time intervals.
int64_t get_program_time () {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000LL;
}
#endif

// Checks whether name is in a comma-separated list like "Alice,Bob"
int nameInList (const char *list, const char *name) {
  size_t len = strlen(name);
  while (*list) {
    const char *end = strchr(list, ',');
    size_t n = end ? (size_t)(end - list) : strlen(list);
    if (n == len && !strncmp(list, name, n)) return 1;
    if (!end) break;
    list = end + 1;
  }
  return 0;
}
