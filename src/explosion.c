/*
 * Explosions and primed TNT (see include/explosion.h).
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "globals.h"
#include "tools.h"
#include "varnum.h"
#include "registries.h"
#include "ow_struct_blocks.h"
#include "worldgen.h"
#include "packets.h"
#include "procedures.h"
#include "dimension.h"
#include "mobs.h"
#include "drops.h"
#include "blockstore.h"
#include "endfight.h"
#include "dragon.h"
#include "explosion.h"

// notchian/generated/reports: entity type, particle type and sound event
// registry IDs, play packet IDs
#define ENTITY_TNT 127
#define PARTICLE_EXPLOSION 22
#define PARTICLE_EXPLOSION_EMITTER 21
#define SOUND_GENERIC_EXPLODE 615
#define SOUND_TNT_PRIMED 1463
#define SOUND_CATEGORY_BLOCKS 4
#define PACKET_EXPLODE 0x20
#define PACKET_SECTION_BLOCKS_UPDATE 0x4D
#define PACKET_SET_ENTITY_DATA 0x5C

// Vanilla ticks (50 ms) per server tick
#define VANILLA_STEPS ((int)(20 / TICKS_PER_SECOND + 0.5f) > 0 ? (int)(20 / TICKS_PER_SECOND + 0.5f) : 1)

// Blast resistance codes (index into blast_values), generated from the palette
// by vanilla 1.21 explosion resistances; code 0 is air (costs a ray nothing)
static const float blast_values[27] = { 0.0f, 0.0f, 0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.65f, 0.7f, 0.8f, 1.0f, 1.5f, 2.0f, 2.5f, 3.0f, 3.5f, 4.0f, 4.2f, 4.8f, 5.0f, 6.0f, 9.0f, 100.0f, 600.0f, 1200.0f, 3600000.0f };
static const uint8_t blast_code[] = {
  0, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 7, 6, 2, 15, 21, 21, 7, 21, 15, 21, 21, 21, 21, 21, 21, 21, 21, 7, 6,
  6, 6, 21, 15, 1, 26, 6, 21, 8, 7, 21, 15, 15, 15, 15, 13, 13, 13, 15, 3, 11, 11, 11, 13, 4, 15, 15, 16, 10, 10, 10, 20,
  3, 3, 1, 1, 26, 26, 1, 1, 25, 6, 5, 5, 13, 13, 3, 3, 9, 9, 15, 17, 1, 1, 1, 1, 1, 1, 1, 15, 10, 10, 15, 15,
  15, 15, 15, 26, 26, 26, 26, 26, 26, 15, 15, 15, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 21, 21, 21, 1,
  12, 22, 21, 25, 1, 20, 25, 15, 14, 15, 21, 14, 1, 7, 16, 11, 15, 5, 9, 21, 15, 6, 6, 13, 6, 15, 1, 6, 2, 6, 3, 5,
  1, 7, 1, 15, 15, 5, 6, 6, 18, 18, 1, 4, 11, 11, 6, 1, 15, 21, 21, 21, 21, 21, 15, 3, 3, 3, 21, 21, 4, 11, 11, 3,
  3, 1, 4, 21, 21, 15, 6, 1, 1, 1, 1, 1, 1, 1, 21, 21, 21, 1, 25, 6, 13, 26, 22, 22, 23, 10, 15, 24, 1, 21, 23, 23,
  21, 21, 1, 6, 1, 11, 25, 25, 25, 23, 6, 6, 1, 3, 21, 15, 19, 10, 10, 10, 10, 9, 16, 1, 26, 26, 20, 21, 21, 1, 1, 21,
  21, 21, 16, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 16, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21,
  21, 18, 21, 21, 21, 21, 1, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 18, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21,
  21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21,
  // 331 and up: wall torches, glass panes and iron bars (as their base blocks)
  1, 1, 1, 1, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21,
  // 364, 365: the halves of a double chest
  14, 14,
  // 366 on (Overworld structures): include/ow_struct_blocks.h
  BLOCK_BLAST_TAIL
  // Grown village crops (carrots_a7, potatoes_a7, beetroots_a3): like crops
  1, 1, 1,
};

_Static_assert(sizeof(blast_code) == B_COUNT, "blast_code needs one entry per block ID");

float blastResistance (block_t block) {
  return blast_values[blast_code[block]];
}

/* ---------------------------------------------------------- the cache */

/*
 * The blocks within CACHE_R of the centre's block, looked up once each and
 * kept in chunk_section (the chunk builder's scratch buffer: an explosion
 * never sends chunks, and nothing else runs meanwhile), followed by one bit
 * per block for "blown up" (vanilla's toBlow set). B_NONE is "not looked
 * up yet".
 */
