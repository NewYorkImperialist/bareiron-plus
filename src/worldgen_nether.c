/*
 * Procedural Nether terrain for bareiron+.
 *
 * Like the overworld generator, everything here is a pure function of the
 * world seed and the block position, so any chunk can be generated in any
 * order and nothing has to be stored.
 *
 * Terrain shape: a coarse 3D density lattice (one value every 4 x 8 x 4
 * blocks, the same cell size vanilla uses for the Nether) is filled with
 * four octaves of value noise plus a height bias that makes the bottom
 * and top solid. Blocks interpolate the lattice trilinearly; positive
 * density is solid. Open space at y <= 31 is lava. All math is integer.
 *
 * Biomes use vanilla's multi-noise idea (two smooth 2D noises, nearest of
 * five points), at 4x4 block resolution. Each biome has its own surface
 * blocks and features; see solidBlock, openBlock and computeCell.
 *
 * For each block column, the solidity of the 32 blocks around the current
 * position is kept in one 32-bit mask. Surface rules and small features
 * only look up to 8 blocks up or down in that mask, so a block depends on
 * nothing outside its own column, except for:
 *  - "cell features" (huge fungi, basalt pillars, fossils, glowstone),
 *    at most one per 8x8 cell and never crossing the cell's edge;
 *  - fortresses and bastions, placed one per grid region.
 * That keeps getNetherTerrainAt and buildNetherChunkSection identical.
 */

#include <stdint.h>
#include <string.h>

#include "globals.h"
#include "registries.h"
#include "procedures.h"
#include "worldgen.h"
#include "worldgen_nether.h"

#define LAVA_Y NETHER_LAVA_LEVEL

#if NETHER_FORTRESS_SPACING % 16 || NETHER_FORTRESS_SPACING < 256
  #error "NETHER_FORTRESS_SPACING must be a multiple of 16, at least 256"
#endif
#if NETHER_BASTION_SPACING % 16 || NETHER_BASTION_SPACING < 256
  #error "NETHER_BASTION_SPACING must be a multiple of 16, at least 256"
#endif

/* ------------------------------------------------------------ hashing */

// Seed for everything in this file, derived from world_seed. Refreshed at
// every public entry point, so a changed world seed takes effect at once.
static uint32_t nseed;

static inline uint32_t nmix (uint32_t h) {
  h ^= h >> 16; h *= 0x7FEB352Du;
  h ^= h >> 15; h *= 0x846CA68Bu;
  h ^= h >> 16;
  return h;
}

static inline void refreshSeed (void) {
  nseed = nmix(world_seed ^ 0x4E455448u);
}

// A distinct salt per use, so different features don't correlate
#define SALT(n) (nseed + (uint32_t)(n) * 0x9E3779B9u)

static inline uint32_t nhash3 (int x, int y, int z, uint32_t salt) {
  return nmix(salt + (uint32_t)x * 0x8DA6B343u + (uint32_t)y * 0xD8163841u + (uint32_t)z * 0xCB1AB31Fu);
}
static inline uint32_t nhash2 (int x, int z, uint32_t salt) {
  return nmix(salt + (uint32_t)x * 0x8DA6B343u + (uint32_t)z * 0xCB1AB31Fu);
}

// Floor division for any sign of a (b > 0)
static inline int fdiv (int a, int b) {
  int q = a / b;
  return (a % b < 0) ? q - 1 : q;
}

/* -------------------------------------------------------------- noise */

// Smoothstep on [0, 256] and integer lerp with a weight in [0, 256]
static inline int nfade (int t) { return (t * t * (768 - 2 * t)) >> 16; }
static inline int nlerp (int a, int b, int w) { return a + (((b - a) * w) >> 8); }
// Top byte of a hash as a signed value in [-128, 127]
static inline int nbyte (uint32_t h) { return (int)(int8_t)(h >> 24); }

// 2D value noise with cells of 2^s units, result in [-128, 127]
static int vnoise2 (int i, int k, int s, uint32_t salt) {
  int m = (1 << s) - 1, gx = i >> s, gz = k >> s;
  int wx = nfade(((i & m) << 8) >> s), wz = nfade(((k & m) << 8) >> s);
  int a = nbyte(nhash2(gx, gz, salt)), b = nbyte(nhash2(gx + 1, gz, salt));
  int c = nbyte(nhash2(gx, gz + 1, salt)), d = nbyte(nhash2(gx + 1, gz + 1, salt));
  return nlerp(nlerp(a, b, wx), nlerp(c, d, wx), wz);
}

// 3D value noise with cells of 2^sxz x 2^sy x 2^sxz units
static int vnoise3 (int i, int j, int k, int sxz, int sy, uint32_t salt) {
  int m = (1 << sxz) - 1, gx = i >> sxz, gz = k >> sxz, gy = j >> sy;
  int wx = nfade(((i & m) << 8) >> sxz), wz = nfade(((k & m) << 8) >> sxz);
  int lo = nlerp(
    nlerp(nbyte(nhash3(gx, gy, gz, salt)), nbyte(nhash3(gx + 1, gy, gz, salt)), wx),
    nlerp(nbyte(nhash3(gx, gy, gz + 1, salt)), nbyte(nhash3(gx + 1, gy, gz + 1, salt)), wx),
    wz
  );
  int fy = j & ((1 << sy) - 1);
  if (fy == 0) return lo;
  int hi = nlerp(
    nlerp(nbyte(nhash3(gx, gy + 1, gz, salt)), nbyte(nhash3(gx + 1, gy + 1, gz, salt)), wx),
    nlerp(nbyte(nhash3(gx, gy + 1, gz + 1, salt)), nbyte(nhash3(gx + 1, gy + 1, gz + 1, salt)), wx),
    wz
  );
  return nlerp(lo, hi, nfade((fy << 8) >> sy));
}

/* ------------------------------------------------------------ density */

// Density added per lattice level (y = 8 * index): solid near the bedrock
// floor and roof, a little open in between. Low enough at y 24..32 that
// open space often dips below the lava sea level, making lava oceans.
static const int16_t nbias[17] = {
  2400, 1300, 500, 100, -100, -160, -160, -150, -150,
  -150, -150, -120, -50, 120, 480, 1100, 2400
};

// Density at lattice point (4i, 8j, 4k); positive is solid. Octaves, with
// cell sizes in blocks (x * y * z):
//   64 * 32 * 64  big caverns and lava oceans
//   32 * 16 * 32  shelves and overhangs
//   16 * 32 * 16  pillars and walls (stretched vertically)
//    8 *  8 *  8  roughness
// Each octave's grid is offset by the seed so their corners don't line up.
static int latticeDensity (int i, int j, int k) {
  if (j <= 0 || j >= 16) return 4000;
  uint32_t s = nseed;
  int d = nbias[j];
  d += vnoise3(i + (s & 15), j + ((s >> 4) & 3), k + ((s >> 6) & 15), 4, 2, SALT(1)) * 11;
  d += vnoise3(i + ((s >> 10) & 7), j + ((s >> 13) & 1), k + ((s >> 14) & 7), 3, 1, SALT(2)) * 5;
  d += vnoise3(i, j + ((s >> 17) & 3), k, 2, 2, SALT(3)) * 3;
  d += vnoise3(i, j, k, 1, 0, SALT(4)) * 2;
  return d;
}

// Bilinear mix of four lattice values for column offset (fx, fz) in [0, 3],
// scaled by 16. Shared by every path, so results are bit-identical.
static inline int mixColumn (int a, int b, int c, int d, int fx, int fz) {
  return (a * (4 - fx) + b * fx) * (4 - fz) + (c * (4 - fx) + d * fx) * fz;
}

// Density of block column (x, z) at lattice level j, scaled by 16
static int columnLevel (int x, int z, int j) {
  int i = x >> 2, k = z >> 2, fx = x & 3, fz = z & 3;
  int a = latticeDensity(i, j, k), b = 0, c = 0, d = 0;
  if (fx) b = latticeDensity(i + 1, j, k);
  if (fz) {
    c = latticeDensity(i, j, k + 1);
    if (fx) d = latticeDensity(i + 1, j, k + 1);
  }
  return mixColumn(a, b, c, d, fx, fz);
}

