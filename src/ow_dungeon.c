/*
 * Dungeons: vanilla 1.21.8's monster rooms (see include/ow_dungeon.h).
 *
 * Placement (placed_features monster_room and monster_room_deep): the
 * chunk's decoration random
 * (WorldgenRandom over Xoroshiro128++, setDecorationSeed(seed, chunk min
 * x, chunk min z), setFeatureSeed(index 2, step 3 = underground
 * structures)), then 10 tries, each nextInt(16) x, nextInt(16) z,
 * nextInt(320) Y, then MonsterRoomFeature.place on the same random; then
 * index 3's 4 tries at vanilla Y -58 to -1, squeezed into this world's
 * underground (Y 6 to 33) like its ores:
 *  - the inside's half sizes, nextInt(2) + 2 for x and for z;
 *  - every block of the floor (Y - 1) and the roof (Y + 4) solid, and 1 to
 *    5 places around the walls (at Y) with air at Y and Y + 1;
 *  - walls and floor: air where the block under them isn't solid, else
 *    cobblestone where they're solid (the floor mossy cobblestone 3 times
 *    in 4, nextInt(4) != 0); the inside air;
 *  - 2 chests, 3 tries each at a random spot inside (Y), kept where exactly
 *    one side touches a solid block (nextLong for the loot table seed);
 *  - the spawner in the middle: skeleton, zombie, zombie or spider.
 * This server's terrain isn't vanilla's, so rooms land where its caves
 * are; the random calls are vanilla's. Which floor blocks are mossy comes
 * from a hash of the position (vanilla's random is consumed the same way,
 * but storing the result would cost RAM). Chests face north.
 */
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#include "globals.h"
#include "registries.h"
#include "tools.h"
#include "worldgen.h"
#include "worldstruct.h"
#include "dimension.h"
#include "procedures.h"
#include "mobs.h"
#include "ow_dungeon.h"
#include "noise.h"
#include <math.h>

#define DG_TRIES 10
#define DG_DEEP_TRIES 4      // monster_room_deep
#define DG_FEATURE_INDEX 2   // fossil_upper, fossil_lower, monster_room, monster_room_deep
#define DG_FEATURE_STEP 3    // GenerationStep.Decoration.UNDERGROUND_STRUCTURES

/* ------------------------------------------------- the decoration random */

typedef struct { uint64_t lo, hi; } XRand;
static uint64_t xMix (uint64_t z) {
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
  return z ^ (z >> 31);
}
static void xSeed (XRand *x, int64_t seed) {
  uint64_t l = (uint64_t)seed ^ 0x6A09E667F3BCC909ULL;
  x->lo = xMix(l); x->hi = xMix(l + 0x9E3779B97F4A7C15ULL);
  if ((x->lo | x->hi) == 0) { x->lo = 0x9E3779B97F4A7C15ULL; x->hi = 0x6A09E667F3BCC909ULL; }
}
static inline uint64_t xRotl (uint64_t v, int k) { return (v << k) | (v >> (64 - k)); }
static uint64_t xLong (XRand *x) {
  uint64_t lo = x->lo, hi = x->hi, r = xRotl(lo + hi, 17) + lo;
  hi ^= lo; x->lo = xRotl(lo, 49) ^ hi ^ (hi << 21); x->hi = xRotl(hi, 28);
  return r;
}
// WorldgenRandom.next(bits) over a non-legacy source
static inline int32_t xNext (XRand *x, int bits) { return (int32_t)(xLong(x) >> (64 - bits)); }
// BitRandomSource.nextInt(bound): Java's algorithm on next(31)
static int32_t xInt (XRand *x, int32_t bound) {
  if ((bound & -bound) == bound) return (int32_t)(((int64_t)bound * (int64_t)xNext(x, 31)) >> 31);
  int32_t bits, val;
  do {
    bits = xNext(x, 31);
    val = bits % bound;
  } while ((int32_t)((uint32_t)bits - (uint32_t)val + (uint32_t)(bound - 1)) < 0);
  return val;
}
static int64_t xWgLong (XRand *x) {
  uint64_t a = (uint64_t)(uint32_t)xNext(x, 32), b = (uint64_t)(int64_t)xNext(x, 32);
  return (int64_t)((a << 32) + b);
}

