#include <stdio.h>
#include <string.h>

#ifdef ESP_PLATFORM
  #include "lwip/sockets.h"
  #include "lwip/netdb.h"
  #include "esp_task_wdt.h"
  #include "esp_system.h"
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
#include "tools.h"
#include "varnum.h"
#include "registries.h"
#include "worldgen.h"
#include "crafting.h"
#include "procedures.h"
#include "packets.h"
#include "dimension.h"
#include "portal.h"

// S->C Status Response (server list ping)
int sc_statusResponse (int client_fd) {

  char header[] = "{"
    "\"version\":{\"name\":\"1.21.8\",\"protocol\":772},"
    "\"description\":{\"text\":\"";
  char footer[] = "\"}}";

  uint16_t string_len = sizeof(header) + sizeof(footer) + motd_len - 2;

  writeVarInt(client_fd, 1 + string_len + sizeVarInt(string_len));
  writeByte(client_fd, 0x00);

  writeVarInt(client_fd, string_len);
  send_all(client_fd, header, sizeof(header) - 1);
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

  writeUint64(client_fd, ((x & 0x3FFFFFF) << 38) | ((z & 0x3FFFFFF) << 12) | (y & 0xFFF));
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
    for (int i = 0; i < 2048; i ++) chunk_section[i] = 0xFF;
    for (int i = 0; i < 18; i ++) {
      writeVarInt(client_fd, 2048);
      send_all(client_fd, chunk_section, 2048);
    }
    writeVarInt(client_fd, 0); // no block light arrays
    return;
  }

  Deflater d = { .out = chunk_section, .a = 1 };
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
  sendCompressedPacket(client_fd, d.out, d.pos, d.raw_len);
}

// Whether any block change falls in the 16x16x16 section at x0, cy, z0
static int sectionHasBlockChanges (int x0, int cy, int z0) {
  for (int b = 0; b < block_changes_count; b ++) {
    if (block_changes[b].block == 0xFF) continue;
    if (block_changes[b].x >= x0 && block_changes[b].x < x0 + 16 &&
        block_changes[b].y >= cy && block_changes[b].y < cy + 16 &&
        block_changes[b].z >= z0 && block_changes[b].z < z0 + 16) return 1;
  }
  return 0;
}

// Sending block updates changes light prediciton on the client.
// Light-emitting blocks are omitted from chunk data so that they can
// be overlayed here. This seems to be cheaper than sending actual
// block light data.
static void sendBlockUpdateOverlay (int client_fd, int x, int z) {
  for (int i = 0; i < block_changes_count; i ++) {
    #ifdef ALLOW_CHESTS
      if (block_changes[i].block != B_torch && block_changes[i].block != B_chest) continue;
    #else
      if (block_changes[i].block != B_torch) continue;
    #endif
    if (block_changes[i].x < x || block_changes[i].x >= x + 16) continue;
    if (block_changes[i].z < z || block_changes[i].z >= z + 16) continue;
    sc_blockUpdate(client_fd, block_changes[i].x, block_changes[i].y, block_changes[i].z, block_changes[i].block);
  }
}

/*
 * Chunk Data for the Nether and the End: 16 sections, Y 0 to 255. Neither
 * has sky light, so there's no Update Light packet and the chunk's own
 * light data is empty (block light from lava or glowstone isn't sent).
 * Sections with no terrain and no block changes go out as plain air.
 */
static int sc_chunkDataOtherDimension (int client_fd, int _x, int _z) {

  int x = _x * 16, z = _z * 16;
  uint16_t air = getDimensionAirSections(x, z);
  // Biome for the sections that are all air
  uint8_t biome = getDimensionBiome(x, z);

  uint16_t built = 0; // Sections with blocks in them
  int built_count = 0;
  for (int i = 0; i < 16; i ++) {
    if (!(air & (1u << i)) || sectionHasBlockChanges(x, i * 16, z)) {
      built |= 1u << i;
      built_count ++;
    }
  }

  const int chunk_data_size = (4101 + sizeVarInt(256) + sizeof(network_block_palette)) * built_count + 6 * (16 - built_count);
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
    writeUint16(client_fd, 4096); // block count
    writeByte(client_fd, 8); // bits per entry
    writeVarInt(client_fd, 256); // block palette length
    // block palette as varint buffer
    send_all(client_fd, network_block_palette, sizeof(network_block_palette));
    // chunk section buffer
    uint8_t section_biome = buildDimensionSection(x, i * 16, z);
    send_all(client_fd, chunk_section, 4096);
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

  return 0;

}

