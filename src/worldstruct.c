/*
 * Natural Overworld structures (see include/worldstruct.h).
 *
 * Every structure is vanilla 1.21.8's, from its own templates and piece
 * code: villages, ruined portals and shipwrecks (ow_struct.c), desert
 * pyramids and jungle temples (ow_temples.c), mineshafts (ow_mineshaft.c);
 * strongholds have their own file (stronghold.c). This file places them
 * like vanilla's structure sets (random_spread: a candidate chunk per
 * region of `spacing` chunks from the seed, kept if the biome suits it),
 * keeps a small cache of what each region holds, and lays their blocks
 * over the terrain for a chunk section or a column. Villages and
 * mineshafts are assembled into the slots the Nether's structures use
 * (sharedStructSlot): only one dimension is loaded at a time.
 *
 * Everything is a function of the seed and the terrain heights, so the
 * board and the VM proxy agree. Chests cost no RAM until a player opens
 * (or breaks) one; their loot comes from the seed and the position.
 */
#include <stdint.h>
#include <string.h>

#include "globals.h"
#include "registries.h"
#include "noise.h"
#include "jrand.h"
#include "worldgen.h"
#include "worldstruct.h"
#include "worldgen_nether.h"
#include "dimension.h"
#include "stronghold.h"
#include "ow_data.h"
#include "ow_struct.h"
#include "ow_temples.h"
#include "ow_mineshaft.h"
#include "ow_dungeon.h"
#include "ow_struct_blocks.h"
#include "villager_data.h"
#include "procedures.h"

#define SEA_LEVEL 63

// The 64-bit seed vanilla's structure code takes, from the world seed
static int64_t owSeed (void) {
  uint64_t s = (uint64_t)world_seed * 0x9E3779B97F4A7C15ull;
  s ^= s >> 29; s *= 0xBF58476D1CE4E5B9ull; s ^= s >> 32;
  return (int64_t)s;
}

int64_t owStructSeed (void) { return owSeed(); }

static inline int32_t fdiv (int32_t a, int32_t b) {
  return a >= 0 ? a / b : -((-a + b - 1) / b);
}

/* ------------------------------------------------------------ placement */

typedef struct {
  uint8_t kind;          // ST_*
  uint8_t spacing, separation;
  int32_t salt;
  int16_t reach;         // farthest any block is from the start chunk's corner
} Spread;

// Vanilla's structure sets (1.21 structure_set), except villages: about
// 2.9 times as many as vanilla's 34 / 8 (the owner's choice)
static const Spread spreads[] = {
  { ST_VILLAGE, 20, 6, 10387312, OV_MAX_DIST + 48 },
  { ST_DESERT, OT_SPACING, OT_SEPARATION, OT_SALT_DESERT, 32 },
  { ST_JUNGLE, OT_SPACING, OT_SEPARATION, OT_SALT_JUNGLE, 32 },
  { ST_PORTAL, 40, 15, 34222645, 48 },
  { ST_SHIP, 24, 4, 165745295, 48 },
};
#define SPREAD_COUNT (sizeof(spreads) / sizeof(spreads[0]))

// The candidate start chunk of region (rx, rz) (random_spread, linear)
static void spreadChunk (const Spread *sp, int rx, int rz, int *cx, int *cz) {
  JRand r;
  jrLargeFeatureWithSalt(&r, owSeed(), rx, rz, sp->salt);
  *cx = rx * sp->spacing + jrNextInt(&r, sp->spacing - sp->separation);
  *cz = rz * sp->spacing + jrNextInt(&r, sp->spacing - sp->separation);
}

static uint8_t isOcean (uint8_t b) {
  return b == W_ocean || b == W_deep_ocean || b == W_cold_ocean || b == W_deep_cold_ocean ||
    b == W_frozen_ocean || b == W_deep_frozen_ocean || b == W_lukewarm_ocean ||
    b == W_deep_lukewarm_ocean || b == W_warm_ocean;
}

// Village type of a biome (vanilla's has_structure/village_* tags), or -1
static int villageType (uint8_t b) {
  if (b == W_plains || b == W_meadow) return 0;
  if (b == W_desert) return 1;
  if (b == W_savanna) return 2;
  if (b == W_snowy_plains) return 3;
  if (b == W_taiga) return 4;
  return -1;
}

// Ruined portal kind of a biome (has_structure/ruined_portal_* tags)
static int portalKind (uint8_t b) {
  if (b == W_desert) return OP_DESERT;
  if (b == W_jungle || b == W_sparse_jungle) return OP_JUNGLE;
  if (b == W_swamp || b == W_mangrove_swamp) return OP_SWAMP;
  if (isOcean(b)) return OP_OCEAN;
  if (b == W_windswept_hills || b == W_savanna_plateau || b == W_stony_shore || b == W_meadow ||
      b == W_frozen_peaks || b == W_jagged_peaks || b == W_stony_peaks || b == W_snowy_slopes) return OP_MOUNTAIN;
  return OP_STANDARD;
}

// Heights for the structure code: the first free block over the terrain
// (WORLD_SURFACE_WG counts water, OCEAN_FLOOR_WG doesn't)
static int owHeight (void *ctx, int x, int z, int floor) {
  (void)ctx;
  int h = getHeightAt(x, z);
  if (!floor && h < SEA_LEVEL) return SEA_LEVEL + 1;
  return h + 1;
}
static int otHeight (void *ctx, int x, int z) { return owHeight(ctx, x, z, 0); }

// What each region holds, worked out once (the last few are kept)
typedef struct {
  uint8_t kind, valid, sub;  // sub: village type / portal kind / ship beached
  int16_t rx, rz, cx, cz;
  uint32_t seed;
  union {
    struct { int16_t mx, my, mz, x0, z0, x1, z1, y1; } v;  // village: center, box, top
    OPortal p;
    OShip s;
    OTemple t;
  } u;
} Region;
#define REGION_CACHE 12
static Region regions[REGION_CACHE];
static uint8_t region_next;

static void villageCheck (Region *g);

static const Region *regionAt (const Spread *sp, int rx, int rz) {
  for (int i = 0; i < REGION_CACHE; i ++) {
    Region *g = &regions[i];
    if (g->kind == sp->kind && g->rx == rx && g->rz == rz && g->seed == world_seed) return g;
  }
  Region *g = &regions[region_next];
  region_next = (region_next + 1) % REGION_CACHE;
  memset(g, 0, sizeof(*g));
  g->kind = sp->kind; g->rx = (int16_t)rx; g->rz = (int16_t)rz; g->seed = world_seed;
  int cx, cz;
  if (sp->kind == ST_DESERT || sp->kind == ST_JUNGLE) otCandidateChunk(owSeed(), sp->kind == ST_DESERT ? OT_DESERT : OT_JUNGLE, rx, rz, &cx, &cz);
  else spreadChunk(sp, rx, rz, &cx, &cz);
  g->cx = (int16_t)cx; g->cz = (int16_t)cz;
  int64_t seed = owSeed();
  switch (sp->kind) {
    case ST_VILLAGE: villageCheck(g); break;
    case ST_DESERT: case ST_JUNGLE: {
      int x, y, z;
      otStubPos(cx, cz, otHeight, 0, &x, &y, &z);
      uint8_t b = getOverworldBiome(x, z);
      if (sp->kind == ST_DESERT ? b != W_desert : (b != W_jungle && b != W_sparse_jungle)) break;
      g->valid = (uint8_t)otDescribe(seed, sp->kind == ST_DESERT ? OT_DESERT : OT_JUNGLE, cx, cz, otHeight, 0, &g->u.t);
      break;
    }
    case ST_PORTAL: {
      // Vanilla checks the biome at the start chunk's corner
      uint8_t b = getOverworldBiome(cx * 16, cz * 16);
      int kind = portalKind(b);
      opPlan(seed, cx, cz, kind, isColdBiome(b), owHeight, 0, &g->u.p);
      g->sub = (uint8_t)kind;
      g->valid = 1;
      break;
    }
    case ST_SHIP: {
      // ...and for shipwrecks at the chunk's middle
      uint8_t b = getOverworldBiome(cx * 16 + 7, cz * 16 + 7);
      int beached = b == W_beach || b == W_snowy_beach;
      if (!beached && !isOcean(b)) break;
      osPlan(seed, cx, cz, beached, owHeight, 0, &g->u.s);
      g->sub = (uint8_t)beached;
      g->valid = 1;
      break;
    }
    default: break;
  }
  return g;
}

/* ------------------------------------------------------------- villages */