/* ---------------------------------------------------------- the ground */

// Heights of the columns around one room (9x9), worked out once each
typedef struct { int32_t x0, z0; uint8_t h[81]; } Heights;  // 0xFF: not known yet
static int heightAt (Heights *hs, int x, int z) {
  int i = (x - hs->x0) + (z - hs->z0) * 9;
  if (i < 0 || i >= 81 || x - hs->x0 < 0 || x - hs->x0 > 8) return getHeightAt(x, z);
  if (hs->h[i] == 0xFF) hs->h[i] = getHeightAt(x, z);
  return hs->h[i];
}

// BlockState.isSolid of the terrain (no structures): 2 solid, 1 air,
// 0 neither (fluids, plants)
#define K_OTHER 0
#define K_AIR 1
#define K_SOLID 2
static int kindAt (Heights *hs, int x, int y, int z) {
  int h = heightAt(hs, x, z);
  block_t b = getBaseTerrainAt(x, y, z, h);
  if (b == B_air) return K_AIR;
  // Over the ground, vanilla has no trees or plants yet when it places
  // rooms (they come later): only air and water
  if (y > h) return (b >= B_water && b < B_water + 8) || isLavaId(b) ? K_OTHER : K_AIR;
  return isMobPassable(b) ? K_OTHER : K_SOLID;
}

/* ------------------------------------------------------------ the rooms */

// MonsterRoomFeature.place at (x, y, z), or 0. hs covers x - 4..x + 4.
static int tryRoom (XRand *r, Heights *hs, int x, int y, int z, ODungeon *d) {
  int rx = xInt(r, 2) + 2, rz = xInt(r, 2) + 2;
  int ax = -rx - 1, bx = rx + 1, az = -rz - 1, bz = rz + 1;
  // Vanilla checks all of the floor and roof and counts the openings in
  // one sweep; the outcome is the same in any order, so the cheap checks
  // go first: the floor and roof in the middle, then the openings (most
  // places have none), then the rest of the floor and roof
  if (kindAt(hs, x, y - 1, z) != K_SOLID || kindAt(hs, x, y + 4, z) != K_SOLID) return 0;
  int open = 0;
  for (int dx = ax; dx <= bx; dx ++) {
    for (int dz = az; dz <= bz; dz ++) {
      if (dx != ax && dx != bx && dz != az && dz != bz) continue;
      if (kindAt(hs, x + dx, y, z + dz) == K_AIR && kindAt(hs, x + dx, y + 1, z + dz) == K_AIR) {
        if (++ open > 5) return 0;
      }
    }
  }
  if (open < 1) return 0;
  for (int dx = ax; dx <= bx; dx ++)
    for (int dz = az; dz <= bz; dz ++)
      if (kindAt(hs, x + dx, y - 1, z + dz) != K_SOLID || kindAt(hs, x + dx, y + 4, z + dz) != K_SOLID) return 0;

  // The walls and floor: vanilla's loop order, for the floor's nextInt(4)
  // (the floor is solid, so where the block under it is too)
  for (int dx = ax; dx <= bx; dx ++)
    for (int dz = az; dz <= bz; dz ++)
      if (kindAt(hs, x + dx, y - 2, z + dz) == K_SOLID) xInt(r, 4);

  d->x = x; d->y = (int16_t)y; d->z = z; d->rx = (uint8_t)rx; d->rz = (uint8_t)rz; d->nchest = 0;
  // The chests: an inside spot touching exactly one solid block (a wall
  // that stayed, or the other chest)
  for (int c = 0; c < 2; c ++) {
    for (int t = 0; t < 3; t ++) {
      int cx = xInt(r, rx * 2 + 1) - rx, cz = xInt(r, rz * 2 + 1) - rz;
      if (d->nchest && d->chest[0][0] == cx && d->chest[0][1] == cz) continue;  // not empty
      static const int8_t sides[4][2] = { { 0, -1 }, { 1, 0 }, { 0, 1 }, { -1, 0 } };
      int solid = 0;
      for (int s = 0; s < 4; s ++) {
        int nx = cx + sides[s][0], nz = cz + sides[s][1];
        if (d->nchest && d->chest[0][0] == nx && d->chest[0][1] == nz) { solid ++; continue; }
        if (nx >= -rx && nx <= rx && nz >= -rz && nz <= rz) continue;  // inside: air
        // A wall: cobblestone where it was solid over solid ground
        if (kindAt(hs, x + nx, y - 1, z + nz) == K_SOLID && kindAt(hs, x + nx, y, z + nz) == K_SOLID) solid ++;
      }
      if (solid != 1) continue;
      d->chest[d->nchest][0] = (int8_t)cx; d->chest[d->nchest][1] = (int8_t)cz;
      d->nchest ++;
      xWgLong(r);  // the loot table seed
      break;
    }
  }
  // Util.getRandom of { skeleton, zombie, zombie, spider }
  static const uint8_t mobs[4] = { DG_SKELETON, DG_ZOMBIE, DG_ZOMBIE, DG_SPIDER };
  d->mob = mobs[xInt(r, 4)];
  return 1;
}