int sc_chunkDataAndUpdateLight (int client_fd, int _x, int _z) {

  // The Nether and the End are 16 sections tall and have no sky light
  if (current_dimension != DIM_overworld) return sc_chunkDataOtherDimension(client_fd, _x, _z);

  // Find which of the 20 terrain sections are pure air (entirely above the
  // ground + trees, with no player changes). Those are sent as a tiny
  // 6-byte "all air" section instead of ~4.7 KB of block data each.
  int x0 = _x * 16, z0 = _z * 16;
  // Same column data buildChunkSection uses, so both agree on what's air
  int max_height = prepareChunkColumn(x0, z0);
  uint32_t air_sections = 0;
  int air_count = 0;
  for (int i = 0; i < 20; i ++) {
    int cy = i * 16;
    if (cy <= max_height + 8) continue;
    if (!sectionHasBlockChanges(x0, cy, z0)) { air_sections |= 1u << i; air_count ++; }
  }

  const int chunk_data_size = (4101 + sizeVarInt(256) + sizeof(network_block_palette)) * (20 - air_count) + 6 * (12 + air_count);
  // 18 lit sections sent as arrays; the 8 dark bottom ones are flagged empty
  const int light_data_size = 6; // all-empty light, see sc_updateLight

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
  uint8_t last_biome = 0;
  for (int i = 0; i < 20; i ++) {
    y = i * 16;
    if (air_sections & (1u << i)) {
      writeUint16(client_fd, 0); // no non-air blocks
      writeByte(client_fd, 0); // single-value palette
      writeVarInt(client_fd, 0); // air
      writeByte(client_fd, 0); // biome bits
      writeByte(client_fd, last_biome); // biome palette
      continue;
    }
    writeUint16(client_fd, 4096); // block count
    writeByte(client_fd, 8); // bits per entry
    writeVarInt(client_fd, 256); // block palette length
    // block palette as varint buffer
    send_all(client_fd, network_block_palette, sizeof(network_block_palette));
    // chunk section buffer
    uint8_t biome = buildChunkSection(x, y, z);
    last_biome = biome;
    send_all(client_fd, chunk_section, 4096);
    // biome data
    writeByte(client_fd, 0); // bits per entry
    writeByte(client_fd, biome); // biome palette
    // yield to idle task
    task_yield();
  }

  // send 8 chunk sections (up to Y=192) with no blocks
  for (int i = 0; i < 8; i ++) {
    writeUint16(client_fd, 4096); // block count
    writeByte(client_fd, 0); // block bits
    writeVarInt(client_fd, 0); // block palette (air)
    writeByte(client_fd, 0); // biome bits
    writeByte(client_fd, 0); // biome palette
  }
  // yield to idle task
  task_yield();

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

  return 0;

}

// S->C Clientbound Keep Alive (play)
int sc_keepAlive (int client_fd) {

  writeVarInt(client_fd, 9);
  writeByte(client_fd, 0x26);

  writeUint64(client_fd, 0);

  return 0;
}

// S->C Set Container Slot
int sc_setContainerSlot (int client_fd, int window_id, uint16_t slot, uint8_t count, uint16_t item) {

  writeVarInt(client_fd,
    1 +
    sizeVarInt(window_id) +
    1 + 2 +
    sizeVarInt(count) +
    (count > 0 ? sizeVarInt(item) + 2 : 0)
  );
  writeByte(client_fd, 0x14);

  writeVarInt(client_fd, window_id);
  writeVarInt(client_fd, 0);
  writeUint16(client_fd, slot);

  writeVarInt(client_fd, count);
  if (count > 0) {
    writeVarInt(client_fd, item);
    writeVarInt(client_fd, 0);
    writeVarInt(client_fd, 0);
  }

  return 0;

}

