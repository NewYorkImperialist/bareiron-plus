#ifndef H_STRONGHOLD
#define H_STRONGHOLD

#include <stdint.h>

#include "globals.h"
#include "ow_stronghold.h"

/*
 * The way to the End (src/stronghold.c): strongholds, eyes of ender and
 * the End portal.
 *
 * Like vanilla's first ring of strongholds, three of them sit 1280 to 2816
 * blocks from the origin, 120 degrees apart, placed from the world seed.
 * Each is vanilla's stronghold (StrongholdPieces, src/ow_stronghold.c):
 * corridors, crossings, libraries, prison cells and the portal room with
 * its 12 End portal frames around a lava pool, each already holding an eye
 * one time in ten. They're part of the Overworld's terrain (worldgen.c
 * overlays them on it), so filled frames and the portal are ordinary block
 * changes.
 */

// Eyes of ender in flight at once (a third throw ends the oldest one)
#define MAX_ENDER_EYES 2
// Eye entities are entity IDs ENDER_EYE_ENTITY_ID - index
#define ENDER_EYE_ENTITY_ID -120

// Stronghold i (0 to 2), assembled (cached: the pointer stays valid until
// the next call)
const SHStronghold *strongholdGet (int i);
// Assembles stronghold i into s (for the shared structure cache)
void strongholdAssemble (int i, SHStronghold *s);

// Whether x, y, z is inside a piece of a stronghold (vanilla's structure
// location predicate, for "Eye Spy")
uint8_t isInsideStronghold (int x, int y, int z);

// The block at x, y, z of the Overworld once strongholds are laid over
// `terrain` (the natural block there)
block_t strongholdOverlay (int x, int y, int z, block_t terrain);
// The same for out[0..n-1] (Y y0..) of column x, z, natural blocks in place
void strongholdOverlayColumn (int x, int z, int y0, int n, block_t *out);

// Writes the stronghold blocks of the 16x16x16 section at block
// coordinates cx, cy, cz over the terrain in chunk_section (before block
// changes are applied)
void applyStrongholdSection (int cx, int cy, int cz);

// Stronghold loot chests in the 16x16 column at x0, z0: up to max, returns
// how many. loot: SH_LOOT_CORRIDOR, SH_LOOT_CROSSING, SH_LOOT_LIBRARY.
int strongholdChests (int x0, int z0, int32_t (*out)[3], uint8_t *loot, int max);
// SH_LOOT_* of the stronghold chest at x, y, z, or 0 if there's none
uint8_t strongholdChestLoot (int x, int y, int z);

// The stronghold nearest to x, z: the middle of its portal (the lava pool
// inside the ring of frames). Returns 1 (there always is one).
int findNearestStronghold (int x, int z, int *ox, int *oy, int *oz);

// Use Item / Use Item On with an eye of ender in `hand` (0 main, 1 off).
// On an empty frame it puts the eye in (and opens the portal once all 12
// have one); used on nothing in the Overworld it throws the eye toward the
// nearest stronghold.
void useEnderEye (PlayerData *player, uint8_t hand, short x, short y, short z, uint8_t face);

// The exact X and Z from a player's last movement packet (eyes of ender
// fly from there, like vanilla)
void notePlayerExactPos (PlayerData *player, double x, double z);

// Every server tick, for each player in the game: End portal travel.
// Returns 1 if the player went to the End.
uint8_t tickPlayerStronghold (PlayerData *player);
// Thrown eyes of ender, once per server tick (in the Overworld's tick)
void tickEnderEyes ();

#endif
