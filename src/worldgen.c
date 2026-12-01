#include <stdio.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "globals.h"
#include "tools.h"
#include "registries.h"
#include "procedures.h"
#include "noise.h"
#include "worldgen.h"
#include "worldgen_end.h"
#include "worldgen_nether.h"
#include "dimension.h"
#include "stronghold.h"
#include "worldstruct.h"
#include "blockstore.h"

// Chunk generation runs from IRAM, not through the flash cache. noise.c and
// worldgen.c are ~96% of a chunk's CPU time (PC profile), and from flash
// their speed depended on where the linker happened to put them: the same
// code ran 2.1-2.4x slower on the board after an unrelated 1-2.5 KB shift
// (release-28c-padtest). Code only; their constant tables stay in flash.
#ifdef ESP_PLATFORM
  #include "esp_attr.h"
  #define WG_HOT IRAM_ATTR
#else
  #define WG_HOT
#endif


/*
 * The Overworld generator, in the style of vanilla 1.21 (not its seeds).
 *
 * Every block is a pure function of the world seed and its coordinates,
 * computed with integer noise (noise.c), so the ESP32 (which asks for
 * single blocks near players) and the VM terrain proxy (which builds whole
 * chunks with this same code) agree bit for bit.
 *
 * Terrain height comes from noise fields like vanilla's: continentalness
 * (oceans, coasts, inland), erosion (flat or mountainous), weirdness (its
 * "peaks and valleys" shape, and rivers where it crosses zero) and some
 * detail. Biomes come from temperature and humidity plus that terrain, one
 * per 4x4 column cell (like vanilla's biome cells), and pick the surface,
 * plants and trees. Below the surface there are spaghetti tunnels, cheese
 * caverns and ravines, lava lakes at the bottom of caves, ores, gravel and
 * stone variety; on the surface, water and lava lakes.
 *
 * The board only evaluates blocks near players. One block costs one column
 * height (about 12 octaves of 2D noise), plus near the surface the biome
 * cell and nearby trees (a few more columns), or underground a few octaves
 * of 3D noise. Chunks are built from a per-column cache (prepareChunkColumn).
 */

#define SEA_LEVEL 63        // Y of the top water block
#define TREE_TOP 14         // trees reach at most this far above the ground
#define MAX_TERRAIN 236
#define LAVA_LEVEL 10       // caves at or below this Y are full of lava
#define TREE_REACH 3        // farthest a tree's blocks are from its trunk (X/Z)

// A fraction as Q16 (only for constants)
#define F(v) ((int32_t)((v) * 65536.0))

/* ------------------------------------------------------------ noise */

// Wavelengths and angles from a script; amplitudes are Q12
static const NoiseOctave oct_cont[3] = {
  { 26, 8, 4096, 1 }, // 2400 blocks
  { 18, 52, 2048, 2 }, // 1200 blocks
  { -74, 80, 1024, 3 }, // 600 blocks
};
static const NoiseOctave oct_eros[2] = {
  { 35, 31, 4096, 5 }, // 1400 blocks
  { -21, 91, 2048, 6 }, // 700 blocks
};
static const NoiseOctave oct_weird[2] = {
  { 64, 35, 4096, 8 }, // 900 blocks
  { 18, 145, 1638, 9 }, // 450 blocks
};
static const NoiseOctave oct_temp[3] = {
  { 13, 22, 4096, 11 }, // 2600 blocks
  { -39, 93, 1229, 12 }, // 650 blocks
  { 225, 135, 614, 13 }, // 250 blocks
};
static const NoiseOctave oct_humid[3] = {
  { 33, 4, 4096, 26 }, // 2000 blocks
  { -16, 130, 1229, 27 }, // 500 blocks
  { 223, 240, 614, 28 }, // 200 blocks
};
static const NoiseOctave oct_detail[2] = {
  { 476, 359, 4096, 15 }, // 110 blocks
  { -844, 1404, 1843, 16 }, // 40 blocks
};
static const NoiseOctave oct_ridge[2] = {
  { 263, 349, 4096, 18 }, // 150 blocks
  { -849, 687, 2048, 19 }, // 60 blocks
};
static const NoiseOctave oct_cave[2] = {
  { 754, 320, 4096, 20 }, // 80 blocks
  { 711, 1676, 2048, 21 }, // 36 blocks
};
static const NoiseOctave oct_spag[2] = {
  { 919, 179, 4096, 22 }, // 70 blocks
  { 179, 919, 4096, 23 }, // 70 blocks
};
static const NoiseOctave oct_tunnel[2] = {
  { 318, 573, 4096, 30 }, // 100 blocks
  { -263, 349, 4096, 31 }, // 150 blocks
};
static const NoiseOctave oct_ravine[2] = {
  { 184, 172, 4096, 24 }, // 260 blocks
  { -21, 107, 4096, 25 }, // 600 blocks
};

// a * b for Q16 values up to about 8 in size
WG_HOT static inline int32_t qmul (int32_t a, int32_t b) {
  return ((a >> 4) * (b >> 4)) >> 8;
}

WG_HOT static inline int32_t iabs (int32_t a) { return a < 0 ? -a : a; }

// The square of a small Q16 value (under 2^19), in Q8
WG_HOT static inline int32_t sq12 (int32_t a) { a >>= 4; return a * a; }

// 0 at v <= a, 1 (Q16) at v >= b, linear in between
#define RAMP(v, a, b) ramp_((v), F(a), F(b) - F(a), (int32_t)(268435456.0 / (F(b) - F(a))))
WG_HOT static inline int32_t ramp_ (int32_t v, int32_t a, int32_t span, int32_t inv) {
  v -= a;
  if (v <= 0) return 0;
  if (v >= span) return Q16;
  return (v * inv) >> 12;
}

// t * t * (3 - 2t), Q16
WG_HOT static inline int32_t smooth (int32_t t) {
  return qmul(qmul(t, t), 3 * Q16 - 2 * t);
}

WG_HOT static inline uint32_t seedOf (uint32_t salt) {
  return world_seed * 0x9E3779B1u + salt * 0x7F4A7C15u;
}

WG_HOT uint32_t getChunkHash (short x, short z) {

  uint8_t buf[8];
  memcpy(buf, &x, 2);
  memcpy(buf + 2, &z, 2);
  memcpy(buf + 4, &world_seed, 4);

  return splitmix64(*((uint64_t *)buf));

}

/* ---------------------------------------------------------- terrain */

typedef struct {
  int32_t c, e, aw, pv, relief, river; // Q16
  int height;
} Terrain;

// Continentalness to base height (Q8 blocks)
static const int32_t spline_c[] = {
  F(-1.5), F(-0.6), F(-0.45), F(-0.32), F(-0.24), F(-0.18), F(-0.15), F(-0.13), F(-0.11), F(-0.06), F(0.0), F(0.2), F(0.45), F(0.7), F(1.5)
};
static const int16_t spline_y[] = {
  24, 30, 36, 44, 52, 57, 61, 63, 64, 66, 68, 72, 78, 86, 98
};

WG_HOT static int32_t baseHeight8 (int32_t c) {
  int n = sizeof(spline_c) / sizeof(spline_c[0]);
  if (c <= spline_c[0]) return spline_y[0] << 8;
  for (int i = 1; i < n; i ++) {
    if (c > spline_c[i]) continue;
    int32_t span = spline_c[i] - spline_c[i - 1];
    int32_t t = ((c - spline_c[i - 1]) << 8) / (span >> 8); // Q16
    return (spline_y[i - 1] << 8) + (((spline_y[i] - spline_y[i - 1]) * t) >> 8);
  }
  return spline_y[n - 1] << 8;
}

// How much the spawn area (around 8, 8) is pulled toward gentle land, Q16:
// 1 within `inner` blocks of it, 0 from `outer` on
WG_HOT static int32_t spawnPull (int32_t x, int32_t z, int32_t inner, int32_t outer) {
  int32_t dx = x - 8, dz = z - 8;
  if (dx < -outer || dx > outer || dz < -outer || dz > outer) return 0;
  int32_t r2 = dx * dx + dz * dz;
  if (r2 >= outer * outer) return 0;
  if (r2 <= inner * inner) return Q16;
  return (int32_t)(((int64_t)(outer * outer - r2) << 16) / (outer * outer - inner * inner));
}

WG_HOT static void evalTerrain (int32_t x, int32_t z, Terrain *t) {

  uint32_t seed = seedOf(1);
  int32_t c = fbm2(oct_cont, 3, x, z, seed);
  int32_t e = fbm2(oct_eros, 2, x, z, seed);
  int32_t w = fbm2(oct_weird, 2, x, z, seed);
  // Spread each field to about the same range (standard deviation 0.4)
  c = (c * 9) >> 3;
  e = (e * 37) >> 5;
  int32_t aw = iabs((w * 5) >> 2);

  // Spawn is always on land, away from rivers and mountains. Only ever
  // pulled toward that, so it doesn't show where it's land anyway.
  // The land part fades out over a wide, ragged ring (warped by the
  // weirdness noise), so a spawn out at sea becomes a natural-looking island
  // or peninsula rather than a disc
  int32_t pull = 0;
  if (x > -400 && x < 416 && z > -400 && z < 416) {
    int32_t wx = fbm2(oct_ridge, 1, x, z, seed + 7), wz = fbm2(oct_ridge + 1, 1, x, z, seed + 7);
    pull = spawnPull(x + (wx * 90 >> 16), z + (wz * 90 >> 16), 48, 300);
  }
  if (pull) {
    pull = smooth(pull);
    if (c < F(0.05)) c += qmul(pull, F(0.05) - c);
  }
  pull = spawnPull(x, z, 24, 72);
  if (pull) {
    if (e < F(0.25)) e += qmul(pull, F(0.25) - e);
    if (aw < F(0.25)) aw += qmul(pull, F(0.25) - aw);
    else if (aw > F(0.45)) aw += qmul(pull, F(0.45) - aw);
  }

  int32_t inland = RAMP(c, -0.12, 0.25);
  int32_t relief = qmul(RAMP(-e, -0.05, 0.4), inland);
  // Peaks and valleys: 1 at |weirdness| 2/3, -1 at 0 (and 4/3)
  int32_t pv = Q16 - iabs(3 * aw - 2 * Q16);

  int32_t h8 = baseHeight8(c);
  // Gentle hills and valleys away from the mountains
  int32_t flat = Q16 - relief;
  if (pv > 0) h8 += (qmul(qmul(pv, pv), flat) * 10 * 256) >> 16;
  else h8 += (qmul(qmul(pv, inland), flat) * 3 * 256) >> 16;

  // Small hills everywhere, rougher where erosion is low
  int32_t hill8 = 2 * 256 + ((Q16 - RAMP(e, -0.2, 0.5)) * 5 >> 8) + ((relief * 12) >> 8);
  // (and a flat clearing around spawn)
  pull = spawnPull(x, z, 12, 28);
  if (pull) hill8 = qmul(hill8, Q16 - pull);
  h8 += (fbm2(oct_detail, 2, x, z, seed) * hill8) >> 16;

  // Mountains: the land rises where erosion is low, highest where
  // weirdness peaks, with ridged noise for ranges and jagged tops
  if (relief > 0) {
    int32_t r1 = Q16 - 2 * iabs(fbm2(oct_ridge, 1, x, z, seed));
    int32_t r2 = Q16 - 2 * iabs(fbm2(oct_ridge + 1, 1, x, z, seed));
    if (r1 < 0) r1 = 0;
    if (r2 < 0) r2 = 0;
    int32_t ridge = qmul(r1, r1) + (qmul(r2, r2) >> 1); // 0 to 1.5
    int32_t pvn = (pv + Q16) >> 1;                     // 0 to 1
    int32_t m = 20 * Q16 + 45 * pvn + qmul(ridge, 18 * Q16 + 32 * pvn);
    h8 += (qmul(m >> 8, relief)) ;
  }

  // Rivers, where weirdness crosses zero, fading out into the sea
  int32_t river = RAMP(aw, 0.0, 0.032);
  int32_t coast = Q16 - RAMP(c, -0.22, -0.12);
  if (coast > river) river = coast;
  if (river < Q16) {
    int32_t bed8 = 56 * 256;
    if (h8 > bed8) h8 = bed8 + (((h8 - bed8) * (smooth(river) >> 4)) >> 12);
  }

  int height = (h8 + 128) >> 8;
  if (height < 6) height = 6;
  if (height > MAX_TERRAIN) height = MAX_TERRAIN;

  t->c = c; t->e = e; t->aw = aw; t->pv = pv; t->relief = relief; t->river = river;
  t->height = height;

}