// Solidity of 32 blocks from five consecutive column levels, bit t = block
// (8 * first_level + t). Interpolates linearly between levels.
static uint32_t maskFromLevels (const int *lv) {
  uint32_t m = 0;
  for (int c = 0; c < 4; c ++) {
    int a = lv[c], b = lv[c + 1];
    if (a > 0 && b > 0) { m |= 0xFFu << (c * 8); continue; }
    if (a <= 0 && b <= 0) continue;
    for (int t = 0; t < 8; t ++) {
      if (a * (8 - t) + b * t > 0) m |= 1u << (c * 8 + t);
    }
  }
  return m;
}

// Mask of the 32 blocks from ybase (a multiple of 8) up, for one column
static uint32_t columnMask (int x, int z, int ybase) {
  int lv[5], j0 = ybase >> 3;
  for (int t = 0; t < 5; t ++) lv[t] = columnLevel(x, z, j0 + t);
  return maskFromLevels(lv);
}

// Walks a single column up or down, one block at a time, evaluating the
// same interpolation as the masks. Used to find floors for features.
typedef struct { int x, z, j, lo, hi; } NColWalk;

static void walkInit (NColWalk *w, int x, int z) {
  w->x = x; w->z = z; w->j = -1000;
}

static int walkSolid (NColWalk *w, int y) {
  int j = y >> 3;
  if (j != w->j) {
    if (j == w->j - 1) { w->hi = w->lo; w->lo = columnLevel(w->x, w->z, j); }
    else if (j == w->j + 1) { w->lo = w->hi; w->hi = columnLevel(w->x, w->z, j + 1); }
    else { w->lo = columnLevel(w->x, w->z, j); w->hi = columnLevel(w->x, w->z, j + 1); }
    w->j = j;
  }
  int t = y & 7;
  return w->lo * (8 - t) + w->hi * t > 0;
}

// Highest natural floor (solid block with air above, above the lava sea)
// at or below ystart and at or above ymin, or -1
static int findFloorBelow (int x, int z, int ystart, int ymin) {
  NColWalk w; walkInit(&w, x, z);
  if (ymin < LAVA_Y) ymin = LAVA_Y;
  int above = walkSolid(&w, ystart + 1);
  for (int y = ystart; y >= ymin; y --) {
    int s = walkSolid(&w, y);
    if (s && !above) return y;
    above = s;
  }
  return -1;
}

// Number of open blocks directly above y (up to max)
static int freeAbove (int x, int z, int y, int max) {
  NColWalk w; walkInit(&w, x, z);
  int n = 0;
  while (n < max && y + n + 1 < 127 && !walkSolid(&w, y + n + 1)) n ++;
  return n;
}

// Highest naturally solid block at or below y (0 if none above bedrock)
static int solidBelow (int x, int z, int y) {
  NColWalk w; walkInit(&w, x, z);
  while (y > 0 && !walkSolid(&w, y)) y --;
  return y;
}

/* ------------------------------------------------------------- biomes */

// Biome of a 4x4 block cell, chosen like vanilla's multi-noise: the
// nearest of five (temperature, humidity) points, plus a fixed offset for
// the rarer biomes. Both parameters are two octaves of 2D value noise.
static uint8_t biomeAtCell (int bx, int bz) {
  uint32_t s = nseed;
  int t = vnoise2(bx + ((s >> 3) & 63), bz, 6, SALT(10)) * 3 + vnoise2(bx, bz, 4, SALT(11));
  int h = vnoise2(bx, bz + ((s >> 9) & 63), 6, SALT(12)) * 3 + vnoise2(bx, bz, 4, SALT(13));
  // t and h are in [-512, 508], with a standard deviation of about 200.
  // These points give about 32% wastes, 19% soul sand valley, 20%
  // crimson, 14% warped and 15% deltas, close to vanilla.
  static const int16_t pt[5] = { 0, 0, 250, 0, -290 };
  static const int16_t ph[5] = { 0, -290, 0, 290, 0 };
  static const int16_t off[5] = { 0, 0, 0, 110, 110 };
  static const uint8_t ids[5] = {
    W_nether_wastes, W_soul_sand_valley, W_crimson_forest, W_warped_forest, W_basalt_deltas
  };
  int best = 0, best_d = 0x7FFFFFFF;
  for (int n = 0; n < 5; n ++) {
    int dt = t - pt[n], dh = h - ph[n];
    int d = dt * dt + dh * dh + off[n] * off[n];
    if (d < best_d) { best_d = d; best = n; }
  }
  return ids[best];
}

/* ------------------------------------------------------ cell features */

// One feature per 8x8 cell at most, entirely inside the cell
#define NF_NONE 0
#define NF_CRIMSON 1   // huge crimson fungus
#define NF_WARPED 2    // huge warped fungus
#define NF_PILLAR 3    // basalt pillar, floor to ceiling
#define NF_FOSSIL 4    // bone block fossil
#define NF_GLOW 5      // glowstone cluster hanging from a ceiling

typedef struct {
  uint32_t hash;
  uint8_t type;
  uint8_t x, z;  // center within the cell, 0..7
  uint8_t y;     // floor block under fungi and fossils
  uint8_t h;     // fungus stem height; glowstone length
  uint8_t cap;   // fungus hat height; fossil axis; glowstone radius
} NCell;

static void computeCell (int gx, int gz, NCell *f) {
  uint32_t h = nhash2(gx, gz, SALT(20));
  uint32_t h2 = nmix(h ^ 0x5bd1e995u);
  f->hash = h;
  f->type = NF_NONE;
  f->x = 2 + (h & 3);
  f->z = 2 + ((h >> 2) & 3);
  f->y = 0; f->h = 0; f->cap = 0;

  int bx = gx * 8 + f->x, bz = gz * 8 + f->z;
  uint8_t biome = biomeAtCell(bx >> 2, bz >> 2);
  unsigned roll = (h >> 8) & 255;

  uint8_t type = NF_NONE;
  switch (biome) {
    case W_crimson_forest:
      type = roll < 165 ? NF_CRIMSON : roll < 190 ? NF_GLOW : NF_NONE; break;
    case W_warped_forest:
      type = roll < 165 ? NF_WARPED : roll < 190 ? NF_GLOW : NF_NONE; break;
    case W_soul_sand_valley:
      type = roll < 40 ? NF_PILLAR : roll < 50 ? NF_FOSSIL : roll < 67 ? NF_GLOW : NF_NONE; break;
    case W_basalt_deltas:
      type = roll < 20 ? NF_GLOW : NF_NONE; break;
    default:
      type = roll < 70 ? NF_GLOW : NF_NONE; break;
  }

  if (type == NF_GLOW) {
    f->cap = 1 + ((h2 >> 4) & 1);     // radius
    f->h = 3 + (h2 >> 8) % 6;         // length at the center, 3..8
  } else if (type == NF_PILLAR) {
    f->x = 1 + (h & 3) + ((h >> 4) & 1) * 2;
    f->z = 1 + ((h >> 2) & 3) + ((h >> 5) & 1) * 2;
  } else if (type == NF_CRIMSON || type == NF_WARPED || type == NF_FOSSIL) {
    // Start somewhere between the lava sea and the roof, and sit on the
    // first floor below that
    if (type == NF_FOSSIL) {
      // Fossils reach 3 blocks along their axis
      f->x = 3 + (h & 1);
      f->z = 3 + ((h >> 2) & 1);
      bx = gx * 8 + f->x; bz = gz * 8 + f->z;
    }
    int start = 40 + (h2 % 72);
    int floor = findFloorBelow(bx, bz, start, LAVA_Y + 1);
    if (floor < 0) return;
    f->y = floor;
    if (type == NF_FOSSIL) {
      if (freeAbove(bx, bz, floor, 5) < 5) return;
      f->cap = (h2 >> 8) & 1;  // axis
    } else {
      int height = 4 + (h2 >> 8) % 10;
      if ((h2 >> 12) % 12 == 0) height *= 2;
      int space = freeAbove(bx, bz, floor, height + 2);
      if (space < 6) return;
      if (height > space - 2) height = space - 2;
      int hat = 5 + (h2 >> 16) % (1 + height / 3);
      if (hat > height) hat = height;
      // Hats taller than 8 widen to radius 3 at the bottom, which only
      // fits in the cell if the stem is near the middle
      if (hat > 8 && (f->x < 3 || f->x > 4 || f->z < 3 || f->z > 4)) hat = 8;
      f->h = height;
      f->cap = hat;
    }
  }
  f->type = type;
}