// Which village (if any) starts in chunk (cx, cz): vanilla tries the five
// village structures in a weighted random order, each with its own start
// piece, and keeps the first whose start piece's center is in its biomes
static int villageTypeAt (int cx, int cz, int *mx, int *mz) {
  int64_t seed = owSeed();
  JRand r;
  jrLargeFeatureSeed(&r, seed, cx, cz);
  uint8_t left[OD_NBIOMES];
  int n = OD_NBIOMES;
  for (int i = 0; i < n; i ++) left[i] = (uint8_t)i;
  while (n > 0) {
    int k = jrNextInt(&r, n);
    int type = left[k];
    int x, z;
    if (ovStartCenter(seed, cx, cz, type, &x, &z) && villageType(getOverworldBiome(x, z)) == type) {
      *mx = x; *mz = z;
      return type;
    }
    for (int i = k; i < n - 1; i ++) left[i] = left[i + 1];
    n --;
  }
  return -1;
}

void owAssembleSlot (int type, int cx, int cz, void *slot, int16_t box[6]) {
  int64_t seed = owSeed();
  if (type == NS_OW_VILLAGE) {
    OVillage *v = (OVillage *)slot;
    int mx, mz, vt = villageTypeAt(cx, cz, &mx, &mz);
    if (vt < 0 || !ovAssemble(seed, cx, cz, vt, owHeight, 0, v)) {
      v->n = 0; v->smith = 0; v->x0 = v->z0 = 1; v->x1 = v->z1 = 0; v->y0 = 1; v->y1 = 0;
    }
    box[0] = v->x0; box[1] = v->z0; box[2] = v->x1; box[3] = v->z1; box[4] = v->y0; box[5] = v->y1;
  } else if (type == NS_OW_MINESHAFT) {
    OMineshaft *m = (OMineshaft *)slot;
    omAssemble(seed, cx, cz, m);
    int32_t b[6]; omBoundingBox(m, b);
    box[0] = (int16_t)b[0]; box[1] = (int16_t)b[2]; box[2] = (int16_t)b[3]; box[3] = (int16_t)b[5];
    box[4] = (int16_t)b[1]; box[5] = (int16_t)b[4];
  } else if (type == NS_OW_STRONGHOLD) {
    SHStronghold *s = (SHStronghold *)slot;
    strongholdAssemble(cx, s);
    int32_t b[6]; shBoundingBox(s, b);
    box[0] = (int16_t)b[0]; box[1] = (int16_t)b[2]; box[2] = (int16_t)b[3]; box[3] = (int16_t)b[5];
    box[4] = (int16_t)b[1]; box[5] = (int16_t)b[4];
  }
}

static const OVillage *villageGet (const Region *g) {
  return (const OVillage *)sharedStructSlot(NS_OW_VILLAGE, g->cx, g->cz, 0);
}

// A village region's start: valid if one of the village types fits there
// and (the owner's choice, for the loot) it has a weaponsmith, toolsmith or
// armorer
static void villageCheck (Region *g) {
  int mx, mz;
  if (villageTypeAt(g->cx, g->cz, &mx, &mz) < 0) return;
  const OVillage *v = villageGet(g);
  if (!v->n || !v->smith) return;
  g->valid = 1;
  g->sub = v->biome;
  g->u.v.mx = v->mx; g->u.v.my = v->my; g->u.v.mz = v->mz;
  g->u.v.x0 = v->x0; g->u.v.z0 = v->z0; g->u.v.x1 = v->x1; g->u.v.z1 = v->z1;
  // The highest rigid piece (streets follow the ground)
  int top = v->my;
  for (int i = 0; i < v->n; i ++) {
    if (ovPieceTerrainMatching(v, i)) continue;
    int b[6]; ovPieceBox(v, i, b);
    if (b[4] > top) top = b[4];
  }
  g->u.v.y1 = (int16_t)top;
}

/* --------------------------------------------- what reaches a box of land */

typedef void (*RegionFn) (const Region *g, void *ctx);

// Calls fn for every valid structure start whose reach meets the column box
static void forEachRegion (int x0, int z0, int x1, int z1, RegionFn fn, void *ctx) {
  for (unsigned i = 0; i < SPREAD_COUNT; i ++) {
    const Spread *sp = &spreads[i];
    int size = sp->spacing * 16;
    int rx0 = fdiv(x0 - sp->reach, size), rx1 = fdiv(x1 + sp->reach + 16, size);
    int rz0 = fdiv(z0 - sp->reach, size), rz1 = fdiv(z1 + sp->reach + 16, size);
    for (int rz = rz0; rz <= rz1; rz ++) {
      for (int rx = rx0; rx <= rx1; rx ++) {
        int cx, cz;
        if (sp->kind == ST_DESERT || sp->kind == ST_JUNGLE) otCandidateChunk(owSeed(), sp->kind == ST_DESERT ? OT_DESERT : OT_JUNGLE, rx, rz, &cx, &cz);
        else spreadChunk(sp, rx, rz, &cx, &cz);
        // The start chunk's reach, before anything costs a height
        if (cx * 16 + 16 + sp->reach < x0 || cx * 16 - sp->reach > x1 || cz * 16 + 16 + sp->reach < z0 || cz * 16 - sp->reach > z1) continue;
        const Region *g = regionAt(sp, rx, rz);
        if (g->valid) fn(g, ctx);
      }
    }
  }
}

// Mineshaft starts are per chunk (0.4%): those within reach of the box
#define MS_REACH 7   // chunks
typedef void (*MineFn) (int cx, int cz, void *ctx);
static void forEachMineshaft (int x0, int z0, int x1, int z1, MineFn fn, void *ctx) {
  int64_t seed = owSeed();
  for (int cz = (z0 >> 4) - MS_REACH; cz <= (z1 >> 4) + MS_REACH; cz ++)
    for (int cx = (x0 >> 4) - MS_REACH; cx <= (x1 >> 4) + MS_REACH; cx ++)
      if (omIsStart(seed, cx, cz)) fn(cx, cz, ctx);
}

/* -------------------------------------------------------------- blocks */

static const block_t ow_blocks[OW_NBLOCKS] = OW_BLOCKS;
static const block_t temple_blocks[TEMPLE_NBLOCKS] = TEMPLE_BLOCKS;
static const block_t mineshaft_blocks[MINESHAFT_NBLOCKS] = MINESHAFT_BLOCKS;

// Where blocks go: chunk_section (a 16x16x16 section) or a column run
typedef struct {
  OWTarget t;
  int x0, y0, z0, y1;
  block_t *out;
  uint8_t column;
  uint8_t fill_biome_x;  // unused
} Target;

static inline block_t *slotOf (Target *t, int x, int y, int z) {
  if (t->column) return &t->out[y - t->y0];
  unsigned a = (unsigned)((x - t->x0) + ((z - t->z0) << 4) + ((y - t->y0) << 8));
  return &t->out[(a & ~7u) | (7u - (a & 7u))];
}

static void putBlock (Target *t, int x, int y, int z, block_t b, int if_air) {
  if (y < t->y0 || y > t->y1) return;
  if (t->column) { (void)x; (void)z; }
  else if (x < t->x0 || x > t->x0 + 15 || z < t->z0 || z > t->z0 + 15) return;
  block_t *p = slotOf(t, x, y, z);
  if (if_air && *p != B_air) return;
  *p = b;
}

/*
 * Village farms: the owner wants every crop fully grown (wheat age 7,
 * carrots and potatoes 7, beetroots 3). Not what 1.21.8's templates do:
 * they hold wheat at ages 0-7 (about 40% at 7) and the farm processors
 * turn some of it into carrots, potatoes and beetroots at age 0. 0 keeps
 * the templates' ages.
 */
#ifndef VILLAGE_CROPS_GROWN
  #define VILLAGE_CROPS_GROWN 1
#endif

static block_t grownCrop (block_t b) {
  switch (b) {
    case B_wheat: case B_wheat_a1: case B_wheat_a2: case B_wheat_a3:
    case B_wheat_a4: case B_wheat_a5: case B_wheat_a6: return B_wheat_a7;
    case B_carrots: return B_carrots_a7;
    case B_potatoes: return B_potatoes_a7;
    case B_beetroots: return B_beetroots_a3;
    default: return b;
  }
}

static void owPut (OWTarget *ot, int x, int y, int z, uint16_t s, int if_air) {
  Target *t = (Target *)ot->ctx;
  block_t b;
  if (s == OW_FILL) {
    // Beard fill: the ground's own block
    uint8_t bi = getOverworldBiome(x, z);
    b = bi == W_desert ? B_sand : B_dirt;
  } else b = ow_blocks[s];
  #if VILLAGE_CROPS_GROWN
  b = grownCrop(b);
  #endif
  putBlock(t, x, y, z, b, if_air);
}