/* ----------------------------------------------------------- biomes */

// Surfaces
#define S_GRASS 0
#define S_SAND 1      // desert: sand over sandstone
#define S_BEACH 2
#define S_STONE 3
#define S_SNOW 4      // snow blocks over stone
#define S_OCEAN 5
#define S_RIVER 6
#define S_SWAMP 7
#define S_TAIGA 8     // grass with podzol
#define S_SAVANNA 9   // grass with coarse dirt
#define S_WINDSWEPT 10 // grass with bare stone

// Ground cover
#define V_NONE 0
#define V_PLAINS 1
#define V_FLOWERS 2
#define V_FOREST 3
#define V_TAIGA 4
#define V_DESERT 5
#define V_SAVANNA 6
#define V_JUNGLE 7
#define V_SWAMP 8
#define V_MEADOW 9
#define V_WATER 10    // seagrass under water, sugar cane on the shore

// Trees
#define T_NONE 0
#define T_OAK 1
#define T_BIRCH 2
#define T_SPRUCE 3
#define T_ACACIA 4
#define T_JUNGLE 5
#define T_BUSH 6
#define T_SWAMP 7

// Logs and leaves: oak unless the palette has the real ones, both of them
// (see the palette substitutions suggested in build_registries.js; villages
// use spruce and acacia logs without the leaves)
#if defined(B_birch_log) && defined(B_birch_leaves)
  #define LOG_BIRCH B_birch_log
  #define LEAVES_BIRCH B_birch_leaves
#else
  #define LOG_BIRCH B_oak_log
  #define LEAVES_BIRCH B_oak_leaves
#endif
#if defined(B_spruce_log) && defined(B_spruce_leaves)
  #define LOG_SPRUCE B_spruce_log
  #define LEAVES_SPRUCE B_spruce_leaves
#else
  #define LOG_SPRUCE B_oak_log
  #define LEAVES_SPRUCE B_oak_leaves
#endif
#if defined(B_acacia_log) && defined(B_acacia_leaves)
  #define LOG_ACACIA B_acacia_log
  #define LEAVES_ACACIA B_acacia_leaves
#else
  #define LOG_ACACIA B_oak_log
  #define LEAVES_ACACIA B_oak_leaves
#endif
#ifdef B_jungle_log
  #define LOG_JUNGLE B_jungle_log
  #define LEAVES_JUNGLE B_jungle_leaves
#else
  #define LOG_JUNGLE B_oak_log
  #define LEAVES_JUNGLE B_oak_leaves
#endif

typedef struct {
  uint8_t surface;
  uint8_t cover;
  uint8_t trees;     // chance of a tree in a 4x4 cell, out of 256
  uint8_t tree1, tree2, tree2_chance; // second kind: out of 16
  uint8_t cold;      // snow on the ground, ice on the water
} BiomeInfo;

static const BiomeInfo biome_info[W_COUNT] = {
  [W_plains] =            { S_GRASS, V_PLAINS, 5, T_OAK, T_BIRCH, 2, 0 },
  [W_mangrove_swamp] =    { S_SWAMP, V_SWAMP, 30, T_SWAMP, T_SWAMP, 0, 0 },
  [W_desert] =            { S_SAND, V_DESERT, 0, 0, 0, 0, 0 },
  [W_snowy_plains] =      { S_GRASS, V_NONE, 4, T_SPRUCE, T_SPRUCE, 0, 1 },
  [W_beach] =             { S_BEACH, V_WATER, 0, 0, 0, 0, 0 },
  [W_ocean] =             { S_OCEAN, V_WATER, 0, 0, 0, 0, 0 },
  [W_deep_ocean] =        { S_OCEAN, V_WATER, 0, 0, 0, 0, 0 },
  [W_cold_ocean] =        { S_OCEAN, V_WATER, 0, 0, 0, 0, 0 },
  [W_deep_cold_ocean] =   { S_OCEAN, V_WATER, 0, 0, 0, 0, 0 },
  [W_frozen_ocean] =      { S_OCEAN, V_NONE, 0, 0, 0, 0, 1 },
  [W_deep_frozen_ocean] = { S_OCEAN, V_NONE, 0, 0, 0, 0, 1 },
  [W_lukewarm_ocean] =    { S_OCEAN, V_WATER, 0, 0, 0, 0, 0 },
  [W_deep_lukewarm_ocean] = { S_OCEAN, V_WATER, 0, 0, 0, 0, 0 },
  [W_warm_ocean] =        { S_OCEAN, V_WATER, 0, 0, 0, 0, 0 },
  [W_river] =             { S_RIVER, V_WATER, 0, 0, 0, 0, 0 },
  [W_frozen_river] =      { S_RIVER, V_NONE, 0, 0, 0, 0, 1 },
  [W_snowy_beach] =       { S_BEACH, V_NONE, 0, 0, 0, 0, 1 },
  [W_stony_shore] =       { S_STONE, V_NONE, 0, 0, 0, 0, 0 },
  [W_forest] =            { S_GRASS, V_FOREST, 150, T_OAK, T_BIRCH, 3, 0 },
  [W_flower_forest] =     { S_GRASS, V_FLOWERS, 90, T_OAK, T_BIRCH, 2, 0 },
  [W_birch_forest] =      { S_GRASS, V_FOREST, 150, T_BIRCH, T_BIRCH, 0, 0 },
  [W_taiga] =             { S_TAIGA, V_TAIGA, 140, T_SPRUCE, T_SPRUCE, 0, 0 },
  [W_snowy_taiga] =       { S_GRASS, V_NONE, 110, T_SPRUCE, T_SPRUCE, 0, 1 },
  [W_savanna] =           { S_SAVANNA, V_SAVANNA, 14, T_ACACIA, T_OAK, 3, 0 },
  [W_savanna_plateau] =   { S_SAVANNA, V_SAVANNA, 22, T_ACACIA, T_OAK, 3, 0 },
  [W_jungle] =            { S_GRASS, V_JUNGLE, 210, T_JUNGLE, T_BUSH, 7, 0 },
  [W_sparse_jungle] =     { S_GRASS, V_JUNGLE, 60, T_JUNGLE, T_BUSH, 6, 0 },
  [W_swamp] =             { S_SWAMP, V_SWAMP, 30, T_SWAMP, T_SWAMP, 0, 0 },
  [W_meadow] =            { S_GRASS, V_MEADOW, 2, T_BIRCH, T_OAK, 8, 0 },
  [W_grove] =             { S_GRASS, V_NONE, 110, T_SPRUCE, T_SPRUCE, 0, 1 },
  [W_snowy_slopes] =      { S_SNOW, V_NONE, 0, 0, 0, 0, 1 },
  [W_frozen_peaks] =      { S_SNOW, V_NONE, 0, 0, 0, 0, 1 },
  [W_jagged_peaks] =      { S_SNOW, V_NONE, 0, 0, 0, 0, 1 },
  [W_stony_peaks] =       { S_STONE, V_NONE, 0, 0, 0, 0, 0 },
  [W_windswept_hills] =   { S_WINDSWEPT, V_PLAINS, 20, T_SPRUCE, T_OAK, 6, 0 },
};

// Vanilla's middle biomes, by temperature (rows) and humidity
static const uint8_t middle_biomes[5][5] = {
  { W_snowy_plains, W_snowy_plains, W_snowy_plains, W_snowy_taiga, W_snowy_taiga },
  { W_plains, W_plains, W_forest, W_taiga, W_taiga },
  { W_flower_forest, W_plains, W_forest, W_birch_forest, W_forest },
  { W_savanna, W_savanna, W_forest, W_sparse_jungle, W_jungle },
  { W_desert, W_desert, W_desert, W_desert, W_desert }
};