/* --------------------------------------------------------- structures */

#define NS_NONE 0
#define NS_FORTRESS 1
#define NS_BASTION 2

typedef struct {
  int x, z;        // center
  uint8_t y;       // fortress deck / bastion ground floor
  uint8_t type;
  uint8_t ext;     // horizontal half-size of the bounding box
  uint8_t spawners;// fortress: bit d = arm d ends at a blaze spawner
  uint8_t arm[4];  // fortress arm lengths: +x, -x, +z, -z
  uint8_t bpos[4]; // fortress side branch: distance along the arm (0 = none)
  uint8_t blen[4]; //   and length
  uint8_t bflip;   //   1 = branches on the other side
} NStruct;

// Fortress layout sizes
#define NF_ROOM 6        // central room half-size
#define NF_CORRIDOR 10   // enclosed part of each arm after the room
#define NF_PLAT 4        // end platform half-size
#define NF_BPLAT 3       // branch end platform half-size
#define NF_MARGIN 88     // keeps the whole fortress inside its region
#define NB_HALF 12       // bastion half-size
#define NB_HEIGHT 20     // bastion wall height
#define NB_TOWER 27      // bastion corner tower height

// Region origins are offset so that (0, 0) sits near the middle of a
// fortress region. Origins are multiples of 16, so regions align with
// chunks.
#define FORT_ORIGIN (-((NETHER_FORTRESS_SPACING / 2) & ~15))
#define BAST_ORIGIN (FORT_ORIGIN + ((NETHER_BASTION_SPACING / 2) & ~15))

static void fortressInRegion (int rx, int rz, NStruct *s) {
  uint32_t h = nhash2(rx, rz, SALT(60));
  uint32_t h2 = nmix(h ^ 0x27d4eb2fu);
  int span = NETHER_FORTRESS_SPACING - 2 * NF_MARGIN;
  s->type = NS_FORTRESS;
  s->x = FORT_ORIGIN + rx * NETHER_FORTRESS_SPACING + NF_MARGIN + (int)(h % span);
  s->z = FORT_ORIGIN + rz * NETHER_FORTRESS_SPACING + NF_MARGIN + (int)((h >> 12) % span);
  s->y = 48 + (h2 % 21);
  uint32_t h3 = nmix(h2 ^ 0x165667b1u);
  int ext = 0;
  for (int d = 0; d < 4; d ++) {
    s->arm[d] = 20 + ((h2 >> (5 + d * 6)) & 63) % 41;  // 20..60
    int e = NF_ROOM + s->arm[d] + 2 * NF_PLAT + 1;
    if (e > ext) ext = e;
    // Most long arms get a side branch ending at a small platform
    uint32_t bh = h3 >> (d * 8);
    s->bpos[d] = s->blen[d] = 0;
    if (s->arm[d] >= 28 && (bh & 3)) {
      s->bpos[d] = 10 + ((bh >> 2) & 63) % (s->arm[d] - 19);
      s->blen[d] = 14 + ((bh >> 2) * 7 % 17);
      e = s->blen[d] + 2 * NF_BPLAT + 2;
      if (e > ext) ext = e;
    }
  }
  s->bflip = (h3 >> 31) & 1;
  s->ext = ext;
  // Two different arms end at blaze spawners
  int a = (h >> 24) & 3, b = (a + 1 + ((h >> 26) % 3)) & 3;
  s->spawners = (1 << a) | (1 << b);
}

static void fortressAt (int x, int z, NStruct *s) {
  fortressInRegion(
    fdiv(x - FORT_ORIGIN, NETHER_FORTRESS_SPACING),
    fdiv(z - FORT_ORIGIN, NETHER_FORTRESS_SPACING), s
  );
}

static void bastionInRegion (int rx, int rz, NStruct *s) {
  uint32_t h = nhash2(rx, rz, SALT(70));
  int margin = NB_HALF + 4;
  int span = NETHER_BASTION_SPACING - 2 * margin;
  s->type = NS_NONE;
  s->x = BAST_ORIGIN + rx * NETHER_BASTION_SPACING + margin + (int)(h % span);
  s->z = BAST_ORIGIN + rz * NETHER_BASTION_SPACING + margin + (int)((h >> 12) % span);
  s->ext = NB_HALF;
  s->spawners = 0;
  // Not in basalt deltas, like vanilla
  if (biomeAtCell(s->x >> 2, s->z >> 2) == W_basalt_deltas) return;
  // Keep clear of the fortress whose region holds the bastion's center
  NStruct f; fortressAt(s->x, s->z, &f);
  int gap = f.ext + NB_HALF + 6;
  int dx = s->x - f.x, dz = s->z - f.z;
  if (dx < gap && dx > -gap && dz < gap && dz > -gap) return;
  // Stand on the highest floor under the center (low enough that the
  // towers stay below the bedrock roof), or else at y 33 like vanilla,
  // usually over the lava sea, with a foundation down to its floor
  int floor = findFloorBelow(s->x, s->z, 120 - NB_TOWER - 1, LAVA_Y + 1);
  s->y = floor < 0 ? LAVA_Y + 2 : floor + 1;
  s->type = NS_BASTION;
}

static void bastionAt (int x, int z, NStruct *s) {
  bastionInRegion(
    fdiv(x - BAST_ORIGIN, NETHER_BASTION_SPACING),
    fdiv(z - BAST_ORIGIN, NETHER_BASTION_SPACING), s
  );
}

/* ------------------------------------------------------ column state */

// Everything a block needs to know about its column, besides the mask
typedef struct {
  uint32_t h;          // column hash
  uint32_t fhash;      // cell feature hash
  int16_t patch;       // 2D noise for surface material patches
  uint8_t biome;
  uint8_t glow;        // glowstone cluster length here (0 = none)
  uint8_t spike, hang; // basalt delta column heights (floor / ceiling)
  uint8_t pool;        // basalt delta pool: 0 none, 1 magma rim, 2 lava
  uint8_t ftype;       // cell feature covering this column (NF_*)
  int8_t fdx, fdz;     // offset from the feature's center
  uint8_t fy, fh, fcap;
  const NStruct *fort, *bast; // structures whose footprint covers the column
  int16_t ffill, bfill;       // lazily found fill floors (-1 = unknown)
  // Ore and rock blob cell hashes for the current height, cached because
  // a column walks through the same cells for 4 or 8 blocks in a row
  int16_t ore_cy, rock_cy;
  uint32_t ore_h, rock_h;
} NColumn;

