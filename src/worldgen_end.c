#include <stdint.h>
#include <stdlib.h>

#include "globals.h"
#include "tools.h"
#include "registries.h"
#include "worldgen.h"
#include "worldgen_end.h"
#include "procedures.h"

#include "noise.h"

/*
 * The End: the main island around 0, 0, with void all around, made like
 * vanilla's (noise_settings/end.json). Vanilla's density is
 *   s = (f - 8) / 128 + base_3d_noise, with
 *   f = clamp(100 - 8 * sqrt(i * i + k * k), -100, 80), i = x / 8, k = z / 8
 *   (EndIslandDensityFunction's main island; the outer islands start
 *   1000 blocks out and aren't made), then the top slide (from Y 56 up,
 *   s fades into -23.4375) and the bottom slide (from Y 32 down to Y 4, s
 *   fades into -0.234375), worked out at the corners of 8x4x8 cells and
 *   interpolated in between; solid where it's above zero. So the top is
 *   lumpy around Y 56 to 66, the edge (around 90 to 110 blocks out) is
 *   ragged with overhangs, and the underside is a bumpy bowl reaching down
 *   to about Y 10 under the middle.
 *
 * Here everything is integer, in 2048ths of vanilla's units (the island
 * term is (f - 8) * 16), and base_3d_noise is 4 octaves of 3D Perlin noise
 * of similar size (vanilla's blended noise, periods 192 to 24 blocks),
 * clamped to +-END_NOISE_MAX. Since the slides only grow with s, a cell
 * whose corners would all be air even with the most noise (or all solid
 * with the least) is known without any noise: only cells near the top,
 * the underside and the edge pay for it, at 8 corners each (a chunk
 * section shares its 45 corners between its 16 cells).
 *
 * The obsidian arrival platform sits at END_SPAWN_X/Y/Z like in vanilla,
 * usually near the island's edge. On the island stand vanilla's 10
 * obsidian spikes (SpikeFeature) with a crystal on each
 * (src/endfight.c), and in the middle the exit portal's bedrock fountain
 * (EndPodiumFeature), empty until the dragon is beaten. Both are worked out
 * per block too: no memory, and only columns near them pay for it.
 */

// Vanilla's base_3d_noise (old_blended_noise) picks, by a "main" noise,
// between two noises (min and max limit), each 16 octaves of which the
// biggest are about 190, 96, 48, 24 and 12 blocks across; where the main
// noise is near 0 it blends them. The main noise's biggest octaves are 60
// and 30 blocks across and twice that tall. These are those octaves, each
// turned a bit (fa, fb: lattice units per block, Q16), with the vertical
// frequencies in oct_*_fy.
static const NoiseOctave oct_limit[2][5] = {
  { { 326, 101, 4096, 41 }, { 310, 608, 2048, 42 }, { -568, 1241, 1024, 43 }, { -2465, 1172, 512, 44 }, { 1980, -5089, 256, 45 } },
  { { 135, 313, 4096, 51 }, { -646, 223, 2048, 52 }, { 1093, -879, 1024, 53 }, { 2152, 1681, 512, 54 }, { -5367, 1003, 256, 55 } },
};
static const int16_t oct_limit_fy[5] = { 341, 683, 1365, 2731, 5461 };
static const NoiseOctave oct_main[2] = { { 1012, 459, 4096, 61 }, { -1290, 1786, 2048, 62 } };
static const int16_t oct_main_fy[2] = { 546, 1092 };
// The noise's size: END_NOISE_SCALE / 4096 units per Q16 of a limit
// noise, which makes its standard deviation about 20 blocks of f (320
// units) like vanilla's (16 octaves of amplitude 2^r / 512 / 128), and its
// limit (2.5 standard deviations)
#define END_NOISE_SCALE 66
#define END_NOISE_MAX 800
// Vanilla's slides in these units: 0.234375 and 23.4375 times 2048
#define END_BOTTOM_AIR 480
#define END_TOP_AIR 48000
// Height of the noise (vanilla's noise.height): nothing at or above it
#define END_HEIGHT 128

static int isqrt (int n) {
  int root = 0, bit = 1 << 30;
  while (bit > n) bit >>= 2;
  while (bit) {
    if (n >= root + bit) { n -= root + bit; root = (root >> 1) + bit; }
    else root >>= 1;
    bit >>= 2;
  }
  return root;
}