WG_HOT static uint8_t classifyBiome (const Terrain *t, int32_t temp, int32_t humid) {

  int ti = temp < F(-0.41) ? 0 : temp < F(-0.10) ? 1 : temp < F(0.15) ? 2 : temp < F(0.45) ? 3 : 4;
  int hi = humid < F(-0.34) ? 0 : humid < F(-0.10) ? 1 : humid < F(0.10) ? 2 : humid < F(0.34) ? 3 : 4;
  int h = t->height;
  uint8_t water = h < SEA_LEVEL;

  if (water && t->river < F(0.6) && t->c > F(-0.22)) return ti == 0 ? W_frozen_river : W_river;

  if (water && t->c < F(-0.16)) {
    uint8_t deep = h < 44;
    switch (ti) {
      case 0: return deep ? W_deep_frozen_ocean : W_frozen_ocean;
      case 1: return deep ? W_deep_cold_ocean : W_cold_ocean;
      case 2: return deep ? W_deep_ocean : W_ocean;
      case 3: return deep ? W_deep_lukewarm_ocean : W_lukewarm_ocean;
      default: return deep ? W_deep_lukewarm_ocean : W_warm_ocean;
    }
  }

  // Coasts
  if (t->c < F(-0.10) && h <= 64) {
    if (t->relief > F(0.3) || t->e < F(-0.45)) return W_stony_shore;
    return ti == 0 ? W_snowy_beach : W_beach;
  }

  // Mountains, by height
  if (t->relief > F(0.3)) {
    if (h >= 150) {
      if (ti <= 1) return t->pv > F(0.6) ? W_jagged_peaks : W_frozen_peaks;
      if (ti == 2) return W_jagged_peaks;
      return W_stony_peaks;
    }
    if (h >= 110) {
      if (ti <= 1) return hi >= 3 ? W_grove : W_snowy_slopes;
      if (ti == 2) return hi >= 3 ? W_grove : W_meadow;
      return ti == 3 ? W_savanna_plateau : W_desert;
    }
    if (h >= 88 && t->e < F(-0.25) && ti <= 2) return W_windswept_hills;
  }

  if ((ti == 2 || ti == 3) && hi >= 3 && t->e > F(0.3) && h <= 67) return W_swamp;

  return middle_biomes[ti][hi];

}

typedef struct {
  uint8_t biome;
  uint8_t height;
} CellInfo;

WG_HOT static void evalBiome (int32_t x, int32_t z, Terrain *t, CellInfo *out) {
  uint32_t seed = seedOf(2);
  int32_t temp = (fbm2(oct_temp, 3, x, z, seed) * 5) >> 2;
  int32_t humid = (fbm2(oct_humid, 3, x, z, seed) * 5) >> 2;
  out->biome = classifyBiome(t, temp, humid);
  out->height = t->height;
}

// Each 4x4 column cell takes its biome from one jittered column in it
WG_HOT static inline uint32_t cellHash (int32_t cx, int32_t cz) {
  return hash3i(cx, 0x5EED, cz, world_seed);
}

/* ----------------------------------------------------- column cache */

// Heights and biome cells of the chunk column last prepared (the cells
// include a ring around it, for trees reaching in), plus a memo of the
// last few columns and cells evaluated outside of it (players and mobs ask
// about the same few columns over and over). Every value is the same as
// computing it again. It's all for one world seed: the VM proxy switches
// between worlds.
#define MEMO_COLUMNS 4
#define MEMO_CELLS 4
static struct {
  uint32_t seed;
  int32_t x0, z0;          // the chunk column's corner
  uint8_t valid;           // the chunk column is prepared
  uint8_t max_y;
  uint8_t height[256];     // [z * 16 + x]
  CellInfo cells[6 * 6];   // cells -1 to 4 around the chunk's 4x4
  int32_t mx[MEMO_COLUMNS], mz[MEMO_COLUMNS];
  int16_t mcx[MEMO_CELLS], mcz[MEMO_CELLS];
  CellInfo mcell[MEMO_CELLS];
  uint8_t mh[MEMO_COLUMNS];
  uint8_t mvalid;          // bits 0-3: columns, 4-7: cells
  uint8_t mnext;           // bits 0-1: next column slot, 2-3: next cell slot
} wg;

WG_HOT static inline void wgCheckSeed (void) {
  if (wg.seed == world_seed) return;
  wg.seed = world_seed;
  wg.valid = 0;
  wg.mvalid = 0;
}

WG_HOT static int columnHeight (int32_t x, int32_t z) {
  wgCheckSeed();
  if (wg.valid && (uint32_t)(x - wg.x0) < 16 && (uint32_t)(z - wg.z0) < 16) return wg.height[((z - wg.z0) << 4) + (x - wg.x0)];
  for (int k = 0; k < MEMO_COLUMNS; k ++) {
    if ((wg.mvalid & (1 << k)) && wg.mx[k] == x && wg.mz[k] == z) return wg.mh[k];
  }
  Terrain t;
  evalTerrain(x, z, &t);
  int k = wg.mnext & 3;
  wg.mnext = (wg.mnext & ~3) | ((k + 1) & 3);
  wg.mx[k] = x; wg.mz[k] = z; wg.mh[k] = (uint8_t)t.height;
  wg.mvalid |= 1 << k;
  return t.height;
}

WG_HOT static inline void cellSample (int32_t cx, int32_t cz, uint32_t hc, int32_t *px, int32_t *pz) {
  *px = cx * 4 + (int32_t)(hc & 3);
  *pz = cz * 4 + (int32_t)((hc >> 2) & 3);
}

WG_HOT static void evalCell (int32_t cx, int32_t cz, CellInfo *out) {
  int32_t px, pz;
  cellSample(cx, cz, cellHash(cx, cz), &px, &pz);
  Terrain t;
  evalTerrain(px, pz, &t);
  evalBiome(px, pz, &t, out);
}

WG_HOT static void cellInfo (int32_t cx, int32_t cz, CellInfo *out) {
  wgCheckSeed();
  if (wg.valid) {
    int32_t i = cx - (wg.x0 >> 2) + 1, j = cz - (wg.z0 >> 2) + 1;
    if ((uint32_t)i < 6 && (uint32_t)j < 6) { *out = wg.cells[j * 6 + i]; return; }
  }
  for (int k = 0; k < MEMO_CELLS; k ++) {
    if ((wg.mvalid & (16 << k)) && wg.mcx[k] == cx && wg.mcz[k] == cz) { *out = wg.mcell[k]; return; }
  }
  evalCell(cx, cz, out);
  if (cx < -32768 || cx > 32767 || cz < -32768 || cz > 32767) return;
  int k = (wg.mnext >> 2) & 3;
  wg.mnext = (wg.mnext & 3) | (((k + 1) & 3) << 2);
  wg.mcx[k] = (int16_t)cx; wg.mcz[k] = (int16_t)cz; wg.mcell[k] = *out;
  wg.mvalid |= 16 << k;
}

WG_HOT static inline uint8_t cellBiome (int32_t x, int32_t z) {
  CellInfo ci;
  cellInfo(x >> 2, z >> 2, &ci);
  return ci.biome;
}

/* ---------------------------------------------------------- surface */

WG_HOT static inline uint32_t columnHash (int32_t x, int32_t z, uint32_t salt) {
  return hash3i(x, (int32_t)salt, z, world_seed);
}

// The ground block `depth` blocks below the top (0) of a dry column, or
// 0 for stone (and what's in it)
WG_HOT static block_t landSurface (int32_t x, int32_t z, int h, uint8_t biome, int depth) {
  const BiomeInfo *bi = &biome_info[biome];
  uint32_t r = columnHash(x, z, 11);
  int soil = 3 + (int)(r & 1);
  switch (bi->surface) {
    case S_SAND:
      if (depth < 4) return B_sand;
      if (depth < 7 + (int)(r & 1)) return B_sandstone;
      return 0;
    case S_BEACH:
    case S_RIVER:
    case S_OCEAN:
      if (depth < 4) return B_sand;
      if (depth < 5) return B_sandstone;
      return 0;
    case S_STONE:
      return 0;
    case S_SNOW:
      if (depth < 2 && (biome != W_jagged_peaks || depth == 0)) return B_snow_block;
      return 0;
    default: break;
  }
  // Bare rock above the tree line, snow above that
  if (h >= 168 + (int)((r >> 4) & 7)) return depth == 0 && h >= 176 ? B_snow_block : 0;
  if (depth >= soil) return 0;
  if (depth > 0) return B_dirt;
  if (bi->cold) return B_snowy_grass_block;
  uint32_t p = (r >> 8) & 255;
  switch (bi->surface) {
    case S_TAIGA:
      if (p < 64) return B_podzol;
      if (p < 80) return B_coarse_dirt;
      break;
    case S_SAVANNA:
      if (p < 26) return B_coarse_dirt;
      break;
    case S_WINDSWEPT: {
      // Patches of bare stone, more of them higher up
      uint32_t q = columnHash(x >> 2, z >> 2, 12) & 255;
      if ((int)q < (h - 70) * 4) return 0;
      break;
    }
    default: break;
  }
  return B_grass_block;
}

// The floor of a column under water
WG_HOT static block_t waterFloor (int32_t x, int32_t z, int h, uint8_t biome, int depth) {
  const BiomeInfo *bi = &biome_info[biome];
  uint32_t r = columnHash(x, z, 13);
  if (depth >= 3 + (int)(r & 1)) return 0;
  uint32_t p = (r >> 8) & 255;
  // Clay patches in shallow water, shared by neighboring columns
  if (h >= 54 && (columnHash(x >> 2, z >> 2, 14) & 15) == 0 && depth < 2) return B_clay;
  switch (bi->surface) {
    case S_OCEAN:
      if (biome == W_warm_ocean || biome == W_lukewarm_ocean || biome == W_deep_lukewarm_ocean) return B_sand;
      if (h < 50 || bi->cold) return p < 200 ? B_gravel : B_sand;
      return p < 180 ? B_sand : B_gravel;
    case S_RIVER:
      return p < 170 ? B_sand : B_gravel;
    case S_SWAMP:
      return depth == 0 && p < 40 ? B_clay : B_dirt;
    case S_SAND: case S_BEACH:
      return B_sand;
    default:
      if (depth == 0) return p < 150 ? B_dirt : p < 220 ? B_sand : B_gravel;
      return B_dirt;
  }
}

WG_HOT static uint8_t isSoil (block_t b) {
  return b == B_grass_block || b == B_snowy_grass_block || b == B_podzol || b == B_coarse_dirt || b == B_dirt;
}

/* ------------------------------------------------------------ lakes */

// Surface lakes (water or lava) and underground lava pools, at most one of
// each per 64x64 area. Returns 0 if the lake doesn't reach x, z.
typedef struct {
  int32_t x, z;
  int rx, rz;
  uint8_t lava;
} Lake;

WG_HOT static uint8_t lakeCandidate (int32_t x, int32_t z, Lake *lk) {
  int32_t lx = x >> 6, lz = z >> 6;
  uint32_t hl = hash3i(lx, 0x1A4E, lz, world_seed);
  uint32_t kind = hl & 15;
  if (kind > 2) return 0;
  lk->lava = kind == 0;
  lk->x = lx * 64 + 12 + (int32_t)((hl >> 4) & 31) + (int32_t)((hl >> 9) & 7);
  lk->z = lz * 64 + 12 + (int32_t)((hl >> 12) & 31) + (int32_t)((hl >> 17) & 7);
  lk->rx = 4 + (int)((hl >> 20) & 3);
  lk->rz = 4 + (int)((hl >> 22) & 3);
  int32_t dx = x - lk->x, dz = z - lk->z;
  if (dx < -lk->rx || dx > lk->rx || dz < -lk->rz || dz > lk->rz) return 0;
  // Keep spawn dry
  if (lk->x > -40 && lk->x < 56 && lk->z > -40 && lk->z < 56) return 0;
  return 1;
}

