#ifndef H_WORLDGEN_END
#define H_WORLDGEN_END

#include <stdint.h>

// End terrain (src/worldgen_end.c): one end stone island around 0, 0 in
// the void, plus the obsidian arrival platform at END_SPAWN_X/Y/Z.

// Terrain block at x, y, z, without block changes
uint8_t getEndTerrainAt (int x, int y, int z);
uint8_t getEndBiomeAt (int x, int z);
// Fills chunk_section with the 16x16x16 section at block coordinates
// x, y, z (like buildChunkSection, without block changes); returns its biome
uint8_t buildEndChunkSection (int x, int y, int z);
// Lowest and highest Y holding terrain in the 16x16 column whose corner is
// at x, z. Returns 0 if the column is all void.
int getEndColumnBounds (int x, int z, int *min_y, int *max_y);
// Highest solid block in the column at x, z, or -1 over the void
int getEndSurfaceY (int x, int z);

#endif