static int owLoc (OWTarget *ot, int x, int y, int z) {
  (void)ot;
  int h = getHeightAt(x, z);
  if (y > h && y <= SEA_LEVEL) {
    if (y == SEA_LEVEL && isColdBiome(getOverworldBiome(x, z))) return OD_LOC_ICE;
    return OD_LOC_WATER;
  }
  return 0;
}

static void templePut (void *ctx, int x, int y, int z, uint8_t s) {
  putBlock((Target *)ctx, x, y, z, temple_blocks[s], 0);
}

// fillColumnDown: from ytop down while the natural block is air or liquid
static void templeFill (void *ctx, int x, int ytop, int z, uint8_t s) {
  Target *t = (Target *)ctx;
  int h = getHeightAt(x, z);
  int lo = h + 1;
  for (int y = ytop; y >= lo && y >= 1; y --) putBlock(t, x, y, z, temple_blocks[s], 0);
}

static void minePut (void *ctx, int x, int y, int z, uint8_t s) {
  putBlock((Target *)ctx, x, y, z, mineshaft_blocks[s], 0);
}
// Terrain heights for the mineshafts' liquid checks: the same few sample
// columns come up again and again, and a height costs a dozen octaves of
// noise, so the last ones are kept
#define MINE_HCACHE 64
static struct { int16_t x, z; uint8_t h, valid; } mine_h[MINE_HCACHE];
static uint32_t mine_h_seed;
static int mineColumnHeight (int x, int z) {
  if (mine_h_seed != world_seed) { memset(mine_h, 0, sizeof(mine_h)); mine_h_seed = world_seed; }
  unsigned k = ((unsigned)x * 73856093u ^ (unsigned)z * 19349663u) & (MINE_HCACHE - 1);
  if (mine_h[k].valid && mine_h[k].x == x && mine_h[k].z == z) return mine_h[k].h;
  int h = getHeightAt(x, z);
  mine_h[k].x = (int16_t)x; mine_h[k].z = (int16_t)z; mine_h[k].h = (uint8_t)h; mine_h[k].valid = 1;
  return h;
}

static int mineWorld (void *ctx, int x, int y, int z) {
  (void)ctx;
  int h = mineColumnHeight(x, z);
  if (y <= h) return OM_SOLID;
  return y <= SEA_LEVEL ? OM_LIQUID : OM_AIR;
}
static int mineHeight (void *ctx, int x, int z) { (void)ctx; return mineColumnHeight(x, z) + 1; }

typedef struct { Target *t; int x0, y0, z0, x1, y1, z1; uint8_t surface; } RenderCtx;

static void renderMine (int cx, int cz, void *vctx) {
  RenderCtx *c = (RenderCtx *)vctx;
  const int16_t *box;
  const OMineshaft *m = (const OMineshaft *)sharedStructSlot(NS_OW_MINESHAFT, cx, cz, &box);
  if (box[2] < c->x0 || box[0] > c->x1 || box[3] < c->z0 || box[1] > c->z1) return;
  omRender(m, c->x0, c->y0, c->z0, c->x1, c->y1, c->z1, mineWorld, mineHeight, minePut, c->t);
}

/*
 * Single blocks and column runs near mineshafts: a mineshaft's blocks in a
 * column don't depend on the terrain blocks there (only on heights), but
 * working them out walks the pieces' whole boxes. So the result for the
 * last few columns is kept as a list of (y, block), all mineshafts of the
 * column together, in render order.
 */
#define MCOL_KEEP 4
#define MCOL_MAX 24
#define MCOL_SPAN 192
static struct {
  int32_t x, z;
  uint32_t seed, used;
  uint8_t valid, n;
  int16_t y[MCOL_MAX];
  block_t b[MCOL_MAX];
} mcols[MCOL_KEEP];
static uint32_t mcol_clock;

typedef struct { int16_t cx, cz, y0, y1; } MineRef;

// Applies the mineshafts' blocks of column (x, z) to the target
static void mineColumn (Target *t, int x, int z, const MineRef *mr, int nm) {
  int lo = 0x7FFF, hi = -0x7FFF;
  for (int i = 0; i < nm; i ++) { if (mr[i].y0 < lo) lo = mr[i].y0; if (mr[i].y1 > hi) hi = mr[i].y1; }
  if (lo < 0) lo = 0;
  int slot = -1, lru = 0;
  for (int i = 0; i < MCOL_KEEP; i ++) {
    if (mcols[i].valid && mcols[i].x == x && mcols[i].z == z && mcols[i].seed == world_seed) { slot = i; break; }
    if (!mcols[i].valid || mcols[i].used < mcols[lru].used) lru = i;
  }
  if (slot < 0 && hi - lo + 1 <= MCOL_SPAN) {
    // Render the whole column once into a scratch run
    block_t run[MCOL_SPAN];
    for (int i = 0; i <= hi - lo; i ++) run[i] = B_NONE;
    Target ct = *t;
    ct.t.ctx = &ct; ct.y0 = lo; ct.y1 = hi; ct.out = run; ct.column = 1;
    RenderCtx rc = { &ct, x, lo, z, x, hi, z, 0 };
    for (int i = 0; i < nm; i ++) renderMine(mr[i].cx, mr[i].cz, &rc);
    int n = 0, ok = 1;
    for (int i = 0; i <= hi - lo; i ++) {
      if (run[i] == B_NONE) continue;
      if (n == MCOL_MAX) { ok = 0; break; }
      mcols[lru].y[n] = (int16_t)(lo + i); mcols[lru].b[n] = run[i]; n ++;
    }
    if (ok) {
      mcols[lru].x = x; mcols[lru].z = z; mcols[lru].seed = world_seed; mcols[lru].n = (uint8_t)n; mcols[lru].valid = 1;
      slot = lru;
    } else {
      // Too many to keep: apply the run as it is
      for (int i = 0; i <= hi - lo; i ++) if (run[i] != B_NONE) putBlock(t, x, lo + i, z, run[i], 0);
      return;
    }
  }
  if (slot < 0) {
    RenderCtx rc = { t, x, t->y0, z, x, t->y1, z, 0 };
    for (int i = 0; i < nm; i ++) renderMine(mr[i].cx, mr[i].cz, &rc);
    return;
  }
  mcols[slot].used = ++ mcol_clock;
  for (int i = 0; i < mcols[slot].n; i ++) putBlock(t, x, mcols[slot].y[i], z, mcols[slot].b[i], 0);
}

static void renderRegion (const Region *g, void *vctx) {
  RenderCtx *c = (RenderCtx *)vctx;
  OWTarget *ot = &c->t->t;
  switch (g->kind) {
    case ST_VILLAGE:
      if (g->u.v.x1 < c->x0 - 8 || g->u.v.x0 > c->x1 + 8 || g->u.v.z1 < c->z0 - 8 || g->u.v.z0 > c->z1 + 8) return;
      ovRender(villageGet(g), c->x0, c->y0, c->z0, c->x1, c->y1, c->z1, ot);
      break;
    case ST_PORTAL: opRender(&g->u.p, c->x0, c->y0, c->z0, c->x1, c->y1, c->z1, ot); break;
    case ST_SHIP: osRender(&g->u.s, c->x0, c->y0, c->z0, c->x1, c->y1, c->z1, ot); break;
    case ST_DESERT: case ST_JUNGLE:
      otRender(&g->u.t, c->x0, c->y0, c->z0, c->x1, c->y1, c->z1, templePut, templeFill, c->t);
      break;
    default: break;
  }
}

// Buried treasure: 1% of beach chunks, its chest at the chunk's (9, 9) on
// top of the stone under the beach sand
static uint8_t treasureAt (int32_t x, int32_t z) {
  int32_t cx = x >> 4, cz = z >> 4;
  if ((x & 15) != 9 || (z & 15) != 9) return 0;
  if (hash3i(cx, 0x7106, cz, world_seed) % 100 != 0) return 0;
  uint8_t b = getOverworldBiome(x, z);
  return (b == W_beach || b == W_snowy_beach) && getHeightAt(x, z) >= SEA_LEVEL;
}
static int treasureY (int32_t x, int32_t z) {
  return getHeightAt(x, z) - 2;
}

/*
 * What reaches each chunk column (mineshafts and the valid structure
 * starts, with their boxes), for the last few columns asked about: chunk
 * sections come column by column, and single blocks (mobs, physics,
 * players digging) stay around the players.
 */
