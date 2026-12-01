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

// Fortresses and bastion remnants are placed like vanilla's structure set
// nether_complexes (regions of 27x27 chunks, one start each) and built with
// vanilla's algorithms and templates: see src/nether_fortress.c and
// src/nether_bastion.c.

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
block_t getNetherTerrainAt (int x, int y, int z);
// The same for Y y0 to y0 + n - 1 of one column, into out (set up once)
void getNetherTerrainColumn (int x, int z, int y0, int n, block_t *out);

// Block changes first, then natural terrain (like getBlockAt)
block_t getNetherBlockAt (int x, int y, int z);

// Biome at a block column. Biomes are uniform within 4x4 block cells.
uint8_t getNetherBiomeAt (int x, int z);

// The 4x4 grid of biome cells for the chunk column at block coordinates
// (x, z), out[cell_x + cell_z * 4], for sending real per-cell biomes.
void getNetherColumnBiomes (int x, int z, uint8_t out[16]);

// New-world seed check (/newworld): how many points of a WARPED_CHECK_STEP
// grid within WARPED_CHECK_RADIUS blocks of the Nether origin are warped
// forest for the world raw_seed would make, counting up to stop_at. Biome
// noise only (no terrain), so it's cheap; the loaded world is unaffected.
int countNetherWarpedNearOrigin (uint32_t raw_seed, int stop_at);

// A Y to stand at in the column: solid, non-harmful block below, two clear
// blocks at Y and Y + 1, above the lava sea and below the roof. Prefers
// spots with more headroom, near y = 64. Returns -1 if there is none (for
// example over open lava).
int findNetherStandY (int x, int z);

// Like findNetherStandY, but searches outward from (x, z) up to 16 blocks
// away. Returns 1 and the spot in *ox, *oy, *oz, or 0 if none was found.
int findNetherArrival (int x, int z, int *ox, int *oy, int *oz);

// The nearest fortress / bastion to (x, z), searching the surrounding 7x7
// regions: like vanilla's /locate, the corner of its start chunk, with a
// floor to arrive on there in *oy (y + 1 is clear). Returns 1 if found.
int findNearestNetherFortress (int x, int z, int *ox, int *oy, int *oz);
int findNearestNetherBastion (int x, int z, int *ox, int *oy, int *oz);

// Blaze spawner blocks (vanilla's monster thrones) of the fortresses within
// 48 blocks of (x, z), nearest first. Writes up to `max` positions and
// returns how many it wrote.
int getNetherFortressSpawners (int x, int z, int *xs, int *ys, int *zs, int max);

// Bastion and fortress chests, natural chests like the Overworld structures' (see
// worldstruct.h): their positions in the 16x16 column at block x0, z0
// (up to max, returns how many), and the loot table of the chest at
// x, y, z (NETHER_LOOT_*, 0 if there's none there).
#define NETHER_LOOT_OTHER 1     // vanilla's chests/bastion_other
#define NETHER_LOOT_BRIDGE 2    // chests/bastion_bridge
#define NETHER_LOOT_HOGLIN 3    // chests/bastion_hoglin_stable
#define NETHER_LOOT_TREASURE 4  // chests/bastion_treasure
#define NETHER_LOOT_FORTRESS 5  // chests/nether_bridge
int getNetherChests (int x0, int z0, int *xs, int *ys, int *zs, int max);
int getNetherChestLoot (int x, int y, int z);

// Whether (x, y, z) is inside one of a fortress's / bastion's piece boxes
// (vanilla's bounding_box: piece), for
// structure-specific mob spawns (blazes, wither skeletons, piglins).
int isInsideNetherFortress (int x, int y, int z);
int isInsideNetherBastion (int x, int y, int z);
// The box (x0, y0, z0, x1, y1, z1) of piece k (modulo the piece count) of
// the bastion that starts in the chunk at block x, z (the spot
// findNearestNetherBastion gives). Returns 0 if it has no pieces.
int netherBastionPiece (int x, int z, int k, int *box);

#endif
