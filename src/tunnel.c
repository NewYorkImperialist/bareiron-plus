#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>

#include "globals.h"
#include "tools.h"
#include "tunnel.h"

// Legacy per-player spares; the multiplexed link (mux.c) replaces them
#if defined(TUNNEL_ENABLED) && !defined(TUNNEL_MUX)

#include <sys/select.h>
#ifdef ESP_PLATFORM
  #include "lwip/sockets.h"
  #include "lwip/netdb.h"
  #include "esp_random.h"
  #include "mbedtls/md.h"
#else
  // PC test build (see tunnel.h)
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  #include "pc_crypto.h"
  #define esp_fill_random pcRandom
#endif

/*
 * Reverse tunnel to the relay on the public VM.
 *
 * WireGuard's software encryption capped the board at ~100 KB/s, and the
 * Minecraft traffic between Velocity and us was never encrypted anyway.
 * Instead we keep TUNNEL_SPARES plain TCP connections open *to* the relay
 * (outbound, so no port forwarding). When a player joins, the relay takes
 * one, sends 0x01, and from then on pipes Velocity's bytes through it, so
 * the game sees an ordinary client. Protocol v1:
 *
 *   us -> relay: "BIT1" + our nonce (16 random bytes)
 *   relay -> us: relay nonce (16) + HMAC(key, "vm" + our nonce + relay nonce)
 *   us -> relay: HMAC(key, "esp" + relay nonce + our nonce)
 *
 * HMAC is HMAC-SHA256, keyed with the 64 ASCII characters of TUNNEL_SECRET
 * (not hex-decoded). Connecting plus the handshake must finish within 10 s.
 * After that, each side sends a 0x00 keepalive whenever it has sent nothing
 * on the spare for 8 s, and drops a spare it has heard nothing on for 25 s
 * (the relay sends its keepalive after 20 s at most, 8 s since 2026-11-27).
 * A spare whose relay end vanished without a reset (relay restarted, reset
 * lost) is noticed within 25 s instead of 60, so the board reconnects
 * before players waiting at the relay give up.
 */

#define TUNNEL_SPARES 2
#define TUNNEL_SETUP_TIMEOUT 10000000   // connect + handshake, in microseconds
#define TUNNEL_KEEPALIVE_TIME 8000000   // send a 0x00 after this long without sending
#define TUNNEL_IDLE_TIMEOUT 25000000    // drop a spare that has been silent this long
#define TUNNEL_BACKOFF_MIN 1000000
#define TUNNEL_BACKOFF_MAX 30000000
// The main loop spins very fast. Checking the sockets every millisecond
// is plenty, and keeps the tunnel's share of each iteration negligible.
#define TUNNEL_POLL_INTERVAL 1000

enum { T_FREE, T_CONNECTING, T_HANDSHAKE, T_IDLE };

static struct {
  int fd;
  uint8_t state;
  int64_t rx_time; // when setup started, then when the relay last sent anything
  int64_t tx_time; // when we last sent anything (keepalive timing)
} spares[TUNNEL_SPARES];

// Spares are set up one at a time. That way the backoff counts connection
// attempts, and only one set of handshake buffers is needed.
static uint8_t hs_nonce[16]; // our nonce
static uint8_t hs_reply[48]; // relay nonce + relay MAC
static uint8_t hs_got;       // bytes of hs_reply received so far

static int64_t retry_at = 0; // no new connection attempts before this time
static int32_t backoff = TUNNEL_BACKOFF_MIN;

int tunnelSpareCount (void) {
  int count = 0;
  for (int i = 0; i < TUNNEL_SPARES; i ++) {
    if (spares[i].state == T_IDLE) count ++;
  }
  return count;
}

// Drops a spare after something went wrong and delays the next attempt.
// The delay doubles with each failure until a handshake succeeds.
static void tunnelFail (int i, const char *what, int err) {
  if (spares[i].fd >= 0) close(spares[i].fd);
  spares[i].fd = -1;
  spares[i].state = T_FREE;
  retry_at = get_program_time() + backoff;
  printf("[TUNNEL] %s", what);
  if (err) printf(" (errno %d)", err);
  printf(", retry in %d s\n", (int)(backoff / 1000000));
  backoff *= 2;
  if (backoff > TUNNEL_BACKOFF_MAX) backoff = TUNNEL_BACKOFF_MAX;
}

