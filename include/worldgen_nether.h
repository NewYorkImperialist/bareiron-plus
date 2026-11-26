#ifndef H_WORLDGEN_NETHER
#define H_WORLDGEN_NETHER

#include <stdint.h>

/*
 * Procedural Nether for bareiron+ (see src/worldgen_nether.c).
 *
 * Layout matches vanilla: build height 0..255 (16 sections), terrain in
 * 0..127, bedrock floor at 0..4 and roof at 123..127, air above 127, and a
 * lava sea filling open space at y <= NETHER_LAVA_LEVEL. Everything is
 * derived from world_seed (with its own salt), nothing is stored.
 *
 * All Nether coordinates fit in a short, like the overworld's.
 */

// Highest y filled with lava in open space (vanilla: 31)
#define NETHER_LAVA_LEVEL 31

// Distance between fortresses, in blocks. The world is split into square
// regions of this size and each region holds exactly one fortress, at a
// random spot. Must be a multiple of 16 and at least 256.
#ifndef NETHER_FORTRESS_SPACING
  #define NETHER_FORTRESS_SPACING 400
#endif

// Same for bastion remnants. Their grid is offset by half a region, so
// bastions sit between fortresses. A region's bastion is skipped if it
// lands in basalt deltas (like vanilla) or too close to a fortress.
#ifndef NETHER_BASTION_SPACING
  #define NETHER_BASTION_SPACING 400
#endif

// Fills chunk_section (see worldgen.h) with the 16x16x16 section whose
// minimum corner is (x, y, z), in the same order as buildChunkSection, and
// applies block changes on top. x and z must be multiples of 16. Returns
// the section's biome (W_*), the most common one in the column.
uint8_t buildNetherChunkSection (int x, int y, int z);

// Bit i is set if section i (y = 16 * i .. 16 * i + 15) of the chunk column
// at block coordinates (x, z) is pure air in the natural terrain, so it can
// be sent as an empty section (block changes are not considered). Sections
// 8..15 (above the bedrock roof) are always air.
uint16_t getNetherAirSections (int x, int z);

// The natural block at a position (no player changes), always the same as
// what buildNetherChunkSection generates there.
uint8_t getNetherTerrainAt (int x, int y, int z);

// Block changes first, then natural terrain (like getBlockAt)
uint8_t getNetherBlockAt (int x, int y, int z);

// Biome at a block column. Biomes are uniform within 4x4 block cells.
uint8_t getNetherBiomeAt (int x, int z);

// The 4x4 grid of biome cells for the chunk column at block coordinates
// (x, z), out[cell_x + cell_z * 4], for sending real per-cell biomes.
void getNetherColumnBiomes (int x, int z, uint8_t out[16]);

// A Y to stand at in the column: solid, non-harmful block below, two clear
// blocks at Y and Y + 1, above the lava sea and below the roof. Prefers
// spots with more headroom, near y = 64. Returns -1 if there is none (for
// example over open lava).
int findNetherStandY (int x, int z);

// Like findNetherStandY, but searches outward from (x, z) up to 16 blocks
// away. Returns 1 and the spot in *ox, *oy, *oz, or 0 if none was found.
int findNetherArrival (int x, int z, int *ox, int *oy, int *oz);

// Center of the nearest fortress (deck level y) / bastion (ground floor y)
// to (x, z), searching the surrounding 5x5 regions. Returns 1 if found.
int findNearestNetherFortress (int x, int z, int *ox, int *oy, int *oz);
int findNearestNetherBastion (int x, int z, int *ox, int *oy, int *oz);

// Blaze spawner blocks of the fortress nearest to (x, z). Writes up to
// `max` positions and returns how many it wrote (fortresses have 2).
int getNetherFortressSpawners (int x, int z, int *xs, int *ys, int *zs, int max);

// Whether (x, y, z) is inside a fortress's / bastion's bounding box, for
// structure-specific mob spawns (blazes, wither skeletons, piglins).
int isInsideNetherFortress (int x, int y, int z);
int isInsideNetherBastion (int x, int y, int z);

#endif