#define NEAR_REFS 8
#define NEAR_COLS 6
typedef struct {
  int16_t x0, z0, x1, z1, y0, y1;  // where it can place blocks
  uint8_t mine, spread;
  int16_t a, b;                    // mineshaft start chunk, or region
} NearRef;
#define NEAR_VPIECES 40
typedef struct {
  int32_t x0, z0;
  uint32_t seed, used;
  uint8_t valid, n;
  uint8_t vref;                      // the village whose pieces are listed (0xFF: none)
  int8_t nvp;                        // -1: too many to list
  uint8_t vp[NEAR_VPIECES];          // its pieces that reach the column
  NearRef r[NEAR_REFS];
} NearCol;
static NearCol near_cols[NEAR_COLS];
static uint32_t near_clock;
static NearCol *near_fill;

// Mineshafts' bounding boxes, kept apart from the assembled pieces (which
// share two slots with villages and strongholds): most blocks near a
// mineshaft's start are outside its box, and need no assembly
#define MBOX_KEEP 16
static struct { int16_t cx, cz; int16_t box[6]; uint32_t seed; uint8_t valid; } mboxes[MBOX_KEEP];
static uint8_t mbox_next;
static const int16_t *mineBox (int cx, int cz) {
  for (int i = 0; i < MBOX_KEEP; i ++)
    if (mboxes[i].valid && mboxes[i].cx == cx && mboxes[i].cz == cz && mboxes[i].seed == world_seed) return mboxes[i].box;
  const int16_t *box;
  sharedStructSlot(NS_OW_MINESHAFT, cx, cz, &box);
  int k = mbox_next; mbox_next = (mbox_next + 1) % MBOX_KEEP;
  mboxes[k].cx = (int16_t)cx; mboxes[k].cz = (int16_t)cz; mboxes[k].seed = world_seed; mboxes[k].valid = 1;
  memcpy(mboxes[k].box, box, sizeof(mboxes[k].box));
  return mboxes[k].box;
}

static void keepMine (int cx, int cz, void *ctx) {
  (void)ctx;
  NearCol *c = near_fill;
  if (c->n >= NEAR_REFS) return;
  const int16_t *box = mineBox(cx, cz);
  if (box[2] < c->x0 || box[0] > c->x0 + 15 || box[3] < c->z0 || box[1] > c->z0 + 15) return;
  NearRef *r = &c->r[c->n ++];
  r->x0 = box[0]; r->z0 = box[1]; r->x1 = box[2]; r->z1 = box[3];
  // Support pillars reach down past the pieces (chains up: see renderAll)
  r->y0 = (int16_t)(box[4] - 24); r->y1 = box[5];
  r->mine = 1; r->a = (int16_t)cx; r->b = (int16_t)cz;
}

static void regionReach (const Region *g, NearRef *r) {
  int b[6];
  r->y0 = -64; r->y1 = 400;
  switch (g->kind) {
    case ST_VILLAGE:
      // Features reach 7 past the piece boxes; streets follow the ground
      r->x0 = g->u.v.x0 - 8; r->z0 = g->u.v.z0 - 8; r->x1 = g->u.v.x1 + 8; r->z1 = g->u.v.z1 + 8;
      return;
    case ST_PORTAL: opReach(&g->u.p, b); break;
    case ST_SHIP: b[0] = g->u.s.x0; b[1] = g->u.s.y0; b[2] = g->u.s.z0; b[3] = g->u.s.x1; b[4] = g->u.s.y1; b[5] = g->u.s.z1; break;
    default: { int32_t t[6]; otBox(&g->u.t, t); for (int i = 0; i < 6; i ++) b[i] = t[i]; b[1] = -64; break; }
  }
  r->x0 = (int16_t)b[0]; r->z0 = (int16_t)b[2]; r->x1 = (int16_t)b[3]; r->z1 = (int16_t)b[5];
  r->y0 = (int16_t)b[1]; r->y1 = (int16_t)b[4];
}

static void keepRegion (const Region *g, void *ctx) {
  (void)ctx;
  NearCol *c = near_fill;
  if (c->n >= NEAR_REFS) return;
  NearRef *r = &c->r[c->n];
  regionReach(g, r);
  if (r->x1 < c->x0 || r->x0 > c->x0 + 15 || r->z1 < c->z0 || r->z0 > c->z0 + 15) return;
  for (unsigned i = 0; i < SPREAD_COUNT; i ++) if (spreads[i].kind == g->kind) r->spread = (uint8_t)i;
  r->mine = 0; r->a = g->rx; r->b = g->rz;
  c->n ++;
}

static void forEachRegion (int x0, int z0, int x1, int z1, RegionFn fn, void *ctx);

static const NearCol *nearCol (int x, int z) {
  int32_t x0 = x & ~15, z0 = z & ~15;
  int lru = 0;
  for (int i = 0; i < NEAR_COLS; i ++) {
    NearCol *c = &near_cols[i];
    if (c->valid && c->x0 == x0 && c->z0 == z0 && c->seed == world_seed) { c->used = ++ near_clock; return c; }
    if (!c->valid || c->used < near_cols[lru].used) lru = i;
  }
  NearCol *c = &near_cols[lru];
  c->x0 = x0; c->z0 = z0; c->n = 0; c->seed = world_seed;
  near_fill = c;
  // Vanilla's generation steps: underground structures first, then the
  // surface ones (strongholds come after, in stronghold.c)
  forEachMineshaft(x0, z0, x0 + 15, z0 + 15, keepMine, 0);
  forEachRegion(x0, z0, x0 + 15, z0 + 15, keepRegion, 0);
  // A village's pieces that reach the column, so single blocks don't walk
  // all of them
  c->vref = 0xFF; c->nvp = -1;
  for (int i = 0; i < c->n; i ++) {
    if (c->r[i].mine || spreads[c->r[i].spread].kind != ST_VILLAGE) continue;
    if (c->vref != 0xFF) { c->vref = 0xFF; break; }  // two villages: list neither
    const Region *g = regionAt(&spreads[c->r[i].spread], c->r[i].a, c->r[i].b);
    int n = ovPiecesNear(villageGet(g), x0, z0, x0 + 15, z0 + 15, c->vp, NEAR_VPIECES);
    c->vref = (uint8_t)i; c->nvp = (int8_t)n;
  }
  c->valid = 1; c->used = ++ near_clock;
  return c;
}

static void dungeonPut (void *ctx, int x, int y, int z, block_t b) {
  putBlock((Target *)ctx, x, y, z, b, 0);
}

static void renderAll (Target *t, int x0, int y0, int z0, int x1, int y1, int z1) {
  RenderCtx c = { t, x0, y0, z0, x1, y1, z1, 0 };
  // Boxes here never cross a chunk column
  const NearCol *nc = nearCol(x0, z0);
  NearRef refs[NEAR_REFS];
  int n = nc->n;
  memcpy(refs, nc->r, n * sizeof(NearRef));  // (renderers may refill the cache)
  // Mineshafts (underground structures) first, then the surface ones
  MineRef mr[NEAR_REFS];
  int nm = 0;
  for (int i = 0; i < n; i ++) {
    const NearRef *r = &refs[i];
    if (!r->mine || r->x1 < x0 || r->x0 > x1 || r->z1 < z0 || r->z0 > z1 || r->y0 > y1) continue;
    // Chains hang up to 50 blocks over the pieces, but only through air:
    // where the pieces' top is under the ground everywhere in the box asked
    // about, nothing reaches above it
    int top = r->y1 + 1;
    if (y1 > top) {
      int lowest = 0x7FFF;
      for (int x = x0; x <= x1 && lowest > top; x += (x1 > x0 ? 15 : 1))
        for (int z = z0; z <= z1 && lowest > top; z += (z1 > z0 ? 15 : 1)) {
          int h = getHeightAt(x, z);
          if (h < lowest) lowest = h;
        }
      if (lowest <= top + 1 || x1 > x0) top = r->y1 + 51;
    }
    if (top < y0) continue;
    mr[nm].cx = r->a; mr[nm].cz = r->b; mr[nm].y0 = r->y0; mr[nm].y1 = (int16_t)top; nm ++;
  }
  if (nm) {
    if (t->column) mineColumn(t, x0, z0, mr, nm);
    else for (int i = 0; i < nm; i ++) renderMine(mr[i].cx, mr[i].cz, &c);
  }
  // Dungeons (a feature of the same generation step, after the mineshafts).
  // Their rooms cost about 10 ms a chunk to work out, so a single column
  // only looks below its terrain height: a room's roof (Y + 4) is solid
  // terrain over every column it covers, so nothing of it is at or above
  // getHeightAt there. (Single blocks over the ground, mobs and drops
  // all over, would otherwise churn the room cache.)
  if (!t->column || y0 < getHeightAt(x0, z0)) dungeonRender(x0, y0, z0, x1, y1, z1, dungeonPut, t);
  uint8_t vp[NEAR_VPIECES];
  int vref = nc->vref, nvp = nc->nvp;
  if (vref != 0xFF && nvp > 0) memcpy(vp, nc->vp, nvp);
  for (int i = 0; i < n; i ++) {
    const NearRef *r = &refs[i];
    if (r->mine || r->x1 < x0 || r->x0 > x1 || r->z1 < z0 || r->z0 > z1 || r->y1 < y0 || r->y0 > y1) continue;
    const Region *g = regionAt(&spreads[r->spread], r->a, r->b);
    if (i == vref && nvp >= 0) {
      if (nvp) ovRenderList(villageGet(g), vp, nvp, x0, y0, z0, x1, y1, z1, &t->t);
      continue;
    }
    renderRegion(g, &c);
  }
  int32_t tx = (x0 & ~15) + 9, tz = (z0 & ~15) + 9;
  if (tx <= x1 && tz <= z1 && tx >= x0 && tz >= z0 && treasureAt(tx, tz)) {
    int ty = treasureY(tx, tz);
    putBlock(t, tx, ty, tz, B_chest, 0);
  }
}