// 0 to 256 inside the lake's (slightly ragged) outline, more outside
WG_HOT static int lakeDistance (int32_t x, int32_t z, const Lake *lk) {
  int32_t dx = x - lk->x, dz = z - lk->z;
  int n = (int)((dx * dx * 256) / (lk->rx * lk->rx) + (dz * dz * 256) / (lk->rz * lk->rz));
  return n + (int)(columnHash(x, z, 15) & 63) - 32;
}

// The lake level (Y of the top liquid block + 1) at x, z, or -1 if there's
// no lake there. Needs the column's own height h.
WG_HOT static int lakeLevel (int32_t x, int32_t z, int h, Lake *lk, int *depth) {
  if (!lakeCandidate(x, z, lk)) return -1;
  int n = lakeDistance(x, z, lk);
  if (n > 256) return -1;
  if (structClaims(lk->x, lk->z)) return -1;
  int lh = columnHeight(lk->x, lk->z);
  if (lh < 64 || lh > 140 || h > lh + 4 || h < lh - 4) return -1;
  uint8_t biome = cellBiome(lk->x, lk->z);
  uint8_t surf = biome_info[biome].surface;
  if (surf == S_OCEAN || surf == S_RIVER || surf == S_BEACH || surf == S_SNOW) return -1;
  if (!lk->lava && surf == S_SAND) return -1;
  *depth = 1 + ((256 - (n < 0 ? 0 : n)) * 3 >> 8);
  return lh;
}

/* ------------------------------------------------------------ trees */

// The block of a tree whose trunk is at dx = dz = 0 with its lowest log
// at dy = 0, or 0 where it has none. x, y, z (the world position) only
// pick which leaf corners are left out.
WG_HOT static block_t treeBlock (uint8_t type, uint32_t hs, int dx, int dy, int dz, int32_t x, int32_t y, int32_t z) {
  int adx = dx < 0 ? -dx : dx, adz = dz < 0 ? -dz : dz;
  if (dy < 0) return 0;
  block_t log = B_oak_log, leaves = B_oak_leaves;
  int th;
  switch (type) {
    case T_SPRUCE: {
      th = 6 + (int)(hs % 4);
      if (adx == 0 && adz == 0 && dy < th) return LOG_SPRUCE;
      int k = th + 1 - dy; // 0 at the tip
      if (k < 0 || dy < 2 + (int)((hs >> 4) & 1)) return 0;
      int r = k == 0 ? 0 : k == 1 ? 1 : (k & 1) ? 1 : 2;
      if (k >= 6 && !(k & 1)) r = 2;
      if (adx > r || adz > r) return 0;
      if (r > 0 && adx == r && adz == r) return 0;
      if (k == 1 && adx + adz > 1) return 0;
      return LEAVES_SPRUCE;
    }
    case T_ACACIA: {
      th = 5 + (int)(hs % 3);
      int dir = (int)((hs >> 4) & 3);
      int ox = dir == 0 ? 1 : dir == 1 ? -1 : 0, oz = dir == 2 ? 1 : dir == 3 ? -1 : 0;
      // The trunk leans over by one block near the top
      if (dy < th) {
        int o = dy < th - 2 ? 0 : 1;
        if (dx == o * ox && dz == o * oz) return LOG_ACACIA;
      }
      int cx = dx - ox, cz = dz - oz;
      int acx = cx < 0 ? -cx : cx, acz = cz < 0 ? -cz : cz;
      if (dy == th) {
        if (acx > 2 || acz > 2 || (acx == 2 && acz == 2)) return 0;
        if (acx + acz == 3 && (hash3i(x, y, z, world_seed) & 1)) return 0;
        return LEAVES_ACACIA;
      }
      if (dy == th + 1) {
        if (acx > 1 || acz > 1 || (acx == 1 && acz == 1)) return 0;
        return LEAVES_ACACIA;
      }
      return 0;
    }
    case T_BUSH: {
      if (dy == 0 && adx == 0 && adz == 0) return LOG_JUNGLE;
      int r = dy == 0 ? 2 : dy == 1 ? 1 : -1;
      if (r < 0 || adx > r || adz > r) return 0;
      if (adx == r && adz == r && (r == 1 || (hash3i(x, y, z, world_seed) & 1))) return 0;
      return LEAVES_JUNGLE;
    }
    case T_BIRCH: th = 5 + (int)(hs % 3); log = LOG_BIRCH; leaves = LEAVES_BIRCH; break;
    case T_JUNGLE: th = 7 + (int)(hs % 5); log = LOG_JUNGLE; leaves = LEAVES_JUNGLE; break;
    case T_SWAMP: th = 4 + (int)(hs % 2); break;
    default: th = 4 + (int)(hs % 3); break;
  }
  // Vanilla's blob foliage: two wide layers and two narrow ones at the top
  if (adx == 0 && adz == 0 && dy < th) return log;
  int k = th - dy;
  if (k < 0 || k > 3) return 0;
  int r = k <= 1 ? 1 : (type == T_SWAMP ? 3 : 2);
  if (adx > r || adz > r) return 0;
  if (adx == r && adz == r) {
    if (k == 0) return 0;
    if (hash3i(x, y, z, world_seed) & 1) return 0;
  }
  return leaves;
}

WG_HOT static int treeReach (uint8_t type) {
  return type == T_ACACIA || type == T_SWAMP ? 3 : 2;
}

// The tree (log or leaves) at x, y, z, or 0. Only called above the ground.
WG_HOT static block_t treeAt (int32_t x, int32_t y, int32_t z, uint8_t biome) {
  int32_t cx = x >> 2, cz = z >> 2;
  block_t found = 0;
  // Each candidate costs a column, so only look as far as this biome's
  // own trees reach (wider trees next door get cut off, very rarely)
  const BiomeInfo *own = &biome_info[biome];
  int far = (own->trees && (treeReach(own->tree1) > 2 || treeReach(own->tree2) > 2)) ? TREE_REACH : 2;
  for (int j = -1; j <= 1; j ++) {
    for (int i = -1; i <= 1; i ++) {
      uint32_t hc = cellHash(cx + i, cz + j);
      if (((hc >> 8) & 255) >= 210) continue; // no biome has more trees
      int32_t px, pz;
      cellSample(cx + i, cz + j, hc, &px, &pz);
      int32_t dx = x - px, dz = z - pz;
      if (dx < -far || dx > far || dz < -far || dz > far) continue;
      // Keep the spawn clearing clear
      if (px > -6 && px < 22 && pz > -6 && pz < 22) continue;
      CellInfo ci;
      cellInfo(cx + i, cz + j, &ci);
      const BiomeInfo *bi = &biome_info[ci.biome];
      if (((hc >> 8) & 255) >= bi->trees) continue;
      if (ci.height < SEA_LEVEL || ci.height > 190) continue;
      int dy = y - ci.height - 1;
      if (dy < 0 || dy > TREE_TOP) continue;
      uint8_t type = ((hc >> 16) & 15) < bi->tree2_chance ? bi->tree2 : bi->tree1;
      int reach = treeReach(type);
      if (dx < -reach || dx > reach || dz < -reach || dz > reach) continue;
      if (!isSoil(landSurface(px, pz, ci.height, ci.biome, 0))) continue;
      if (structClaims(px, pz)) continue;
      Lake lk;
      if (lakeCandidate(px, pz, &lk) && lakeDistance(px, pz, &lk) <= 320) continue;
      block_t b = treeBlock(type, hc >> 20, dx, dy, dz, x, y, z);
      if (b == 0) continue;
      if (b == B_oak_log || b == LOG_BIRCH || b == LOG_SPRUCE || b == LOG_ACACIA || b == LOG_JUNGLE) return b;
      found = b;
    }
  }
  return found;
}

/* ------------------------------------------------------- vegetation */

static const block_t flowers[] = {
  B_dandelion, B_poppy, B_dandelion, B_poppy, B_azure_bluet, B_oxeye_daisy, B_cornflower, B_red_tulip,
  B_orange_tulip, B_white_tulip, B_pink_tulip, B_allium, B_lily_of_the_valley, B_dandelion, B_poppy, B_cornflower
};

// What grows on top of a dry column (at y = h + 1 and a little above),
// or 0 for nothing
WG_HOT static block_t coverAt (int32_t x, int32_t y, int32_t z, int h, uint8_t biome) {
  const BiomeInfo *bi = &biome_info[biome];
  uint32_t r = columnHash(x, z, 21);
  uint32_t p = r & 1023;
  int dy = y - h;
  block_t top = landSurface(x, z, h, biome, 0);

  if (bi->cover == V_DESERT || bi->surface == S_SAND) {
    if (top != B_sand) return 0;
    // Cacti, at most one per 4x4 cell and never side by side
    uint32_t hc = columnHash(x >> 2, z >> 2, 22);
    if ((hc & 7) < 2 && (x & 3) == (int32_t)((hc >> 3) % 3) && (z & 3) == (int32_t)((hc >> 5) % 3)) {
      if (dy <= 1 + (int)((hc >> 8) % 3)) return B_cactus;
      return 0;
    }
    if (dy != 1) return 0;
    if (p < 14) return B_dead_bush;
    if (p < 40) return B_short_dry_grass;
    if (p < 46) return B_tall_dry_grass;
    return 0;
  }

  // Sugar cane on the shore, next to water
  if (h == SEA_LEVEL && (p >> 4) < 6 && bi->surface != S_SNOW && !bi->cold && dy <= 1 + (int)((r >> 12) & 1) + (int)((r >> 13) & 1)) {
    if (columnHeight(x + 1, z) < SEA_LEVEL || columnHeight(x - 1, z) < SEA_LEVEL ||
        columnHeight(x, z + 1) < SEA_LEVEL || columnHeight(x, z - 1) < SEA_LEVEL) {
      if (top == B_grass_block || top == B_sand || top == B_dirt) return B_sugar_cane;
    }
  }

  if (dy != 1) return 0;
  if (bi->cold) return B_snow;
  if (x > -2 && x < 18 && z > -2 && z < 18) return 0; // the spawn clearing
  if (top != B_grass_block && top != B_podzol && top != B_coarse_dirt) return 0;
  switch (bi->cover) {
    case V_PLAINS:
      if (p < 280) return B_short_grass;
      if (p < 300) return flowers[(r >> 12) & 15];
      if (p == 301) return B_pumpkin;
      return 0;
    case V_FLOWERS:
      if (p < 220) return flowers[(columnHash(x >> 3, z >> 3, 23) + (r >> 12)) & 15];
      if (p < 420) return B_short_grass;
      return 0;
    case V_MEADOW:
      if (p < 330) return B_short_grass;
      if (p < 450) return flowers[(columnHash(x >> 3, z >> 3, 23)) & 15];
      return 0;
    case V_FOREST:
      if (p < 130) return B_short_grass;
      if (p < 150) return flowers[(r >> 12) & 15];
      if (p < 154) return B_brown_mushroom;
      return 0;
    case V_TAIGA:
      if (p < 110) return B_fern;
      if (p < 190) return B_short_grass;
      if (p < 195) return B_brown_mushroom;
      if (p < 197) return B_red_mushroom;
      if (p == 198) return B_pumpkin;
      return 0;
    case V_SAVANNA:
      if (p < 360) return B_short_grass;
      if (p < 366) return B_dandelion;
      return 0;
    case V_JUNGLE:
      if (p < 300) return B_short_grass;
      if (p < 400) return B_fern;
      if (p < 480) return B_bush;
      if (p < 490) return B_melon;
      return 0;
    case V_SWAMP:
      if (p < 100) return B_short_grass;
      if (p < 112) return B_blue_orchid;
      if (p < 118) return B_brown_mushroom;
      return 0;
    case V_WATER:
      return 0;
    default:
      return 0;
  }
}