static void setupColumn (NColumn *c, int x, int z, uint8_t biome, const NCell *f,
                         const NStruct *fort, const NStruct *bast) {
  c->h = nhash2(x, z, SALT(30));
  c->biome = biome;
  c->patch = 0;
  c->glow = 0;
  c->spike = c->hang = c->pool = 0;

  if (biome == W_soul_sand_valley || biome == W_nether_wastes || biome == W_basalt_deltas) {
    c->patch = vnoise2(x, z, 3, SALT(31)) + (int)(c->h >> 28) - 8;
  }
  if (biome == W_basalt_deltas) {
    int p = vnoise2(x + 3, z + 5, 3, SALT(34));
    c->pool = p > 58 ? 2 : p > 40 ? 1 : 0;
    if (!c->pool) {
      // Jagged basalt columns: heights from blobby noise plus per-column
      // jitter, so neighbors differ a little like vanilla's column fields
      int sp = vnoise2(x, z, 2, SALT(32)) + (int)((c->h >> 8) & 31) - 16;
      c->spike = sp > 0 ? sp / 13 : 0;
      int hg = vnoise2(x, z, 2, SALT(33)) + (int)((c->h >> 13) & 31) - 16;
      c->hang = hg > 40 ? (hg - 40) / 11 : 0;
      if (c->spike > 8) c->spike = 8;
      if (c->hang > 8) c->hang = 8;
    }
  }

  // Cell feature
  c->ftype = NF_NONE;
  c->fhash = f->hash;
  int dx = (x & 7) - f->x, dz = (z & 7) - f->z;
  c->fdx = dx; c->fdz = dz;
  c->fy = f->y; c->fh = f->h; c->fcap = f->cap;
  int ax = dx < 0 ? -dx : dx, az = dz < 0 ? -dz : dz;
  switch (f->type) {
    case NF_CRIMSON: case NF_WARPED:
      if (ax <= 3 && az <= 3) c->ftype = f->type;
      break;
    case NF_PILLAR:
      if (ax + az <= 1) c->ftype = f->type;
      break;
    case NF_FOSSIL:
      if ((f->cap ? az : ax) <= 3 && (f->cap ? ax : az) <= 2) c->ftype = f->type;
      break;
    case NF_GLOW: {
      if (ax > f->cap || az > f->cap) break;
      int len = f->h - (ax + az) * 2 + (int)((c->h >> 16) & 1);
      if (ax + az == 0) len = f->h;
      if (len > 0) c->glow = len;
      break;
    }
  }

  // Structures
  c->fort = c->bast = 0;
  c->ffill = c->bfill = -1;
  c->ore_cy = c->rock_cy = -1;
  if (fort && fort->type) {
    int fx = x - fort->x, fz = z - fort->z;
    if (fx <= fort->ext && fx >= -fort->ext && fz <= fort->ext && fz >= -fort->ext) c->fort = fort;
  }
  if (bast && bast->type) {
    int bx = x - bast->x, bz = z - bast->z;
    if (bx <= bast->ext && bx >= -bast->ext && bz <= bast->ext && bz >= -bast->ext) c->bast = bast;
  }
}

/* ---------------------------------------------------- structure blocks */

#define FILL 0xFE  // "fill down to the natural ground" marker
#define NONE 0xFF  // no structure block here

static inline int iabs (int v) { return v < 0 ? -v : v; }

// Cross-section of a 5 wide fortress bridge
static uint8_t fortressBridge (int along, int across, int ry, int enclosed) {
  int a = iabs(across);
  if (ry == 0 || ry == -1) return B_nether_bricks;
  if (ry < -1) {
    // Supports every 12 blocks, with rounded arches between them
    int p = along % 12;
    int dist = p <= 1 ? 0 : (p <= 6 ? p - 1 : 12 - p);
    if (dist == 0) return FILL;
    if (dist <= 2 && ry >= -4 + dist) return B_nether_bricks;
    return NONE;
  }
  if (enclosed) {
    if (ry <= 4) {
      if (a == 2) {
        if ((ry == 2 || ry == 3) && along % 4 == 2) return B_nether_brick_fence;
        return B_nether_bricks;
      }
      return B_air;
    }
    if (ry == 5) return B_nether_bricks;
    return NONE;
  }
  if (a == 2) {
    if (ry == 1) return B_nether_bricks;
    if (ry == 2) return B_nether_brick_fence;
  }
  if (ry <= 4) return B_air;
  return NONE;
}

static const int8_t fdir_x[4] = { 1, -1, 0, 0 };
static const int8_t fdir_z[4] = { 0, 0, 1, -1 };
// Side of each arm its branch goes to (+1 / -1 along the other axis), one
// branch per quadrant so they never cross
static const int8_t fbranch_side[4] = { 1, -1, -1, 1 };

static uint8_t fortressBlock (const NStruct *s, int x, int y, int z) {
  int dx = x - s->x, dz = z - s->z, ry = y - s->y;
  if (ry > 7) return NONE;
  int adx = iabs(dx), adz = iabs(dz);

  // Central room
  if (adx <= NF_ROOM && adz <= NF_ROOM) {
    int m = adx > adz ? adx : adz;
    if (ry == 0 || ry == -1) {
      // A small nether wart patch in each corner of the room
      if (ry == 0 && m >= 3 && m <= 4 && adx >= 3 && adz >= 3) return B_soul_sand;
      return B_nether_bricks;
    }
    if (ry < -1) {
      if ((adx >= NF_ROOM - 1 && adz >= NF_ROOM - 1) || (adx <= 1 && adz <= 1)) return FILL;
      return NONE;
    }
    if (ry == 7) return B_nether_bricks;
    if (m == NF_ROOM) {
      // Doorways into the arms
      if (ry <= 3) {
        if (adz <= 1 && adx == NF_ROOM) return B_air;
        if (adx <= 1 && adz == NF_ROOM) return B_air;
      }
      if ((ry == 3 || ry == 4) && (adx + adz) % 3 == 0) return B_nether_brick_fence;
      return B_nether_bricks;
    }
    if (ry == 1 && m >= 3 && m <= 4 && adx >= 3 && adz >= 3) return B_nether_wart;
    return B_air;
  }

  // Side branches: open bridges leaving an arm sideways, ending at a small
  // platform. Checked first, they never overlap the arms.
  for (int bd = 0; bd < 4; bd ++) {
    if (!s->bpos[bd]) continue;
    int side = s->bflip ? -fbranch_side[bd] : fbranch_side[bd];
    int a_along = bd < 2 ? dx * fdir_x[bd] : dz * fdir_z[bd]; // along the arm
    int a_across = bd < 2 ? dz : dx;                          // off the arm
    int b_along = a_across * side;
    int b_across = a_along - (NF_ROOM + s->bpos[bd]);
    if (b_along <= 2 || iabs(b_across) > NF_BPLAT) continue;
    int blen = s->blen[bd];
    if (b_along <= blen) {
      if (iabs(b_across) > 2) continue;
      return fortressBridge(b_along, b_across, ry, 0);
    }
    int pa = b_along - (blen + NF_BPLAT + 1);
    if (pa > NF_BPLAT) continue;
    int apa = iabs(pa), apw = iabs(b_across);
    if (ry == 0 || ry == -1) return B_nether_bricks;
    if (ry < -1) return (apa == NF_BPLAT && apw == NF_BPLAT) || (!pa && !b_across) ? FILL : NONE;
    if (ry > 4) return NONE;
    if (ry == 1 && (apa == NF_BPLAT || apw == NF_BPLAT) && !(pa == -NF_BPLAT && apw <= 1)) return B_nether_brick_fence;
    return B_air;
  }

  // Arms and their end platforms
  int d;
  if (adz <= NF_PLAT && adx > NF_ROOM) d = dx > 0 ? 0 : 1;
  else if (adx <= NF_PLAT && adz > NF_ROOM) d = dz > 0 ? 2 : 3;
  else return NONE;
  int along = d < 2 ? adx : adz;
  int across = d < 2 ? dz : dx;
  int len = NF_ROOM + s->arm[d];

  if (along <= len) {
    if (iabs(across) > 2) return NONE;
    // Opening in the railing where a branch leaves
    if (s->bpos[d] && ry >= 1 && iabs(along - NF_ROOM - s->bpos[d]) <= 1) {
      int side = s->bflip ? -fbranch_side[d] : fbranch_side[d];
      if (across == 2 * side && ry <= 4) return B_air;
    }
    return fortressBridge(along - NF_ROOM, across, ry, along <= NF_ROOM + NF_CORRIDOR);
  }

  // End platform, centered NF_PLAT + 1 blocks past the arm's end
  int pa = along - (len + NF_PLAT + 1);
  if (pa > NF_PLAT) return NONE;
  int apa = iabs(pa), apw = iabs(across);
  int m = apa > apw ? apa : apw;
  int spawner = (s->spawners >> d) & 1;
  if (ry == 0 || ry == -1) return B_nether_bricks;
  if (ry < -1) {
    if ((apa >= NF_PLAT - 1 && apw >= NF_PLAT - 1) || (apa <= 1 && apw <= 1)) return FILL;
    return NONE;
  }
  if (ry > 5) return NONE;
  if (spawner) {
    // Platform center in world coordinates, for the stairs below
    int pz = s->z + fdir_z[d] * (len + NF_PLAT + 1);
    int lz = z - pz, lx = d < 2 ? pa * fdir_x[d] : across;
    if (iabs(lx) <= 1 && iabs(lz) <= 1) {
      if (ry == 1) return B_nether_bricks;
      if (ry == 2) {
        if (lx == 0 && lz == 0) return B_spawner;
        if (lx != 0 && lz != 0) return B_nether_brick_fence;
      }
      return B_air;
    }
    // Stairs up to the spawner from the south (stairs face north)
    if (ry == 1 && lx == 0 && lz == 2) return B_nether_brick_stairs;
  }
  if (ry == 1 && m == NF_PLAT) {
    if (pa == -NF_PLAT && apw <= 1) return B_air;  // entrance from the bridge
    return B_nether_brick_fence;
  }
  return B_air;
}

