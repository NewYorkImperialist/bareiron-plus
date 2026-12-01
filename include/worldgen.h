#ifndef H_WORLDGEN
#define H_WORLDGEN

#include <stdint.h>

// A hash of an 8x8 column area and the world seed (ore veins)
uint32_t getChunkHash (short x, short z);
// Overworld terrain height (the top solid block) at x, z, without caves,
// lakes, structures or block changes
uint8_t getHeightAt (int x, int z);
// The Overworld's own terrain at x, y, z, without structures or block
// changes, for features that look at the ground (dungeons); h is
// getHeightAt(x, z)
block_t getBaseTerrainAt (int x, int y, int z, int h);
// The Overworld biome (W_*) at x, z (one per 4x4 column cell)
uint8_t getOverworldBiome (int x, int z);
// Whether a biome is cold enough to snow (frozen water, snowy ground)
uint8_t isColdBiome (uint8_t biome);
int prepareChunkColumn (int cx, int cz);
// The biome of 4x4 cell i, j (0 to 3, X and Z) of the column last prepared
uint8_t getPreparedCellBiome (int i, int j);
// The loaded dimension's terrain, without block changes
block_t getTerrainBlock (int x, int y, int z);
// getTerrainBlock for Y y0 to y0 + n - 1 of one column, into out (the
// Overworld's column is worked out once)
void getTerrainColumn (int x, int z, int y0, int n, block_t *out);
// The block players see: block changes, then the loaded dimension's terrain
block_t getBlockAt (int x, int y, int z);

extern block_t chunk_section[4096];
uint8_t buildChunkSection (int cx, int cy, int cz);
void applyBlockChanges (int cx, int cy, int cz);

// Nether and End chunks (16 sections), see worldgen.c
uint8_t buildDimensionSection (int cx, int cy, int cz);
uint16_t getDimensionAirSections (int cx, int cz);
uint8_t getDimensionBiome (int x, int z);

#endif