// The island term (f - 8) * 16 at the cell corner X, Z (multiples of 8)
static int32_t islandTerm (int X, int Z) {
  int i = X / 8, k = Z / 8;
  if (i > 25 || i < -25 || k > 25 || k < -25) return -1728;
  int32_t f = 1600 - isqrt((i * i + k * k) * 16384);
  if (f < -1600) f = -1600;
  if (f > 1280) f = 1280;
  return f - 128;
}

// The slides at a corner's Y, given its s (they only grow with s)
static int32_t endSlide (int Y, int32_t s) {
  if (Y <= 4) return -END_BOTTOM_AIR;
  if (Y < 32) return ((Y - 4) * (s + END_BOTTOM_AIR) - 28 * END_BOTTOM_AIR) / 28;
  if (Y <= 56) return s;
  return ((312 - Y) * s - (Y - 56) * END_TOP_AIR) / 256;
}

static int32_t limitNoise (int k, int X, int Y, int Z, uint32_t seed) {
  int32_t n = 0;
  for (int i = 0; i < 5; i ++) n += noise3(&oct_limit[k][i], oct_limit_fy[i], X, Y, Z, seed);
  return n;
}

// The density at the corner X, Y, Z, given its island term
static int32_t cornerDensity (int X, int Y, int Z, int32_t term) {
  uint32_t seed = world_seed ^ 0xE4D15A7Du;
  // Vanilla: q = (main / 10 + 1) / 2, main's octaves 128 and 64 strong
  int32_t main = noise3(&oct_main[0], oct_main_fy[0], X, Y, Z, seed) + noise3(&oct_main[1], oct_main_fy[1], X, Y, Z, seed);
  int32_t q = 32768 + main * 32 / 5;
  int32_t n;
  if (q <= 0) n = limitNoise(0, X, Y, Z, seed);
  else if (q >= 65536) n = limitNoise(1, X, Y, Z, seed);
  else {
    int32_t lo = limitNoise(0, X, Y, Z, seed), hi = limitNoise(1, X, Y, Z, seed);
    n = lo + ((((hi - lo) >> 4) * (q >> 4)) >> 8);
  }
  n = n * END_NOISE_SCALE >> 12;
  if (n > END_NOISE_MAX) n = END_NOISE_MAX;
  if (n < -END_NOISE_MAX) n = -END_NOISE_MAX;
  return endSlide(Y, term + n);
}

// What the cell from Y0 to Y0 + 3 is (or just its bottom, Y0, with
// levels 1), from its corners' island terms (only those in `used`; bit 0
// is X0, Z0, bit 1 X0 + 8, bit 2 Z0 + 8): all air, all solid, or up to the
// noise
#define CELL_AIR 0
#define CELL_SOLID 1
#define CELL_NOISE 2
static uint8_t cellKind (const int32_t term[4], uint8_t used, int Y0, int levels) {
  uint8_t air = true, solid = true;
  for (int l = 0; l < levels; l ++) {
    for (int c = 0; c < 4; c ++) {
      if (!(used & (1 << c))) continue;
      if (endSlide(Y0 + 4 * l, term[c] + END_NOISE_MAX) > 0) air = false;
      if (endSlide(Y0 + 4 * l, term[c] - END_NOISE_MAX) <= 0) solid = false;
    }
  }
  return air ? CELL_AIR : (solid ? CELL_SOLID : CELL_NOISE);
}

// Whether the block at fx, fy, fz in a cell is solid: the density
// interpolated from the corners' (d0 at Y0, d1 at Y0 + 4) is above 0
static uint8_t cellSolid (const int32_t d0[4], const int32_t d1[4], int fx, int fy, int fz) {
  int32_t sum = 0;
  for (int c = 0; c < 4; c ++) {
    int32_t w = ((c & 1) ? fx : 8 - fx) * ((c & 2) ? fz : 8 - fz);
    if (!w) continue;
    sum += d0[c] * (4 - fy) * w;
    if (fy) sum += d1[c] * fy * w;
  }
  return sum > 0;
}

// One column of the island, for queries block by block. It remembers the
// corners of the last two corner levels it needed, so going up or down a
// column works the noise out once a level.
typedef struct {
  int X0, Z0, fx, fz;
  int32_t term[4];
  uint8_t used, empty;
  int level_y[2];          // level_y[(Y >> 2) & 1] is Y or -1
  int32_t level[2][4];
} IslandColumn;

