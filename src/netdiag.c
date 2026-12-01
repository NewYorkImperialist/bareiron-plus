#include <stdio.h>
#include <string.h>

#include "globals.h"
#include "tools.h"
#include "mux.h"

#ifdef TUNNEL_MUX

/*
 * [NET] lines and lwIP help for the VM link's TCP connection (see mux.h).
 *
 * Measured on the board: the WiFi driver refuses ~10% of TX frames in
 * bursts (esp_wifi_internal_tx -> ESP_ERR_NO_MEM: all of its
 * CONFIG_ESP_WIFI_DYNAMIC_TX_BUFFER_NUM buffers are queued). wlanif turns
 * that into ERR_MEM, and lwIP leaves the segment on the unsent queue with
 * TF_NAGLEMEMERR set but never retries it by itself: it goes out on the
 * next ACK, app write or retransmission timeout. A refused retransmission,
 * or a refused segment with nothing else in flight, waits a whole RTO
 * (which also doubles), so one burst costs seconds. netKick asks the TCP/IP
 * thread to run tcp_txnow() (lwIP's own "TX buffers are free again" hook)
 * every few ms while that flag is set.
 *
 * The numbers are read straight from lwIP's control block, without the
 * TCP/IP core lock: a snapshot that may be microseconds stale, never written.
 */

#define NETDIAG_SAMPLE 100000     // look at most every 100 ms
#define NETDIAG_STALL 2000000     // report after 2 s without an ACK
#define NETDIAG_REPEAT 2000000    // then every 2 s while it lasts
#define NETDIAG_LOOP_GAP 2000000  // link not serviced for this long
#define NETDIAG_KICK 5000         // retry refused segments every 5 ms
// A [NET] summary every 5 s while the link carries more than keepalives
#ifndef NETDIAG_PERIODIC
#define NETDIAG_PERIODIC 1
#endif
#define NETDIAG_PERIOD 5000000

typedef struct {
  uint32_t acked, unacked, cwnd, wnd, rexmit;
  int32_t rto_ms, srtt_ms;
  int nrtx;
} NetSnap;

#ifdef ESP_PLATFORM

#include "lwip/sockets.h"
#include "lwip/priv/sockets_priv.h"
#include "lwip/api.h"
#include "lwip/tcp.h"
#include "lwip/tcpip.h"
#include "lwip/priv/tcp_priv.h"
#include "lwip/netif.h"
#include "esp_wifi.h"
#include "esp_system.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"

#define SLOW_MS (2 * CONFIG_LWIP_TCP_TMR_INTERVAL)

static int prev_nrtx = 0;
static uint32_t rexmit_count = 0;

static struct tcp_pcb *netPcb (int fd) {
  struct lwip_sock *sock = lwip_socket_dbg_get_socket(fd);
  if (sock == NULL || sock->conn == NULL) return NULL;
  return sock->conn->pcb.tcp;
}

static int netSnap (int fd, NetSnap *s) {
  struct tcp_pcb *pcb = netPcb(fd);
  if (pcb == NULL || pcb->state != ESTABLISHED) return 0;
  // nrtx counts up per timeout (or fast retransmit) and back to 0 on an ACK
  int nrtx = pcb->nrtx;
  if (nrtx > prev_nrtx) rexmit_count += nrtx - prev_nrtx;
  prev_nrtx = nrtx;
  s->acked = pcb->lastack;
  s->unacked = pcb->snd_lbb - pcb->lastack;
  s->rto_ms = (int32_t)pcb->rto * SLOW_MS;
  s->srtt_ms = (int32_t)(pcb->sa >> 3) * SLOW_MS;
  s->cwnd = pcb->cwnd;
  s->wnd = pcb->snd_wnd;
  s->rexmit = rexmit_count;
  s->nrtx = nrtx;
  return 1;
}

static void netSnapReset (void) { prev_nrtx = 0; rexmit_count = 0; }

static void txNow (void *arg) { (void)arg; tcp_txnow(); }

void netKick (int fd) {
  static int64_t last = 0;
  int64_t now = get_program_time();
  if (fd < 0 || now - last < NETDIAG_KICK) return;
  struct tcp_pcb *pcb = netPcb(fd);
  if (pcb == NULL || !(pcb->flags & TF_NAGLEMEMERR) || pcb->unsent == NULL) return;
  last = now;
  tcpip_try_callback(txNow, NULL);
}

// Frames the WiFi driver accepted / refused (counted in its netif output)
static netif_linkoutput_fn wifi_out_orig = NULL;
static volatile uint32_t wifi_tx_ok = 0, wifi_tx_fail = 0;
static err_t wifiOutCounted (struct netif *n, struct pbuf *p) {
  err_t e = wifi_out_orig(n, p);
  if (e == ERR_OK) wifi_tx_ok ++; else wifi_tx_fail ++;
  return e;
}
static void netCounters (uint32_t *ok, uint32_t *fail) {
  if (!wifi_out_orig) {
    esp_netif_t *en = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    struct netif *n = en ? (struct netif *)esp_netif_get_netif_impl(en) : NULL;
    if (n && n->linkoutput) {
      wifi_out_orig = n->linkoutput;
      n->linkoutput = wifiOutCounted;
    }
  }
  *ok = wifi_tx_ok;
  *fail = wifi_tx_fail;
}