static int roomsOfChunk (int cx, int cz, ODungeon *out) {
  int64_t seed = owStructSeed();
  XRand r;
  xSeed(&r, seed);
  int64_t a = xWgLong(&r) | 1, b = xWgLong(&r) | 1;
  int64_t deco = (int64_t)((uint64_t)(int64_t)(cx * 16) * (uint64_t)a + (uint64_t)(int64_t)(cz * 16) * (uint64_t)b) ^ seed;
  int n = 0;
  Heights hs;
  for (int k = 0; k < DG_TRIES + DG_DEEP_TRIES; k ++) {
    // monster_room, then monster_room_deep (the next feature: its own seed)
    if (k == 0 || k == DG_TRIES) xSeed(&r, (int64_t)((uint64_t)deco + (k ? DG_FEATURE_INDEX + 1 : DG_FEATURE_INDEX) + 10000u * DG_FEATURE_STEP));
    int x = cx * 16 + xInt(&r, 16), z = cz * 16 + xInt(&r, 16), y;
    if (k < DG_TRIES) y = xInt(&r, 320);
    else {
      // Vanilla's Y -58 to -1, which this world doesn't have: squeezed into
      // its underground like the ores (Y -64..63 to 4..63)
      int vy = xInt(&r, 58) - 58;
      y = 4 + (vy + 64) * 59 / 127;
    }
    ODungeon d;
    hs.x0 = x - 4; hs.z0 = z - 4;
    memset(hs.h, 0xFF, sizeof(hs.h));
    // Rooms above the terrain never have a solid floor and roof: skip the
    // heights (the random is the same: nothing more is drawn for them...
    // except the two sizes, drawn first)
    if (y - 1 > getHeightAt(x, z)) { xInt(&r, 2); xInt(&r, 2); continue; }
    if (!tryRoom(&r, &hs, x, y, z, &d)) continue;
    if (n < DG_MAX_PER_CHUNK) out[n ++] = d;
  }
  return n;
}

/* ---------------------------------------------------------- the cache */