// S->C Block Update
int sc_blockUpdate (int client_fd, int64_t x, int64_t y, int64_t z, uint8_t block) {
  writeVarInt(client_fd, 9 + sizeVarInt(block_palette[block]));
  writeByte(client_fd, 0x08);
  writeUint64(client_fd, ((x & 0x3FFFFFF) << 38) | ((z & 0x3FFFFFF) << 12) | (y & 0xFFF));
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
  int y = pos << 52 >> 52;
  int z = pos << 26 >> 38;

  readByte(client_fd); // ignore face

  int sequence = readVarInt(client_fd);
  sc_acknowledgeBlockChange(client_fd, sequence);

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;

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
  int yaw_deg = (int)yaw % 360;
  if (yaw_deg >= 180) yaw_deg -= 360;
  if (yaw_deg < -180) yaw_deg += 360;
  player->yaw = yaw_deg * 127 / 180;
  player->pitch = pitch / 90.0f * 127.0f;

  // Raising a shield, in either hand
  if (startBlocking(player, hand)) {}
  // Buckets aim with the exact rotation from the packet (portal.c)
  else if (hand == 0 && useBucket(player, yaw, pitch, sequence)) {}
  // Everything else is only used from the main hand
  else if (hand == 0) handlePlayerUseItem(player, 0, 0, 0, 255);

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

  // A bucket's Use Item follows this one (portal.c)
  noteUseItemOn(player, x, y, z, face, cursor_x, cursor_y, cursor_z, sequence);
  handlePlayerUseItem(player, x, y, z, face);

  // Acknowledge after the block changes (see cs_useItem)
  sc_acknowledgeBlockChange(client_fd, sequence);

  return 0;
}

