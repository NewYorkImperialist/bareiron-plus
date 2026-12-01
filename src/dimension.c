#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "globals.h"
#include "drops.h"
#include "tools.h"
#include "registries.h"
#include "worldgen.h"
#include "worldgen_end.h"
#include "procedures.h"
#include "packets.h"
#include "serialize.h"
#include "dimension.h"
#include "blockstore.h"

/*
 * Dimensions: the Overworld, the Nether and the End.
 *
 * Every player is in a dimension of their own (player_dimension), like
 * vanilla. Each dimension has its own block change store (blockstore.c)
 * and journal (serialize.c), so any of them can be loaded at the same
 * time; a store only holds the heap pages its dimension uses, plus a page
 * index in static memory. The Overworld is always loaded; the Nether and
 * the End are loaded when someone goes there (or joins there) and unloaded
 * once nobody has been in them for DIMENSION_UNLOAD_SECONDS, so nobody ever
 * has to be moved to make room. Mobs (mob_dimension), drops, projectiles,
 * fluids and falling blocks know their dimension.
 *
 * current_dimension is the dimension being worked on: getBlockAt,
 * makeBlockChange, terrain, mobs and broadcasts of block, entity and sound
 * packets all go by it. setDimension switches it (and the block store):
 * the main loop sets it to a client's dimension before handling their
 * packets, the server tick to each player's while ticking them and to each
 * loaded dimension while ticking its mobs, fluids and so on.
 *
 * switchDimension takes one player to another dimension; nobody else
 * moves. dim.bin keeps every player's dimension and the arrival points
 * across reboots (serialize.c).
 */

uint8_t current_dimension = DIM_overworld;
uint8_t player_dimension[MAX_PLAYERS];
uint8_t mob_dimension[MAX_MOBS];
DimensionAnchor dimension_anchor[DIMENSION_COUNT];
// Seconds a loaded dimension has had nobody in it (see tickDimensions)
static uint8_t empty_seconds[DIMENSION_COUNT];

void setDimension (uint8_t dimension) {
  if (dimension >= DIMENSION_COUNT) dimension = DIM_overworld;
  current_dimension = dimension;
  block_store = &block_stores[dimension];
  if (block_store->loaded) return;
  // Not loaded yet: its saved block changes come into memory now
  printf("Loading dimension %d\n", dimension);
  clearBlockChanges();
  block_store->loaded = true;
  loadDimensionBlocks();
  empty_seconds[dimension] = 0;
}

void enterPlayerDimension (PlayerData *player) {
  setDimension(player_dimension[player - player_data]);
}

uint8_t isDimensionLoaded (uint8_t dimension) {
  return dimension < DIMENSION_COUNT && block_stores[dimension].loaded;
}

// Whether a player is online (or logging in) in this dimension
static uint8_t anyoneIn (uint8_t dimension) {
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (player_data[i].client_fd != -1 && player_dimension[i] == dimension) return true;
  }
  return false;
}

// Saves an empty dimension's block changes and frees them, with whatever
// moves there (mobs, projectiles, primed TNT, falling blocks, fluid). Drops
// and fires wait in their slots for the next time it's loaded.
static void unloadDimension (uint8_t dimension) {
  #ifdef SYNC_WORLD_TO_DISK
  uint8_t was = current_dimension;
  setDimension(dimension);
  printf("Unloading dimension %d (nobody there)\n", dimension);
  removeDimensionEntities();
  saveDimensionBlocks();
  clearBlockChanges();
  block_store->loaded = false;
  setDimension(was == dimension ? DIM_overworld : was);
  #else
  (void)dimension;
  #endif
}

void tickDimensions () {
  if (server_ticks % (uint32_t)TICKS_PER_SECOND != 0) return;
  for (uint8_t d = 0; d < DIMENSION_COUNT; d ++) {
    if (d == DIM_overworld || !block_stores[d].loaded) continue;
    if (anyoneIn(d)) { empty_seconds[d] = 0; continue; }
    if (++ empty_seconds[d] >= DIMENSION_UNLOAD_SECONDS) unloadDimension(d);
  }
}

// How far around the target spot to look for somewhere to stand in the Nether
#define NETHER_SEARCH_RADIUS 8
// Height of the room carved when nothing nearby will do
#define NETHER_POCKET_Y 64

const char *dimensionName (uint8_t dimension) {
  static const char *const names[DIMENSION_COUNT] = { "overworld", "the_nether", "the_end" };
  return names[dimension < DIMENSION_COUNT ? dimension : 0];
}