// The rooms of the last few chunks asked about, packed in 6 bytes each:
// chunks come in groups (a section needs its neighbours', a spawner check
// the chunks around a player)
#define DG_CACHE 16
typedef struct {
  uint8_t xz;          // x & 15 << 4 | z & 15
  uint8_t info;        // rx - 2 | rz - 2 << 1 | mob << 2 | nchest << 4
  int16_t y;
  uint8_t chest[2];    // dx + 3 | dz + 3 << 4
} PackedRoom;
static struct {
  int16_t cx, cz;
  uint8_t n, used;
  PackedRoom r[DG_MAX_PER_CHUNK];
} dg_cache[DG_CACHE];
static uint32_t dg_seed;
static uint8_t dg_valid, dg_clock;

static void unpack (int cx, int cz, const PackedRoom *p, ODungeon *d) {
  d->x = cx * 16 + (p->xz >> 4); d->z = cz * 16 + (p->xz & 15); d->y = p->y;
  d->rx = (uint8_t)(2 + (p->info & 1)); d->rz = (uint8_t)(2 + ((p->info >> 1) & 1));
  d->mob = (uint8_t)((p->info >> 2) & 3); d->nchest = (uint8_t)(p->info >> 4);
  for (int i = 0; i < 2; i ++) { d->chest[i][0] = (int8_t)((p->chest[i] & 15) - 3); d->chest[i][1] = (int8_t)((p->chest[i] >> 4) - 3); }
}

int dungeonsInChunk (int cx, int cz, ODungeon *out) {
  if (!dg_valid || dg_seed != world_seed) { memset(dg_cache, 0, sizeof(dg_cache)); dg_seed = world_seed; dg_valid = 1; }
  int k = -1, lru = 0;
  for (int i = 0; i < DG_CACHE; i ++) {
    if (dg_cache[i].used && dg_cache[i].cx == cx && dg_cache[i].cz == cz) { k = i; break; }
    // Age: how long since it was last used (the clock wraps)
    if (!dg_cache[i].used) { lru = i; continue; }
    if (dg_cache[lru].used && (uint8_t)(dg_clock - dg_cache[i].used) > (uint8_t)(dg_clock - dg_cache[lru].used)) lru = i;
  }
  if (k < 0) {
    ODungeon d[DG_MAX_PER_CHUNK];
    int n = roomsOfChunk(cx, cz, d);
    k = lru;
    dg_cache[k].cx = (int16_t)cx; dg_cache[k].cz = (int16_t)cz; dg_cache[k].n = (uint8_t)n;
    for (int i = 0; i < n; i ++) {
      PackedRoom *p = &dg_cache[k].r[i];
      p->xz = (uint8_t)(((d[i].x & 15) << 4) | (d[i].z & 15)); p->y = d[i].y;
      p->info = (uint8_t)((d[i].rx - 2) | ((d[i].rz - 2) << 1) | (d[i].mob << 2) | (d[i].nchest << 4));
      for (int c = 0; c < 2; c ++) p->chest[c] = (uint8_t)((unsigned)(d[i].chest[c][0] + 3) | ((unsigned)(d[i].chest[c][1] + 3) << 4));
    }
  }
  if (++ dg_clock == 0) dg_clock = 1;
  dg_cache[k].used = dg_clock;
  for (int i = 0; i < dg_cache[k].n; i ++) unpack(cx, cz, &dg_cache[k].r[i], &out[i]);
  return dg_cache[k].n;
}

// Calls fn for every room that reaches the column box (rooms reach 4
// blocks from their spawner, so from the chunks around)
typedef void (*RoomFn) (const ODungeon *d, void *ctx);
static void forEachRoom (int x0, int z0, int x1, int z1, RoomFn fn, void *ctx) {
  for (int cz = (z0 - 4) >> 4; cz <= (z1 + 4) >> 4; cz ++) {
    for (int cx = (x0 - 4) >> 4; cx <= (x1 + 4) >> 4; cx ++) {
      ODungeon d[DG_MAX_PER_CHUNK];
      int n = dungeonsInChunk(cx, cz, d);
      for (int i = 0; i < n; i ++) {
        if (d[i].x + d[i].rx + 1 < x0 || d[i].x - d[i].rx - 1 > x1 || d[i].z + d[i].rz + 1 < z0 || d[i].z - d[i].rz - 1 > z1) continue;
        fn(&d[i], ctx);
      }
    }
  }
}


