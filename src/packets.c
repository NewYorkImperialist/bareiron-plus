#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#ifdef ESP_PLATFORM
  #include "lwip/sockets.h"
  #include "lwip/netdb.h"
  #include "esp_task_wdt.h"
  #include "esp_system.h"
  #include "esp_random.h"
#else
  #ifdef _WIN32
    #include <winsock2.h>
    #include <ws2tcpip.h>
  #else
    #include <arpa/inet.h>
  #endif
  #include <unistd.h>
#endif

#include "globals.h"
#include "drops.h"
#include "tools.h"
#include "varnum.h"
#include "registries.h"
#include "potions.h"
#include "worldgen.h"
#include "crafting.h"
#include "procedures.h"
#include "vanilla.h"
#include "packets.h"
#include "dimension.h"
#include "portal.h"
#include "serialize.h"
#include "command_data.h"
#include "worldgen_nether.h"
#include "endfight.h"
#include "blockstore.h"
#include "dragon.h"
#include "worldstruct.h"
#include "ow_dungeon.h"
#include "stronghold.h"
#include "throwables.h"
#include "mobs.h"
#include "explosion.h"
#include "villager.h"
#include <math.h>

// S->C Status Response (server list ping)
int sc_statusResponse (int client_fd) {

  char header[] = "{"
    "\"version\":{\"name\":\"1.21.8\",\"protocol\":772},";
  char footer[] = "\"}}";
  // The player count, like vanilla (max-players defaults to 20); without
  // it the server list shows "???"
  int online = 0;
  for (int i = 0; i < MAX_PLAYERS; i ++) if (isInPlayState(player_data[i].client_fd)) online ++;
  char players[64];
  int players_len = snprintf(players, sizeof(players), "\"players\":{\"max\":20,\"online\":%d},\"description\":{\"text\":\"", online);

  uint16_t string_len = sizeof(header) + sizeof(footer) + motd_len - 2 + players_len;

  writeVarInt(client_fd, 1 + string_len + sizeVarInt(string_len));
  writeByte(client_fd, 0x00);

  writeVarInt(client_fd, string_len);
  send_all(client_fd, header, sizeof(header) - 1);
  send_all(client_fd, players, players_len);
  send_all(client_fd, motd, motd_len);
  send_all(client_fd, footer, sizeof(footer) - 1);

  return 0;
}

// C->S Handshake
int cs_handshake (int client_fd) {
  printf("Received Handshake:\n");

  printf("  Protocol version: %d\n", (int)readVarInt(client_fd));
  readString(client_fd);
  if (recv_count == -1) return 1;
  printf("  Server address: %s\n", recv_buffer);
  printf("  Server port: %u\n", readUint16(client_fd));
  int intent = readVarInt(client_fd);
  if (intent == VARNUM_ERROR) return 1;
  printf("  Intent: %d\n\n", intent);
  setClientState(client_fd, intent);

  return 0;
}

// C->S Login Start
int cs_loginStart (int client_fd, uint8_t *uuid, char *name) {
  printf("Received Login Start:\n");

  readString(client_fd);
  if (recv_count == -1) return 1;
  strncpy(name, (char *)recv_buffer, 16 - 1);
  name[16 - 1] = '\0';
  printf("  Player name: %s\n", name);
  recv_count = recv_all(client_fd, recv_buffer, 16, false);
  if (recv_count == -1) return 1;
  memcpy(uuid, recv_buffer, 16);
  printf("  Player UUID: ");
  for (int i = 0; i < 16; i ++) printf("%x", uuid[i]);
  printf("\n\n");

  return 0;
}

// S->C Login Success
int sc_loginSuccess (int client_fd, uint8_t *uuid, char *name) {
  printf("Sending Login Success...\n\n");

  uint8_t name_length = strlen(name);
  writeVarInt(client_fd, 1 + 16 + sizeVarInt(name_length) + name_length + 1);
  writeVarInt(client_fd, 0x02);
  send_all(client_fd, uuid, 16);
  writeVarInt(client_fd, name_length);
  send_all(client_fd, name, name_length);
  writeVarInt(client_fd, 0);

  return 0;
}

int cs_clientInformation (int client_fd) {
  int tmp;
  printf("Received Client Information:\n");
  readString(client_fd);
  if (recv_count == -1) return 1;
  printf("  Locale: %s\n", recv_buffer);
  tmp = readByte(client_fd);
  if (recv_count == -1) return 1;
  printf("  View distance: %d\n", tmp);
  tmp = readVarInt(client_fd);
  if (recv_count == -1) return 1;
  printf("  Chat mode: %d\n", tmp);
  tmp = readByte(client_fd);
  if (recv_count == -1) return 1;
  if (tmp) printf("  Chat colors: on\n");
  else printf("  Chat colors: off\n");
  tmp = readByte(client_fd);
  if (recv_count == -1) return 1;
  printf("  Skin parts: %d\n", tmp);
  tmp = readVarInt(client_fd);
  if (recv_count == -1) return 1;
  if (tmp) printf("  Main hand: right\n");
  else printf("  Main hand: left\n");
  tmp = readByte(client_fd);
  if (recv_count == -1) return 1;
  if (tmp) printf("  Text filtering: on\n");
  else printf("  Text filtering: off\n");
  tmp = readByte(client_fd);
  if (recv_count == -1) return 1;
  if (tmp) printf("  Allow listing: on\n");
  else printf("  Allow listing: off\n");
  tmp = readVarInt(client_fd);
  if (recv_count == -1) return 1;
  printf("  Particles: %d\n\n", tmp);
  return 0;
}

// S->C Clientbound Known Packs
int sc_knownPacks (int client_fd) {
  printf("Sending Server's Known Packs\n\n");
  char known_packs[] = {
    0x0e, 0x01, 0x09, 0x6d, 0x69, 0x6e,
    0x65, 0x63, 0x72, 0x61, 0x66, 0x74, 0x04, 0x63,
    0x6f, 0x72, 0x65, 0x06, 0x31, 0x2e, 0x32, 0x31,
    0x2e, 0x38
  };
  writeVarInt(client_fd, 24);
  send_all(client_fd, &known_packs, 24);
  return 0;
}

// C->S Serverbound Plugin Message
int cs_pluginMessage (int client_fd) {
  printf("Received Plugin Message:\n");
  readString(client_fd);
  if (recv_count == -1) return 1;
  printf("  Channel: \"%s\"\n", recv_buffer);
  if (strcmp((char *)recv_buffer, "minecraft:brand") == 0) {
    readString(client_fd);
    if (recv_count == -1) return 1;
    printf("  Brand: \"%s\"\n", recv_buffer);
  }
  printf("\n");
  return 0;
}

/*
 * Terrain fingerprint for the VM terrain proxy: a hash of the protocol
 * block palette and of the loaded dimension's terrain (no block changes) in
 * 8 fixed columns, Y 0 to 255. The proxy's library (relay/terrain_proxy) is
 * built from these same sources and computes it the same way: equal means
 * the proxy's chunks are the board's, so the board needn't build or upload
 * one to compare. Worked out once per dimension and seed (about 1/30 of a
 * chunk's terrain work), then cached.
 */
uint32_t terrainFingerprint (void) {
  static uint32_t cached_seed[3], cached_value[3];
  static uint8_t cached = 0;
  int d = current_dimension;
  if (d < 0 || d > 2) d = 0;
  if ((cached >> d) & 1 && cached_seed[d] == world_seed_raw) return cached_value[d];
  static const int16_t cols[8][2] = {
    { 0, 0 }, { 37, -21 }, { -90, 64 }, { 151, 113 }, { -203, -177 }, { 400, -310 }, { -517, 703 }, { 1000, 999 }
  };
  uint32_t h = 2166136261u; // FNV-1a
  #define FP_MIX(v) do { uint32_t v_ = (v); for (int b_ = 0; b_ < 4; b_ ++) { h ^= v_ & 0xFF; h *= 16777619u; v_ >>= 8; } } while (0)
  FP_MIX(B_COUNT);
  FP_MIX(current_dimension);
  for (int b = 0; b < B_COUNT; b ++) FP_MIX(block_palette[b]);
  block_t run[32];
  for (int c = 0; c < 8; c ++) {
    for (int y0 = 0; y0 < 256; y0 += 32) {
      getTerrainColumn(cols[c][0], cols[c][1], y0, 32, run);
      for (int k = 0; k < 32; k ++) FP_MIX(run[k] < B_COUNT ? block_palette[run[k]] : 0xFFFFu);
    }
  }
  #undef FP_MIX
  cached_seed[d] = world_seed_raw;
  cached_value[d] = h;
  cached |= 1 << d;
  return h;
}

/*
 * S->C Plugin Message "bareiron:sync", for the VM terrain proxy
 * (relay/terrain_proxy, see setTerrainProxied): version 3, the raw world
 * seed (u32), the loaded dimension (u8), the terrain fingerprint (u32, see
 * terrainFingerprint), the number of block changes (u32) and the block
 * changes as stored (7 bytes each, little-endian x, z, y, block), without
 * chests' item entries. Streamed straight from the block change pages.
 * Only on Velocity connections; the proxy consumes it. Sent on joining
 * (after Login) and after the Respawn of a dimension change.
 * Version 2 had no fingerprint: the board sent its first chunk for the
 * proxy to compare. Now the board sends this player no chunks until the
 * proxy answers (same fingerprint) or the wait ends (no proxy, or another
 * terrain: then the board sends them as before, and a proxy can still
 * compare the first one).
 */
void sc_terrainSync (int client_fd) {
  setTerrainProxied(client_fd, false);
  if (!terrain_proxy_enabled || !isTrustedProxy(client_fd)) return;
  uint32_t count = 0;
  for (int p = 0; p < blockPagesUsed(); p ++) {
    const BlockChange *page = block_pages[p];
    int n = blockPageLength(p);
    // Chests' item entries are skipped
    for (int j = 0; j < n; j += blockRecordLength(page[j].block)) {
      if (page[j].block != B_NONE) count ++;
    }
  }
  uint32_t fingerprint = terrainFingerprint();
  static const char channel[] = "bareiron:sync";
  const int channel_len = sizeof(channel) - 1;
  writeVarInt(client_fd, 1 + sizeVarInt(channel_len) + channel_len + 14 + count * (uint32_t)sizeof(BlockChange));
  writeByte(client_fd, 0x18);
  writeVarInt(client_fd, channel_len);
  send_all(client_fd, channel, channel_len);
  writeByte(client_fd, 3);
  writeUint32(client_fd, world_seed_raw);
  writeByte(client_fd, current_dimension);
  writeUint32(client_fd, fingerprint);
  writeUint32(client_fd, count);
  for (int p = 0; p < blockPagesUsed(); p ++) {
    const BlockChange *page = block_pages[p];
    int n = blockPageLength(p);
    for (int j = 0; j < n; j += blockRecordLength(page[j].block)) {
      if (page[j].block != B_NONE) send_all(client_fd, &page[j], sizeof(BlockChange));
    }
  }
  offerTerrainToProxy(client_fd);
}

// C->S Plugin Message (play). "bareiron:terrain" from the VM terrain proxy
// means it sends this player's chunks from now on; the rest is ignored.
void cs_playPluginMessage (int client_fd, int length) {
  uint64_t start = total_bytes_received;
  readStringN(client_fd, 64);
  if (recv_count == -1) return;
  if (!strcmp((char *)recv_buffer, "bareiron:terrain") && terrain_proxy_enabled && isTrustedProxy(client_fd)) {
    setTerrainProxied(client_fd, true);
  }
  int left = length - (int)(total_bytes_received - start);
  if (left > 0) discard_all(client_fd, left, false);
}

// S->C Clientbound Plugin Message
int sc_sendPluginMessage (int client_fd, const char *channel, const uint8_t *data, size_t data_len) {
  printf("Sending Plugin Message\n\n");
  int channel_len = (int)strlen(channel);

  writeVarInt(client_fd, 1 + sizeVarInt(channel_len) + channel_len + sizeVarInt(data_len) + data_len);
  writeByte(client_fd, 0x01);

  writeVarInt(client_fd, channel_len);
  send_all(client_fd, channel, channel_len);

  writeVarInt(client_fd, data_len);
  send_all(client_fd, data, data_len);

  return 0;
}

// S->C Finish Configuration
int sc_finishConfiguration (int client_fd) {
  writeVarInt(client_fd, 1);
  writeVarInt(client_fd, 0x03);
  return 0;
}

// The fields Login (play) and Respawn share ("CommonPlayerSpawnInfo"),
// for the given dimension
static int spawnInfoSize (uint8_t dimension) {
  int name_len = strlen(dimensionName(dimension));
  return sizeVarInt(dimension) + sizeVarInt(name_len) + name_len + 8 + 5 +
    sizeVarInt(0) + sizeVarInt(dimensionSeaLevel(dimension));
}
static void writeSpawnInfo (int client_fd, uint8_t dimension) {
  const char *name = dimensionName(dimension);
  int name_len = strlen(name);
  // dimension type id (from server-sent registries, DIM_*)
  writeVarInt(client_fd, dimension);
  // dimension name
  writeVarInt(client_fd, name_len);
  send_all(client_fd, name, name_len);
  // hashed seed
  writeUint64(client_fd, 0x0123456789ABCDEF);
  // gamemode
  writeByte(client_fd, GAMEMODE);
  // previous gamemode
  writeByte(client_fd, 0xFF);
  // is debug
  writeByte(client_fd, 0);
  // is flat
  writeByte(client_fd, 0);
  // has death location
  writeByte(client_fd, 0);
  // portal cooldown
  writeVarInt(client_fd, 0);
  // sea level
  writeVarInt(client_fd, dimensionSeaLevel(dimension));
}

// S->C Login (play)
int sc_loginPlay (int client_fd) {

  // Every dimension the server has, by name
  int names_size = sizeVarInt(DIMENSION_COUNT);
  for (int i = 0; i < DIMENSION_COUNT; i ++) {
    int name_len = strlen(dimensionName(i));
    names_size += sizeVarInt(name_len) + name_len;
  }

  writeVarInt(client_fd, 6 + names_size + sizeVarInt(MAX_PLAYERS) + sizeVarInt(VIEW_DISTANCE) * 2 + 3 + spawnInfoSize(current_dimension) + 1);
  writeByte(client_fd, 0x2B);
  // entity id
  writeUint32(client_fd, client_fd);
  // hardcore
  writeByte(client_fd, false);
  // dimensions
  writeVarInt(client_fd, DIMENSION_COUNT);
  for (int i = 0; i < DIMENSION_COUNT; i ++) {
    const char *name = dimensionName(i);
    int name_len = strlen(name);
    writeVarInt(client_fd, name_len);
    send_all(client_fd, name, name_len);
  }
  // maxplayers
  writeVarInt(client_fd, MAX_PLAYERS);
  // view distance
  writeVarInt(client_fd, VIEW_DISTANCE);
  // sim distance
  writeVarInt(client_fd, VIEW_DISTANCE);
  // reduced debug info
  writeByte(client_fd, 0);
  // respawn screen
  writeByte(client_fd, true);
  // limited crafting
  writeByte(client_fd, false);
  // the dimension everyone is in
  writeSpawnInfo(client_fd, current_dimension);
  // secure chat
  writeByte(client_fd, 0);

  // Vanilla follows Login with the difficulty, otherwise clients show Normal
  sc_changeDifficulty(client_fd, difficulty);

  return 0;

}

// S->C Synchronize Player Position
int sc_synchronizePlayerPosition (int client_fd, double x, double y, double z, float yaw, float pitch) {

  // A teleport: falls are measured from the new spot's block (main.c)
  invalidateFallPeak(client_fd);

  writeVarInt(client_fd, 61 + sizeVarInt(-1));
  writeByte(client_fd, 0x41);

  // Teleport ID
  writeVarInt(client_fd, -1);

  // Position
  writeDouble(client_fd, x);
  writeDouble(client_fd, y);
  writeDouble(client_fd, z);

  // Velocity
  writeDouble(client_fd, 0);
  writeDouble(client_fd, 0);
  writeDouble(client_fd, 0);

  // Angles (Yaw/Pitch)
  writeFloat(client_fd, yaw);
  writeFloat(client_fd, pitch);

  // Flags
  writeUint32(client_fd, 0);

  return 0;

}

// S->C Set Default Spawn Position
int sc_setDefaultSpawnPosition (int client_fd, int64_t x, int64_t y, int64_t z) {

  writeVarInt(client_fd, sizeVarInt(0x5A) + 12);
  writeVarInt(client_fd, 0x5A);

  // Unsigned shifts: shifting a negative int64 left is undefined in C
  writeUint64(client_fd, (((uint64_t)x & 0x3FFFFFF) << 38) | (((uint64_t)z & 0x3FFFFFF) << 12) | ((uint64_t)y & 0xFFF));
  writeFloat(client_fd, 0);

  return 0;
}

// S->C Player Abilities (clientbound)
int sc_playerAbilities (int client_fd, uint8_t flags) {

  writeVarInt(client_fd, 10);
  writeByte(client_fd, 0x39);

  writeByte(client_fd, flags);
  writeFloat(client_fd, 0.05f);
  writeFloat(client_fd, 0.1f);

  return 0;
}