// For chat messages
static const char *dimensionTitle (uint8_t dimension) {
  static const char *const titles[DIMENSION_COUNT] = { "the Overworld", "the Nether", "the End" };
  return titles[dimension < DIMENSION_COUNT ? dimension : 0];
}

uint8_t dimensionSeaLevel (uint8_t dimension) {
  if (dimension == DIM_the_nether) return 32;
  if (dimension == DIM_the_end) return 0;
  return 63;
}

void getDimensionSpawn (short *x, uint8_t *y, short *z) {
  DimensionAnchor *anchor = &dimension_anchor[current_dimension];
  if (current_dimension != DIM_overworld && anchor->set) {
    *x = anchor->x; *y = anchor->y; *z = anchor->z;
  } else if (current_dimension == DIM_the_end) {
    *x = END_SPAWN_X; *y = END_SPAWN_Y; *z = END_SPAWN_Z;
  } else if (current_dimension == DIM_the_nether) {
    int stand_y = findNetherStandY(0, 0);
    *x = 0; *y = stand_y < 0 ? NETHER_POCKET_Y : stand_y; *z = 0;
  } else {
    // World spawn, as it's always been, but on top of anything built (or
    // grown) there: respawning inside blocks would leave a player stuck
    int h = getHeightAt(8, 8) + 1;
    while (h < 254 && !(isPassableSpawnBlock(getBlockAt(8, h, 8)) && isPassableSpawnBlock(getBlockAt(8, h + 1, 8)))) h ++;
    *x = 8; *y = h; *z = 8;
  }
}

// PlayerData is packed, so its fields can't be written through pointers on
// the ESP32 (misaligned stores fault): copy them over instead. Not inlined,
// so spawnPlayer's stack frame doesn't grow.
__attribute__((noinline)) void moveToDimensionSpawn (PlayerData *player) {
  short x, z;
  uint8_t y;
  getDimensionSpawn(&x, &y, &z);
  player->x = x;
  player->y = y;
  player->z = z;
}

void getDefaultArrival (uint8_t target, int x, int y, int z, int *out_x, int *out_y, int *out_z) {
  DimensionAnchor *anchor = &dimension_anchor[target];
  if (target == DIM_the_nether) {
    // Nether distances are NETHER_SCALE times shorter. Coming from the End
    // there's no matching spot: go back to where the group last arrived.
    if (current_dimension == DIM_the_end && anchor->set) {
      *out_x = anchor->x; *out_z = anchor->z;
    } else {
      *out_x = div_floor(x, NETHER_SCALE); *out_z = div_floor(z, NETHER_SCALE);
    }
    *out_y = DIMENSION_FIND_Y;
  } else if (target == DIM_the_end) {
    *out_x = END_SPAWN_X; *out_y = END_SPAWN_Y; *out_z = END_SPAWN_Z;
  } else if (anchor->set) {
    // The Overworld: back where the group left it
    *out_x = anchor->x; *out_y = anchor->y; *out_z = anchor->z;
  } else {
    *out_x = 8; *out_y = getHeightAt(8, 8) + 1; *out_z = 8;
  }
}

// Whether a player fits at x, y, z: feet and head free (and not lava or
// fire), and something solid to stand on
static uint8_t canStandAt (int x, int y, int z) {
  if (y < 1 || y > 254) return false;
  block_t below = getBlockAt(x, y - 1, z);
  if (isPassableBlock(below) || below == B_fire || below == B_soul_fire) return false;
  for (int i = 0; i < 2; i ++) {
    block_t block = getBlockAt(x, y + i, z);
    if (!isPassableSpawnBlock(block) || block == B_fire || block == B_soul_fire) return false;
  }
  return true;
}