/* -------------------------------------------------------- caves etc. */

// What's known about one column while its blocks are computed: chunk
// builds go column by column, so each of these is worked out once per
// column (and section) instead of once per block
#define COL_BIOME 1
#define COL_LAKE 2
#define COL_RAVINE 4
typedef struct {
  int32_t x, z;
  int h;
  uint8_t known;
  uint8_t biome;
  uint8_t lake_lava, lake_depth;
  int lake_level;          // -1: no lake
  int32_t ravine, ravine_n; // ravine strength (0: none) and |noise|
} Column;

WG_HOT static inline void columnInit (Column *c, int32_t x, int32_t z, int h) {
  c->x = x; c->z = z; c->h = h; c->known = 0;
}

WG_HOT static inline uint8_t colBiome (Column *c) {
  if (!(c->known & COL_BIOME)) { c->biome = cellBiome(c->x, c->z); c->known |= COL_BIOME; }
  return c->biome;
}

WG_HOT static inline int colLake (Column *c) {
  if (!(c->known & COL_LAKE)) {
    Lake lk;
    int depth = 0;
    c->lake_level = c->h >= SEA_LEVEL ? lakeLevel(c->x, c->z, c->h, &lk, &depth) : -1;
    c->lake_depth = (uint8_t)depth;
    c->lake_lava = c->lake_level >= 0 && lk.lava;
    c->known |= COL_LAKE;
  }
  return c->lake_level;
}

// Whether the cave generators hollow out x, y, z (below the surface h)
WG_HOT static uint8_t isCarved (Column *c, int32_t y) {

  int32_t x = c->x, z = c->z;
  int h = c->h;
  if (y < 1) return 0;
  // Under water (or at spawn) the ground above caves stays thick
  if (h < SEA_LEVEL && y > h - 8) return 0;
  if (x > -12 && x < 28 && z > -12 && z < 28 && y > h - 10) return 0;

  uint32_t seed = seedOf(3);

  // Ravines: long cracks where a 2D noise crosses zero, in some places
  if (!(c->known & COL_RAVINE)) {
    int32_t m = fbm2(oct_ravine + 1, 1, x, z, seed);
    c->ravine = m > F(0.42) ? RAMP(m, 0.42, 0.55) : 0;
    if (c->ravine) c->ravine_n = iabs(fbm2(oct_ravine, 1, x, z, seed));
    c->known |= COL_RAVINE;
  }
  if (c->ravine && y >= 14) {
    int top = h + 1;
    // Widest halfway up, narrow at the floor, still open at the top
    int32_t t = top > 14 ? ((y - 14) << 16) / (top - 14) : Q16;
    int32_t shape = qmul(4 * t, Q16 - t);
    if (t > F(0.5) && shape < F(0.35)) shape = F(0.35);
    int32_t width = qmul(qmul(F(0.045), c->ravine), shape);
    if (width > 0 && c->ravine_n < width) return 1;
  }

  // Spaghetti caves: tunnels where two 3D noises are both near zero (with
  // a round cross-section). Stretched sideways, so most of them wind
  // along at the same depth...
  int32_t a = y < h - 5 ? noise3(oct_tunnel, 1311, x, y, z, seed) : Q16;
  if (iabs(a) < F(0.06)) {
    int32_t b = noise3(oct_tunnel + 1, 1092, x, y, z, seed + 4);
    if (iabs(b) < F(0.06) && sq12(a) + sq12(b) < sq12(F(0.06))) return 1;
  }
  // ...and these go every which way, up to the surface (entrances)
  int32_t r = y > h - 6 ? F(0.04) : F(0.046);
  a = noise3(oct_spag, 936, x, y, z, seed);
  if (iabs(a) < r) {
    int32_t b = noise3(oct_spag + 1, 936, x, y, z, seed + 1);
    if (iabs(b) < r && sq12(a) + sq12(b) < sq12(r)) return 1;
  }

  // Cheese caves: big caverns deep down, where a 3D noise is high
  if (y < h - 12 && y < 72) {
    int32_t limit = y < 24 ? F(0.36) : F(0.36) + (y - 24) * F(0.005);
    int32_t n = noise3(oct_cave, 1638, x, y, z, seed + 2);
    if (n + F(0.45) > limit) {
      n += noise3(oct_cave + 1, 3277, x, y, z, seed + 3);
      if (n > limit) return 1;
    }
  }

  return 0;

}

// An underground lava pool in the 64x64 area of x, z (lava below its
// middle, air above), as 1 for lava, 2 for air, 0 if not there
WG_HOT static uint8_t lavaPool (int32_t x, int32_t y, int32_t z, int h) {
  int32_t lx = x >> 6, lz = z >> 6;
  uint32_t hp = hash3i(lx, 0x9001, lz, world_seed);
  if ((hp & 3) == 0) return 0;
  int32_t px = lx * 64 + 8 + (int32_t)((hp >> 2) & 47);
  int32_t pz = lz * 64 + 8 + (int32_t)((hp >> 8) & 47);
  int32_t py = 9 + (int32_t)((hp >> 14) % 30);
  int r = 3 + (int)((hp >> 20) % 3);
  int32_t dx = x - px, dz = z - pz, dy = y - py;
  if (dx < -r || dx > r || dz < -r || dz > r || dy < -2 || dy > 2) return 0;
  if (y > h - 8) return 0;
  if (dx * dx + dz * dz + dy * dy * 4 > r * r + (int)(columnHash(x, z, 31) & 3)) return 0;
  return dy <= 0 ? 1 : 2;
}

/* ------------------------------------------------------------- ores */

/*
 * Ore veins like vanilla's ore features: each chunk gets vanilla 1.21's
 * vein attempts (count, size, height distribution, discard chance on air
 * exposure), and each vein has the shape of vanilla's OreFeature: a row of
 * balls along a short line, fattest in the middle. Vanilla's underground
 * spans Y -64 to 63; ours spans about 4 to 63, so vanilla heights below
 * sea level are squeezed into ours (above it they stay as they are). The
 * attempts per chunk stay vanilla's, so a chunk holds about as much ore as
 * a vanilla chunk (in half the depth).
 *
 * A vein reaches at most 4 blocks from its origin, so a block checks the
 * veins of its chunk and of the edges of the 8 around it. The veins near
 * the 16x16x16 section last asked about are kept in a small list, and the
 * part of that list crossing the column last asked about in a smaller one.
 * Integer math only, so the board and the VM proxy agree.
 */

typedef struct {
  block_t block;
  uint8_t size;
  uint16_t discard;        // chance /256 to drop a block next to air
} OreFeature;

#define ORE_EMERALD 16
#define ORE_FEATURES 17
// Vanilla's order (the first vein to reach a block gets it). Their counts
// and heights are in ore_band_* below (tools/ore_bands.py).
static const OreFeature ore_features[ORE_FEATURES] = {
  { B_coal_ore, 17, 0 },        // ore_coal_upper: 30, uniform 136..319
  { B_coal_ore, 17, 128 },      // ore_coal_lower: 20, trapezoid 0..192
  { B_iron_ore, 9, 0 },         // ore_iron_upper: 90, trapezoid 80..384
  { B_iron_ore, 9, 0 },         // ore_iron_middle: 10, trapezoid -24..56
  { B_iron_ore, 4, 0 },         // ore_iron_small: 10, uniform -64..72
  { B_gold_ore, 9, 128 },       // ore_gold: 4, trapezoid -64..32
  { B_gold_ore, 9, 128 },       // ore_gold_lower: 0-1, uniform -64..-48
  { B_redstone_ore, 8, 0 },     // ore_redstone: 4, uniform -64..15
  { B_redstone_ore, 8, 0 },     // ore_redstone_lower: 8, trapezoid -96..-32
  { B_diamond_ore, 4, 128 },    // ore_diamond: 7, trapezoid -144..16
  { B_diamond_ore, 8, 128 },    // ore_diamond_medium: 2, uniform -64..-4
  { B_diamond_ore, 12, 179 },   // ore_diamond_large: 1/9, trapezoid -144..16
  { B_diamond_ore, 8, 256 },    // ore_diamond_buried: 4, trapezoid -144..16
  { B_lapis_ore, 7, 0 },        // ore_lapis: 2, trapezoid -32..32
  { B_lapis_ore, 7, 256 },      // ore_lapis_buried: 4, uniform -64..64
  { B_copper_ore, 10, 0 },      // ore_copper: 16, trapezoid -16..112
  { B_emerald_ore, 3, 0 },      // ore_emerald: 100, trapezoid -16..480 (mountains)
};

// sin(pi * i / 32), Q12
static const int16_t ore_sin[33] = {
  0, 401, 799, 1189, 1567, 1931, 2276, 2598, 2896, 3166, 3406, 3612, 3784, 3920, 4017, 4076,
  4096, 4076, 4017, 3920, 3784, 3612, 3406, 3166, 2896, 2598, 2276, 1931, 1567, 1189, 799, 401, 0
};