// C->S Click Container
int cs_clickContainer (int client_fd) {

  int window_id = readVarInt(client_fd);

  readVarInt(client_fd); // ignore state id

  int16_t clicked_slot = readInt16(client_fd);
  uint8_t button = readByte(client_fd);
  uint8_t mode = readVarInt(client_fd);

  int changes_count = readVarInt(client_fd);

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;

  uint8_t apply_changes = true;
  // prevent dropping items
  if (mode == 4 && clicked_slot != -999) {
    // when using drop button, re-sync the respective slot
    uint8_t slot = clientSlotToServerSlot(window_id, clicked_slot);
    sc_setContainerSlot(client_fd, window_id, clicked_slot, player->inventory_count[slot], player->inventory_items[slot]);
    apply_changes = false;
  } else if (mode == 0 && clicked_slot == -999) {
    // when clicking outside inventory, return the dropped item to the player
    if (button == 0) {
      givePlayerItem(player, player->flagval_16, player->flagval_8);
      player->flagval_16 = 0;
      player->flagval_8 = 0;
    } else {
      givePlayerItem(player, player->flagval_16, 1);
      player->flagval_8 -= 1;
      if (player->flagval_8 == 0) player->flagval_16 = 0;
    }
    apply_changes = false;
  }

  uint8_t slot, count, craft = false;
  uint16_t item;
  int tmp;

  uint16_t *p_item;
  uint8_t *p_count;

  #ifdef ALLOW_CHESTS
  // See the handlePlayerUseItem function for more info on this hack
  uint8_t *storage_ptr;
  memcpy(&storage_ptr, player->craft_items, sizeof(storage_ptr));
  #endif

  for (int i = 0; i < changes_count; i ++) {

    slot = clientSlotToServerSlot(window_id, readUint16(client_fd));
    // slots outside of the inventory overflow into the crafting buffer
    if (slot > 40 && apply_changes) craft = true;

    #ifdef ALLOW_CHESTS
    if (window_id == 2 && slot > 40) {
      // No chest open (anymore): a dimension switch closes it, and a click
      // may still have been on its way
      if (!(player->flags & 0x80)) return 1;
      // Get item pointers from the player's storage pointer
      // See the handlePlayerUseItem function for more info on this hack
      p_item = (uint16_t *)(storage_ptr + (slot - 41) * 3);
      p_count = storage_ptr + (slot - 41) * 3 + 2;
    } else
    #endif
    {
      // Prevent accessing crafting-related slots when craft_items is locked
      if (slot > 40 && player->flags & 0x80) return 1;
      p_item = &player->inventory_items[slot];
      p_count = &player->inventory_count[slot];
    }

    if (!readByte(client_fd)) { // no item?
      if (slot != 255 && apply_changes) {
        *p_item = 0;
        *p_count = 0;
        #ifdef ALLOW_CHESTS
        if (window_id == 2 && slot > 40) {
          broadcastChestUpdate(client_fd, storage_ptr, 0, 0, slot - 41);
        }
        #endif
      }
      continue;
    }

    item = readVarInt(client_fd);
    count = (uint8_t)readVarInt(client_fd);

    // ignore components
    readLengthPrefixedData(client_fd);
    readLengthPrefixedData(client_fd);

    if (count > 0 && apply_changes) {
      *p_item = item;
      *p_count = count;
      #ifdef ALLOW_CHESTS
      if (window_id == 2 && slot > 40) {
        broadcastChestUpdate(client_fd, storage_ptr, item, count, slot - 41);
      }
      #endif
    }

  }

  // window 0 is player inventory, window 12 is crafting table
  if (craft && (window_id == 0 || window_id == 12)) {
    getCraftingOutput(player, &count, &item);
    sc_setContainerSlot(client_fd, window_id, 0, count, item);
  } else if (window_id == 14) { // furnace
    getSmeltingOutput(player);
    for (int i = 0; i < 3; i ++) {
      sc_setContainerSlot(client_fd, window_id, i, player->craft_count[i], player->craft_items[i]);
    }
  }

  // assign cursor-carried item slot
  if (readByte(client_fd)) {
    player->flagval_16 = readVarInt(client_fd);
    player->flagval_8 = readVarInt(client_fd);
    // ignore components
    readLengthPrefixedData(client_fd);
    readLengthPrefixedData(client_fd);
  } else {
    player->flagval_16 = 0;
    player->flagval_8 = 0;
  }

  return 0;

}

// S->C Set Cursor Item
int sc_setCursorItem (int client_fd, uint16_t item, uint8_t count) {

  writeVarInt(client_fd, 1 + sizeVarInt(count) + (count != 0 ? sizeVarInt(item) + 2 : 0));
  writeByte(client_fd, 0x59);

  writeVarInt(client_fd, count);
  if (count == 0) return 0;

  writeVarInt(client_fd, item);

  // Skip components
  writeByte(client_fd, 0);
  writeByte(client_fd, 0);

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

  // Forward animation to all connected players
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    PlayerData* other_player = &player_data[i];

    if (other_player->client_fd == -1) continue;
    if (other_player->client_fd == player->client_fd) continue;
    if (other_player->flags & 0x20) continue;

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

  // Switching away from a raised shield lowers it
  if (slot != player->hotbar) stopBlocking(player, 0);
  player->hotbar = slot;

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

  // return all items in crafting slots to the player
  // or, in the case of chests, simply clear the storage pointer
  for (uint8_t i = 0; i < 9; i ++) {
    if (window_id != 2) {
      givePlayerItem(player, player->craft_items[i], player->craft_count[i]);
      uint8_t client_slot = serverSlotToClientSlot(window_id, 41 + i);
      if (client_slot != 255) sc_setContainerSlot(player->client_fd, window_id, client_slot, 0, 0);
    }
    player->craft_items[i] = 0;
    player->craft_count[i] = 0;
    // Unlock craft_items
    player->flags &= ~0x80;
  }

  givePlayerItem(player, player->flagval_16, player->flagval_8);
  sc_setCursorItem(client_fd, 0, 0);
  player->flagval_16 = 0;
  player->flagval_8 = 0;

  return 0;
}