void applyOwStructSection (int cx, int cy, int cz) {
  Target t;
  t.t.put = owPut; t.t.height = owHeight; t.t.loc = owLoc; t.t.ctx = &t;
  t.x0 = cx; t.y0 = cy; t.z0 = cz; t.y1 = cy + 15;
  t.out = chunk_section; t.column = 0;
  renderAll(&t, cx, cy, cz, cx + 15, cy + 15, cz + 15);
}

void owStructColumn (int x, int z, int y0, int n, block_t *out) {
  Target t;
  t.t.put = owPut; t.t.height = owHeight; t.t.loc = owLoc; t.t.ctx = &t;
  t.x0 = x; t.y0 = y0; t.z0 = z; t.y1 = y0 + n - 1;
  t.out = out; t.column = 1;
  renderAll(&t, x, y0, z, x, y0 + n - 1, z);
}

/* ------------------------------------------- whole chunks and claims */

static void maxYFn (const Region *g, void *ctx) {
  int *m = (int *)ctx, top = -1;
  switch (g->kind) {
    case ST_VILLAGE: top = g->u.v.y1 + 1; break;
    case ST_PORTAL: top = g->u.p.y1 + 2; break;
    case ST_SHIP: top = g->u.s.y1; break;
    case ST_DESERT: case ST_JUNGLE: { int32_t b[6]; otBox(&g->u.t, b); top = b[4]; break; }
    default: break;
  }
  if (top > *m) *m = top;
}

int structMaxY (int32_t x0, int32_t z0) {
  int m = -1;
  forEachRegion(x0, z0, x0 + 15, z0 + 15, maxYFn, &m);
  return m;
}

typedef struct { int32_t x, z; uint8_t hit; } ClaimCtx;
static void claimFn (const Region *g, void *ctx) {
  ClaimCtx *c = (ClaimCtx *)ctx;
  if (c->hit) return;
  int b[6] = { 0 };
  switch (g->kind) {
    case ST_VILLAGE:
      if (c->x < g->u.v.x0 - 3 || c->x > g->u.v.x1 + 3 || c->z < g->u.v.z0 - 3 || c->z > g->u.v.z1 + 3) return;
      c->hit = (uint8_t)ovNearPiece(villageGet(g), c->x, c->z, 3);
      return;
    case ST_PORTAL: b[0] = g->u.p.x0; b[2] = g->u.p.z0; b[3] = g->u.p.x1; b[5] = g->u.p.z1; break;
    case ST_SHIP: b[0] = g->u.s.x0; b[2] = g->u.s.z0; b[3] = g->u.s.x1; b[5] = g->u.s.z1; break;
    case ST_DESERT: case ST_JUNGLE: { int32_t t[6]; otBox(&g->u.t, t); for (int i = 0; i < 6; i ++) b[i] = t[i]; break; }
    default: return;
  }
  if (c->x >= b[0] - 3 && c->x <= b[3] + 3 && c->z >= b[2] - 3 && c->z <= b[5] + 3) c->hit = 1;
}

uint8_t structClaims (int32_t x, int32_t z) {
  ClaimCtx c = { x, z, 0 };
  forEachRegion(x, z, x, z, claimFn, &c);
  return c.hit;
}

/* ------------------------------------------------------------- chests */

typedef struct {
  int32_t x0, z0, x1, z1, *xs, *zs;
  int16_t *ys;
  uint8_t *loot;
  int n, max;
} ChestList;

static void addChest (ChestList *l, int32_t x, int32_t y, int32_t z, uint8_t loot) {
  if (x < l->x0 || x > l->x1 || z < l->z0 || z > l->z1 || l->n >= l->max) return;
  l->xs[l->n] = x; l->ys[l->n] = (int16_t)y; l->zs[l->n] = z;
  if (l->loot) l->loot[l->n] = loot;
  l->n ++;
}

// Loot kinds (beyond OD_LOOT_*)
#define LK_DESERT 100
#define LK_JUNGLE 101
#define LK_DISPENSER 102
#define LK_TREASURE 103
#define LK_SH_CORRIDOR 104
#define LK_SH_CROSSING 105
#define LK_SH_LIBRARY 106
#define LK_DUNGEON 107

static void chestFn (const Region *g, void *ctx) {
  ChestList *l = (ChestList *)ctx;
  int xs[16], ys[16], zs[16];
  uint8_t lt[16];
  switch (g->kind) {
    case ST_VILLAGE: {
      if (g->u.v.x1 < l->x0 || g->u.v.x0 > l->x1 || g->u.v.z1 < l->z0 || g->u.v.z0 > l->z1) return;
      int n = ovChests(villageGet(g), l->x0, l->z0, l->x1, l->z1, xs, ys, zs, lt, 16);
      for (int i = 0; i < n; i ++) addChest(l, xs[i], ys[i], zs[i], lt[i]);
      break;
    }
    case ST_PORTAL: {
      int n = opChests(&g->u.p, xs, ys, zs, 4);
      for (int i = 0; i < n; i ++) addChest(l, xs[i], ys[i], zs[i], OD_LOOT_RUINED_PORTAL);
      break;
    }
    case ST_SHIP: {
      int n = osChests(&g->u.s, xs, ys, zs, lt, 4);
      for (int i = 0; i < n; i ++) addChest(l, xs[i], ys[i], zs[i], lt[i]);
      break;
    }
    case ST_DESERT: case ST_JUNGLE: {
      int32_t c[8][4];
      int n = otChests(&g->u.t, c, 8);
      for (int i = 0; i < n; i ++) {
        uint8_t k = c[i][3] == OT_LOOT_DESERT ? LK_DESERT : c[i][3] == OT_LOOT_JUNGLE ? LK_JUNGLE : LK_DISPENSER;
        addChest(l, c[i][0], c[i][1], c[i][2], k);
      }
      break;
    }
    default: break;
  }
}

static int chestList (int32_t x0, int32_t z0, int32_t x1, int32_t z1, ChestList *l) {
  forEachRegion(x0, z0, x1, z1, chestFn, l);
  int32_t tx = (x0 & ~15) + 9, tz = (z0 & ~15) + 9;
  if (treasureAt(tx, tz)) addChest(l, tx, treasureY(tx, tz), tz, LK_TREASURE);
  {
    int32_t dx[4], dz[4];
    int16_t dy[4];
    int n = dungeonChests(x0, z0, x1, z1, dx, dy, dz, 4);
    for (int i = 0; i < n; i ++) addChest(l, dx[i], dy[i], dz[i], LK_DUNGEON);
  }
  int32_t sc[8][3];
  uint8_t sl[8];
  int n = strongholdChests(x0 & ~15, z0 & ~15, sc, sl, 8);
  for (int i = 0; i < n; i ++) addChest(l, sc[i][0], sc[i][1], sc[i][2], (uint8_t)(LK_SH_CORRIDOR + sl[i] - 1));
  return l->n;
}