static void islandColumnInit (IslandColumn *col, int x, int z) {
  col->X0 = x & ~7; col->Z0 = z & ~7;
  col->fx = x & 7; col->fz = z & 7;
  col->used = 1 | (col->fx ? 2 : 0) | (col->fz ? 4 : 0) | (col->fx && col->fz ? 8 : 0);
  col->empty = true;
  col->level_y[0] = col->level_y[1] = -1;
  for (int c = 0; c < 4; c ++) {
    col->term[c] = 0;
    col->level[0][c] = col->level[1][c] = 0;
    if (!(col->used & (1 << c))) continue;
    col->term[c] = islandTerm(col->X0 + ((c & 1) ? 8 : 0), col->Z0 + ((c & 2) ? 8 : 0));
    // Where s can't get above 0, neither can the slides
    if (col->term[c] + END_NOISE_MAX > 0) col->empty = false;
  }
}

// The column's corner densities at the corner height Y
static const int32_t *islandLevel (IslandColumn *col, int Y) {
  int k = (Y >> 2) & 1;
  if (col->level_y[k] != Y) {
    col->level_y[k] = Y;
    for (int c = 0; c < 4; c ++) {
      if (col->used & (1 << c)) col->level[k][c] = cornerDensity(col->X0 + ((c & 1) ? 8 : 0), Y, col->Z0 + ((c & 2) ? 8 : 0), col->term[c]);
    }
  }
  return col->level[k];
}

static uint8_t islandSolid (IslandColumn *col, int y) {
  if (col->empty || y < 0 || y >= END_HEIGHT) return false;
  int Y0 = y & ~3, fy = y & 3;
  // On a corner level, the level above doesn't count
  uint8_t kind = cellKind(col->term, col->used, Y0, fy ? 2 : 1);
  if (kind != CELL_NOISE) return kind;
  const int32_t *d0 = islandLevel(col, Y0);
  const int32_t *d1 = fy ? islandLevel(col, Y0 + 4) : d0;
  return cellSolid(d0, d1, col->fx, fy, col->fz);
}

// Highest solid island block in the column (-1 if none), skipping whole
// cells of air
static int islandColumnTop (IslandColumn *col) {
  if (col->empty) return -1;
  for (int Y0 = END_HEIGHT - 4; Y0 >= 0; Y0 -= 4) {
    uint8_t kind = cellKind(col->term, col->used, Y0, 2);
    if (kind == CELL_AIR) continue;
    if (kind == CELL_SOLID) return Y0 + 3;
    for (int y = Y0 + 3; y >= Y0; y --) {
      if (islandSolid(col, y)) return y;
    }
  }
  return -1;
}

static int islandTop (int x, int z) {
  IslandColumn col;
  islandColumnInit(&col, x, z);
  return islandColumnTop(&col);
}

/* -------------------------------------------------------------- spikes */

// Vanilla's spike centers: floor(42 * cos(a)), floor(42 * sin(a)) with
// a = 2 * (-pi + pi / 10 * i). (-42, -1) is not a typo: sin(-pi) is a hair
// below zero in doubles.
static const int8_t spike_xz[END_SPIKE_COUNT][2] = {
  { 42, 0 }, { 33, 24 }, { 12, 39 }, { -13, 39 }, { -34, 24 },
  { -42, -1 }, { -34, -25 }, { -13, -40 }, { 12, -40 }, { 33, -25 }
};
// How far a spike's blocks reach from its center (radius 5, the tallest)
#define SPIKE_REACH 5

// java.util.Random, which vanilla's LegacyRandomSource is
#define JAVA_RANDOM_MASK ((1ULL << 48) - 1)
static uint64_t javaRandomNext (uint64_t *seed, int bits, int32_t *out) {
  *seed = (*seed * 0x5DEECE66DULL + 0xBULL) & JAVA_RANDOM_MASK;
  *out = (int32_t)(uint32_t)(*seed >> (48 - bits));
  return *seed;
}
static int32_t javaRandomNextInt (uint64_t *seed, int32_t bound) {
  int32_t bits, value;
  if ((bound & -bound) == bound) {
    javaRandomNext(seed, 31, &bits);
    return (int32_t)(((int64_t)bound * bits) >> 31);
  }
  do {
    javaRandomNext(seed, 31, &bits);
    value = bits % bound;
    // Java's int overflow check: bits - value + (bound - 1) < 0
  } while ((uint32_t)bits - (uint32_t)value + (uint32_t)(bound - 1) >= 0x80000000u);
  return value;
}