#define CACHE_R 7
#define CACHE_SIDE (2 * CACHE_R + 1)
#define CACHE_CELLS (CACHE_SIDE * CACHE_SIDE * CACHE_SIDE)
#define CACHE_UNKNOWN B_NONE
_Static_assert(CACHE_CELLS * sizeof(block_t) + (CACHE_CELLS + 7) / 8 <= sizeof(chunk_section), "explosion cache doesn't fit in chunk_section");

static block_t *const cache = chunk_section;
static uint8_t *const blown = (uint8_t *)(chunk_section + CACHE_CELLS);
static int cache_x, cache_y, cache_z; // World position of cell 0
static uint8_t cache_live;             // Set while an explosion uses it

static inline int cellIndex (int lx, int ly, int lz) {
  return (ly * CACHE_SIDE + lz) * CACHE_SIDE + lx;
}

// Looks up the cube's column lx, lz at once: the terrain (one column
// computation for all of it), then block changes
static void fillColumn (int lx, int lz) {
  block_t terrain[CACHE_SIDE];
  int x = cache_x + lx, z = cache_z + lz;
  getTerrainColumn(x, z, cache_y, CACHE_SIDE, terrain);
  uint8_t end_of_world = current_dimension != DIM_overworld;
  for (int ly = 0; ly < CACHE_SIDE; ly ++) {
    int y = cache_y + ly;
    block_t b = terrain[ly];
    if (y > 255 && end_of_world) b = B_air;
    else if (y >= 0 && y <= 255) {
      block_t change = getBlockChange(x, y, z);
      if (change != B_NONE) b = change;
    }
    cache[cellIndex(lx, ly, lz)] = b;
  }
}

// The block at world x, y, z (cached if it's in the cube)
static block_t blockAtCached (int x, int y, int z) {
  int lx = x - cache_x, ly = y - cache_y, lz = z - cache_z;
  if (!cache_live || (unsigned)lx >= CACHE_SIDE || (unsigned)ly >= CACHE_SIDE || (unsigned)lz >= CACHE_SIDE) {
    return getBlockAt(x, y, z);
  }
  int i = cellIndex(lx, ly, lz);
  if (cache[i] == CACHE_UNKNOWN) fillColumn(lx, lz);
  return cache[i];
}

static inline uint8_t isFluid (block_t b) {
  return (b >= B_water && b < B_water + 8) || isLavaId(b);
}

// Whether a ray from (x0, y0, z0) to (x1, y1, z1) gets there without
// passing through a solid block (vanilla's clip with collider shapes; the
// block it starts in doesn't count)
static uint8_t clearLine (float x0, float y0, float z0, float x1, float y1, float z1) {
  int cx = (int)floorf(x0), cy = (int)floorf(y0), cz = (int)floorf(z0);
  int ex = (int)floorf(x1), ey = (int)floorf(y1), ez = (int)floorf(z1);
  float dx = x1 - x0, dy = y1 - y0, dz = z1 - z0;
  int sx = dx > 0 ? 1 : -1, sy = dy > 0 ? 1 : -1, sz = dz > 0 ? 1 : -1;
  float tdx = dx != 0 ? fabsf(1.0f / dx) : 2.0f;
  float tdy = dy != 0 ? fabsf(1.0f / dy) : 2.0f;
  float tdz = dz != 0 ? fabsf(1.0f / dz) : 2.0f;
  float tx = dx == 0 ? 2.0f : (dx > 0 ? cx + 1 - x0 : x0 - cx) * tdx;
  float ty = dy == 0 ? 2.0f : (dy > 0 ? cy + 1 - y0 : y0 - cy) * tdy;
  float tz = dz == 0 ? 2.0f : (dz > 0 ? cz + 1 - z0 : z0 - cz) * tdz;
  for (int n = 0; n < 64; n ++) {
    if (cx == ex && cy == ey && cz == ez) return true;
    float t;
    if (tx <= ty && tx <= tz) { t = tx; cx += sx; tx += tdx; }
    else if (ty <= tz) { t = ty; cy += sy; ty += tdy; }
    else { t = tz; cz += sz; tz += tdz; }
    if (t > 1.0f) return true;
    if (cy < 0) return false;
    if (cy > 255) continue;
    if (!isMobPassable(blockAtCached(cx, cy, cz))) return false;
  }
  return true;
}

float explosionExposure (double cx, double cy, double cz, float x, float y, float z, float height) {
  // Vanilla getSeenPercent samples a grid over the entity's box; positions
  // are whole blocks here, so 3 points up its middle (for a player: feet,
  // waist, eyes)
  static const float at[3] = { 0.111f, 0.5f, 0.889f };
  int seen = 0;
  for (int k = 0; k < 3; k ++) {
    seen += clearLine(x, y + at[k] * height, z, (float)cx, (float)cy, (float)cz);
  }
  return seen / 3.0f;
}

/* ------------------------------------------------------------ packets */