// Starts a non-blocking connect; tunnelConnecting picks it up from there
static void tunnelOpen (int i, int64_t now) {
  spares[i].fd = -1;
  spares[i].state = T_CONNECTING;
  spares[i].rx_time = now;

  struct sockaddr_in addr = { 0 };
  addr.sin_family = AF_INET;
  addr.sin_port = htons(TUNNEL_PORT);
  // Resolving a hostname would block the game loop, so only IPs are accepted
  addr.sin_addr.s_addr = inet_addr(TUNNEL_HOST);
  if (addr.sin_addr.s_addr == INADDR_NONE) {
    tunnelFail(i, "TUNNEL_HOST must be an IP address", 0);
    return;
  }

  int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (fd < 0) {
    tunnelFail(i, "No socket available", errno);
    return;
  }
  spares[i].fd = fd;
  fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
  // Handshake messages and player traffic should go out immediately.
  // The game already batches its writes in send_all.
  int nodelay = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

  if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 && errno != EINPROGRESS) {
    tunnelFail(i, "Connect failed", errno);
  }
}

// Waits for the TCP connection to complete, then sends our hello
static void tunnelConnecting (int i, int64_t now) {
  int fd = spares[i].fd;

  fd_set writable;
  FD_ZERO(&writable);
  FD_SET(fd, &writable);
  struct timeval no_wait = { 0, 0 };
  // An error here (like a failed allocation) just means "check again later"
  if (select(fd + 1, NULL, &writable, NULL, &no_wait) <= 0) {
    if (now - spares[i].rx_time > TUNNEL_SETUP_TIMEOUT) tunnelFail(i, "Connect timed out", 0);
    return;
  }
  // Writable means the connect finished, but maybe with an error
  int err = 0;
  socklen_t err_len = sizeof(err);
  if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &err_len) < 0) err = errno;
  if (err) {
    tunnelFail(i, "Connect failed", err);
    return;
  }

  uint8_t hello[4 + sizeof(hs_nonce)];
  memcpy(hello, "BIT1", 4);
  esp_fill_random(hs_nonce, sizeof(hs_nonce));
  memcpy(hello + 4, hs_nonce, sizeof(hs_nonce));
  hs_got = 0;
  // The send buffer of a fresh connection is empty, so this can't be partial
  ssize_t sent = send(fd, hello, sizeof(hello), 0);
  if (sent != (ssize_t)sizeof(hello)) {
    tunnelFail(i, "Send failed", sent < 0 ? errno : 0);
    return;
  }
  spares[i].state = T_HANDSHAKE;
}

// HMAC-SHA256 of label + a + b (16 bytes each), keyed with the secret's
// ASCII text exactly as written, which is what the relay uses too
static int tunnelMac (const char *label, const uint8_t *a, const uint8_t *b, uint8_t *out) {
  uint8_t msg[3 + 16 + 16];
  size_t label_len = strlen(label);
  memcpy(msg, label, label_len);
  memcpy(msg + label_len, a, 16);
  memcpy(msg + label_len + 16, b, 16);
  #ifndef ESP_PLATFORM
  return pcHmacSha256(TUNNEL_SECRET, sizeof(TUNNEL_SECRET) - 1, msg, label_len + 32, out);
  #else
  return mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
    (const uint8_t *)TUNNEL_SECRET, sizeof(TUNNEL_SECRET) - 1,
    msg, label_len + 32, out);
  #endif
}