/* ------------------------------------------------------------ blocks */

typedef struct { int x0, y0, z0, x1, y1, z1; DGPutFn put; void *ctx; } RenderCtx;

static void renderRoom (const ODungeon *d, void *vctx) {
  RenderCtx *c = (RenderCtx *)vctx;
  int ax = d->x - d->rx - 1, bx = d->x + d->rx + 1, az = d->z - d->rz - 1, bz = d->z + d->rz + 1;
  int ya = d->y - 1, yb = d->y + 3;
  int x0 = ax > c->x0 ? ax : c->x0, x1 = bx < c->x1 ? bx : c->x1;
  int z0 = az > c->z0 ? az : c->z0, z1 = bz < c->z1 ? bz : c->z1;
  int y0 = ya > c->y0 ? ya : c->y0, y1 = yb < c->y1 ? yb : c->y1;
  if (x0 > x1 || z0 > z1 || y0 > y1) return;
  for (int x = x0; x <= x1; x ++) {
    for (int z = z0; z <= z1; z ++) {
      int h = getHeightAt(x, z);
      uint8_t wall = x == ax || x == bx || z == az || z == bz;
      for (int y = y0; y <= y1; y ++) {
        block_t b;
        if (wall || y == ya) {
          // Air where the block under it isn't solid, cobblestone where it
          // is and this one was too; the floor mossy 3 times in 4
          block_t below = getBaseTerrainAt(x, y - 1, z, h), here = getBaseTerrainAt(x, y, z, h);
          if (y - 1 > h || isMobPassable(below)) b = B_air;
          else if (y > h || isMobPassable(here) || here == B_bedrock) continue;
          else if (y == ya && (hash3i(x, y, z, world_seed ^ 0xD0D6E0u) & 3) != 0) b = B_mossy_cobblestone;
          else b = B_cobblestone;
        } else {
          b = B_air;
          if (y == d->y) {
            int dx = x - d->x, dz = z - d->z;
            if (!dx && !dz) b = B_spawner;
            for (int i = 0; i < d->nchest; i ++) if (d->chest[i][0] == dx && d->chest[i][1] == dz) b = B_chest;
          }
        }
        c->put(c->ctx, x, y, z, b);
      }
    }
  }
}

void dungeonRender (int x0, int y0, int z0, int x1, int y1, int z1, DGPutFn put, void *ctx) {
  if (y0 > 322 || y1 < -1) return;
  RenderCtx c = { x0, y0, z0, x1, y1, z1, put, ctx };
  forEachRoom(x0, z0, x1, z1, renderRoom, &c);
}

typedef struct { int32_t x0, z0, x1, z1, *xs, *zs; int16_t *ys; uint8_t *mobs; int n, max, spawners; } ListCtx;
static void listRoom (const ODungeon *d, void *vctx) {
  ListCtx *l = (ListCtx *)vctx;
  if (l->spawners) {
    if (d->x < l->x0 || d->x > l->x1 || d->z < l->z0 || d->z > l->z1 || l->n >= l->max) return;
    l->xs[l->n] = d->x; l->ys[l->n] = d->y; l->zs[l->n] = d->z; l->mobs[l->n] = d->mob; l->n ++;
    return;
  }
  for (int i = 0; i < d->nchest; i ++) {
    int32_t x = d->x + d->chest[i][0], z = d->z + d->chest[i][1];
    if (x < l->x0 || x > l->x1 || z < l->z0 || z > l->z1 || l->n >= l->max) continue;
    l->xs[l->n] = x; l->ys[l->n] = d->y; l->zs[l->n] = z; l->n ++;
  }
}