static void sendExplosion (int client_fd, double x, double y, double z, float power, uint8_t knocked, double kx, double ky, double kz) {
  int sound = SOUND_GENERIC_EXPLODE + 1; // a registry entry: ID + 1
  // Vanilla: the big emitter for power 2 and up when blocks break
  int particle = power >= 2.0f ? PARTICLE_EXPLOSION_EMITTER : PARTICLE_EXPLOSION;
  writeVarInt(client_fd, 1 + 24 + 1 + (knocked ? 24 : 0) + sizeVarInt(particle) + sizeVarInt(sound));
  writeByte(client_fd, PACKET_EXPLODE);
  writeDouble(client_fd, x);
  writeDouble(client_fd, y);
  writeDouble(client_fd, z);
  writeByte(client_fd, knocked);
  if (knocked) {
    writeDouble(client_fd, kx);
    writeDouble(client_fd, ky);
    writeDouble(client_fd, kz);
  }
  writeVarInt(client_fd, particle);
  writeVarInt(client_fd, sound);
}

static int sizeVarLong (uint64_t v) {
  int n = 1;
  while (v >= 0x80) { v >>= 7; n ++; }
  return n;
}

static void writeVarLong (int client_fd, uint64_t v) {
  while (v >= 0x80) {
    writeByte(client_fd, (uint8_t)(v | 0x80));
    v >>= 7;
  }
  writeByte(client_fd, (uint8_t)v);
}

// Cells of the cube in chunk section (sx, sy, sz) that were blown up and
// broken (bit set): sends them as one Update Section Blocks packet, all air
static void sendSectionAir (int client_fd, int sx, int sy, int sz, int lx0, int lx1, int ly0, int ly1, int lz0, int lz1, int count) {
  uint64_t air = (uint64_t)block_palette[B_air] << 12;
  int length = 1 + 8 + sizeVarInt(count);
  for (int ly = ly0; ly <= ly1; ly ++) for (int lz = lz0; lz <= lz1; lz ++) for (int lx = lx0; lx <= lx1; lx ++) {
    int i = cellIndex(lx, ly, lz);
    if (!((blown[i >> 3] >> (i & 7)) & 1)) continue;
    int x = cache_x + lx, y = cache_y + ly, z = cache_z + lz;
    length += sizeVarLong(air | (uint64_t)(((x & 15) << 8) | ((z & 15) << 4) | (y & 15)));
  }
  writeVarInt(client_fd, length);
  writeByte(client_fd, PACKET_SECTION_BLOCKS_UPDATE);
  writeUint64(client_fd, (((uint64_t)sx & 0x3FFFFF) << 42) | (((uint64_t)sz & 0x3FFFFF) << 20) | ((uint64_t)sy & 0xFFFFF));
  writeVarInt(client_fd, count);
  for (int ly = ly0; ly <= ly1; ly ++) for (int lz = lz0; lz <= lz1; lz ++) for (int lx = lx0; lx <= lx1; lx ++) {
    int i = cellIndex(lx, ly, lz);
    if (!((blown[i >> 3] >> (i & 7)) & 1)) continue;
    int x = cache_x + lx, y = cache_y + ly, z = cache_z + lz;
    writeVarLong(client_fd, air | (uint64_t)(((x & 15) << 8) | ((z & 15) << 4) | (y & 15)));
  }
}

// Tells everyone who gets block updates about the broken blocks (the set
// bits of `blown`, all air now): per chunk section, or one by one on VM
// terrain proxy connections
static void broadcastBrokenBlocks (void) {
  int sx0 = cache_x >> 4, sx1 = (cache_x + CACHE_SIDE - 1) >> 4;
  int sy0 = cache_y >> 4, sy1 = (cache_y + CACHE_SIDE - 1) >> 4;
  int sz0 = cache_z >> 4, sz1 = (cache_z + CACHE_SIDE - 1) >> 4;
  for (int sy = sy0; sy <= sy1; sy ++) for (int sz = sz0; sz <= sz1; sz ++) for (int sx = sx0; sx <= sx1; sx ++) {
    // The part of the cube inside this section
    int lx0 = sx * 16 - cache_x, lx1 = lx0 + 15;
    int ly0 = sy * 16 - cache_y, ly1 = ly0 + 15;
    int lz0 = sz * 16 - cache_z, lz1 = lz0 + 15;
    if (lx0 < 0) lx0 = 0;
    if (ly0 < 0) ly0 = 0;
    if (lz0 < 0) lz0 = 0;
    if (lx1 >= CACHE_SIDE) lx1 = CACHE_SIDE - 1;
    if (ly1 >= CACHE_SIDE) ly1 = CACHE_SIDE - 1;
    if (lz1 >= CACHE_SIDE) lz1 = CACHE_SIDE - 1;
    int count = 0;
    for (int ly = ly0; ly <= ly1; ly ++) for (int lz = lz0; lz <= lz1; lz ++) for (int lx = lx0; lx <= lx1; lx ++) {
      int i = cellIndex(lx, ly, lz);
      count += (blown[i >> 3] >> (i & 7)) & 1;
    }
    if (count == 0) continue;
    for (int p = 0; p < MAX_PLAYERS; p ++) {
      PlayerData *player = &player_data[p];
      if (!playerGetsBlockUpdates(player)) continue;
      if (count > 1 && !isTerrainProxied(player->client_fd)) {
        sendSectionAir(player->client_fd, sx, sy, sz, lx0, lx1, ly0, ly1, lz0, lz1, count);
        continue;
      }
      for (int ly = ly0; ly <= ly1; ly ++) for (int lz = lz0; lz <= lz1; lz ++) for (int lx = lx0; lx <= lx1; lx ++) {
        int i = cellIndex(lx, ly, lz);
        if ((blown[i >> 3] >> (i & 7)) & 1) sc_blockUpdate(player->client_fd, cache_x + lx, cache_y + ly, cache_z + lz, B_air);
      }
    }
  }
}

