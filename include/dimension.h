#ifndef H_DIMENSION
#define H_DIMENSION

#include <stdint.h>

#include "globals.h"

/*
 * Dimensions (see src/dimension.c). IDs are the dimension_type registry IDs
 * sent in the registry data: DIM_overworld 0, DIM_the_nether 1, DIM_the_end 2
 * (registries.h). The whole group is always in the same dimension.
 */
#define DIMENSION_COUNT 3

// Pass as the arrival Y to switchDimension to have a safe spot found
#define DIMENSION_FIND_Y -1

// Where the group arrived in a dimension (or, for the Overworld, where it
// left from). Players respawn there in the Nether and the End.
typedef struct {
  int16_t x, z;
  uint8_t y;
  uint8_t set; // false until the group has been there
} DimensionAnchor;

// The dimension everyone is in (and whose block changes are loaded)
extern uint8_t current_dimension;
extern DimensionAnchor dimension_anchor[DIMENSION_COUNT];

// Level name for Login and Respawn ("overworld", "the_nether", "the_end")
const char *dimensionName (uint8_t dimension);
// Sea level the client is told about (vanilla: 63, 32, 0)
uint8_t dimensionSeaLevel (uint8_t dimension);

// Where new players and respawning players appear in the current dimension
void getDimensionSpawn (short *x, uint8_t *y, short *z);
// Puts a player there (use this, not pointers into the packed PlayerData)
void moveToDimensionSpawn (PlayerData *player);

// Where !dim arrives in `target` when leaving from x, y, z: the Overworld
// position / NETHER_SCALE in the Nether (Y found later), the obsidian
// platform in the End, and in the Overworld the spot the group left from
// (or world spawn).
void getDefaultArrival (uint8_t target, int x, int y, int z, int *out_x, int *out_y, int *out_z);

// Takes everyone to `target`, arriving at x, y, z (target's coordinates).
// With y = DIMENSION_FIND_Y a safe spot near x, z is found (a small pocket
// is carved as a last resort). `leader` is who started it (a portal user or
// the !dim owner); leaving the Overworld remembers their position to return
// to. Returns non-zero if nothing happened.
int switchDimension (uint8_t target, int x, int y, int z, PlayerData *leader);

// Puts every saved player at the current dimension's arrival point, spread
// around it. Used by switchDimension and to finish an interrupted switch.
void placeAllPlayersAtArrival ();

// Owner chat command "!dim <overworld|nether|end>"; args follow "!dim"
void handleDimensionCommand (PlayerData *player, const char *args);

/*
 * The parts of the Nether generator (src/worldgen_nether.c, see
 * worldgen_nether.h) used here. dimension.c has weak fallbacks, so the
 * server still links (with a plain netherrack floor) without the generator.
 */
// Fills chunk_section with the 16x16x16 section at block coordinates
// x, y, z, block changes included (like buildChunkSection); returns its biome
uint8_t buildNetherChunkSection (int x, int y, int z);
// Bit i set: section i of the column at x, z is all air (block changes aside)
uint16_t getNetherAirSections (int x, int z);
// Terrain block at x, y, z, without block changes
uint8_t getNetherTerrainAt (int x, int y, int z);
uint8_t getNetherBiomeAt (int x, int z);
// Y a player can stand at in this column (feet), or -1 if there's none
int findNetherStandY (int x, int z);

#endif