int dungeonChests (int x0, int z0, int x1, int z1, int32_t *xs, int16_t *ys, int32_t *zs, int max) {
  ListCtx l = { x0, z0, x1, z1, xs, zs, ys, 0, 0, max, 0 };
  forEachRoom(x0, z0, x1, z1, listRoom, &l);
  return l.n;
}

int dungeonSpawners (int x0, int z0, int32_t *xs, int16_t *ys, int32_t *zs, uint8_t *mobs, int max) {
  ListCtx l = { x0, z0, x0 + 15, z0 + 15, xs, zs, ys, mobs, 0, max, 1 };
  forEachRoom(x0, z0, x0 + 15, z0 + 15, listRoom, &l);
  return l.n;
}

/* ---------------------------------------------------------- spawners */

/*
 * BaseSpawner.serverTick with a dungeon's defaults: while a player is
 * within 16 blocks of the spawner, a delay (20 vanilla ticks at first, then
 * 200 + nextInt(600)) counts down; then 4 tries at a spot up to 4 blocks
 * away (triangular), Y - 1 to Y + 1, each needing room for the mob and
 * darkness (no block light, no sky; Monster.checkMonsterSpawnRules), and
 * stopping (with a new delay) once 6 mobs of the kind are within 4 blocks
 * of the spawner's block. The mob slots are shared: spawners leave the last
 * DG_SLOT_RESERVE free for everything else.
 */
#define DG_RANGE 16
#define DG_ACTIVE 4
#define DG_SLOT_RESERVE 4
#define DG_VANILLA_TICKS (20.0f / TICKS_PER_SECOND >= 1.5f ? (int)(20.0f / TICKS_PER_SECOND + 0.5f) : 1)
static struct {
  int32_t x, z;
  int16_t y, delay;   // delay: vanilla ticks left (0: free entry)
  uint8_t mob, seen;
} dg_active[DG_ACTIVE];
static uint8_t dg_tick;

static const uint8_t dg_mob_type[3] = { MOB_SKELETON, MOB_ZOMBIE, MOB_SPIDER };
static const uint8_t dg_mob_health[3] = { SKELETON_HEALTH, 20, SPIDER_HEALTH };

void resetDungeonSpawners (void) {
  memset(dg_active, 0, sizeof(dg_active));
}

static float dgRand (void) { return (fast_rand() & 0xFFFFFF) * (1.0f / 16777216.0f); }

static int freeMobSlots (void) {
  int n = 0;
  for (int i = 0; i < MAX_MOBS; i ++) if (mob_data[i].type == 0) n ++;
  return n;
}

static void spawnerFire (int k) {
  int type = dg_mob_type[dg_active[k].mob];
  int32_t sx = dg_active[k].x, sz = dg_active[k].z;
  int sy = dg_active[k].y;
  uint8_t spawned = false;
  for (int t = 0; t < 4; t ++) {
    // The cap: mobs of the kind in the spawner's block grown by 4
    int near = 0;
    for (int i = 0; i < MAX_MOBS; i ++) {
      MobData *m = &mob_data[i];
      if (m->type != type || (m->data & 31) == 0 || mob_dimension[i] != DIM_overworld) continue;
      if (m->x >= sx - 4 && m->x <= sx + 4 && m->z >= sz - 4 && m->z <= sz + 4 && m->y >= sy - 4 && m->y <= sy + 5) near ++;
    }
    // Vanilla starts a new delay at the cap
    if (near >= 6) { spawned = true; break; }
    if (freeMobSlots() <= DG_SLOT_RESERVE) break;
    int x = (int)floorf(sx + (dgRand() - dgRand()) * 4.0f + 0.5f);
    int z = (int)floorf(sz + (dgRand() - dgRand()) * 4.0f + 0.5f);
    int y = sy + (int)(fast_rand() % 3) - 1;
    int sy2 = mobStandY((short)x, y, (short)z, type == MOB_SPIDER ? 1 : 2);
    if (sy2 < y - 1 || sy2 > y + 1 || sy2 < 1 || sy2 > 250) continue;
    // Darkness: no sky above, no light placed nearby
    if (sy2 > getHeightAt(x, z) || isNearPlacedLight((short)x, (uint8_t)sy2, (short)z)) continue;
    // Not on top of another mob
    int taken = 0;
    for (int i = 0; i < MAX_MOBS && !taken; i ++)
      taken = mob_data[i].type && mob_dimension[i] == DIM_overworld && mob_data[i].x == x && mob_data[i].z == z && abs((int)mob_data[i].y - sy2) < 2;
    if (taken) continue;
    spawnMob((uint8_t)type, (short)x, (uint8_t)sy2, (short)z, dg_mob_health[dg_active[k].mob]);
    spawned = true;
  }
  // Vanilla tries again the next tick when nothing could spawn (too
  // light, no room); here a second later, to spare the board
  dg_active[k].delay = spawned ? (int16_t)(200 + fast_rand() % 600) : 20;
}