/* ------------------------------------------------------------ queue */

// Explosions set off while another one runs (an End crystal in the blast),
// done right after it
#define EXPLOSION_QUEUE 4
static struct {
  float x, y, z, power;
  uint8_t flags, damage_type;
  int8_t mob, player; // source mob index, player_data slot, or -1
} queued[EXPLOSION_QUEUE];
static uint8_t queued_count;

/* -------------------------------------------------------- the blast */

// Shoots vanilla's rays and sets the bits of the blocks they blow up. The
// rays' random intensities come from their own generator (one value from
// fast_rand), so a blast doesn't use up 1352 of the shared ones.
static void castRays (double cx, double cy, double cz, float power) {
  uint32_t seed = fast_rand() | 1;
  for (int j = 0; j < 16; j ++) for (int k = 0; k < 16; k ++) for (int l = 0; l < 16; l ++) {
    if (j != 0 && j != 15 && k != 0 && k != 15 && l != 0 && l != 15) continue;
    float dx = j / 15.0f * 2.0f - 1.0f, dy = k / 15.0f * 2.0f - 1.0f, dz = l / 15.0f * 2.0f - 1.0f;
    float len = sqrtf(dx * dx + dy * dy + dz * dz);
    dx = dx / len * 0.3f; dy = dy / len * 0.3f; dz = dz / len * 0.3f;
    seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
    float h = power * (0.7f + (seed & 0xFFFFFF) * (0.6f / 16777216.0f));
    float x = (float)cx, y = (float)cy, z = (float)cz;
    while (h > 0.0f) {
      int bx = (int)floorf(x), by = (int)floorf(y), bz = (int)floorf(z);
      int lx = bx - cache_x, ly = by - cache_y, lz = bz - cache_z;
      // The cube's edge (and the bottom of the world)
      if ((unsigned)lx >= CACHE_SIDE || (unsigned)ly >= CACHE_SIDE || (unsigned)lz >= CACHE_SIDE || by < 0) break;
      uint8_t code = blast_code[blockAtCached(bx, by, bz)];
      if (code) h -= (blast_values[code] + 0.3f) * 0.3f;
      // Block changes only hold Y 0-255
      if (h > 0.0f && by <= 255) {
        int i = cellIndex(lx, ly, lz);
        blown[i >> 3] |= 1 << (i & 7);
      }
      x += dx; y += dy; z += dz;
      h -= 0.22500001f;
    }
  }
}