static uint8_t bastionMaterial (int x, int y, int z) {
  unsigned p = nhash3(x, y, z, SALT(80)) & 255;
  if (p < 7) return B_gilded_blackstone;
  if (p < 60) return B_cracked_polished_blackstone_bricks;
  if (p < 100) return B_blackstone;
  return B_polished_blackstone_bricks;
}

static uint8_t bastionBlock (const NStruct *s, int x, int y, int z) {
  int dx = x - s->x, dz = z - s->z, ry = y - s->y;
  int adx = iabs(dx), adz = iabs(dz);
  if (adx > NB_HALF || adz > NB_HALF || ry > NB_TOWER) return NONE;
  if (ry < 0) return FILL;
  int m = adx > adz ? adx : adz;
  uint8_t b;

  if (adx >= NB_HALF - 4 && adz >= NB_HALF - 4) {
    // Hollow 5x5 corner towers, taller than the walls, with floors
    int tx = adx - (NB_HALF - 2), tz = adz - (NB_HALF - 2);
    int tm = iabs(tx) > iabs(tz) ? iabs(tx) : iabs(tz);
    if (ry == NB_TOWER) {
      if (tm < 2 || ((tx + tz) & 1)) return NONE;
      b = bastionMaterial(x, y, z);
    } else if (tm == 2) {
      // Doorways from the keep on the ground floor
      if (ry >= 1 && ry <= 3 && ((tx == -2 && tz == 0) || (tz == -2 && tx == 0))) return B_air;
      b = bastionMaterial(x, y, z);
    } else if (ry % 7 == 0) b = B_polished_blackstone_bricks;
    else return B_air;
  } else {
    if (ry > NB_HEIGHT) return NONE;
    if (ry == 0) return m >= NB_HALF - 1 ? B_blackstone : B_polished_blackstone_bricks;
    if (m >= NB_HALF - 1) {
      // Outer wall, two thick, with doorways and battlements
      if (ry <= 4 && (adx <= 1 || adz <= 1)) return B_air;
      if (ry == NB_HEIGHT && ((dx + dz) & 1)) return NONE;
      b = bastionMaterial(x, y, z);
    } else if (adx >= 5 && adx <= 6 && adz >= 5 && adz <= 6) {
      b = B_polished_basalt; // columns
    } else if ((ry == 7 || ry == 14) && (adx > 2 || adz > 2)) {
      b = B_polished_blackstone_bricks; // upper floors around an open atrium
    } else if (adx <= 1 && adz <= 1 && ry <= 2) {
      // Treasure in the middle of the ground floor
      if (ry == 1) return (adx | adz) ? B_gilded_blackstone : B_gold_block;
      return (adx | adz) ? B_air : B_gold_block;
    } else return B_air;
  }
  // Ruined: chunks of the upper walls and floors are missing (the inside
  // stays hollow)
  if (ry >= 8) {
    uint32_t rh = nhash3(x >> 2, y >> 2, z >> 2, SALT(81));
    if ((int)(rh & 255) < (ry - 7) * 6) return NONE;
  }
  return b;
}

// Structure block at a position, or NONE for natural terrain
static uint8_t structureBlock (int x, int y, int z, NColumn *c) {
  if (c->fort) {
    uint8_t b = fortressBlock(c->fort, x, y, z);
    if (b == FILL) {
      if (c->ffill < 0) c->ffill = solidBelow(x, z, c->fort->y - 2);
      if (y > c->ffill) return B_nether_bricks;
    } else if (b != NONE) return b;
  }
  if (c->bast) {
    uint8_t b = bastionBlock(c->bast, x, y, z);
    if (b == FILL) {
      if (c->bfill < 0) c->bfill = solidBelow(x, z, c->bast->y - 1);
      if (y > c->bfill) return (nhash2(x, z, SALT(82)) & 3) ? B_blackstone : B_basalt;
    } else if (b != NONE) return b;
  }
  return NONE;
}

/* ------------------------------------------------------- block rules */

#define SOLID(dy) ((mask >> (bit + (dy))) & 1)

// Netherrack with ore veins and rock blobs
static uint8_t netherrackAt (int x, int y, int z, NColumn *c) {
  // Ancient debris: at most one candidate per column, y 8..22
  if ((c->h >> 20) % 160 == 0 && y == 8 + (int)((c->h >> 12) % 15)) return B_ancient_debris;

  int deltas = c->biome == W_basalt_deltas;

  // Small quartz and gold veins in 4x4x4 cells
  if (c->ore_cy != y >> 2) { c->ore_cy = y >> 2; c->ore_h = nhash3(x >> 2, y >> 2, z >> 2, SALT(40)); }
  uint32_t h = c->ore_h;
  unsigned roll = h & 1023;
  unsigned q = deltas ? 64 : 34, g = deltas ? 30 : 15;
  if (roll < q + g && y >= 10 && y <= 117) {
    int ox = (h >> 10) & 3, oy = (h >> 12) & 3, oz = (h >> 14) & 3;
    int dx = (x & 3) - ox, dy = (y & 3) - oy, dz = (z & 3) - oz;
    int d2 = dx * dx + dy * dy + dz * dz;
    if (d2 <= 1 || (d2 <= 3 && (nhash3(x, y, z, SALT(41)) & 3) < (unsigned)(4 - d2)))
      return roll < q ? B_nether_quartz_ore : B_nether_gold_ore;
    return B_netherrack;
  }

  // Bigger blobs in 8x8x8 cells: magma near the lava sea, gravel and
  // blackstone low down, basalt and blackstone all over the deltas
  if (c->rock_cy != y >> 3) { c->rock_cy = y >> 3; c->rock_h = nhash3(x >> 3, y >> 3, z >> 3, SALT(42)); }
  h = c->rock_h;
  roll = h & 1023;
  uint8_t rock = 0;
  if (roll < 200) { if (y >= 26 && y <= 37) rock = B_magma_block; }
  else if (roll < 240) { if (y >= 5 && y <= 41) rock = B_gravel; }
  else if (roll < 280) { if (y >= 5 && y <= 35) rock = B_blackstone; }
  else if (deltas && roll < 560) rock = (roll & 1) ? B_basalt : B_blackstone;
  if (rock) {
    int ox = 2 + ((h >> 10) & 3), oy = 2 + ((h >> 12) & 3), oz = 2 + ((h >> 14) & 3);
    int dx = (x & 7) - ox, dy = (y & 7) - oy, dz = (z & 7) - oz;
    int r2 = 3 + ((h >> 16) & 7);
    if (dx * dx + dy * dy * 2 + dz * dz <= r2) return rock;
  }
  return B_netherrack;
}

