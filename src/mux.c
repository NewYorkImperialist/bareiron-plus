#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>

#include "globals.h"
#include "tools.h"
#include "mux.h"

#ifdef TUNNEL_MUX

#ifdef ESP_PLATFORM
  #include <sys/select.h>
  #include "lwip/sockets.h"
  #include "esp_random.h"
  #include "mbedtls/md.h"
  #include "freertos/FreeRTOS.h"
  #include "freertos/task.h"
  #define MUX_SEND_FLAGS 0
#else
  #include <sys/socket.h>
  #include <sys/select.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  #ifdef MSG_NOSIGNAL
    #define MUX_SEND_FLAGS MSG_NOSIGNAL
  #else
    #define MUX_SEND_FLAGS 0
  #endif
#endif

/*
 * Multiplexed link to the relay on the VM ("VM network fan-out").
 *
 * Instead of one TCP connection per player (src/tunnel.c), the board keeps
 * ONE outbound connection to the relay and every player's traffic travels
 * on it as frames. The relay (relay/tunnel.py) turns each link id into an
 * ordinary connection toward Velocity (through the terrain proxy), with
 * unlimited buffering per player. A player whose downstream is slow only
 * lags themselves; the relay drops them if they fall hopelessly behind and
 * tells the board. The board never waits on one player's socket again.
 *
 * Handshake (HMAC-SHA256 keyed with the secret's ASCII text, as tunnel.c):
 *   us -> relay: "BIM3" + our nonce (16)
 *   relay -> us: relay nonce (16) + HMAC(key, "vm" + our nonce + relay nonce)
 *   us -> relay: HMAC(key, "esp" + relay nonce + our nonce)
 *                + token (8) + rx offset (4) + busy ids (4) + rx credit (2)
 *   relay -> us: status (1: resumed, 0: new session) + token (8)
 *                + the relay's rx offset (4)
 * A relay from before resume (release 28c) doesn't know "BIM3": it treats
 * the hello as a player and hangs up. After two such refusals in a row the
 * board says "BIM2" instead (no resume block, no acks, no resume; the link
 * as in 28c) and tries "BIM3" again on the next reconnect.
 *
 * Frames, board -> relay:
 *   0x00                          keepalive
 *   0x01 id len16 payload         bytes for player id
 *   0x02 mask32 len16 payload     the same bytes for every player in mask
 *   0x03 id                       close player id (or ack the relay's close)
 *   0x05 n16                      credit: n more bytes of player data may come
 *   0x06 off32                    BIM3: we have the relay's stream up to off
 * Frames, relay -> board:
 *   0x00                          keepalive
 *   0x01 id len16 payload         bytes from player id (whole Minecraft
 *                                 packets, payload at most 1024 bytes;
 *                                 bigger packets come in consecutive frames)
 *   0x03 id                       player id is gone (or ack of our close)
 *   0x04 id                       new player id (Velocity connected)
 *   0x06 off32                    BIM3: the relay has our stream up to off
 * Numbers are big-endian. An id is reusable once both sides have sent 0x03
 * for it. Each side sends a keepalive after MUX_KEEPALIVE of silence (the
 * relay every 2 s).
 *
 * Credit (why "BIM2"): the board must ALWAYS be able to read everything the
 * relay sends. lwIP drops whole incoming segments, including the ACKs they
 * carry, while a socket has unread data it can't take; then the board's own
 * sends are never acknowledged, TCP backs off for tens of seconds and the
 * link dies (seen on the real board during a chunk burst: the game waited
 * for ring space, didn't consume input, the receive area filled up and the
 * board stopped reading). So the relay may only have MUX_RX_SIZE "credit
 * bytes" of player data in flight: each data frame costs
 * max(payload, MUX_FRAME_COST_MIN), which also bounds the number of frames
 * (16, well under MUX_RX_FRAMES and lwIP's 32-segment receive mailbox). The
 * board returns credit (0x05) as the game consumes frames, from a few bytes
 * of the send ring reserved for it. Everything else from the relay
 * (keepalive, open, close, ack) is tiny and handled at once. The receive
 * area therefore never fills, and the board reads the socket dry on every
 * poll, also while the game waits for ring space.
 *
 * Resume (why "BIM3"): a dead TCP connection no longer drops anyone. Both
 * sides number the bytes of their own stream (32-bit, wrapping) and keep
 * what the other side hasn't acknowledged (0x06): the board in its send
 * ring (bytes leave it when the relay acks them, not when the socket takes
 * them), the relay in a log on the VM. When the link drops, the board keeps
 * every player, its ring and its frame parser, and reconnects at once; the
 * relay keeps every player's Velocity connection and keeps their clients
 * alive with keep-alives of its own (see relay/tunnel.py). The new
 * connection names the old session (token) and how far each side got, each
 * side resends exactly the rest, and the streams carry on byte for byte,
 * mid-frame if need be. Nothing is lost or repeated. If the link isn't
 * back within MUX_RESUME_WINDOW, or the relay no longer has the session
 * (restart), the players are dropped as before and the next link is a new
 * session. The busy ids in the hello are ids the game still holds from the
 * old session: the relay doesn't reuse them until the board closes them.
 *
 * Memory: a send ring of MUX_TX_SIZE and a receive area of MUX_RX_SIZE,
 * allocated once, plus one socket's lwIP buffers. Nothing grows with the
 * number of players, with how slow any of them is, or with resume.
 *
 * Full ring: the relay reads the link as fast as the board's uplink allows
 * (it never stops reading because of one player), so the ring only fills
 * when the WHOLE uplink is slow or down. A full ring is backpressure, not
 * a dead link:
 *  1. Over half full (muxCongested), and whenever the link is down:
 *     optional traffic is skipped: mob and player movement updates
 *     (positions are absolute, the next one catches up) and starting
 *     another queued chunk.
 *  2. Full: a write waits (sending, reading and reconnecting the link
 *     meanwhile) for room. Keep-alives and game state are never dropped; a
 *     stream with a hole would corrupt the player's connection. The relay
 *     keeps clients alive meanwhile.
 *  3. Nothing at all accepted or acknowledged for MUX_STALL_TIMEOUT,
 *     nothing heard for MUX_IDLE_TIMEOUT, or no TCP ACK for MUX_ACK_STALL
 *     deep in lwIP's retransmission backoff: the TCP connection is replaced
 *     and the session resumed on a new one. Players are only dropped when
 *     the session can't be resumed within MUX_RESUME_WINDOW.
 */