#define ORE_MAX_VEINS 72
#define ORE_MAX_COLUMN 12
static struct {
  uint32_t seed;
  int32_t cx, cz, cy;      // the section (chunk coordinates)
  uint8_t valid, n;
  uint8_t col_valid, col_n;
  int32_t col_x, col_z;
  // Veins reaching the section: origin X and Z relative to the chunk (+16,
  // 6 bits each), origin Y (8), feature (5) and direction (5)
  uint32_t vein[ORE_MAX_VEINS];
  uint8_t col_vein[ORE_MAX_COLUMN]; // veins crossing the column...
  uint8_t col_mask[ORE_MAX_COLUMN]; // ...at Y origin - 4 + bit
} ores;

WG_HOT static inline uint32_t oreHash (uint32_t a, uint32_t b) {
  a ^= b * 0x9E3779B1u;
  a ^= a >> 16; a *= 0x85EBCA6Bu;
  a ^= a >> 13; a *= 0xC2B2AE35u;
  a ^= a >> 16;
  return a;
}

// How far (X or Z) the blocks of a vein can be from its origin
WG_HOT static inline int32_t oreReach (int size) {
  return (3 * size + 23) >> 4;
}

// Generated by tools/ore_bands.py: vanilla's ore vein attempts per chunk with an
// origin in each 8-block band of our Y (x 256), and the share of each
// feature in them (cumulative, out of 32768)
static const uint16_t ore_band_attempts[32] = {
  1309, 1987, 1506, 1933, 2501, 2689, 2603, 2514, 1088, 948, 964, 1026, 1058, 1051, 1063, 1117, 1172, 1560, 1615, 1669, 1724, 1778, 1833, 1888, 1954, 2043, 2132, 2221, 2311, 2322, 2233, 814
};
static const uint16_t ore_band_mix[32][17] = {
  { 0, 0, 0, 0, 4211, 4692, 6389, 9273, 21564, 26304, 28195, 28271, 30979, 30979, 32768, 32768, 32768 },
  { 0, 0, 0, 0, 5239, 7391, 8385, 11974, 20410, 25311, 27664, 27742, 30542, 30542, 32768, 32768, 32768 },
  { 0, 0, 0, 199, 7111, 12633, 12633, 17368, 18514, 23263, 26367, 26443, 29156, 29832, 32768, 32768, 32768 },
  { 0, 0, 0, 5266, 10651, 16088, 16088, 19776, 19776, 22138, 24556, 24594, 25943, 28653, 30940, 32222, 32768 },
  { 0, 649, 649, 10486, 14648, 17403, 17403, 20254, 20254, 21045, 21155, 21168, 21620, 24534, 26302, 30837, 32768 },
  { 0, 2480, 2480, 13617, 17489, 18549, 18549, 19017, 19017, 19051, 19051, 19051, 19070, 20239, 21884, 29517, 32768 },
  { 0, 4541, 4541, 10733, 14732, 14764, 14764, 14764, 14764, 14764, 14764, 14764, 14764, 14800, 16498, 27908, 32768 },
  { 0, 6753, 6753, 7845, 11986, 11986, 11986, 11986, 11986, 11986, 11986, 11986, 11986, 11986, 13745, 26180, 32768 },
  { 0, 8984, 8984, 8984, 13488, 13488, 13488, 13488, 13488, 13488, 13488, 13488, 13488, 13488, 13727, 24359, 32768 },
  { 0, 11510, 11510, 11510, 12156, 12156, 12156, 12156, 12156, 12156, 12156, 12156, 12156, 12156, 12156, 22208, 32768 },
  { 0, 12503, 13708, 13708, 13708, 13708, 13708, 13708, 13708, 13708, 13708, 13708, 13708, 13708, 13708, 21484, 32768 },
  { 0, 12858, 16000, 16000, 16000, 16000, 16000, 16000, 16000, 16000, 16000, 16000, 16000, 16000, 16000, 21324, 32768 },
  { 0, 12607, 17606, 17606, 17606, 17606, 17606, 17606, 17606, 17606, 17606, 17606, 17606, 17606, 17606, 20849, 32768 },
  { 0, 11610, 18610, 18610, 18610, 18610, 18610, 18610, 18610, 18610, 18610, 18610, 18610, 18610, 18610, 19940, 32768 },
  { 0, 10396, 19252, 19252, 19252, 19252, 19252, 19252, 19252, 19252, 19252, 19252, 19252, 19252, 19252, 19282, 32768 },
  { 0, 8875, 19154, 19154, 19154, 19154, 19154, 19154, 19154, 19154, 19154, 19154, 19154, 19154, 19154, 19154, 32768 },
  { 0, 7488, 19049, 19049, 19049, 19049, 19049, 19049, 19049, 19049, 19049, 19049, 19049, 19049, 19049, 19049, 32768 },
  { 7013, 11905, 21910, 21910, 21910, 21910, 21910, 21910, 21910, 21910, 21910, 21910, 21910, 21910, 21910, 21910, 32768 },
  { 6776, 10796, 21741, 21741, 21741, 21741, 21741, 21741, 21741, 21741, 21741, 21741, 21741, 21741, 21741, 21741, 32768 },
  { 6555, 9759, 21583, 21583, 21583, 21583, 21583, 21583, 21583, 21583, 21583, 21583, 21583, 21583, 21583, 21583, 32768 },
  { 6347, 8788, 21435, 21435, 21435, 21435, 21435, 21435, 21435, 21435, 21435, 21435, 21435, 21435, 21435, 21435, 32768 },
  { 6152, 7877, 21296, 21296, 21296, 21296, 21296, 21296, 21296, 21296, 21296, 21296, 21296, 21296, 21296, 21296, 32768 },
  { 5969, 7020, 21165, 21165, 21165, 21165, 21165, 21165, 21165, 21165, 21165, 21165, 21165, 21165, 21165, 21165, 32768 },
  { 5796, 6212, 21042, 21042, 21042, 21042, 21042, 21042, 21042, 21042, 21042, 21042, 21042, 21042, 21042, 21042, 32768 },
  { 5601, 5610, 20995, 20995, 20995, 20995, 20995, 20995, 20995, 20995, 20995, 20995, 20995, 20995, 20995, 20995, 32768 },
  { 5357, 5357, 21083, 21083, 21083, 21083, 21083, 21083, 21083, 21083, 21083, 21083, 21083, 21083, 21083, 21083, 32768 },
  { 5132, 5132, 21167, 21167, 21167, 21167, 21167, 21167, 21167, 21167, 21167, 21167, 21167, 21167, 21167, 21167, 32768 },
  { 4926, 4926, 21244, 21244, 21244, 21244, 21244, 21244, 21244, 21244, 21244, 21244, 21244, 21244, 21244, 21244, 32768 },
  { 4735, 4735, 21316, 21316, 21316, 21316, 21316, 21316, 21316, 21316, 21316, 21316, 21316, 21316, 21316, 21316, 32768 },
  { 4712, 4712, 21324, 21324, 21324, 21324, 21324, 21324, 21324, 21324, 21324, 21324, 21324, 21324, 21324, 21324, 32768 },
  { 4901, 4901, 21254, 21254, 21254, 21254, 21254, 21254, 21254, 21254, 21254, 21254, 21254, 21254, 21254, 21254, 32768 },
  { 5040, 5040, 21202, 21202, 21202, 21202, 21202, 21202, 21202, 21202, 21202, 21202, 21202, 21202, 21202, 21202, 32768 },
};

// Lists the veins that reach section cx, cy, cz (chunk coordinates). The
// attempts are drawn per 8x8 quarter chunk and 8-block band of Y, so only
// the quarters within reach of the chunk and the bands within reach of the
// section need drawing (vanilla's per-chunk attempt counts and heights on
// average, without drawing all of a chunk's 300 or so attempts).
WG_HOT static void oreSection (int32_t cx, int32_t cz, int32_t cy) {

  ores.seed = world_seed;
  ores.cx = cx; ores.cz = cz; ores.cy = cy;
  ores.valid = 1;
  ores.col_valid = 0;
  int n = 0;
  // A vein covers Y origin - 4 to origin + 1
  int32_t ylo = cy * 16 - 1, yhi = cy * 16 + 19;
  int32_t b0 = ylo < 0 ? 0 : ylo >> 3, b1 = yhi >> 3;
  if (b1 > 31) b1 = 31;

  for (int32_t b = b0; b <= b1; b ++) {
    uint32_t t = ore_band_attempts[b] >> 2; // per quarter chunk, x 256
    if (!t) continue;
    const uint16_t *mix = ore_band_mix[b];
    // Quarters from 8 blocks before the chunk to 8 after it (veins reach
    // 4 blocks at most)
    for (int32_t qz = -8; qz <= 16; qz += 8) for (int32_t qx = -8; qx <= 16; qx += 8) {
      int32_t ax = (cx * 16 + qx) >> 3, az = (cz * 16 + qz) >> 3;
      uint32_t qh = oreHash((uint32_t)ax * 0x632BE5ABu ^ (uint32_t)az * 0x85157AF5u, world_seed ^ (uint32_t)b * 0x01000193u ^ 0x0E5Eu);
      int count = (int)(t >> 8) + ((qh & 255) < (t & 255));
      for (int i = 0; i < count; i ++) {
        uint32_t h = oreHash(qh, (uint32_t)i + 1);
        int32_t y = b ? b * 8 + (int32_t)((h >> 15) & 7) : 4 + (int32_t)((h >> 15) & 3);
        if (y < ylo || y > yhi) continue;
        uint32_t r = h & 0x7FFF;
        int f = 0;
        while (r >= mix[f]) f ++;
        int32_t reach = oreReach(ore_features[f].size);
        int32_t x = qx + (int32_t)((h >> 18) & 7), z = qz + (int32_t)((h >> 21) & 7);
        if (x + reach < 0 || x - reach > 15 || z + reach < 0 || z - reach > 15) continue;
        if (n == ORE_MAX_VEINS) goto full;
        ores.vein[n ++] = (uint32_t)(x + 16) | (uint32_t)(z + 16) << 6 | (uint32_t)y << 12 | (uint32_t)f << 20 | ((h >> 24) & 31) << 25;
      }
    }
  }
full:
  ores.n = (uint8_t)n;

}