int structChests (int32_t x0, int32_t z0, int32_t *xs, int16_t *ys, int32_t *zs, int max) {
  if (current_dimension == DIM_the_end) return 0;
  if (current_dimension == DIM_the_nether) {
    // Bastion chests (worldgen_nether.c)
    int bx[8], by[8], bz[8];
    int n = getNetherChests(x0, z0, bx, by, bz, max < 8 ? max : 8);
    for (int i = 0; i < n; i ++) { xs[i] = bx[i]; ys[i] = (int16_t)by[i]; zs[i] = bz[i]; }
    return n;
  }
  ChestList l = { x0, z0, x0 + 15, z0 + 15, xs, zs, ys, 0, 0, max };
  return chestList(x0, z0, x0 + 15, z0 + 15, &l);
}

/* --------------------------------------------------------------- loot */

typedef struct {
  uint16_t item;
  uint8_t min, max, weight;
} LootEntry;

typedef struct {
  const LootEntry *e;
  uint8_t n, rmin, rmax;
} LootPool;

#define LOOT(t) t, (int)(sizeof(t) / sizeof(t[0]))

// Vanilla's tables for the chests the owner didn't tune (struct-tools/ow_loot.py)
#include "ow_loot.inc"


// Fallback for a village chest of no known kind (plain houses)
static const LootEntry loot_house[] = {
  { I_gold_nugget, 1, 3, 1 }, { I_dandelion, 1, 1, 2 }, { I_poppy, 1, 1, 1 }, { I_potato, 1, 7, 10 },
  { I_bread, 1, 4, 10 }, { I_apple, 1, 5, 10 }, { I_book, 1, 1, 1 }, { I_feather, 1, 1, 1 },
  { I_emerald, 1, 4, 2 }, { I_oak_sapling, 1, 2, 5 }
};

static uint32_t lootNext (uint32_t *s) {
  uint32_t x = *s;
  x ^= x << 13; x ^= x >> 17; x ^= x << 5;
  return *s = x;
}

/*
 * Loot boost (the owner's choice, not vanilla): every generated chest rolls
 * each pool LOOT_BOOST times as often and gets LOOT_BOOST times each stack
 * (capped at the item's stack size), on top of the vanilla tables. A chest
 * never holds more than its 27 slots: a stack that finds no room joins a
 * stack of the same item that has some, else it's left out. 1 = vanilla.
 */
#ifndef LOOT_BOOST
  #define LOOT_BOOST 2
#endif
// Rolls per pool, times vanilla's (stacks still get LOOT_BOOST), and how
// hard each roll tries for an item the pool hasn't given yet
#ifndef LOOT_ROLLS
  #define LOOT_ROLLS 3
#endif
#define LOOT_VARIETY_TRIES 6
// Bastion and fortress chests also get a bow LOOT_BOW_CHANCE times in 100,
// 8-24 arrows and 4-12 spectral arrows, on top of their loot (owner's
// choice; 0 = vanilla)
#ifndef LOOT_NETHER_BOWS
  #define LOOT_NETHER_BOWS 1
#endif
#define LOOT_BOW_CHANCE 96

// Adds count of item to stacks of it with room (from slot 0); returns what's left
static int topUp (uint8_t *slots, uint16_t item, int count) {
  int max = getItemStackSize(item);
  for (int k = 0; k < 27 && count > 0; k ++) {
    uint16_t have;
    memcpy(&have, slots + k * 3, 2);
    if (have != item || slots[k * 3 + 2] >= max) continue;
    int add = max - slots[k * 3 + 2];
    if (add > count) add = count;
    slots[k * 3 + 2] += (uint8_t)add;
    count -= add;
  }
  return count;
}

static void putStack (uint8_t *slots, uint32_t *rng, uint16_t item, int count) {
  if (!item || count <= 0) return;
  // Boosted chests roll twice as much: stackable items join a stack of
  // the same item first, so the chest keeps room for the rest
  #if LOOT_BOOST > 1
  count = topUp(slots, item, count);
  if (count <= 0) return;
  #endif
  // A random empty slot, like vanilla spreads chest loot
  int start = (int)(lootNext(rng) % 27);
  for (int i = 0; i < 27; i ++) {
    int k = (start + i) % 27;
    uint16_t have;
    memcpy(&have, slots + k * 3, 2);
    if (have) continue;
    memcpy(slots + k * 3, &item, 2);
    slots[k * 3 + 2] = (uint8_t)count;
    return;
  }
  // All 27 taken: top up stacks of the same item, the rest is left out
  topUp(slots, item, count);
}

static void rollLoot (uint8_t *slots, uint32_t *rng, const LootEntry *t, int n, int rmin, int rmax) {
  int total = 0;
  for (int i = 0; i < n; i ++) total += t[i].weight;
  int rolls = rmin + (int)(lootNext(rng) % (uint32_t)(rmax - rmin + 1));
  rolls *= LOOT_ROLLS;
  // Variety (owner's choice): a roll that lands on an item this pool
  // already gave re-rolls up to LOOT_VARIETY_TRIES times, so a boosted
  // chest shows many different items instead of more of the same
  uint32_t given = 0;
  for (int r = 0; r < rolls; r ++) {
    int i = 0;
    for (int tries = 0; tries < LOOT_VARIETY_TRIES; tries ++) {
      int pick = (int)(lootNext(rng) % (uint32_t)total);
      i = 0;
      while (pick >= t[i].weight) { pick -= t[i].weight; i ++; }
      if (i >= 32 || !(given & (1u << i))) break;
    }
    if (i < 32 && t[i].item) given |= 1u << i;
    int count = t[i].min + (int)(lootNext(rng) % (uint32_t)(t[i].max - t[i].min + 1));
    if (t[i].item) {
      count *= LOOT_BOOST;
      int max = getItemStackSize(t[i].item);
      if (count > max) count = max;
    }
    putStack(slots, rng, t[i].item, count);
  }
}

static void rollPools (uint8_t *slots, uint32_t *rng, const LootPool *p, int n) {
  for (int i = 0; i < n; i ++) rollLoot(slots, rng, p[i].e, p[i].n, p[i].rmin, p[i].rmax);
}
#define POOLS(t) t, (int)(sizeof(t) / sizeof(t[0]))

// Bastions and fortresses: vanilla's chests/bastion_* and nether_bridge
// tables (ow_loot.inc), enchanted entries as the bare item
static void rollBastion (uint8_t *slots, uint32_t *rng, int loot) {
  #if LOOT_NETHER_BOWS
  // The owner's extra: a bow, arrows and spectral arrows (see LOOT_BOOST),
  // first, so a full chest can't crowd them out
  if (lootNext(rng) % 100 < LOOT_BOW_CHANCE) putStack(slots, rng, I_bow, 1);
  putStack(slots, rng, I_arrow, 8 + (int)(lootNext(rng) % 17));
  putStack(slots, rng, I_spectral_arrow, 4 + (int)(lootNext(rng) % 9));
  #endif
  switch (loot) {
    case NETHER_LOOT_FORTRESS: rollPools(slots, rng, POOLS(lt_nether_bridge)); break;
    case NETHER_LOOT_BRIDGE: rollPools(slots, rng, POOLS(lt_bastion_bridge)); break;
    case NETHER_LOOT_HOGLIN: rollPools(slots, rng, POOLS(lt_bastion_hoglin_stable)); break;
    case NETHER_LOOT_TREASURE: rollPools(slots, rng, POOLS(lt_bastion_treasure)); break;
    default: rollPools(slots, rng, POOLS(lt_bastion_other)); break;
  }
}