// S->C Player Info Update, "Add Player" action
int sc_playerInfoUpdateAddPlayer (int client_fd, PlayerData player) {

  writeVarInt(client_fd, 21 + strlen(player.name)); // Packet length
  writeByte(client_fd, 0x3F); // Packet ID

  writeByte(client_fd, 0x01); // EnumSet: Add Player
  writeByte(client_fd, 1); // Player count (1 per packet)

  // Player UUID
  send_all(client_fd, player.uuid, 16);
  // Player name
  writeByte(client_fd, strlen(player.name));
  send_all(client_fd, player.name, strlen(player.name));
  // Properties (don't send any)
  writeByte(client_fd, 0);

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

// S->C Spawn Entity (from PlayerData)
int sc_spawnEntityPlayer (int client_fd, PlayerData player) {
  return sc_spawnEntity(
    client_fd,
    player.client_fd, player.uuid, 149,
    player.x > 0 ? (double)player.x + 0.5 : (double)player.x - 0.5,
    player.y,
    player.z > 0 ? (double)player.z + 0.5 : (float)player.z - 0.5,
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
  writeFloat(client_fd, (float)(saturation - 200) / 500.0f);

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

// S->C Respawn after death, in the dimension everyone is in
int sc_respawn (int client_fd) {
  return sc_respawnDimension(client_fd, current_dimension, 0);
}

// C->S Client Status
int cs_clientStatus (int client_fd) {

  uint8_t id = readByte(client_fd);

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;

  if (id == 0) {
    // Only the dead can respawn (vanilla ignores this otherwise)
    if (player->health != 0) return 0;
    #if !RESPAWN_IN_CURRENT_DIMENSION
    // Dying in the Nether or the End takes everyone back to the Overworld:
    // the others to where they left it, this player to world spawn
    if (current_dimension != DIM_overworld) {
      respawnPlayer(player);
      int x, y, z;
      getDefaultArrival(DIM_overworld, player->x, player->y, player->z, &x, &y, &z);
      switchDimension(DIM_overworld, x, y, z, NULL);
      sc_changeDifficulty(client_fd, difficulty);
      return 0;
    }
    #endif
    sc_respawn(client_fd);
    // Their items were already kept or cleared when they died
    respawnPlayer(player);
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

int cs_chat (int client_fd) {

  // To be safe, cap messages to 32 bytes before the buffer length
  readStringN(client_fd, 224);

  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return 1;

  size_t message_len = strlen((char *)recv_buffer);
  uint8_t name_len = strlen(player->name);

  if (recv_buffer[0] != '!') { // Standard chat message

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

  // Handle chat commands

  if (!strncmp((char *)recv_buffer, "!msg", 4)) {

    int target_offset = 5;
    int target_end_offset = 0;
    int text_offset = 0;

    // Skip spaces after "!msg"
    while (recv_buffer[target_offset] == ' ') target_offset++;
    target_end_offset = target_offset;
    // Extract target name
    while (recv_buffer[target_end_offset] != ' ' && recv_buffer[target_end_offset] != '\0' && target_end_offset < 21) target_end_offset++;
    text_offset = target_end_offset;
    // Skip spaces before message
    while (recv_buffer[text_offset] == ' ') text_offset++;

    // Send usage guide if arguments are missing
    if (target_offset == target_end_offset || target_end_offset == text_offset) {
      sc_systemChat(client_fd, "§7Usage: !msg <player> <message>", 33);
      goto cleanup;
    }

    // Query the target player
    PlayerData *target = getPlayerByName(target_offset, target_end_offset, recv_buffer);
    if (target == NULL) {
      sc_systemChat(client_fd, "Player not found", 16);
      goto cleanup;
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

    goto cleanup;
  }

  // Anyone: get unstuck. !spawn returns to world spawn, !reload resends
  // the chunks around you. Both rerun the normal spawn sequence.
  if (!strncmp((char *)recv_buffer, "!spawn", 6) || !strncmp((char *)recv_buffer, "!reload", 7)) {
    if (recv_buffer[1] == 's') {
      // World spawn, or in the Nether and the End, where the group arrived
      moveToDimensionSpawn(player);
    }
    spawnPlayer(player);
    goto cleanup;
  }

  // Owner login: right name and right password
  if (!strncmp((char *)recv_buffer, "!op ", 4) && isOwner(player->name)) {
    if (!strcmp((char *)recv_buffer + 4, OWNER_PASSWORD)) {
      clearOwnerAuth(client_fd);
      for (int i = 0; i < MAX_PLAYERS; i ++) if (owner_fds[i] == -1) { owner_fds[i] = client_fd; break; }
      sc_systemChat(client_fd, "§aOwner commands unlocked. Type !help", 38);
    } else {
      printf("Wrong owner password attempt from %s\n", player->name);
      sc_systemChat(client_fd, "§7Unknown command", 18);
    }
    goto cleanup;
  }

  // Owner-only admin commands (see OWNER_NAMES in globals.h)
  if (isOwner(player->name) && isOwnerAuthed(client_fd)) {
    char *cmd = (char *)recv_buffer;
    char reply[96];

    if (!strncmp(cmd, "!heal", 5)) {
      player->health = 20; player->hunger = 20; player->saturation = 2500;
      sc_setHealth(client_fd, player->health, player->hunger, player->saturation);
      sc_systemChat(client_fd, "§aHealed", 9);
      goto cleanup;
    }
    if (!strncmp(cmd, "!day", 4) || !strncmp(cmd, "!night", 6)) {
      world_time = cmd[1] == 'd' ? 1000 : 13000;
      for (int i = 0; i < MAX_PLAYERS; i ++) {
        if (player_data[i].client_fd == -1) continue;
        sc_updateTime(player_data[i].client_fd, world_time);
      }
      goto cleanup;
    }
    if (!strncmp(cmd, "!fly", 4)) {
      // All player flag bits are taken, so track flight separately
      static uint8_t flying[MAX_PLAYERS];
      int idx = player - player_data;
      flying[idx] = !flying[idx];
      // 0x04 = allow flying, 0x01 = invulnerable
      sc_playerAbilities(client_fd, flying[idx] ? 0x05 : 0x00);
      if (flying[idx]) sc_systemChat(client_fd, "§aFlight on (double-tap space)", 31);
      else sc_systemChat(client_fd, "§aFlight off", 13);
      goto cleanup;
    }
    if (!strncmp(cmd, "!kit", 4)) {
      givePlayerItem(player, I_diamond_sword, 1);
      givePlayerItem(player, I_diamond_pickaxe, 1);
      givePlayerItem(player, I_cooked_beef, 32);
      givePlayerItem(player, I_oak_planks, 64);
      givePlayerItem(player, I_torch, 32);
      sc_systemChat(client_fd, "§aKit given", 12);
      goto cleanup;
    }
    if (!strncmp(cmd, "!give ", 6)) {
      int id = 0, count = 1;
      sscanf(cmd + 6, "%d %d", &id, &count);
      if (count < 1) count = 1;
      if (count > 64) count = 64;
      if (id <= 0) { sc_systemChat(client_fd, "§7Usage: !give <item id> [count]", 33); goto cleanup; }
      givePlayerItem(player, id, count);
      int n = snprintf(reply, sizeof(reply), "§aGave %d of item %d", count, id);
      sc_systemChat(client_fd, reply, n);
      goto cleanup;
    }
    if (!strncmp(cmd, "!tp ", 4) || !strncmp(cmd, "!kick ", 6)) {
      int start = cmd[1] == 't' ? 4 : 6, end = start;
      while (cmd[end] != ' ' && cmd[end] != '\0' && end < start + 16) end ++;
      PlayerData *target = getPlayerByName(start, end, recv_buffer);
      if (target == NULL) { sc_systemChat(client_fd, "Player not found", 16); goto cleanup; }
      if (cmd[1] == 't') {
        sc_synchronizePlayerPosition(client_fd, target->x + 0.5, target->y, target->z + 0.5, player->yaw * 180.0f / 127.0f, 0);
      } else {
        // The main loop sees the closed connection and cleans up normally
        shutdown(target->client_fd, SHUT_RDWR);
      }
      goto cleanup;
    }
    if (!strncmp(cmd, "!stats", 6)) {
      #ifdef ESP_PLATFORM
      int n = snprintf(reply, sizeof(reply), "§7players=%d heap=%u blocks=%d/%d dim=%s",
        client_count, (unsigned)esp_get_free_heap_size(), block_changes_count, MAX_BLOCK_CHANGES, dimensionName(current_dimension));
      #else
      int n = snprintf(reply, sizeof(reply), "§7players=%d blocks=%d/%d dim=%s", client_count, block_changes_count, MAX_BLOCK_CHANGES, dimensionName(current_dimension));
      #endif
      sc_systemChat(client_fd, reply, n);
      goto cleanup;
    }
    if (!strncmp(cmd, "!keepinv", 8)) {
      keep_inventory = !keep_inventory;
      int n = snprintf(reply, sizeof(reply), "§akeepInventory is now %s", keep_inventory ? "on" : "off");
      sc_systemChat(client_fd, reply, n);
      goto cleanup;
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
        goto cleanup;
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
      goto cleanup;
    }
    if (!strncmp(cmd, "!dim", 4)) { handleDimensionCommand(player, cmd + 4); goto cleanup; }
    if (!strncmp(cmd, "!help", 5)) {
      static const char owner_help[] = "§7Owner commands:\n"
      "  !heal  !fly  !kit  !day  !night  !stats  !keepinv\n"
      "  !difficulty [peaceful|easy|normal|hard]\n"
      "  !give <item id> [count]  (e.g. 862 = diamond)\n"
      "  !tp <player>  !kick <player>\n"
      "  !dim <overworld|nether|end>  (takes everyone)\n"
      "  !msg <player> <message>";
      sc_systemChat(client_fd, (char *)owner_help, (uint16_t)sizeof(owner_help) - 1);
      goto cleanup;
    }
  }

  if (!strncmp((char *)recv_buffer, "!help", 5)) {
    // Send command guide
    const char help_msg[] = "§7Commands:\n"
    "  !msg <player> <message> - Send a private message\n"
    "  !spawn - Go back to spawn   !reload - Reload chunks around you\n"
    "  !help - Show this help message";
    sc_systemChat(client_fd, (char *)help_msg, (uint16_t)sizeof(help_msg) - 1);
    goto cleanup;
  }

  // Handle fall-through case
  sc_systemChat(client_fd, "§7Unknown command", 18);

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

// C->S Interact
int cs_interact (int client_fd) {

  int entity_id = readVarInt(client_fd);
  uint8_t type = readByte(client_fd);

  if (type == 2) {
    // Ignore target coordinates
    recv_all(client_fd, recv_buffer, 12, false);
  }
  if (type != 1) {
    // Ignore hand
    recv_all(client_fd, recv_buffer, 1, false);
  }

  // Ignore sneaking flag
  recv_all(client_fd, recv_buffer, 1, false);

  if (type == 0) { // Interact
    interactEntity(entity_id, client_fd);
  } else if (type == 1) { // Attack
    hurtEntity(entity_id, client_fd, D_generic, 1);
  }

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

// S->C Set Equipment, for one slot: 0 main hand, 1 off hand, 2-5 armor
// from feet to head. Item 0 empties the slot.
int sc_setEquipment (int client_fd, int id, uint8_t slot, uint16_t item) {

  writeVarInt(client_fd, 2 + sizeVarInt(id) + (item ? 3 + sizeVarInt(item) : 1));
  writeByte(client_fd, 0x5F);

  writeVarInt(client_fd, id);
  // Equipment slot, without bit 0x80 (that would mean another one follows)
  writeByte(client_fd, slot);
  // Slot data: count, item ID, no components added or removed
  if (item) {
    writeVarInt(client_fd, 1);
    writeVarInt(client_fd, item);
    writeVarInt(client_fd, 0);
    writeVarInt(client_fd, 0);
  } else writeVarInt(client_fd, 0);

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
