#ifndef H_WORLDGEN_END
#define H_WORLDGEN_END

#include <stdint.h>

// End terrain (src/worldgen_end.c): one end stone island around 0, 0 in
// the void, the obsidian arrival platform at END_SPAWN_X/Y/Z, the 10
// obsidian spikes (vanilla SpikeFeature) and the exit portal's bedrock
// fountain in the middle (vanilla EndPodiumFeature, empty until the fight
// is won: src/endfight.c puts the portal blocks in as block changes).

// Terrain block at x, y, z, without block changes
block_t getEndTerrainAt (int x, int y, int z);
uint8_t getEndBiomeAt (int x, int z);
// Fills chunk_section with the 16x16x16 section at block coordinates
// x, y, z (like buildChunkSection, without block changes); returns its biome
uint8_t buildEndChunkSection (int x, int y, int z);
// Lowest and highest Y holding terrain in the 16x16 column whose corner is
// at x, z. Returns 0 if the column is all void.
int getEndColumnBounds (int x, int z, int *min_y, int *max_y);
// Highest solid block in the column at x, z, or -1 over the void
int getEndSurfaceY (int x, int z);

// An obsidian spike. Obsidian from Y 0 up to height - 1 where
// dx * dx + dz * dz <= radius * radius + 1, bedrock at (x, height, z) with
// fire on it, where the crystal sits (entity at x + 0.5, height + 1, z + 0.5).
// Guarded spikes have a 5x5 iron bars cage from height to height + 3.
typedef struct {
  int16_t x, z;
  uint8_t radius;
  uint8_t height;
  uint8_t guarded;
} EndSpike;
#define END_SPIKE_COUNT 10
// The spikes in vanilla's order: spike i on a circle of radius 42 at
// i * 36 degrees, radius 2 + l / 3 and height 76 + 3 * l, where l is
// entry i of 0..9 shuffled with a Random seeded from the world seed
void getEndSpikes (EndSpike spikes[END_SPIKE_COUNT]);
// Just spike i (0-9)
void getEndSpike (int i, EndSpike *spike);
// Y of the exit portal (vanilla EndPodiumFeature's origin): the top of the
// island at 0, 0. The portal blocks are at this Y, the bedrock under them,
// and the bedrock pillar goes from here to Y + 3.
int getEndPortalY (void);
// The fountain's block at x, y, z when the portal is closed (air where the
// portal blocks go), or B_NONE outside of it. portal_y from getEndPortalY.
block_t getEndPodiumBlock (int x, int y, int z, int portal_y);

#endif