// Vanilla SpikeFeature: the cache key is RandomSource.create(world seed)
// .nextLong() & 65535, and IntStream.range(0, 10) is shuffled
// (Util.toShuffledList) with RandomSource.create(key). The world seed is
// the one /seed shows, as a Java long, so a vanilla world with the same
// seed has the same spikes.
static void spikeOrder (uint8_t order[END_SPIKE_COUNT]) {
  uint64_t seed = ((uint64_t)world_seed_raw ^ 0x5DEECE66DULL) & JAVA_RANDOM_MASK;
  int32_t high, low;
  javaRandomNext(&seed, 32, &high);
  javaRandomNext(&seed, 32, &low);
  // (high << 32) + low: its low 16 bits are low's
  uint64_t key = (uint32_t)low & 0xFFFF;
  seed = (key ^ 0x5DEECE66DULL) & JAVA_RANDOM_MASK;
  for (int i = 0; i < END_SPIKE_COUNT; i ++) order[i] = i;
  for (int j = END_SPIKE_COUNT; j > 1; j --) {
    int k = javaRandomNextInt(&seed, j);
    uint8_t swap = order[j - 1];
    order[j - 1] = order[k];
    order[k] = swap;
  }
}

static void makeSpike (int i, uint8_t l, EndSpike *spike) {
  spike->x = spike_xz[i][0];
  spike->z = spike_xz[i][1];
  spike->radius = 2 + l / 3;
  spike->height = 76 + 3 * l;
  spike->guarded = l == 1 || l == 2;
}

void getEndSpikes (EndSpike spikes[END_SPIKE_COUNT]) {
  uint8_t order[END_SPIKE_COUNT];
  spikeOrder(order);
  for (int i = 0; i < END_SPIKE_COUNT; i ++) makeSpike(i, order[i], &spikes[i]);
}

void getEndSpike (int i, EndSpike *spike) {
  uint8_t order[END_SPIKE_COUNT];
  spikeOrder(order);
  makeSpike(i, order[i], spike);
}

// The spike whose blocks may be in the column at x, z, or -1
static int spikeAt (int x, int z) {
  if (abs(x) > 42 + SPIKE_REACH + 1 || abs(z) > 42 + SPIKE_REACH + 1) return -1;
  int d2 = x * x + z * z;
  // Spike blocks are 36 to 48 blocks from the middle
  if (d2 < 35 * 35 || d2 > 48 * 48) return -1;
  for (int i = 0; i < END_SPIKE_COUNT; i ++) {
    int dx = x - spike_xz[i][0], dz = z - spike_xz[i][1];
    if (dx >= -SPIKE_REACH && dx <= SPIKE_REACH && dz >= -SPIKE_REACH && dz <= SPIKE_REACH) return i;
  }
  return -1;
}

// The spike's block at x, y, z, or B_NONE where it leaves the island alone.
// Vanilla places the obsidian first, then the cage, then the crystal with
// bedrock under it and fire around it.
static block_t spikeBlock (const EndSpike *spike, int x, int y, int z) {
  int dx = x - spike->x, dz = z - spike->z;
  int height = spike->height;
  if (dx == 0 && dz == 0) {
    if (y == height) return B_bedrock;
    if (y == height + 1) return B_fire;
  }
  if (spike->guarded && y >= height && y <= height + 3 && abs(dx) <= 2 && abs(dz) <= 2) {
    // Vanilla SpikeFeature: the cage's bars join along its sides and top
    int top = y == height + 3;
    if (abs(dx) == 2 || abs(dz) == 2 || top) {
      // (bars in the east and west sides join north and south, and so on)
      int ns = abs(dx) == 2 || top, ew = abs(dz) == 2 || top;
      int mask = (ns && dz != -2) | (ew && dx != 2) << 1 | (ns && dz != 2) << 2 | (ew && dx != -2) << 3;
      return paneWithMask(B_iron_bars, mask);
    }
  }
  if (y < height && dx * dx + dz * dz <= spike->radius * spike->radius + 1) return B_obsidian;
  // Vanilla clears the rest of the spike's square above Y 65 (where the
  // island's lumps rarely reach)
  if (y > 65 && abs(dx) <= spike->radius && abs(dz) <= spike->radius) return B_air;
  return B_NONE;
}