// A naturally solid block: surface rules by biome, then netherrack
static uint8_t solidBlock (int x, int y, int z, uint32_t mask, int bit, NColumn *c) {
  // Distance to the nearest open block above (1 = surface) and below
  int ua = 1, da = 1;
  while (ua <= 3 && SOLID(ua)) ua ++;
  while (da <= 2 && SOLID(-da)) da ++;
  int floor_air = ua <= 3 && y + ua > LAVA_Y;  // open space above is air

  switch (c->biome) {
    case W_crimson_forest:
      if (ua == 1 && floor_air) return B_crimson_nylium;
      break;
    case W_warped_forest:
      if (ua == 1 && floor_air) return B_warped_nylium;
      break;
    case W_soul_sand_valley:
      if (ua <= 3) {
        if (ua == 1 && c->patch > -24) return B_soul_sand;
        return (c->patch > 30 && ua == 2) ? B_soul_sand : B_soul_soil;
      }
      if (da <= 2) return c->patch > 0 ? B_soul_sand : B_soul_soil;
      break;
    case W_basalt_deltas:
      if (ua == 1 && floor_air && c->pool) return c->pool == 2 ? B_lava : B_magma_block;
      if (ua <= 3 || da <= 2) return c->patch > 16 ? B_blackstone : B_basalt;
      break;
    default: // nether wastes: soul sand and gravel along the lava shores
      if (ua <= 2 && y >= 26 && y <= 35) {
        if (c->patch > 45) return B_soul_sand;
        if (c->patch < -45) return B_gravel;
      }
      break;
  }
  return netherrackAt(x, y, z, c);
}

// A huge fungus hat block at hat layer ry (relative to the first stem
// block), or 0. After vanilla's huge fungus: solid on top and around the
// edges, sparse inside with shroomlights, with dangling bits at the bottom.
static uint8_t hatBlock (const NColumn *c, int x, int y, int z, int ry) {
  int adx = iabs(c->fdx), adz = iabs(c->fdz);
  int h = c->fh, start = h - c->fcap;
  uint8_t hat = c->ftype == NF_WARPED ? B_warped_wart_block : B_nether_wart_block;
  uint32_t lh = nmix(c->fhash + (uint32_t)ry * 0x9E3779B9u);
  int r = ry < h - (int)(lh % 3) ? 2 : 1;
  if (c->fcap > 8 && ry < start + 4) r = 3;
  if (adx > r || adz > r) return 0;
  int edge = adx == r || adz == r;
  int inner = !edge && ry != h;
  int corner = adx == r && adz == r;
  if (ry < start + 3) {
    if (inner) return 0;
    // Dangling columns start at some layer, or not at all
    unsigned ch = nhash2(x, z, SALT(51)) & 1023;
    int first = ch < 154 ? 0 : ch < 284 ? 1 : ch < 395 ? 2 : 3;
    return ry - start >= first ? hat : 0;
  }
  unsigned p = nhash3(x, y, z, SALT(50)) & 1023;
  if (inner) return p < 102 ? B_shroomlight : p < 286 ? hat : 0;
  if (corner) return p < 10 ? B_shroomlight : p < 717 ? hat : 0;
  return p < 2 ? B_shroomlight : p < 1004 ? hat : 0;
}

// Blocks of the cell feature covering this column, in open space
static uint8_t cellFeatureBlock (int x, int y, int z, int up, int dn, int floor_ok, int ceil_ok, const NColumn *c) {
  int dx = c->fdx, dz = c->fdz, adx = iabs(dx), adz = iabs(dz);
  switch (c->ftype) {

    case NF_PILLAR: {
      if (!dx && !dz) return B_basalt;
      // Some extra basalt on each side near the floor and ceiling
      int side = (dx + 1) + (dz + 1) * 3;  // 1, 3, 5 or 7
      int lo = (c->fhash >> (side * 2)) & 3, hi = (c->fhash >> (side * 2 + 16)) & 3;
      if (floor_ok && dn <= lo) return B_basalt;
      if (ceil_ok && up <= hi) return B_basalt;
      return 0;
    }

    case NF_FOSSIL: {
      int a = c->fcap ? dz : dx, w = c->fcap ? adx : adz;
      int ry = y - c->fy - 1;
      if (w == 0 && ry == 0 && iabs(a) <= 3) return B_bone_block;
      if (a == -2 || a == 0 || a == 2) {
        if (w == 1 && (ry == 0 || ry == 3)) return B_bone_block;
        if (w == 2 && (ry == 1 || ry == 2)) return B_bone_block;
      }
      return 0;
    }

    case NF_CRIMSON: case NF_WARPED: {
      int ry = y - c->fy - 1, h = c->fh, start = h - c->fcap;
      if (ry > h) return 0;
      if (!dx && !dz && ry >= 0 && ry < h) return c->ftype == NF_WARPED ? B_warped_stem : B_crimson_stem;
      if (ry >= start) return hatBlock(c, x, y, z, ry);
      // Weeping vines hanging under some of a crimson hat's edge columns
      if (c->ftype != NF_CRIMSON || ry < start - 4) return 0;
      unsigned vh = nhash2(x, z, SALT(52));
      if ((vh & 7) > 1) return 0;
      int len = 1 + ((vh >> 3) & 3), low = -1;
      for (int r = start; r <= start + 3 && low < 0; r ++) {
        if (hatBlock(c, x, y - ry + r, z, r) == B_nether_wart_block) low = r;
      }
      if (low < 0 || ry >= low || ry < low - len) return 0;
      if (y - 1 <= c->fy) return 0; // keep off the ground
      return ry == low - len ? B_weeping_vines : B_weeping_vines_plant;
    }
  }
  return 0;
}

// A naturally open block: lava below the sea level, otherwise air with
// features hanging from ceilings and standing on floors
static uint8_t openBlock (int x, int y, int z, uint32_t mask, int bit, NColumn *c) {
  if (y <= LAVA_Y) return B_lava;

  // Distance to the nearest solid block above and below (9 = none near)
  int up = 1, dn = 1;
  while (up <= 8 && !SOLID(up)) up ++;
  while (dn <= 8 && !SOLID(-dn)) dn ++;
  int ceil_ok = up <= 8;
  int floor_ok = dn <= 8 && y - dn + 1 > LAVA_Y; // a floor, not lava, below
  int gap = (ceil_ok && dn <= 8) ? up + dn - 1 : 99; // height of this opening

  if (c->ftype) {
    uint8_t b = cellFeatureBlock(x, y, z, up, dn, floor_ok, ceil_ok, c);
    if (b) return b;
  }

  if (c->glow && ceil_ok && up <= c->glow && y + up >= 40) return B_glowstone;

  unsigned r = c->h & 1023, r2 = (c->h >> 10) & 1023;
  switch (c->biome) {

    case W_crimson_forest: {
      if (r < 56 && ceil_ok) { // weeping vines
        int len = 1 + ((c->h >> 20) & 7);
        if (len > gap - 1) len = gap - 1;
        if (up <= len) return up == len ? B_weeping_vines : B_weeping_vines_plant;
      }
      if (dn == 1 && floor_ok) {
        if (r2 < 130) return B_crimson_roots;
        if (r2 < 170) return B_crimson_fungus;
        if (r2 < 175) return B_warped_fungus;
      }
      break;
    }

    case W_warped_forest: {
      if (r < 40 && floor_ok) { // twisting vines
        int len = 1 + ((c->h >> 20) & 7);
        if (len > gap - 1) len = gap - 1;
        if (dn <= len) return dn == len ? B_twisting_vines : B_twisting_vines_plant;
      }
      if (dn == 1 && floor_ok) {
        if (r2 < 110) return B_warped_roots;
        if (r2 < 200) return B_nether_sprouts;
        if (r2 < 235) return B_warped_fungus;
        if (r2 < 240) return B_crimson_fungus;
      }
      break;
    }

    case W_soul_sand_valley: {
      if (dn == 1 && floor_ok && r2 < 8) return B_soul_fire;
      break;
    }

    case W_basalt_deltas: {
      if (floor_ok && dn <= c->spike) return B_basalt;
      if (ceil_ok && up <= c->hang) return B_basalt;
      break;
    }

    default: { // nether wastes
      if (dn == 1 && floor_ok && r2 < 14) {
        if (solidBlock(x, y - 1, z, mask, bit - 1, c) != B_netherrack) break;
        if (r2 < 5) return B_fire;
        return (r2 & 1) ? B_red_mushroom : B_brown_mushroom;
      }
      break;
    }
  }
  return B_air;
}

