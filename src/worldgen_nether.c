/*
 * Procedural Nether terrain for bareiron+.
 *
 * Like the overworld generator, everything here is a pure function of the
 * world seed and the block position, so any chunk can be generated in any
 * order and nothing has to be stored.
 *
 * Terrain shape: vanilla's (noise_settings/nether.json): its blended 3D
 * noise (integer Perlin, src/noise.c) at the corners of 4x8x4 block cells,
 * with vanilla's slides making the floor and roof solid, interpolated in
 * between; positive density is solid. Open space at y <= 31 is lava. All
 * math is integer, so the board and the VM proxy agree.
 *
 * Biomes use vanilla's multi-noise source with the Nether's legacy
 * noises (two octaves, 512 and 256 blocks), at 4x4 block resolution.
 * Surface rules follow vanilla's per biome (surface depth, soul sand and
 * gravel bands at y 30..35, nylium, basalt/blackstone by a selector), and
 * features are tuned to vanilla's per-chunk block counts (ores, magma,
 * huge fungi, vines, glowstone, delta pools and basalt columns).
 *
 * For each block column, the solidity of the 32 blocks around the current
 * position is kept in one 32-bit mask. Surface rules and small features
 * only look up to 8 blocks up or down in that mask, so a block depends on
 * nothing outside its own column, except for:
 *  - "cell features" (huge fungi, basalt pillars, fossils, glowstone),
 *    up to NSLOTS per 8x8 cell and never crossing the cell's edge;
 *  - fortresses and bastions (vanilla's nether_complexes, see below),
 *    which are laid over the terrain afterwards, the same way for a
 *    section, a column run and a single block.
 * That keeps getNetherTerrainAt and buildNetherChunkSection identical.
 */

#include <stdint.h>
#include <string.h>

#include "globals.h"
#include "registries.h"
#include "procedures.h"
#include "worldgen.h"
#include "worldgen_nether.h"
#include "noise.h"
#include "tools.h"
#include "jrand.h"
#include "nether_bastion.h"
#include "nether_fortress.h"
#include "ow_struct.h"
#include "ow_stronghold.h"
#include "ow_mineshaft.h"
#include "worldstruct.h"
#include "nether_struct_blocks.h"

#define LAVA_Y NETHER_LAVA_LEVEL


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
static inline int iabs (int v) { return v < 0 ? -v : v; }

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

/* ------------------------------------------------------------ density */

// Vanilla's Nether density (noise_settings/nether.json), in 4096ths:
//   d = 2.5 + g1 * (-2.5 + 0.9375 + g2 * (-0.9375 + N))
// with g1 going 0 -> 1 from y -8 to 24 and g2 going 1 -> 0 from y 104 to
// 128, so d = N in the middle and the floor and roof are solid. N is
// vanilla's base_3d_noise (old_blended_noise with xz_scale 0.25, y_scale
// 0.375, xz_factor 80, y_factor 60): a "main" noise, 60 blocks across and
// 30 tall, picks between two limit noises (or blends them where it's near
// 0), each a sum of octaves 190, 96, 48 and 24 blocks across and 2/3 as
// tall. That gives vanilla's big caverns with sheer walls where the main
// noise switches between the two. Like vanilla, d is worked out at the
// corners of 4x8x4 cells and interpolated; solid where it's above 0.
// The octaves here are those of vanilla (frequency and amplitude, see
// src/worldgen_end.c for how they map), each turned a bit (fa, fb).
static const NoiseOctave noct_limit[2][4] = {
  { { 330, 91, 2048, 81 }, { 279, 625, 1024, 82 }, { -529, 1262, 512, 83 }, { -2458, 1206, 256, 84 } },
  { { 152, 307, 2048, 91 }, { -677, 98, 1024, 92 }, { 1110, -801, 512, 93 }, { 2190, 1643, 256, 94 } },
};
static const int16_t noct_limit_fy[4] = { 513, 1027, 2053, 4106 };
static const NoiseOctave noct_main[2] = { { 1004, 437, 4096, 95 }, { -1255, 1791, 2048, 96 } };
static const int16_t noct_main_fy[2] = { 2190, 4380 };

static int32_t limitNoise (int n, int x, int y, int z, uint32_t seed) {
  int32_t v = 0;
  for (int i = 0; i < 4; i ++) v += noise3(&noct_limit[n][i], noct_limit_fy[i], x, y, z, seed);
  return v;
}

// Density at lattice point (4i, 8j, 4k), in 64ths (so it fits in a byte
// for the caches below); positive is solid. Levels 0 and 16 (y 0 and 128)
// are solid whatever the noise.
static int latticeDensity (int i, int j, int k) {
  if (j <= 0) return 120;  // 2.5 - 0.25 * 2.5 (+ 0.25 N, N ~ 0)
  if (j >= 16) return 60;  // 0.9375
  int x = i * 4, y = j * 8, z = k * 4;
  uint32_t seed = nseed;
  // q = (main / 10 + 1) / 2, main's octaves 128 and 64 strong
  int32_t main = noise3(&noct_main[0], noct_main_fy[0], x, y, z, seed) + noise3(&noct_main[1], noct_main_fy[1], x, y, z, seed);
  int32_t q = 32768 + main * 32 / 5, n;
  if (q <= 0) n = limitNoise(0, x, y, z, seed);
  else if (q >= 65536) n = limitNoise(1, x, y, z, seed);
  else {
    int32_t lo = limitNoise(0, x, y, z, seed), hi = limitNoise(1, x, y, z, seed);
    n = lo + ((((hi - lo) >> 4) * (q >> 4)) >> 8);
  }
  n >>= 4; // Q16 -> 4096ths
  if (n > 6000) n = 6000;
  if (n < -6000) n = -6000;
  int32_t d = n;
  if (y > 104) d = 3840 + (d - 3840) * (128 - y) / 24;   // g2
  if (y < 24) d = 10240 + (d - 10240) * (y + 8) / 32;    // g1
  d = (d + 32) >> 6;
  return d > 127 ? 127 : d < -127 ? -127 : d;
}

// Bilinear mix of four lattice values for column offset (fx, fz) in [0, 3],
// scaled by 16. Shared by every path, so results are bit-identical.
static inline int mixColumn (int a, int b, int c, int d, int fx, int fz) {
  return (a * (4 - fx) + b * fx) * (4 - fz) + (c * (4 - fx) + d * fx) * fz;
}

// Lattice values are cached, since every block needs eight of them and
// they cost about six noise samples each:
//  - clat: the 5x5 lattice columns of the chunk column being generated
//    (levels 1 to 15, filled a level at a time), which serves both of the
//    chunk sender's passes over its sections (375 bytes);
//  - qcol: 16 lattice columns (a 4x4 block of them, direct mapped) for
//    single block queries outside that chunk, as mob movement and
//    collisions look at the same few blocks over and over, and feature
//    floor searches stay within an 8x8 cell (352 bytes).
static struct { int i0, k0; uint32_t seed; uint16_t have; int8_t v[15][5][5]; } clat;
static struct { int16_t i, k; uint16_t have; int8_t v[15]; } qcol[16];
static uint32_t qcol_seed;

static void clatReset (int cx, int cz) {
  clat.i0 = cx >> 2; clat.k0 = cz >> 2; clat.seed = nseed; clat.have = 0;
}

static inline const int8_t *clatLevel (int j) {
  if (!((clat.have >> j) & 1)) {
    for (int k = 0; k < 5; k ++) {
      for (int i = 0; i < 5; i ++) clat.v[j - 1][k][i] = latticeDensity(clat.i0 + i, j, clat.k0 + k);
    }
    clat.have |= 1 << j;
  }
  return &clat.v[j - 1][0][0];
}

// Lattice value through the caches (the same as latticeDensity)
static int latAt (int i, int j, int k) {
  if (j <= 0 || j >= 16) return latticeDensity(i, j, k);
  unsigned ci = (unsigned)(i - clat.i0), ck = (unsigned)(k - clat.k0);
  if (ci <= 4 && ck <= 4 && clat.seed == nseed) return clatLevel(j)[ck * 5 + ci];
  if (qcol_seed != nseed) {
    for (int n = 0; n < 16; n ++) qcol[n].have = 0;
    qcol_seed = nseed;
  }
  int n = (i & 3) | ((k & 3) << 2);
  if (qcol[n].i != i || qcol[n].k != k) { qcol[n].i = i; qcol[n].k = k; qcol[n].have = 0; }
  if (!((qcol[n].have >> j) & 1)) {
    qcol[n].v[j - 1] = latticeDensity(i, j, k);
    qcol[n].have |= 1 << j;
  }
  return qcol[n].v[j - 1];
}