// S->C Update Attributes, for one attribute: sets its base value and
// clears its modifiers
int sc_updateAttribute (int client_fd, int entity_id, int attribute, double base_value) {

  writeVarInt(client_fd, 1 + sizeVarInt(entity_id) + 1 + sizeVarInt(attribute) + 8 + 1);
  writeByte(client_fd, 0x7C);

  writeVarInt(client_fd, entity_id);
  writeVarInt(client_fd, 1); // attribute count
  writeVarInt(client_fd, attribute);
  writeDouble(client_fd, base_value);
  writeVarInt(client_fd, 0); // modifier count

  return 0;
}

// C->S Player Abilities: the client started (0x02) or stopped flying
int cs_playerAbilities (int client_fd) {

  uint8_t flags = readByte(client_fd);

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;
  setPlayerFlying(player, flags & 0x02);

  return 0;
}

// S->C Update Time
int sc_updateTime (int client_fd, uint64_t ticks) {

  writeVarInt(client_fd, 18);
  writeVarInt(client_fd, 0x6A);

  uint64_t world_age = get_program_time() / 50000;
  writeUint64(client_fd, world_age);
  writeUint64(client_fd, ticks);
  writeByte(client_fd, true);

  return 0;
}

// S->C Game Event 13 (Start waiting for level chunks)
int sc_startWaitingForChunks (int client_fd) {
  writeVarInt(client_fd, 6);
  writeByte(client_fd, 0x22);
  writeByte(client_fd, 13);
  writeUint32(client_fd, 0);
  return 0;
}

// S->C Set Center Chunk
int sc_setCenterChunk (int client_fd, int x, int y) {
  writeVarInt(client_fd, 1 + sizeVarInt(x) + sizeVarInt(y));
  writeByte(client_fd, 0x57);
  writeVarInt(client_fd, x);
  writeVarInt(client_fd, y);
  return 0;
}

// S->C Chunk Data and Update Light
// True if this connection comes from Velocity: through the relay tunnel
// (marked with setTrusted), or, without the tunnel, from TRUSTED_PROXY_IP
int isTrustedProxy (int client_fd) {
  if (isTrusted(client_fd)) return 1;
  // Only the WireGuard setup has a trusted peer address. With the tunnel,
  // every relay connection is marked explicitly instead.
  #if defined(TRUSTED_PROXY_IP) && !defined(TUNNEL_HOST)
    struct sockaddr_in peer;
    socklen_t peer_len = sizeof(peer);
    if (getpeername(client_fd, (struct sockaddr *)&peer, &peer_len) == 0 &&
        peer.sin_family == AF_INET &&
        peer.sin_addr.s_addr == inet_addr(TRUSTED_PROXY_IP)) return 1;
  #endif
  return 0;
}

/*
 * Light data for one chunk: 18 sections of full sky light (36 KB of 0xFF),
 * about half of every chunk. On Velocity connections it's sent as a
 * zlib-compressed Update Light packet, which shrinks it to ~250 bytes.
 * This is a tiny deflate encoder that only knows "literal" and "repeat
 * the previous byte", which is all this data needs.
 */
typedef struct {
  uint8_t *out; int pos;
  uint32_t bits; int nbits;
  uint32_t a, b; // Adler-32
  int raw_len;
} Deflater;