#define MUX_TX_SIZE 16384
#define MUX_RX_SIZE 4096
#define MUX_RX_FRAMES 64
#define MUX_FRAME_MAX 4096       // payload of one board -> relay frame
#define MUX_IN_FRAME_MAX 1024    // payload of one relay -> board frame
// Connect + handshake. Short: on a dead route a new attempt (fresh SYN)
// soon is better than waiting out lwIP's SYN backoff.
#define MUX_SETUP_TIMEOUT 5000000
#define MUX_KEEPALIVE 3000000
// Nothing heard for this long: the connection is dead (the relay sends a
// keepalive every 2 s; a 28c relay every 5 s, hence the longer BIM2 limit).
// Cheap with resume: the session carries on over a new connection.
#define MUX_IDLE_TIMEOUT 10000000
#define MUX_IDLE_TIMEOUT_V2 15000000
// Bytes waiting but the socket took nothing and the relay acknowledged
// nothing for this long: replace the connection. A slow uplink that still
// moves never gets here.
#define MUX_STALL_TIMEOUT 20000000
// Sent bytes got no TCP ACK for this long and lwIP has retransmitted the
// same segment at least MUX_ACK_STALL_BACKOFF times (0.6+1.2+2.4 s with
// the 100 ms TCP timer): replace the connection, the session resumes on a
// new one. Seen live: the WiFi driver refuses frames in bursts and a lost
// segment can wait out doubling timeouts. Not sooner: a replace at 3 s
// fired 7 times in 27 min, and each one risks a reconnect that doesn't
// get through, while most stalls recover by themselves in 2-4 s. A slow
// uplink still gets ACKs every round trip and never trips this.
#define MUX_ACK_STALL 10000000
#define MUX_ACK_STALL_BACKOFF 3
// The link is lost but the players are kept for this long while the board
// reconnects (the relay holds them as long, see --link-hold, 75 s)
#define MUX_RESUME_WINDOW 75000000
// Reconnect delays: 0.25, 0.5, 1, 2, 2, ... s (plus up to MUX_SETUP_TIMEOUT
// per attempt), so a route that comes back is used within a few seconds
#define MUX_BACKOFF_MIN 250000
#define MUX_BACKOFF_MAX 2000000
#define MUX_POLL_INTERVAL 1000
// Credit cost of a small frame. At most MUX_RX_SIZE / this many data frames
// are in flight (16): few enough TCP segments for lwIP's receive mailbox
// (32) even if the board doesn't read for a while. Must match the relay.
#define MUX_FRAME_COST_MIN 256
#define MUX_CREDIT_RESERVE 16    // send ring bytes kept free for credit/ack frames
#define MUX_CREDIT_BATCH 512     // return credit once this much is owed...
#define MUX_CREDIT_DELAY 20000   // ...or this long after the first owed byte
#define MUX_ACK_BATCH 1024       // acknowledge the relay's stream every KB...
#define MUX_ACK_DELAY 100000     // ...or this long after the previous ack

enum { F_KEEPALIVE = 0x00, F_DATA = 0x01, F_BCAST = 0x02, F_CLOSE = 0x03, F_OPEN = 0x04, F_CREDIT = 0x05, F_ACK = 0x06 };
enum { L_DOWN, L_CONNECTING, L_HANDSHAKE, L_RESUME, L_UP };
enum { S_FREE, S_OPEN, S_CLOSING };

static int link_fd = -1;
static uint8_t link_state = L_DOWN;
static int64_t link_rx_time;   // setup start, then last heard
static int64_t link_tx_time;   // last time the socket took bytes
static int64_t link_progress;  // ... or the relay acknowledged some
static int64_t retry_at = 0;
static int32_t backoff = MUX_BACKOFF_MIN;

static uint8_t hs_nonce[16], hs_reply[48], hs_got;

// Resume (see "Resume" above)
static uint8_t link_v3 = 1;       // this connection speaks BIM3
static uint8_t v3_refused = 0;    // BIM3 hellos a relay hung up on, in a row
static uint8_t token[8];          // the relay's name for our session
static uint8_t have_token = 0;    // the relay may still hold our session
static int64_t held_since = 0;    // link lost with the session kept (0: not)
static uint32_t busy_sent = 0;    // busy ids in the hello of this connection
static uint32_t stat_resumes = 0;

// Per link id
static uint8_t sess[MUX_MAX_IDS];       // S_*
static uint32_t vm_closed = 0;          // the relay sent 0x03: our 0x03 is just the ack
static uint32_t eof_mask = 0;           // reads report "closed" once the queue is empty
static uint32_t open_pending = 0;       // opened by the relay, not yet handed to the game
static uint32_t ack_pending = 0;        // 0x03 acks still to send (see onRelayClose)
static uint32_t close_pending = 0;      // closes the game made while the link was down

// Send ring: tx_count bytes from tx_head that the relay hasn't acknowledged
// (BIM2: that haven't gone to the socket); the first tx_sent of them went
// to this connection's socket already. tx_acked: stream offset of tx_head.
static uint8_t *tx = NULL;
static uint32_t tx_head = 0, tx_count = 0, tx_sent = 0, tx_peak = 0;
static uint32_t tx_acked = 0;
// Receive area: payloads stored back to back, described by rxf[]
static uint8_t *rx = NULL;
static uint32_t rx_tail = 0;
static struct { uint16_t pos, len, off; uint8_t id; } rxf[MUX_RX_FRAMES];
static int rxf_count = 0;
// Receive parser
static uint8_t hdr[8], hdr_got = 0;
static uint16_t pay_left = 0, pay_start = 0, pay_len = 0;
static uint8_t pay_id = 0;
// The relay's stream: bytes received, and how far we acknowledged
static uint32_t rx_off = 0, rx_acked = 0;
static int64_t rx_ack_time = 0;

// Credit to return to the relay (see "Credit" above)
static uint32_t credit_owed = 0;
static int64_t credit_since = 0;

static uint64_t stat_link_bytes = 0, stat_fanout_bytes = 0;
static uint32_t stat_stalls = 0;

// ------------------------------------------------------------------ crypto