// Players, mobs, crystals and the dragon in the blast
static void hurtEntities (double cx, double cy, double cz, float power, uint8_t damage_type, int source_mob, PlayerData *source_player) {
  const double reach = power * 2.0;
  int attacker = source_mob >= 0 ? -2 - source_mob : -1;

  for (int p = 0; p < MAX_PLAYERS; p ++) {
    PlayerData *player = &player_data[p];
    if (!seesHere(p)) continue;
    double px = player->x + 0.5, py = player->y, pz = player->z + 0.5;
    double dx = px - cx, dy = py - cy, dz = pz - cz;
    double distance2 = dx * dx + dy * dy + dz * dz;
    if (distance2 >= 64.0 * 64.0) continue;
    uint8_t knocked = false;
    double kx = 0, ky = 0, kz = 0;
    double d = sqrt(distance2) / reach;
    if (d <= 1.0 && !(player->flags & 0x20) && player->health != 0) {
      // Pushed from the centre toward their eyes
      double ex = dx, ey = dy + 1.62, ez = dz;
      double length = sqrt(ex * ex + ey * ey + ez * ez);
      if (length != 0.0) {
        double e = (1.0 - d) * explosionExposure(cx, cy, cz, (float)px, (float)py, (float)pz, 1.8f);
        float damage = (float)((e * e + e) / 2.0 * 7.0 * reach + 1.0);
        knocked = true;
        kx = ex / length * e;
        ky = ey / length * e;
        kz = ez / length * e;
        hurtEntityExplosion(player->client_fd, attacker, source_player, damage_type, damage, (float)dx, (float)dz, 0);
      }
    }
    sendExplosion(player->client_fd, cx, cy, cz, power, knocked, kx, ky, kz);
  }

  for (int i = 0; i < MAX_MOBS; i ++) {
    MobData *mob = &mob_data[i];
    if (i == source_mob || mob->type == 0 || (mob->data & 31) == 0) continue;
    if (mob_dimension[i] != current_dimension) continue;
    float mx = mob->x + 0.5f, my = mob->y, mz = mob->z + 0.5f;
    double dx = mx - cx, dy = my - cy, dz = mz - cz;
    double d = sqrt(dx * dx + dy * dy + dz * dz) / reach;
    if (d > 1.0) continue;
    float height = mob->type == MOB_SPIDER ? 0.9f : mob->type == MOB_IRON_GOLEM ? 2.7f : mob->type == MOB_ENDERMAN ? 2.9f :
      (mob->type == MOB_CHICKEN ? 0.7f : isPassiveMob(mob->type) ? 1.3f : 1.95f);
    double e = (1.0 - d) * explosionExposure(cx, cy, cz, mx, my, mz, height);
    float damage = (float)((e * e + e) / 2.0 * 7.0 * reach + 1.0);
    // Mobs move a whole block: a push of more than a quarter block per tick does that
    hurtEntityExplosion(-2 - i, attacker, source_player, damage_type, damage, (float)dx, (float)dz, e > 0.25);
  }

  if (current_dimension == DIM_the_end) {
    // Any damage blows up a crystal; the dragon's parts take the damage
    // their distance and exposure give, the head in full
    endCrystalsInExplosion(cx, cy, cz, reach, source_player ? source_player->client_fd : -1);
    dragonExplosionHit(cx, cy, cz, power, source_player);
  }
}

static inline uint8_t isBlown (int i) {
  return (blown[i >> 3] >> (i & 7)) & 1;
}
static inline void clearBlown (int i) {
  blown[i >> 3] &= ~(1 << (i & 7));
}

// Breaks one blown-up block at cell i. Returns 1 if it broke, 0 if it
// stays, -1 if block change storage is full.
static int breakCell (int i, float power, uint8_t flags, PlayerData *source_player, uint32_t *r) {
  int lx = i % CACHE_SIDE, lz = (i / CACHE_SIDE) % CACHE_SIDE, ly = i / (CACHE_SIDE * CACHE_SIDE);
  int x = cache_x + lx, y = cache_y + ly, z = cache_z + lz;
  block_t b = cache[i];
  if (b == B_tnt) {
    // Vanilla: TNT in a blast lights with a 0.5 to 1.5 s fuse (primeTnt
    // sends its own block update). With no entity slot free it stays.
    uint8_t fuse = TNT_FUSE_TICKS / 8 + (uint8_t)(fast_rand() % (TNT_FUSE_TICKS / 4));
    if (primeTnt(x, y, z, fuse, source_player)) cache[i] = B_air;
    clearBlown(i);
    return 0;
  }
  #ifdef ALLOW_CHESTS
  if (b == B_chest) dropChestContents(x, y, z);
  #endif
  if (storeBlockChange(x, y, z, B_air)) {
    clearBlown(i);
    return -1;
  }
  cache[i] = B_air;
  #ifdef ALLOW_CHESTS
  if (b == B_chest) refreshChestRow(x, y, z);
  #endif
  // The other half of a door or bed, unless the blast takes it too
  int dx, dy, dz;
  uint8_t dropless = 0;
  if (pairedHalfOf(b, &dx, &dy, &dz, &dropless)) {
    int pi = (unsigned)(lx + dx) < CACHE_SIDE && (unsigned)(ly + dy) < CACHE_SIDE && (unsigned)(lz + dz) < CACHE_SIDE ? cellIndex(lx + dx, ly + dy, lz + dz) : -1;
    if (pi < 0 || !isBlown(pi) || cache[pi] == B_air) breakOtherHalf(x, y, z, b);
    if (pi >= 0 && !isBlown(pi)) cache[pi] = CACHE_UNKNOWN;
  }
  // Vanilla loot with an empty hand: no tool requirements (stone gives
  // cobblestone), each block 1 time in `power` with decay
  *r = *r * 1103515245u + 12345u;
  if (!(flags & EXPLODE_DECAY) || (float)((*r >> 8) & 0xFFFF) < 65536.0f / power) {
    uint16_t item = getMiningResult(I_netherite_pickaxe, b);
    // Only the foot of a bed and the lower half of a door drop the item
    if (dropless) item = 0;
    if (item) dropItemFromBlock(x, y, z, item, getMiningCount(item, b));
  }
  return 1;
}