// Collects the relay's reply. If it proves the relay knows the secret,
// sends our own proof, and the connection becomes an idle spare.
static void tunnelHandshake (int i, int64_t now) {
  int fd = spares[i].fd;

  ssize_t n = recv(fd, hs_reply + hs_got, sizeof(hs_reply) - hs_got, 0);
  if (n == 0) {
    tunnelFail(i, "Relay closed the connection during the handshake", 0);
    return;
  }
  if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    tunnelFail(i, "Handshake failed", errno);
    return;
  }
  if (n > 0) hs_got += n;
  if (hs_got < sizeof(hs_reply)) {
    if (now - spares[i].rx_time > TUNNEL_SETUP_TIMEOUT) tunnelFail(i, "Handshake timed out", 0);
    return;
  }

  uint8_t mac[32];
  if (tunnelMac("vm", hs_nonce, hs_reply, mac) != 0) {
    tunnelFail(i, "HMAC failed", 0);
    return;
  }
  // Compare every byte regardless, so timing reveals nothing about the MAC
  uint8_t diff = 0;
  for (int j = 0; j < 32; j ++) diff |= mac[j] ^ hs_reply[16 + j];
  if (diff) {
    tunnelFail(i, "Relay failed authentication (TUNNEL_SECRET mismatch?)", 0);
    return;
  }

  if (tunnelMac("esp", hs_reply, hs_nonce, mac) != 0) {
    tunnelFail(i, "HMAC failed", 0);
    return;
  }
  n = send(fd, mac, sizeof(mac), 0);
  if (n != (ssize_t)sizeof(mac)) {
    tunnelFail(i, "Send failed", n < 0 ? errno : 0);
    return;
  }

  spares[i].state = T_IDLE;
  spares[i].rx_time = now;
  spares[i].tx_time = now;
  backoff = TUNNEL_BACKOFF_MIN;
  printf("[TUNNEL] Spare ready (%d/%d)\n", tunnelSpareCount(), TUNNEL_SPARES);
}

// Watches an idle spare: answers keepalives and notices dead connections.
// Returns the socket once the relay attaches a player to it, otherwise -1.
static int tunnelIdle (int i, int64_t now) {
  int fd = spares[i].fd;

  // Read one byte at a time: everything after the 0x01 is the player's
  // Minecraft data, and it has to stay in the socket for the game to read
  uint8_t byte;
  ssize_t n;
  while ((n = recv(fd, &byte, 1, 0)) == 1) {
    spares[i].rx_time = now;
    if (byte == 0x01) {
      spares[i].state = T_FREE;
      printf("[TUNNEL] Player attached (fd %d), %d spare(s) left\n", fd, tunnelSpareCount());
      return fd;
    }
    if (byte != 0x00) {
      tunnelFail(i, "Unexpected byte on an idle spare", 0);
      return -1;
    }
    // 0x00 is the relay's keepalive
  }
  if (n == 0) {
    tunnelFail(i, "Relay closed a spare", 0);
    return -1;
  }
  if (errno != EAGAIN && errno != EWOULDBLOCK) {
    tunnelFail(i, "Spare connection lost", errno);
    return -1;
  }
  if (now - spares[i].rx_time > TUNNEL_IDLE_TIMEOUT) {
    tunnelFail(i, "Spare timed out", 0);
    return -1;
  }

  if (now - spares[i].tx_time >= TUNNEL_KEEPALIVE_TIME) {
    uint8_t keepalive = 0x00;
    n = send(fd, &keepalive, 1, 0);
    if (n == 1) spares[i].tx_time = now;
    else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
      tunnelFail(i, "Spare connection lost", errno);
      return -1;
    }
  }
  return -1;
}

int tunnelPoll (void) {
  static int64_t last_poll = 0;
  int64_t now = get_program_time();
  if (now - last_poll < TUNNEL_POLL_INTERVAL) return -1;
  last_poll = now;

  // Stop at the first attached player; any other is picked up next call
  int attached = -1;
  for (int i = 0; i < TUNNEL_SPARES && attached == -1; i ++) {
    if (spares[i].state == T_CONNECTING) tunnelConnecting(i, now);
    else if (spares[i].state == T_HANDSHAKE) tunnelHandshake(i, now);
    else if (spares[i].state == T_IDLE) attached = tunnelIdle(i, now);
  }

  // Keep the pool full: replace an attached or lost spare right away,
  // unless a setup is already in progress or we're backing off
  int free_slot = -1;
  for (int i = 0; i < TUNNEL_SPARES; i ++) {
    if (spares[i].state == T_CONNECTING || spares[i].state == T_HANDSHAKE) return attached;
    if (spares[i].state == T_FREE) free_slot = i;
  }
  if (free_slot != -1 && now >= retry_at) tunnelOpen(free_slot, now);

  return attached;
}

#endif