static void deflBits (Deflater *d, uint32_t v, int n) {
  d->bits |= v << d->nbits; d->nbits += n;
  while (d->nbits >= 8) { d->out[d->pos ++] = d->bits & 0xFF; d->bits >>= 8; d->nbits -= 8; }
}
// Huffman codes are written most significant bit first
static void deflCode (Deflater *d, uint32_t code, int n) {
  uint32_t r = 0;
  for (int i = 0; i < n; i ++) { r = (r << 1) | (code & 1); code >>= 1; }
  deflBits(d, r, n);
}
// Fixed Huffman table (RFC 1951 3.2.6)
static void deflSymbol (Deflater *d, int c) {
  if (c < 144) deflCode(d, 0x30 + c, 8);
  else if (c < 256) deflCode(d, 0x190 + c - 144, 9);
  else if (c < 280) deflCode(d, c - 256, 7);
  else deflCode(d, 0xC0 + c - 280, 8);
}
static void deflAdler (Deflater *d, uint8_t byte, int count) {
  for (int i = 0; i < count; i ++) { d->a = (d->a + byte) % 65521; d->b = (d->b + d->a) % 65521; }
  d->raw_len += count;
}
static void deflLiteral (Deflater *d, uint8_t byte) {
  deflSymbol(d, byte); deflAdler(d, byte, 1);
}
static void deflLiterals (Deflater *d, const uint8_t *p, int n) {
  for (int i = 0; i < n; i ++) deflLiteral(d, p[i]);
}
// Repeat the previous byte (which must equal `byte`) `count` more times
static void deflRepeat (Deflater *d, uint8_t byte, int count) {
  static const uint16_t base[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
  static const uint8_t extra[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
  while (count > 0) {
    if (count < 3) { deflLiteral(d, byte); count --; continue; }
    int len = count > 258 ? 258 : count;
    if (count - len > 0 && count - len < 3) len = count - 3;
    int code = 28;
    while (base[code] > len) code --;
    deflSymbol(d, 257 + code);
    if (extra[code]) deflBits(d, len - base[code], extra[code]);
    deflCode(d, 0, 5); // distance code 0 = distance 1
    deflAdler(d, byte, len);
    count -= len;
  }
}

static int varIntBytes (uint8_t *buf, uint32_t value) {
  int n = 0;
  while (value & ~0x7Fu) { buf[n ++] = (value & 0x7F) | 0x80; value >>= 7; }
  buf[n ++] = value;
  return n;
}

// S->C Update Light, 18 sections of full sky light above the 8 dark bottom ones
static void sc_updateLight (int client_fd, int _x, int _z) {
  uint8_t head[32]; int h = 0;
  head[h ++] = 0x2A;
  h += varIntBytes(head + h, _x);
  h += varIntBytes(head + h, _z);
  uint64_t sky_mask = 0b11111111111111111100000000, dark_mask = 0b11111111;
  head[h ++] = 1;
  for (int i = 7; i >= 0; i --) head[h ++] = sky_mask >> (i * 8);
  head[h ++] = 0; // block light mask
  head[h ++] = 1;
  for (int i = 7; i >= 0; i --) head[h ++] = dark_mask >> (i * 8);
  head[h ++] = 0; // empty block light mask
  head[h ++] = 18; // sky light array count

  if (!isFramed(client_fd)) {
    // Plain connection (LAN): send it uncompressed
    writeVarInt(client_fd, h + (sizeVarInt(2048) + 2048) * 18 + 1);
    send_all(client_fd, head, h);
    // chunk_section as a byte buffer: 2048 bytes of full light
    memset(chunk_section, 0xFF, 2048);
    for (int i = 0; i < 18; i ++) {
      writeVarInt(client_fd, 2048);
      send_all(client_fd, chunk_section, 2048);
    }
    writeVarInt(client_fd, 0); // no block light arrays
    return;
  }

  Deflater d = { .out = (uint8_t *)chunk_section, .a = 1 };
  d.out[d.pos ++] = 0x78; // zlib header
  d.out[d.pos ++] = 0x01;
  deflBits(&d, 1, 1); // final block
  deflBits(&d, 1, 2); // fixed Huffman codes
  deflLiterals(&d, head, h);
  for (int i = 0; i < 18; i ++) {
    const uint8_t len2048[2] = { 0x80, 0x10 };
    deflLiterals(&d, len2048, 2);
    deflLiteral(&d, 0xFF);
    deflRepeat(&d, 0xFF, 2047);
  }
  deflLiteral(&d, 0); // no block light arrays
  deflSymbol(&d, 256); // end of block
  if (d.nbits) deflBits(&d, 0, 8 - d.nbits);
  uint32_t adler = (d.b << 16) | d.a;
  for (int i = 3; i >= 0; i --) d.out[d.pos ++] = adler >> (i * 8);
  // raw_len is always about 36.9 KB, above the compression threshold
  // (32768): Velocity rejects compressed packets smaller than that
  sendCompressedPacket(client_fd, d.out, d.pos, d.raw_len);
}

// Whether any block change falls in the 16x16x16 section at x0, cy, z0
static int sectionHasBlockChanges (int x0, int cy, int z0) {
  uint64_t section = blockSectionBit(x0, cy, z0);
  for (int p = 0; p < blockPagesUsed(); p ++) {
    if (!(block_page_sections[p] & section)) continue;
    const BlockChange *page = block_pages[p];
    int n = blockPageLength(p);
    // Skip chest contents: the 14 entries after a chest hold its items
    for (int j = 0; j < n; j += blockRecordLength(page[j].block)) {
      const BlockChange *b = &page[j];
      if (b->block == B_NONE) continue;
      if (b->x >= x0 && b->x < x0 + 16 &&
          b->y >= cy && b->y < cy + 16 &&
          b->z >= z0 && b->z < z0 + 16) return 1;
    }
  }
  return 0;
}

// Sending block updates changes light prediciton on the client.
// Light-emitting blocks are omitted from chunk data so that they can
// be overlayed here. This seems to be cheaper than sending actual
// block light data.
static void sendBlockUpdateOverlay (int client_fd, int x, int z) {
  for (int p = 0; p < blockPagesUsed(); p ++) {
    const BlockChange *page = block_pages[p];
    int n = blockPageLength(p);
    // A chest's 14 entries of item data follow it, not blocks
    for (int j = 0; j < n; j += blockRecordLength(page[j].block)) {
      const BlockChange *change = &page[j];
      // Chests are left out of chunk data too (applyBlockChanges)
      #ifdef ALLOW_CHESTS
      if (change->block != B_chest)
      #endif
      if (!isTorchBlock(change->block) && change->block != B_end_portal) continue;
      if (change->x < x || change->x >= x + 16) continue;
      if (change->z < z || change->z >= z + 16) continue;
      #ifdef ALLOW_CHESTS
      // An opened natural chest is the terrain's chest: sendNaturalChests
      // has it (the VM proxy may not have its record, and must match)
      if (change->block == B_chest && current_dimension != DIM_the_end &&
          getTerrainBlock(change->x, change->y, change->z) == B_chest) continue;
      #endif
      // The client only draws an end portal (a block entity) when a block
      // update creates it, not from chunk data: send it as air first
      if (change->block == B_end_portal) sc_blockUpdate(client_fd, change->x, change->y, change->z, B_air);
      sc_blockUpdate(client_fd, change->x, change->y, change->z, change->block);
    }
  }
}

// A section's local palette: block IDs below PAL_DIRECT have a direct
// table (1 if used, then their palette index); the rarer higher ones
// (structure blocks) a sorted list, after the low ones in the palette.
// A full B_COUNT-byte table would no longer fit the task's stack.
#define PAL_DIRECT 384
#define PAL_HIGH 64
typedef struct {
  uint8_t lo[PAL_DIRECT];
  block_t hi[PAL_HIGH];
  uint8_t nhi, hibase;
} SectionPalette;

static inline uint8_t palLookup (const SectionPalette *p, block_t b) {
  if (b < PAL_DIRECT) return p->lo[b];
  int a = 0, z = p->nhi - 1;
  while (a < z) {
    int m = (a + z) >> 1;
    if (p->hi[m] < b) a = m + 1; else z = m;
  }
  return (uint8_t)(p->hibase + a);
}

// Packs the blocks in chunk_section, in place, as `bits`-bit palette
// indexes: entries never span two longs, the first one sits in the lowest
// bits and longs are big-endian. Only for 4 to 8 bits: then each long only
// covers bytes of entries that have already been read (block IDs are 2
// bytes, so long k overwrites entries 4k to 4k + 3, and at least 8 entries
// go in each long).
static void packSection (const SectionPalette *pal, int bits) {
  const block_t *in = chunk_section;
  uint8_t *s = (uint8_t *)chunk_section;
  if (bits == 8) { // same order as chunk_section itself
    for (int i = 0; i < 4096; i ++) s[i] = palLookup(pal, in[i]);
    return;
  }
  if (bits == 4) {
    // Every 16 entries (two reversed runs of 8) become one long: entry
    // pairs become nibble pairs, and the two halves swap places
    for (int i = 0; i < 4096; i += 16) {
      uint8_t word[8];
      for (int q = 0; q < 8; q ++) word[q ^ 4] = palLookup(pal, in[i + 2 * q]) << 4 | palLookup(pal, in[i + 2 * q + 1]);
      memcpy(s + i / 2, word, 8);
    }
    return;
  }
  int per_long = 64 / bits;
  for (int e = 0, k = 0; e < 4096; k ++) {
    uint64_t word = 0;
    for (int slot = 0; slot < per_long && e < 4096; slot ++, e ++) {
      word |= (uint64_t)palLookup(pal, in[(e & ~7) | (7 - (e & 7))]) << (slot * bits);
    }
    for (int j = 0; j < 8; j ++) s[k * 8 + j] = word >> (56 - 8 * j);
  }
}

// Bits per entry of the client's global block state palette (1.21.8 has
// fewer than 32768 states)
#define DIRECT_BLOCK_BITS 15

/*
 * Block count and block data of the section in chunk_section, with a
 * palette of only the blocks it uses: one block type is sent as a single
 * value, up to 16 types take 4 bits per block (2 KB, instead of 4 KB plus
 * the 506-byte global palette), more take 5 to 8 bits. Returns the size in
 * bytes; sends it too if `send` is set (chunk_section is packed in the
 * process). Chunk packets start with their length, so callers build each
 * section twice: once to measure it, once to send it.
 * Over 256 types (only possible since block IDs have 16 bits, and only
 * if someone builds nearly every block in one section) don't fit a local
 * palette: those go out as global block states.
 * Not inlined, so its B_COUNT-byte table isn't on the stack while the
 * terrain generators run.
 */
static __attribute__((noinline)) int writeSectionBlocks (int client_fd, int send) {
  SectionPalette pal;
  memset(pal.lo, 0, sizeof(pal.lo));
  pal.nhi = 0;
  int overflow = 0;
  for (int i = 0; i < 4096; i ++) {
    block_t b = chunk_section[i];
    if (b < PAL_DIRECT) { pal.lo[b] = 1; continue; }
    // Insert into the sorted list of high IDs
    int a = 0, z = pal.nhi;
    while (a < z) {
      int m = (a + z) >> 1;
      if (pal.hi[m] < b) a = m + 1; else z = m;
    }
    if (a < pal.nhi && pal.hi[a] == b) continue;
    if (pal.nhi == PAL_HIGH) { overflow = 1; continue; }
    memmove(&pal.hi[a + 1], &pal.hi[a], (pal.nhi - a) * sizeof(block_t));
    pal.hi[a] = b;
    pal.nhi ++;
  }
  int count = 0, palette_bytes = 0;
  for (int b = 0; b < PAL_DIRECT; b ++) {
    if (!pal.lo[b]) continue;
    count ++;
    palette_bytes += sizeVarInt(block_palette[b]);
  }
  for (int k = 0; k < pal.nhi; k ++) palette_bytes += sizeVarInt(block_palette[pal.hi[k]]);
  count += pal.nhi;
  if (overflow) count = 257;
  if (count == 1) {
    block_t block = chunk_section[0];
    if (send) {
      writeUint16(client_fd, block == B_air ? 0 : 4096);
      writeByte(client_fd, 0); // single value
      writeVarInt(client_fd, block_palette[block]);
    }
    return 3 + palette_bytes;
  }
  if (count > 256) {
    // Direct: 4 global states per long, no palette
    int data_bytes = 4096 / (64 / DIRECT_BLOCK_BITS) * 8;
    if (!send) return 3 + data_bytes;
    int air = 0;
    for (int i = 0; i < 4096; i ++) air += chunk_section[i] == B_air;
    writeUint16(client_fd, 4096 - air);
    writeByte(client_fd, DIRECT_BLOCK_BITS);
    for (int e = 0; e < 4096; ) {
      uint64_t word = 0;
      for (int slot = 0; slot < 64 / DIRECT_BLOCK_BITS && e < 4096; slot ++, e ++) {
        word |= (uint64_t)block_palette[chunk_section[(e & ~7) | (7 - (e & 7))]] << (slot * DIRECT_BLOCK_BITS);
      }
      writeUint64(client_fd, word);
    }
    return 3 + data_bytes;
  }
  // The client reads 1 to 3 bits as 4
  int bits = 4;
  while ((1 << bits) < count) bits ++;
  int per_long = 64 / bits;
  int data_bytes = (4096 + per_long - 1) / per_long * 8;
  int size = 3 + sizeVarInt(count) + palette_bytes + data_bytes;
  if (!send) return size;

  int air = 0;
  for (int i = 0; i < 4096; i ++) air += chunk_section[i] == B_air;
  writeUint16(client_fd, 4096 - air); // non-air blocks
  writeByte(client_fd, bits);
  writeVarInt(client_fd, count);
  // The palette in block ID order (each marker is tested before it's replaced)
  int n = 0;
  for (int b = 0; b < PAL_DIRECT; b ++) {
    if (!pal.lo[b]) continue;
    pal.lo[b] = n ++;
    writeVarInt(client_fd, block_palette[b]);
  }
  pal.hibase = n;
  for (int k = 0; k < pal.nhi; k ++) writeVarInt(client_fd, block_palette[pal.hi[k]]);
  packSection(&pal, bits);
  send_all(client_fd, chunk_section, data_bytes);
  return size;
}

/*
 * Chunk Data for the Nether and the End: 16 sections, Y 0 to 255. Neither
 * has sky light, so there's no Update Light packet and the chunk's own
 * light data is empty (block light from lava or glowstone isn't sent).
 * Sections with no terrain and no block changes go out as plain air.
 */
static void sendNaturalChests (int client_fd, int x, int z);

static int sc_chunkDataOtherDimension (int client_fd, int _x, int _z) {

  int x = _x * 16, z = _z * 16;
  uint16_t air = getDimensionAirSections(x, z);
  // Biome for the sections that are all air
  uint8_t biome = getDimensionBiome(x, z);

  // Sections with blocks in them are built once here, just to measure them
  uint16_t built = 0;
  int chunk_data_size = 0;
  for (int i = 0; i < 16; i ++) {
    if ((air & (1u << i)) && !sectionHasBlockChanges(x, i * 16, z)) {
      chunk_data_size += 6;
      continue;
    }
    built |= 1u << i;
    buildDimensionSection(x, i * 16, z);
    chunk_data_size += writeSectionBlocks(client_fd, false) + 2; // + biome
    task_yield();
  }
  const int light_data_size = 6; // no light arrays at all

  writeVarInt(client_fd, 11 + sizeVarInt(chunk_data_size) + chunk_data_size + light_data_size);
  writeByte(client_fd, 0x27);

  writeUint32(client_fd, _x);
  writeUint32(client_fd, _z);

  writeVarInt(client_fd, 0); // omit heightmaps

  writeVarInt(client_fd, chunk_data_size);

  for (int i = 0; i < 16; i ++) {
    if (!(built & (1u << i))) {
      writeUint16(client_fd, 0); // no non-air blocks
      writeByte(client_fd, 0); // single-value palette
      writeVarInt(client_fd, 0); // air
      writeByte(client_fd, 0); // biome bits
      writeByte(client_fd, biome); // biome palette
      continue;
    }
    uint8_t section_biome = buildDimensionSection(x, i * 16, z);
    writeSectionBlocks(client_fd, true);
    // biome data
    writeByte(client_fd, 0); // bits per entry
    writeByte(client_fd, section_biome); // biome palette
    // yield to idle task
    task_yield();
  }

  writeVarInt(client_fd, 0); // omit block entities

  writeVarInt(client_fd, 0); // sky light mask
  writeVarInt(client_fd, 0); // block light mask
  writeVarInt(client_fd, 0); // empty sky light mask
  writeVarInt(client_fd, 0); // empty block light mask
  writeVarInt(client_fd, 0); // sky light arrays
  writeVarInt(client_fd, 0); // block light arrays

  sendBlockUpdateOverlay(client_fd, x, z);
  sendNaturalChests(client_fd, x, z); // Bastion chests (only the Nether has any)
  endFightChunkSent(client_fd, _x, _z); // Exit portal block entities (src/endfight.c)

  return 0;

}

// Chests of natural structures (worldstruct.c) in the 16x16 column at x, z:
// the client only draws a chest (a block entity) when a block update
// creates it, so each is sent as air, then as a chest
static __attribute__((noinline)) void sendNaturalChests (int client_fd, int x, int z) {
  int32_t xs[8], zs[8];
  int16_t ys[8];
  int n = structChests(x, z, xs, ys, zs, 8);
  for (int i = 0; i < n; i ++) {
    if (ys[i] < 0 || ys[i] > 255 || getBlockAt(xs[i], ys[i], zs[i]) != B_chest) continue;
    sc_blockUpdate(client_fd, xs[i], ys[i], zs[i], B_air);
    sc_blockUpdate(client_fd, xs[i], ys[i], zs[i], B_chest);
  }
  // Dungeon spawners: the block update makes the spawner's block entity,
  // then its data shows the mob spinning inside
  if (current_dimension != DIM_overworld) return;
  uint8_t mobs[4];
  n = dungeonSpawners(x, z, xs, ys, zs, mobs, 4);
  for (int i = 0; i < n; i ++) {
    if (ys[i] < 0 || ys[i] > 255 || getBlockAt(xs[i], ys[i], zs[i]) != B_spawner) continue;
    sc_blockUpdate(client_fd, xs[i], ys[i], zs[i], B_air);
    sc_blockUpdate(client_fd, xs[i], ys[i], zs[i], B_spawner);
    sc_spawnerMob(client_fd, xs[i], ys[i], zs[i], mobs[i]);
  }
}

// S->C Block Entity Data for a monster spawner: {SpawnData: {entity: {id: ...}}}
int sc_spawnerMob (int client_fd, int x, int y, int z, uint8_t mob) {
  static const char *const names[3] = { "minecraft:skeleton", "minecraft:zombie", "minecraft:spider" };
  const char *id = names[mob < 3 ? mob : 1];
  int len = (int)strlen(id);
  uint8_t b[64];
  int n = 0;
  b[n ++] = 10;                                           // root compound (no name)
  b[n ++] = 10; b[n ++] = 0; b[n ++] = 9; memcpy(b + n, "SpawnData", 9); n += 9;
  b[n ++] = 10; b[n ++] = 0; b[n ++] = 6; memcpy(b + n, "entity", 6); n += 6;
  b[n ++] = 8; b[n ++] = 0; b[n ++] = 2; b[n ++] = 'i'; b[n ++] = 'd';
  b[n ++] = 0; b[n ++] = (uint8_t)len; memcpy(b + n, id, len); n += len;
  b[n ++] = 0; b[n ++] = 0; b[n ++] = 0;                  // ends of entity, SpawnData, root
  writeVarInt(client_fd, 1 + 8 + 1 + n);
  writeByte(client_fd, 0x06);
  writeUint64(client_fd, (((uint64_t)x & 0x3FFFFFF) << 38) | (((uint64_t)z & 0x3FFFFFF) << 12) | ((uint64_t)y & 0xFFF));
  writeVarInt(client_fd, 9); // block_entity_type: mob_spawner
  send_all(client_fd, b, n);
  return 0;
}


/*
 * The Overworld biomes of the chunk column last prepared, as a section's
 * biome container (all of the column's sections share it): one biome per
 * 4x4 column cell, as a single value, a palette of up to 8 biomes with 1
 * to 3 bits per cell, or direct biome IDs. Returns its size in bytes;
 * sends it too if `send` is set.
 */
static __attribute__((noinline)) int writeOverworldBiomes (int client_fd, int send) {
  uint8_t cell[16], pal[16];
  int n = 0;
  for (int k = 0; k < 16; k ++) {
    uint8_t b = getPreparedCellBiome(k & 3, k >> 2);
    int i = 0;
    while (i < n && pal[i] != b) i ++;
    if (i == n) pal[n ++] = b;
    cell[k] = i;
  }
  if (n == 1) {
    if (send) {
      writeByte(client_fd, 0); // single value
      writeVarInt(client_fd, pal[0]);
    }
    return 1 + sizeVarInt(pal[0]);
  }
  int direct = n > 8, bits;
  if (direct) for (bits = 4; (1 << bits) < W_COUNT; bits ++);
  else bits = n <= 2 ? 1 : n <= 4 ? 2 : 3;
  int per_long = 64 / bits, longs = (64 + per_long - 1) / per_long;
  int size = 1 + longs * 8;
  if (!direct) {
    size += sizeVarInt(n);
    for (int i = 0; i < n; i ++) size += sizeVarInt(pal[i]);
  }
  if (!send) return size;
  writeByte(client_fd, bits);
  if (!direct) {
    writeVarInt(client_fd, n);
    for (int i = 0; i < n; i ++) writeVarInt(client_fd, pal[i]);
  }
  // 4x4x4 cells, X fastest, then Z, then Y (the same at every Y)
  for (int l = 0, e = 0; l < longs; l ++) {
    uint64_t word = 0;
    for (int slot = 0; slot < per_long && e < 64; slot ++, e ++) {
      int k = e & 15;
      word |= (uint64_t)(direct ? pal[cell[k]] : cell[k]) << (slot * bits);
    }
    writeUint64(client_fd, word);
  }
  return size;
}

int sc_chunkDataAndUpdateLight (int client_fd, int _x, int _z) {

  // The Nether and the End are 16 sections tall and have no sky light
  if (current_dimension != DIM_overworld) return sc_chunkDataOtherDimension(client_fd, _x, _z);

  // Find which of the 20 terrain sections are pure air (entirely above the
  // ground + trees, with no player changes). Those are sent as a tiny
  // 6-byte "all air" section instead of block data.
  int x0 = _x * 16, z0 = _z * 16;
  // Same column data buildChunkSection uses, so both agree on what's air
  int max_height = prepareChunkColumn(x0, z0);
  int biome_size = writeOverworldBiomes(client_fd, false);
  uint32_t air_sections = 0;
  for (int i = 0; i < 20; i ++) {
    int cy = i * 16;
    if (cy <= max_height + 8) continue;
    if (!sectionHasBlockChanges(x0, cy, z0)) air_sections |= 1u << i;
  }

  // 4 bedrock sections below Y 0, then 20 up to Y 320, where the ones with
  // blocks are built once here, just to measure them
  int chunk_data_size = 6 * 4;
  for (int i = 0; i < 20; i ++) {
    if (air_sections & (1u << i)) {
      chunk_data_size += 4 + biome_size;
      continue;
    }
    buildChunkSection(x0, i * 16, z0);
    chunk_data_size += writeSectionBlocks(client_fd, false) + biome_size;
    task_yield();
  }
  // Light goes in its own Update Light packet, see sc_updateLight
  const int light_data_size = 6;

  writeVarInt(client_fd, 11 + sizeVarInt(chunk_data_size) + chunk_data_size + light_data_size);
  writeByte(client_fd, 0x27);

  writeUint32(client_fd, _x);
  writeUint32(client_fd, _z);

  writeVarInt(client_fd, 0); // omit heightmaps

  writeVarInt(client_fd, chunk_data_size);

  int x = _x * 16, z = _z * 16, y;

  // send 4 chunk sections (up to Y=0) with no blocks
  for (int i = 0; i < 4; i ++) {
    writeUint16(client_fd, 4096); // block count
    writeByte(client_fd, 0); // block bits
    writeVarInt(client_fd, 85); // block palette (bedrock)
    writeByte(client_fd, 0); // biome bits
    writeByte(client_fd, 0); // biome palette
  }
  // yield to idle task
  task_yield();

  // send chunk sections
  for (int i = 0; i < 20; i ++) {
    y = i * 16;
    if (air_sections & (1u << i)) {
      writeUint16(client_fd, 0); // no non-air blocks
      writeByte(client_fd, 0); // single-value palette
      writeVarInt(client_fd, 0); // air
      writeOverworldBiomes(client_fd, true);
      continue;
    }
    buildChunkSection(x, y, z);
    writeSectionBlocks(client_fd, true);
    writeOverworldBiomes(client_fd, true);
    // yield to idle task
    task_yield();
  }
  // That's the Overworld's 24 sections; the client reads no more

  writeVarInt(client_fd, 0); // omit block entities

  // Light is sent right after, in its own (compressible) Update Light packet
  writeVarInt(client_fd, 0); // sky light mask
  writeVarInt(client_fd, 0); // block light mask
  writeVarInt(client_fd, 0); // empty sky light mask
  writeVarInt(client_fd, 0); // empty block light mask
  writeVarInt(client_fd, 0); // sky light arrays
  // don't send block light
  writeVarInt(client_fd, 0);

  sc_updateLight(client_fd, _x, _z);

  sendBlockUpdateOverlay(client_fd, x, z);
  sendNaturalChests(client_fd, x, z);

  return 0;

}

// S->C Clientbound Keep Alive (play)
int sc_keepAlive (int client_fd) {

  writeVarInt(client_fd, 9);
  writeByte(client_fd, 0x26);

  writeUint64(client_fd, 0);

  return 0;
}

// S->C Set Container Slot, with the window's state id: a click's replies
// carry the id the click came with (see cs_clickContainer)
static void setContainerSlotState (int client_fd, int window_id, int state_id, uint16_t slot, uint8_t count, uint16_t item) {

  writeVarInt(client_fd,
    1 +
    sizeVarInt(window_id) +
    sizeVarInt(state_id) + 2 +
    sizeVarInt(count) +
    (count > 0 ? sizeItemWire(item) : 0)
  );
  writeByte(client_fd, 0x14);

  writeVarInt(client_fd, window_id);
  writeVarInt(client_fd, state_id);
  writeUint16(client_fd, slot);

  writeVarInt(client_fd, count);
  if (count > 0) writeItemWire(client_fd, item);

}

// S->C Set Container Slot
int sc_setContainerSlot (int client_fd, int window_id, uint16_t slot, uint8_t count, uint16_t item) {
  setContainerSlotState(client_fd, window_id, 0, slot, count, item);
  return 0;
}

/*
 * Two chests side by side look like a double chest (vanilla pairs them
 * when the second one is placed): every chest here faces north, so the
 * left half has its partner to the east. Along a row of chests, they pair
 * up from the west end. Only the look: each half keeps its own 27 slots.
 */
block_t chestLook (int x, int y, int z) {
  int west = 0;
  while (west < 16 && getBlockAt(x - 1 - west, y, z) == B_chest) west ++;
  if (west & 1) return B_chest_right;
  return getBlockAt(x + 1, y, z) == B_chest ? B_chest_left : B_chest;
}

// S->C Block Update
int sc_blockUpdate (int client_fd, int64_t x, int64_t y, int64_t z, block_t block) {
  if (block == B_chest && y >= 0 && y <= 255) block = chestLook(x, y, z);
  writeVarInt(client_fd, 9 + sizeVarInt(block_palette[block]));
  writeByte(client_fd, 0x08);
  // Unsigned shifts: shifting a negative int64 left is undefined in C
  writeUint64(client_fd, (((uint64_t)x & 0x3FFFFFF) << 38) | (((uint64_t)z & 0x3FFFFFF) << 12) | ((uint64_t)y & 0xFFF));
  writeVarInt(client_fd, block_palette[block]);
  return 0;
}

// S->C Acknowledge Block Change
int sc_acknowledgeBlockChange (int client_fd, int sequence) {
  writeVarInt(client_fd, 1 + sizeVarInt(sequence));
  writeByte(client_fd, 0x04);
  writeVarInt(client_fd, sequence);
  return 0;
}

// C->S Player Action
int cs_playerAction (int client_fd) {

  uint8_t action = readByte(client_fd);

  int64_t pos = readInt64(client_fd);
  int x = pos >> 38;
  // Shift left unsigned (undefined for negative signed values), then
  // back arithmetically to sign-extend
  int y = (int64_t)((uint64_t)pos << 52) >> 52;
  int z = (int64_t)((uint64_t)pos << 26) >> 38;

  readByte(client_fd); // ignore face

  int sequence = readVarInt(client_fd);
  sc_acknowledgeBlockChange(client_fd, sequence);

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;
  // Block positions are shorts: one further out would wrap to another place
  if (x < -32768 || x > 32767 || z < -32768 || z > 32767) return 1;

  handlePlayerAction(player, action, x, y, z);

  return 0;

}

// S->C Open Screen
int sc_openScreen (int client_fd, uint8_t window, const char *title, uint16_t length) {

  writeVarInt(client_fd, 1 + 2 * sizeVarInt(window) + 1 + 2 + length);
  writeByte(client_fd, 0x34);

  writeVarInt(client_fd, window);
  writeVarInt(client_fd, window);

  writeByte(client_fd, 8); // string nbt tag
  writeUint16(client_fd, length); // string length
  send_all(client_fd, title, length);

  return 0;
}

// C->S Use Item
int cs_useItem (int client_fd) {

  uint8_t hand = readVarInt(client_fd); // 0: main hand, 1: off hand
  int sequence = readVarInt(client_fd);
  float yaw = readFloat(client_fd);
  float pitch = readFloat(client_fd);

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) {
    sc_acknowledgeBlockChange(client_fd, sequence);
    return 1;
  }

  // The packet carries the player's rotation, which shields need. The
  // client's yaw isn't wrapped, so bring it into -180..180 first.
  if (!(yaw > -1.0e9f && yaw < 1.0e9f)) yaw = 0; // NaN fails both
  else if (yaw > 360.0f || yaw < -360.0f) yaw = fmodf(yaw, 360.0f);
  if (!(pitch >= -90.0f && pitch <= 90.0f)) pitch = 0;
  int yaw_deg = (int)yaw % 360;
  if (yaw_deg >= 180) yaw_deg -= 360;
  if (yaw_deg < -180) yaw_deg += 360;
  player->yaw = yaw_deg * 127 / 180;
  player->pitch = pitch / 90.0f * 127.0f;

  // Raising a shield, in either hand
  if (startBlocking(player, hand)) {}
  // Buckets aim with the exact rotation from the packet (portal.c, main
  // hand only)
  else if (hand == 0 && useBucket(player, yaw, pitch, sequence)) {}
  // Bows draw, snowballs, eggs and ender pearls fly (throwables.c)
  else if (useThrowable(player, hand, yaw, pitch)) {}
  // Everything else (food, armor) from the hand it was used with
  else handlePlayerUseItem(player, hand == 1, 0, 0, 0, 255);

  // Acknowledge after any block changes: the client then takes them over
  // its own prediction, instead of undoing that first
  sc_acknowledgeBlockChange(client_fd, sequence);

  return 0;
}

// C->S Use Item On
int cs_useItemOn (int client_fd) {

  uint8_t hand = readByte(client_fd);

  int64_t pos = readInt64(client_fd);
  int x = pos >> 38;
  int y = (int64_t)((uint64_t)pos << 52) >> 52;
  int z = (int64_t)((uint64_t)pos << 26) >> 38;

  uint8_t face = readByte(client_fd);

  // Where on that face the crosshair is (0 to 1), for aiming buckets
  float cursor_x = readFloat(client_fd);
  float cursor_y = readFloat(client_fd);
  float cursor_z = readFloat(client_fd);

  // ignore "inside block" and "world border hit"
  readByte(client_fd);
  readByte(client_fd);

  int sequence = readVarInt(client_fd);

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) {
    sc_acknowledgeBlockChange(client_fd, sequence);
    return 1;
  }

  // Block positions are shorts: one further out would wrap to another place
  if (x < -32768 || x > 32767 || z < -32768 || z > 32767) {
    sc_acknowledgeBlockChange(client_fd, sequence);
    return 1;
  }

  // A bucket's Use Item follows this one (portal.c)
  noteUseItemOn(player, x, y, z, face, cursor_x, cursor_y, cursor_z, sequence);
  // With the hand it was used with: the client tries the off hand when the
  // main hand does nothing (a torch in the off hand, a tool in the main)
  handlePlayerUseItem(player, hand == 1, x, y, z, face);

  // Acknowledge after the block changes (see cs_useItem)
  sc_acknowledgeBlockChange(client_fd, sequence);

  return 0;
}