static void rollChest (uint8_t *slots, uint32_t *rng, int kind) {
  switch (kind) {
    case OD_LOOT_RUINED_PORTAL: rollPools(slots, rng, POOLS(lt_ruined_portal)); break;
    case LK_DESERT: rollPools(slots, rng, POOLS(lt_desert_pyramid)); break;
    case LK_JUNGLE: rollPools(slots, rng, POOLS(lt_jungle_temple)); break;
    case LK_DISPENSER: rollPools(slots, rng, POOLS(lt_jungle_temple_dispenser)); break;
    case OD_LOOT_SHIPWRECK_SUPPLY: rollPools(slots, rng, POOLS(lt_shipwreck_supply)); break;
    case OD_LOOT_SHIPWRECK_TREASURE: rollPools(slots, rng, POOLS(lt_shipwreck_treasure)); break;
    case OD_LOOT_SHIPWRECK_MAP: rollPools(slots, rng, POOLS(lt_shipwreck_map)); break;
    case LK_TREASURE: rollPools(slots, rng, POOLS(lt_buried_treasure)); break;
    case LK_DUNGEON: rollPools(slots, rng, POOLS(lt_simple_dungeon)); break;
    case LK_SH_CORRIDOR: rollPools(slots, rng, POOLS(lt_stronghold_corridor)); break;
    case LK_SH_CROSSING: rollPools(slots, rng, POOLS(lt_stronghold_crossing)); break;
    case LK_SH_LIBRARY: rollPools(slots, rng, POOLS(lt_stronghold_library)); break;
    case OD_LOOT_VILLAGE_WEAPONSMITH: rollPools(slots, rng, POOLS(lt_weaponsmith)); break;
    case OD_LOOT_VILLAGE_TOOLSMITH: rollPools(slots, rng, POOLS(lt_toolsmith)); break;
    case OD_LOOT_VILLAGE_ARMORER: rollPools(slots, rng, POOLS(lt_armorer)); break;
    case OD_LOOT_VILLAGE_PLAINS_HOUSE: rollPools(slots, rng, POOLS(lt_plains_house)); break;
    case OD_LOOT_VILLAGE_DESERT_HOUSE: rollPools(slots, rng, POOLS(lt_desert_house)); break;
    case OD_LOOT_VILLAGE_SAVANNA_HOUSE: rollPools(slots, rng, POOLS(lt_savanna_house)); break;
    case OD_LOOT_VILLAGE_SNOWY_HOUSE: rollPools(slots, rng, POOLS(lt_snowy_house)); break;
    case OD_LOOT_VILLAGE_TAIGA_HOUSE: rollPools(slots, rng, POOLS(lt_taiga_house)); break;
    case OD_LOOT_VILLAGE_CARTOGRAPHER: rollPools(slots, rng, POOLS(lt_cartographer)); break;
    case OD_LOOT_VILLAGE_TANNERY: rollPools(slots, rng, POOLS(lt_tannery)); break;
    case OD_LOOT_VILLAGE_TEMPLE: rollPools(slots, rng, POOLS(lt_temple)); break;
    case OD_LOOT_VILLAGE_MASON: rollPools(slots, rng, POOLS(lt_mason)); break;
    case OD_LOOT_VILLAGE_FISHER: rollPools(slots, rng, POOLS(lt_fisher)); break;
    case OD_LOOT_VILLAGE_BUTCHER: rollPools(slots, rng, POOLS(lt_butcher)); break;
    case OD_LOOT_VILLAGE_FLETCHER: rollPools(slots, rng, POOLS(lt_fletcher)); break;
    case OD_LOOT_VILLAGE_SHEPHERD: rollPools(slots, rng, POOLS(lt_shepherd)); break;
    default: rollLoot(slots, rng, LOOT(loot_house), 3, 8); break;
  }
}

uint8_t structChestLoot (int32_t x, int32_t y, int32_t z, uint8_t *slots) {
  if (current_dimension == DIM_the_end) return 0;
  if (current_dimension == DIM_the_nether) {
    int loot = getNetherChestLoot(x, y, z);
    if (!loot || getNetherTerrainAt(x, y, z) != B_chest) return 0;
    memset(slots, 0, 27 * 3);
    uint32_t rng = hash3i(x, y, z, world_seed ^ 0xBA5710u) | 1;
    rollBastion(slots, &rng, loot);
    return 1;
  }
  int32_t xs[16], zs[16];
  int16_t ys[16];
  uint8_t lt[16];
  ChestList l = { x, z, x, z, xs, zs, ys, lt, 0, 16 };
  int n = chestList(x, z, x, z, &l);
  for (int i = 0; i < n; i ++) {
    if (ys[i] != y) continue;
    if (getTerrainBlock(x, y, z) != B_chest) return 0;
    memset(slots, 0, 27 * 3);
    uint32_t rng = hash3i(x, y, z, world_seed ^ 0x100FA5u) | 1;
    rollChest(slots, &rng, lt[i]);
    return 1;
  }
  return 0;
}

uint8_t villageNear (int32_t x, int32_t z, int32_t *ax, int *ay, int32_t *az) {
  const Spread *sp = &spreads[0];
  int size = sp->spacing * 16;
  const Region *g = regionAt(sp, fdiv(x, size), fdiv(z, size));
  if (!g->valid) return 0;
  *ax = g->u.v.mx; *ay = g->u.v.my - 1; *az = g->u.v.mz;
  return 1;
}

// First vd_sites entry of template tpl, or -1
static int firstSite (uint16_t tpl) {
  int lo = 0, hi = VD_NSITES;
  while (lo < hi) {
    int mid = (lo + hi) / 2;
    if (vd_sites[mid].tpl < tpl) lo = mid + 1; else hi = mid;
  }
  return lo < VD_NSITES && vd_sites[lo].tpl == tpl ? lo : -1;
}

static void rotOffset (int rot, int x, int z, int *ox, int *oz) {
  switch (rot & 3) {
    case 0: *ox = x; *oz = z; break;
    case 1: *ox = -z; *oz = x; break;
    case 2: *ox = -x; *oz = -z; break;
    default: *ox = z; *oz = -x; break;
  }
}

// Job site k (counting over the pieces in list) of the village: its
// position and profession. Returns 0 past the last one.
static int siteAt (const OVillage *v, const uint8_t *list, int n, int k, int *x, int *y, int *z, uint8_t *prof) {
  for (int j = 0; j < n; j ++) {
    const OVPiece *p = &v->p[list[j]];
    uint16_t tpl = od_elems[p->elem].tpl;
    for (int s = firstSite(tpl); s >= 0 && s < VD_NSITES && vd_sites[s].tpl == tpl; s ++) {
      if (k -- > 0) continue;
      int dx, dz;
      rotOffset(p->rot, vd_sites[s].x, vd_sites[s].z, &dx, &dz);
      *x = p->x + dx; *y = p->y + vd_sites[s].y; *z = p->z + dz;
      *prof = vd_sites[s].prof;
      return 1;
    }
  }
  return 0;
}

int villageVillagers (int32_t x, int32_t z, VillagerSpot *out, int max, uint8_t *biome, int32_t *ax, int32_t *az) {
  const Spread *sp = &spreads[0];
  int size = sp->spacing * 16;
  const Region *g = regionAt(sp, fdiv(x, size), fdiv(z, size));
  if (!g->valid) return 0;
  *ax = g->u.v.mx; *az = g->u.v.mz;
  const OVillage *v = villageGet(g);
  if (!v->n) return 0;
  *biome = v->biome;

  // The pieces holding job sites, and the villagers' pieces in order
  uint8_t list[48];
  int nl = 0, n = 0;
  for (int i = 0; i < v->n; i ++) {
    const OVPiece *p = &v->p[i];
    const ODElem *e = &od_elems[p->elem];
    if ((e->kind & 3) != OD_EK_LEGACY) continue;
    if (firstSite(e->tpl) >= 0 && nl < (int)sizeof(list)) list[nl ++] = (uint8_t)i;
    for (int s = 0; s < VD_NSPAWNS && n < max; s ++) {
      if (vd_spawns[s].tpl != e->tpl) continue;
      int dx, dz;
      rotOffset(p->rot, vd_spawns[s].x, vd_spawns[s].z, &dx, &dz);
      out[n].x = p->x + dx; out[n].z = p->z + dz;
      int fy = p->y + vd_spawns[s].y;
      out[n].y = fy < 1 ? 1 : fy > 254 ? 254 : fy;
      out[n].prof = vd_spawns[s].kind == VK_BABY ? VP_BABY : vd_spawns[s].kind == VK_NITWIT ? VP_NITWIT : VP_NONE;
      n ++;
    }
  }

  // Unemployed adults take the nearest free job site within 48 blocks, in
  // piece order (vanilla: AcquirePoi, closest first). A job site a player
  // changed (broke, replaced) doesn't count.
  uint64_t claimed = 0;
  for (int i = 0; i < n; i ++) {
    if (out[i].prof != VP_NONE) continue;
    int best = -1, best_d = 48 * 48 + 1;
    uint8_t best_prof = VP_NONE;
    int sx, sy, sz; uint8_t prof;
    for (int k = 0; k < 64 && siteAt(v, list, nl, k, &sx, &sy, &sz, &prof); k ++) {
      if (claimed & (1ULL << k)) continue;
      int dx = sx - out[i].x, dy = sy - out[i].y, dz = sz - out[i].z;
      int d = dx * dx + dy * dy + dz * dz;
      if (d >= best_d) continue;
      if (sy < 0 || sy > 255 || getBlockChange(sx, sy, sz) != B_NONE) continue;
      best = k; best_d = d; best_prof = prof;
    }
    if (best < 0) continue;
    claimed |= 1ULL << best;
    out[i].prof = best_prof;
  }
  return n;
}