// The natural block at (x, y, z), 0 <= y <= 127. `mask` holds the column's
// solidity from ybase up; y must be at least 8 blocks from either end.
static uint8_t netherBlock (int x, int y, int z, uint32_t mask, int ybase, NColumn *c) {
  if (c->fort || c->bast) {
    uint8_t b = structureBlock(x, y, z, c);
    if (b != NONE) return b;
  }
  if (y <= 4) {
    if (y == 0 || (int)(nhash3(x, y, z, SALT(90)) % 5) < 5 - y) return B_bedrock;
  } else if (y >= 123) {
    if (y == 127 || (int)(nhash3(x, y, z, SALT(91)) % 5) < y - 122) return B_bedrock;
  }
  int bit = y - ybase;
  if ((mask >> bit) & 1) return solidBlock(x, y, z, mask, bit, c);
  return openBlock(x, y, z, mask, bit, c);
}

/* ----------------------------------------------------- column cache */

// Data shared by all sections of one chunk column, recomputed when the
// column changes (like prepareChunkColumn)
static struct {
  int x, z;
  uint32_t seed;
  uint8_t valid;
  uint8_t biome[16];  // 4x4 biome cells
  uint16_t air;       // all-air sections
  NCell cell[4];      // 2x2 feature cells
  NStruct fort, bast;
} ncol;

static void prepareNetherColumn (int cx, int cz) {
  if (ncol.valid && ncol.x == cx && ncol.z == cz && ncol.seed == nseed) return;
  ncol.x = cx; ncol.z = cz; ncol.seed = nseed; ncol.valid = 1;

  for (int i = 0; i < 16; i ++) {
    ncol.biome[i] = biomeAtCell((cx >> 2) + (i & 3), (cz >> 2) + (i >> 2));
  }
  for (int i = 0; i < 4; i ++) {
    computeCell((cx >> 3) + (i & 1), (cz >> 3) + (i >> 1), &ncol.cell[i]);
  }
  fortressAt(cx, cz, &ncol.fort);
  bastionAt(cx, cz, &ncol.bast);

  // Sections that are guaranteed to be air: no structure or tall feature
  // reaches them, and the density lattice has no solid point from 8
  // blocks below to 8 blocks above them (so nothing can hang or stand
  // inside). Sections 0 and 1 hold lava and bedrock, 7 the roof.
  uint16_t air = 0xFF00;
  int pillar = 0;
  for (int i = 0; i < 4; i ++) if (ncol.cell[i].type == NF_PILLAR) pillar = 1;
  for (int s = 2; s <= 6 && !pillar; s ++) {
    int y0 = s * 16, ok = 1;
    for (int n = 0; n < 2 && ok; n ++) {
      const NStruct *st = n ? &ncol.bast : &ncol.fort;
      if (!st->type) continue;
      if (cx + 15 < st->x - st->ext || cx > st->x + st->ext) continue;
      if (cz + 15 < st->z - st->ext || cz > st->z + st->ext) continue;
      int top = st->y + (n ? NB_TOWER : 7);
      if (y0 <= top) ok = 0; // fills reach down to the ground, so all below
    }
    for (int i = 0; i < 4 && ok; i ++) {
      const NCell *f = &ncol.cell[i];
      int top = 0;
      if (f->type == NF_CRIMSON || f->type == NF_WARPED) top = f->y + f->h + 1;
      else if (f->type == NF_FOSSIL) top = f->y + 4;
      if (top && f->y < y0 + 16 && top >= y0) ok = 0;
    }
    for (int j = (y0 >> 3) - 1; j <= (y0 >> 3) + 3 && ok; j ++) {
      for (int k = 0; k <= 4 && ok; k ++) {
        for (int i = 0; i <= 4 && ok; i ++) {
          if (latticeDensity((cx >> 2) + i, j, (cz >> 2) + k) > 0) ok = 0;
        }
      }
    }
    if (ok) air |= 1 << s;
  }
  ncol.air = air;
}

/* ------------------------------------------------------ public API */

uint8_t buildNetherChunkSection (int cx, int cy, int cz) {

  refreshSeed();
  cx &= ~15; cy &= ~15; cz &= ~15;
  prepareNetherColumn(cx, cz);

  if (cy < 0 || cy > 127 || (ncol.air >> (cy >> 4)) & 1) {
    memset(chunk_section, B_air, 4096);
  } else {
    // Density lattice for this section, from 8 blocks below to 8 above
    int16_t lat[5][5][5]; // [level][z][x]
    int i0 = cx >> 2, k0 = cz >> 2, j0 = (cy >> 3) - 1;
    for (int j = 0; j < 5; j ++) {
      for (int k = 0; k < 5; k ++) {
        for (int i = 0; i < 5; i ++) lat[j][k][i] = latticeDensity(i0 + i, j0 + j, k0 + k);
      }
    }
    int ybase = cy - 8;

    for (int rz = 0; rz < 16; rz ++) {
      for (int rx = 0; rx < 16; rx ++) {
        int x = cx + rx, z = cz + rz;
        int i = rx >> 2, k = rz >> 2, lv[5];
        for (int j = 0; j < 5; j ++) {
          lv[j] = mixColumn(lat[j][k][i], lat[j][k][i + 1], lat[j][k + 1][i], lat[j][k + 1][i + 1], rx & 3, rz & 3);
        }
        uint32_t mask = maskFromLevels(lv);

        NColumn col;
        setupColumn(&col, x, z, ncol.biome[(rx >> 2) + (rz >> 2) * 4],
          &ncol.cell[(rx >> 3) + (rz >> 3) * 2], &ncol.fort, &ncol.bast);

        // The client expects each run of 8 blocks reversed (see
        // buildChunkSection), hence rx ^ 7
        uint8_t *out = chunk_section + (rz << 4) + (rx ^ 7);
        for (int ry = 0; ry < 16; ry ++) {
          out[ry << 8] = netherBlock(x, cy + ry, z, mask, ybase, &col);
        }
      }
    }
  }

  // Apply block changes on top of terrain, like buildChunkSection
  for (int i = 0; i < block_changes_count; i ++) {
    if (block_changes[i].block == 0xFF) continue;
    if (block_changes[i].block == B_torch) continue;
    #ifdef ALLOW_CHESTS
      if (block_changes[i].block == B_chest) continue;
    #endif
    if (
      block_changes[i].x >= cx && block_changes[i].x < cx + 16 &&
      block_changes[i].y >= cy && block_changes[i].y < cy + 16 &&
      block_changes[i].z >= cz && block_changes[i].z < cz + 16
    ) {
      int dx = block_changes[i].x - cx;
      int dy = block_changes[i].y - cy;
      int dz = block_changes[i].z - cz;
      unsigned address = (unsigned)(dx + (dz << 4) + (dy << 8));
      unsigned index = (address & ~7u) | (7u - (address & 7u));
      chunk_section[index] = block_changes[i].block;
    }
  }

  // Most common biome in the column
  uint8_t count[16] = { 0 }, best = ncol.biome[0];
  for (int i = 0; i < 16; i ++) {
    uint8_t b = ncol.biome[i] & 15;
    if (++ count[b] > count[best & 15]) best = ncol.biome[i];
  }
  return best;
}