// Which of the 6 blocks from origin Y - 4 up the vein fills in column x, z
WG_HOT static uint8_t oreVeinMask (uint32_t v, int32_t x, int32_t z) {

  const OreFeature *of = &ore_features[(v >> 20) & 31];
  int size = of->size;
  int32_t ox = ores.cx * 16 + (int32_t)(v & 63) - 16;
  int32_t oz = ores.cz * 16 + (int32_t)((v >> 6) & 63) - 16;
  int32_t oy = (int32_t)((v >> 12) & 255);
  int a = (int)((v >> 25) & 31);
  int32_t sn = ore_sin[a], cs = a <= 16 ? ore_sin[16 - a] : -ore_sin[a - 16];

  // Vanilla's shape (Q8 blocks): `size` balls along a line of length
  // size / 4, from Y origin - 2 to origin, radius 0.5 to size / 16 + 0.5
  int32_t gx = (sn * size) >> 7, gz = (cs * size) >> 7;
  int32_t px = x * 256 + 128, pz = z * 256 + 128;
  // Quick test against the box around the line (in its direction)
  int32_t wx = px - ox * 256, wz = pz - oz * 256;
  int32_t rmax = size * 16 + 128;
  int32_t along = (wx * sn + wz * cs) >> 12, across = (wx * cs - wz * sn) >> 12;
  if (iabs(across) >= rmax || iabs(along) >= size * 32 + rmax) return 0;
  int32_t x1 = ox * 256 + gx, z1 = oz * 256 + gz;
  int32_t ddx = -2 * gx, ddz = -2 * gz;
  uint32_t s = oreHash((uint32_t)ox * 0x9E3779B1u ^ (uint32_t)oz * 0x85EBCA77u, (v >> 12) ^ world_seed);
  int32_t y1 = (oy - 2 + (int32_t)(s % 3)) * 256;
  int32_t ddy = ((oy - 2 + (int32_t)((s / 3) % 3)) * 256) - y1;
  int32_t row0 = (oy - 4) * 256 + 128;

  // Steps from one ball to the next, x 256
  int32_t inv = 65536 / size;
  int32_t sx = (ddx * inv) >> 8, sz = (ddz * inv) >> 8, sy = (ddy * inv) >> 8, ss = (32 * inv) >> 8;
  int32_t ax = 0, az = 0, ay = 0, as = 0;
  uint8_t mask = 0;
  uint32_t r8 = 0;
  for (int k = 0; k < size; k ++, ax += sx, az += sz, ay += sy, as += ss) {
    if ((k & 3) == 0) r8 = oreHash(s, (uint32_t)k);
    int32_t u = (int32_t)(r8 & 255) * size >> 4;
    r8 >>= 8;
    int32_t r = ((((ore_sin[as >> 8] + 4096) * u) >> 12) + 256) >> 1;
    int32_t r2 = r * r;
    int32_t ex = px - x1 - (ax >> 8), ez = pz - z1 - (az >> 8);
    int32_t d2 = ex * ex + ez * ez;
    if (d2 >= r2) continue;
    int32_t ey = row0 - y1 - (ay >> 8);
    for (int j = 0; j < 6; j ++, ey += 256) {
      if (d2 + ey * ey < r2) mask |= (uint8_t)(1 << j);
    }
  }
  return mask;

}

WG_HOT static uint8_t isMountain (uint8_t biome) {
  switch (biome) {
    case W_jagged_peaks: case W_frozen_peaks: case W_stony_peaks: case W_grove:
    case W_snowy_slopes: case W_meadow: case W_windswept_hills:
      return 1;
    default:
      return 0;
  }
}

// Whether a block next to x, y, z is air, for vanilla's discard chance.
// The neighbors are judged with this column's height, which is close
// enough and keeps this cheap (ore blocks are rare anyway).
WG_HOT static uint8_t oreExposed (int32_t x, int32_t y, int32_t z, int h) {
  static const int8_t d[6][3] = { {0,1,0}, {0,-1,0}, {1,0,0}, {-1,0,0}, {0,0,1}, {0,0,-1} };
  for (int k = 0; k < 6; k ++) {
    int32_t nx = x + d[k][0], ny = y + d[k][1], nz = z + d[k][2];
    if (ny > h) {
      if (h >= SEA_LEVEL || ny > SEA_LEVEL) return 1;
      continue;
    }
    Column c;
    columnInit(&c, nx, nz, h);
    if (ny > LAVA_LEVEL && isCarved(&c, ny)) return 1;
    if (lavaPool(nx, ny, nz, h) == 2) return 1;
  }
  return 0;
}

// The ore at x, y, z (stone that isn't carved out), or 0
WG_HOT static block_t oreAt (int32_t x, int32_t y, int32_t z, int h) {

  int32_t cx = x >> 4, cz = z >> 4, cy = y >> 4;
  if (!ores.valid || ores.seed != world_seed || ores.cx != cx || ores.cz != cz || ores.cy != cy) oreSection(cx, cz, cy);
  if (!ores.col_valid || ores.col_x != x || ores.col_z != z) {
    int n = 0;
    int32_t rx = x - cx * 16 + 16, rz = z - cz * 16 + 16;
    for (int i = 0; i < ores.n && n < ORE_MAX_COLUMN; i ++) {
      uint32_t v = ores.vein[i];
      int32_t reach = oreReach(ore_features[(v >> 20) & 31].size);
      int32_t ex = rx - (int32_t)(v & 63), ez = rz - (int32_t)((v >> 6) & 63);
      if (ex < -reach || ex > reach || ez < -reach || ez > reach) continue;
      uint8_t mask = oreVeinMask(v, x, z);
      if (!mask) continue;
      ores.col_vein[n] = (uint8_t)i;
      ores.col_mask[n ++] = mask;
    }
    ores.col_n = (uint8_t)n;
    ores.col_x = x; ores.col_z = z;
    ores.col_valid = 1;
  }

  // The first feature in vanilla's order wins
  int best = ORE_FEATURES;
  int8_t exposed = -1;
  for (int i = 0; i < ores.col_n; i ++) {
    uint32_t v = ores.vein[ores.col_vein[i]];
    int32_t j = y - ((int32_t)((v >> 12) & 255) - 4);
    int f = (int)((v >> 20) & 31);
    if (f >= best || (uint32_t)j >= 6 || !(ores.col_mask[i] & (1 << j))) continue;
    const OreFeature *of = &ore_features[f];
    if (f == ORE_EMERALD && !isMountain(cellBiome(ores.cx * 16 + (int32_t)(v & 63) - 16, ores.cz * 16 + (int32_t)((v >> 6) & 63) - 16))) continue;
    if (of->discard && (hash3i(x, y, z, world_seed ^ (uint32_t)f) & 255) < of->discard) {
      if (exposed < 0) exposed = (int8_t)oreExposed(x, y, z, h);
      if (exposed) continue;
    }
    best = f;
  }
  return best < ORE_FEATURES ? ore_features[best].block : 0;

}

WG_HOT static block_t stoneAt (int32_t x, int32_t y, int32_t z, int h) {

  short mx = (short)(x >> 3), mz = (short)(z >> 3);
  uint32_t mhash = getChunkHash(mx, mz);
  int32_t rx = x & 7, rz = z & 7;

  // Gravel blobs, about three per chunk at all depths (gravel gives flint)
  uint32_t gravel = mhash * 0x9E3779B1u;
  int gy = y - (4 + (int)((gravel >> 8) & 63));
  if (gy * gy <= 5 && (gravel >> 30)) {
    int gx = rx - (2 + (int)((gravel >> 4) & 3));
    int gz = rz - (2 + (int)((gravel >> 6) & 3));
    if (gx * gx + gy * gy + gz * gz <= 2 + (int)((gravel >> 14) & 3)) return B_gravel;
  }

  // Granite, diorite, andesite and dirt blobs in half of the 8x8 areas.
  // Like vanilla, ores go into granite, diorite and andesite but not dirt.
  block_t blob_block = 0;
  uint32_t blob = mhash * 0x85EBCA77u + 0x3C6EF372u;
  if (blob & 1) {
    int by = y - (4 + (int)((blob >> 8) % 128));
    if (by * by <= 9) {
      int bx = rx - (3 + (int)((blob >> 1) & 1));
      int bz = rz - (3 + (int)((blob >> 2) & 1));
      if (bx * bx + by * by + bz * bz <= 5 + (int)((blob >> 16) & 3)) {
        switch ((blob >> 3) & 3) {
          case 0: blob_block = B_granite; break;
          case 1: blob_block = B_diorite; break;
          case 2: blob_block = B_andesite; break;
          default: return B_dirt;
        }
      }
    }
  }

  block_t ore = oreAt(x, y, z, h);
  if (ore) return ore;
  return blob_block ? blob_block : B_stone;

}

/* ------------------------------------------------------- the blocks */

// The Overworld's terrain at height y of column c
WG_HOT static block_t terrainBlock (Column *c, int32_t y) {

  int32_t x = c->x, z = c->z;
  int h = c->h;

  if (y > h) {
    if (y > h + TREE_TOP + 1 && y > SEA_LEVEL + 1) return B_air;
    uint8_t biome = colBiome(c);
    const BiomeInfo *bi = &biome_info[biome];
    if (h < SEA_LEVEL) {
      if (y < SEA_LEVEL) {
        if (y == h + 1 && h <= 60 && bi->cover == V_WATER && (columnHash(x, z, 24) & 7) < 2) return B_seagrass;
        return B_water;
      }
      if (y == SEA_LEVEL) return bi->cold ? B_ice : B_water;
      // Trees on the shore reach out over the water
      block_t tree = treeAt(x, y, z, biome);
      if (tree) return tree;
      if (y == SEA_LEVEL + 1 && bi->surface == S_SWAMP && (columnHash(x, z, 25) & 15) == 0) return B_lily_pad;
      return B_air;
    }
    // Lakes take the ground cover with them
    if (y <= h + 3 && colLake(c) >= 0) return B_air;
    block_t tree = treeAt(x, y, z, biome);
    if (tree) return tree;
    if (y > h + 3) return B_air;
    block_t cover = coverAt(x, y, z, h, biome);
    // No grass or flowers over a cave or ravine that opens at the surface
    // (vanilla carves before it decorates)
    if (cover && isCarved(c, h)) return B_air;
    return cover ? cover : B_air;
  }

  // Bedrock at the bottom
  if (y < 4) {
    if (y <= 0 || (int)(hash3i(x, y, z, world_seed) & 3) < 4 - y) return B_bedrock;
  }

  if (y >= h - 8) {
    int level = colLake(c);
    if (level >= 0) {
      if (y >= level) return B_air;
      if (y >= level - c->lake_depth) {
        if (c->lake_lava) return B_lava;
        return y == level - 1 && biome_info[colBiome(c)].cold ? B_ice : B_water;
      }
    }
  }

  if (isCarved(c, y)) return y <= LAVA_LEVEL ? B_lava : B_air;

  uint8_t pool = lavaPool(x, y, z, h);
  if (pool) return pool == 1 ? B_lava : B_air;

  int depth = h - y;
  if (depth < 8) {
    uint8_t biome = colBiome(c);
    block_t b = h < SEA_LEVEL ? waterFloor(x, z, h, biome, depth) : landSurface(x, z, h, biome, depth);
    // Beaches where an ocean or river cell reaches above the water
    if (b == 0 && h >= SEA_LEVEL && depth < 3) {
      uint8_t s = biome_info[biome].surface;
      if (s == S_OCEAN || s == S_RIVER) b = B_sand;
    }
    if (b) return b;
  }

  return stoneAt(x, y, z, h);

}

