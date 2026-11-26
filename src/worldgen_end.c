#include <stdint.h>
#include <stdlib.h>

#include "globals.h"
#include "tools.h"
#include "registries.h"
#include "worldgen.h"
#include "worldgen_end.h"

/*
 * The End: a single island of end stone around 0, 0, with void all around.
 * It's roughly round (the radius wobbles along the edge), its top is around
 * Y 60 and drops toward the edge, and its underside tapers down toward the
 * middle. Everything is worked out per column from a couple of hashes, so
 * it's cheap. The obsidian arrival platform sits at END_SPAWN_X/Y/Z like in
 * vanilla, usually near the island's edge. Pillars, crystals and the dragon
 * come later; the exit portal hooks in at getEndCenterBlock.
 */

// Average island radius, and how much it varies along the edge
#define END_ISLAND_RADIUS 100
#define END_ISLAND_WOBBLE 20
#define END_ISLAND_MAX_RADIUS (END_ISLAND_RADIUS + END_ISLAND_WOBBLE)
// Height of the top at the very edge, and over how many blocks inward it
// rises (one block per block) to the island's general height
#define END_EDGE_Y 50
#define END_EDGE_SLOPE 10
// Gentle hills on top, at most this tall
#define END_HILLS 4

static uint32_t endHash (int x, int z) {
  uint32_t h = (uint32_t)x * 0x9E3779B1u ^ (uint32_t)z * 0x85EBCA77u ^ world_seed;
  h ^= h >> 15; h *= 0x2C1B3C6Du;
  h ^= h >> 12; h *= 0x297A2D39u;
  h ^= h >> 15;
  return h;
}

// Smooth value noise from 0 to 255, over a grid of `size` blocks
static int endNoise (int x, int z, int size) {
  int gx = div_floor(x, size), gz = div_floor(z, size);
  int fx = x - gx * size, fz = z - gz * size;
  int a = endHash(gx, gz) & 255, b = endHash(gx + 1, gz) & 255;
  int c = endHash(gx, gz + 1) & 255, d = endHash(gx + 1, gz + 1) & 255;
  int top = a * (size - fx) + b * fx;
  int bottom = c * (size - fx) + d * fx;
  return (top * (size - fz) + bottom * fz) / (size * size);
}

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

// The island's top and bottom in the column at x, z. Returns the top, or
// -1 if the column is void.
static int endColumn (int x, int z, int *bottom) {
  if (abs(x) >= END_ISLAND_MAX_RADIUS || abs(z) >= END_ISLAND_MAX_RADIUS) return -1;
  int distance = isqrt(x * x + z * z);
  int radius = END_ISLAND_RADIUS - END_ISLAND_WOBBLE + endNoise(x, z, 32) * 2 * END_ISLAND_WOBBLE / 255;
  if (distance >= radius) return -1;
  int edge = radius - distance;
  int top = END_EDGE_Y + (edge < END_EDGE_SLOPE ? edge : END_EDGE_SLOPE) + endNoise(x, z, 8) * (END_HILLS + 1) / 256;
  // Thin at the edge, deepest under the middle
  int b = top - 3 - edge * 3 / 8;
  *bottom = b < 1 ? 1 : b;
  return top;
}

// The middle of the island. This is where the exit portal (the bedrock
// fountain) goes once there's a dragon to beat; for now it's only the
// fountain's centre pillar, 4 blocks of bedrock above the surface.
// Returns 0xFF where it doesn't change anything.
static uint8_t getEndCenterBlock (int x, int y, int z, int top) {
  if (x != 0 || z != 0) return 0xFF;
  if (y > top && y <= top + 4) return B_bedrock;
  return 0xFF;
}

// The block at x, y, z, given its column from endColumn
static uint8_t endBlock (int x, int y, int z, int top, int bottom) {
  // The arrival platform replaces whatever is there, like in vanilla
  if (x >= END_SPAWN_X - 2 && x <= END_SPAWN_X + 2 && z >= END_SPAWN_Z - 2 && z <= END_SPAWN_Z + 2) {
    if (y == END_SPAWN_Y - 1) return B_obsidian;
    if (y >= END_SPAWN_Y && y <= END_SPAWN_Y + 2) return B_air;
  }
  if (top < 0) return B_air;
  uint8_t center = getEndCenterBlock(x, y, z, top);
  if (center != 0xFF) return center;
  if (y >= bottom && y <= top) return B_end_stone;
  return B_air;
}

uint8_t getEndTerrainAt (int x, int y, int z) {
  int bottom = 0, top = endColumn(x, z, &bottom);
  return endBlock(x, y, z, top, bottom);
}

// Like vanilla: the main island's biome within 1024 blocks of the middle
uint8_t getEndBiomeAt (int x, int z) {
  int cx = div_floor(x, 16), cz = div_floor(z, 16);
  if (abs(cx) <= 64 && abs(cz) <= 64 && cx * cx + cz * cz <= 4096) return W_the_end;
  return W_small_end_islands;
}

uint8_t buildEndChunkSection (int x, int y, int z) {
  for (int dz = 0; dz < 16; dz ++) {
    for (int dx = 0; dx < 16; dx ++) {
      int bottom = 0, top = endColumn(x + dx, z + dz, &bottom);
      for (int dy = 0; dy < 16; dy ++) {
        // Each run of 8 blocks is stored in reverse (see buildChunkSection)
        unsigned address = (unsigned)(dx + (dz << 4) + (dy << 8));
        chunk_section[(address & ~7u) | (7u - (address & 7u))] = endBlock(x + dx, y + dy, z + dz, top, bottom);
      }
    }
  }
  return getEndBiomeAt(x, z);
}

int getEndColumnBounds (int x, int z, int *min_y, int *max_y) {
  int lo = 256, hi = -1;
  // The platform (the air above it only ever replaces island blocks)
  if (x <= END_SPAWN_X + 2 && x + 15 >= END_SPAWN_X - 2 && z <= END_SPAWN_Z + 2 && z + 15 >= END_SPAWN_Z - 2) {
    lo = hi = END_SPAWN_Y - 1;
  }
  if (x + 15 > -END_ISLAND_MAX_RADIUS && x < END_ISLAND_MAX_RADIUS &&
      z + 15 > -END_ISLAND_MAX_RADIUS && z < END_ISLAND_MAX_RADIUS) {
    for (int dz = 0; dz < 16; dz ++) {
      for (int dx = 0; dx < 16; dx ++) {
        int bottom = 0, top = endColumn(x + dx, z + dz, &bottom);
        if (top < 0) continue;
        // The centre pillar stands on top of the middle column
        if (x + dx == 0 && z + dz == 0) top += 4;
        if (bottom < lo) lo = bottom;
        if (top > hi) hi = top;
      }
    }
  }
  if (hi < 0) return 0;
  *min_y = lo;
  *max_y = hi;
  return 1;
}

int getEndSurfaceY (int x, int z) {
  int bottom = 0, top = endColumn(x, z, &bottom);
  for (int y = (top > END_SPAWN_Y ? top : END_SPAWN_Y) + 4; y >= 0; y --) {
    if (endBlock(x, y, z, top, bottom) != B_air) return y;
  }
  return -1;
}