/* ------------------------------------------------------------ /locate */

uint8_t structKindByName (const char *name, int len) {
  static const struct { const char *name; uint8_t kind; } names[] = {
    { "village_plains", ST_VILLAGE }, { "village_desert", ST_VILLAGE }, { "village_savanna", ST_VILLAGE },
    { "village_taiga", ST_VILLAGE }, { "village_snowy", ST_VILLAGE }, { "village", ST_VILLAGE },
    { "desert_pyramid", ST_DESERT }, { "jungle_pyramid", ST_JUNGLE }, { "ruined_portal", ST_PORTAL },
    { "shipwreck", ST_SHIP }, { "shipwreck_beached", ST_SHIP }, { "buried_treasure", ST_TREASURE },
    { "mineshaft", ST_MINESHAFT }
  };
  if (len >= 10 && !strncmp(name, "minecraft:", 10)) { name += 10; len -= 10; }
  for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i ++) {
    int n = (int)strlen(names[i].name);
    if (n == len && !strncmp(name, names[i].name, n)) return names[i].kind;
  }
  // "ruined_portal_desert" and the like
  if (len > 13 && !strncmp(name, "ruined_portal", 13)) return ST_PORTAL;
  return ST_NONE;
}

// Where /locate points for a region's structure
static void regionAnchor (const Region *g, int32_t *x, int32_t *y, int32_t *z) {
  switch (g->kind) {
    case ST_VILLAGE: *x = g->u.v.mx; *y = g->u.v.my; *z = g->u.v.mz; break;
    case ST_PORTAL: *x = (g->u.p.x0 + g->u.p.x1) / 2; *y = g->u.p.y0; *z = (g->u.p.z0 + g->u.p.z1) / 2; break;
    case ST_SHIP: *x = (g->u.s.x0 + g->u.s.x1) / 2; *y = g->u.s.y0; *z = (g->u.s.z0 + g->u.s.z1) / 2; break;
    default: { int32_t b[6]; otBox(&g->u.t, b); *x = (b[0] + b[3]) / 2; *y = b[1]; *z = (b[2] + b[5]) / 2; break; }
  }
}

uint8_t findNearestStructure (uint8_t kind, int32_t x, int32_t z, int32_t *ox, int32_t *oy, int32_t *oz) {
  int64_t best = -1;
  if (kind == ST_TREASURE || kind == ST_MINESHAFT) {
    // Per chunk: look at every chunk out to 64 chunks away
    int32_t cx = x >> 4, cz = z >> 4;
    int64_t seed = owSeed();
    for (int r = 0; r <= 64 && best < 0; r ++) {
      for (int i = -r; i <= r; i ++) {
        for (int j = -r; j <= r; j ++) {
          if (i != -r && i != r && j != -r && j != r) continue;
          int32_t tx, tz, ty;
          if (kind == ST_TREASURE) {
            tx = (cx + i) * 16 + 9; tz = (cz + j) * 16 + 9;
            if (!treasureAt(tx, tz)) continue;
            ty = treasureY(tx, tz);
          } else {
            if (!omIsStart(seed, cx + i, cz + j)) continue;
            tx = (cx + i) * 16 + 8; tz = (cz + j) * 16 + 8; ty = 40;
          }
          int64_t d = (int64_t)(tx - x) * (tx - x) + (int64_t)(tz - z) * (tz - z);
          if (best >= 0 && d >= best) continue;
          best = d; *ox = tx; *oz = tz; *oy = ty;
        }
      }
    }
    return best >= 0;
  }
  for (unsigned i = 0; i < SPREAD_COUNT; i ++) {
    const Spread *sp = &spreads[i];
    if (sp->kind != kind) continue;
    int32_t size = sp->spacing * 16;
    int32_t rx = fdiv(x, size), rz = fdiv(z, size);
    // Rings of regions, until one ring past the first find
    for (int r = 0; r <= 12; r ++) {
      for (int a = -r; a <= r; a ++) {
        for (int b = -r; b <= r; b ++) {
          if (a != -r && a != r && b != -r && b != r) continue;
          const Region *g = regionAt(sp, rx + a, rz + b);
          if (!g->valid) continue;
          int32_t gx, gy, gz;
          regionAnchor(g, &gx, &gy, &gz);
          int64_t d = (int64_t)(gx - x) * (gx - x) + (int64_t)(gz - z) * (gz - z);
          if (best >= 0 && d >= best) continue;
          best = d; *ox = gx; *oy = gy; *oz = gz;
        }
      }
      if (best >= 0 && (int64_t)(r - 1) * size * (r - 1) * size > best) break;
    }
  }
  return best >= 0;
}

/* ------------------------------------------------------ furnace loot */

/*
 * Village furnaces, smokers and blast furnaces (the owner's choice: vanilla
 * leaves them empty). Like natural chests they cost nothing until opened:
 * the first open rolls this from the seed and the position, and from then
 * on vanilla.c's furnace slot holds the items (and a block change entry
 * marks the furnace as opened, so it never refills). LOOT_BOOST doubles
 * every count (capped at 64). One in 10 has nothing in the output, but
 * always fuel then; one in 3 has something still smelting.
 */
static int boosted (int n) { n *= LOOT_BOOST; return n > 64 ? 64 : n; }

uint8_t structFurnaceLoot (int32_t x, int32_t y, int32_t z, block_t terrain, uint16_t *item, uint8_t *count) {
  if (current_dimension != DIM_overworld) return 0;
  uint8_t kind; // 0 furnace, 1 smoker, 2 blast furnace
  switch (terrain) {
    case B_furnace: case B_furnace_s: case B_furnace_w: case B_furnace_e: kind = 0; break;
    case B_smoker: case B_smoker_s: case B_smoker_w: case B_smoker_e: kind = 1; break;
    case B_blast_furnace: case B_blast_furnace_s: case B_blast_furnace_w: case B_blast_furnace_e: kind = 2; break;
    default: return 0;
  }
  uint32_t rng = hash3i(x, y, z, world_seed ^ 0xF00A5Eu) | 1;
  #define FR(n) (lootNext(&rng) % (uint32_t)(n))
  static const uint16_t cooked[5] = { I_cooked_beef, I_cooked_porkchop, I_cooked_mutton, I_cooked_chicken, I_cooked_salmon };
  static const uint16_t raw[5] = { I_beef, I_porkchop, I_mutton, I_chicken, I_salmon };
  for (int i = 0; i < 3; i ++) { item[i] = 0; count[i] = 0; }
  // Output (slot 2): what it made last
  if (FR(10) != 0) {
    uint32_t r = FR(10);
    if (kind == 1) {
      // Smokers: cooked meat or fish, or bread
      if (r < 8) { item[2] = cooked[FR(5)]; count[2] = boosted(3 + FR(6)); }
      else { item[2] = I_bread; count[2] = boosted(3 + FR(6)); }
    } else if (kind == 2 || r < 4) {
      // Blast furnaces: ingots; furnaces too, 4 times in 10
      if (FR(4) != 0) { item[2] = I_iron_ingot; count[2] = boosted(3 + FR(7)); }
      else { item[2] = I_gold_ingot; count[2] = boosted(2 + FR(4)); }
    } else if (r < 6) { item[2] = I_glass; count[2] = boosted(4 + FR(9)); }
    else if (r < 8) { item[2] = I_stone; count[2] = boosted(6 + FR(11)); }
    else { item[2] = cooked[FR(5)]; count[2] = boosted(2 + FR(5)); }
  }
  // Fuel (slot 1): coal or charcoal, 9 times in 10 (always when the output is empty)
  if (!count[2] || FR(10) != 0) {
    item[1] = FR(2) ? I_coal : I_charcoal;
    count[1] = boosted(3 + FR(8));
  }
  // Input (slot 0), one in 3: more of what it was making (raw ore, sand,
  // cobblestone, raw meat), which smelts once someone has it open
  if (FR(3) == 0) {
    uint16_t in = 0;
    switch (item[2]) {
      case I_iron_ingot: in = I_raw_iron; break;
      case I_gold_ingot: in = I_raw_gold; break;
      case I_glass: in = I_sand; break;
      case I_stone: in = I_cobblestone; break;
      default:
        for (int k = 0; k < 5; k ++) if (item[2] == cooked[k]) in = raw[k];
        break;
    }
    if (in) { item[0] = in; count[0] = boosted(1 + FR(4)); }
  }
  #undef FR
  return 1;
}
