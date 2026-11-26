#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "globals.h"
#include "tools.h"
#include "registries.h"
#include "worldgen.h"
#include "worldgen_end.h"
#include "procedures.h"
#include "packets.h"
#include "serialize.h"
#include "dimension.h"

/*
 * Dimensions: the Overworld, the Nether and the End.
 *
 * Only one dimension is loaded at a time: block_changes (120 KB) is the only
 * copy in memory, and there's no room for three. So the group always plays
 * in the same dimension, and when it changes dimension (switchDimension),
 * everyone online is taken along:
 *  - the dimension being left has its journal committed to flash, then
 *    block_changes is cleared and the new dimension's changes are loaded
 *    (serialize.c: each dimension has its own file and journal);
 *  - every player in the play state gets a Respawn into the new dimension,
 *    is placed at the arrival point (spread out a little) and gets their
 *    inventory, health, time and chunks again;
 *  - mobs are cleared (they only spawn in the Overworld for now).
 * Players who are offline or still logging in are moved to the arrival
 * point as well, so they join the group when they come in. dim.bin keeps the
 * current dimension and the arrival points across reboots.
 */

uint8_t current_dimension = DIM_overworld;
DimensionAnchor dimension_anchor[DIMENSION_COUNT];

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
    // World spawn, as it's always been
    *x = 8; *y = getHeightAt(8, 8) + 1; *z = 8;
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
  uint8_t below = getBlockAt(x, y - 1, z);
  if (isPassableBlock(below) || below == B_fire || below == B_soul_fire) return false;
  for (int i = 0; i < 2; i ++) {
    uint8_t block = getBlockAt(x, y + i, z);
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
        uint8_t block = k < 0 ? B_obsidian : B_air;
        if (getBlockAt(x, y, z) != block) storeBlockChange(x, y, z, block);
      }
    }
  }
}

static uint8_t isSavedPlayer (PlayerData *player) {
  for (int i = 0; i < 16; i ++) if (player->uuid[i]) return true;
  return false;
}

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
  }
}

// Spawns every player's entity for everyone else in the play state. Players
// still loading in show up when they're done (handlePlayerJoin). Not inlined:
// sc_spawnEntityPlayer takes a whole PlayerData copy on the stack.
__attribute__((noinline)) static void showPlayersToEachOther () {
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (!isInPlayState(player_data[i].client_fd)) continue;
    for (int j = 0; j < MAX_PLAYERS; j ++) {
      if (j == i || !isInPlayState(player_data[j].client_fd)) continue;
      if (player_data[j].flags & 0x20) continue;
      sc_spawnEntityPlayer(player_data[i].client_fd, player_data[j]);
    }
  }
}

int switchDimension (uint8_t target, int x, int y, int z, PlayerData *leader) {

  if (target >= DIMENSION_COUNT || target == current_dimension) return 1;
  uint8_t from = current_dimension;
  printf("Switching from dimension %d to %d\n", from, target);

  // Remember where the group left the Overworld, to bring it back there
  if (from == DIM_overworld && leader != NULL) {
    dimension_anchor[DIM_overworld] = (DimensionAnchor){ leader->x, leader->z, leader->y, true };
  }

  // Open chests point into block_changes, which is about to hold another
  // dimension's changes: close them (clients close theirs on the Respawn)
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (!(player_data[i].flags & 0x80)) continue;
    memset(player_data[i].craft_items, 0, sizeof(player_data[i].craft_items));
    player_data[i].flags &= ~0x80;
  }

  // Swap block changes: the old dimension's are already on flash once its
  // journal is committed; then load the new one's
  saveDimensionBlocks();
  for (int i = 0; i < MAX_BLOCK_CHANGES; i ++) block_changes[i].block = 0xFF;
  block_changes_count = 0;
  current_dimension = target;
  loadDimensionBlocks();

  // Where everyone arrives
  if (y == DIMENSION_FIND_Y) y = findArrivalY(&x, &z);
  if (y < 0) y = 0;
  if (y > 255) y = 255;
  if (target == DIM_the_end) restoreEndPlatform();
  dimension_anchor[target] = (DimensionAnchor){ (int16_t)x, (int16_t)z, (uint8_t)y, true };
  // Anything carved above must be on flash before dim.bin points here
  syncJournal();

  // Note the switch before moving anyone. If power is lost from here on,
  // the next boot finishes it (initSerializer).
  writeDimensionState(from, target);

  removeAllMobs();
  placeAllPlayersAtArrival();

  // Clients still logging in get the new dimension in their Login packet.
  // Everyone in the play state gets a Respawn into it first...
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    PlayerData *player = &player_data[i];
    if (!isInPlayState(player->client_fd)) continue;
    // Like vanilla, keep attributes and entity data (health) when changing
    // dimension, but not those of the dead or of someone just respawned
    uint8_t data_kept = 0x03;
    if (player->health == 0 || (player->flags & 0x02)) data_kept = 0;
    // The dead come back to life on the way, with the group
    if (player->health == 0) {
      short px = player->x, pz = player->z;
      uint8_t py = player->y;
      respawnPlayer(player);
      player->x = px; player->y = py; player->z = pz;
      player->grounded_y = py;
      player->flags &= ~0x02;
    }
    sc_respawnDimension(player->client_fd, target, data_kept);
    // A new dimension forgets that the difficulty is locked
    sc_changeDifficulty(player->client_fd, difficulty);
  }
  // ...then their position, inventory, health, time and chunks...
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (!isInPlayState(player_data[i].client_fd)) continue;
    spawnPlayer(&player_data[i]);
  }
  // ...and the other players, as a new dimension starts with no entities
  showPlayersToEachOther();

  // Positions first, then the dimension: the switch is complete
  writePlayerDataToDisk();
  writeDimensionState(target, target);

  return 0;

}

// Chat message about the dimension, to one player or (client_fd -1) everyone
// in the play state. Not inlined, to keep its buffer off the stack while a
// switch sends chunks.
__attribute__((noinline)) static void dimensionMessage (int client_fd, const char *format, const char *name, uint8_t dimension) {
  char message[64];
  int length = snprintf(message, sizeof(message), format, name, dimensionTitle(dimension));
  if (length >= (int)sizeof(message)) length = sizeof(message) - 1;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (!isInPlayState(player_data[i].client_fd)) continue;
    if (client_fd != -1 && player_data[i].client_fd != client_fd) continue;
    sc_systemChat(player_data[i].client_fd, message, length);
  }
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
  if (target == current_dimension) {
    dimensionMessage(player->client_fd, "§7%sEveryone is already in %s", "", target);
    return;
  }

  int x, y, z;
  getDefaultArrival(target, player->x, player->y, player->z, &x, &y, &z);
  if (switchDimension(target, x, y, z, player)) return;
  dimensionMessage(-1, "§7%s took everyone to %s", player->name, target);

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

__attribute__((weak)) uint8_t getNetherTerrainAt (int x, int y, int z) {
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