static void netExtra (void) {
  wifi_ap_record_t ap;
  int rssi = 0;
  if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) rssi = ap.rssi;
  printf(" rssi=%d heap=%u", rssi, (unsigned)esp_get_free_heap_size());
}

#else // test builds: no lwIP to look into

static int netSnap (int fd, NetSnap *s) { (void)fd; (void)s; return 0; }
static void netSnapReset (void) {}
static void netExtra (void) {}
static void netCounters (uint32_t *ok, uint32_t *fail) { *ok = *fail = 0; }
void netKick (int fd) { (void)fd; }

#endif

static int cur_fd = -1;
static int64_t last_call, last_sample, last_progress, stall_since, last_report;
static uint32_t last_acked, rexmit_at_stall;
static int nrtx_peak, cur_nrtx;
static int64_t period_start;
static uint64_t period_sent;
static uint32_t period_rexmit, period_ok, period_fail;
static uint8_t outstanding;   // the last sample had unacknowledged bytes

static void netReport (const NetSnap *s, int64_t now, int64_t rx_time) {
  printf("[NET] no ACK for %d ms: unacked=%u B rexmit=+%u nrtx=%d rto=%d ms srtt=%d ms cwnd=%u wnd=%u rx_age=%d ms",
    (int)((now - last_progress) / 1000), (unsigned)s->unacked, (unsigned)(s->rexmit - rexmit_at_stall),
    s->nrtx, (int)s->rto_ms, (int)s->srtt_ms, (unsigned)s->cwnd, (unsigned)s->wnd, (int)((now - rx_time) / 1000));
  netExtra();
  printf("\n");
  last_report = now;
}

void netDiagPoll (int fd, int64_t rx_time, uint64_t sent) {
  if (fd < 0) { cur_fd = -1; outstanding = 0; cur_nrtx = 0; return; }
  netKick(fd);
  int64_t now = get_program_time();
  if (fd != cur_fd) {
    cur_fd = fd;
    last_call = last_sample = last_progress = now;
    stall_since = 0;
    last_acked = 0;
    nrtx_peak = cur_nrtx = 0;
    outstanding = 0;
    netSnapReset();
    period_start = now;
    period_sent = sent;
    period_rexmit = 0;
    netCounters(&period_ok, &period_fail);
    return;
  }
  if (now - last_call > NETDIAG_LOOP_GAP) {
    printf("[NET] link not serviced for %d ms (game loop blocked)\n", (int)((now - last_call) / 1000));
  }
  last_call = now;
  if (now - last_sample < NETDIAG_SAMPLE) return;
  last_sample = now;

  NetSnap s;
  if (!netSnap(fd, &s)) return;
  cur_nrtx = s.nrtx;
  if (s.nrtx > nrtx_peak) nrtx_peak = s.nrtx;
  #if NETDIAG_PERIODIC
  if (now - period_start >= NETDIAG_PERIOD) {
    uint32_t ok, fail;
    netCounters(&ok, &fail);
    uint64_t up = sent - period_sent;
    if (up > 64 || s.rexmit != period_rexmit || s.unacked > 64 || fail != period_fail) {
      printf("[NET] %d s: up=%u B rexmit=+%u rto=%d ms srtt=%d ms cwnd=%u wnd=%u unacked=%u wifi_tx=+%u refused=+%u\n",
        (int)((now - period_start) / 1000000), (unsigned)up, (unsigned)(s.rexmit - period_rexmit),
        (int)s.rto_ms, (int)s.srtt_ms, (unsigned)s.cwnd, (unsigned)s.wnd, (unsigned)s.unacked,
        (unsigned)(ok - period_ok), (unsigned)(fail - period_fail));
    }
    period_start = now;
    period_sent = sent;
    period_rexmit = s.rexmit;
    period_ok = ok;
    period_fail = fail;
  }
  #endif
  // A zero window is the relay not reading (it answers window probes), not
  // a lost path: a new connection wouldn't help, so it doesn't count
  outstanding = s.unacked != 0 && s.wnd != 0;
  if (s.unacked == 0 || s.acked != last_acked) {
    if (stall_since) {
      printf("[NET] ACKs again after %d ms (retransmissions %u, peak backoff %d)\n",
        (int)((now - stall_since) / 1000), (unsigned)(s.rexmit - rexmit_at_stall), nrtx_peak);
    }
    stall_since = 0;
    nrtx_peak = s.nrtx > 0 ? s.nrtx : 0;
    last_acked = s.acked;
    last_progress = now;
    rexmit_at_stall = s.rexmit;
    return;
  }
  if (!stall_since) {
    if (now - last_progress > NETDIAG_STALL) {
      stall_since = last_progress;
      netReport(&s, now, rx_time);
    }
  } else if (now - last_report >= NETDIAG_REPEAT) {
    netReport(&s, now, rx_time);
  }
}

int64_t netDiagAckStall (int64_t now) {
  if (cur_fd < 0 || !outstanding) return 0;
  return now - last_progress;
}

int netDiagBackoff (void) { return cur_fd >= 0 ? cur_nrtx : 0; }

#endif