/* --------------------------------------------------------- exit portal */

int getEndPortalY (void) {
  return islandTop(0, 0);
}

// Whether the fountain could reach Y (portal Y - 1 to portal Y + 3), from
// what the island's top at 0, 0 can be without working out the noise
static uint8_t podiumMayReach (int y) {
  IslandColumn col;
  islandColumnInit(&col, 0, 0);
  int lo = -1, hi = -1;
  for (int Y0 = END_HEIGHT - 4; Y0 >= 0 && lo < 0; Y0 -= 4) {
    uint8_t kind = cellKind(col.term, col.used, Y0, 2);
    if (kind != CELL_AIR && hi < 0) hi = Y0 + 3;
    if (kind == CELL_SOLID) lo = Y0 + 3;
  }
  return y >= lo - 1 && y <= hi + 3;
}

// Vanilla EndPodiumFeature around (0, portal_y, 0): distances are between
// block positions (closerThan: squared distance below 2.5^2 or 3.5^2)
block_t getEndPodiumBlock (int x, int y, int z, int portal_y) {
  if (abs(x) > 3 || abs(z) > 3) return B_NONE;
  int d2 = x * x + z * z, dy = y - portal_y;
  if (d2 > 12 || dy < -1 || dy > 3) return B_NONE;
  // The pillar, 4 blocks of bedrock, with a wall torch on each side of its
  // third block, pointing away from it
  if (d2 == 0 && dy >= 0) return B_bedrock;
  if (dy == 2 && d2 == 1) return x > 0 ? B_wall_torch_east : x < 0 ? B_wall_torch_west : z > 0 ? B_wall_torch_south : B_wall_torch;
  // Below: bedrock under the portal, end stone around that
  if (dy == -1) return d2 <= 5 ? B_bedrock : (d2 <= 11 ? B_end_stone : B_NONE);
  // The portal (empty while it's closed), in a rim of bedrock
  if (dy == 0) return d2 <= 6 ? B_air : B_bedrock;
  // Air above it, up to 3.5 blocks from the middle
  return d2 + dy * dy <= 12 ? B_air : B_NONE;
}

/* -------------------------------------------------------------- blocks */

// What's in a column besides the island: a spike (or NULL), and the exit
// portal's Y if the column is part of the fountain (or -1)
typedef struct {
  const EndSpike *spike;
  int portal_y;
} EndFeatures;

// The arrival platform's, a spike's or the fountain's block at x, y, z,
// or B_NONE where it's the island's
static block_t featureBlock (int x, int y, int z, const EndFeatures *features) {
  // The arrival platform replaces whatever is there, like in vanilla
  if (x >= END_SPAWN_X - 2 && x <= END_SPAWN_X + 2 && z >= END_SPAWN_Z - 2 && z <= END_SPAWN_Z + 2) {
    if (y == END_SPAWN_Y - 1) return B_obsidian;
    if (y >= END_SPAWN_Y && y <= END_SPAWN_Y + 2) return B_air;
  }
  if (features->spike) {
    block_t block = spikeBlock(features->spike, x, y, z);
    if (block != B_NONE) return block;
  }
  if (features->portal_y >= 0) {
    block_t block = getEndPodiumBlock(x, y, z, features->portal_y);
    if (block != B_NONE) return block;
  }
  return B_NONE;
}

static uint8_t isPlatformColumn (int x, int z) {
  return x >= END_SPAWN_X - 2 && x <= END_SPAWN_X + 2 && z >= END_SPAWN_Z - 2 && z <= END_SPAWN_Z + 2;
}

block_t getEndTerrainAt (int x, int y, int z) {
  EndSpike spike;
  EndFeatures features = { .spike = NULL, .portal_y = -1 };
  int i = spikeAt(x, z);
  if (i >= 0) {
    getEndSpike(i, &spike);
    features.spike = &spike;
  }
  if (abs(x) <= 3 && abs(z) <= 3 && podiumMayReach(y)) features.portal_y = getEndPortalY();
  block_t block = featureBlock(x, y, z, &features);
  if (block != B_NONE) return block;
  IslandColumn col;
  islandColumnInit(&col, x, z);
  return islandSolid(&col, y) ? B_end_stone : B_air;
}

