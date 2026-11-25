// Copy this file to secrets.h and fill in your own values.
#ifndef H_SECRETS
#define H_SECRETS

#define OWNER_PASSWORD "change-me"

#ifdef ESP_PLATFORM
  #define WIFI_SSID "..."
  #define WIFI_PASS "..."
  #define WG_ENDPOINT "..."           // relay's public IP
  #define WG_PORT 51820
  #define WG_PRIVATE_KEY "..."
  #define WG_PEER_PUBLIC_KEY "..."
  #define WG_ADDRESS "..."           // this board's address in the tunnel
  #define WG_NETMASK "..."
#endif

#endif