// Where the item of a container slot (client numbering) is kept: an
// inventory slot, a crafting grid or furnace slot (craft_items), or a slot
// of the open chest (3 bytes in block_changes, see handlePlayerUseItem).
// Points `item` at the item ID (2 bytes, maybe unaligned) and `count` at
// the count. Returns 0 for slots the server doesn't keep, like the crafting
// result, and for anything out of range.
static uint8_t findContainerSlot (PlayerData *player, int window_id, int client_slot, uint8_t **item, uint8_t **count) {

  if (client_slot < 0 || client_slot > 255) return false;
  uint8_t slot = clientSlotToServerSlot(window_id, client_slot);

  if (slot <= 40) {
    *item = (uint8_t *)&player->inventory_items[slot];
    *count = &player->inventory_count[slot];
    return true;
  }
  if (slot == 255) return false;

  #ifdef ALLOW_CHESTS
  if (window_id == 2) {
    // No chest open (anymore): a dimension switch or the chest breaking
    // closes it, and a click may still have been on its way
    if (!(player->flags & 0x80)) return false;
    uint8_t *storage_ptr;
    memcpy(&storage_ptr, player->craft_items, sizeof(storage_ptr));
    *item = chestSlot(storage_ptr, slot - 41);
    *count = chestSlot(storage_ptr, slot - 41) + 2;
    return true;
  }
  #endif

  // The crafting grid or furnace (41-49), unless craft_items holds a chest
  // pointer
  if (slot > 49 || (player->flags & 0x80)) return false;
  *item = (uint8_t *)&player->craft_items[slot - 41];
  *count = &player->craft_count[slot - 41];
  return true;
}

// Shift-clicking a crafting result crafts again and again, like vanilla,
// until the grid stops making `item` or the inventory has no room for
// another `count`. The client only predicts the first craft (it has no
// recipes), which the click's changes already applied. Nothing is sent
// here: the caller sends the whole window in one packet
// (setCraftWindowContent). Returns whether it crafted anything.
static uint8_t repeatShiftCraft (PlayerData *player, uint16_t item, uint8_t count) {
  uint8_t max = getItemStackSize(item), crafted = 0;
  for (int n = 0; n < 64; n ++) {
    uint8_t c;
    uint16_t it;
    getCraftingOutput(player, &c, &it);
    if (it != item || c != count || c == 0) break;
    // Room the way givePlayerItem fills: stacks of it (off hand too), then
    // empty slots of the hotbar and main inventory
    int room = 0;
    for (int i = 0; i <= 40; i ++) {
      if (i > 35 && i < 40) continue;
      if (player->inventory_items[i] == 0 || player->inventory_count[i] == 0) { if (i < 36) room += max; }
      else if (player->inventory_items[i] == item && player->inventory_count[i] < max) room += max - player->inventory_count[i];
    }
    if (room < count) break;
    for (int i = 0; i < 9; i ++) {
      if (player->craft_items[i] == 0 || player->craft_count[i] == 0) continue;
      if (-- player->craft_count[i] == 0) player->craft_items[i] = 0;
    }
    givePlayerItemEx(player, item, count, 1);
    crafted = 1;
  }
  return crafted;
}

// One slot of a Set Container Content: count, then the item and its
// components (src/potions.c)
static int sizeWindowSlot (uint8_t count, uint16_t item) {
  return count ? sizeVarInt(count) + sizeItemWire(item) : 1;
}

// Client slot `s` of the inventory (0) or crafting table (12) window, both
// 46 slots; slot 0 is the result, passed in
static void craftWindowSlot (PlayerData *player, int window_id, int s, uint8_t res_count, uint16_t res_item, uint8_t *count, uint16_t *item) {
  uint8_t *p_item, *p_count;
  *count = 0; *item = 0;
  if (s == 0) { if (res_item) { *count = res_count; *item = res_item; } return; }
  if (!findContainerSlot(player, window_id, s, &p_item, &p_count)) return;
  memcpy(item, p_item, 2);
  *count = *item ? *p_count : 0;
  if (*count == 0) *item = 0;
}

// S->C Set Container Content: every slot of the inventory (0) or crafting
// table (12) window and the cursor in one packet, like vanilla's full sync,
// instead of a Set Container Slot per changed slot. Built in two passes
// (size, then bytes), so it needs no buffer.
static void setCraftWindowContent (PlayerData *player, int window_id, int state_id, uint16_t cursor_item, uint8_t cursor_count) {
  int fd = player->client_fd;
  uint8_t res_count, count;
  uint16_t res_item, item;
  getCraftingOutput(player, &res_count, &res_item);
  int len = 1 + sizeVarInt(window_id) + sizeVarInt(state_id) + 1 + sizeWindowSlot(cursor_count, cursor_item);
  for (int s = 0; s < 46; s ++) {
    craftWindowSlot(player, window_id, s, res_count, res_item, &count, &item);
    len += sizeWindowSlot(count, item);
  }
  writeVarInt(fd, len);
  writeByte(fd, 0x12);
  writeVarInt(fd, window_id);
  writeVarInt(fd, state_id);
  writeVarInt(fd, 46); // slot count
  for (int s = 0; s < 46; s ++) {
    craftWindowSlot(player, window_id, s, res_count, res_item, &count, &item);
    writeVarInt(fd, count);
    if (count) writeItemWire(fd, item);
  }
  writeVarInt(fd, cursor_count);
  if (cursor_count) writeItemWire(fd, cursor_item);
}

// The components of a Hashed Stack (Click Container): the added ones as
// (VarInt type, Int CRC32C hash), then the removed ones as VarInt types.
// Ignored: potions and books are matched up by variantPoolTake instead.
// A count past the packet's end reads zeros (recv_limit) and stops there,
// so the stream stays in step without dropping the client.
static void skipHashedComponents (int client_fd) {
  int added = readVarInt(client_fd);
  for (int k = 0; k < added && recv_count != -1 && !recv_overread; k ++) {
    readVarInt(client_fd);
    readUint32(client_fd);
  }
  int removed = readVarInt(client_fd);
  for (int k = 0; k < removed && recv_count != -1 && !recv_overread; k ++) readVarInt(client_fd);
}

// C->S Click Container
int cs_clickContainer (int client_fd) {

  int window_id = readVarInt(client_fd);

  // The client's state id for the window: echoed in this click's replies,
  // so the client's own count stays as it is (the server never resyncs
  // on it, so it needs no copy of its own)
  int state_id = readVarInt(client_fd);

  int16_t clicked_slot = readInt16(client_fd);
  uint8_t button = readByte(client_fd);
  uint8_t mode = readVarInt(client_fd);

  int changes_count = readVarInt(client_fd);
  // Vanilla allows at most 128. A bad count on a closed connection would
  // loop on (reads return at once); what's left is skipped by length.
  if (changes_count < 0 || changes_count > 128) return 1;

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;

  uint8_t apply_changes = true, craft = false;
  // What a drop outside the window gave back, and how much didn't fit
  uint16_t dropped = 0;
  uint8_t dropped_left = 0;
  if (mode == 4 && clicked_slot != -999) {
    // Q over a slot drops one item, Ctrl+Q the stack, like vanilla: from
    // the player's own inventory or an open chest. Crafting and furnace
    // slots are re-synced instead (and the others the client changed,
    // below).
    uint8_t *p_item, *p_count;
    uint8_t server_slot = (clicked_slot >= 0 && clicked_slot <= 255) ? clientSlotToServerSlot(window_id, clicked_slot) : 255;
    if (findContainerSlot(player, window_id, clicked_slot, &p_item, &p_count)) {
      uint16_t item;
      memcpy(&item, p_item, 2);
      uint8_t in_chest = window_id == 2 && server_slot > 40;
      if ((server_slot <= 40 || in_chest) && *p_count && item) {
        uint8_t n = button == 1 ? *p_count : 1;
        dropItemFromPlayer(player, item, n);
        *p_count -= n;
        if (*p_count == 0) { item = 0; memcpy(p_item, &item, 2); }
      }
      #ifdef ALLOW_CHESTS
      if (in_chest) {
        // Everyone looking into the chest sees it (this player too), and
        // it's saved
        uint8_t *chest;
        memcpy(&chest, player->craft_items, sizeof(chest));
        broadcastChestUpdate(client_fd, chest, item, *p_count, server_slot - 41);
      } else
      #endif
      sc_setContainerSlot(client_fd, window_id, clicked_slot, *p_count, item);
    } else craft = true; // the crafting result, sent below
    apply_changes = false;
  } else if (mode == 0 && clicked_slot == -999) {
    // Clicking outside the window throws the cursor item (left: all of
    // it, right: one). flagval_16 and flagval_8 hold the cursor item
    // unless a timer uses them.
    if (!(player->flags & (0x01 | 0x10 | 0x20)) && player->flagval_8) {
      dropItemFromPlayer(player, player->flagval_16, button == 0 ? player->flagval_8 : 1);
    }
    apply_changes = false;
  }

  // A shift-click on the crafting result: what the grid makes before the
  // client's changes take one craft's worth out of it
  uint8_t shift_count = 0;
  uint16_t shift_item = 0;
  if (apply_changes && mode == 1 && clicked_slot == 0 && (window_id == 0 || window_id == 12)) {
    getCraftingOutput(player, &shift_count, &shift_item);
  }

  // The result slot of a villager's trading screen: the server makes the
  // trade with its own items (pick up or shift-click) and sends the client
  // what came of it; whatever the client predicted isn't applied
  uint8_t merchant_take = window_id == WINDOW_MERCHANT && clicked_slot == 2 && isTrading(player);
  if (merchant_take) {
    villagerTakeResult(player, mode);
    apply_changes = false;
  }

  #ifdef ALLOW_CHESTS
  // See the handlePlayerUseItem function for more info on this hack
  uint8_t *storage_ptr;
  memcpy(&storage_ptr, player->craft_items, sizeof(storage_ptr));
  #endif

  // Potions and books come back without their components: the variants
  // the click moved (src/potions.c) are matched up again
  VariantPool pool = { .n = 0 };
  uint16_t old_cursor = (!(player->flags & (0x01 | 0x10 | 0x20)) && player->flagval_8) ? player->flagval_16 : 0;
  variantPoolAdd(&pool, old_cursor);
  uint8_t *pending[4];
  int16_t pending_slot[4];
  uint8_t pending_n = 0;

  for (int i = 0; i < changes_count; i ++) {

    int16_t client_slot = readInt16(client_fd);
    uint16_t item = 0;
    int count = 0;
    if (readByte(client_fd)) { // not empty
      item = readVarInt(client_fd);
      count = readVarInt(client_fd);
      skipHashedComponents(client_fd);
    }
    // Stop if a bad length got the client disconnected
    if (player->client_fd != client_fd) return 1;

    uint8_t slot = (client_slot >= 0 && client_slot <= 255) ? clientSlotToServerSlot(window_id, client_slot) : 255;
    // slots outside of the inventory overflow into the crafting buffer
    // (255 includes the crafting result)
    if (slot > 40) craft = true;

    uint8_t *p_item, *p_count;
    if (!findContainerSlot(player, window_id, client_slot, &p_item, &p_count)) continue;

    if (!apply_changes) {
      // Nothing gets dropped: show the client what's still in the slot
      // (the clicked one was sent above)
      if (client_slot == clicked_slot) continue;
      memcpy(&item, p_item, 2);
      sc_setContainerSlot(client_fd, window_id, client_slot, *p_count, item);
      continue;
    }

    uint16_t old_item;
    memcpy(&old_item, p_item, 2);
    if (*p_count) variantPoolAdd(&pool, old_item);
    if (item && count > 0) {
      item = variantPoolTake(&pool, item, old_item);
      // Its variant may come from a slot reported later
      if (isVariantBase(item) && pending_n < 4) {
        pending[pending_n] = p_item;
        pending_slot[pending_n ++] = client_slot;
      }
    }

    // At most a full stack (more would also corrupt a chest's entries)
    if (item == 0 || count <= 0) item = count = 0;
    else if (count > getItemStackSize(item)) count = getItemStackSize(item);
    memcpy(p_item, &item, 2);
    *p_count = count;
    #ifdef ALLOW_CHESTS
    if (window_id == 2 && slot > 40) {
      broadcastChestUpdate(client_fd, storage_ptr, item, count, slot - 41);
    }
    #endif

  }

  for (int k = 0; k < pending_n; k ++) {
    uint16_t item;
    memcpy(&item, pending[k], 2);
    uint16_t variant = variantPoolTake(&pool, item, 0);
    if (variant == item) continue;
    memcpy(pending[k], &variant, 2);
    #ifdef ALLOW_CHESTS
    uint8_t slot = (pending_slot[k] >= 0 && pending_slot[k] <= 255) ? clientSlotToServerSlot(window_id, pending_slot[k]) : 255;
    if (window_id == 2 && slot > 40 && slot != 255) {
      broadcastChestUpdate(client_fd, storage_ptr, variant, pending[k][2], slot - 41);
    }
    #endif
  }

  // window 0 is player inventory, window 12 is crafting table. Their
  // replies go out below, once the cursor is read, still in this handler.
  uint8_t craft_window = craft && (window_id == 0 || window_id == 12);
  uint8_t bulk = shift_item && craft_window && repeatShiftCraft(player, shift_item, shift_count);
  if (craft_window) {
    // sent below
  } else if (window_id == 14 && !(player->flags & 0x80) && furnaceAfterClick(player)) {
    // A furnace that smelts over time (src/vanilla.c) synced its viewers
  } else if (window_id == 14 && !(player->flags & 0x80)) { // furnace (every slot in use: instant)
    getSmeltingOutput(player);
    for (int i = 0; i < 3; i ++) {
      sc_setContainerSlot(client_fd, window_id, i, player->craft_count[i], player->craft_items[i]);
    }
  } else if (window_id == WINDOW_MERCHANT && !merchant_take && isTrading(player)) {
    // The payment may have changed: the result slot follows
    villagerUpdateResult(player);
  }

  // assign cursor-carried item slot
  uint16_t cursor_item = 0;
  int cursor_count = 0;
  if (readByte(client_fd)) {
    cursor_item = readVarInt(client_fd);
    cursor_count = readVarInt(client_fd);
    skipHashedComponents(client_fd);
  }
  if (player->client_fd != client_fd) return 1;
  // A trade set the cursor already
  if (merchant_take) {
    broadcastEquipment(player);
    return 0;
  }
  if (cursor_item && cursor_count > 0) cursor_item = variantPoolTake(&pool, cursor_item, old_cursor);
  if (cursor_item == 0 || cursor_count <= 0) cursor_item = cursor_count = 0;
  else if (cursor_count > getItemStackSize(cursor_item)) cursor_count = getItemStackSize(cursor_item);

  if (bulk) {
    // Every craft past the client's predicted one changed the grid and
    // some inventory slots: the whole window in one packet, like vanilla
    setCraftWindowContent(player, window_id, state_id, cursor_item, cursor_count);
  } else if (craft_window) {
    // The result the grid makes now (the client has no recipes), right
    // away in this click's reply
    uint8_t count;
    uint16_t item;
    getCraftingOutput(player, &count, &item);
    setContainerSlotState(client_fd, window_id, state_id, 0, count, item);
  }

  // What didn't fit back in the inventory stays on the cursor
  if (dropped_left && (cursor_count == 0 || cursor_item == dropped)) {
    cursor_item = dropped;
    cursor_count += dropped_left;
    sc_setCursorItem(client_fd, cursor_item, cursor_count);
  }

  if (cursor_count) {
    // flagval_16 and flagval_8 hold it from now on, so they can't time the
    // attack cooldown, eating or loading in anymore. A client clicking items
    // around has loaded.
    if (player->flags & 0x20) handlePlayerJoin(player);
    player->flags &= ~(0x01 | 0x10);
    player->flagval_16 = cursor_item;
    player->flagval_8 = cursor_count;
  } else if (!(player->flags & (0x01 | 0x10 | 0x20))) {
    player->flagval_16 = 0;
    player->flagval_8 = 0;
  }

  broadcastEquipment(player);
  return 0;

}