// Breaks the blown-up blocks (as many as block change storage allows,
// nearest first) and tells players. Afterwards only the broken blocks'
// bits are set. Returns how many broke.
static int breakBlocks (double cx, double cy, double cz, float power, uint8_t flags, PlayerData *source_player, int budget) {

  int ccx = (int)floor(cx) - cache_x, ccy = (int)floor(cy) - cache_y, ccz = (int)floor(cz) - cache_z;
  uint8_t last_code = sizeof(blast_values) / sizeof(blast_values[0]) - 1;

  // Keep only the bits of blocks that break: not air, not fluids (their
  // resistance stops rays anyway), not the indestructible ones
  int wanted = 0;
  for (int i = 0; i < CACHE_CELLS; i ++) {
    if (!isBlown(i)) continue;
    block_t b = cache[i];
    if (b == B_air || b == CACHE_UNKNOWN || isFluid(b) || blast_code[b] == last_code) clearBlown(i);
    else wanted ++;
  }
  if (wanted == 0 || budget <= 0) {
    memset(blown, 0, (CACHE_CELLS + 7) / 8);
    return 0;
  }

  int broken = 0;
  uint32_t r = fast_rand();
  // All of them, or else the nearest first, a shell at a time
  int limit = wanted <= budget ? 0x7FFFFFFF : 0;
  while (budget > 0) {
    for (int i = 0; i < CACHE_CELLS && budget > 0; i ++) {
      if (!isBlown(i) || cache[i] == B_air) continue;
      int lx = i % CACHE_SIDE, lz = (i / CACHE_SIDE) % CACHE_SIDE, ly = i / (CACHE_SIDE * CACHE_SIDE);
      int r2 = (lx - ccx) * (lx - ccx) + (ly - ccy) * (ly - ccy) + (lz - ccz) * (lz - ccz);
      if (r2 > limit) continue;
      int got = breakCell(i, power, flags, source_player, &r);
      if (got < 0) budget = 0;
      else if (got > 0) { budget --; broken ++; }
    }
    if (limit >= 3 * CACHE_R * CACHE_R) break;
    limit = limit < 4 ? limit + 1 : limit + limit / 2;
  }
  // What didn't break isn't sent
  for (int i = 0; i < CACHE_CELLS; i ++) if (isBlown(i) && cache[i] != B_air) clearBlown(i);

  if (broken) broadcastBrokenBlocks();
  return broken;
}

// After the blocks broke: what stood on them, fluids next to them, and
// fires (beds)
static void afterBlocks (uint8_t flags, int budget) {
  static const int8_t n6[6][3] = { {1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1} };
  for (int i = 0; i < CACHE_CELLS; i ++) {
    if (!isBlown(i)) continue;
    int lx = i % CACHE_SIDE, lz = (i / CACHE_SIDE) % CACHE_SIDE, ly = i / (CACHE_SIDE * CACHE_SIDE);
    int x = cache_x + lx, y = cache_y + ly, z = cache_z + lz;
    // Torches, flowers, sand... on top of a broken block
    for (int yy = y + 1; yy <= 255; yy ++) {
      block_t above = blockAtCached(x, yy, z);
      if (!isColumnBlock(above)) break;
      if (makeBlockChange(x, yy, z, B_air)) break;
      int ay = yy - cache_y;
      if ((unsigned)ay < CACHE_SIDE) cache[cellIndex(lx, ay, lz)] = B_air;
      uint16_t item = getMiningResult(0, above);
      if (item) dropItemFromBlock(x, yy, z, item, getMiningCount(item, above));
    }
    #ifdef DO_FLUID_FLOW
    // Fluids next to it can flow in now
    for (int k = 0; k < 6; k ++) {
      int ny = y + n6[k][1];
      if (ny < 0 || ny > 255 || !isFluid(blockAtCached(x + n6[k][0], ny, z + n6[k][2]))) continue;
      updateFluidsAround(x, y, z);
      break;
    }
    #else
    (void)n6;
    #endif
  }
  if (!(flags & EXPLODE_FIRE)) return;
  uint32_t fire_r = fast_rand();
  // Vanilla createFire: 1 in 3 of the blown-up spots that are air and
  // stand on a solid block (here the broken ones: the crater floor)
  for (int i = 0; i < CACHE_CELLS && budget > 0; i ++) {
    if (!isBlown(i) || (fire_r = fire_r * 1103515245u + 12345u, (fire_r >> 16) % 3 != 0)) continue;
    int lx = i % CACHE_SIDE, lz = (i / CACHE_SIDE) % CACHE_SIDE, ly = i / (CACHE_SIDE * CACHE_SIDE);
    int x = cache_x + lx, y = cache_y + ly, z = cache_z + lz;
    if (y < 1 || blockAtCached(x, y, z) != B_air) continue;
    block_t below = blockAtCached(x, y - 1, z);
    if (isMobPassable(below) || isFluid(below)) continue;
    if (makeBlockChange(x, y, z, B_fire)) break;
    cache[i] = B_fire;
    budget --;
  }
}