#ifdef ESP_PLATFORM
static void muxRandom (uint8_t *out, size_t n) { esp_fill_random(out, n); }

static int muxHmac (const uint8_t *msg, size_t len, uint8_t *out) {
  return mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
    (const uint8_t *)MUX_SECRET, sizeof(MUX_SECRET) - 1, msg, len, out);
}
#else
#include "pc_crypto.h"
static void muxRandom (uint8_t *out, size_t n) { pcRandom(out, n); }
static int muxHmac (const uint8_t *msg, size_t len, uint8_t *out) {
  return pcHmacSha256(MUX_SECRET, sizeof(MUX_SECRET) - 1, msg, len, out);
}
#endif

// HMAC of label + a + b (16 bytes each), as in tunnel.c
static int muxMac (const char *label, const uint8_t *a, const uint8_t *b, uint8_t *out) {
  uint8_t msg[3 + 32];
  size_t n = strlen(label);
  memcpy(msg, label, n);
  memcpy(msg + n, a, 16);
  memcpy(msg + n + 16, b, 16);
  return muxHmac(msg, n + 32, out);
}

// ------------------------------------------------------------------ helpers

static int wouldBlock (void) {
  return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

static void put32 (uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static uint32_t get32 (const uint8_t *p) {
  return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void muxSleep (void) {
  #ifdef ESP_PLATFORM
  vTaskDelay(pdMS_TO_TICKS(10) ? pdMS_TO_TICKS(10) : 1);
  #else
  usleep(10000);
  #endif
}

// Credit cost of a data frame from the relay (must match the relay)
static uint16_t frameCost (uint16_t len) {
  return len > MUX_FRAME_COST_MIN ? len : MUX_FRAME_COST_MIN;
}

static void creditOwe (uint32_t n) {
  if (n == 0) return;
  if (credit_owed == 0) credit_since = get_program_time();
  credit_owed += n;
}

// A data frame from the relay is used up: its credit goes back
static void creditReturn (uint16_t len) { creditOwe(frameCost(len)); }

static void rxDrop (int id) {
  for (int i = 0; i < rxf_count; i ++) {
    if (rxf[i].id == id && rxf[i].off != rxf[i].len) {
      rxf[i].off = rxf[i].len;
      creditReturn(rxf[i].len);
    }
  }
}

static void sessFree (int id) {
  uint32_t bit = 1u << id;
  sess[id] = S_FREE;
  vm_closed &= ~bit;
  eof_mask &= ~bit;
  open_pending &= ~bit;
  close_pending &= ~bit;
  rxDrop(id);
}

// Room for new bytes. Bytes the relay hasn't acknowledged are never
// reused, even once the socket took them: a replaced connection resumes
// from them ("Can't resume: bytes the relay missed were already reused"
// dropped everyone). The relay acks every KB or 20 ms, so they leave the
// ring within a round trip on a working link.
static uint32_t txSpace (void) {
  return MUX_TX_SIZE - tx_count;
}

static void txPut (const void *data, uint32_t len) {
  const uint8_t *p = data;
  // Stall timing counts from when something started waiting
  if (tx_count == 0) link_progress = get_program_time();
  uint32_t tail = (tx_head + tx_count) % MUX_TX_SIZE;
  uint32_t first = MUX_TX_SIZE - tail;
  if (first > len) first = len;
  memcpy(tx + tail, p, first);
  memcpy(tx, p + first, len - first);
  tx_count += len;
  if (tx_count > tx_peak) tx_peak = tx_count;
}

// The first n bytes of the ring are done with (acknowledged, or sent on BIM2)
static void txFree (uint32_t n) {
  tx_head = (tx_head + n) % MUX_TX_SIZE;
  tx_count -= n;
  tx_sent = tx_sent > n ? tx_sent - n : 0;
  tx_acked += n;
}

// Forgets everything about the link's streams (a new session starts)
static void streamsReset (void) {
  tx_head = tx_count = tx_sent = 0;
  tx_acked = 0;
  ack_pending = 0;
  credit_owed = 0;
  rx_tail = 0; rxf_count = 0;
  hdr_got = 0; pay_left = 0;
  rx_off = rx_acked = 0;
}

// The session is over: every player on it goes. The game disconnects each
// one on its next read (0 = closed); the relay closes their Velocity
// connections.
static void dropAll (const char *why) {
  streamsReset();
  have_token = 0;
  held_since = 0;
  int dropped = 0;
  for (int id = 0; id < MUX_MAX_IDS; id ++) {
    uint32_t bit = 1u << id;
    if (sess[id] == S_OPEN && !(open_pending & bit)) {
      if (!(vm_closed & bit)) dropped ++;
      vm_closed |= bit;
      eof_mask |= bit;
    } else if (sess[id] != S_FREE) {
      sessFree(id);
    }
  }
  close_pending = 0;
  if (why) printf("[MUX] %s, dropping its players (%d)\n", why, dropped);
}

// The TCP connection is gone. With a session to resume, the players stay
// and the board reconnects at once (see "Resume"); otherwise they go.
static void linkDown (const char *what, int err) {
  if (link_fd >= 0) {
    // Reset rather than linger: unsent data would only hold heap
    struct linger lg = { 1, 0 };
    setsockopt(link_fd, SOL_SOCKET, SO_LINGER, (const char *)&lg, sizeof lg);
    close(link_fd);
  }
  link_fd = -1;
  int was_up = link_state == L_UP;
  link_state = L_DOWN;
  retry_at = get_program_time() + backoff;
  printf("[MUX] %s", what);
  if (err) printf(" (errno %d)", err);
  printf(", retry in %d ms\n", (int)(backoff / 1000));
  backoff *= 2;
  if (backoff > MUX_BACKOFF_MAX) backoff = MUX_BACKOFF_MAX;
  if (have_token) {
    // Everything stays: ring, receive area, frame parser. The next
    // connection resends from where the relay got to.
    tx_sent = 0;
    if (!held_since) {
      held_since = get_program_time();
      if (was_up) printf("[MUX] Link lost, keeping its players for up to %d s\n", MUX_RESUME_WINDOW / 1000000);
    }
    return;
  }
  dropAll(was_up ? "Link down" : NULL);
}

// A protocol error: resuming would carry it on, so start a new session
static void linkBroken (const char *what) {
  have_token = 0;
  linkDown(what, 0);
}

// Sends as much of the ring as the socket takes right now
#if !defined(ESP_PLATFORM) && defined(PC_MUX_LWIP_EMULATION)
// Test builds only: the ESP32's lwIP drops incoming segments, and the ACKs
// they carry, while the app leaves link data unread. Then our sends make no
// progress. Set while linkRx stopped with data still in the socket.
static uint8_t rx_left_unread = 0;
#endif

static void linkTx (void) {
  if (link_state == L_UP) netDiagPoll(link_fd, link_rx_time, stat_link_bytes);
  #if !defined(ESP_PLATFORM) && defined(PC_MUX_LWIP_EMULATION)
  if (rx_left_unread) return;
  #endif
  while (link_state == L_UP && tx_sent < tx_count) {
    uint32_t start = (tx_head + tx_sent) % MUX_TX_SIZE;
    uint32_t chunk = tx_count - tx_sent;
    if (start + chunk > MUX_TX_SIZE) chunk = MUX_TX_SIZE - start;
    ssize_t n = send(link_fd, tx + start, chunk, MUX_SEND_FLAGS);
    if (n > 0) {
      stat_link_bytes += n;
      link_tx_time = link_progress = get_program_time();
      // BIM3: kept until the relay acknowledges it
      if (link_v3) tx_sent += n;
      else txFree(n);
      continue;
    }
    if (n < 0 && wouldBlock()) return;
    linkDown("Link send failed", n < 0 ? errno : 0);
  }
}

static void linkRx (void);
static void creditFlush (void);
static void ackFlush (void);
static void linkStep (int64_t now);

static void sendControl (uint8_t type, uint8_t id);

// One round of link work (also run from muxRecv while the game waits)
static void linkService (void) {
  if (link_state != L_UP) return;
  linkRx();
  creditFlush();
  ackFlush();
  linkTx();
}

// Replaces a connection that has stopped working (the session carries on)
static void linkChecks (int64_t now) {
  if (link_state != L_UP) return;
  if (tx_count > 0 && now - link_progress > MUX_STALL_TIMEOUT) {
    linkDown("Uplink stalled: nothing sent or acknowledged for 20 s", 0);
    return;
  }
  if (now - link_rx_time > (link_v3 ? MUX_IDLE_TIMEOUT : MUX_IDLE_TIMEOUT_V2)) {
    linkDown("Link timed out", 0);
    return;
  }
  // Only with resume: without it a new connection would drop everyone
  if (link_v3 && have_token && netDiagAckStall(now) > MUX_ACK_STALL &&
      netDiagBackoff() >= MUX_ACK_STALL_BACKOFF) {
    linkDown("No TCP ACK for 10 s, replacing the connection", 0);
  }
}

// Waits until the ring has `need` bytes free (see "Full ring" above),
// keeping the link going meanwhile, reconnecting it too if it drops.
// Returns 0 if the session ended instead.
static int waitSpace (uint32_t need) {
  if (txSpace() >= need) return 1;
  linkTx();
  if (txSpace() >= need) return 1;
  if (link_state != L_UP && !have_token) return 0;
  stat_stalls ++;
  int64_t wait_start = get_program_time();
  while (1) {
    if (link_state == L_UP) {
      // Wait for the socket to take more or for an ack, at most 10 ms
      fd_set readable, writable;
      FD_ZERO(&readable);
      FD_ZERO(&writable);
      FD_SET(link_fd, &readable);
      if (tx_sent < tx_count) FD_SET(link_fd, &writable);
      struct timeval wait = { 0, 10000 };
      select(link_fd + 1, &readable, &writable, NULL, &wait);
      linkService();  // keep reading too, so nothing on the link wedges
      linkChecks(get_program_time());
    } else {
      linkStep(get_program_time());
      if (link_state != L_UP) muxSleep();
    }
    if (link_state != L_UP && !have_token) return 0;
    if (txSpace() >= need) {
      int64_t waited = get_program_time() - wait_start;
      if (waited > 1000000) printf("[MUX] Waited %d ms for room on the link\n", (int)(waited / 1000));
      return 1;
    }
    task_yield();
  }
}

static void sendControl (uint8_t type, uint8_t id) {
  if (link_state != L_UP) return;
  uint8_t frame[2] = { type, id };
  if (!waitSpace(2 + MUX_CREDIT_RESERVE)) return;
  txPut(frame, 2);
}

// --------------------------------------------------------------- receiving

// Removes consumed payloads and moves the rest to the front
static void rxCompact (void) {
  uint32_t w = 0;
  int n = 0;
  for (int i = 0; i < rxf_count; i ++) {
    uint16_t left = rxf[i].len - rxf[i].off;
    if (left == 0) continue;
    // A partly read frame shrinks to what is left, and only that length is
    // returned when it is used up: return the rest of its cost now, or the
    // relay's credit leaks away until it can't send anything at all.
    if (rxf[i].off > 0) creditOwe(frameCost(rxf[i].len) - frameCost(left));
    memmove(rx + w, rx + rxf[i].pos + rxf[i].off, left);
    rxf[n].pos = w;
    rxf[n].len = left;
    rxf[n].off = 0;
    rxf[n].id = rxf[i].id;
    w += left;
    n ++;
  }
  rxf_count = n;
  rx_tail = w;
}

static int rxReserve (uint16_t len) {
  if (rxf_count < MUX_RX_FRAMES && MUX_RX_SIZE - rx_tail >= len) return 1;
  rxCompact();
  return rxf_count < MUX_RX_FRAMES && MUX_RX_SIZE - rx_tail >= len;
}

static void onOpen (int id) {
  if (id >= MUX_MAX_IDS || sess[id] != S_FREE) {
    linkBroken("Relay opened a link id that is in use");
    return;
  }
  sessFree(id);
  sess[id] = S_OPEN;
  open_pending |= 1u << id;
}

static void onRelayClose (int id) {
  if (id >= MUX_MAX_IDS) return;
  uint32_t bit = 1u << id;
  if (sess[id] == S_CLOSING) {
    // Our close is still to be sent (the game closed it while the link was
    // down): it becomes the ack. Otherwise this is the ack of ours.
    if (close_pending & bit) vm_closed |= bit;
    else sessFree(id);
  } else if (sess[id] == S_OPEN) {
    if (open_pending & bit) {
      // The game never saw it: just ack. Queued, not sent here: this runs
      // inside linkRx, which may itself run inside a wait for ring space.
      sessFree(id);
      ack_pending |= bit;
      return;
    }
    vm_closed |= bit;
    eof_mask |= bit;
    rxDrop(id);
  }
}

// The relay has our stream up to off: those bytes can leave the ring
static void onRelayAck (uint32_t off) {
  int32_t adv = (int32_t)(off - tx_acked);
  if (adv <= 0) return;  // an old ack, resent after a resume
  if ((uint32_t)adv > tx_sent) {
    linkBroken("Relay acknowledged bytes we never sent");
    return;
  }
  txFree(adv);
  link_progress = get_program_time();
}

// Returns 1 to keep reading, 0 to stop (nothing more now, or link down)
static int rxResult (ssize_t n) {
  if (n > 0) {
    link_rx_time = get_program_time();
    rx_off += n;
    return 1;
  }
  if (n < 0 && wouldBlock()) return 0;
  linkDown(n == 0 ? "Relay closed the link" : "Link receive failed", n < 0 ? errno : 0);
  return 0;
}

static void linkRx (void) {
  #if !defined(ESP_PLATFORM) && defined(PC_MUX_LWIP_EMULATION)
  rx_left_unread = 0;
  #endif
  while (link_state == L_UP) {
    if (pay_left > 0) {
      ssize_t n = recv(link_fd, (char *)rx + rx_tail, pay_left, 0);
      if (!rxResult(n)) return;
      rx_tail += n;
      pay_left -= n;
      if (pay_left > 0) continue;
      if (sess[pay_id] == S_OPEN && !(vm_closed & (1u << pay_id))) {
        rxf[rxf_count].pos = pay_start;
        rxf[rxf_count].len = pay_len;
        rxf[rxf_count].off = 0;
        rxf[rxf_count].id = pay_id;
        rxf_count ++;
      } else {
        rx_tail = pay_start; // for a player that is already gone
        creditReturn(pay_len);
      }
      continue;
    }
    uint8_t need = 1;
    if (hdr_got > 0) {
      switch (hdr[0]) {
        case F_KEEPALIVE: need = 1; break;
        case F_DATA: need = 4; break;
        case F_CLOSE: case F_OPEN: need = 2; break;
        case F_ACK: need = 5; break;
        default:
          linkBroken("Bad frame from the relay");
          return;
      }
    }
    if (hdr_got < need) {
      ssize_t n = recv(link_fd, (char *)hdr + hdr_got, need - hdr_got, 0);
      if (!rxResult(n)) return;
      hdr_got += n;
      if (hdr_got == 1 && hdr[0] != F_KEEPALIVE) continue; // now we know the length
      if (hdr_got < need) continue;
    }
    // A whole header
    if (hdr[0] == F_KEEPALIVE) { hdr_got = 0; continue; }
    if (hdr[0] == F_OPEN) { hdr_got = 0; onOpen(hdr[1]); continue; }
    if (hdr[0] == F_CLOSE) { hdr_got = 0; onRelayClose(hdr[1]); continue; }
    if (hdr[0] == F_ACK) { hdr_got = 0; onRelayAck(get32(hdr + 1)); continue; }
    uint16_t len = (uint16_t)hdr[2] << 8 | hdr[3];
    if (hdr[1] >= MUX_MAX_IDS || len == 0 || len > MUX_IN_FRAME_MAX) {
      linkBroken("Bad data frame from the relay");
      return;
    }
    // The relay's credit guarantees room. Leaving data unread in the socket
    // would wedge the link (see "Credit"), so treat it as a protocol error.
    if (!rxReserve(len)) {
      linkBroken("Relay sent more than its credit");
      return;
    }
    hdr_got = 0;
    pay_id = hdr[1];
    pay_len = pay_left = len;
    pay_start = rx_tail;
  }
}

// ---------------------------------------------------------- link lifecycle

static void linkOpen (int64_t now, int v3) {
  link_v3 = v3;
  link_state = L_CONNECTING;
  link_rx_time = now;
  struct sockaddr_in addr = { 0 };
  addr.sin_family = AF_INET;
  addr.sin_port = htons(MUX_PORT);
  // Resolving a hostname would block the game loop, so only IPs are accepted
  addr.sin_addr.s_addr = inet_addr(MUX_HOST);
  if (addr.sin_addr.s_addr == INADDR_NONE) {
    linkDown("The relay address must be an IP address", 0);
    return;
  }
  link_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  netDiagPoll(-1, 0, 0); // a new connection, even if the fd number is reused
  if (link_fd < 0) {
    linkDown("No socket available", errno);
    return;
  }
  fcntl(link_fd, F_SETFL, fcntl(link_fd, F_GETFL, 0) | O_NONBLOCK);
  int nodelay = 1;
  setsockopt(link_fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof(nodelay));
  #if !defined(ESP_PLATFORM) && defined(PC_MUX_SOCKBUF)
  // Test builds: lwIP-sized socket buffers, so a board that stops reading
  // (or a slow uplink) shows up as quickly as on the ESP32
  int sockbuf = PC_MUX_SOCKBUF;
  setsockopt(link_fd, SOL_SOCKET, SO_RCVBUF, &sockbuf, sizeof(sockbuf));
  setsockopt(link_fd, SOL_SOCKET, SO_SNDBUF, &sockbuf, sizeof(sockbuf));
  #endif
  if (connect(link_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 && errno != EINPROGRESS) {
    linkDown("Connect failed", errno);
  }
}

static void linkConnecting (int64_t now) {
  fd_set writable;
  FD_ZERO(&writable);
  FD_SET(link_fd, &writable);
  struct timeval no_wait = { 0, 0 };
  if (select(link_fd + 1, NULL, &writable, NULL, &no_wait) <= 0) {
    if (now - link_rx_time > MUX_SETUP_TIMEOUT) linkDown("Connect timed out", 0);
    return;
  }
  int err = 0;
  socklen_t err_len = sizeof(err);
  if (getsockopt(link_fd, SOL_SOCKET, SO_ERROR, &err, &err_len) < 0) err = errno;
  if (err) {
    linkDown("Connect failed", err);
    return;
  }
  uint8_t hello[4 + 16];
  memcpy(hello, link_v3 ? "BIM3" : "BIM2", 4);
  muxRandom(hs_nonce, 16);
  memcpy(hello + 4, hs_nonce, 16);
  hs_got = 0;
  if (send(link_fd, hello, sizeof(hello), MUX_SEND_FLAGS) != (ssize_t)sizeof(hello)) {
    linkDown("Send failed", errno);
    return;
  }
  link_state = L_HANDSHAKE;
}

// Closes the game made while the link was down (the rest next poll if
// the ring is full)
static void flushPendingCloses (void) {
  while (close_pending && txSpace() >= 2) {
    int id = __builtin_ctz(close_pending);
    uint8_t frame[2] = { F_CLOSE, id };
    close_pending &= close_pending - 1;
    txPut(frame, 2);
    if (vm_closed & (1u << id)) sessFree(id);  // that was just the ack
  }
}

// The link is usable: a new session (resumed = 0) or the old one carried on
static void linkUp (int64_t now, int resumed) {
  link_state = L_UP;
  link_rx_time = link_tx_time = link_progress = rx_ack_time = now;
  backoff = MUX_BACKOFF_MIN;
  held_since = 0;
  if (resumed) {
    stat_resumes ++;
    int kept = 0;
    for (int id = 0; id < MUX_MAX_IDS; id ++) if (sess[id] == S_OPEN) kept ++;
    printf("[MUX] Link resumed (%d players kept, %u bytes to resend)\n", kept, (unsigned)tx_count);
    flushPendingCloses();
    return;
  }
  // A new session: nothing of the old link's streams is valid. The relay
  // knows none of our ids; the busy ones it treats as closing (waits for
  // our 0x03 before reusing them).
  streamsReset();
  int dropped = 0;
  for (int id = 0; id < MUX_MAX_IDS; id ++) {
    uint32_t bit = 1u << id;
    if (sess[id] == S_FREE) continue;
    if (!(busy_sent & bit)) { sessFree(id); continue; }
    if (sess[id] == S_OPEN && !(close_pending & bit)) {
      // The game still has this player: it disconnects them on its next
      // read and then sends the 0x03
      if (!(vm_closed & bit)) dropped ++;
      vm_closed |= bit;
      eof_mask |= bit;
    } else {
      uint8_t frame[2] = { F_CLOSE, id };
      txPut(frame, 2);
      sessFree(id);
    }
  }
  close_pending = 0;
  if (dropped) printf("[MUX] Link up (new session: the relay no longer had ours), dropping %d players\n", dropped);
  else printf("[MUX] Link up%s\n", link_v3 ? "" : " (BIM2: relay without resume)");
}

static void linkHandshake (int64_t now) {
  // Read exactly the reply: frames may follow it right away
  ssize_t n = recv(link_fd, (char *)hs_reply + hs_got, sizeof(hs_reply) - hs_got, 0);
  if (n == 0 || (n < 0 && !wouldBlock())) {
    // A relay without BIM3 takes the hello for a player, hands it to
    // Velocity, which hangs up: after two of those, say BIM2 instead
    if (link_v3 && hs_got == 0 && !have_token && v3_refused < 2) v3_refused ++;
    if (n == 0) linkDown("Relay closed the connection during the handshake", 0);
    else linkDown("Handshake failed", errno);
    return;
  }
  if (n > 0) hs_got += n;
  if (hs_got < sizeof(hs_reply)) {
    if (now - link_rx_time > MUX_SETUP_TIMEOUT) linkDown("Handshake timed out", 0);
    return;
  }
  uint8_t mac[32];
  if (muxMac("vm", hs_nonce, hs_reply, mac) != 0) { linkDown("HMAC failed", 0); return; }
  uint8_t diff = 0;
  for (int j = 0; j < 32; j ++) diff |= mac[j] ^ hs_reply[16 + j];
  if (diff) { linkDown("Relay failed authentication (secret mismatch?)", 0); return; }
  if (link_v3) v3_refused = 0;
  uint8_t proof[32 + 18];
  if (muxMac("esp", hs_reply, hs_nonce, proof) != 0) { linkDown("HMAC failed", 0); return; }
  size_t proof_len = 32;
  if (link_v3) {
    // Which session we had, how far we got in the relay's stream, the ids
    // the game still holds, and how much the relay may send us
    busy_sent = 0;
    for (int id = 0; id < MUX_MAX_IDS; id ++) {
      if (sess[id] != S_FREE && !(open_pending & (1u << id))) busy_sent |= 1u << id;
    }
    if (have_token) memcpy(proof + 32, token, 8);
    else memset(proof + 32, 0, 8);
    put32(proof + 40, rx_off);
    put32(proof + 44, busy_sent);
    proof[48] = MUX_RX_SIZE >> 8;
    proof[49] = MUX_RX_SIZE & 0xFF;
    proof_len += 18;
  }
  if (send(link_fd, proof, proof_len, MUX_SEND_FLAGS) != (ssize_t)proof_len) {
    linkDown("Send failed", errno);
    return;
  }
  if (!link_v3) {
    v3_refused = 0;  // next time, try BIM3 first again
    credit_owed = 0;
    linkUp(now, 0);
    return;
  }
  hs_got = 0;
  link_state = L_RESUME;
}

// BIM3: the relay's answer to our resume request
static void linkResume (int64_t now) {
  ssize_t n = recv(link_fd, (char *)hs_reply + hs_got, 13 - hs_got, 0);
  if (n == 0) { linkDown("Relay closed the connection during the handshake", 0); return; }
  if (n < 0 && !wouldBlock()) { linkDown("Handshake failed", errno); return; }
  if (n > 0) hs_got += n;
  if (hs_got < 13) {
    if (now - link_rx_time > MUX_SETUP_TIMEOUT) linkDown("Handshake timed out", 0);
    return;
  }
  uint32_t relay_rx = get32(hs_reply + 9);
  if (hs_reply[0] == 1) {
    if (!have_token || memcmp(token, hs_reply + 1, 8) != 0) {
      linkBroken("Relay resumed a session we didn't ask for");
      return;
    }
    // The relay has our stream up to relay_rx: resend the rest
    uint32_t adv = relay_rx - tx_acked;
    if (adv > tx_count) {
      // Bytes it never got are gone (older firmware reused them; this
      // one never does)
      linkBroken("Can't resume: bytes the relay missed were already reused");
      return;
    }
    tx_sent = 0;
    txFree(adv);
    tx_sent = 0;
    linkUp(now, 1);
    return;
  }
  // A new session (first link, or the relay lost ours)
  memcpy(token, hs_reply + 1, 8);
  have_token = 1;
  linkUp(now, 0);
}

// Returns owed credit, from the bytes of the ring kept free for it
static void creditFlush (void) {
  if (credit_owed == 0 || link_state != L_UP || txSpace() < 3) return;
  if (credit_owed < MUX_CREDIT_BATCH && get_program_time() - credit_since < MUX_CREDIT_DELAY) return;
  uint16_t n = credit_owed > 0xFFFF ? 0xFFFF : credit_owed;
  uint8_t frame[3] = { F_CREDIT, n >> 8, n & 0xFF };
  txPut(frame, 3);
  credit_owed -= n;
  credit_since = get_program_time();
}

// BIM3: tells the relay how much of its stream arrived, so it can let go
// of it (it keeps the rest for a resume)
static void ackFlush (void) {
  if (!link_v3 || link_state != L_UP || rx_off == rx_acked || txSpace() < 5) return;
  int64_t now = get_program_time();
  if (rx_off - rx_acked < MUX_ACK_BATCH && now - rx_ack_time < MUX_ACK_DELAY) return;
  uint8_t frame[5] = { F_ACK };
  put32(frame + 1, rx_off);
  txPut(frame, 5);
  rx_acked = rx_off;
  rx_ack_time = now;
}

// The players held after a link loss can't wait any longer
static void giveUp (void) {
  if (link_state != L_DOWN) linkDown("Abandoning the reconnect attempt", 0);
  dropAll("Link not back within the resume window");
}

// One step of the link's state machine
static void linkStep (int64_t now) {
  if (link_state != L_UP && held_since && now - held_since > MUX_RESUME_WINDOW) giveUp();
  switch (link_state) {
    case L_DOWN: {
      if (now < retry_at) break;
      int v3 = have_token || v3_refused < 2;
      if (!v3) {
        // BIM2 has no busy ids: wait until the game has dropped everyone
        // from the previous link, so link ids can't be confused
        int busy = 0;
        for (int id = 0; id < MUX_MAX_IDS; id ++) if (sess[id] != S_FREE) busy = 1;
        if (busy) break;
      }
      linkOpen(now, v3);
      break;
    }
    case L_CONNECTING: netKick(link_fd); linkConnecting(now); break;
    case L_HANDSHAKE: netKick(link_fd); linkHandshake(now); break;
    case L_RESUME: netKick(link_fd); linkResume(now); break;
    case L_UP:
      linkService();
      linkChecks(now);
      if (link_state != L_UP) break;
      if (close_pending && txSpace() >= 2 + MUX_CREDIT_RESERVE) flushPendingCloses();
      while (ack_pending && txSpace() >= 2 + MUX_CREDIT_RESERVE) {
        int id = __builtin_ctz(ack_pending);
        uint8_t frame[2] = { F_CLOSE, id };
        ack_pending &= ack_pending - 1;
        txPut(frame, 2);
      }
      if (tx_sent == tx_count && now - link_tx_time >= MUX_KEEPALIVE && txSpace() >= 1) {
        uint8_t keepalive = F_KEEPALIVE;
        txPut(&keepalive, 1);
        linkTx();
      }
      break;
  }
}

int muxPoll (void) {
  if (tx == NULL) {
    // Allocated once, early, while the heap is still in one piece
    tx = malloc(MUX_TX_SIZE);
    rx = malloc(MUX_RX_SIZE);
    if (tx == NULL || rx == NULL) {
      free(tx); free(rx); tx = rx = NULL;
      return -1;
    }
  }
  static int64_t last_poll = 0;
  int64_t now = get_program_time();
  #ifndef ESP_PLATFORM
  // Test builds: the longest the game loop went without polling (= blocked)
  static int64_t prev_call = 0, loop_gap_max = 0;
  if (prev_call && now - prev_call > loop_gap_max) loop_gap_max = now - prev_call;
  prev_call = now;
  #endif
  if (now - last_poll >= MUX_POLL_INTERVAL) {
    last_poll = now;
    linkStep(now);
    #ifndef ESP_PLATFORM
    {
      // The ESP32 reports these in [STATS]; test builds print them here
      static int64_t stat_time = 0;
      if (link_state == L_UP && now - stat_time >= 5000000) {
        stat_time = now;
        printf("[MUXSTATS] up_bytes=%llu fanout_bytes=%llu ring=%u peak=%u stalls=%u loop_max_ms=%d resumes=%u\n",
          (unsigned long long)stat_link_bytes, (unsigned long long)stat_fanout_bytes,
          (unsigned)tx_count, (unsigned)tx_peak, (unsigned)stat_stalls, (int)(loop_gap_max / 1000),
          (unsigned)stat_resumes);
        tx_peak = tx_count;
        loop_gap_max = 0;
      }
    }
    #endif
  }
  if (open_pending) {
    for (int id = 0; id < MUX_MAX_IDS; id ++) {
      if (!(open_pending & (1u << id))) continue;
      open_pending &= ~(1u << id);
      printf("[MUX] Player attached (link id %d)\n", id);
      return VFD_BASE + id;
    }
  }
  return -1;
}

// -------------------------------------------------------------- game side

ssize_t muxRecv (int vfd, void *buf, size_t n, int peek) {
  int id = vfd - VFD_BASE;
  uint32_t bit = 1u << id;
  if (sess[id] != S_OPEN) return 0;
  for (int attempt = 0; attempt < 2; attempt ++) {
    size_t got = 0;
    for (int i = 0; i < rxf_count && got < n; i ++) {
      if (rxf[i].id != id || rxf[i].off == rxf[i].len) continue;
      size_t take = rxf[i].len - rxf[i].off;
      if (take > n - got) take = n - got;
      memcpy((uint8_t *)buf + got, rx + rxf[i].pos + rxf[i].off, take);
      if (!peek) {
        rxf[i].off += take;
        if (rxf[i].off == rxf[i].len) creditReturn(rxf[i].len);
      }
      got += take;
    }
    if (got > 0) {
      if (!peek) {
        // Everything consumed: start over at the front
        int live = 0;
        for (int i = 0; i < rxf_count && !live; i ++) live = rxf[i].off != rxf[i].len;
        if (!live && pay_left == 0) { rxf_count = 0; rx_tail = 0; }
      }
      return got;
    }
    if (eof_mask & bit) return 0;
    if (attempt == 0) linkService();
    if (sess[id] != S_OPEN) return 0;
  }
  errno = EAGAIN;
  return -1;
}

int muxPacketReady (int vfd) {
  int id = vfd - VFD_BASE;
  if (sess[id] != S_OPEN) return 1; // let the read report the close
  // Bytes queued for this player, and the packet length VarInt in front
  uint32_t queued = 0, length = 0, prefix = 0;
  int shift = 0, have_length = 0;
  for (int i = 0; i < rxf_count; i ++) {
    if (rxf[i].id != id) continue;
    for (int k = rxf[i].off; k < rxf[i].len && !have_length; k ++) {
      uint8_t b = rx[rxf[i].pos + k];
      length |= (uint32_t)(b & 0x7F) << shift;
      shift += 7;
      prefix ++;
      if (!(b & 0x80) || shift >= 35) have_length = 1;
    }
    queued += rxf[i].len - rxf[i].off;
  }
  if (queued == 0) return (eof_mask & (1u << id)) != 0;
  if (!have_length) return 0;
  // A packet too big to ever be queued whole is read as it streams in
  if (prefix + length > MUX_RX_SIZE / 2) return 1;
  return queued >= prefix + length;
}

// Players the relay still has (attached, not closed by it)
static uint32_t openMask (void) {
  uint32_t open = 0;
  for (int id = 0; id < MUX_MAX_IDS; id ++) if (sess[id] == S_OPEN) open |= 1u << id;
  return open & ~vm_closed & ~open_pending;
}

ssize_t muxSend (int fd, uint32_t mask, const void *buf, size_t len) {
  // While the link is down with the session kept, writes queue up in the
  // ring and go out after the resume
  if (link_state != L_UP && !have_token) return -1;
  uint8_t header[7];
  uint32_t header_len;
  int id = -1;
  if (fd == MUXCAST_FD) {
    mask &= openMask();
    if (mask == 0) return len;
    header[0] = F_BCAST;
    header_len = 7;
  } else {
    id = fd - VFD_BASE;
    if (sess[id] != S_OPEN || (vm_closed & (1u << id))) return len; // gone: drop
    header[0] = F_DATA;
    header[1] = id;
    header_len = 4;
  }

  const uint8_t *p = buf;
  size_t left = len;
  while (left > 0) {
    size_t want = left > MUX_FRAME_MAX ? MUX_FRAME_MAX : left;
    // Take what fits, as long as it's a useful amount
    uint32_t min_chunk = want < 512 ? want : 512;
    if (!waitSpace(header_len + min_chunk + MUX_CREDIT_RESERVE)) return -1;
    // The session may have changed while we waited (a new one drops
    // everyone): nothing more for players the relay doesn't have
    if (id >= 0) {
      if (sess[id] != S_OPEN || (vm_closed & (1u << id))) return len;
    } else {
      mask &= openMask();
      if (mask == 0) return len;
      header[1] = mask >> 24; header[2] = mask >> 16; header[3] = mask >> 8; header[4] = mask;
    }
    size_t chunk = txSpace() - header_len - MUX_CREDIT_RESERVE;
    if (chunk > want) chunk = want;
    header[header_len - 2] = chunk >> 8;
    header[header_len - 1] = chunk & 0xFF;
    txPut(header, header_len);
    txPut(p, chunk);
    int copies = 1;
    if (id < 0) copies = __builtin_popcount(mask);
    stat_fanout_bytes += (uint64_t)chunk * copies;
    p += chunk;
    left -= chunk;
  }
  linkTx();
  return len;
}

void muxClose (int vfd) {
  if (!isVirtualFd(vfd)) return;
  int id = vfd - VFD_BASE;
  if (sess[id] != S_OPEN) return;
  uint32_t bit = 1u << id;
  rxDrop(id);
  if (link_state != L_UP) {
    if (have_token || link_state == L_RESUME) {
      // The relay may still have this id: tell it once the link is back
      sess[id] = S_CLOSING;
      eof_mask |= bit;
      close_pending |= bit;
      return;
    }
    sessFree(id);
    return;
  }
  if (vm_closed & bit) {
    sessFree(id);
    sendControl(F_CLOSE, id); // ack
  } else {
    eof_mask |= bit;
    sess[id] = S_CLOSING;
    sendControl(F_CLOSE, id);
  }
  linkTx();
}

void muxShutdown (int vfd) {
  if (isVirtualFd(vfd)) eof_mask |= 1u << (vfd - VFD_BASE);
}

int muxIsOpen (int vfd) {
  if (!isVirtualFd(vfd)) return 0;
  int id = vfd - VFD_BASE;
  return sess[id] == S_OPEN && !(vm_closed & (1u << id));
}

int muxCongested (void) {
  if (link_state != L_UP) return have_token;  // down, players kept: only what must go
  // Over half unsent, or under a quarter free (sent bytes stay until the
  // relay acks them): skip extras before a write has to wait
  return tx_count - tx_sent > MUX_TX_SIZE / 2 || tx_count > MUX_TX_SIZE * 3 / 4;
}

void muxDrain (int64_t timeout_us) {
  // Until the relay has everything (BIM2: until the socket took it)
  int64_t end = get_program_time() + timeout_us;
  while (link_state == L_UP && tx_count > 0 && get_program_time() < end) {
    linkService();
    task_yield();
  }
}

int muxLinkUp (void) {
  if (link_state == L_UP) return 1;
  return have_token ? 2 : 0;  // 2: down, players kept for a resume
}

void muxStats (uint32_t *tx_used, uint32_t *peak, uint64_t *link_bytes, uint64_t *fanout_bytes, uint32_t *stalls) {
  *tx_used = tx_count;
  *peak = tx_peak;
  *link_bytes = stat_link_bytes;
  *fanout_bytes = stat_fanout_bytes;
  *stalls = stat_stalls;
  tx_peak = tx_count;
}

#endif