void tickDungeonSpawners (void) {
  if (current_dimension != DIM_overworld || difficulty == 0) return;
  // Once a second: which spawners have a player within 16 blocks
  if (++ dg_tick >= (uint8_t)(TICKS_PER_SECOND >= 1 ? TICKS_PER_SECOND : 1)) {
    dg_tick = 0;
    for (int k = 0; k < DG_ACTIVE; k ++) dg_active[k].seen = 0;
    for (int p = 0; p < MAX_PLAYERS; p ++) {
      PlayerData *pl = &player_data[p];
      if (!seesDimension(p, DIM_overworld) || pl->health == 0 || (pl->flags & 0x20)) continue;
      for (int cz = (pl->z - DG_RANGE) >> 4; cz <= (pl->z + DG_RANGE) >> 4; cz ++) {
        for (int cx = (pl->x - DG_RANGE) >> 4; cx <= (pl->x + DG_RANGE) >> 4; cx ++) {
          ODungeon d[DG_MAX_PER_CHUNK];
          int n = dungeonsInChunk(cx, cz, d);
          for (int i = 0; i < n; i ++) {
            float dx = pl->x + 0.5f - (d[i].x + 0.5f), dy = pl->y - (d[i].y + 0.5f), dz = pl->z + 0.5f - (d[i].z + 0.5f);
            if (dx * dx + dy * dy + dz * dz > DG_RANGE * DG_RANGE) continue;
            int k = -1, empty = -1;
            for (int j = 0; j < DG_ACTIVE; j ++) {
              if (dg_active[j].delay && dg_active[j].x == d[i].x && dg_active[j].y == d[i].y && dg_active[j].z == d[i].z) k = j;
              else if (!dg_active[j].delay && empty < 0) empty = j;
            }
            if (k < 0) {
              if (empty < 0) continue;
              k = empty;
              dg_active[k].x = d[i].x; dg_active[k].y = d[i].y; dg_active[k].z = d[i].z;
              dg_active[k].mob = d[i].mob; dg_active[k].delay = 20;
            }
            dg_active[k].seen = 1;
          }
        }
      }
    }
    // Spawners nobody is near stop (and start over at 20 ticks)
    for (int k = 0; k < DG_ACTIVE; k ++) if (!dg_active[k].seen) dg_active[k].delay = 0;
  }
  for (int k = 0; k < DG_ACTIVE; k ++) {
    if (!dg_active[k].delay) continue;
    // The spawner must still be there (players can break it)
    dg_active[k].delay -= DG_VANILLA_TICKS;
    if (dg_active[k].delay > 0) continue;
    dg_active[k].delay = 1;
    if (getBlockAt(dg_active[k].x, dg_active[k].y, dg_active[k].z) != B_spawner) { dg_active[k].delay = 0; continue; }
    spawnerFire(k);
  }
}