static void runExplosion (double cx, double cy, double cz, float power, uint8_t flags, uint8_t damage_type, int source_mob, PlayerData *source_player) {
  if (power <= 0.0f) return;
  cache_x = (int)floor(cx) - CACHE_R;
  cache_y = (int)floor(cy) - CACHE_R;
  cache_z = (int)floor(cz) - CACHE_R;
  memset(cache, 0xFF, CACHE_CELLS * sizeof(block_t)); // CACHE_UNKNOWN
  memset(blown, 0, (CACHE_CELLS + 7) / 8);
  cache_live = true;

  castRays(cx, cy, cz, power);
  hurtEntities(cx, cy, cz, power, damage_type, source_mob, source_player);
  if (flags & EXPLODE_BREAK) {
    int budget = blockChangesRoom() - EXPLOSION_SPARE_CHANGES;
    int broke = breakBlocks(cx, cy, cz, power, flags, source_player, budget);
    if (broke) {
      afterBlocks(flags, blockChangesRoom() - EXPLOSION_SPARE_CHANGES);
    }
  }
  cache_live = false;
}

void explode (double x, double y, double z, float power, uint8_t flags, uint8_t damage_type, int source_mob, PlayerData *source_player) {
  if (cache_live) {
    // Inside another explosion: after it
    if (queued_count >= EXPLOSION_QUEUE) return;
    queued[queued_count].x = (float)x;
    queued[queued_count].y = (float)y;
    queued[queued_count].z = (float)z;
    queued[queued_count].power = power;
    queued[queued_count].flags = flags;
    queued[queued_count].damage_type = damage_type;
    queued[queued_count].mob = -1;
    queued[queued_count].player = source_player ? (int8_t)(source_player - player_data) : -1;
    queued_count ++;
    return;
  }
  runExplosion(x, y, z, power, flags, damage_type, source_mob, source_player);
  // Explosions it set off, and theirs (at most EXPLOSION_QUEUE in all)
  for (int done = 0; done < queued_count; done ++) {
    PlayerData *player = queued[done].player >= 0 ? &player_data[(int)queued[done].player] : NULL;
    runExplosion(queued[done].x, queued[done].y, queued[done].z, queued[done].power,
      queued[done].flags, queued[done].damage_type, -1, player);
  }
  queued_count = 0;
}

/* -------------------------------------------------------- primed TNT */

static struct {
  float x, y, z, vx, vy, vz;
  uint8_t fuse;   // Vanilla ticks left before it goes off
  uint8_t live;   // 0: slot free
  int8_t igniter; // player_data slot, or -1
  uint8_t serial;
  uint8_t dim;    // The dimension it's in
} tnt[MAX_PRIMED_TNT];
uint8_t primed_tnt_count;
static uint8_t tnt_serial;

static int16_t tntVelocity (float v) {
  if (v > 3.9f) v = 3.9f;
  if (v < -3.9f) v = -3.9f;
  return (int16_t)(v * 8000.0f);
}

static void sendTnt (int client_fd, int j) {
  uint8_t uuid[16] = { 't', 'n', 't', 0, (uint8_t)j, tnt[j].serial };
  int id = TNT_ENTITY_ID - j;
  sc_spawnEntityMoving(client_fd, id, uuid, ENTITY_TNT, tnt[j].x, tnt[j].y, tnt[j].z, 0, 0, 0,
    tntVelocity(tnt[j].vx), tntVelocity(tnt[j].vy), tntVelocity(tnt[j].vz));
  // Its fuse (index 8, VarInt): the client flashes and smokes by it
  writeVarInt(client_fd, 1 + sizeVarInt(id) + 2 + sizeVarInt(tnt[j].fuse) + 1);
  writeByte(client_fd, PACKET_SET_ENTITY_DATA);
  writeVarInt(client_fd, id);
  writeByte(client_fd, 8);
  writeByte(client_fd, 1);
  writeVarInt(client_fd, tnt[j].fuse);
  writeByte(client_fd, 0xFF);
}