// S->C Set Cursor Item
int sc_setCursorItem (int client_fd, uint16_t item, uint8_t count) {

  writeVarInt(client_fd, 1 + sizeVarInt(count) + (count != 0 ? sizeItemWire(item) : 0));
  writeByte(client_fd, 0x59);

  writeVarInt(client_fd, count);
  if (count == 0) return 0;

  // The item and its components (src/potions.c)
  writeItemWire(client_fd, item);

  return 0;
}

// C->S Set Player Position And Rotation
int cs_setPlayerPositionAndRotation (int client_fd, double *x, double *y, double *z, float *yaw, float *pitch, uint8_t *on_ground) {

  *x = readDouble(client_fd);
  *y = readDouble(client_fd);
  *z = readDouble(client_fd);

  *yaw = readFloat(client_fd);
  *pitch = readFloat(client_fd);

  *on_ground = readByte(client_fd) & 0x01;
  updatePlayerMotion(client_fd, true, *y, *on_ground);

  return 0;
}

// C->S Set Player Position
int cs_setPlayerPosition (int client_fd, double *x, double *y, double *z, uint8_t *on_ground) {

  *x = readDouble(client_fd);
  *y = readDouble(client_fd);
  *z = readDouble(client_fd);

  *on_ground = readByte(client_fd) & 0x01;
  updatePlayerMotion(client_fd, true, *y, *on_ground);

  return 0;
}

// C->S Set Player Rotation
int cs_setPlayerRotation (int client_fd, float *yaw, float *pitch, uint8_t *on_ground) {

  *yaw = readFloat(client_fd);
  *pitch = readFloat(client_fd);

  *on_ground = readByte(client_fd) & 0x01;
  updatePlayerMotion(client_fd, false, 0, *on_ground);

  return 0;
}

int cs_setPlayerMovementFlags (int client_fd, uint8_t *on_ground) {

  *on_ground = readByte(client_fd) & 0x01;
  updatePlayerMotion(client_fd, false, 0, *on_ground);

  PlayerData *player;
  if (!getPlayerData(client_fd, &player))
    broadcastPlayerMetadata(player);

  return 0;
}

// C->S Swing Arm (serverbound)
int cs_swingArm (int client_fd) {

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;

  uint8_t hand = readVarInt(client_fd);

  uint8_t animation = 255;
  switch (hand) {
    case 0: {
      animation = 0;
      break;
    }
    case 1: {
      animation = 3; // Swing offhand (2 is "leave bed")
      break;
    }
  }

  if (animation == 255)
    return 1;

  // Forward animation to all connected players in the same dimension
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    PlayerData* other_player = &player_data[i];

    if (other_player->client_fd == -1) continue;
    if (other_player->client_fd == player->client_fd) continue;
    if (other_player->flags & 0x20) continue;
    if (player_dimension[i] != player_dimension[player - player_data]) continue;

    sc_entityAnimation(other_player->client_fd, player->client_fd, animation);
  }

  return 0;
}

// C->S Set Held Item (serverbound)
int cs_setHeldItem (int client_fd) {

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;

  uint8_t slot = readUint16(client_fd);
  if (slot >= 9) return 1;

  if (slot != player->hotbar) {
    // Switching away from a raised shield lowers it
    stopBlocking(player, 0);
    // and stops eating: the client stops on its own, without telling
    if (player->flags & 0x10) {
      player->flags &= ~0x10;
      player->flagval_16 = 0;
    }
  }
  player->hotbar = slot;

  // Others see the newly held item
  broadcastEquipment(player);
  syncAttackSpeed(player);

  return 0;
}

// S->C Set Held Item (clientbound)
int sc_setHeldItem (int client_fd, uint8_t slot) {

  writeVarInt(client_fd, sizeVarInt(0x62) + 1);
  writeVarInt(client_fd, 0x62);

  writeByte(client_fd, slot);

  return 0;
}

// C->S Close Container (serverbound)
int cs_closeContainer (int client_fd) {

  uint8_t window_id = readVarInt(client_fd);

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;

  // return all items in crafting slots and on the cursor to the player
  // or, in the case of chests, simply clear the storage pointer (going by
  // the lock, not the window the client names: pointer bytes aren't items)
  uint8_t chest = (player->flags & 0x80) != 0;
  returnCraftingItems(player);
  villagerCloseTrade(player);
  if (!chest) {
    for (uint8_t i = 0; i < 9; i ++) {
      uint8_t client_slot = serverSlotToClientSlot(window_id, 41 + i);
      if (client_slot != 255) sc_setContainerSlot(player->client_fd, window_id, client_slot, 0, 0);
    }
  }
  sc_setCursorItem(client_fd, 0, 0);

  broadcastEquipment(player);
  syncCombatAttributes(player);
  return 0;
}

// S->C Close Container
int sc_closeContainer (int client_fd, uint8_t window_id) {

  writeVarInt(client_fd, 1 + sizeVarInt(window_id));
  writeByte(client_fd, 0x11);

  writeVarInt(client_fd, window_id);

  return 0;
}

// S->C Player Info Update with the "Add Player", "Update Game Mode" and
// "Update Listed" actions: without the last one, nobody shows up in the
// Tab list. Each action's fields follow the UUID in action bit order.
int sc_playerInfoUpdateAddPlayer (int client_fd, PlayerData player) {

  writeVarInt(client_fd, 22 + sizeVarInt(GAMEMODE) + strlen(player.name)); // Packet length
  writeByte(client_fd, 0x3F); // Packet ID

  writeByte(client_fd, 0x01 | 0x04 | 0x08); // EnumSet: add, game mode, listed
  writeByte(client_fd, 1); // Player count (1 per packet)

  // Player UUID
  send_all(client_fd, player.uuid, 16);
  // Add Player: name and properties (don't send any)
  writeByte(client_fd, strlen(player.name));
  send_all(client_fd, player.name, strlen(player.name));
  writeByte(client_fd, 0);
  // Update Game Mode
  writeVarInt(client_fd, GAMEMODE);
  // Update Listed
  writeByte(client_fd, 1);

  return 0;
}

// S->C Player Info Remove, for one player: takes them off the Tab list
int sc_playerInfoRemove (int client_fd, uint8_t *uuid) {

  writeVarInt(client_fd, 1 + 1 + 16); // Packet length
  writeByte(client_fd, 0x3E); // Packet ID

  writeByte(client_fd, 1); // Player count
  send_all(client_fd, uuid, 16);

  return 0;
}

// S->C Spawn Entity
int sc_spawnEntity (
  int client_fd,
  int id, uint8_t *uuid, int type,
  double x, double y, double z,
  uint8_t yaw, uint8_t pitch
) {

  writeVarInt(client_fd, 51 + sizeVarInt(id) + sizeVarInt(type));
  writeByte(client_fd, 0x01);

  writeVarInt(client_fd, id); // Entity ID
  send_all(client_fd, uuid, 16); // Entity UUID
  writeVarInt(client_fd, type); // Entity type

  // Position
  writeDouble(client_fd, x);
  writeDouble(client_fd, y);
  writeDouble(client_fd, z);

  // Angles
  writeByte(client_fd, pitch);
  writeByte(client_fd, yaw);
  writeByte(client_fd, yaw);

  // Data - mostly unused
  writeByte(client_fd, 0);

  // Velocity
  writeUint16(client_fd, 0);
  writeUint16(client_fd, 0);
  writeUint16(client_fd, 0);

  return 0;
}

// S->C Set Entity Metadata
int sc_setEntityMetadata (int client_fd, int id, EntityData *metadata, size_t length) {
  int entity_metadata_size = sizeEntityMetadata(metadata, length);
  if (entity_metadata_size == -1) return 1;

  writeVarInt(client_fd, 2 + sizeVarInt(id) + entity_metadata_size);
  writeByte(client_fd, 0x5C);

  writeVarInt(client_fd, id); // Entity ID

  for (size_t i = 0; i < length; i ++) {
    EntityData *data = &metadata[i];
    writeEntityData(client_fd, data);
  }

  writeByte(client_fd, 0xFF); // End

  return 0;
}

// S->C Spawn Entity (from PlayerData). The stored position is the block the
// player is in (rounded down, also below zero), so its center is +0.5.
int sc_spawnEntityPlayer (int client_fd, PlayerData player) {
  // This client now holds the player at the block center: everyone gets a
  // full sync with the player's next move
  resyncPlayerEntity(player.client_fd);
  return sc_spawnEntity(
    client_fd,
    player.client_fd, player.uuid, 149,
    (double)player.x + 0.5,
    player.y,
    (double)player.z + 0.5,
    player.yaw, player.pitch
  );
}

// S->C Entity Animation
int sc_entityAnimation (int client_fd, int id, uint8_t animation) {
  writeVarInt(client_fd, 2 + sizeVarInt(id));
  writeByte(client_fd, 0x02);

  writeVarInt(client_fd, id); // Entity ID
  writeByte(client_fd, animation); // Animation

  return 0;
}

// S->C Teleport Entity
int sc_teleportEntity (
  int client_fd, int id,
  double x, double y, double z,
  float yaw, float pitch
) {

  // Packet length and ID
  writeVarInt(client_fd, 58 + sizeVarInt(id));
  writeByte(client_fd, 0x1F);

  // Entity ID
  writeVarInt(client_fd, id);
  // Position
  writeDouble(client_fd, x);
  writeDouble(client_fd, y);
  writeDouble(client_fd, z);
  // Velocity
  writeUint64(client_fd, 0);
  writeUint64(client_fd, 0);
  writeUint64(client_fd, 0);
  // Angles
  writeFloat(client_fd, yaw);
  writeFloat(client_fd, pitch);
  // On ground flag
  writeByte(client_fd, 1);

  return 0;
}

// S->C Update Entity Position / Update Entity Position and Rotation: a
// move by dx, dy, dz in 1/4096 block (at most 8 blocks per axis), and with
// rot also the angles (256 steps per turn). The client adds the move to
// the position it got last and glides there like after a teleport.
int sc_moveEntity (int client_fd, int id, int16_t dx, int16_t dy, int16_t dz, uint8_t rot, uint8_t yaw, uint8_t pitch) {

  writeByte(client_fd, (rot ? 10 : 8) + sizeVarInt(id));
  writeByte(client_fd, rot ? 0x2F : 0x2E);

  writeVarInt(client_fd, id);
  writeUint16(client_fd, (uint16_t)dx);
  writeUint16(client_fd, (uint16_t)dy);
  writeUint16(client_fd, (uint16_t)dz);
  if (rot) {
    writeByte(client_fd, yaw);
    writeByte(client_fd, pitch);
  }
  // On ground flag
  writeByte(client_fd, 1);

  return 0;
}

// S->C Set Head Rotation
int sc_setHeadRotation (int client_fd, int id, uint8_t yaw) {

  // Packet length and ID
  writeByte(client_fd, 2 + sizeVarInt(id));
  writeByte(client_fd, 0x4C);
  // Entity ID
  writeVarInt(client_fd, id);
  // Head yaw
  writeByte(client_fd, yaw);

  return 0;
}

// S->C Set Head Rotation
int sc_updateEntityRotation (int client_fd, int id, uint8_t yaw, uint8_t pitch) {

  // Packet length and ID
  writeByte(client_fd, 4 + sizeVarInt(id));
  writeByte(client_fd, 0x31);
  // Entity ID
  writeVarInt(client_fd, id);
  // Angles
  writeByte(client_fd, yaw);
  writeByte(client_fd, pitch);
  // "On ground" flag
  writeByte(client_fd, 1);

  return 0;
}

// S->C Damage Event
int sc_damageEvent (int client_fd, int entity_id, int type) {

  writeVarInt(client_fd, 4 + sizeVarInt(entity_id) + sizeVarInt(type));
  writeByte(client_fd, 0x19);

  writeVarInt(client_fd, entity_id);
  writeVarInt(client_fd, type);
  writeByte(client_fd, 0);
  writeByte(client_fd, 0);
  writeByte(client_fd, false);

  return 0;
}

// S->C Set Health
int sc_setHealth (int client_fd, uint8_t health, uint8_t food, uint16_t saturation) {

  writeVarInt(client_fd, 9 + sizeVarInt(food));
  writeByte(client_fd, 0x61);

  writeFloat(client_fd, (float)health);
  writeVarInt(client_fd, food);
  // Saturation is kept in 1/500 points (src/vanilla.c)
  writeFloat(client_fd, (float)saturation / 500.0f);

  return 0;
}

// S->C Respawn, into the given dimension. data_kept: 0x01 keeps attributes,
// 0x02 entity data. Vanilla sends 0x03 when changing dimension, 0 on death.
int sc_respawnDimension (int client_fd, uint8_t dimension, uint8_t data_kept) {

  writeVarInt(client_fd, 1 + spawnInfoSize(dimension) + 1);
  writeByte(client_fd, 0x4B);

  writeSpawnInfo(client_fd, dimension);
  // data kept
  writeByte(client_fd, data_kept);

  return 0;
}

// S->C Respawn after death, in the player's dimension (current_dimension)
int sc_respawn (int client_fd) {
  return sc_respawnDimension(client_fd, current_dimension, 0);
}

// C->S Client Status
int cs_clientStatus (int client_fd) {

  uint8_t id = readByte(client_fd);

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;

  if (id == 0 && endFightRespawn(player)) return 0; // Credits finished: back to the Overworld (src/endfight.c)
  if (id == 0) {
    // Only the dead can respawn (vanilla ignores this otherwise)
    if (player->health != 0) return 0;
    #if !RESPAWN_IN_CURRENT_DIMENSION
    // Dying in the Nether or the End: back to the Overworld (vanilla), at
    // their bed or world spawn. switchDimension brings them back to life.
    if (current_dimension != DIM_overworld) {
      uint8_t from = current_dimension;
      setDimension(DIM_overworld);
      short sx, sz;
      uint8_t sy;
      getDimensionSpawn(&sx, &sy, &sz);
      int x = sx, y = sy, z = sz;
      if (bedRespawn(player)) { x = player->x; y = player->y; z = player->z; }
      setDimension(from);
      switchDimension(player, DIM_overworld, x, y, z);
      return 0;
    }
    #endif
    sc_respawn(client_fd);
    // Their items were already kept or cleared when they died
    respawnPlayer(player);
    // Next to their bed, if they have one (src/vanilla.c)
    bedRespawn(player);
    // Resends the whole inventory, health and chunks
    spawnPlayer(player);
    // Vanilla resends the difficulty after a respawn
    sc_changeDifficulty(client_fd, difficulty);
  }

  return 0;
}

// S->C System Chat
int sc_systemChat (int client_fd, char* message, uint16_t len) {

  writeVarInt(client_fd, 5 + len);
  writeByte(client_fd, 0x72);

  // String NBT tag
  writeByte(client_fd, 8);
  writeUint16(client_fd, len);
  send_all(client_fd, message, len);

  // Is action bar message?
  writeByte(client_fd, false);

  return 0;
}

// S->C System Chat shown above the hotbar (the action bar)
int sc_systemChatOverlay (int client_fd, const char *message) {
  uint16_t len = (uint16_t)strlen(message);
  writeVarInt(client_fd, 5 + len);
  writeByte(client_fd, 0x72);
  writeByte(client_fd, 8);
  writeUint16(client_fd, len);
  send_all(client_fd, message, len);
  writeByte(client_fd, true);
  return 0;
}

// Network NBT helpers for chat components (root compound has no name)
static int nbtName (uint8_t *b, int n, uint8_t tag, const char *name) {
  int len = (int)strlen(name);
  b[n ++] = tag;
  b[n ++] = (uint8_t)(len >> 8); b[n ++] = (uint8_t)len;
  memcpy(b + n, name, len);
  return n + len;
}
static int nbtString (uint8_t *b, int n, const char *name, const char *s, int len) {
  n = nbtName(b, n, 8, name);
  b[n ++] = (uint8_t)(len >> 8); b[n ++] = (uint8_t)len;
  memcpy(b + n, s, len);
  return n + len;
}

// S->C System Chat with one clickable, green part, like vanilla's /locate:
// "<before>[<link>]<after>", clicking the link runs `command`
static void sc_systemChatClick (int client_fd, const char *before, const char *link, const char *after, const char *command) {
  uint8_t b[320];
  int n = 0;
  b[n ++] = 10; // root compound
  n = nbtString(b, n, "text", before, (int)strlen(before));
  n = nbtName(b, n, 9, "extra");
  b[n ++] = 10; // list of compounds
  b[n ++] = 0; b[n ++] = 0; b[n ++] = 0; b[n ++] = 2;
  // The link
  n = nbtString(b, n, "text", link, (int)strlen(link));
  n = nbtString(b, n, "color", "green", 5);
  n = nbtName(b, n, 10, "click_event");
  n = nbtString(b, n, "action", "run_command", 11);
  n = nbtString(b, n, "command", command, (int)strlen(command));
  b[n ++] = 0;
  n = nbtName(b, n, 10, "hover_event");
  n = nbtString(b, n, "action", "show_text", 9);
  n = nbtString(b, n, "value", "Click to teleport", 17);
  b[n ++] = 0;
  b[n ++] = 0; // end of the link
  // The rest
  n = nbtString(b, n, "text", after, (int)strlen(after));
  b[n ++] = 0;
  b[n ++] = 0; // end of root
  writeVarInt(client_fd, 1 + n + 1);
  writeByte(client_fd, 0x72);
  send_all(client_fd, b, n);
  writeByte(client_fd, false); // not the action bar
}

