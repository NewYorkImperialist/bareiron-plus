#ifndef H_MUX
#define H_MUX

#include <stdint.h>
#include <sys/types.h>

#include "globals.h"
#include "tunnel.h"

/*
 * Virtual client fds. Players on the multiplexed link (src/mux.c) have no
 * socket of their own on the board: the game sees VFD_BASE + their link id
 * wherever it would see a socket fd, and tools.c routes reads, writes and
 * closes of these numbers to the link. Real socket fds (lwIP: ~50-70, PC:
 * small) never come close to VFD_BASE.
 */
#define VFD_BASE 0x100000
#define MUX_MAX_IDS 32 // link ids 0..31, so a broadcast mask fits in 32 bits
// Pseudo-fds of the broadcast layer in tools.c (see bcastStart)
#define BCAST_FD (VFD_BASE + 64)   // game code writes a broadcast packet here
#define MUXCAST_FD (VFD_BASE + 65) // internal: the framed copy for the link

static inline int isVirtualFd (int fd) {
  return fd >= VFD_BASE && fd < VFD_BASE + MUX_MAX_IDS;
}

#ifdef TUNNEL_MUX
  // Call once per main loop iteration; never blocks. Keeps the link up,
  // sends what is queued, reads what arrived. Returns the virtual fd of a
  // player the VM just attached (at most one per call), or -1.
  int muxPoll (void);
  // recv() for a virtual fd: bytes, -1 with errno EAGAIN when nothing is
  // waiting, 0 once the connection is closed. peek leaves the bytes queued.
  ssize_t muxRecv (int vfd, void *buf, size_t n, int peek);
  // Whether a whole packet (or the close) is waiting for vfd, so reading it
  // never waits for the rest of a packet (packets over half the receive
  // area are read as they arrive)
  int muxPacketReady (int vfd);
  // Queues len bytes for one player (vfd) or, with fd MUXCAST_FD, for every
  // player in mask (bit = link id), also while the link is down with its
  // players kept for a resume. Waits only if the whole link is backed up
  // (see "Full ring" in mux.c). Returns len, or -1 if the data was dropped
  // (the session ended).
  ssize_t muxSend (int fd, uint32_t mask, const void *buf, size_t len);
  // The game dropped this player: tell the VM. The vfd is free afterwards.
  void muxClose (int vfd);
  // Makes reads of vfd report a closed connection after what is queued, so
  // the main loop disconnects it (kick, whitelist reject)
  void muxShutdown (int vfd);
  // Whether vfd is attached and not closed
  int muxIsOpen (int vfd);
  // More than half of the send ring is in use, or the link is down with
  // its players kept: skip optional traffic (entity movement, starting
  // another chunk)
  int muxCongested (void);
  // Waits up to timeout_us for queued data to reach the VM (before a restart)
  void muxDrain (int64_t timeout_us);
  // For [STATS]: 1 link up, 2 down with its players kept (resume), 0 down
  int muxLinkUp (void);
  void muxStats (uint32_t *tx_used, uint32_t *tx_peak, uint64_t *link_bytes, uint64_t *fanout_bytes, uint32_t *stalls);

  // src/netdiag.c, called by mux.c whenever it services the link socket.
  // Prints [NET] lines: "no ACK for N ms" (TCP state, every 2 s while it
  // lasts), "ACKs again after", "link not serviced", a 5 s summary with the
  // WiFi driver's accepted/refused TX frames. fd -1: a new connection is
  // being opened (fd numbers get reused). Also runs netKick.
  void netDiagPoll (int fd, int64_t rx_time, uint64_t sent);
  // Segments the WiFi driver refused (ERR_MEM) are retried within ms
  // instead of waiting for the next ACK or a retransmission timeout
  void netKick (int fd);
  // How long (us) bytes have waited for a TCP ACK with none arriving; 0
  // when nothing is outstanding or the relay advertises a zero window
  int64_t netDiagAckStall (int64_t now);
  // lwIP's retransmission count for the current segment (backoff level)
  int netDiagBackoff (void);
#else
  static inline int muxCongested (void) { return 0; }
#endif

#endif