// Like vanilla: the main island's biome within 1024 blocks of the middle
uint8_t getEndBiomeAt (int x, int z) {
  int cx = div_floor(x, 16), cz = div_floor(z, 16);
  if (abs(cx) <= 64 && abs(cz) <= 64 && cx * cx + cz * cz <= 4096) return W_the_end;
  return W_small_end_islands;
}

// Each run of 8 blocks is stored in reverse (see buildChunkSection)
#define SECTION_INDEX(dx, dy, dz) ((((unsigned)(dx) + ((unsigned)(dz) << 4) + ((unsigned)(dy) << 8)) & ~7u) | (7u - ((unsigned)(dx) & 7u)))

// Puts the platform, spikes and fountain over the island in the section at
// x, y, z, in their columns only (apart from buildEndChunkSection, so that
// their stack isn't on top of its own)
static __attribute__((noinline)) void overlayEndFeatures (int x, int y, int z) {
  EndSpike spikes[END_SPIKE_COUNT];
  uint8_t have_spikes = false;
  int portal_y = (x <= 3 && x + 15 >= -3 && z <= 3 && z + 15 >= -3) ? getEndPortalY() : -1;
  for (int dz = 0; dz < 16; dz ++) {
    for (int dx = 0; dx < 16; dx ++) {
      EndFeatures features = { .spike = NULL, .portal_y = -1 };
      int i = spikeAt(x + dx, z + dz);
      if (i >= 0) {
        if (!have_spikes) { getEndSpikes(spikes); have_spikes = true; }
        features.spike = &spikes[i];
      }
      if (portal_y >= 0 && abs(x + dx) <= 3 && abs(z + dz) <= 3) features.portal_y = portal_y;
      if (!features.spike && features.portal_y < 0 && !isPlatformColumn(x + dx, z + dz)) continue;
      for (int dy = 0; dy < 16; dy ++) {
        block_t block = featureBlock(x + dx, y + dy, z + dz, &features);
        if (block != B_NONE) chunk_section[SECTION_INDEX(dx, dy, dz)] = block;
      }
    }
  }
}

uint8_t buildEndChunkSection (int x, int y, int z) {
  // The island, cell by cell: the section's 3x5x3 cell corners (their
  // noise worked out only when a cell needs it)
  int32_t term[3][3];
  int16_t density[5][3][3]; // (densities stay within +-15400)
  uint64_t have = 0;
  uint8_t any = false;
  for (int b = 0; b < 3; b ++) {
    for (int a = 0; a < 3; a ++) {
      term[b][a] = islandTerm(x + 8 * a, z + 8 * b);
      if (term[b][a] + END_NOISE_MAX > 0) any = true;
    }
  }
  for (int cz = 0; cz < 2; cz ++) {
    for (int cx = 0; cx < 2; cx ++) {
      int32_t t[4] = { term[cz][cx], term[cz][cx + 1], term[cz + 1][cx], term[cz + 1][cx + 1] };
      for (int cy = 0; cy < 4; cy ++) {
        int Y0 = y + 4 * cy;
        uint8_t kind = (any && Y0 < END_HEIGHT) ? cellKind(t, 15, Y0, 2) : CELL_AIR;
        int32_t d[2][4];
        if (kind == CELL_NOISE) {
          for (int l = 0; l < 2; l ++) {
            for (int c = 0; c < 4; c ++) {
              int a = cx + (c & 1), b = cz + (c >> 1), k = cy + l;
              int bit = (k * 3 + b) * 3 + a;
              if (!(have & (1ULL << bit))) {
                density[k][b][a] = cornerDensity(x + 8 * a, Y0 + 4 * l, z + 8 * b, term[b][a]);
                have |= 1ULL << bit;
              }
              d[l][c] = density[k][b][a];
            }
          }
        }
        for (int fy = 0; fy < 4; fy ++) {
          // The same sums as cellSolid, worked out a row at a time
          int32_t v[4];
          for (int c = 0; c < 4; c ++) v[c] = kind == CELL_NOISE ? d[0][c] * (4 - fy) + d[1][c] * fy : 0;
          for (int fz = 0; fz < 8; fz ++) {
            int32_t left = v[0] * (8 - fz) + v[2] * fz, right = v[1] * (8 - fz) + v[3] * fz;
            int32_t sum = left * 8, step = right - left;
            for (int fx = 0; fx < 8; fx ++, sum += step) {
              uint8_t solid = kind == CELL_NOISE ? sum > 0 : kind;
              chunk_section[SECTION_INDEX(cx * 8 + fx, cy * 4 + fy, cz * 8 + fz)] = solid ? B_end_stone : B_air;
            }
          }
        }
      }
    }
  }
  // Then the platform, spikes and fountain over it
  overlayEndFeatures(x, y, z);
  return getEndBiomeAt(x, z);
}