// A safe height to arrive at x, z in the Overworld: on top of the ground,
// or on the water's surface over oceans and rivers
static int surfaceArrivalY (int x, int z) {
  int h = getHeightAt(x, z);
  if (h < 63) h = 63; // sea level water surface
  return h + 1;
}

// Parses one coordinate of /tp: a number, "~" or "~<offset>" (relative to cur)
static int parseCoord (const char *s, int len, double cur, int center, double *out) {
  char tmp[24];
  if (len <= 0 || len >= (int)sizeof(tmp)) return 0;
  memcpy(tmp, s, len); tmp[len] = 0;
  char *end;
  if (tmp[0] == '~') {
    double off = tmp[1] ? strtod(tmp + 1, &end) : 0;
    if ((tmp[1] && *end) || !(off > -1.0e9 && off < 1.0e9)) return 0;
    *out = cur + off;
    return 1;
  }
  double v = strtod(tmp, &end);
  if (*end || !(v > -1.0e9 && v < 1.0e9)) return 0; // (and not NaN)
  // Whole numbers mean the middle of the block, like vanilla
  *out = (center && strchr(tmp, '.') == NULL) ? v + 0.5 : v;
  return 1;
}

// C->S Chat Message
// Connections that have entered the owner password this session
static int owner_fds[MAX_PLAYERS] = { [0 ... MAX_PLAYERS - 1] = -1 };
void clearOwnerAuth (int client_fd) {
  for (int i = 0; i < MAX_PLAYERS; i ++) if (owner_fds[i] == client_fd) owner_fds[i] = -1;
}
static int isOwnerAuthed (int client_fd) {
  for (int i = 0; i < MAX_PLAYERS; i ++) if (owner_fds[i] == client_fd) return 1;
  // Velocity (online mode) has already verified the account with Microsoft,
  // so owners connecting through it don't need the password.
  return isTrustedProxy(client_fd);
}

#define isOwner(name) nameInList(OWNER_NAMES, name)

// Item ID from a name as typed or autocompleted for /give: "diamond_sword",
// "minecraft:diamond_sword", "Diamond_Sword", or with components
// ("diamond_sword[...]"). Matches the name's FNV-1a fingerprint against
// item_name_hash (build_commands.js), so no names are stored. -1 = unknown.
static int itemIdFromName (const char *name) {
  if (!strncmp(name, "minecraft:", 10)) name += 10;
  uint32_t hash = 0x811c9dc5;
  int length = 0;
  for (; *name && *name != ' ' && *name != '[' && *name != '{'; name ++, length ++) {
    char c = *name;
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    hash ^= (uint8_t)c;
    hash *= 0x01000193;
  }
  if (length == 0) return -1;
  for (int i = 0; i < ITEM_NAME_COUNT; i ++) {
    if (item_name_hash[i] == hash) return i;
  }
  return -1;
}

// S->C Disconnect (play): the reason shows on the player's screen (through
// Velocity too, unlike just closing the connection)
static void sc_disconnectPlay (int client_fd, const char *reason, uint16_t len) {
  writeVarInt(client_fd, 1 + 3 + len);
  writeByte(client_fd, 0x1C);
  writeByte(client_fd, 8); // String NBT tag
  writeUint16(client_fd, len);
  send_all(client_fd, reason, len);
}

// Vanilla: a player logging in again while still connected (a dropped
// connection the server hasn't noticed yet, or a second client) kicks the
// old session first. Before, the old connection lingered as a ghost
// holding a client slot until it timed out.
void kickDuplicateLogin (int client_fd, const uint8_t *uuid) {
  static const char reason[] = "You logged in from another location";
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    int old_fd = player_data[i].client_fd;
    if (old_fd == -1 || old_fd == client_fd || memcmp(player_data[i].uuid, uuid, 16) != 0) continue;
    int state = getClientState(old_fd);
    if (state == STATE_PLAY || state == STATE_CONFIGURATION) {
      // S->C Disconnect (play 0x1C, configuration 0x02), reason as NBT
      writeVarInt(old_fd, 1 + 3 + sizeof(reason) - 1);
      writeByte(old_fd, state == STATE_PLAY ? 0x1C : 0x02);
      writeByte(old_fd, 8); // String NBT tag
      writeUint16(old_fd, sizeof(reason) - 1);
      send_all(old_fd, reason, sizeof(reason) - 1);
      flush_send();
    }
    printf("%s logged in again: kicking the old connection %d\n", player_data[i].name, old_fd);
    disconnectClient(&old_fd, 9);
    return;
  }
}

// Sends everyone off with a reason, then restarts (used by /newworld and
// /restoreworld, after the world files have been switched)
static void restartServer (const char *reason, uint16_t len) {
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (!isInPlayState(player_data[i].client_fd)) continue;
    sc_disconnectPlay(player_data[i].client_fd, reason, len);
  }
  flush_all_out();
  #ifdef ESP_PLATFORM
    esp_restart();
  #else
    exit(0);
  #endif
}

static uint32_t randomWorldSeed () {
  #ifdef ESP_PLATFORM
    return esp_random(); // hardware RNG
  #else
    return (uint32_t)get_program_time() * 2654435761u ^ fast_rand();
  #endif
}

// A random seed whose Nether has warped forest near the spawn portal
// (WARPED_CHECK_*), or the first one tried if none of them does
static uint32_t pickNewWorldSeed (void) {
  int64_t start = get_program_time();
  uint32_t first = randomWorldSeed(), seed = first;
  int tries = 1;
  while (countNetherWarpedNearOrigin(seed, WARPED_CHECK_MIN) < WARPED_CHECK_MIN) {
    if (tries >= WARPED_CHECK_TRIES) { seed = first; break; }
    seed = randomWorldSeed();
    tries ++;
  }
  printf("Seed check: %lu after %d tr%s in %ld ms\n", (unsigned long)seed, tries,
    tries == 1 ? "y" : "ies", (long)((get_program_time() - start) / 1000));
  return seed;
}

// A world wipe needs the same command twice within 10 s
static int pending_world_fd = -1;
static uint8_t pending_world_restore;
static int64_t pending_world_time;

// Whether handleCommand is running a "!..." chat message (not a /command)
static uint8_t command_typed_in_chat;

// No command matched. An owner's mistyped "!" command stays private (only
// owners' "!" messages get here, see cs_chat); a /command gets vanilla's
// error.
// Not inlined: its line buffer stays off handleCommand's frame.
__attribute__((noinline)) static void replyUnknownCommand (int client_fd, PlayerData *player, size_t message_len) {
  (void)player;
  if (command_typed_in_chat) {
    sc_systemChat(client_fd, "§7Unknown command", 18);
    return;
  }
  static const char first[] = "§cUnknown or incomplete command, see below for error";
  sc_systemChat(client_fd, (char *)first, sizeof(first) - 1);
  // The command (without the "!" standing in for "/"), underlined, then
  // <--[HERE] where parsing stopped: at the start
  char line[256];
  size_t cmd_len = message_len > 1 ? message_len - 1 : 0;
  if (cmd_len > 200) cmd_len = 200;
  int n = snprintf(line, sizeof(line), "§c§n%.*s§r§c§o<--[HERE]", (int)cmd_len, (char *)recv_buffer + 1);
  if (n >= (int)sizeof(line)) n = sizeof(line) - 1;
  sc_systemChat(client_fd, line, n);
}

// Vanilla's reply to a /command that stops short (missing arguments):
// the error, then up to 10 characters before the end in gray and
// <--[HERE]. Not inlined, like replyUnknownCommand.
__attribute__((noinline)) static void replyIncompleteCommand (int client_fd, size_t message_len) {
  static const char first[] = "§cUnknown or incomplete command, see below for error";
  sc_systemChat(client_fd, (char *)first, sizeof(first) - 1);
  char line[64];
  size_t cmd_len = message_len > 1 ? message_len - 1 : 0;
  const char *cmd = (char *)recv_buffer + 1;
  int n = cmd_len > 10 ? snprintf(line, sizeof(line), "§7...%.10s§c§o<--[HERE]", cmd + cmd_len - 10)
                       : snprintf(line, sizeof(line), "§7%.*s§c§o<--[HERE]", (int)cmd_len, cmd);
  if (n >= (int)sizeof(line)) n = sizeof(line) - 1;
  sc_systemChat(client_fd, line, n);
}