uint16_t getNetherAirSections (int x, int z) {
  refreshSeed();
  prepareNetherColumn(x & ~15, z & ~15);
  return ncol.air;
}

// Last feature cell and bastion looked up by getNetherTerrainAt, so runs of
// nearby queries (mob movement, mining) don't redo the floor searches
static struct { int gx, gz; uint32_t seed; uint8_t valid; NCell f; } last_cell;
static struct { int rx, rz; uint32_t seed; uint8_t valid; NStruct s; } last_bast;

uint8_t getNetherTerrainAt (int x, int y, int z) {
  if (y < 0) return B_bedrock;
  if (y > 127) return B_air;
  refreshSeed();

  int gx = x >> 3, gz = z >> 3;
  const NCell *f;
  const NStruct *fort, *bast;
  NStruct fs;
  if (ncol.valid && ncol.seed == nseed && (x & ~15) == ncol.x && (z & ~15) == ncol.z) {
    // Inside the cached chunk column
    f = &ncol.cell[((x >> 3) & 1) + ((z >> 3) & 1) * 2];
    fort = &ncol.fort;
    bast = &ncol.bast;
  } else {
    if (!last_cell.valid || last_cell.gx != gx || last_cell.gz != gz || last_cell.seed != nseed) {
      computeCell(gx, gz, &last_cell.f);
      last_cell.gx = gx; last_cell.gz = gz; last_cell.seed = nseed; last_cell.valid = 1;
    }
    f = &last_cell.f;
    fortressAt(x, z, &fs);
    fort = &fs;
    int rx = fdiv(x - BAST_ORIGIN, NETHER_BASTION_SPACING);
    int rz = fdiv(z - BAST_ORIGIN, NETHER_BASTION_SPACING);
    if (!last_bast.valid || last_bast.rx != rx || last_bast.rz != rz || last_bast.seed != nseed) {
      bastionInRegion(rx, rz, &last_bast.s);
      last_bast.rx = rx; last_bast.rz = rz; last_bast.seed = nseed; last_bast.valid = 1;
    }
    bast = &last_bast.s;
  }

  NColumn col;
  setupColumn(&col, x, z, biomeAtCell(x >> 2, z >> 2), f, fort, bast);
  int ybase = (y & ~7) - 8;
  return netherBlock(x, y, z, columnMask(x, z, ybase), ybase, &col);
}

uint8_t getNetherBlockAt (int x, int y, int z) {
  if (y < 0) return B_bedrock;
  if (y < 256) {
    uint8_t change = getBlockChange(x, y, z);
    if (change != 0xFF) return change;
  }
  return getNetherTerrainAt(x, y, z);
}

uint8_t getNetherBiomeAt (int x, int z) {
  refreshSeed();
  return biomeAtCell(x >> 2, z >> 2);
}

void getNetherColumnBiomes (int x, int z, uint8_t out[16]) {
  refreshSeed();
  prepareNetherColumn(x & ~15, z & ~15);
  memcpy(out, ncol.biome, 16);
}

// Blocks that are safe and solid to stand on
static int isStandable (uint8_t b) {
  switch (b) {
    case B_air: case B_lava: case B_magma_block: case B_fire: case B_soul_fire:
    case B_crimson_roots: case B_warped_roots: case B_nether_sprouts:
    case B_crimson_fungus: case B_warped_fungus: case B_brown_mushroom: case B_red_mushroom:
    case B_weeping_vines: case B_weeping_vines_plant:
    case B_twisting_vines: case B_twisting_vines_plant:
    case B_nether_brick_fence: case B_nether_wart: case B_spawner:
      return 0;
  }
  return 1;
}

// Blocks a player can stand inside without harm
static int isClear (uint8_t b) {
  return b == B_air || b == B_crimson_roots || b == B_warped_roots || b == B_nether_sprouts;
}

int findNetherStandY (int x, int z) {
  // Walk down from just below the roof, keeping track of how many clear
  // blocks are above the current one
  int best = -1, best_score = 0x7FFFFFFF, clear = 0;
  for (int y = 121; y > LAVA_Y; y --) {
    uint8_t b = getNetherTerrainAt(x, y, z);
    if (isClear(b)) { clear ++; continue; }
    if (clear >= 2 && isStandable(b)) {
      int stand = y + 1;
      int score = iabs(stand - 64) + (clear < 4 ? 100 : 0);
      if (score < best_score) { best_score = score; best = stand; }
    }
    clear = 0;
  }
  return best;
}

int findNetherArrival (int x, int z, int *ox, int *oy, int *oz) {
  for (int r = 0; r <= 16; r += 2) {
    for (int n = 0; n < (r ? 8 : 1); n ++) {
      static const int8_t ux[8] = { 1, 1, 0, -1, -1, -1, 0, 1 };
      static const int8_t uz[8] = { 0, 1, 1, 1, 0, -1, -1, -1 };
      int px = x + ux[n] * r, pz = z + uz[n] * r;
      int y = findNetherStandY(px, pz);
      if (y >= 0) { *ox = px; *oy = y; *oz = pz; return 1; }
    }
  }
  return 0;
}

// Nearest structure of one kind among the 5x5 regions around (x, z)
static int nearestStructure (int x, int z, int bastion, NStruct *out) {
  int spacing = bastion ? NETHER_BASTION_SPACING : NETHER_FORTRESS_SPACING;
  int origin = bastion ? BAST_ORIGIN : FORT_ORIGIN;
  int rx0 = fdiv(x - origin, spacing), rz0 = fdiv(z - origin, spacing);
  long best = -1;
  for (int dz = -2; dz <= 2; dz ++) {
    for (int dx = -2; dx <= 2; dx ++) {
      NStruct s;
      if (bastion) bastionInRegion(rx0 + dx, rz0 + dz, &s);
      else fortressInRegion(rx0 + dx, rz0 + dz, &s);
      if (!s.type) continue;
      long ddx = s.x - x, ddz = s.z - z, d = ddx * ddx + ddz * ddz;
      if (best < 0 || d < best) { best = d; *out = s; }
    }
  }
  return best >= 0;
}

int findNearestNetherFortress (int x, int z, int *ox, int *oy, int *oz) {
  refreshSeed();
  NStruct s;
  if (!nearestStructure(x, z, 0, &s)) return 0;
  *ox = s.x; *oy = s.y; *oz = s.z;
  return 1;
}

int findNearestNetherBastion (int x, int z, int *ox, int *oy, int *oz) {
  refreshSeed();
  NStruct s;
  if (!nearestStructure(x, z, 1, &s)) return 0;
  *ox = s.x; *oy = s.y; *oz = s.z;
  return 1;
}

int getNetherFortressSpawners (int x, int z, int *xs, int *ys, int *zs, int max) {
  refreshSeed();
  NStruct s;
  if (!nearestStructure(x, z, 0, &s)) return 0;
  int n = 0;
  for (int d = 0; d < 4 && n < max; d ++) {
    if (!((s.spawners >> d) & 1)) continue;
    int dist = NF_ROOM + s.arm[d] + NF_PLAT + 1;
    xs[n] = s.x + fdir_x[d] * dist;
    ys[n] = s.y + 2;
    zs[n] = s.z + fdir_z[d] * dist;
    n ++;
  }
  return n;
}

int isInsideNetherFortress (int x, int y, int z) {
  refreshSeed();
  NStruct s;
  fortressAt(x, z, &s);
  if (y < s.y - 6 || y > s.y + 7) return 0;
  if (iabs(x - s.x) > s.ext || iabs(z - s.z) > s.ext) return 0;
  // Part of the fortress if its deck covers this column
  uint8_t b = fortressBlock(&s, x, s.y, z);
  return b != NONE;
}

int isInsideNetherBastion (int x, int y, int z) {
  refreshSeed();
  NStruct s;
  bastionAt(x, z, &s);
  if (!s.type) return 0;
  return iabs(x - s.x) <= NB_HALF && iabs(z - s.z) <= NB_HALF &&
         y >= s.y && y <= s.y + NB_TOWER;
}