int getEndColumnBounds (int x, int z, int *min_y, int *max_y) {
  int lo = 256, hi = -1;
  // The platform (the air above it only ever replaces island blocks)
  if (x <= END_SPAWN_X + 2 && x + 15 >= END_SPAWN_X - 2 && z <= END_SPAWN_Z + 2 && z + 15 >= END_SPAWN_Z - 2) {
    lo = hi = END_SPAWN_Y - 1;
  }
  // The island: the cells that aren't air whatever the noise (like
  // buildEndChunkSection sees them)
  int32_t term[3][3];
  uint8_t any = false;
  for (int b = 0; b < 3; b ++) {
    for (int a = 0; a < 3; a ++) {
      term[b][a] = islandTerm(x + 8 * a, z + 8 * b);
      if (term[b][a] + END_NOISE_MAX > 0) any = true;
    }
  }
  for (int Y0 = 0; any && Y0 < END_HEIGHT; Y0 += 4) {
    for (int c = 0; c < 4; c ++) {
      int a = c & 1, b = c >> 1;
      int32_t t[4] = { term[b][a], term[b][a + 1], term[b + 1][a], term[b + 1][a + 1] };
      if (cellKind(t, 15, Y0, 2) == CELL_AIR) continue;
      if (Y0 < lo) lo = Y0;
      if (Y0 + 3 > hi) hi = Y0 + 3;
    }
  }
  // The exit portal's fountain: its pillar goes 3 blocks above the island
  if (x <= 3 && x + 15 >= -3 && z <= 3 && z + 15 >= -3) {
    int portal_y = getEndPortalY();
    if (portal_y - 1 < lo) lo = portal_y - 1;
    if (portal_y + 3 > hi) hi = portal_y + 3;
  }
  // Spikes go from Y 0 to their bedrock and fire, or the top of the cage
  if (x + 15 >= -42 - SPIKE_REACH && x <= 42 + SPIKE_REACH && z + 15 >= -42 - SPIKE_REACH && z <= 42 + SPIKE_REACH) {
    EndSpike spikes[END_SPIKE_COUNT];
    getEndSpikes(spikes);
    for (int i = 0; i < END_SPIKE_COUNT; i ++) {
      EndSpike *spike = &spikes[i];
      if (spike->x + spike->radius < x || spike->x - spike->radius > x + 15) continue;
      if (spike->z + spike->radius < z || spike->z - spike->radius > z + 15) continue;
      int top = spike->height + (spike->guarded ? 3 : 1);
      lo = 0;
      if (top > hi) hi = top;
    }
  }
  if (hi < 0) return 0;
  *min_y = lo;
  *max_y = hi;
  return 1;
}

int getEndSurfaceY (int x, int z) {
  EndSpike spike;
  EndFeatures features = { .spike = NULL, .portal_y = -1 };
  int start = END_HEIGHT;
  int i = spikeAt(x, z);
  if (i >= 0) {
    getEndSpike(i, &spike);
    features.spike = &spike;
    if (spike.height + 3 > start) start = spike.height + 3;
  }
  if (abs(x) <= 3 && abs(z) <= 3) features.portal_y = getEndPortalY();
  IslandColumn col;
  islandColumnInit(&col, x, z);
  int top = islandColumnTop(&col);
  if (top < 0 && !features.spike && features.portal_y < 0 && !isPlatformColumn(x, z)) return -1;
  for (int y = start; y >= 0; y --) {
    block_t block = featureBlock(x, y, z, &features);
    if (block == B_NONE) {
      // Air above the island's top, which is solid
      if (y > top) continue;
      if (y == top) return y;
      block = islandSolid(&col, y) ? B_end_stone : B_air;
    }
    // Fire and torches aren't something to stand on
    if (block != B_air && block != B_fire && !isTorchBlock(block)) return y;
  }
  return -1;
}