// Runs a command typed in chat as "!name ..." or sent as a /command
// (cs_chatCommand puts the "!" in front). recv_buffer holds the text.
static void handleCommand (int client_fd, PlayerData *player, size_t message_len) {

  // Handle chat commands

  // /msg, and vanilla's aliases of it, /tell and /w (same arguments, same
  // replies)
  int msg_len = !strncmp((char *)recv_buffer, "!msg", 4) && (recv_buffer[4] == ' ' || recv_buffer[4] == '\0') ? 4 :
    !strncmp((char *)recv_buffer, "!tell", 5) && (recv_buffer[5] == ' ' || recv_buffer[5] == '\0') ? 5 :
    !strncmp((char *)recv_buffer, "!w", 2) && (recv_buffer[2] == ' ' || recv_buffer[2] == '\0') ? 2 : 0;
  if (msg_len) {

    int target_offset = msg_len;
    int target_end_offset = 0;
    int text_offset = 0;

    // Skip spaces after the command
    while (recv_buffer[target_offset] == ' ') target_offset++;
    target_end_offset = target_offset;
    // Extract target name
    while (recv_buffer[target_end_offset] != ' ' && recv_buffer[target_end_offset] != '\0' && target_end_offset < msg_len + 17) target_end_offset++;
    text_offset = target_end_offset;
    // Skip spaces before message
    while (recv_buffer[text_offset] == ' ') text_offset++;

    // Send usage guide if arguments are missing
    if (target_offset == target_end_offset || target_end_offset == text_offset) {
      // Non-owners get vanilla's error (they only have vanilla commands)
      if (!isOwner(player->name) && !command_typed_in_chat) replyIncompleteCommand(client_fd, message_len);
      else sc_systemChat(client_fd, "§7Usage: !msg <player> <message>", 33);
      return;
    }

    // Query the target player
    PlayerData *target = getPlayerByName(target_offset, target_end_offset, recv_buffer);
    if (target == NULL) {
      sc_systemChat(client_fd, "§cNo player was found", 22); // vanilla's
      return;
    }

    // Format output as a vanilla whisper
    int name_len = strlen(player->name);
    int text_len = message_len - text_offset;
    memmove(recv_buffer + name_len + 24, recv_buffer + text_offset, text_len);
    snprintf((char *)recv_buffer, sizeof(recv_buffer), "§7§o%s whispers to you:", player->name);
    recv_buffer[name_len + 23] = ' ';
    // Send message to target player
    sc_systemChat(target->client_fd, (char *)recv_buffer, (uint16_t)(name_len + 24 + text_len));

    // Format output for sending player
    int target_len = target_end_offset - target_offset;
    memmove(recv_buffer + target_len + 23, recv_buffer + name_len + 24, text_len);
    snprintf((char *)recv_buffer, sizeof(recv_buffer), "§7§oYou whisper to %s:", target->name);
    recv_buffer[target_len + 22] = ' ';
    // Report back to sending player
    sc_systemChat(client_fd, (char *)recv_buffer, (uint16_t)(target_len + 23 + text_len));

    return;
  }

  // Everyone but owners only has vanilla's non-op commands (/help, /msg),
  // so the server looks vanilla to them
  if (!isOwner(player->name)) {
    char *cmd = (char *)recv_buffer;
    if (!strcmp(cmd, "!help") || !strncmp(cmd, "!help ", 6)) {
      // Vanilla's /help for a non-op: each command's usage, one line each;
      // /help <command> shows that command's
      static const char help_usage[] = "/help [<command>]", help_arg[] = "/help <command>",
                        msg_usage[] = "/msg <targets> <message>",
                        tell_usage[] = "/tell -> msg", w_usage[] = "/w -> msg";
      if (cmd[5] == '\0') {
        sc_systemChat(client_fd, (char *)help_usage, sizeof(help_usage) - 1);
        sc_systemChat(client_fd, (char *)msg_usage, sizeof(msg_usage) - 1);
        sc_systemChat(client_fd, (char *)tell_usage, sizeof(tell_usage) - 1);
        sc_systemChat(client_fd, (char *)w_usage, sizeof(w_usage) - 1);
      } else if (!strcmp(cmd + 6, "help")) {
        sc_systemChat(client_fd, (char *)help_arg, sizeof(help_arg) - 1);
      } else if (!strcmp(cmd + 6, "msg")) {
        sc_systemChat(client_fd, (char *)msg_usage, sizeof(msg_usage) - 1);
      } else if (!strcmp(cmd + 6, "tell") || !strcmp(cmd + 6, "w")) {
        // Vanilla prints nothing: a redirect has no usage of its own
      } else {
        static const char failed[] = "§cUnknown command or insufficient permissions";
        sc_systemChat(client_fd, (char *)failed, sizeof(failed) - 1);
      }
      return;
    }
    replyUnknownCommand(client_fd, player, message_len);
    return;
  }

  // Owners: get unstuck. !spawn returns to world spawn, !reload resends
  // the chunks around you. Both rerun the normal spawn sequence.
  if (!strncmp((char *)recv_buffer, "!spawn", 6) || !strncmp((char *)recv_buffer, "!reload", 7)) {
    if (recv_buffer[1] == 's') {
      // World spawn, or in the Nether and the End, where the group arrived
      moveToDimensionSpawn(player);
    }
    spawnPlayer(player);
    return;
  }

  // Owner login: right name and right password
  if (!strncmp((char *)recv_buffer, "!op ", 4)) {
    if (!strcmp((char *)recv_buffer + 4, OWNER_PASSWORD)) {
      clearOwnerAuth(client_fd);
      for (int i = 0; i < MAX_PLAYERS; i ++) if (owner_fds[i] == -1) { owner_fds[i] = client_fd; break; }
      sc_systemChat(client_fd, "§aOwner commands unlocked. Type /help", 38);
      sc_declareCommands(client_fd);
    } else {
      printf("Wrong owner password attempt from %s\n", player->name);
      sc_systemChat(client_fd, "§7Unknown command", 18);
    }
    return;
  }

  // Owner-only admin commands (see OWNER_NAMES in globals.h)
  if (isOwner(player->name) && isOwnerAuthed(client_fd)) {
    char *cmd = (char *)recv_buffer;
    char reply[96];

    if (!strncmp(cmd, "!heal", 5)) {
      player->health = 20; player->hunger = 20; player->saturation = 2500;
      sc_setHealth(client_fd, player->health, player->hunger, player->saturation);
      sc_systemChat(client_fd, "§aHealed", 9);
      return;
    }
    if (!strncmp(cmd, "!day", 4) || !strncmp(cmd, "!night", 6)) {
      world_time = cmd[1] == 'd' ? 1000 : 13000;
      for (int i = 0; i < MAX_PLAYERS; i ++) {
        // A play packet would kick a client that's still logging in
        if (!isInPlayState(player_data[i].client_fd)) continue;
        sc_updateTime(player_data[i].client_fd, world_time);
      }
      return;
    }
    if (!strncmp(cmd, "!fly", 4)) {
      if (togglePlayerFlight(player)) sc_systemChat(client_fd, "§aFlight on (double-tap space)", 31);
      else sc_systemChat(client_fd, "§aFlight off", 13);
      return;
    }
    // Testing: "!summon <creeper|spider|zombie|baby_zombie|skeleton|enderman|piglin|
    // zombified_piglin|wither_skeleton> [dx dz]"
    // puts a mob dx, dz blocks from you (default 3 east), "!boom <power>
    // [dx dy dz]" sets off an explosion there (blocks break, 1 in power drop)
    if (!strncmp(cmd, "!summon ", 8) || !strncmp(cmd, "!boom ", 6)) {
      static const struct { const char *name; uint8_t type, health; } kinds[] = {
        { "creeper", MOB_CREEPER, CREEPER_HEALTH }, { "spider", MOB_SPIDER, SPIDER_HEALTH },
        { "zombie", MOB_ZOMBIE, 20 }, { "skeleton", MOB_SKELETON, SKELETON_HEALTH },
        { "enderman", MOB_ENDERMAN, ENDERMAN_HEALTH }, { "piglin", MOB_PIGLIN, PIGLIN_HEALTH },
        { "zombified_piglin", MOB_ZOMBIFIED_PIGLIN, ZPIGLIN_HEALTH },
        { "wither_skeleton", MOB_WITHER_SKELETON, WITHER_SKELETON_HEALTH },
        { "baby_zombie", MOB_ZOMBIE, 20 }
      };
      char *arg = cmd[1] == 's' ? cmd + 8 : cmd + 6;
      while (*arg == ' ') arg ++;
      char *rest = arg;
      while (*rest && *rest != ' ') rest ++;
      int dx = 3, dy = 0, dz = 0, n = 0;
      if (cmd[1] == 's') {
        n = sscanf(rest, "%d %d", &dx, &dz);
        if (n < 2 || dx < -256 || dx > 256 || dz < -256 || dz > 256) { dx = 3; dz = 0; }
        for (unsigned k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k ++) {
          size_t len = strlen(kinds[k].name);
          if (strncmp(arg, kinds[k].name, len) != 0 || (arg[len] != ' ' && arg[len] != 0)) continue;
          int y = mobStandY(player->x + dx, player->y, player->z + dz,
            kinds[k].type == MOB_ENDERMAN || kinds[k].type == MOB_WITHER_SKELETON ? 3 : 2);
          if (y < 0) { sc_systemChat(client_fd, "§cNo room there", 16); return; }
          if (kinds[k].name[0] == 'b') markNextSpawnBaby();
          spawnMob(kinds[k].type, player->x + dx, y, player->z + dz, kinds[k].health);
          return;
        }
        sc_systemChat(client_fd, "§cUnknown mob", 14);
        return;
      }
      float power = (float)atof(arg);
      n = sscanf(rest, "%d %d %d", &dx, &dy, &dz);
      if (n < 3 || dx < -256 || dx > 256 || dy < -256 || dy > 256 || dz < -256 || dz > 256) { dx = 3; dy = 0; dz = 0; }
      if (power <= 0.0f || power > 8.0f) {
        sc_systemChat(client_fd, "§cPower 0-8", 12);
        return;
      }
      int64_t t0 = get_program_time();
      explode(player->x + dx + 0.5, player->y + dy, player->z + dz + 0.5, power,
        EXPLODE_BREAK | EXPLODE_DECAY, D_explosion, -1, NULL);
      int len = snprintf(reply, sizeof(reply), "§7Explosion took %lld us", (long long)(get_program_time() - t0));
      sc_systemChat(client_fd, reply, len < (int)sizeof(reply) ? len : (int)sizeof(reply) - 1);
      return;
    }
    if (!strncmp(cmd, "!kit", 4)) {
      givePlayerItem(player, I_diamond_sword, 1);
      givePlayerItem(player, I_diamond_pickaxe, 1);
      givePlayerItem(player, I_cooked_beef, 32);
      givePlayerItem(player, I_oak_planks, 64);
      givePlayerItem(player, I_torch, 32);
      sc_systemChat(client_fd, "§aKit given", 12);
      return;
    }
    if (!strncmp(cmd, "!give ", 6)) {
      // Vanilla's /give <targets> <item> [count], or "!give <item> [count]"
      // for yourself. Targets: @s/@p (you), @a/@e (everyone), @r, a name.
      char *arg = cmd + 6;
      while (*arg == ' ') arg ++;
      PlayerData *only = player;  // NULL = everyone
      uint8_t random = false;
      int target_len = 0;
      while (arg[target_len] && arg[target_len] != ' ') target_len ++;
      if (arg[0] == '@') {
        if (arg[1] == 'a' || arg[1] == 'e') only = NULL;
        else if (arg[1] == 'r') random = true;
        arg += target_len;
      } else if (arg[target_len] == ' ') {
        // An online player's name comes first (names like "63GB" start
        // with digits, so check players before item IDs and names)
        PlayerData *named = getPlayerByName(arg - (char *)recv_buffer, arg - (char *)recv_buffer + target_len, recv_buffer);
        if (named && isInPlayState(named->client_fd)) {
          only = named;
          arg += target_len;
        } else if (itemIdFromName(arg) < 0 && !(*arg >= '0' && *arg <= '9')) {
          sc_systemChat(client_fd, "No player was found", 19);
          return;
        }
      }
      while (*arg == ' ') arg ++;
      const char *item_name = arg;
      int id = (*arg >= '0' && *arg <= '9') ? atoi(arg) : itemIdFromName(arg);
      int name_len = 0;
      while (arg[name_len] && arg[name_len] != ' ' && arg[name_len] != '[') name_len ++;
      arg += name_len;
      while (*arg && *arg != ' ') arg ++;
      int count = *arg ? atoi(arg) : 1;
      if (count < 1) count = 1;
      if (count > 64 * 36) count = 64 * 36;
      if (id <= 0 || id >= ITEM_NAME_COUNT) {
        sc_systemChat(client_fd, "§7Usage: /give <targets> <item> [count]", 40);
        return;
      }
      if (random) {
        int online = 0;
        for (int i = 0; i < MAX_PLAYERS; i ++) online += isInPlayState(player_data[i].client_fd);
        int pick = online ? fast_rand() % online : 0;
        for (int i = 0; i < MAX_PLAYERS; i ++) {
          if (!isInPlayState(player_data[i].client_fd)) continue;
          if (pick-- == 0) { only = &player_data[i]; break; }
        }
      }
      // Potions and books with their components (src/potions.c)
      uint16_t give_id = variantFromGive(id, item_name, arg - item_name);
      if (!give_id) give_id = id;
      int given = 0;
      for (int i = 0; i < MAX_PLAYERS; i ++) {
        PlayerData *target = &player_data[i];
        if (only ? target != only : !isInPlayState(target->client_fd)) continue;
        // A stack at a time, so a slot never holds more than the item allows
        int stack = getItemStackSize(give_id), left = count;
        while (left > 0) {
          int n = left < stack ? left : stack;
          givePlayerItem(target, give_id, n);
          left -= n;
        }
        given ++;
      }
      int n;
      if (given == 1) n = snprintf(reply, sizeof(reply), "Gave %d %.*s to %s", count, name_len, item_name, only ? only->name : player->name);
      else n = snprintf(reply, sizeof(reply), "Gave %d %.*s to %d players", count, name_len, item_name, given);
      if (n > (int)sizeof(reply) - 1) n = sizeof(reply) - 1;
      sc_systemChat(client_fd, reply, n);
      return;
    }
    if (!strncmp(cmd, "!locate ", 8)) {
      // Vanilla's /locate structure <structure>. This world's structures
      // are the Nether's fortresses and bastions, and in the Overworld
      // strongholds and the natural structures of worldstruct.c.
      char *arg = cmd + 8;
      if (!strncmp(arg, "structure ", 10)) arg += 10;
      while (*arg == ' ') arg ++;
      if (!strncmp(arg, "minecraft:", 10)) arg += 10;
      int found = 0, ox = 0, oy = 0, oz = 0;
      uint8_t fortress = !strncmp(arg, "fortress", 8);
      uint8_t bastion = !strncmp(arg, "bastion_remnant", 15);
      if (current_dimension == DIM_the_nether && fortress) found = findNearestNetherFortress(player->x, player->z, &ox, &oy, &oz);
      if (current_dimension == DIM_the_nether && bastion) found = findNearestNetherBastion(player->x, player->z, &ox, &oy, &oz);
      int len0 = 0;
      while (arg[len0] && arg[len0] != ' ') len0 ++;
      if (current_dimension == DIM_overworld) {
        // Natural structures (worldstruct.c) and strongholds
        uint8_t kind = structKindByName(arg, len0);
        int32_t sx, sy, sz;
        if (kind != ST_NONE && findNearestStructure(kind, player->x, player->z, &sx, &sy, &sz)) {
          found = 1; ox = sx; oy = sy; oz = sz;
        } else if (len0 == 10 && !strncmp(arg, "stronghold", 10)) {
          found = findNearestStronghold(player->x, player->z, &ox, &oy, &oz);
        }
      }
      int len = 0;
      while (arg[len] && arg[len] != ' ') len ++;
      int n;
      if (found) {
        int dx = ox - player->x, dz = oz - player->z;
        // Clickable coordinates, like vanilla. The click teleports to a safe
        // height: the surface in the Overworld, above the found spot elsewhere.
        int ty = current_dimension == DIM_overworld ? surfaceArrivalY(ox, oz) : oy + 1;
        char before[80], link[32], after[32], command[48];
        snprintf(before, sizeof(before), "The nearest minecraft:%.*s is at ", len > 40 ? 40 : len, arg);
        snprintf(link, sizeof(link), "[%d, ~, %d]", ox, oz);
        snprintf(after, sizeof(after), " (%d blocks away)", (int)sqrt((double)dx * dx + (double)dz * dz));
        snprintf(command, sizeof(command), "/tp @s %d %d %d", ox, ty, oz);
        sc_systemChatClick(client_fd, before, link, after, command);
        return;
      } else {
        n = snprintf(reply, sizeof(reply), "§cCould not find a structure of type \"minecraft:%.*s\" nearby", len, arg);
      }
      if (n > (int)sizeof(reply) - 1) n = sizeof(reply) - 1;
      sc_systemChat(client_fd, reply, n);
      return;
    }
    if (!strncmp(cmd, "!tp ", 4)) {
      // /tp <x> <y> <z>, or /tp @s <x> <y> <z> (what /locate's link runs)
      const char *tok[4]; int tlen[4], nt = 0;
      const char *p = cmd + 4;
      while (*p && nt < 4) {
        while (*p == ' ') p ++;
        if (!*p) break;
        tok[nt] = p;
        while (*p && *p != ' ') p ++;
        tlen[nt] = (int)(p - tok[nt]);
        nt ++;
      }
      while (*p == ' ') p ++;
      int first = (nt == 4 && tlen[0] == 2 && !strncmp(tok[0], "@s", 2)) ? 1 : 0;
      double tx, ty, tz;
      if (!*p && nt - first == 3 &&
          parseCoord(tok[first], tlen[first], player->x + 0.5, 1, &tx) &&
          parseCoord(tok[first + 1], tlen[first + 1], player->y, 0, &ty) &&
          parseCoord(tok[first + 2], tlen[first + 2], player->z + 0.5, 1, &tz)) {
        if (ty < -64 || ty > 320 || tx < -WORLD_EDGE || tx > WORLD_EDGE || tz < -WORLD_EDGE || tz > WORLD_EDGE) {
          sc_systemChat(client_fd, "§cOut of the world", (uint16_t)strlen("§cOut of the world"));
          return;
        }
        // A teleport is not a fall: measure fall damage from the arrival
        player->grounded_y = ty < 0 ? 0 : ty > 255 ? 255 : (uint8_t)ty;
        sc_synchronizePlayerPosition(client_fd, tx, ty, tz, player->yaw * 180.0f / 127.0f, 0);
        int n = snprintf(reply, sizeof(reply), "Teleported %s to %.1f, %.1f, %.1f", player->name, tx, ty, tz);
        sc_systemChat(client_fd, reply, n);
        return;
      }
      // Otherwise /tp <player>, below
    }
    if (!strncmp(cmd, "!tp ", 4) || !strncmp(cmd, "!kick ", 6)) {
      int start = cmd[1] == 't' ? 4 : 6, end = start;
      while (cmd[end] != ' ' && cmd[end] != '\0' && end < start + 16) end ++;
      PlayerData *target = getPlayerByName(start, end, recv_buffer);
      if (target == NULL) { sc_systemChat(client_fd, "Player not found", 16); return; }
      if (cmd[1] == 't') {
        uint8_t target_dim = player_dimension[target - player_data];
        if (target_dim != player_dimension[player - player_data]) {
          // In another dimension: go there (like vanilla's /tp)
          switchDimension(player, target_dim, target->x, target->y, target->z);
          return;
        }
        // A teleport is not a fall: measure fall damage from the arrival
        player->grounded_y = target->y;
        sc_synchronizePlayerPosition(client_fd, target->x + 0.5, target->y, target->z + 0.5, player->yaw * 180.0f / 127.0f, 0);
      } else {
        // The main loop sees the closed connection and cleans up normally
        shutdownClient(target->client_fd);
      }
      return;
    }
    #ifndef ESP_PLATFORM
    // Testing (PC builds only): where players are shown each mob, a line
    // "mobpos <slot> <type> <x> <y> <z> <yaw>" per mob in the player's
    // dimension (scenario_mobpkt.py)
    if (!strncmp(cmd, "!mobpos", 7)) {
      for (int i = 0; i < MAX_MOBS; i ++) {
        if (mob_data[i].type == 0 || (mob_data[i].data & 31) == 0) continue;
        if (mob_dimension[i] != player_dimension[player - player_data]) continue;
        float mx, my, mz;
        getMobRenderPos(i, &mx, &my, &mz);
        int n = snprintf(reply, sizeof(reply), "mobpos %d %d %.6f %.6f %.6f %d", i, mob_data[i].type, mx, my, mz, getMobRenderYaw(i));
        sc_systemChat(client_fd, reply, n);
      }
      sc_systemChat(client_fd, "mobpos end", 10);
      return;
    }
    #endif
    if (!strncmp(cmd, "!stats", 6)) {
      #ifdef ESP_PLATFORM
      int n = snprintf(reply, sizeof(reply), "§7players=%d heap=%u blocks=%d/%d (%dK) dim=%s rst=%s",
        client_count, (unsigned)esp_get_free_heap_size(), block_changes_count, MAX_BLOCK_CHANGES,
        blockPagesBytes() / 1024, dimensionName(current_dimension), resetReasonName());
      #else
      int n = snprintf(reply, sizeof(reply), "§7players=%d blocks=%d/%d dim=%s", client_count, block_changes_count, MAX_BLOCK_CHANGES, dimensionName(current_dimension));
      #endif
      sc_systemChat(client_fd, reply, n);
      return;
    }
    if (!strncmp(cmd, "!keepinv", 8)) {
      keep_inventory = !keep_inventory;
      int n = snprintf(reply, sizeof(reply), "§akeepInventory is now %s", keep_inventory ? "on" : "off");
      sc_systemChat(client_fd, reply, n);
      return;
    }
    if (!strncmp(cmd, "!vmterrain", 10)) {
      terrain_proxy_enabled = !terrain_proxy_enabled;
      int n = snprintf(reply, sizeof(reply), "§aVM terrain is now %s (from the next join or dimension change)", terrain_proxy_enabled ? "on" : "off");
      sc_systemChat(client_fd, reply, n);
      return;
    }
    if (!strncmp(cmd, "!toolbreak", 10)) {
      tools_break = !tools_break;
      int n = snprintf(reply, sizeof(reply), "§aTools breaking is now %s", tools_break ? "on" : "off");
      sc_systemChat(client_fd, reply, n);
      return;
    }
    if (!strncmp(cmd, "!difficulty", 11)) {
      static const char *const names[4] = { "Peaceful", "Easy", "Normal", "Hard" };
      // Takes a number (0-3) or a name, of which the first letter is enough
      char *arg = cmd + 11;
      while (*arg == ' ') arg ++;
      int value = -1;
      if (*arg >= '0' && *arg <= '3') value = *arg - '0';
      else for (int i = 0; i < 4; i ++) if ((*arg | 32) == (names[i][0] | 32)) value = i;
      if (*arg != '\0' && value == -1) {
        const char usage[] = "§7Usage: !difficulty [peaceful|easy|normal|hard]";
        sc_systemChat(client_fd, (char *)usage, (uint16_t)sizeof(usage) - 1);
        return;
      }
      if (value != -1 && value != difficulty) {
        difficulty = value;
        for (int i = 0; i < MAX_PLAYERS; i ++) {
          if (player_data[i].client_fd == -1) continue;
          if (getClientState(player_data[i].client_fd) != STATE_PLAY) continue;
          sc_changeDifficulty(player_data[i].client_fd, difficulty);
        }
      }
      int n = snprintf(reply, sizeof(reply), "§aDifficulty: %s", names[difficulty & 3]);
      sc_systemChat(client_fd, reply, n);
      return;
    }
    if (!strncmp(cmd, "!dim", 4)) { handleDimensionCommand(player, cmd + 4); return; }
    if (endFightCommand(client_fd, cmd)) return; // !endportal (src/endfight.c)
    if (!strncmp(cmd, "!dragon", 7)) { handleDragonCommand(player, cmd + 7); return; } // src/dragon.c
    if (!strncmp(cmd, "!seed", 5)) {
      int n = snprintf(reply, sizeof(reply), "§7Seed: %lu", (unsigned long)world_seed_raw);
      sc_systemChat(client_fd, reply, n);
      return;
    }
    if (!strncmp(cmd, "!newworld", 9) || !strncmp(cmd, "!restoreworld", 13)) {
      uint8_t restore = cmd[1] == 'r';
      int64_t now = get_program_time();
      // Ask first: the current world is replaced (it's kept as the backup)
      if (pending_world_fd != client_fd || pending_world_restore != restore || now - pending_world_time > 10000000) {
        pending_world_fd = client_fd;
        pending_world_restore = restore;
        pending_world_time = now;
        int n = snprintf(reply, sizeof(reply), restore
          ? "§eSwap this world with the backup? Type /restoreworld again within 10 s."
          : "§eStart a new world? This one becomes the backup. Type /newworld again within 10 s.");
        sc_systemChat(client_fd, reply, n);
        return;
      }
      pending_world_fd = -1;
      // Crafting grids, furnaces and cursors back into inventories, open
      // chests closed, so the saved copy of this world holds no stale state
      for (int i = 0; i < MAX_PLAYERS; i ++) {
        if (player_data[i].client_fd == -1) continue;
        enterPlayerDimension(&player_data[i]);
        returnCraftingItems(&player_data[i]);
      }
      enterPlayerDimension(player);
      int n;
      if (restore) {
        if (restorePreviousWorld()) {
          sc_systemChat(client_fd, "§cThere's no backup world", 27);
          return;
        }
        n = snprintf(reply, sizeof(reply), "§eRestored the backup world. Reconnect in a few seconds.");
      } else {
        // A seed after the command (any integer), or a random one
        char *arg = cmd + 9;
        while (*arg == ' ') arg ++;
        uint32_t seed = *arg ? (uint32_t)strtoll(arg, NULL, 10) : pickNewWorldSeed();
        if (startNewWorld(seed)) {
          sc_systemChat(client_fd, "§cCouldn't save the new seed", 30);
          return;
        }
        // A chosen seed is kept as it is, but say if it has no warped forest
        int warped = countNetherWarpedNearOrigin(seed, WARPED_CHECK_MIN) >= WARPED_CHECK_MIN;
        n = snprintf(reply, sizeof(reply), "§eNew world (seed %lu%s). Reconnect in a few seconds.", (unsigned long)seed,
          warped ? "" : ", no warped forest near spawn");
      }
      printf("%s by %s\n", restore ? "World restored" : "New world", player->name);
      restartServer(reply, n);
      return;
    }
    if (!strncmp(cmd, "!help", 5)) {
      static const char owner_help[] = "§7Owner commands:\n"
      "  /heal  /fly  /kit  /day  /night  /stats\n"
      "  /keepinv  /toolbreak  (toggles)\n"
      "  /difficulty <peaceful|easy|normal|hard>\n"
      "  /give <targets> <item> [count]  /locate structure <id>\n"
      "  /tp <player>  /kick <player>\n"
      "  /dim <overworld|nether|end>  (takes everyone)\n"
      "  /summon <creeper|spider|...> [dx dz]  /boom <power> [dx dy dz]\n"
      "  /seed  /newworld [seed]  /restoreworld\n"
      "  /msg <player> <message>  (! works too: !give obsidian)";
      sc_systemChat(client_fd, (char *)owner_help, (uint16_t)sizeof(owner_help) - 1);
      return;
    }
  }

  if (!strncmp((char *)recv_buffer, "!help", 5)) {
    // Send command guide
    const char help_msg[] = "§7Commands:\n"
    "  /msg <player> <message> - Send a private message\n"
    "  /spawn - Go back to spawn   /reload - Reload chunks around you\n"
    "  /help - Show this help message  (! works too)";
    sc_systemChat(client_fd, (char *)help_msg, (uint16_t)sizeof(help_msg) - 1);
    return;
  }

  // Handle fall-through case
  replyUnknownCommand(client_fd, player, message_len);

}