uint8_t primeTnt (short x, uint8_t y, short z, uint8_t fuse, PlayerData *igniter) {
  if (getBlockAt(x, y, z) != B_tnt) return 0;
  int j = -1;
  for (int k = 0; k < MAX_PRIMED_TNT; k ++) if (!tnt[k].live) { j = k; break; }
  if (j < 0) return 0;
  if (makeBlockChange(x, y, z, B_air)) return 0;
  // Vanilla PrimedTnt: at the block's bottom centre, a little hop in a
  // random direction
  float a = (fast_rand() & 0xFFFF) * (6.2831853f / 65536.0f);
  tnt[j].x = x + 0.5f; tnt[j].y = y; tnt[j].z = z + 0.5f;
  tnt[j].vx = -sinf(a) * 0.02f; tnt[j].vy = 0.2f; tnt[j].vz = -cosf(a) * 0.02f;
  tnt[j].fuse = fuse;
  tnt[j].live = 1;
  tnt[j].igniter = igniter ? (int8_t)(igniter - player_data) : -1;
  tnt[j].serial = ++ tnt_serial;
  tnt[j].dim = current_dimension;
  primed_tnt_count ++;
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    PlayerData *player = &player_data[p];
    if (!seesHere(p)) continue;
    sendTnt(player->client_fd, j);
    float dx = player->x + 0.5f - tnt[j].x, dy = player->y - tnt[j].y, dz = player->z + 0.5f - tnt[j].z;
    if (dx * dx + dy * dy + dz * dz <= 16.0f * 16.0f) {
      sc_sound(player->client_fd, SOUND_TNT_PRIMED, SOUND_CATEGORY_BLOCKS, tnt[j].x, tnt[j].y, tnt[j].z, 1.0f, 1.0f);
    }
  }
  return 1;
}

static uint8_t tntSolid (float x, float y, float z) {
  if (y < 0) return true;
  if (y >= 256) return false;
  return !isMobPassable(getBlockAt((int)floorf(x), (int)floorf(y), (int)floorf(z)));
}

// One vanilla tick of PrimedTnt motion (gravity 0.04, drag 0.98, ground
// friction 0.7 and a bounce of -0.5), like the client runs it
static void stepTnt (int j) {
  tnt[j].vy -= 0.04f;
  float ny = tnt[j].y + tnt[j].vy;
  uint8_t on_ground = false;
  if (tnt[j].vy < 0 && tntSolid(tnt[j].x, ny, tnt[j].z)) {
    ny = floorf(ny) + 1.0f;
    tnt[j].vy = 0;
    on_ground = true;
  } else if (tnt[j].vy > 0 && tntSolid(tnt[j].x, ny + 0.98f, tnt[j].z)) {
    ny = tnt[j].y;
    tnt[j].vy = 0;
  }
  tnt[j].y = ny;
  float nx = tnt[j].x + tnt[j].vx;
  if (tntSolid(nx, tnt[j].y + 0.01f, tnt[j].z)) tnt[j].vx = 0; else tnt[j].x = nx;
  float nz = tnt[j].z + tnt[j].vz;
  if (tntSolid(tnt[j].x, tnt[j].y + 0.01f, nz)) tnt[j].vz = 0; else tnt[j].z = nz;
  tnt[j].vx *= 0.98f; tnt[j].vy *= 0.98f; tnt[j].vz *= 0.98f;
  if (on_ground) { tnt[j].vx *= 0.7f; tnt[j].vz *= 0.7f; tnt[j].vy *= -0.5f; }
}

void tickPrimedTnt (void) {
  if (!primed_tnt_count) return;
  int explosions = 0;
  for (int j = 0; j < MAX_PRIMED_TNT; j ++) {
    // Each loaded dimension's tick does its own
    if (!tnt[j].live || tnt[j].dim != current_dimension) continue;
    for (int s = 0; s < VANILLA_STEPS && tnt[j].fuse > 0; s ++) {
      stepTnt(j);
      tnt[j].fuse --;
    }
    uint8_t gone = tnt[j].y < -64.0f;
    if (tnt[j].fuse > 0 && !gone) continue;
    // Due: at most a few per tick, the others go off next tick
    if (!gone && explosions >= TNT_EXPLOSIONS_PER_TICK) continue;
    float x = tnt[j].x, y = tnt[j].y, z = tnt[j].z;
    PlayerData *igniter = tnt[j].igniter >= 0 ? &player_data[(int)tnt[j].igniter] : NULL;
    if (igniter && igniter->client_fd == -1) igniter = NULL;
    tnt[j].live = 0;
    primed_tnt_count --;
    for (int p = 0; p < MAX_PLAYERS; p ++) {
      if (seesHere(p)) sc_removeEntity(player_data[p].client_fd, TNT_ENTITY_ID - j);
    }
    if (gone) continue;
    explosions ++;
    // Vanilla: power 4 from 1/16 above its feet, every broken block drops
    // (gamerule tntExplosionDropDecay is false); credited to whoever lit it
    explode(x, y + 0.0625f, z, TNT_EXPLOSION_POWER, EXPLODE_BREAK,
      igniter ? D_player_explosion : D_explosion, -1, igniter);
  }
}

void sendPrimedTntTo (int client_fd) {
  if (!primed_tnt_count) return;
  for (int j = 0; j < MAX_PRIMED_TNT; j ++) if (tnt[j].live && tnt[j].dim == current_dimension) sendTnt(client_fd, j);
}

void resetExplosions (void) {
  for (int j = 0; j < MAX_PRIMED_TNT; j ++) {
    if (!tnt[j].live || tnt[j].dim != current_dimension) continue;
    tnt[j].live = 0;
    primed_tnt_count --;
  }
  queued_count = 0;
}