// Density of block column (x, z) at lattice level j, scaled by 16
static int columnLevel (int x, int z, int j) {
  int i = x >> 2, k = z >> 2, fx = x & 3, fz = z & 3;
  int a = latAt(i, j, k), b = 0, c = 0, d = 0;
  if (fx) b = latAt(i + 1, j, k);
  if (fz) {
    c = latAt(i, j, k + 1);
    if (fx) d = latAt(i + 1, j, k + 1);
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

// Biome of a 4x4 block cell, chosen like vanilla's multi-noise source:
// the nearest of five (temperature, humidity) points, plus each point's
// offset, all squared. The Nether uses the legacy random source, for
// which vanilla swaps both noises for two octaves 512 and 256 blocks
// across (strengths 1 and 1, firstOctave -7), with no coordinate shift.
// Like vanilla's NormalNoise, each is the sum of two samplers, the second
// at 1.0181 times the frequency. In 4096ths.
static const NoiseOctave noct_temp[4] = { { 118, 49, 2767, 101 }, { -155, 204, 1383, 102 }, { -75, -107, 2767, 103 }, { 144, -217, 1383, 104 } };
static const NoiseOctave noct_humid[4] = { { 116, -55, 2767, 105 }, { 98, 237, 1383, 106 }, { -129, 18, 2767, 107 }, { 10, -260, 1383, 108 } };

static uint8_t biomeAtCell (int bx, int bz) {
  int x = bx * 4, z = bz * 4;
  int t = fbm2(noct_temp, 4, x, z, nseed ^ 0x7E3A1u) >> 4;
  int h = fbm2(noct_humid, 4, x, z, nseed ^ 0x40F15u) >> 4;
  // Vanilla's points: wastes (0, 0), soul sand valley (0, -0.5), crimson
  // (0.4, 0), warped (0, 0.5) offset 0.375, deltas (-0.5, 0) offset 0.175
  static const int16_t pt[5] = { 0, 0, 1638, 0, -2048 };
  static const int16_t ph[5] = { 0, -2048, 0, 2048, 0 };
  static const int32_t off2[5] = { 0, 0, 0, 1536 * 1536, 717 * 717 };
  static const uint8_t ids[5] = {
    W_nether_wastes, W_soul_sand_valley, W_crimson_forest, W_warped_forest, W_basalt_deltas
  };
  int best = 0; int32_t best_d = 0x7FFFFFFF;
  for (int n = 0; n < 5; n ++) {
    int32_t dt = t - pt[n], dh = h - ph[n];
    int32_t d = dt * dt + dh * dh + off2[n];
    if (d < best_d) { best_d = d; best = n; }
  }
  return ids[best];
}

/* ------------------------------------------------------ cell features */

// Features that span several columns are placed in 8x8 block cells, up to
// NSLOTS per cell, each entirely inside its cell, so a block only depends
// on its own cell
#define NCF_NONE 0
#define NCF_CRIMSON 1   // huge crimson fungus
#define NCF_WARPED 2    // huge warped fungus
#define NCF_PILLAR 3    // basalt pillar, floor to ceiling
#define NCF_FOSSIL 4    // bone block fossil
#define NCF_GLOW 5      // glowstone cluster hanging from a ceiling
#define NCF_PENDING 0x80 // floor not looked for yet (single queries only)
#define NSLOTS 4

typedef struct {
  uint8_t type;
  uint8_t x, z;  // center within the cell, 0..7
  uint8_t y;     // floor block under fungi and fossils; glowstone: ceiling
                 // height it hangs from (+-24)
  uint8_t h;     // fungus stem height; glowstone length
  uint8_t cap;   // fungus hat height; fossil axis; glowstone radius
  uint8_t thick; // fungus: 3x3 stem and a wider hat
} NFeat;

typedef struct {
  uint32_t hash;
  int16_t gx, gz;
  NFeat f[NSLOTS];
} NCell;

// The hash of feature slot s of a cell
static inline uint32_t slotHash (const NCell *c, int s) {
  return nmix(c->hash + (uint32_t)s * 0x5bd1e995u);
}

// Finds the floor of a fungus or fossil: the first floor below a random
// height, with room above. Huge fungi after vanilla's HugeFungusFeature:
// stem 4 to 13 tall (doubled one time in 12), hat min(5 + rand(1 + h / 3),
// h) tall.
static void resolveSlot (NCell *c, int s) {
  NFeat *f = &c->f[s];
  uint8_t type = f->type & ~NCF_PENDING;
  uint32_t h2 = slotHash(c, s);
  int bx = c->gx * 8 + f->x, bz = c->gz * 8 + f->z;
  f->type = NCF_NONE;
  int floor = findFloorBelow(bx, bz, LAVA_Y + 9 + (h2 >> 4) % 80, LAVA_Y + 1);
  if (floor < 0) return;
  if (type == NCF_FOSSIL) {
    if (freeAbove(bx, bz, floor, 5) < 5) return;
    f->y = floor;
    f->type = type;
    return;
  }
  int height = 4 + (h2 >> 12) % 10;
  if ((h2 >> 16) % 12 == 0) height *= 2;
  int space = freeAbove(bx, bz, floor, height + 2);
  if (space < 6) return;
  if (height > space - 2) height = space - 2;
  int hat = 5 + (h2 >> 20) % (1 + height / 3);
  if (hat > height) hat = height;
  // Hats taller than 8 widen to radius 3 at the bottom, which only fits in
  // the cell if the stem is near the middle. One fungus in 16 (vanilla: 6%)
  // has a 3x3 stem and a hat one wider, if it fits.
  int middle = f->x >= 3 && f->x <= 4 && f->z >= 3 && f->z <= 4;
  f->thick = middle && ((h2 >> 24) & 15) == 0;
  if (hat > 8 && (!middle || f->thick)) hat = 8;
  f->y = floor;
  f->h = height;
  f->cap = hat;
  f->type = type;
}

// The features of cell (gx, gz). With `lazy`, fungi and fossils are left
// NCF_PENDING, for resolveSlot to finish when a block needs them.
static void computeCell (int gx, int gz, NCell *c, int lazy) {
  uint32_t h = nhash2(gx, gz, SALT(20));
  c->hash = h;
  c->gx = gx; c->gz = gz;
  uint8_t biome = biomeAtCell(gx * 2 + 1, gz * 2 + 1);
  for (int s = 0; s < NSLOTS; s ++) {
    NFeat *f = &c->f[s];
    uint32_t h2 = slotHash(c, s);
    unsigned roll = h2 >> 22; // 0..1023, independent of the bits used below
    f->type = NCF_NONE;
    f->x = f->z = 3; f->y = f->h = f->cap = f->thick = 0;
    uint8_t type = NCF_NONE;
    switch (biome) {
      // Vanilla's crimson_fungi / warped_fungi: 8 tries per chunk on every
      // floor, about 10 huge fungi a chunk
      case W_crimson_forest:
        type = (s == 0 && roll < 26) ? NCF_GLOW : roll < 1000 ? NCF_CRIMSON : NCF_NONE; break;
      case W_warped_forest:
        type = (s == 0 && roll < 26) ? NCF_GLOW : roll < 980 ? NCF_WARPED : NCF_NONE; break;
      case W_soul_sand_valley:
        // (pillars and glowstone tuned to a vanilla 1.21.8 sample: about
        // 20 basalt and half a glowstone a chunk)
        if (s == 0) type = roll < 100 ? NCF_PILLAR : roll < 160 ? NCF_FOSSIL : roll < 162 ? NCF_GLOW : NCF_NONE;
        break;
      default: // wastes and deltas
        if (s == 0 && roll < 20) type = NCF_GLOW;
        break;
    }
    if (type == NCF_CRIMSON || type == NCF_WARPED) {
      f->x = 2 + (h2 & 3);
      f->z = 2 + ((h2 >> 2) & 3);
      f->type = type | NCF_PENDING;
    } else if (type == NCF_GLOW) {
      // Vanilla's glowstone blobs: a few dozen blocks hanging from a
      // netherrack ceiling, branching out as they go down
      f->x = 3 + (h2 & 1); f->z = 3 + ((h2 >> 1) & 1);
      f->cap = 2 + ((h2 >> 2) & 1);       // radius
      f->h = 5 + (h2 >> 3) % 8;           // length at the center, 5..12
      f->y = 48 + (h2 >> 8) % 64;         // near which ceiling
      f->type = type;
    } else if (type == NCF_PILLAR) {
      f->x = 1 + (h2 & 3) + ((h2 >> 4) & 1) * 2;
      f->z = 1 + ((h2 >> 2) & 3) + ((h2 >> 5) & 1) * 2;
      f->type = type;
    } else if (type == NCF_FOSSIL) {
      // Fossils reach 3 blocks along their axis
      f->x = 3 + (h2 & 1);
      f->z = 3 + ((h2 >> 2) & 1);
      f->cap = (h2 >> 12) & 1;  // axis
      f->type = type | NCF_PENDING;
    }
    if (!lazy && (f->type & NCF_PENDING)) resolveSlot(c, s);
  }
}

/* --------------------------------------------------------- structures */

/*
 * Fortresses and bastion remnants are placed like vanilla's structure set
 * nether_complexes: the Nether is split into regions of 27x27 chunks,
 * each with one candidate start chunk (random_spread, separation 4, salt
 * 30084232) where vanilla's random picks a fortress (weight 2) or a
 * bastion (weight 3). A bastion whose start lands in basalt deltas gives
 * way to a fortress, like vanilla's retry with the remaining structure.
 * Both are then assembled with vanilla's own algorithms from the world
 * seed and the start chunk (nether_fortress.c, nether_bastion.c), kept in
 * small caches, and their blocks worked out from those for whatever box
 * is asked for: a chunk section, a column, one block.
 */
#define NC_SPACING 27
#define NC_SPREAD 23     // spacing - separation
#define NC_SALT 30084232
#define NS_NONE 0
#define NS_FORTRESS 1
#define NS_BASTION 2
// How far a structure reaches: bastion pieces stay within 80 blocks of
// their start piece's center (vanilla's max_distance_from_center), and
// fortress pieces start within 112 blocks of the start piece, which is at
// the start chunk's corner + 2 (plus the piece's own size)
#define NB_DIST 80
#define NF_DIST 112
#define NF_PIECE 24
#define NS_REACH 9    // in chunks from the start chunk, for both

// Assembled structures kept (bastions or fortresses, about 2.8 KB each):
// enough for a player between a bastion and a fortress, or two players in
// two of them, without assembling again
#ifndef NS_CACHE
  #define NS_CACHE 1
#endif

static inline int64_t structSeed (void) { return (int64_t)nseed; }

// One region's start: its chunk and what's there
typedef struct {
  int16_t rx, rz, cx, cz;
  int16_t mx, mz;   // bastion: its start piece's center
  uint32_t seed;
  uint8_t type, valid;
} NCStart;

static NCStart nc_starts[9];
static uint8_t nc_next;

// The candidate start chunk of region (rx, rz) (vanilla's random_spread)
static inline void regionChunk (int rx, int rz, int *cx, int *cz) {
  JRand r;
  jrLargeFeatureWithSalt(&r, structSeed(), rx, rz, NC_SALT);
  *cx = rx * NC_SPACING + jrNextInt(&r, NC_SPREAD);
  *cz = rz * NC_SPACING + jrNextInt(&r, NC_SPREAD);
}

static const NCStart *regionStart (int rx, int rz) {
  for (int i = 0; i < 9; i ++) {
    NCStart *s = &nc_starts[i];
    if (s->valid && s->rx == rx && s->rz == rz && s->seed == nseed) return s;
  }
  NCStart *s = &nc_starts[nc_next];
  nc_next = (nc_next + 1) % 9;
  int64_t seed = structSeed();
  JRand r;
  int cx, cz;
  regionChunk(rx, rz, &cx, &cz);
  s->rx = rx; s->rz = rz; s->seed = nseed; s->valid = 1;
  s->cx = cx; s->cz = cz;
  s->type = NS_FORTRESS;
  jrLargeFeatureSeed(&r, seed, s->cx, s->cz);
  if (jrNextInt(&r, 5) >= 2) {
    // Bastion: its start piece's center must be in one of its biomes
    int bx, by, bz;
    nbStartCenter(seed, s->cx, s->cz, &bx, &by, &bz);
    s->mx = bx; s->mz = bz;
    if (biomeAtCell(bx >> 2, bz >> 2) != W_basalt_deltas) s->type = NS_BASTION;
  }
  return s;
}

// Assembled structures, least recently used first out
#define NF_SPAWNERS 4  // blaze spawners kept per fortress
// Overworld structures share the slots (only one dimension is loaded at a
// time): villages, strongholds and mineshafts (worldstruct.c, stronghold.c)
static union { NBastion b; NFortress f; OVillage v; SHStronghold s; OMineshaft m; } ns_slot[NS_CACHE];
_Static_assert(sizeof(OVillage) <= sizeof(NFortress) && sizeof(SHStronghold) <= sizeof(NFortress) &&
               sizeof(OMineshaft) <= sizeof(NFortress), "Overworld structures must fit the fortress slot");
static struct {
  uint32_t seed, used;
  int16_t cx, cz;
  uint8_t type;            // NS_NONE: empty
  uint8_t nspawn;
  int16_t box[6];          // bounding box (x0, z0, x1, z1, y0, y1)
  int16_t spawn[NF_SPAWNERS][3];
} ns_info[NS_CACHE];
static uint32_t ns_clock;

// The cache slot holding the structure of this type at start chunk (cx,
// cz), assembling it into the least recently used slot if needed
static int structSlot (int type, int cx, int cz) {
  int lru = 0;
  for (int i = 0; i < NS_CACHE; i ++) {
    if (ns_info[i].type == type && ns_info[i].seed == nseed && ns_info[i].cx == cx && ns_info[i].cz == cz) {
      ns_info[i].used = ++ ns_clock;
      return i;
    }
    if (ns_info[i].used < ns_info[lru].used) lru = i;
  }
  int16_t *bx = ns_info[lru].box;
  ns_info[lru].nspawn = 0;
  if (type >= NS_OW_FIRST) {
    owAssembleSlot(type, cx, cz, &ns_slot[lru], bx);
  } else if (type == NS_BASTION) {
    NBastion *b = &ns_slot[lru].b;
    nbAssemble(structSeed(), cx, cz, b);
    bx[0] = b->x0; bx[1] = b->z0; bx[2] = b->x1; bx[3] = b->z1; bx[4] = b->y0; bx[5] = b->y1;
  } else {
    NFortress *f = &ns_slot[lru].f;
    nfAssemble(structSeed(), cx, cz, f);
    int32_t b[6];
    nfBoundingBox(f, b);
    bx[0] = b[0]; bx[1] = b[2]; bx[2] = b[3]; bx[3] = b[5]; bx[4] = b[1]; bx[5] = b[4];
    int32_t sp[NF_SPAWNERS][3];
    ns_info[lru].nspawn = nfSpawners(f, sp, NF_SPAWNERS);
    for (int i = 0; i < ns_info[lru].nspawn; i ++) for (int k = 0; k < 3; k ++) ns_info[lru].spawn[i][k] = sp[i][k];
  }
  ns_info[lru].type = type; ns_info[lru].cx = cx; ns_info[lru].cz = cz;
  ns_info[lru].seed = nseed;
  ns_info[lru].used = ++ ns_clock;
  return lru;
}

// An Overworld structure (worldstruct.h NS_OW_*) in the shared cache,
// assembled by owAssembleSlot if it isn't there. The pointer stays valid
// until the next call (here or for a Nether structure). box: its bounding
// box (x0, z0, x1, z1, y0, y1).
const void *sharedStructSlot (int type, int cx, int cz, const int16_t **box) {
  int i = structSlot(type, cx, cz);
  if (box) *box = ns_info[i].box;
  return &ns_slot[i];
}

// Pointers stay valid until the next structSlot call
static const NBastion *getBastion (int cx, int cz) { return &ns_slot[structSlot(NS_BASTION, cx, cz)].b; }
static const NFortress *getFortress (int cx, int cz) { return &ns_slot[structSlot(NS_FORTRESS, cx, cz)].f; }

// A structure near some chunk: its kind and start chunk
typedef struct { int16_t cx, cz; uint8_t type; } NSRef;

// Bounding box of a structure (x0, z0, x1, z1, y0, y1)
static void structBounds (const NSRef *r, int *b) {
  const int16_t *fb = ns_info[structSlot(r->type, r->cx, r->cz)].box;
  for (int i = 0; i < 6; i ++) b[i] = fb[i];
}

// Structures whose bounding box meets the block box x0..x1, z0..z1, at most
// max, bastions first (vanilla places surface structures before
// underground decoration, so fortresses win where they meet)
static int structsNear (int x0, int z0, int x1, int z1, NSRef *out, int max) {
  int n = 0;
  int ccx0 = (x0 >> 4) - NS_REACH, ccx1 = (x1 >> 4) + NS_REACH;
  int ccz0 = (z0 >> 4) - NS_REACH, ccz1 = (z1 >> 4) + NS_REACH;
  for (int pass = 0; pass < 2; pass ++) {
    int want = pass ? NS_FORTRESS : NS_BASTION;
    for (int rz = fdiv(ccz0, NC_SPACING); rz <= fdiv(ccz1, NC_SPACING); rz ++) {
      for (int rx = fdiv(ccx0, NC_SPACING); rx <= fdiv(ccx1, NC_SPACING); rx ++) {
        int scx, scz;
        regionChunk(rx, rz, &scx, &scz);
        if (scx < ccx0 || scx > ccx1 || scz < ccz0 || scz > ccz1) continue;
        const NCStart *s = regionStart(rx, rz);
        if (s->type != want) continue;
        // Most queries are far from both: rule them out before assembling
        int lx, lz, hx, hz;
        if (want == NS_BASTION) {
          lx = s->mx - NB_DIST; hx = s->mx + NB_DIST; lz = s->mz - NB_DIST; hz = s->mz + NB_DIST;
        } else {
          lx = s->cx * 16 + 2 - NF_DIST - NF_PIECE; hx = s->cx * 16 + 2 + NF_DIST + NF_PIECE;
          lz = s->cz * 16 + 2 - NF_DIST - NF_PIECE; hz = s->cz * 16 + 2 + NF_DIST + NF_PIECE;
        }
        if (hx < x0 || lx > x1 || hz < z0 || lz > z1) continue;
        NSRef r = { s->cx, s->cz, s->type };
        int b[6];
        structBounds(&r, b);
        if (b[2] < x0 || b[0] > x1 || b[3] < z0 || b[1] > z1) continue;
        if (n < max) out[n ++] = r;
      }
    }
  }
  return n;
}

// Server blocks for the modules' states
static const block_t bastion_blocks[] = BASTION_BLOCKS;
static const block_t fortress_blocks[] = FORTRESS_BLOCKS;

// Where structure blocks go: a chunk section (out != chunk_section: a
// column run, out[y - y0])
typedef struct {
  int x0, y0, z0, y1;
  block_t *out;
  uint8_t column;
} NSTarget;

static void putBastion (void *ctx, int x, int y, int z, uint8_t s) {
  NSTarget *t = (NSTarget *)ctx;
  if (t->column) t->out[y - t->y0] = bastion_blocks[s];
  else t->out[((y - t->y0) << 8) + ((z - t->z0) << 4) + ((x - t->x0) ^ 7)] = bastion_blocks[s];
}

static void putFortress (void *ctx, int x, int y, int z, uint8_t s) {
  NSTarget *t = (NSTarget *)ctx;
  if (t->column) t->out[y - t->y0] = fortress_blocks[s];
  else t->out[((y - t->y0) << 8) + ((z - t->z0) << 4) + ((x - t->x0) ^ 7)] = fortress_blocks[s];
}

// Vanilla's fillColumnDown: from ytop down while the block is air or a
// liquid (here: while the natural terrain is open; open space below the
// lava level is lava), above y 1
static void fillFortress (void *ctx, int x, int ytop, int z) {
  NSTarget *t = (NSTarget *)ctx;
  if (ytop < t->y0) return;
  int lo = solidBelow(x, z, ytop) + 1;
  if (lo < 2) lo = 2;
  int a = lo > t->y0 ? lo : t->y0, b = ytop < t->y1 ? ytop : t->y1;
  for (int y = a; y <= b; y ++) putFortress(ctx, x, y, z, NF_NETHER_BRICKS);
}

/*
 * Fortress fences: vanilla marks every fence a fortress piece places for
 * post-processing, which sets its connections from its four neighbours
 * once the chunk is complete: another nether brick fence, or a block whose
 * face toward the fence is sturdy. Done here on the finished blocks, with
 * the natural blocks (terrain and structures, before this step) of the
 * neighbours outside the section or column.
 */
static int isFortressFence (block_t b) {
  for (int i = 0; i < 16; i ++) if (fortress_blocks[NF_FENCE + i] == b) return 1;
  return 0;
}

// Whether a fence connects to block b on its side d (0 north, 1 east,
// 2 south, 3 west)
static int fenceConnects (block_t b, int d) {
  if (isFortressFence(b)) return 1;
  // Fortress stairs are sturdy only on their back, the side they face:
  // the neighbour on side d shows the fence its face toward d + 2
  for (int i = 0; i < 4; i ++) {
    if (fortress_blocks[NF_STAIRS_N + i] == b) return i == ((d + 2) & 3);
  }
  switch (b) {
    case B_air: case B_fire: case B_soul_fire: case B_chest: case B_nether_wart:
    case B_crimson_roots: case B_warped_roots: case B_nether_sprouts:
    case B_crimson_fungus: case B_warped_fungus: case B_brown_mushroom: case B_red_mushroom:
    case B_weeping_vines: case B_weeping_vines_plant:
    case B_twisting_vines: case B_twisting_vines_plant: case B_chain:
    STRUCT_WEAK_SIDE_CASES
      return 0;
  }
  if (isLavaId(b) || (b >= B_water && b < B_water + 8)) return 0;
  return 1;
}

static uint8_t ns_raw;  // set while looking up neighbours for fences
static void netherColumnRun (int x, int z, int y0, int n, block_t *out);

static block_t rawBlockAt (int x, int y, int z) {
  block_t b;
  uint8_t was = ns_raw;
  ns_raw = 1;
  netherColumnRun(x, z, y, 1, &b);
  ns_raw = was;
  return b;
}

static block_t fenceState (int n, int e, int s, int w) {
  return fortress_blocks[NF_FENCE + (n ? NF_FENCE_N : 0) + (e ? NF_FENCE_E : 0) + (s ? NF_FENCE_S : 0) + (w ? NF_FENCE_W : 0)];
}

// Post-processes the fences of the section at (cx, cy, cz) in chunk_section
static void fixSectionFences (int cx, int cy, int cz) {
  static const int8_t ddx[4] = { 0, 1, 0, -1 }, ddz[4] = { -1, 0, 1, 0 };
  for (int i = 0; i < 4096; i ++) {
    if (!isFortressFence(chunk_section[i])) continue;
    int ry = i >> 8, rz = (i >> 4) & 15, rx = (i & 15) ^ 7;
    int c[4];
    for (int d = 0; d < 4; d ++) {
      int nx = rx + ddx[d], nz = rz + ddz[d];
      block_t nb;
      if (nx >= 0 && nx < 16 && nz >= 0 && nz < 16) nb = chunk_section[(ry << 8) + (nz << 4) + (nx ^ 7)];
      else nb = rawBlockAt(cx + nx, cy + ry, cz + nz);
      c[d] = fenceConnects(nb, d);
    }
    chunk_section[i] = fenceState(c[0], c[1], c[2], c[3]);
  }
}

// The same for out[0..n-1], Y y0.., of column x, z
static void fixColumnFences (int x, int z, int y0, int n, block_t *out) {
  static const int8_t ddx[4] = { 0, 1, 0, -1 }, ddz[4] = { -1, 0, 1, 0 };
  for (int k = 0; k < n; k ++) {
    if (!isFortressFence(out[k])) continue;
    int c[4];
    for (int d = 0; d < 4; d ++) c[d] = fenceConnects(rawBlockAt(x + ddx[d], y0 + k, z + ddz[d]), d);
    out[k] = fenceState(c[0], c[1], c[2], c[3]);
  }
}

// Renders the structures in refs over the target box
static void renderStructs (const NSRef *refs, int n, int x0, int y0, int z0, int x1, int y1, int z1, NSTarget *t) {
  for (int i = 0; i < n; i ++) {
    if (refs[i].type == NS_BASTION) {
      nbRender(getBastion(refs[i].cx, refs[i].cz), x0, y0, z0, x1, y1, z1, putBastion, t);
    } else {
      nfRender(getFortress(refs[i].cx, refs[i].cz), x0, y0, z0, x1, y1, z1, putFortress, fillFortress, t);
    }
  }
}
/* ------------------------------------------------------ column state */

// Everything a block needs to know about its column, besides the mask
typedef struct {
  uint32_t h;          // column hash
  const NCell *cell;   // the column's feature cell
  uint8_t cover;       // bit s: feature slot s covers this column
  int8_t fdx[NSLOTS], fdz[NSLOTS]; // offset from each feature's center
  uint8_t biome;
  uint8_t depth;       // surface depth: floor and ceiling rules reach this deep
  uint8_t sel;         // vanilla's nether_state_selector: soul sand or soil,
                       // basalt or blackstone
  uint8_t patch;       // vanilla's patch / gravel_layer: gravel near y 30..35
  uint8_t layer;       // wastes: soul_sand_layer
  uint8_t bare;        // forests: netherrack instead of nylium
  uint8_t glow;        // glowstone cluster length here (0 = none)
  uint8_t glow_y;      //   near which ceiling
  uint8_t spike, hang; // basalt delta column heights (floor / ceiling)
  uint8_t pool;        // basalt delta pool: 0 none, 1 magma rim, 2 lava
  uint8_t vines;       // crimson: weeping vine cluster (length, 0 = none)
  uint8_t vine_y;      //   near which ceiling
  uint8_t roof;        //   nether wart blocks on that ceiling
  uint8_t debris[3];   // heights of ancient debris in this column (0 = none)
  // Ore and rock blob cell hashes for the current height, cached because
  // a column walks through the same cells for 4 or 8 blocks in a row
  int16_t ore_cy, rock_cy;
  uint32_t ore_h, rock_h;
} NColumn;

static void setupColumn (NColumn *c, int x, int z, uint8_t biome, NCell *f) {
  uint32_t h = nhash2(x, z, SALT(30));
  c->h = h;
  c->biome = biome;
  c->glow = c->spike = c->hang = c->pool = c->vines = c->roof = 0;
  c->sel = c->patch = c->layer = c->bare = 0;
  // Ancient debris, vanilla's two veins a chunk: ore_ancient_debris_large
  // (y 8..24, peaking at 16: a block, with a neighbour one time in 4) and
  // ore_debris_small (8..119: a block, three chunks in four), tuned to a
  // vanilla 1.21.8 sample (1.5 a chunk, a fifth of them above y 24).
  // Centers stay a block inside the chunk, so a column only needs its own
  // chunk's hash.
  c->debris[0] = c->debris[1] = c->debris[2] = 0;
  for (int v = 0; v < 2; v ++) {
    uint32_t hv = nhash2(x >> 4, z >> 4, SALT(47) + v);
    int vx = 1 + (int)(hv % 14), vz = 1 + (int)((hv >> 4) % 14);
    int vy = v == 0 ? 8 + (int)((hv >> 8) % 9) + (int)((hv >> 12) % 9) : 8 + (int)((hv >> 8) % 112);
    int dx = (x & 15) - vx, dz = (z & 15) - vz;
    int dir = (hv >> 20) % 6, extra = v == 0 && ((hv >> 24) & 3) == 0;
    if (v == 1 && ((hv >> 26) & 3) == 0) break;
    if (dx == 0 && dz == 0) {
      c->debris[v] = vy;
      if (extra && dir >= 4) c->debris[2] = dir == 4 ? vy + 1 : vy - 1;
    } else if (extra && dir < 4 && dx == (dir == 0) - (dir == 1) && dz == (dir == 2) - (dir == 3)) {
      c->debris[v] = vy;
    }
  }
  // Vanilla: 3 + surface noise * 2.75, mostly 2 to 4
  c->depth = 3 + ((vnoise2(x, z, 4, SALT(35)) * 3) >> 8) + ((h >> 26) & 1);

  switch (biome) {
    case W_basalt_deltas: {
      c->sel = vnoise2(x, z, 3, SALT(31)) >= 0;
      c->patch = vnoise2(x, z, 4, SALT(36)) >= 0;
      // Vanilla's delta feature (40 a chunk): shallow lava pools with thin
      // magma rims all over the floors
      int p = vnoise2(x + 3, z + 5, 3, SALT(34)) + (int)((h >> 4) & 15) - 8;
      c->pool = p > 14 ? 2 : p > 9 ? 1 : 0;
      if (!c->pool) {
        // Small (1 to 4) and large (5 to 10) basalt columns in clusters,
        // with per-column jitter like vanilla's column fields
        int sp = vnoise2(x, z, 2, SALT(32)) + (int)((h >> 8) & 63) - 32;
        int big = vnoise2(x, z, 4, SALT(37));
        c->spike = sp > 0 ? (big > 40 ? 3 + sp / 12 : sp / 20) : 0;
        int hg = vnoise2(x, z, 2, SALT(33)) + (int)((h >> 14) & 31) - 16;
        c->hang = hg > 40 ? (hg - 40) / 10 : 0;
        if (c->spike > 10) c->spike = 10;
        if (c->hang > 6) c->hang = 6;
      }
      break;
    }
    case W_soul_sand_valley:
      c->sel = vnoise2(x, z, 3, SALT(31)) >= 0;
      c->patch = vnoise2(x, z, 4, SALT(36)) >= 0;
      break;
    case W_nether_wastes:
      c->layer = vnoise2(x, z, 6, SALT(38)) * 2 + vnoise2(x, z, 5, SALT(39)) >= 0;
      c->patch = vnoise2(x, z, 6, SALT(40)) * 2 + vnoise2(x, z, 5, SALT(41)) >= 0;
      break;
    case W_crimson_forest: case W_warped_forest:
      // Vanilla keeps netherrack where its netherrack noise is above 0.54
      c->bare = vnoise2(x, z, 3, SALT(42)) + (int)((h >> 4) & 31) > 118;
      if (biome == W_crimson_forest) {
        // Vanilla's weeping_vines: a patch of nether wart blocks on a
        // ceiling with vines hanging from it, about one a chunk
        uint32_t vh = nhash2(x >> 3, z >> 3, SALT(43));
        if ((vh & 1023) < 400) {
          int dx = (x & 7) - (int)(1 + ((vh >> 10) & 3)) - 1, dz = (z & 7) - (int)(1 + ((vh >> 12) & 3)) - 1;
          int d2 = dx * dx + dz * dz;
          c->vine_y = 50 + (vh >> 14) % 60;
          if (d2 <= 6 + (int)((h >> 9) & 3)) c->roof = 1;
          if (d2 <= 5 && ((h >> 11) & 7) < 4) {
            // Length 1 to 8, doubled one time in 6, 1 one time in 5
            int len = 1 + ((h >> 14) & 7);
            if (((h >> 17) & 7) == 0) len *= 2;
            if (((h >> 20) & 7) == 0) len = 1;
            c->vines = len;
          }
        }
      }
      break;
  }

  // Cell features covering the column
  c->cell = f;
  c->cover = 0;
  for (int s = 0; s < NSLOTS; s ++) {
    const NFeat *ft = &f->f[s];
    if (!ft->type) continue;
    int dx = (x & 7) - ft->x, dz = (z & 7) - ft->z;
    c->fdx[s] = dx; c->fdz[s] = dz;
    int ax = dx < 0 ? -dx : dx, az = dz < 0 ? -dz : dz;
    if ((ft->type & NCF_PENDING) && ax <= 3 && az <= 3) resolveSlot(f, s);
    switch (ft->type) {
      case NCF_CRIMSON: case NCF_WARPED:
        if (ax <= 3 && az <= 3) c->cover |= 1 << s;
        break;
      case NCF_PILLAR:
        if (ax + az <= 1) c->cover |= 1 << s;
        break;
      case NCF_FOSSIL:
        if ((ft->cap ? az : ax) <= 3 && (ft->cap ? ax : az) <= 2) c->cover |= 1 << s;
        break;
      case NCF_GLOW: {
        if (ax > ft->cap || az > ft->cap) break;
        // Thinning out and getting shorter away from the middle, with
        // gaps, like vanilla's branching blobs
        uint32_t gh = nhash2(x, z, SALT(44));
        int len = ft->h - (ax + az) * 2 - (int)(gh & 3) + 1;
        if (ax + az == 0) len = ft->h;
        else if (ax + az >= 3 && (gh >> 2) % 3 == 0) len = 0;
        if (len > 0) { c->glow = len; c->glow_y = ft->y; }
        break;
      }
    }
  }

  c->ore_cy = c->rock_cy = -1;
}

/* ------------------------------------------------------- block rules */

// Distance from bit `bit` of `mask` to the nearest clear bit above / below
// (1 = the next one). The mask always has open and solid bits within 8.
static inline int solidRunUp (uint32_t mask, int bit) {
  uint32_t m = ~(mask >> (bit + 1));
  return m ? __builtin_ctz(m) + 1 : 32;
}
static inline int solidRunDown (uint32_t mask, int bit) {
  uint32_t m = ~(mask << (32 - bit));
  return m ? __builtin_clz(m) + 1 : 32;
}
static inline int openRunUp (uint32_t mask, int bit) {
  uint32_t m = mask >> (bit + 1);
  return m ? __builtin_ctz(m) + 1 : 32;
}
static inline int openRunDown (uint32_t mask, int bit) {
  uint32_t m = mask << (32 - bit);
  return m ? __builtin_clz(m) + 1 : 32;
}

// Netherrack with vanilla's ores and rock blobs. `exposed`: open space
// right above or below (ancient debris never touches air, like vanilla).
static block_t netherrackAt (int x, int y, int z, int exposed, NColumn *c) {
  int deltas = c->biome == W_basalt_deltas;

  // Ancient debris (setupColumn), never next to air
  if (!exposed && y > 0 && (y == c->debris[0] || y == c->debris[1] || y == c->debris[2])) return B_ancient_debris;

  // Bigger blobs in 8x8x8 cells: vanilla's ore_magma (y 27..36), gravel
  // (5..41) and blackstone (5..31), each 33 blocks; in the deltas, its
  // basalt and blackstone blobs, which leave little netherrack
  if (c->rock_cy != y >> 3) { c->rock_cy = y >> 3; c->rock_h = nhash3(x >> 3, y >> 3, z >> 3, SALT(42)); }
  uint32_t h = c->rock_h;
  unsigned roll = h & 1023;
  block_t rock = 0;
  // (ore_magma only replaces netherrack, which the deltas have little of:
  // there it gets a fifth of the cells, about 35 magma a chunk like a
  // vanilla 1.21.8 sample)
  if (roll < 560) { if (y >= 27 && y <= 36 && (!deltas || roll < 105)) rock = B_magma_block; }
  else if (roll < 690) { if (y >= 5 && y <= 41 && !deltas) rock = B_gravel; }
  else if (roll < 820) { if (y >= 5 && y <= 31) rock = B_blackstone; }
  if (deltas && !rock) rock = (roll & 1) ? B_netherrack : B_blackstone;
  if (rock) {
    int ox = 2 + ((h >> 10) & 3), oy = 2 + ((h >> 12) & 3), oz = 2 + ((h >> 14) & 3);
    int dx = (x & 7) - ox, dy = (y & 7) - oy, dz = (z & 7) - oz;
    int r2 = (rock == B_magma_block ? 10 : 6) + ((h >> 16) & 7);
    if (dx * dx + dy * dy * 2 + dz * dz <= r2) {
      if (rock != B_netherrack) return rock;
    } else if (deltas) return B_basalt;
  }

  // Quartz and gold veins in 4x4x4 cells, about 120 quartz and 44 gold
  // blocks a chunk like vanilla (twice as many tries in the deltas)
  if (c->ore_cy != y >> 2) { c->ore_cy = y >> 2; c->ore_h = nhash3(x >> 2, y >> 2, z >> 2, SALT(45)); }
  h = c->ore_h;
  roll = h & 1023;
  // (the deltas' doubled tries land on their scarce netherrack: twice
  // that again matches a vanilla 1.21.8 sample, about 39 quartz and 13 gold)
  unsigned q = deltas ? 230 : 55, g = deltas ? 77 : 20;
  if (roll < q + g && y >= 10 && y <= 117) {
    int ox = (h >> 10) & 3, oy = (h >> 12) & 3, oz = (h >> 14) & 3;
    int dx = (x & 3) - ox, dy = (y & 3) - oy, dz = (z & 3) - oz;
    int d2 = dx * dx + dy * dy + dz * dz;
    if (d2 <= 1 || (d2 <= 3 && (nhash3(x, y, z, SALT(46)) & 3) < (unsigned)(4 - d2)))
      return roll < q ? B_nether_quartz_ore : B_nether_gold_ore;
  }
  return B_netherrack;
}

// A naturally solid block: vanilla's surface rules by biome, then
// netherrack. ua / da: distance to the nearest open block above / below
// (1 = it's the surface). Lava counts as open, like vanilla's fluids.
static block_t solidBlock (int x, int y, int z, uint32_t mask, int bit, NColumn *c) {
  int ua = solidRunUp(mask, bit), da = solidRunDown(mask, bit);
  int deep = 1 + c->depth;
  int band = y + ua >= 30 && y + ua <= 34; // vanilla's y_above 30, not 35

  switch (c->biome) {
    case W_basalt_deltas:
      if (da <= deep) return B_basalt;
      if (ua <= deep) {
        // Pools need solid ground (da > 1): generated lava never flows, so
        // a pool on a 1-block floor over a cave would hang in the air
        if (ua == 1 && y > LAVA_Y && c->pool && da > 2) return c->pool == 2 ? B_lava : B_magma_block;
        if (c->patch && band) return B_gravel;
        return c->sel ? B_basalt : B_blackstone;
      }
      break;
    case W_soul_sand_valley:
      if (da <= deep) return c->sel ? B_soul_sand : B_soul_soil;
      if (ua <= deep) {
        if (c->patch && band) return B_gravel;
        return c->sel ? B_soul_sand : B_soul_soil;
      }
      break;
    case W_crimson_forest: case W_warped_forest:
      if (ua == 1 && y >= LAVA_Y && !c->bare && y + 1 > LAVA_Y) return c->biome == W_crimson_forest ? B_crimson_nylium : B_warped_nylium;
      if (da == 1 && c->roof && y - 1 > LAVA_Y && iabs(y - c->vine_y) <= 24) return B_nether_wart_block;
      break;
    default: // nether wastes: soul sand and gravel along the lava shores
      if (ua <= deep) {
        if (c->layer) { if (band || (y + ua == 29 && ua <= 2)) return B_soul_sand; }
        else if (ua == 1 && y >= LAVA_Y && y + 1 <= 35 && c->patch) return B_gravel;
      }
      break;
  }
  return netherrackAt(x, y, z, ua == 1 || da == 1, c);
}

// A huge fungus hat block at hat layer ry (relative to the first stem
// block), or 0. After vanilla's huge fungus: solid on top and around the
// edges, sparse inside with shroomlights, with dangling bits at the bottom.
static block_t hatBlock (const NFeat *f, uint32_t fh, int dx, int dz, int x, int y, int z, int ry) {
  int adx = iabs(dx), adz = iabs(dz);
  int h = f->h, start = h - f->cap;
  block_t hat = f->type == NCF_WARPED ? B_warped_wart_block : B_nether_wart_block;
  uint32_t lh = nmix(fh + (uint32_t)ry * 0x9E3779B9u);
  int r = ry < h - (int)(lh % 3) ? 2 : 1;
  if (f->cap > 8 && ry < start + 4) r = 3;
  r += f->thick;
  if (adx > r || adz > r) return 0;
  int edge = adx == r || adz == r;
  int inner = !edge && ry != h;
  int corner = adx == r && adz == r;
  if (ry < start + 3) {
    if (inner) return 0;
    // Dangling columns start at some layer, or not at all
    unsigned ch = nhash2(x, z, fh + SALT(51)) & 1023;
    int first = ch < 154 ? 0 : ch < 284 ? 1 : ch < 395 ? 2 : 3;
    return ry - start >= first ? hat : 0;
  }
  unsigned p = nhash3(x, y, z, SALT(50)) & 1023;
  if (inner) return p < 102 ? B_shroomlight : p < 286 ? hat : 0;
  if (corner) return p < 10 ? B_shroomlight : p < 717 ? hat : 0;
  return p < 2 ? B_shroomlight : p < 1004 ? hat : 0;
}

// Blocks of the cell features covering this column, in open space
static block_t cellFeatureBlock (int x, int y, int z, int up, int dn, int floor_ok, int ceil_ok, const NColumn *c) {
  for (int s = 0; s < NSLOTS; s ++) {
    if (!((c->cover >> s) & 1)) continue;
    const NFeat *f = &c->cell->f[s];
    uint32_t fh = c->cell->hash + (uint32_t)s * 0x632BE5ABu;
    int dx = c->fdx[s], dz = c->fdz[s], adx = iabs(dx), adz = iabs(dz);
    switch (f->type) {

      case NCF_PILLAR: {
        if (!dx && !dz) return B_basalt;
        // Some extra basalt on each side near the floor and ceiling
        int side = (dx + 1) + (dz + 1) * 3;  // 1, 3, 5 or 7
        int lo = (fh >> (side * 2)) & 3, hi = (fh >> (side * 2 + 16)) & 3;
        if (floor_ok && dn <= lo) return B_basalt;
        if (ceil_ok && up <= hi) return B_basalt;
        break;
      }

      case NCF_FOSSIL: {
        int a = f->cap ? dz : dx, w = f->cap ? adx : adz;
        int ry = y - f->y - 1;
        if (w == 0 && ry == 0 && iabs(a) <= 3) return B_bone_block;
        if (a == -2 || a == 0 || a == 2) {
          if (w == 1 && (ry == 0 || ry == 3)) return B_bone_block;
          if (w == 2 && (ry == 1 || ry == 2)) return B_bone_block;
        }
        break;
      }

      case NCF_CRIMSON: case NCF_WARPED: {
        int ry = y - f->y - 1, h = f->h, start = h - f->cap;
        if (ry > h || ry < start - 8) break;
        if (adx <= f->thick && adz <= f->thick && ry >= 0 && ry < h) return f->type == NCF_WARPED ? B_warped_stem : B_crimson_stem;
        if (ry >= start) {
          block_t b = hatBlock(f, fh, dx, dz, x, y, z, ry);
          if (b) return b;
          break;
        }
        // Weeping vines hanging under some of a crimson hat's edge columns
        if (f->type != NCF_CRIMSON || ry < start - 4) break;
        unsigned vh = nhash2(x, z, SALT(52));
        if ((vh & 7) > 1) break;
        int len = 1 + ((vh >> 3) & 3), low = -1;
        for (int r = start; r <= start + 3 && low < 0; r ++) {
          if (hatBlock(f, fh, dx, dz, x, y - ry + r, z, r) == B_nether_wart_block) low = r;
        }
        if (low < 0 || ry >= low || ry < low - len) break;
        if (y - 1 <= f->y) break; // keep off the ground
        return ry == low - len ? B_weeping_vines : B_weeping_vines_plant;
      }
    }
  }
  return 0;
}

static block_t solidBlock (int x, int y, int z, uint32_t mask, int bit, NColumn *c);

// A naturally open block: lava below the sea level, otherwise air with
// features hanging from ceilings and standing on floors
static block_t openBlock (int x, int y, int z, uint32_t mask, int bit, NColumn *c) {
  if (y <= LAVA_Y) {
    // Basalt delta columns go on down into the lava sea
    if (c->spike && y > LAVA_Y - 4) return B_basalt;
    return B_lava;
  }

  // Distance to the nearest solid block above and below (9 = none near)
  int up = openRunUp(mask, bit), dn = openRunDown(mask, bit);
  if (up > 9) up = 9;
  if (dn > 9) dn = 9;
  int ceil_ok = up <= 8;
  int floor_ok = dn <= 8 && y - dn + 1 > LAVA_Y; // a floor, not lava, below
  int gap = (ceil_ok && dn <= 8) ? up + dn - 1 : 99; // height of this opening

  if (c->cover) {
    block_t b = cellFeatureBlock(x, y, z, up, dn, floor_ok, ceil_ok, c);
    if (b) return b;
  }

  if (c->glow && ceil_ok && up <= c->glow && iabs(y + up - c->glow_y) <= 24) return B_glowstone;

  unsigned r = c->h & 1023, r2 = (c->h >> 10) & 1023;
  switch (c->biome) {

    case W_crimson_forest: {
      if (c->vines && ceil_ok && iabs(y + up - c->vine_y) <= 24) {
        int len = c->vines;
        if (len > gap - 1) len = gap - 1;
        if (up <= len) return up == len ? B_weeping_vines : B_weeping_vines_plant;
      }
      // Vanilla's crimson_forest_vegetation on nylium: roots, then fungi
      if (dn == 1 && floor_ok && r2 < 205) {
        if (solidBlock(x, y - 1, z, mask, bit - 1, c) != B_crimson_nylium) break;
        if (r2 < 180) return B_crimson_roots;
        if (r2 < 202) return B_crimson_fungus;
        return B_warped_fungus;
      }
      break;
    }

    case W_warped_forest: {
      if (r < 13 && floor_ok) { // twisting vines
        int len = 1 + ((c->h >> 20) & 7);
        if (len > gap - 1) len = gap - 1;
        if (dn <= len) return dn == len ? B_twisting_vines : B_twisting_vines_plant;
      }
      if (dn == 1 && floor_ok && r2 < 230) {
        if (solidBlock(x, y - 1, z, mask, bit - 1, c) != B_warped_nylium) break;
        if (r2 < 115) return B_warped_roots;
        if (r2 < 205) return B_nether_sprouts;
        if (r2 < 228) return B_warped_fungus;
        return B_crimson_fungus;
      }
      break;
    }

    case W_soul_sand_valley: {
      if (dn == 1 && floor_ok && r2 < 3) return B_soul_fire;
      break;
    }

    case W_basalt_deltas: {
      // Columns stand on floors and in the lava sea
      int base = floor_ok ? dn : y - LAVA_Y;
      if (base <= c->spike && (floor_ok || dn > y - LAVA_Y)) return B_basalt;
      if (ceil_ok && up <= c->hang) return B_basalt;
      break;
    }

    default: { // nether wastes: fire and mushrooms on netherrack
      if (dn == 1 && floor_ok && r2 < 13) {
        if (solidBlock(x, y - 1, z, mask, bit - 1, c) != B_netherrack) break;
        if (r2 < 10) return B_fire;
        return (r2 & 1) ? B_red_mushroom : B_brown_mushroom;
      }
      break;
    }
  }
  return B_air;
}

// The natural block at (x, y, z), 0 <= y <= 127. `mask` holds the column's
// solidity from ybase up; y must be at least 8 blocks from either end.
static block_t netherBlock (int x, int y, int z, uint32_t mask, int ybase, NColumn *c) {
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
  NSRef refs[4];      // structures over the column
  uint8_t nrefs;
} ncol;

static void prepareNetherColumn (int cx, int cz) {
  if (ncol.valid && ncol.x == cx && ncol.z == cz && ncol.seed == nseed) return;
  ncol.x = cx; ncol.z = cz; ncol.seed = nseed; ncol.valid = 1;
  clatReset(cx, cz);

  for (int i = 0; i < 16; i ++) {
    ncol.biome[i] = biomeAtCell((cx >> 2) + (i & 3), (cz >> 2) + (i >> 2));
  }
  for (int i = 0; i < 4; i ++) {
    computeCell((cx >> 3) + (i & 1), (cz >> 3) + (i >> 1), &ncol.cell[i], 0);
  }
  ncol.nrefs = structsNear(cx, cz, cx + 15, cz + 15, ncol.refs, 4);

  // Sections that are guaranteed to be air: no structure or tall feature
  // reaches them, and the density lattice has no solid point from 8
  // blocks below to 8 blocks above them (so nothing can hang or stand
  // inside). Sections 0 and 1 hold lava and bedrock, 7 the roof.
  uint16_t air = 0xFF00;
  // Section 2 can hold basalt columns standing in the lava sea.
  int pillar = 0;
  for (int i = 0; i < 4; i ++) for (int k = 0; k < NSLOTS; k ++) if (ncol.cell[i].f[k].type == NCF_PILLAR) pillar = 1;
  for (int s = 3; s <= 6 && !pillar; s ++) {
    int y0 = s * 16, ok = 1;
    // Structure blocks, and fortress supports reaching down to the ground
    for (int n = 0; n < ncol.nrefs && ok; n ++) {
      int b[6];
      structBounds(&ncol.refs[n], b);
      if (y0 <= b[5]) ok = 0;
    }
    for (int i = 0; i < 4 * NSLOTS && ok; i ++) {
      const NFeat *f = &ncol.cell[i / NSLOTS].f[i % NSLOTS];
      int top = 0;
      if (f->type == NCF_CRIMSON || f->type == NCF_WARPED) top = f->y + f->h + 1;
      else if (f->type == NCF_FOSSIL) top = f->y + 4;
      if (top && f->y < y0 + 16 && top >= y0) ok = 0;
    }
    for (int j = (y0 >> 3) - 1; j <= (y0 >> 3) + 3 && ok; j ++) {
      for (int k = 0; k <= 4 && ok; k ++) {
        for (int i = 0; i <= 4 && ok; i ++) {
          if (latAt((cx >> 2) + i, j, (cz >> 2) + k) > 0) ok = 0;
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
    memset(chunk_section, 0, sizeof(chunk_section)); // B_air is 0
  } else {
    // Density lattice for this section, from 8 blocks below to 8 above
    int16_t lat[5][5][5]; // [level][z][x]
    int i0 = cx >> 2, k0 = cz >> 2, j0 = (cy >> 3) - 1;
    for (int j = 0; j < 5; j ++) {
      for (int k = 0; k < 5; k ++) {
        for (int i = 0; i < 5; i ++) lat[j][k][i] = latAt(i0 + i, j0 + j, k0 + k);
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
          &ncol.cell[(rx >> 3) + (rz >> 3) * 2]);

        // The client expects each run of 8 blocks reversed (see
        // buildChunkSection), hence rx ^ 7
        block_t *out = chunk_section + (rz << 4) + (rx ^ 7);
        for (int ry = 0; ry < 16; ry ++) {
          out[ry << 8] = netherBlock(x, cy + ry, z, mask, ybase, &col);
        }
      }
    }
    // Structures on top, like vanilla's structure step after the terrain
    if (ncol.nrefs) {
      NSTarget t = { cx, cy, cz, cy + 15, chunk_section, 0 };
      renderStructs(ncol.refs, ncol.nrefs, cx, cy, cz, cx + 15, cy + 15, cz + 15, &t);
      for (int i = 0; i < ncol.nrefs; i ++) {
        if (ncol.refs[i].type == NS_FORTRESS) { fixSectionFences(cx, cy, cz); break; }
      }
    }
  }

  // Apply block changes on top of terrain, like buildChunkSection
  applyBlockChanges(cx, cy, cz);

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

// Last feature cell looked up by getNetherTerrainAt, so runs of nearby
// queries (mob movement, mining) don't redo the floor searches
static struct { int gx, gz; uint32_t seed; uint8_t valid; NCell f; } last_cell;

// Terrain for Y y0 to y0 + n - 1 of column x, z: the column is set up once
static void netherColumnRun (int x, int z, int y0, int n, block_t *out) {
  refreshSeed();

  int gx = x >> 3, gz = z >> 3;
  NCell *f;
  NSRef refs_buf[4];
  const NSRef *refs;
  int nrefs;
  if (ncol.valid && ncol.seed == nseed && (x & ~15) == ncol.x && (z & ~15) == ncol.z) {
    // Inside the cached chunk column
    f = &ncol.cell[((x >> 3) & 1) + ((z >> 3) & 1) * 2];
    refs = ncol.refs;
    nrefs = ncol.nrefs;
  } else {
    if (!last_cell.valid || last_cell.gx != gx || last_cell.gz != gz || last_cell.seed != nseed) {
      computeCell(gx, gz, &last_cell.f, 1);
      last_cell.gx = gx; last_cell.gz = gz; last_cell.seed = nseed; last_cell.valid = 1;
    }
    f = &last_cell.f;
    nrefs = structsNear(x, z, x, z, refs_buf, 4);
    refs = refs_buf;
  }

  NColumn col;
  setupColumn(&col, x, z, biomeAtCell(x >> 2, z >> 2), f);
  int mask_base = -1000;
  uint32_t mask = 0;
  for (int k = 0; k < n; k ++) {
    int y = y0 + k;
    if (y < 0) { out[k] = B_bedrock; continue; }
    if (y > 127) { out[k] = B_air; continue; }
    int ybase = (y & ~7) - 8;
    if (ybase != mask_base) {
      mask = columnMask(x, z, ybase);
      mask_base = ybase;
    }
    out[k] = netherBlock(x, y, z, mask, ybase, &col);
  }
  if (nrefs) {
    int lo = y0 < 0 ? 0 : y0, hi = y0 + n - 1 > 127 ? 127 : y0 + n - 1;
    if (lo <= hi) {
      NSTarget t = { x, y0, z, hi, out, 1 };
      renderStructs(refs, nrefs, x, lo, z, x, hi, z, &t);
      if (!ns_raw) {
        for (int i = 0; i < nrefs; i ++) {
          if (refs[i].type == NS_FORTRESS) { fixColumnFences(x, z, y0, n, out); break; }
        }
      }
    }
  }
}

block_t getNetherTerrainAt (int x, int y, int z) {
  if (y < 0) return B_bedrock;
  if (y > 127) return B_air;
  block_t b;
  netherColumnRun(x, z, y, 1, &b);
  return b;
}

void getNetherTerrainColumn (int x, int z, int y0, int n, block_t *out) {
  if (y0 > 127 || y0 + n <= 0) {
    for (int k = 0; k < n; k ++) out[k] = y0 + k < 0 ? B_bedrock : B_air;
    return;
  }
  netherColumnRun(x, z, y0, n, out);
}

block_t getNetherBlockAt (int x, int y, int z) {
  if (y < 0) return B_bedrock;
  if (y < 256) {
    block_t change = getBlockChange(x, y, z);
    if (change != B_NONE) return change;
  }
  return getNetherTerrainAt(x, y, z);
}

uint8_t getNetherBiomeAt (int x, int z) {
  refreshSeed();
  return biomeAtCell(x >> 2, z >> 2);
}

int countNetherWarpedNearOrigin (uint32_t raw_seed, int stop_at) {
  // The seed as main.c hashes it at boot, then this file's own salt
  nseed = nmix((uint32_t)splitmix64(raw_seed) ^ 0x4E455448u);
  const int r = WARPED_CHECK_RADIUS, step = WARPED_CHECK_STEP;
  int count = 0;
  for (int z = -r; z <= r; z += step) {
    for (int x = -r; x <= r; x += step) {
      if (x * x + z * z > r * r) continue;
      if (biomeAtCell(x >> 2, z >> 2) == W_warped_forest && ++ count >= stop_at) goto done;
    }
  }
done:
  refreshSeed(); // back to the loaded world's
  return count;
}

void getNetherColumnBiomes (int x, int z, uint8_t out[16]) {
  refreshSeed();
  prepareNetherColumn(x & ~15, z & ~15);
  memcpy(out, ncol.biome, 16);
}

// Blocks that are safe and solid to stand on
static int isStandable (block_t b) {
  switch (b) {
    case B_air: case B_lava: case B_magma_block: case B_fire: case B_soul_fire:
    case B_crimson_roots: case B_warped_roots: case B_nether_sprouts:
    case B_crimson_fungus: case B_warped_fungus: case B_brown_mushroom: case B_red_mushroom:
    case B_weeping_vines: case B_weeping_vines_plant:
    case B_twisting_vines: case B_twisting_vines_plant:
    case B_nether_brick_fence: case B_nether_wart: case B_spawner:
    STRUCT_WEAK_SIDE_CASES
      return 0;
  }
  return !isFortressFence(b);
}

// Blocks a player can stand inside without harm
static int isClear (block_t b) {
  return b == B_air || b == B_crimson_roots || b == B_warped_roots || b == B_nether_sprouts;
}

int findNetherStandY (int x, int z) {
  // Walk down from just below the roof, keeping track of how many clear
  // blocks are above the current one
  int best = -1, best_score = 0x7FFFFFFF, clear = 0;
  for (int y = 121; y > LAVA_Y; y --) {
    block_t b = getNetherTerrainAt(x, y, z);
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

// Nearest structure of one kind to (x, z), by its start chunk's corner
// (vanilla's /locate position), among the 7x7 regions around
static int nearestStructure (int x, int z, int type, NSRef *out) {
  int crx = fdiv(x >> 4, NC_SPACING), crz = fdiv(z >> 4, NC_SPACING);
  long best = -1;
  for (int dz = -3; dz <= 3; dz ++) {
    for (int dx = -3; dx <= 3; dx ++) {
      const NCStart *s = regionStart(crx + dx, crz + dz);
      if (s->type != type) continue;
      long ddx = s->cx * 16 - x, ddz = s->cz * 16 - z, d = ddx * ddx + ddz * ddz;
      if (best < 0 || d < best) {
        best = d;
        out->cx = s->cx; out->cz = s->cz; out->type = s->type;
      }
    }
  }
  return best >= 0;
}

// /locate: the start chunk's corner, and a floor to arrive on there
// (y + 1 is clear), or the top of the structure
static int locateStructure (int x, int z, int type, int *ox, int *oy, int *oz) {
  refreshSeed();
  NSRef r;
  if (!nearestStructure(x, z, type, &r)) return 0;
  *ox = r.cx * 16; *oz = r.cz * 16;
  int y = findNetherStandY(*ox, *oz);
  if (y < 0) {
    int b[6];
    structBounds(&r, b);
    y = b[5] + 1;
  }
  *oy = y - 1;
  return 1;
}

int findNearestNetherFortress (int x, int z, int *ox, int *oy, int *oz) {
  return locateStructure(x, z, NS_FORTRESS, ox, oy, oz);
}

int findNearestNetherBastion (int x, int z, int *ox, int *oy, int *oz) {
  return locateStructure(x, z, NS_BASTION, ox, oy, oz);
}

// Chests of the structures over a 16x16 column, with their loot tables
static int structChestList (int x0, int z0, int *xs, int *ys, int *zs, uint8_t *loot, int max) {
  NSRef refs[4];
  int nr = structsNear(x0, z0, x0 + 15, z0 + 15, refs, 4), n = 0;
  for (int i = 0; i < nr && n < max; i ++) {
    if (refs[i].type == NS_BASTION) {
      n += nbChests(getBastion(refs[i].cx, refs[i].cz), x0, z0, x0 + 15, z0 + 15, xs + n, ys + n, zs + n, loot + n, max - n);
    } else {
      int32_t fc[8][4];
      int k = nfChests(getFortress(refs[i].cx, refs[i].cz), x0 >> 4, z0 >> 4, fc, max - n < 8 ? max - n : 8);
      for (int j = 0; j < k; j ++) {
        xs[n] = fc[j][0]; ys[n] = fc[j][1]; zs[n] = fc[j][2]; loot[n] = NETHER_LOOT_FORTRESS;
        n ++;
      }
    }
  }
  return n;
}

int getNetherChests (int x0, int z0, int *xs, int *ys, int *zs, int max) {
  refreshSeed();
  x0 &= ~15; z0 &= ~15;
  int cx[16], cy[16], cz[16];
  uint8_t loot[16];
  int n = structChestList(x0, z0, cx, cy, cz, loot, 16), out = 0;
  for (int i = 0; i < n && out < max; i ++) {
    // Only chests that are still there (no later piece replaced them)
    if (getNetherTerrainAt(cx[i], cy[i], cz[i]) != B_chest) continue;
    xs[out] = cx[i]; ys[out] = cy[i]; zs[out] = cz[i];
    out ++;
  }
  return out;
}

int getNetherChestLoot (int x, int y, int z) {
  refreshSeed();
  int cx[16], cy[16], cz[16];
  uint8_t loot[16];
  int n = structChestList(x & ~15, z & ~15, cx, cy, cz, loot, 16);
  for (int i = 0; i < n; i ++) {
    if (cx[i] == x && cy[i] == y && cz[i] == z) return loot[i];
  }
  return 0;
}

int getNetherFortressSpawners (int x, int z, int *xs, int *ys, int *zs, int max) {
  refreshSeed();
  NSRef refs[4];
  int nr = structsNear(x - 48, z - 48, x + 48, z + 48, refs, 4), n = 0;
  int bx[8], by[8], bz[8];
  for (int i = 0; i < nr && n < 8; i ++) {
    if (refs[i].type != NS_FORTRESS) continue;
    int c = structSlot(NS_FORTRESS, refs[i].cx, refs[i].cz);
    for (int j = 0; j < ns_info[c].nspawn && n < 8; j ++) {
      bx[n] = ns_info[c].spawn[j][0]; by[n] = ns_info[c].spawn[j][1]; bz[n] = ns_info[c].spawn[j][2];
      n ++;
    }
  }
  // Nearest first
  int out = 0;
  while (out < max && n > 0) {
    int best = 0;
    long bd = -1;
    for (int i = 0; i < n; i ++) {
      long dx = bx[i] - x, dz = bz[i] - z, d = dx * dx + dz * dz;
      if (bd < 0 || d < bd) { bd = d; best = i; }
    }
    xs[out] = bx[best]; ys[out] = by[best]; zs[out] = bz[best];
    out ++;
    n --;
    bx[best] = bx[n]; by[best] = by[n]; bz[best] = bz[n];
  }
  return out;
}

int isInsideNetherFortress (int x, int y, int z) {
  refreshSeed();
  NSRef refs[4];
  int nr = structsNear(x, z, x, z, refs, 4);
  for (int i = 0; i < nr; i ++) {
    if (refs[i].type == NS_FORTRESS && nfInsidePiece(getFortress(refs[i].cx, refs[i].cz), x, y, z)) return 1;
  }
  return 0;
}

int netherBastionPiece (int x, int z, int k, int *box) {
  refreshSeed();
  const NBastion *b = getBastion(x >> 4, z >> 4);
  if (b->n <= 0) return 0;
  int16_t pb[6];
  nbPieceBox(&b->p[k % b->n], pb);
  for (int i = 0; i < 6; i ++) box[i] = pb[i];
  return 1;
}

int isInsideNetherBastion (int x, int y, int z) {
  refreshSeed();
  NSRef refs[4];
  int nr = structsNear(x, z, x, z, refs, 4);
  for (int i = 0; i < nr; i ++) {
    if (refs[i].type == NS_BASTION && nbInsidePiece(getBastion(refs[i].cx, refs[i].cz), x, y, z)) return 1;
  }
  return 0;
}