block_t getBaseTerrainAt (int x, int y, int z, int h) {
  if (y < 0) return B_bedrock;
  if (y > MAX_TERRAIN + TREE_TOP + 2) return B_air;
  Column c;
  columnInit(&c, x, z, h);
  return terrainBlock(&c, y);
}

// Terrain height (the top solid block) of the Overworld at x, z, without
// caves, lakes or block changes
WG_HOT uint8_t getHeightAt (int x, int z) {
  return (uint8_t)columnHeight(x, z);
}

WG_HOT uint8_t getOverworldBiome (int x, int z) {
  return cellBiome(x, z);
}

uint8_t isColdBiome (uint8_t biome) {
  return biome_info[biome].cold;
}

// The loaded dimension's terrain at the given coordinates, without block changes
WG_HOT block_t getTerrainBlock (int x, int y, int z) {

  if (current_dimension == DIM_the_nether) return getNetherTerrainAt(x, y, z);
  if (current_dimension == DIM_the_end) return getEndTerrainAt(x, y, z);

  if (y < 0) return B_bedrock;
  if (y > MAX_TERRAIN + TREE_TOP + 2) return B_air;

  // Natural structures over the terrain, strongholds over those
  Column c;
  columnInit(&c, x, z, columnHeight(x, z));
  block_t b = terrainBlock(&c, y);
  owStructColumn(x, z, y, 1, &b);
  return strongholdOverlay(x, y, z, b);

}

WG_HOT void getTerrainColumn (int x, int z, int y0, int n, block_t *out) {
  if (current_dimension == DIM_the_nether) {
    getNetherTerrainColumn(x, z, y0, n, out);
    return;
  }
  if (current_dimension != DIM_overworld) {
    for (int k = 0; k < n; k ++) out[k] = getTerrainBlock(x, y0 + k, z);
    return;
  }
  // Like getTerrainBlock, with the column worked out once
  Column c;
  uint8_t ready = 0;
  for (int k = 0; k < n; k ++) {
    int y = y0 + k;
    if (y < 0) { out[k] = B_bedrock; continue; }
    if (y > MAX_TERRAIN + TREE_TOP + 2) { out[k] = B_air; continue; }
    if (!ready) {
      columnInit(&c, x, z, columnHeight(x, z));
      ready = 1;
    }
    out[k] = terrainBlock(&c, y);
  }
  // Natural structures over the terrain (bedrock below y 0 and the air at
  // the top stay), strongholds over those
  int a = y0 < 0 ? 0 : y0, b = y0 + n - 1;
  if (b > MAX_TERRAIN + TREE_TOP + 2) b = MAX_TERRAIN + TREE_TOP + 2;
  if (a <= b) owStructColumn(x, z, a, b - a + 1, out + (a - y0));
  strongholdOverlayColumn(x, z, y0, n, out);
}

WG_HOT block_t getBlockAt (int x, int y, int z) {

  if (y < 0) return B_bedrock;
  // The Nether and the End end at Y 255 (block changes only store 8 bits of Y)
  if (y > 255 && current_dimension != DIM_overworld) return B_air;

  block_t block_change = getBlockChange(x, y, z);
  if (block_change != B_NONE) return block_change;

  return getTerrainBlock(x, y, z);

}

block_t chunk_section[4096];
// Sections are cleared to air with memset
_Static_assert(B_air == 0, "B_air must be 0");

// Computes the per-column data (terrain heights and biome cells) for the
// 16x16 chunk column at block coordinates cx, cz. It's the same for all 20
// sections of a column, so it's cached and only recomputed when the column
// changes. Returns the highest Y anything can be at in the column.
WG_HOT int prepareChunkColumn (int cx, int cz) {

  wgCheckSeed();
  if (wg.valid && wg.x0 == cx && wg.z0 == cz) return wg.max_y;
  wg.valid = 0;

  int max_y = SEA_LEVEL + 1;
  for (int i = 0; i < 16; i ++) {
    for (int j = 0; j < 16; j ++) {
      Terrain t;
      evalTerrain(cx + j, cz + i, &t);
      wg.height[i * 16 + j] = (uint8_t)t.height;
      if (t.height > max_y) max_y = t.height;
    }
  }
  // Each cell's biome comes from one column, which also tells where and
  // how high its tree (if any) stands
  int32_t cell_x0 = (cx >> 2) - 1, cell_z0 = (cz >> 2) - 1;
  for (int j = 0; j < 6; j ++) {
    for (int i = 0; i < 6; i ++) {
      CellInfo *ci = &wg.cells[j * 6 + i];
      evalCell(cell_x0 + i, cell_z0 + j, ci);
      if (ci->height + TREE_TOP > max_y) max_y = ci->height + TREE_TOP;
    }
  }
  int st = structMaxY(cx, cz);
  if (st > max_y) max_y = st;
  if (max_y > 255) max_y = 255;

  wg.x0 = cx;
  wg.z0 = cz;
  wg.max_y = (uint8_t)max_y;
  wg.valid = 1;
  return max_y;

}

// The biome of 4x4 cell i, j (0 to 3, X and Z) of the column last prepared
WG_HOT uint8_t getPreparedCellBiome (int i, int j) {
  return wg.cells[(j + 1) * 6 + (i + 1)].biome;
}

// Builds a 16x16x16 chunk of blocks and writes it to `chunk_section`
// Returns the biome at the origin corner of the chunk
WG_HOT uint8_t buildChunkSection (int cx, int cy, int cz) {

  int max_y = prepareChunkColumn(cx, cz);

  // Sections entirely above the terrain and the trees are pure air.
  // Most of a chunk's 20 sections are like this.
  if (cy > max_y) memset(chunk_section, 0, sizeof(chunk_section)); // B_air is 0
  else
  for (int rz = 0; rz < 16; rz ++) {
    for (int rx = 0; rx < 16; rx ++) {
      Column c;
      columnInit(&c, cx + rx, cz + rz, wg.height[rz * 16 + rx]);
      for (int dy = 0; dy < 16; dy ++) {
        // The client expects "big-endian longs", which in our case means
        // each run of 8 blocks is stored in reverse
        unsigned address = (unsigned)(rx + (rz << 4) + (dy << 8));
        chunk_section[(address & ~7u) | (7u - (address & 7u))] = terrainBlock(&c, cy + dy);
      }
    }
  }

  applyOwStructSection(cx, cy, cz);
  applyStrongholdSection(cx, cy, cz);
  applyBlockChanges(cx, cy, cz);

  return getPreparedCellBiome(0, 0);

}

// Writes block changes within the section at cx, cy, cz over the terrain
// in chunk_section
WG_HOT void applyBlockChanges (int cx, int cy, int cz) {

  // Apply block changes on top of terrain
  // This does mean that we're generating some terrain only to replace it,
  // but it's better to apply changes in one run rather than in individual
  // runs per block, as this is more expensive than terrain generation.
  // Only pages that may hold changes in this section are read
  uint64_t section = blockSectionBit(cx, cy, cz);
  int pages = blockPagesUsed();
  for (int p = 0; p < pages; p ++) {
    if (!(block_page_sections[p] & section)) continue;
    const BlockChange *page = block_pages[p];
    int n = blockPageLength(p);
    // The 14 entries after a chest hold its items, not blocks
    for (int j = 0; j < n; j += blockRecordLength(page[j].block)) {
      const BlockChange *change = &page[j];
      if (change->block == B_NONE) continue;
      // Skip blocks that behave better when sent using a block update
      if (isTorchBlock(change->block)) continue;
      #ifdef ALLOW_CHESTS
        // Chests too
        if (change->block == B_chest) continue;
      #endif
      if ( // Check if block is within this chunk section
        change->x >= cx && change->x < cx + 16 &&
        change->y >= cy && change->y < cy + 16 &&
        change->z >= cz && change->z < cz + 16
      ) {
        int dx = change->x - cx;
        int dy = change->y - cy;
        int dz = change->z - cz;
        // Same 8-block sequence reversal as before, this time 10x dirtier
        // because we're working with specific indexes.
        unsigned address = (unsigned)(dx + (dz << 4) + (dy << 8));
        unsigned index = (address & ~7u) | (7u - (address & 7u));
        chunk_section[index] = change->block;
      }
    }
  }

}

/*
 * The Nether and the End. Their chunks have 16 sections (Y 0 to 255) and
 * are built by their own generators (worldgen_nether.c, worldgen_end.c).
 */

// Builds a 16x16x16 section of the loaded Nether or End into chunk_section,
// block changes included. Returns its biome.
WG_HOT uint8_t buildDimensionSection (int cx, int cy, int cz) {
  // The Nether's generator puts block changes on top by itself
  if (current_dimension == DIM_the_nether) return buildNetherChunkSection(cx, cy, cz);
  uint8_t biome = buildEndChunkSection(cx, cy, cz);
  applyBlockChanges(cx, cy, cz);
  return biome;
}

// Bit i is set if section i (Y 16 * i to 16 * i + 15) of the 16x16 column
// at cx, cz (block coordinates) of the loaded Nether or End has no terrain
// at all. Unless players built there, those are sent as plain air.
WG_HOT uint16_t getDimensionAirSections (int cx, int cz) {
  if (current_dimension == DIM_the_nether) return getNetherAirSections(cx, cz);
  int min_y, max_y;
  if (!getEndColumnBounds(cx, cz, &min_y, &max_y)) return 0xFFFF;
  uint16_t air = 0;
  for (int i = 0; i < 16; i ++) {
    if (i * 16 > max_y || i * 16 + 15 < min_y) air |= 1u << i;
  }
  return air;
}

WG_HOT uint8_t getDimensionBiome (int x, int z) {
  if (current_dimension == DIM_the_nether) return getNetherBiomeAt(x, z);
  if (current_dimension == DIM_the_end) return getEndBiomeAt(x, z);
  return getOverworldBiome(x, z);
}
