#ifndef H_TUNNEL
#define H_TUNNEL

#include "globals.h"

/*
 * Reverse tunnel to the public relay (see src/tunnel.c). Built only for
 * ESP32, and only when secrets.h defines TUNNEL_HOST. Otherwise players
 * reach the listening socket directly (LAN, or WireGuard).
 */
#if defined(ESP_PLATFORM) && defined(TUNNEL_HOST)
  #define TUNNEL_ENABLED

  // Call once per main loop iteration; never blocks. Returns the socket of
  // a player the relay just attached (at most one per call), or -1.
  int tunnelPoll (void);
  // Authenticated spare connections currently waiting for a player
  int tunnelSpareCount (void);
#endif

#endif
