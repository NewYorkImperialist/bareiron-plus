// Copy this file to secrets.h and fill in your own values.
#ifndef H_SECRETS
#define H_SECRETS

#define OWNER_PASSWORD "change-me"

#ifdef ESP_PLATFORM
  #define WIFI_SSID "..."
  #define WIFI_PASS "..."
  // Relay tunnel (src/tunnel.c): the board connects out to the relay, which
  // hands those connections to Velocity. When set, WireGuard isn't used.
  #define TUNNEL_HOST "..."           // relay's public IP (an IP, not a hostname)
  #define TUNNEL_PORT 25565           // the relay's public Minecraft port
  #define TUNNEL_SECRET "..."         // `openssl rand -hex 32`; same value as the
                                      // relay's /etc/bareiron-tunnel/secret
  // WireGuard (older setup), used only when TUNNEL_HOST is not defined
  #define WG_ENDPOINT "..."           // relay's public IP
  #define WG_PORT 51820
  #define WG_PRIVATE_KEY "..."
  #define WG_PEER_PUBLIC_KEY "..."
  #define WG_ADDRESS "..."           // this board's address in the tunnel
  #define WG_NETMASK "..."
#endif

#endif
