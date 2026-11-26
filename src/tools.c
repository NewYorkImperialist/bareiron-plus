#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>

#ifdef ESP_PLATFORM
  #include "lwip/sockets.h"
  #include "lwip/netdb.h"
  #include "esp_timer.h"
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

// Like recv(client_fd, buf, n, MSG_PEEK), but includes stashed bytes.
// If the connection is closed before n bytes are available, returns 0.
ssize_t peek_recv (int client_fd, void *buf, size_t n) {
  size_t have = 0;
  if (stash_fd == client_fd && stash_end > stash_start) {
    have = stash_end - stash_start;
    if (have > n) have = n;
    memcpy(buf, stash + stash_start, have);
    if (have == n) return have;
  }
  ssize_t r = recv(client_fd, (char *)buf + have, n - have, MSG_PEEK);
  if (r == 0) return 0; // closed: a partial packet can never complete
  if (r < 0) return have > 0 ? (ssize_t)have : r; // errno stays set for the caller
  return have + r;
}

// Keep track of the total amount of bytes received with recv_all
// Helps notice misread packets and clean up after errors
uint64_t total_bytes_received = 0;

ssize_t recv_all (int client_fd, void *buf, size_t n, uint8_t require_first) {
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
    ssize_t r = recv(client_fd, p, 1, MSG_PEEK);
    if (r <= 0) {
      if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        return 0; // no first byte available yet
      }
      return -1; // error or connection closed
    }
  }

  // Busy-wait (with task yielding) until we get exactly n bytes
  while (total < n) {
    ssize_t r = recv(client_fd, p + total, n - total, 0);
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

int64_t send_wait_us = 0; // time spent waiting on the network, for stats
static ssize_t send_raw (int client_fd, const void *buf, ssize_t len) {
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
      if (get_program_time() - last_update_time > NETWORK_TIMEOUT_TIME) {
        disconnectClient(&client_fd, -2);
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
 */
#define SEND_BUF_LEN 4096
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
  if (send_buf_fd != client_fd || send_buf_len + len > SEND_BUF_LEN) flush_send();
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
 * and replaced with (length + 1) followed by a 0 byte. Only the light
 * data is actually compressed (see sendCompressedPacket).
 */
static struct {
  int fd;            // -1 = unused slot
  int remaining;     // bytes left in the current packet's body
  uint32_t len_acc;  // length prefix being parsed
  uint8_t len_shift;
} framed[MAX_PLAYERS];
static int framed_init = 0;

static int framedSlot (int client_fd) {
  if (!framed_init) {
    for (int i = 0; i < MAX_PLAYERS; i ++) framed[i].fd = -1;
    framed_init = 1;
  }
  for (int i = 0; i < MAX_PLAYERS; i ++) if (framed[i].fd == client_fd) return i;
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
  framed[i].len_acc = 0;
  framed[i].len_shift = 0;
}

static void sendVarIntBuffered (int client_fd, uint32_t value) {
  uint8_t tmp[5]; int n = 0;
  while (value & ~0x7Fu) { tmp[n ++] = (value & 0x7F) | 0x80; value >>= 7; }
  tmp[n ++] = value;
  send_buffered(client_fd, tmp, n);
}

ssize_t send_all (int client_fd, const void *buf, ssize_t len) {
  int slot = framed_init ? framedSlot(client_fd) : -1;
  if (slot == -1) return send_buffered(client_fd, buf, len);
  const uint8_t *p = buf;
  ssize_t i = 0;
  while (i < len) {
    if (framed[slot].remaining > 0) {
      ssize_t n = len - i;
      if (n > framed[slot].remaining) n = framed[slot].remaining;
      send_buffered(client_fd, p + i, n);
      framed[slot].remaining -= n;
      i += n;
      continue;
    }
    // Parsing a packet length prefix
    uint8_t b = p[i ++];
    framed[slot].len_acc |= (uint32_t)(b & 0x7F) << framed[slot].len_shift;
    framed[slot].len_shift += 7;
    if (b & 0x80) continue;
    uint32_t packet_len = framed[slot].len_acc;
    framed[slot].len_acc = 0;
    framed[slot].len_shift = 0;
    sendVarIntBuffered(client_fd, packet_len + 1);
    uint8_t zero = 0;
    send_buffered(client_fd, &zero, 1);
    framed[slot].remaining = packet_len;
  }
  return len;
}

// Sends an already zlib-compressed packet on a framed connection.
// Must be called between packets, not in the middle of one.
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

void discard_all (int client_fd, size_t remaining, uint8_t require_first) {
  while (remaining > 0) {
    size_t recv_n = remaining > MAX_RECV_BUF_LEN ? MAX_RECV_BUF_LEN : remaining;
    ssize_t received = recv_all(client_fd, recv_buffer, recv_n, require_first);
    if (received < 0) return;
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
  recv_count = recv_all(client_fd, recv_buffer, 8, false);
  return ((int64_t)recv_buffer[0] << 56) |
         ((int64_t)recv_buffer[1] << 48) |
         ((int64_t)recv_buffer[2] << 40) |
         ((int64_t)recv_buffer[3] << 32) |
         ((int64_t)recv_buffer[4] << 24) |
         ((int64_t)recv_buffer[5] << 16) |
         ((int64_t)recv_buffer[6] << 8) |
         ((int64_t)recv_buffer[7]);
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
    recv_count = 0;
    return 0;
  }
  return recv_all(client_fd, recv_buffer, length, false);
}

// Reads a networked string into recv_buffer
void readString (int client_fd) {
  recv_count = readLengthPrefixedData(client_fd);
  recv_buffer[recv_count] = '\0';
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
  if (max_length > length) {
    recv_count = recv_all(client_fd, recv_buffer, length, false);
    recv_buffer[recv_count] = '\0';
    return;
  }
  // Read string up to maximum, dump the rest
  recv_count = recv_all(client_fd, recv_buffer, max_length, false);
  recv_buffer[recv_count] = '\0';
  uint8_t dummy;
  for (uint32_t i = max_length; i < length; i ++) {
    recv_all(client_fd, &dummy, 1, false);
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
