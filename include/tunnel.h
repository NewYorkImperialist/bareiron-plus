#ifndef H_TUNNEL
#define H_TUNNEL

#include "globals.h"

/*
 * Reverse tunnel to the public relay. Built only for ESP32, and only when
 * secrets.h defines TUNNEL_HOST. Otherwise players reach the listening
 * socket directly (LAN, or WireGuard).
 *
 * Two kinds:
 *  - TUNNEL_MUX (default): one multiplexed link carries every player
 *    (src/mux.c). The relay demultiplexes it into one Velocity backend
 *    connection per player and buffers slow players on the VM.
 *  - Legacy spares (src/tunnel.c): one TCP connection per player. Build
 *    with -DTUNNEL_LEGACY_SPARES (or add it to secrets.h) to go back.
 * The relay (relay/tunnel.py) accepts both, told apart by the hello.
 * Since LINKFIX the link says "BIM3": it survives a dropped connection
 * (blips up to MUX_RESUME_WINDOW) without dropping players, which needs the
 * LINKFIX relay. Against an older relay it falls back to "BIM2" (as 28c).
 */
// 2026-11-27: link v2 not yet proven on the real board (see the overnight
// log). Legacy spares stay the default; build with -DTUNNEL_USE_MUX to test.
// release-28c: the VM link (mux v4) is the default on the board
#if defined(ESP_PLATFORM) && !defined(TUNNEL_LEGACY_SPARES)
  #define TUNNEL_USE_MUX
#endif
#if defined(ESP_PLATFORM) && !defined(TUNNEL_USE_MUX) && !defined(TUNNEL_LEGACY_SPARES)
  #define TUNNEL_LEGACY_SPARES
#endif
#if defined(ESP_PLATFORM) && defined(TUNNEL_HOST)
  #define TUNNEL_ENABLED
  #ifndef TUNNEL_LEGACY_SPARES
    #define TUNNEL_MUX
    #define MUX_HOST TUNNEL_HOST
    #define MUX_PORT TUNNEL_PORT
    #define MUX_SECRET TUNNEL_SECRET
  #else
    // Call once per main loop iteration; never blocks. Returns the socket of
    // a player the relay just attached (at most one per call), or -1.
    int tunnelPoll (void);
    // Authenticated spare connections currently waiting for a player
    int tunnelSpareCount (void);
  #endif
#endif

/*
 * PC test builds can run the multiplexed link too, e.g.
 *   -DPC_MUX_HOST='"127.0.0.1"' -DPC_MUX_PORT=25763 -DPC_MUX_SECRET='"<64 hex>"'
 * The direct listening socket stays open as well.
 */
#if !defined(ESP_PLATFORM) && defined(PC_MUX_HOST)
  #define TUNNEL_MUX
  #define MUX_HOST PC_MUX_HOST
  #define MUX_PORT PC_MUX_PORT
  #define MUX_SECRET PC_MUX_SECRET
#endif

/*
 * ...and the legacy spares (tests of relay restarts against old firmware):
 *   -DPC_TUNNEL_HOST='"127.0.0.1"' -DPC_TUNNEL_PORT=25763 -DPC_TUNNEL_SECRET='"<64 hex>"'
 */
#if !defined(ESP_PLATFORM) && defined(PC_TUNNEL_HOST) && !defined(PC_MUX_HOST)
  #define TUNNEL_ENABLED
  #define TUNNEL_HOST PC_TUNNEL_HOST
  #define TUNNEL_PORT PC_TUNNEL_PORT
  #define TUNNEL_SECRET PC_TUNNEL_SECRET
  int tunnelPoll (void);
  int tunnelSpareCount (void);
#endif

#endif