int cs_chat (int client_fd) {

  // To be safe, cap messages to 32 bytes before the buffer length
  readStringN(client_fd, 224);

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;

  size_t message_len = strlen((char *)recv_buffer);
  uint8_t name_len = strlen(player->name);

  // Standard chat message. Only owners have "!" commands; anyone else's
  // "!..." is chat, as on vanilla.
  if (recv_buffer[0] != '!' || !isOwner(player->name)) {

    // Shift message contents forward to make space for player name tag
    memmove(recv_buffer + name_len + 3, recv_buffer, message_len + 1);
    // Copy player name to index 1
    memcpy(recv_buffer + 1, player->name, name_len);
    // Surround player name with brackets and a space
    recv_buffer[0] = '<';
    recv_buffer[name_len + 1] = '>';
    recv_buffer[name_len + 2] = ' ';

    // Forward message to all connected players
    for (int i = 0; i < MAX_PLAYERS; i ++) {
      if (player_data[i].client_fd == -1) continue;
      if (player_data[i].flags & 0x20) continue;
      sc_systemChat(player_data[i].client_fd, (char *)recv_buffer, message_len + name_len + 3);
    }

    goto cleanup;
  }

  command_typed_in_chat = true;
  handleCommand(client_fd, player, message_len);
  command_typed_in_chat = false;


cleanup:
  readUint64(client_fd); // Ignore timestamp
  readUint64(client_fd); // Ignore salt
  // Ignore signature (if any)
  uint8_t has_signature = readByte(client_fd);
  if (has_signature) recv_all(client_fd, recv_buffer, 256, false);
  readVarInt(client_fd); // Ignore message count
  // Ignore acknowledgement bitmask and checksum
  recv_all(client_fd, recv_buffer, 4, false);

  return 0;
}

// C->S Chat Command: a /command (sent without the slash). It runs exactly
// like the same command typed with "!".
int cs_chatCommand (int client_fd) {

  // Leave room for the "!" in front
  readStringN(client_fd, 223);

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;

  size_t len = strlen((char *)recv_buffer);
  memmove(recv_buffer + 1, recv_buffer, len + 1);
  recv_buffer[0] = '!';
  handleCommand(client_fd, player, len + 1);

  return 0;
}

// S->C Declare Commands: the client autocompletes and highlights the
// /commands in it (item names, player names, options). Owners get theirs;
// everyone else gets only vanilla's non-op commands.
int sc_declareCommands (int client_fd) {

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;

  const uint8_t *tree = commands_player;
  uint16_t size = sizeof(commands_player);
  if (isOwner(player->name)) {
    if (isOwnerAuthed(client_fd)) tree = commands_owner, size = sizeof(commands_owner);
    else tree = commands_owner_basic, size = sizeof(commands_owner_basic);
  }

  writeVarInt(client_fd, 1 + size);
  writeByte(client_fd, 0x10);
  send_all(client_fd, tree, size);

  return 0;
}

// C->S Interact
int cs_interact (int client_fd) {

  int entity_id = readVarInt(client_fd);
  uint8_t type = readByte(client_fd);

  uint8_t hand = 0;
  if (type == 2) {
    // Ignore target coordinates
    recv_all(client_fd, recv_buffer, 12, false);
  }
  if (type != 1) {
    // The hand (main 0, off 1): villagers trade with the main hand's
    hand = readByte(client_fd);
  }

  // Ignore sneaking flag
  recv_all(client_fd, recv_buffer, 1, false);

  // Entity IDs are players' fds (mux.c: VFD_BASE and up) and -2 down to
  // -400ish for the rest; far-off ones would overflow the index arithmetic
  if (entity_id < -100000 || entity_id > 0x40000000) return 1;

  if (type == 1 && handleCrystalHit(entity_id, client_fd)) return 0; // End crystals (src/endfight.c)
  { PlayerData *attacker; if (type == 1 && !getPlayerData(client_fd, &attacker) && handleDragonHit(entity_id, attacker)) return 0; } // src/dragon.c
  if (type == 0) { // Interact
    // Villagers trade (src/villager.c)
    if (villagerInteract(entity_id, client_fd, hand)) return 0;
    interactEntity(entity_id, client_fd);
  } else if (type == 1) { // Attack
    // The damage comes from the held item and the attack indicator
    hurtEntity(entity_id, client_fd, D_player_attack, 1);
  }

  return 0;
}

// C->S Select Trade: a trade picked in the villager's list
int cs_selectTrade (int client_fd) {
  int index = readVarInt(client_fd);
  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;
  villagerSelectTrade(player, index);
  return 0;
}

// S->C Entity Event
int sc_entityEvent (int client_fd, int entity_id, uint8_t status) {

  writeVarInt(client_fd, 6);
  writeByte(client_fd, 0x1E);

  writeUint32(client_fd, entity_id);
  writeByte(client_fd, status);

  return 0;
}

// S->C Remove Entities, but for only one entity per packet
int sc_removeEntity (int client_fd, int entity_id) {

  writeVarInt(client_fd, 2 + sizeVarInt(entity_id));
  writeByte(client_fd, 0x46);

  writeByte(client_fd, 1);
  writeVarInt(client_fd, entity_id);

  return 0;
}

// C->S Player Input
int cs_playerInput (int client_fd) {

  uint8_t flags = readByte(client_fd);

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;

  // Set or clear sneaking flag
  if (flags & 0x20) player->flags |= 0x04;
  else player->flags &= ~0x04;

  broadcastPlayerMetadata(player);

  return 0;
}

// C->S Player Command
int cs_playerCommand (int client_fd) {

  readVarInt(client_fd); // Ignore entity ID
  uint8_t action = readByte(client_fd);
  readVarInt(client_fd); // Ignore "Jump Boost" value

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;

  // Leave Bed
  if (action == 0) { leaveBed(player); return 0; }
  // Handle sprinting
  if (action == 1) player->flags |= 0x08;
  else if (action == 2) player->flags &= ~0x08;

  broadcastPlayerMetadata(player);

  return 0;
}

// S->C Pickup Item (take_item_entity)
int sc_pickupItem (int client_fd, int collected, int collector, uint8_t count) {

  writeVarInt(client_fd, 1 + sizeVarInt(collected) + sizeVarInt(collector) + sizeVarInt(count));
  writeByte(client_fd, 0x75);

  writeVarInt(client_fd, collected);
  writeVarInt(client_fd, collector);
  writeVarInt(client_fd, count);

  return 0;
}

// S->C Change Difficulty
int sc_changeDifficulty (int client_fd, uint8_t level) {

  writeVarInt(client_fd, 3);
  writeByte(client_fd, 0x0A);

  writeByte(client_fd, level); // 0: peaceful, 1: easy, 2: normal, 3: hard
  writeByte(client_fd, true); // Locked, players can't change it

  return 0;
}

// S->C Set Entity Velocity, in 1/8000 of a block per vanilla tick (50 ms).
// Sent for a player's own entity, it pushes them (knockback).
int sc_setEntityVelocity (int client_fd, int id, int16_t vx, int16_t vy, int16_t vz) {

  writeVarInt(client_fd, 7 + sizeVarInt(id));
  writeByte(client_fd, 0x5E);

  writeVarInt(client_fd, id);
  writeUint16(client_fd, vx);
  writeUint16(client_fd, vy);
  writeUint16(client_fd, vz);

  return 0;
}

// S->C Entity Sound Effect, plays a sound_event registry entry at an entity
int sc_entitySoundEffect (int client_fd, int sound_id, uint8_t category, int entity_id, float volume, float pitch) {

  // The registry ID is sent plus one; 0 would mean an inline sound follows
  writeVarInt(client_fd, 17 + sizeVarInt(sound_id + 1) + sizeVarInt(category) + sizeVarInt(entity_id));
  writeByte(client_fd, 0x6D);

  writeVarInt(client_fd, sound_id + 1);
  writeVarInt(client_fd, category);
  writeVarInt(client_fd, entity_id);
  writeFloat(client_fd, volume);
  writeFloat(client_fd, pitch);
  writeUint64(client_fd, fast_rand()); // Seed for picking a sound variant

  return 0;
}

// C->S Player Loaded
int cs_playerLoaded (int client_fd) {

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;

  // Redirect handling to player join procedure
  handlePlayerJoin(player);

  return 0;
}

// S->C Registry Data (multiple packets) and Update Tags (configuration, multiple packets)
int sc_registries (int client_fd) {

  printf("Sending Registries\n\n");
  send_all(client_fd, registries_bin, sizeof(registries_bin));

  printf("Sending Tags\n\n");
  send_all(client_fd, tags_bin, sizeof(tags_bin));

  return 0;

}

// S->C Spawn Entity with a velocity (in 1/8000 of a block per vanilla tick,
// like Set Entity Velocity) and the type-specific data field, which for
// projectiles is the shooter's entity ID
int sc_spawnEntityMoving (
  int client_fd, int id, uint8_t *uuid, int type,
  double x, double y, double z, uint8_t yaw, uint8_t pitch,
  int data, int16_t vx, int16_t vy, int16_t vz
) {

  writeVarInt(client_fd, 50 + sizeVarInt(id) + sizeVarInt(type) + sizeVarInt(data));
  writeByte(client_fd, 0x01);

  writeVarInt(client_fd, id); // Entity ID
  send_all(client_fd, uuid, 16); // Entity UUID
  writeVarInt(client_fd, type); // Entity type

  // Position
  writeDouble(client_fd, x);
  writeDouble(client_fd, y);
  writeDouble(client_fd, z);

  // Angles: pitch, yaw, head yaw
  writeByte(client_fd, pitch);
  writeByte(client_fd, yaw);
  writeByte(client_fd, yaw);

  writeVarInt(client_fd, data);

  // Velocity
  writeUint16(client_fd, vx);
  writeUint16(client_fd, vy);
  writeUint16(client_fd, vz);

  return 0;
}

// Slot data of a Set Equipment entry: count, item ID, no components added
// or removed. Item 0 empties the slot.
static int sizeEquipmentItem (uint16_t item) {
  return item ? 1 + sizeItemWire(item) : 1;
}
static void writeEquipmentItem (int client_fd, uint16_t item) {
  if (item) {
    writeVarInt(client_fd, 1);
    writeItemWire(client_fd, item);
  } else writeVarInt(client_fd, 0);
}

// S->C Set Equipment, for one slot: 0 main hand, 1 off hand, 2-5 armor
// from feet to head. Item 0 empties the slot.
int sc_setEquipment (int client_fd, int id, uint8_t slot, uint16_t item) {

  writeVarInt(client_fd, 2 + sizeVarInt(id) + sizeEquipmentItem(item));
  writeByte(client_fd, 0x5F);

  writeVarInt(client_fd, id);
  // Equipment slot, without bit 0x80 (that would mean another one follows)
  writeByte(client_fd, slot);
  writeEquipmentItem(client_fd, item);

  return 0;
}

// What a player shows in equipment slot 0 (main hand), 1 (off hand, server
// slot 40) or 2-5 (armor from feet to head, server slots 36-39)
static uint16_t playerEquipment (PlayerData *player, uint8_t slot) {
  uint8_t i = slot == 0 ? player->hotbar : slot == 1 ? 40 : 34 + slot;
  return player->inventory_count[i] ? player->inventory_items[i] : 0;
}

// S->C Set Equipment with all six slots another player shows, in one
// packet: bit 0x80 of a slot means another entry follows
int sc_setPlayerEquipment (int client_fd, PlayerData *player) {

  int length = 1 + sizeVarInt(player->client_fd);
  for (uint8_t slot = 0; slot < 6; slot ++) {
    length += 1 + sizeEquipmentItem(playerEquipment(player, slot));
  }
  writeVarInt(client_fd, length);
  writeByte(client_fd, 0x5F);

  writeVarInt(client_fd, player->client_fd);
  for (uint8_t slot = 0; slot < 6; slot ++) {
    writeByte(client_fd, slot < 5 ? slot | 0x80 : slot);
    writeEquipmentItem(client_fd, playerEquipment(player, slot));
  }

  return 0;
}

// S->C Set Entity Metadata for 1-byte values: `count` entries of (index,
// serializer, value), serializer 0 for a Byte or 8 for a Boolean
int sc_setEntityDataBytes (int client_fd, int id, const uint8_t *entries, int count) {

  writeVarInt(client_fd, 2 + sizeVarInt(id) + 3 * count);
  writeByte(client_fd, 0x5C);

  writeVarInt(client_fd, id);
  for (int i = 0; i < count; i ++) {
    writeByte(client_fd, entries[3 * i]); // Index
    writeByte(client_fd, entries[3 * i + 1]); // Serializer (a VarInt, < 128)
    writeByte(client_fd, entries[3 * i + 2]); // Value
  }
  writeByte(client_fd, 0xFF); // End

  return 0;
}

// S->C Set Entity Metadata with a living entity's health (index 9, a
// float). Other players see a player whose health is 0 fall over.
int sc_setEntityHealth (int client_fd, int id, float health) {

  writeVarInt(client_fd, 8 + sizeVarInt(id));
  writeByte(client_fd, 0x5C);

  writeVarInt(client_fd, id);
  writeByte(client_fd, 9); // Index (health)
  writeByte(client_fd, 3); // Serializer (float)
  writeFloat(client_fd, health);
  writeByte(client_fd, 0xFF); // End

  return 0;
}

// S->C Combat Death (player_combat_kill): the message the death screen
// shows, sent to the player who died
int sc_playerCombatKill (int client_fd, int id, const char *message, uint16_t len) {

  writeVarInt(client_fd, 4 + sizeVarInt(id) + len);
  writeByte(client_fd, 0x3D);

  writeVarInt(client_fd, id);
  // String NBT tag
  writeByte(client_fd, 8);
  writeUint16(client_fd, len);
  send_all(client_fd, message, len);

  return 0;
}

// S->C Sound Effect: a registry sound event (sound IDs from
// notchian/generated/reports/registries.json, minecraft:sound_event) at a
// position. category: 4 block, 5 hostile, 6 neutral, 7 player.
int sc_sound (int client_fd, int sound, int category, double x, double y, double z, float volume, float pitch) {
  int id = sound + 1; // Holder: registry ID + 1 (0 would be an inline event)
  writeVarInt(client_fd, 1 + sizeVarInt(id) + sizeVarInt(category) + 12 + 8 + 8);
  writeByte(client_fd, 0x6E);
  writeVarInt(client_fd, id);
  writeVarInt(client_fd, category);
  writeUint32(client_fd, (uint32_t)(int32_t)lrint(x * 8.0));
  writeUint32(client_fd, (uint32_t)(int32_t)lrint(y * 8.0));
  writeUint32(client_fd, (uint32_t)(int32_t)lrint(z * 8.0));
  writeFloat(client_fd, volume);
  writeFloat(client_fd, pitch);
  writeUint64(client_fd, fast_rand());
  return 0;
}

// S->C World Event (level_event): a sound and/or particles the client plays
// by itself, e.g. 1032 portal travel, 1501 lava fizzing
int sc_levelEvent (int client_fd, int event, int x, int y, int z, int data) {

  writeVarInt(client_fd, 18);
  writeByte(client_fd, 0x28);

  writeUint32(client_fd, event);
  writeUint64(client_fd, (((uint64_t)x & 0x3FFFFFF) << 38) | (((uint64_t)z & 0x3FFFFFF) << 12) | ((uint64_t)y & 0xFFF));
  writeUint32(client_fd, data);
  writeByte(client_fd, false); // Not heard everywhere

  return 0;
}