// Finds a safe height to arrive at near x, z in the (just loaded) current
// dimension, possibly moving x and z a little. Returns the Y.
// (Not inlined: switchDimension's stack frame stays small while it sends chunks.)
__attribute__((noinline)) static int findArrivalY (int *x, int *z) {

  if (current_dimension == DIM_the_nether) {
    // Ask the generator, column by column in growing rings around x, z,
    // then farther out along 8 directions
    for (int r = 0; r <= NETHER_SEARCH_RADIUS * 3; r ++) {
      for (int i = -r; i <= r; i ++) {
        for (int j = -r; j <= r; j ++) {
          if (abs(i) != r && abs(j) != r) continue;
          if (r > NETHER_SEARCH_RADIUS && ((r & 1) || (i != 0 && j != 0 && abs(i) != abs(j)))) continue;
          int y = findNetherStandY(*x + i, *z + j);
          if (y < 0 || !canStandAt(*x + i, y, *z + j)) continue;
          *x += i;
          *z += j;
          return y;
        }
      }
    }
    // Nothing nearby: carve a 3x3 room, 3 blocks high, with an obsidian
    // floor. Clients get it with their chunks.
    int y = NETHER_POCKET_Y;
    for (int i = -1; i <= 1; i ++) {
      for (int j = -1; j <= 1; j ++) {
        storeBlockChange(*x + i, y - 1, *z + j, B_obsidian);
        for (int k = 0; k < 3; k ++) storeBlockChange(*x + i, y + k, *z + j, B_air);
      }
    }
    return y;
  }

  int y;
  if (current_dimension == DIM_the_end) {
    y = getEndSurfaceY(*x, *z) + 1;
    // Over the void: the arrival platform instead
    if (y <= 0) { *x = END_SPAWN_X; *z = END_SPAWN_Z; return END_SPAWN_Y; }
  } else {
    y = getHeightAt(*x, *z) + 1;
  }
  // Climb out of anything built there
  while (y < 254 && !(isPassableSpawnBlock(getBlockAt(*x, y, *z)) && isPassableSpawnBlock(getBlockAt(*x, y + 1, *z)))) y ++;
  return y;

}

// Rebuilds the End's arrival platform (5x5 obsidian with 3 blocks of air
// above), like vanilla does every time someone arrives. The generator
// already makes it, so this only undoes players' changes there.
__attribute__((noinline)) static void restoreEndPlatform () {
  for (int i = -2; i <= 2; i ++) {
    for (int j = -2; j <= 2; j ++) {
      for (int k = -1; k <= 2; k ++) {
        int x = END_SPAWN_X + i, y = END_SPAWN_Y + k, z = END_SPAWN_Z + j;
        block_t block = k < 0 ? B_obsidian : B_air;
        if (getBlockAt(x, y, z) != block) storeBlockChange(x, y, z, block);
      }
    }
  }
}

static uint8_t isSavedPlayer (PlayerData *player) {
  for (int i = 0; i < 16; i ++) if (player->uuid[i]) return true;
  return false;
}

// For a world saved before players had dimensions of their own, whose
// group switch was interrupted (initSerializer): puts every saved player
// at current_dimension's arrival point, spread around it.
__attribute__((noinline)) void placeAllPlayersAtArrival () {
  // The arrival point and the free spots around it, so players don't all
  // stand in one place. Once they run out, players share them.
  static const int8_t spread[9][2] = {
    { 0, 0 }, { 1, 0 }, { 0, 1 }, { -1, 0 }, { 0, -1 }, { 1, 1 }, { -1, 1 }, { 1, -1 }, { -1, -1 }
  };
  DimensionAnchor *anchor = &dimension_anchor[current_dimension];
  int next = 0;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    PlayerData *player = &player_data[i];
    if (!isSavedPlayer(player)) continue;
    int dx = 0, dz = 0;
    for (int tries = 0; tries < 9; tries ++) {
      int k = next % 9;
      next ++;
      if (k != 0 && !canStandAt(anchor->x + spread[k][0], anchor->y, anchor->z + spread[k][1])) continue;
      dx = spread[k][0];
      dz = spread[k][1];
      break;
    }
    player->x = anchor->x + dx;
    player->y = anchor->y;
    player->z = anchor->z + dz;
    player->grounded_y = anchor->y;
    player_dimension[i] = current_dimension;
  }
}

