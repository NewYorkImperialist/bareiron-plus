#ifndef H_WORLDSTRUCT
#define H_WORLDSTRUCT

#include <stdint.h>
#include "globals.h"

/*
 * Natural Overworld structures (src/worldstruct.c): villages, ruined
 * portals, shipwrecks, desert and jungle temples, mineshafts and buried
 * treasure, from vanilla 1.21.8's templates and piece code (strongholds:
 * stronghold.c). Like the terrain, every block is a function of the world
 * seed and its position: nothing is stored, and the board and the VM proxy
 * agree. Chests in them cost no RAM until a player opens (or breaks) one;
 * their loot comes from the seed and the chest's position.
 */

#define ST_NONE 0
#define ST_PORTAL 1
#define ST_DESERT 2
#define ST_JUNGLE 3
#define ST_SHIP 4
#define ST_TREASURE 5
#define ST_VILLAGE 6
#define ST_MINESHAFT 7

// Structure types in the shared structure cache (worldgen_nether.c, after
// the Nether's fortresses 1 and bastions 2)
#define NS_OW_FIRST 3
#define NS_OW_VILLAGE 3
#define NS_OW_MINESHAFT 4
#define NS_OW_STRONGHOLD 5

// Lays the structures over the terrain of the 16x16x16 section at block
// coordinates cx, cy, cz in chunk_section (before strongholds and block
// changes), and over out[0..n-1] (Y y0..) of column x, z
void applyOwStructSection (int cx, int cy, int cz);
void owStructColumn (int x, int z, int y0, int n, block_t *out);
// Whether trees and lakes stay away from column x, z
uint8_t structClaims (int32_t x, int32_t z);
// The highest Y of any structure block in the 16x16 column at block x0, z0
// (or -1)
int structMaxY (int32_t x0, int32_t z0);
// Natural chests in the 16x16 column at x0, z0: fills up to max positions,
// returns how many (they still have to be checked against getBlockAt)
int structChests (int32_t x0, int32_t z0, int32_t *xs, int16_t *ys, int32_t *zs, int max);
// Fills a natural chest's 27 slots (3 bytes each: item ID, count) at x, y, z.
// Returns 0 if there's no natural chest there.
uint8_t structChestLoot (int32_t x, int32_t y, int32_t z, uint8_t *slots);
// The items an unopened village furnace, smoker or blast furnace starts
// with (terrain: its natural block): input, fuel, output. 0 if it isn't one.
uint8_t structFurnaceLoot (int32_t x, int32_t y, int32_t z, block_t terrain, uint16_t *item, uint8_t *count);
// The nearest structure of a kind to x, z (its anchor). Returns 0 if none
// was found within the search range.
uint8_t findNearestStructure (uint8_t kind, int32_t x, int32_t z, int32_t *ox, int32_t *oy, int32_t *oz);
// The village whose region holds x, z, if there is one: its meeting
// point's middle (ax, az) and ground height (ay). Cheap (one candidate,
// cached), for the iron golem spawner in mobs.c.
uint8_t villageNear (int32_t x, int32_t z, int32_t *ax, int *ay, int32_t *az);
// A villager of a village (villageVillagers): where its template puts it,
// and its profession (VillagerProfession registry ID, VP_BABY for a baby)
typedef struct { int16_t x, z; uint8_t y, prof; } VillagerSpot;
// The villagers of the village whose region holds x, z, from its
// "villagers" pieces in piece order (up to max), unemployed ones given the
// nearest free job site's profession. Returns how many (0: no village);
// biome is the village type (0 plains, 1 desert, 2 savanna, 3 snowy,
// 4 taiga), ax, az its meeting point (as villageNear).
int villageVillagers (int32_t x, int32_t z, VillagerSpot *out, int max, uint8_t *biome, int32_t *ax, int32_t *az);
// The 64-bit seed vanilla's structure and feature code takes, from the
// world seed
int64_t owStructSeed (void);
// ST_* for a structure name ("village", "minecraft:shipwreck", ...), or ST_NONE
uint8_t structKindByName (const char *name, int len);

// The shared structure cache (worldgen_nether.c): the structure of type
// NS_OW_* at chunk (cx, cz), assembled by owAssembleSlot if needed; valid
// until the next call. box (if not NULL): x0, z0, x1, z1, y0, y1.
const void *sharedStructSlot (int type, int cx, int cz, const int16_t **box);
void owAssembleSlot (int type, int cx, int cz, void *slot, int16_t box[6]);

// The fully grown crops village farms get (VILLAGE_CROPS_GROWN): like
// their younger states, nothing to stand on and broken at once
#define GROWN_CROP_CASES case B_carrots_a7: case B_potatoes_a7: case B_beetroots_a3:

#endif