int switchDimension (PlayerData *player, uint8_t target, int x, int y, int z) {

  int p = player - player_data;
  uint8_t from = player_dimension[p];
  if (target >= DIMENSION_COUNT || target == from || p < 0 || p >= MAX_PLAYERS) return 1;
  printf("Switching from dimension %d to %d (%.16s)\n", from, target, player->name);

  // Leaving: an open chest or furnace closes (the client closes its screen
  // on the Respawn), they get out of bed, and the others there stop seeing
  // them, their pearls in flight and their bow
  setDimension(from);
  returnCraftingItems(player);
  playerLeavesDimension(player);
  // Remember where the Overworld was left, to come back there with !dim
  if (from == DIM_overworld) {
    dimension_anchor[DIM_overworld] = (DimensionAnchor){ player->x, player->z, player->y, true };
  }

  // Arriving: the destination is loaded if nobody was there yet
  setDimension(target);
  player_dimension[p] = target;
  if (y == DIMENSION_FIND_Y) y = findArrivalY(&x, &z);
  if (y < 0) y = 0;
  if (y > 255) y = 255;
  if (target == DIM_the_end) restoreEndPlatform();
  dimension_anchor[target] = (DimensionAnchor){ (int16_t)x, (int16_t)z, (uint8_t)y, true };
  player->x = x;
  player->y = y;
  player->z = z;
  player->grounded_y = y;
  // Anything carved above must be on flash before dim.bin points here; if
  // power is lost before the player data is saved, dim.bin finishes it
  syncJournal();
  saveDimensionState(p);

  if (isInPlayState(player->client_fd)) {
    // Like vanilla, keep attributes and entity data (health) when changing
    // dimension, but not those of the dead or of someone just respawned
    uint8_t data_kept = 0x03;
    if (player->health == 0 || (player->flags & 0x02)) data_kept = 0;
    // The dead come back to life on the way
    if (player->health == 0) {
      respawnPlayer(player);
      player->x = x; player->y = y; player->z = z;
      player->grounded_y = y;
      player->flags &= ~0x02;
    }
    sc_respawnDimension(player->client_fd, target, data_kept);
    // A new dimension forgets that the difficulty is locked
    sc_changeDifficulty(player->client_fd, difficulty);
    // The new dimension's block changes, for the VM terrain proxy
    sc_terrainSync(player->client_fd);
    // Position, inventory, health, time and chunks...
    spawnPlayer(player);
    // ...and who and what is there, as a new dimension starts with no
    // entities (the others see this player once it has loaded in)
    sendDimensionEntitiesTo(player);
  }

  // Position first, then dim.bin without the trip: the switch is complete
  writePlayerDataToDisk();
  saveDimensionState(-1);
  return 0;

}

// Chat message about the dimension, to one player. Not inlined, to keep its
// buffer off the stack while a switch sends chunks.
__attribute__((noinline)) static void dimensionMessage (int client_fd, const char *format, uint8_t dimension) {
  char message[64];
  int length = snprintf(message, sizeof(message), format, dimensionTitle(dimension));
  if (length >= (int)sizeof(message)) length = sizeof(message) - 1;
  sc_systemChat(client_fd, message, length);
}

void handleDimensionCommand (PlayerData *player, const char *args) {

  // Takes a name, of which the first letter is enough ("!dim n")
  int target = -1;
  if (*args == ' ') {
    while (*args == ' ') args ++;
    if (!strncmp(args, "the_", 4)) args += 4;
    if ((*args | 32) == 'o') target = DIM_overworld;
    else if ((*args | 32) == 'n') target = DIM_the_nether;
    else if ((*args | 32) == 'e') target = DIM_the_end;
  }

  if (target == -1) {
    static const char usage[] = "§7Usage: !dim <overworld|nether|end>";
    sc_systemChat(player->client_fd, (char *)usage, sizeof(usage) - 1);
    return;
  }
  if (target == player_dimension[player - player_data]) {
    dimensionMessage(player->client_fd, "§7You are already in %s", target);
    return;
  }

  int x, y, z;
  int client_fd = player->client_fd;
  getDefaultArrival(target, player->x, player->y, player->z, &x, &y, &z);
  if (switchDimension(player, target, x, y, z)) return;
  dimensionMessage(client_fd, "§7Took you to %s", target);

}

/*
 * Stand-ins for the Nether generator (src/worldgen_nether.c), so the server
 * still links and has a Nether without it. Weak: the real functions replace
 * them. Bedrock at Y 0, lava up to Y 10, a netherrack floor up to Y 32,
 * open air, and a netherrack roof from Y 123 to 127.
 */
__attribute__((weak)) uint16_t getNetherAirSections (int x, int z) {
  return 0xFF00; // nothing above the roof
}

__attribute__((weak)) block_t getNetherTerrainAt (int x, int y, int z) {
  if (y <= 0) return B_bedrock;
  if (y <= 10) return B_lava;
  if (y <= 32) return B_netherrack;
  if (y >= 123 && y <= 127) return B_netherrack;
  return B_air;
}

__attribute__((weak)) uint8_t getNetherBiomeAt (int x, int z) {
  return W_nether_wastes;
}

__attribute__((weak)) int findNetherStandY (int x, int z) {
  return 33;
}

__attribute__((weak)) uint8_t buildNetherChunkSection (int x, int y, int z) {
  for (int address = 0; address < 4096; address ++) {
    // Each run of 8 blocks is stored in reverse (see buildChunkSection)
    chunk_section[(address & ~7) | (7 - (address & 7))] =
      getNetherTerrainAt(x + (address & 15), y + (address >> 8), z + ((address >> 4) & 15));
  }
  applyBlockChanges(x, y, z);
  return getNetherBiomeAt(x, z);
}
