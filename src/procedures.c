#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <errno.h>
#ifdef _WIN32
#include <winsock2.h>
#endif

#include "globals.h"
#include "tools.h"
#include "varnum.h"
#include "packets.h"
#include "registries.h"
#include "worldgen.h"
#include "structures.h"
#include "serialize.h"
#include "procedures.h"
#include "portal.h"
#include "dimension.h"
#include "mobs.h"

int client_states[MAX_PLAYERS * 2];

// Game rules owners can change at runtime (!difficulty, !keepinv)
uint8_t difficulty = DIFFICULTY;
uint8_t keep_inventory = KEEP_INVENTORY;

/*
 * Per-player combat state, by player_data slot. PlayerData is saved to
 * flash as raw bytes, so its layout can't change; this lives here instead
 * and starts over on every login and respawn. 5 bytes per player.
 */
#define COMBAT_ON_GROUND 0x01 // The last movement packet said "on ground"
#define COMBAT_FALLING 0x02   // In the air and moving down (critical hits)
#define COMBAT_BLOCKING 0x04  // Holding up a shield...
#define COMBAT_OFFHAND 0x08   // ...in the off hand
#define COMBAT_HALF_HP 0x10   // Half a health point of mob damage is owed
static struct {
  int16_t y[MAX_PLAYERS];  // Y from the last movement packet, in 1/64 blocks
  int8_t dy[MAX_PLAYERS];  // How much that changed Y, in 1/64 blocks
  uint8_t flags[MAX_PLAYERS];
  uint8_t shield_ticks[MAX_PLAYERS]; // Ticks the shield has been up (capped)
} combat;

static void resetCombatState (int p) {
  combat.y[p] = 0;
  combat.dy[p] = 0;
  combat.flags[p] = COMBAT_ON_GROUND;
  combat.shield_ticks[p] = 0;
}

void setClientState (int client_fd, int new_state) {
  // Look for a client state with a matching file descriptor
  for (int i = 0; i < MAX_PLAYERS * 2; i += 2) {
    if (client_states[i] != client_fd) continue;
    client_states[i + 1] = new_state;
    return;
  }
  // If the above failed, look for an unused client state slot
  for (int i = 0; i < MAX_PLAYERS * 2; i += 2) {
    if (client_states[i] != -1) continue;
    client_states[i] = client_fd;
    client_states[i + 1] = new_state;
    return;
  }
}

int getClientState (int client_fd) {
  for (int i = 0; i < MAX_PLAYERS * 2; i += 2) {
    if (client_states[i] != client_fd) continue;
    return client_states[i + 1];
  }
  return STATE_NONE;
}

int getClientIndex (int client_fd) {
  for (int i = 0; i < MAX_PLAYERS * 2; i += 2) {
    if (client_states[i] != client_fd) continue;
    return i;
  }
  return -1;
}

// Restores player data to initial state (fresh spawn)
void resetPlayerData (PlayerData *player) {
  player->health = 20;
  player->hunger = 20;
  player->saturation = 2500;
  player->x = 8;
  player->z = 8;
  player->y = 80;
  player->flags |= 0x02;
  player->grounded_y = 0;
  for (int i = 0; i < 41; i ++) {
    player->inventory_items[i] = 0;
    player->inventory_count[i] = 0;
  }
  for (int i = 0; i < 9; i ++) {
    player->craft_items[i] = 0;
    player->craft_count[i] = 0;
  }
  player->flags &= ~0x80;
}

// Brings a dead player back to life at world spawn. What they carried was
// already kept or cleared when they died (see handlePlayerDeath).
void respawnPlayer (PlayerData *player) {
  player->health = 20;
  player->hunger = 20;
  player->saturation = 2500;
  player->x = 8;
  player->z = 8;
  player->y = 80;
  // Makes spawnPlayer place them on the terrain at world spawn
  player->flags |= 0x02;
  player->grounded_y = 0;
  // A new life: no attack cooldown, eating, sneaking or sprinting
  player->flags &= ~(0x01 | 0x04 | 0x08 | 0x10);
  player->flagval_8 = 0;
  if (!(player->flags & 0x20)) player->flagval_16 = 0;
  resetCombatState(player - player_data);
}

// Assigns the given data to a player_data entry
int reservePlayerData (int client_fd, uint8_t *uuid, char *name) {

  // Names are verified by the Velocity proxy (online mode) but the UUID it
  // forwards differs from the one used before the proxy existed. Adopt the
  // new UUID for a saved player with the same name, so they keep their stuff.
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (player_data[i].name[0] && !strncmp(player_data[i].name, name, 16) &&
        memcmp(player_data[i].uuid, uuid, 16) != 0) {
      int taken = 0;
      for (int k = 0; k < MAX_PLAYERS; k ++)
        if (k != i && memcmp(player_data[k].uuid, uuid, 16) == 0) taken = 1;
      if (!taken) memcpy(player_data[i].uuid, uuid, 16);
      break;
    }
  }

  for (int i = 0; i < MAX_PLAYERS; i ++) {
    // Found existing player entry (UUID match)
    if (memcmp(player_data[i].uuid, uuid, 16) == 0) {
      // Set network file descriptor and username
      player_data[i].client_fd = client_fd;
      memcpy(player_data[i].name, name, 16);
      // Flag player as loading
      player_data[i].flags |= 0x20;
      player_data[i].flagval_16 = 0;
      // Reset their recently visited chunk list
      for (int j = 0; j < VISITED_HISTORY; j ++) {
        player_data[i].visited_x[j] = 32767;
        player_data[i].visited_z[j] = 32767;
      }
      resetCombatState(i);
      return 0;
    }
    // Search for unallocated player slots
    uint8_t empty = true;
    for (uint8_t j = 0; j < 16; j ++) {
      if (player_data[i].uuid[j] != 0) {
        empty = false;
        break;
      }
    }
    // Found free space for a player, initialize default parameters
    if (empty) {
      if (player_data_count >= MAX_PLAYERS) return 1;
      player_data[i].client_fd = client_fd;
      player_data[i].flags |= 0x20;
      player_data[i].flagval_16 = 0;
      memcpy(player_data[i].uuid, uuid, 16);
      memcpy(player_data[i].name, name, 16);
      resetPlayerData(&player_data[i]);
      resetCombatState(i);
      player_data_count ++;
      return 0;
    }
  }

  return 1;

}

int getPlayerData (int client_fd, PlayerData **output) {
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (player_data[i].client_fd == client_fd) {
      *output = &player_data[i];
      return 0;
    }
  }
  return 1;
}

// Returns the player with the given name, or NULL if not found
PlayerData *getPlayerByName (int start_offset, int end_offset, uint8_t *buffer) {
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (player_data[i].client_fd == -1) continue;
    int j;
    for (j = start_offset; j < end_offset && j < 256 && buffer[j] != ' '; j++) {
      if (player_data[i].name[j - start_offset] != buffer[j]) break;
    }
    if ((j == end_offset || buffer[j] == ' ') && j < 256) {
      return &player_data[i];
    }
  }
  return NULL;
}


// Marks a client as disconnected and cleans up player data
// Whether this player slot's join has been announced on the current connection
static uint8_t join_announced[MAX_PLAYERS];

void handlePlayerDisconnect (int client_fd) {
  // Search for a corresponding player in the player data array
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (player_data[i].client_fd != client_fd) continue;
    // Mark the player as being offline
    player_data[i].client_fd = -1;
    join_announced[i] = false;
    // Prepare leave message for broadcast
    uint8_t player_name_len = strlen(player_data[i].name);
    strcpy((char *)recv_buffer, player_data[i].name);
    strcpy((char *)recv_buffer + player_name_len, " left the game");
    // Broadcast this player's leave to all other connected clients
    for (int j = 0; j < MAX_PLAYERS; j ++) {
      if (player_data[j].client_fd == client_fd) continue;
      if (player_data[j].flags & 0x20) continue;
      if (!isInPlayState(player_data[j].client_fd)) continue;
      // Send chat message
      sc_systemChat(player_data[j].client_fd, (char *)recv_buffer, 14 + player_name_len);
      // Remove leaving player's entity
      sc_removeEntity(player_data[j].client_fd, client_fd);
    }
    break;
  }
  // Find the client state entry and reset it
  for (int i = 0; i < MAX_PLAYERS * 2; i += 2) {
    if (client_states[i] == client_fd) {
      client_states[i] = -1;
      return;
    }
  }
}

// Marks a client as connected and broadcasts their data to other players
void handlePlayerJoin (PlayerData* player) {

  // Clients also send Player Loaded after every respawn: only the first
  // one of a connection is an actual join worth announcing in chat
  uint8_t announce = !join_announced[player - player_data];
  join_announced[player - player_data] = true;

  // Prepare join message for broadcast
  uint8_t player_name_len = strlen(player->name);
  strcpy((char *)recv_buffer, player->name);
  strcpy((char *)recv_buffer + player_name_len, " joined the game");

  // Inform other clients (and the joining client) of the player's name and entity
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    // Skip offline slots and clients still logging in (play packets kick them)
    if (!isInPlayState(player_data[i].client_fd)) continue;
    if (announce) sc_systemChat(player_data[i].client_fd, (char *)recv_buffer, 16 + player_name_len);
    sc_playerInfoUpdateAddPlayer(player_data[i].client_fd, *player);
    if (player_data[i].client_fd != player->client_fd) {
      sc_spawnEntityPlayer(player_data[i].client_fd, *player);
    }
  }

  // Clear "client loading" flag and fallback timer
  player->flags &= ~0x20;
  player->flagval_16 = 0;

}

// The main loop's client slots. Timeouts deep inside a send or receive call
// disconnectClient with only a copy of the fd; without this, the closed fd
// number would stay in its slot and get mixed up with the next socket that
// reuses that number.
static int *client_slots = NULL;
void registerClientSlots (int *slots) {
  client_slots = slots;
}

void disconnectClient (int *client_fd, int cause) {
  // Work on a copy: client_fd may point into client_slots, cleared below
  int fd = *client_fd;
  if (fd == -1) return;
  discard_send(fd);
  clearOwnerAuth(fd);
  setFramed(fd, false);
  setTrusted(fd, false);
  stopChunkQueue(fd);
  client_count --;
  setClientState(fd, STATE_NONE);
  handlePlayerDisconnect(fd);
  #ifdef _WIN32
  closesocket(fd);
  printf("Disconnected client %d, cause: %d, errno: %d\n", fd, cause, WSAGetLastError());
  #else
  close(fd);
  printf("Disconnected client %d, cause: %d, errno: %d\n\n", fd, cause, errno);
  #endif
  *client_fd = -1;
  if (client_slots) {
    for (int i = 0; i < MAX_PLAYERS; i ++) {
      if (client_slots[i] == fd) client_slots[i] = -1;
    }
  }
}

uint8_t serverSlotToClientSlot (int window_id, uint8_t slot) {

  if (window_id == 0) { // player inventory

    if (slot < 9) return slot + 36;
    if (slot >= 9 && slot <= 35) return slot;
    if (slot == 40) return 45;
    if (slot >= 36 && slot <= 39) return 44 - slot;
    if (slot >= 41 && slot <= 44) return slot - 40;

  } else if (window_id == 12) { // crafting table

    if (slot >= 41 && slot <= 49) return slot - 40;
    return serverSlotToClientSlot(0, slot - 1);

  } else if (window_id == 14) { // furnace

    if (slot >= 41 && slot <= 43) return slot - 41;
    return serverSlotToClientSlot(0, slot + 6);

  }

  return 255;
}

uint8_t clientSlotToServerSlot (int window_id, uint8_t slot) {

  if (window_id == 0) { // player inventory

    if (slot >= 36 && slot <= 44) return slot - 36;
    if (slot >= 9 && slot <= 35) return slot;
    if (slot == 45) return 40;
    if (slot >= 5 && slot <= 8) return 44 - slot;

    // map inventory crafting slots to player data crafting grid (semi-hack)
    // this abuses the fact that the buffers are adjacent in player data
    if (slot == 1) return 41;
    if (slot == 2) return 42;
    if (slot == 3) return 44;
    if (slot == 4) return 45;

  } else if (window_id == 12) { // crafting table

    // same crafting offset overflow hack as above
    if (slot >= 1 && slot <= 9) return 40 + slot;
    // the rest of the slots are identical, just shifted by one
    if (slot >= 10 && slot <= 45) return clientSlotToServerSlot(0, slot - 1);

  } else if (window_id == 14) { // furnace

    // move furnace items to the player's crafting grid
    // this lets us put them back in the inventory once the window closes
    if (slot <= 2) return 41 + slot;
    // the rest of the slots are identical, just shifted by 6
    if (slot >= 3 && slot <= 38) return clientSlotToServerSlot(0, slot + 6);

  }
  #ifdef ALLOW_CHESTS
  else if (window_id == 2) { // chest

    // overflow chest slots into crafting grid
    // technically invalid, expected to be handled on a per-case basis
    if (slot <= 26) return 41 + slot;
    // the rest of the slots are identical, just shifted by 18
    if (slot >= 27 && slot <= 62) return clientSlotToServerSlot(0, slot - 18);

  }
  #endif

  return 255;
}

int givePlayerItem (PlayerData *player, uint16_t item, uint8_t count) {

  if (item == 0 || count == 0) return 0;

  uint8_t slot = 255;
  uint8_t stack_size = getItemStackSize(item);

  for (int i = 0; i < 41; i ++) {
    if (player->inventory_items[i] == item && player->inventory_count[i] <= stack_size - count) {
      slot = i;
      break;
    }
  }

  if (slot == 255) {
    for (int i = 0; i < 41; i ++) {
      if (player->inventory_count[i] == 0) {
        slot = i;
        break;
      }
    }
  }

  // Fail to assign item if slot is outside of main inventory
  if (slot >= 36) return 1;

  player->inventory_items[slot] = item;
  player->inventory_count[slot] += count;
  sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), player->inventory_count[slot], item);

  return 0;

}

// Sends the full sequence for spawning the player to the client
/*
 * Chunk loading queue. Instead of sending every new chunk at once (which
 * took seconds over the tunnel, during which digs and movement weren't
 * read), each player has a bitmask of which chunks in their view square
 * the client has. The main loop sends one missing chunk at a time,
 * nearest first, and handles incoming packets in between.
 */
#define VIEW_SIDE (2 * VIEW_DISTANCE + 1)
static uint64_t chunk_loaded[MAX_PLAYERS];
static uint8_t chunk_queue_active[MAX_PLAYERS];

static int chunkBit (int i, int j) {
  return (i + VIEW_DISTANCE) * VIEW_SIDE + (j + VIEW_DISTANCE);
}

// Moves the player's view center, keeping track of chunks still in view
void recenterChunks (PlayerData *player, short new_x, short new_z) {
  int p = player - player_data;
  short old_x = player->visited_x[VISITED_HISTORY - 1];
  short old_z = player->visited_z[VISITED_HISTORY - 1];
  uint64_t old_mask = chunk_queue_active[p] ? chunk_loaded[p] : 0, new_mask = 0;
  for (int i = -VIEW_DISTANCE; i <= VIEW_DISTANCE; i ++) {
    for (int j = -VIEW_DISTANCE; j <= VIEW_DISTANCE; j ++) {
      int oi = new_x + i - old_x, oj = new_z + j - old_z;
      if (abs(oi) > VIEW_DISTANCE || abs(oj) > VIEW_DISTANCE) continue;
      if (old_mask & (1ULL << chunkBit(oi, oj))) new_mask |= 1ULL << chunkBit(i, j);
    }
  }
  chunk_loaded[p] = new_mask;
  chunk_queue_active[p] = true;
  player->visited_x[VISITED_HISTORY - 1] = new_x;
  player->visited_z[VISITED_HISTORY - 1] = new_z;
  sc_setCenterChunk(player->client_fd, new_x, new_z);
}

// Sends the nearest chunk the player is missing. Returns 1 if one was sent.
int sendNextChunk (PlayerData *player) {
  int p = player - player_data;
  if (!chunk_queue_active[p]) return 0;
  uint64_t all = (VIEW_SIDE * VIEW_SIDE == 64) ? ~0ULL : (1ULL << (VIEW_SIDE * VIEW_SIDE)) - 1;
  if ((chunk_loaded[p] & all) == all) return 0;
  short cx = player->visited_x[VISITED_HISTORY - 1];
  short cz = player->visited_z[VISITED_HISTORY - 1];
  for (int r = 0; r <= VIEW_DISTANCE; r ++) {
    for (int i = -r; i <= r; i ++) {
      for (int j = -r; j <= r; j ++) {
        if (abs(i) != r && abs(j) != r) continue; // only this ring
        int bit = chunkBit(i, j);
        if (chunk_loaded[p] & (1ULL << bit)) continue;
        chunk_loaded[p] |= 1ULL << bit;
        sc_chunkDataAndUpdateLight(player->client_fd, cx + i, cz + j);
        return 1;
      }
    }
  }
  return 0;
}

void stopChunkQueue (int client_fd) {
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    if (player_data[p].client_fd == client_fd) chunk_queue_active[p] = false;
  }
}

void spawnPlayer (PlayerData *player) {

  // Player spawn coordinates, initialized to placeholders
  float spawn_x = 8.5f, spawn_y = 80.0f, spawn_z = 8.5f;
  float spawn_yaw = 0.0f, spawn_pitch = 0.0f;

  if (player->flags & 0x02) { // Is this a new player?
    // World spawn on top of the terrain, or in the Nether and the End,
    // where the group arrived
    moveToDimensionSpawn(player);
    spawn_x = (float)player->x + 0.5f;
    spawn_y = player->y;
    spawn_z = (float)player->z + 0.5f;
    player->flags &= ~0x02;
  } else { // Not a new player
    // Calculate spawn position from player data
    spawn_x = (float)player->x + 0.5;
    spawn_y = player->y;
    spawn_z = (float)player->z + 0.5;
    spawn_yaw = player->yaw * 180 / 127;
    spawn_pitch = player->pitch * 90 / 127;
  }

  // A teleport is not a fall: reset the height fall damage is measured from
  player->grounded_y = player->y;

  // Teleport player to spawn coordinates (first pass)
  sc_synchronizePlayerPosition(player->client_fd, spawn_x, spawn_y, spawn_z, spawn_yaw, spawn_pitch);

  task_yield(); // Check task timer between packets

  // Clear crafting grid residue, unlock craft_items
  for (int i = 0; i < 9; i++) {
    player->craft_items[i] = 0;
    player->craft_count[i] = 0;
  }
  player->flags &= ~0x80;

  // Sync client inventory and hotbar
  for (uint8_t i = 0; i < 41; i ++) {
    sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, i), player->inventory_count[i], player->inventory_items[i]);
  }
  sc_setHeldItem(player->client_fd, player->hotbar);
  // Sync client health and hunger
  sc_setHealth(player->client_fd, player->health, player->hunger, player->saturation);
  // Sync client clock time
  sc_updateTime(player->client_fd, world_time);

  #ifdef ENABLE_PLAYER_FLIGHT
  if (GAMEMODE != 1 && GAMEMODE != 3) {
    // Give the player flight (for testing)
    sc_playerAbilities(player->client_fd, 0x04);
  }
  #endif

  // Calculate player's chunk coordinates
  short _x = div_floor(player->x, 16), _z = div_floor(player->z, 16);

  // Indicate that we're about to send chunk data
  sc_setDefaultSpawnPosition(player->client_fd, 8, 80, 8);
  sc_startWaitingForChunks(player->client_fd);
  // Start with nothing loaded, send the chunk the player stands in right
  // away (so they don't fall), and let the main loop send the rest.
  int p = player - player_data;
  chunk_queue_active[p] = false;
  recenterChunks(player, _x, _z);

  task_yield(); // Check task timer between packets

  int64_t chunk_t0 = get_program_time();
  sendNextChunk(player);
  printf("[STATS] spawn chunk sent in %lld ms\n", (get_program_time() - chunk_t0) / 1000);
  // Re-teleport player now that the ground under them exists
  sc_synchronizePlayerPosition(player->client_fd, spawn_x, spawn_y, spawn_z, spawn_yaw, spawn_pitch);

  task_yield(); // Check task timer between packets

}

// Broadcasts a player's entity metadata (sneak/sprint state) to other players
void broadcastPlayerMetadata (PlayerData *player) {
  uint8_t sneaking = (player->flags & 0x04) != 0;
  uint8_t sprinting = (player->flags & 0x08) != 0;

  uint8_t entity_bit_mask = 0;
  if (sneaking) entity_bit_mask |= 0x02;
  if (sprinting) entity_bit_mask |= 0x08;

  int pose = 0;
  if (sneaking) pose = 5;

  EntityData metadata[] = {
    {
      0,                   // Index (Entity Bit Mask)
      0,                   // Type (Byte)
      { entity_bit_mask }, // Value
    },
    {
      6,        // Index (Pose),
      21,       // Type (Pose),
      { pose }, // Value (Standing)
    }
  };

  for (int i = 0; i < MAX_PLAYERS; i ++) {
    PlayerData* other_player = &player_data[i];
    int client_fd = other_player->client_fd;

    if (client_fd == -1) continue;
    if (client_fd == player->client_fd) continue;
    if (other_player->flags & 0x20) continue;

    sc_setEntityMetadata(client_fd, player->client_fd, metadata, 2);
  }
}

// Sends a mob's entity metadata to the given player.
// If client_fd is -1, broadcasts to all player
void broadcastMobMetadata (int client_fd, int entity_id) {

  int mob_index = -entity_id - 2;
  if (mob_index < 0 || mob_index >= MAX_MOBS) return;
  MobData *mob = &mob_data[mob_index];

  // A joining player also needs skeletons' bows, angry endermen and
  // charging blazes (src/mobs.c)
  if (client_fd != -1) sendMobExtras(client_fd, mob_index);

  EntityData *metadata;
  size_t length;

  switch (mob->type) {
    case 106: // Sheep
      if (!((mob->data >> 5) & 1)) // Don't send metadata if sheep isn't sheared
        return;

      metadata = malloc(sizeof *metadata);
      metadata[0] = (EntityData){
        17,                // Index (Sheep Bit Mask),
        0,                 // Type (Byte),
        { (uint8_t)0x10 }, // Value
      };
      length = 1;

      break;

    default: return;
  }

  if (client_fd == -1) {
    for (int i = 0; i < MAX_PLAYERS; i ++) {
      PlayerData* player = &player_data[i];
      client_fd = player->client_fd;

      if (client_fd == -1) continue;
      if (player->flags & 0x20) continue;

      sc_setEntityMetadata(client_fd, entity_id, metadata, length);
    }
  } else {
    sc_setEntityMetadata(client_fd, entity_id, metadata, length);
  }

  free(metadata);
}

uint8_t getBlockChange (short x, uint8_t y, short z) {
  for (int i = 0; i < block_changes_count; i ++) {
    if (block_changes[i].block == 0xFF) continue;
    if (
      block_changes[i].x == x &&
      block_changes[i].y == y &&
      block_changes[i].z == z
    ) return block_changes[i].block;
    #ifdef ALLOW_CHESTS
      // Skip chest contents
      if (block_changes[i].block == B_chest) i += 14;
    #endif
  }
  return 0xFF;
}

// Handle running out of memory for new block changes
void failBlockChange (short x, uint8_t y, short z, uint8_t block) {

  // Get previous block at this location
  uint8_t before = getBlockAt(x, y, z);

  // Broadcast a new update to all players
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (player_data[i].client_fd == -1) continue;
    if (player_data[i].flags & 0x20) continue;
    // Reset the block they tried to change
    sc_blockUpdate(player_data[i].client_fd, x, y, z, before);
    // Broadcast a chat message warning about the limit
    sc_systemChat(player_data[i].client_fd, "Block changes limit exceeded. Restore original terrain to continue.", 67);
  }

}

uint8_t makeBlockChange (short x, uint8_t y, short z, uint8_t block) {

  // Transmit block update to all in-game clients
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (player_data[i].client_fd == -1) continue;
    if (player_data[i].flags & 0x20) continue;
    sc_blockUpdate(player_data[i].client_fd, x, y, z, block);
  }

  return storeBlockChange(x, y, z, block);

}

// Records a block change (and saves it) without telling any client. For
// changes clients get with their chunks, like a dimension's arrival spot.
uint8_t storeBlockChange (short x, uint8_t y, short z, uint8_t block) {

  // Calculate terrain at these coordinates and compare it to the input block.
  // Since block changes get overlayed on top of terrain, we don't want to
  // store blocks that don't differ from the base terrain.
  uint8_t is_base_block = block == getTerrainBlock(x, y, z);

  // In the block_changes array, 0xFF indicates a missing/restored entry.
  // We track the position of the first such "gap" for when the operation
  // isn't replacing an existing block change.
  int first_gap = block_changes_count;

  // Prioritize replacing entries with matching coordinates
  // This prevents having conflicting entries for one set of coordinates
  for (int i = 0; i < block_changes_count; i ++) {
    if (block_changes[i].block == 0xFF) {
      if (first_gap == block_changes_count) first_gap = i;
      continue;
    }
    if (
      block_changes[i].x == x &&
      block_changes[i].y == y &&
      block_changes[i].z == z
    ) {
      // Last entry touched by this change, so all of it gets saved
      int last = i;
      #ifdef ALLOW_CHESTS
      // When replacing chests, clear following 14 entries too (item data).
      // They must be saved as well: otherwise the old item bytes come back
      // from flash after a reboot and load as random block changes.
      if (block_changes[i].block == B_chest) {
        for (int j = 1; j < 15; j ++) block_changes[i + j].block = 0xFF;
        last = i + 14;
      }
      #endif
      if (is_base_block) block_changes[i].block = 0xFF;
      else {
        #ifdef ALLOW_CHESTS
        // When placing chests, just unallocate the target block and fall
        // through to the chest-specific routine below.
        if (block == B_chest) {
          block_changes[i].block = 0xFF;
          if (first_gap > i) first_gap = i;
          #ifndef DISK_SYNC_BLOCKS_ON_INTERVAL
          writeBlockChangesToDisk(i, last);
          #endif
          break;
        }
        #endif
        block_changes[i].block = block;
      }
      #ifndef DISK_SYNC_BLOCKS_ON_INTERVAL
      writeBlockChangesToDisk(i, last);
      #endif
      return 0;
    }
  }

  // Don't create a new entry if it contains the base terrain block
  if (is_base_block) return 0;

  #ifdef ALLOW_CHESTS
  if (block == B_chest) {
    // Chests require 15 entries total, so for maximum space-efficiency,
    // we have to find a continuous gap that's at least 15 slots wide.
    // By design, this loop also continues past the current search range,
    // which naturally appends the chest to the end if a gap isn't found.
    int last_real_entry = first_gap - 1;
    for (int i = first_gap; i <= block_changes_count + 15; i ++) {
      if (i >= MAX_BLOCK_CHANGES) break; // No more space, trigger failBlockChange

      if (block_changes[i].block != 0xFF) {
        last_real_entry = i;
        continue;
      }
      if (i - last_real_entry != 15) continue;
      // A wide enough gap has been found, assign the chest
      block_changes[last_real_entry + 1].x = x;
      block_changes[last_real_entry + 1].y = y;
      block_changes[last_real_entry + 1].z = z;
      block_changes[last_real_entry + 1].block = block;
      // Zero out the following 14 entries for item data
      for (int i = 2; i <= 15; i ++) {
        block_changes[last_real_entry + i].x = 0;
        block_changes[last_real_entry + i].y = 0;
        block_changes[last_real_entry + i].z = 0;
        block_changes[last_real_entry + i].block = 0;
      }
      // Extend future search range if necessary
      if (i >= block_changes_count) {
        block_changes_count = i + 1;
      }
      // Write changes to disk (if applicable)
      #ifndef DISK_SYNC_BLOCKS_ON_INTERVAL
      writeBlockChangesToDisk(last_real_entry + 1, last_real_entry + 15);
      #endif
      return 0;
    }
    // If we're here, no changes were made
    failBlockChange(x, y, z, block);
    return 1;
  }
  #endif

  // Handle running out of memory for new block changes
  if (first_gap == MAX_BLOCK_CHANGES) {
    failBlockChange(x, y, z, block);
    return 1;
  }

  // Fall back to storing the change at the first possible gap
  block_changes[first_gap].x = x;
  block_changes[first_gap].y = y;
  block_changes[first_gap].z = z;
  block_changes[first_gap].block = block;
  // Write change to disk (if applicable)
  #ifndef DISK_SYNC_BLOCKS_ON_INTERVAL
  writeBlockChangesToDisk(first_gap, first_gap);
  #endif
  // Extend future search range if we've appended to the end
  if (first_gap == block_changes_count) {
    block_changes_count ++;
  }

  return 0;
}

// Returns the result of mining a block, taking into account the block type and tools
// Probability numbers obtained with this formula: N = floor(P * (2 ^ 32))
uint16_t getMiningResult (uint16_t held_item, uint8_t block) {

  switch (block) {

    case B_oak_leaves:
      if (held_item == I_shears) return I_oak_leaves;
      uint32_t r = fast_rand();
      if (r < 21474836) return I_apple; // 0.5%
      if (r < 85899345) return I_stick; // 2%
      if (r < 214748364) return I_oak_sapling; // 5%
      return 0;
      break;

    case B_gravel:
      // Always flint (vanilla: 10%), it's needed for flint and steel
      return I_flint;

    case B_stone:
    case B_cobblestone:
    case B_stone_slab:
    case B_cobblestone_slab:
    case B_sandstone:
    case B_furnace:
    case B_coal_ore:
    case B_iron_ore:
    case B_iron_block:
    case B_gold_block:
    case B_diamond_block:
    case B_redstone_block:
    case B_coal_block:
      // Check if player is holding (any) pickaxe
      if (
        held_item != I_wooden_pickaxe &&
        held_item != I_stone_pickaxe &&
        held_item != I_iron_pickaxe &&
        held_item != I_golden_pickaxe &&
        held_item != I_diamond_pickaxe &&
        held_item != I_netherite_pickaxe
      ) return 0;
      break;

    case B_gold_ore:
    case B_redstone_ore:
    case B_diamond_ore:
      // Check if player is holding an iron (or better) pickaxe
      if (
        held_item != I_iron_pickaxe &&
        held_item != I_golden_pickaxe &&
        held_item != I_diamond_pickaxe &&
        held_item != I_netherite_pickaxe
      ) return 0;
      break;

    case B_snow:
      // Check if player is holding (any) shovel
      if (
        held_item != I_wooden_shovel &&
        held_item != I_stone_shovel &&
        held_item != I_iron_shovel &&
        held_item != I_golden_shovel &&
        held_item != I_diamond_shovel &&
        held_item != I_netherite_shovel
      ) return 0;
      break;

    default: break;
  }

  return B_to_I[block];

}

// Rolls a random number to determine whether the player's tool should break
void bumpToolDurability (PlayerData *player) {

  uint16_t held_item = player->inventory_items[player->hotbar];

  // In order to avoid storing durability data, items break randomly with
  // the probability weighted based on vanilla durability.
  uint32_t r = fast_rand();
  if (
    ((held_item == I_wooden_pickaxe || held_item == I_wooden_axe || held_item == I_wooden_shovel) && r < 72796055) ||
    ((held_item == I_stone_pickaxe || held_item == I_stone_axe || held_item == I_stone_shovel) && r < 32786009) ||
    ((held_item == I_iron_pickaxe || held_item == I_iron_axe || held_item == I_iron_shovel) && r < 17179869) ||
    ((held_item == I_golden_pickaxe || held_item == I_golden_axe || held_item == I_golden_shovel) && r < 134217728) ||
    ((held_item == I_diamond_pickaxe || held_item == I_diamond_axe || held_item == I_diamond_shovel) && r < 2751420) ||
    ((held_item == I_netherite_pickaxe || held_item == I_netherite_axe || held_item == I_netherite_shovel) && r < 2114705) ||
    (held_item == I_shears && r < 18046081)
  ) {
    player->inventory_items[player->hotbar] = 0;
    player->inventory_count[player->hotbar] = 0;
    sc_entityEvent(player->client_fd, player->client_fd, 47);
    sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, player->hotbar), 0, 0);
  }

}

// Checks whether the given block would be mined instantly with the held tool
uint8_t isInstantlyMined (PlayerData *player, uint8_t block) {

  uint16_t held_item = player->inventory_items[player->hotbar];

  if (
    block == B_snow ||
    block == B_snow_block
  ) return (
    held_item == I_stone_shovel ||
    held_item == I_iron_shovel ||
    held_item == I_diamond_shovel ||
    held_item == I_netherite_shovel ||
    held_item == I_golden_shovel
  );

  if (block == B_oak_leaves)
    return held_item == I_shears;

  return (
    block == B_dead_bush ||
    block == B_short_grass ||
    block == B_torch ||
    block == B_lily_pad ||
    block == B_oak_sapling ||
    // Punching fire puts it out
    block == B_fire ||
    block == B_soul_fire
  );

}

// Checks whether the given block has to have something beneath it
uint8_t isColumnBlock (uint8_t block) {
  return (
    block == B_snow ||
    block == B_moss_carpet ||
    block == B_cactus ||
    block == B_short_grass ||
    block == B_dead_bush ||
    block == B_sand ||
    block == B_gravel ||
    block == B_torch ||
    block == B_oak_sapling ||
    block == B_fire ||
    block == B_soul_fire
  );
}

// Checks whether the given block is non-solid
uint8_t isPassableBlock (uint8_t block) {
  return (
    block == B_air ||
    (block >= B_water && block < B_water + 8) ||
    (block >= B_lava && block < B_lava + 4) ||
    block == B_snow ||
    block == B_moss_carpet ||
    block == B_short_grass ||
    block == B_dead_bush ||
    block == B_torch ||
    block == B_fire ||
    block == B_soul_fire ||
    block == B_nether_portal ||
    block == B_nether_portal_z
  );
}
// Checks whether the given block is non-solid and spawnable
uint8_t isPassableSpawnBlock (uint8_t block) {
    if ((block >= B_water && block < B_water + 8) ||
        (block >= B_lava && block < B_lava + 4) ||
        block == B_fire || block == B_soul_fire ||
        block == B_nether_portal || block == B_nether_portal_z)
    {
        return 0;
    }
    return isPassableBlock(block);
}

// Checks whether the given block can be replaced by another block
uint8_t isReplaceableBlock (uint8_t block) {
  return (
    block == B_air ||
    (block >= B_water && block < B_water + 8) ||
    (block >= B_lava && block < B_lava + 4) ||
    block == B_short_grass ||
    block == B_snow ||
    block == B_fire ||
    block == B_soul_fire
  );
}

uint8_t isReplaceableFluid (uint8_t block, uint8_t level, uint8_t fluid) {
  uint8_t water = block >= B_water && block < B_water + 8;
  uint8_t lava = block >= B_lava && block < B_lava + 4;
  // The same fluid, farther from its source
  if (fluid == B_water ? water : lava) return block - fluid > level;
  // Water and lava don't flow into each other, they harden (fluidContact)
  if (water || lava) return false;
  return isReplaceableBlock(block);
}

// Checks whether the given item can be used in a composter
// Returns the probability (out of 2^32) to return bone meal
uint32_t isCompostItem (uint16_t item) {

  // Output values calculated using the following formula:
  // P = 2^32 / (7 / compost_chance)

  if ( // Compost chance: 30%
    item == I_oak_leaves ||
    item == I_short_grass ||
    item == I_wheat_seeds ||
    item == I_oak_sapling ||
    item == I_moss_carpet
  ) return 184070026;

  if ( // Compost chance: 50%
    item == I_cactus ||
    item == I_sugar_cane
  ) return 306783378;

  if ( // Compost chance: 65%
    item == I_apple ||
    item == I_lily_pad
  ) return 398818392;

  return 0;
}

// Returns the maximum stack size of an item
uint8_t getItemStackSize (uint16_t item) {

  if (
    // Pickaxes
    item == I_wooden_pickaxe ||
    item == I_stone_pickaxe ||
    item == I_iron_pickaxe ||
    item == I_golden_pickaxe ||
    item == I_diamond_pickaxe ||
    item == I_netherite_pickaxe ||
    // Axes
    item == I_wooden_axe ||
    item == I_stone_axe ||
    item == I_iron_axe ||
    item == I_golden_axe ||
    item == I_diamond_axe ||
    item == I_netherite_axe ||
    // Shovels
    item == I_wooden_shovel ||
    item == I_stone_shovel ||
    item == I_iron_shovel ||
    item == I_golden_shovel ||
    item == I_diamond_shovel ||
    item == I_netherite_shovel ||
    // Swords
    item == I_wooden_sword ||
    item == I_stone_sword ||
    item == I_iron_sword ||
    item == I_golden_sword ||
    item == I_diamond_sword ||
    item == I_netherite_sword ||
    // Hoes
    item == I_wooden_hoe ||
    item == I_stone_hoe ||
    item == I_iron_hoe ||
    item == I_golden_hoe ||
    item == I_diamond_hoe ||
    item == I_netherite_hoe ||
    // Shears
    item == I_shears ||
    item == I_shield ||
    // Full buckets, flint and steel
    item == I_water_bucket ||
    item == I_lava_bucket ||
    item == I_flint_and_steel
  ) return 1;

  if (
    item == I_snowball ||
    item == I_bucket
  ) return 16;

  return 64;
}

// Returns defense points for the given piece of armor
// If the input item is not armor, returns 0
uint8_t getItemDefensePoints (uint16_t item) {

  switch (item) {
    case I_leather_helmet: return 1;
    case I_golden_helmet: return 2;
    case I_iron_helmet: return 2;
    case I_diamond_helmet: // Same as netherite
    case I_netherite_helmet: return 3;
    case I_leather_chestplate: return 3;
    case I_golden_chestplate: return 5;
    case I_iron_chestplate: return 6;
    case I_diamond_chestplate: // Same as netherite
    case I_netherite_chestplate: return 8;
    case I_leather_leggings: return 2;
    case I_golden_leggings: return 3;
    case I_iron_leggings: return 5;
    case I_diamond_leggings: // Same as netherite
    case I_netherite_leggings: return 6;
    case I_leather_boots: return 1;
    case I_golden_boots: return 1;
    case I_iron_boots: return 2;
    case I_diamond_boots: // Same as netherite
    case I_netherite_boots: return 3;
    default: break;
  }

  return 0;
}

// Calculates total defense points for the player's equipped armor
uint8_t getPlayerDefensePoints (PlayerData *player) {
  return (
    // Helmet
    getItemDefensePoints(player->inventory_items[39]) +
    // Chestplate
    getItemDefensePoints(player->inventory_items[38]) +
    // Leggings
    getItemDefensePoints(player->inventory_items[37]) +
    // Boots
    getItemDefensePoints(player->inventory_items[36])
  );
}

// Returns the designated server slot for the given piece of armor
// If input item is not armor, returns 255
uint8_t getArmorItemSlot (uint16_t item) {

    switch (item) {
    case I_leather_helmet:
    case I_golden_helmet:
    case I_iron_helmet:
    case I_diamond_helmet:
    case I_netherite_helmet:
      return 39;
    case I_leather_chestplate:
    case I_golden_chestplate:
    case I_iron_chestplate:
    case I_diamond_chestplate:
    case I_netherite_chestplate:
      return 38;
    case I_leather_leggings:
    case I_golden_leggings:
    case I_iron_leggings:
    case I_diamond_leggings:
    case I_netherite_leggings:
      return 37;
    case I_leather_boots:
    case I_golden_boots:
    case I_iron_boots:
    case I_diamond_boots:
    case I_netherite_boots:
      return 36;
    default: break;
  }

  return 255;
}

// Handles the player eating their currently held item
// Returns whether the operation was succesful (item was consumed)
// If `just_check` is set to true, the item doesn't get consumed
uint8_t handlePlayerEating (PlayerData *player, uint8_t just_check) {

  // Exit early if player is unable to eat
  if (player->hunger >= 20) return false;

  uint16_t *held_item = &player->inventory_items[player->hotbar];
  uint8_t *held_count = &player->inventory_count[player->hotbar];

  // Exit early if player isn't holding anything
  if (*held_item == 0 || *held_count == 0) return false;

  uint8_t food = 0;
  uint16_t saturation = 0;

  // The saturation ratio from vanilla to here is about 1:500
  switch (*held_item) {
    case I_chicken: food = 2; saturation = 600; break;
    case I_beef: food = 3; saturation = 900; break;
    case I_porkchop: food = 3; saturation = 300; break;
    case I_mutton: food = 2; saturation = 600; break;
    case I_cooked_chicken: food = 6; saturation = 3600; break;
    case I_cooked_beef: food = 8; saturation = 6400; break;
    case I_cooked_porkchop: food = 8; saturation = 6400; break;
    case I_cooked_mutton: food = 6; saturation = 4800; break;
    case I_rotten_flesh: food = 4; saturation = 0; break;
    case I_apple: food = 4; saturation = 1200; break;
    default: break;
  }

  // If just checking the item, return before making any changes
  if (just_check) return food != 0;

  // Apply saturation and food boost
  player->saturation += saturation;
  player->hunger += food;
  if (player->hunger > 20) player->hunger = 20;

  // Consume held item
  *held_count -= 1;
  if (*held_count == 0) *held_item = 0;

  // Update the client of these changes
  sc_entityEvent(player->client_fd, player->client_fd, 9);
  sc_setHealth(player->client_fd, player->health, player->hunger, player->saturation);
  sc_setContainerSlot(
    player->client_fd, 0,
    serverSlotToClientSlot(0, player->hotbar),
    *held_count, *held_item
  );

  return true;
}

void handleFluidMovement (short x, uint8_t y, short z, uint8_t fluid, uint8_t block) {

  // Lava and water harden where they meet (portal.c). Stop if this did.
  if (fluidContact(x, y, z, fluid, block)) return;

  // Get fluid level (0-7)
  // The terminology here is a bit different from vanilla:
  // a higher fluid "level" means the fluid has traveled farther
  uint8_t level = block - fluid;

  // Query blocks adjacent to this fluid stream
  uint8_t adjacent[4] = {
    getBlockAt(x + 1, y, z),
    getBlockAt(x - 1, y, z),
    getBlockAt(x, y, z + 1),
    getBlockAt(x, y, z - 1)
  };

  // Vanilla infinite water: flowing water between two sources, with
  // something solid or another source below, becomes a source itself
  if (level != 0 && fluid == B_water) {
    uint8_t sources = 0;
    for (int i = 0; i < 4; i ++) sources += adjacent[i] == B_water;
    if (sources >= 2) {
      uint8_t below = getBlockAt(x, y - 1, z);
      if (below == B_water || !isPassableBlock(below)) {
        makeBlockChange(x, y, z, B_water);
        block = B_water;
        level = 0;
      }
    }
  }

  // Handle maintaining connections to a fluid source
  if (level != 0) {
    // Check if this fluid is connected to a block exactly one level lower
    uint8_t connected = false;
    for (int i = 0; i < 4; i ++) {
      if (adjacent[i] == block - 1) {
        connected = true;
        break;
      }
    }
    // If not connected, clear this block and recalculate surrounding flow
    if (!connected) {
      makeBlockChange(x, y, z, B_air);
      checkFluidUpdate(x + 1, y, z, adjacent[0]);
      checkFluidUpdate(x - 1, y, z, adjacent[1]);
      checkFluidUpdate(x, y, z + 1, adjacent[2]);
      checkFluidUpdate(x, y, z - 1, adjacent[3]);
      return;
    }
  }

  // Check if water should flow down, prioritize that over lateral flow
  uint8_t block_below = getBlockAt(x, y - 1, z);
  if (isReplaceableBlock(block_below)) {
    makeBlockChange(x, y - 1, z, fluid);
    return handleFluidMovement(x, y - 1, z, fluid, fluid);
  }

  // Stop flowing laterally at the maximum level
  if (level == 3 && fluid == B_lava) return;
  if (level == 7) return;

  // Handle lateral water flow, increasing level by 1
  if (isReplaceableFluid(adjacent[0], level, fluid)) {
    makeBlockChange(x + 1, y, z, block + 1);
    handleFluidMovement(x + 1, y, z, fluid, block + 1);
  }
  if (isReplaceableFluid(adjacent[1], level, fluid)) {
    makeBlockChange(x - 1, y, z, block + 1);
    handleFluidMovement(x - 1, y, z, fluid, block + 1);
  }
  if (isReplaceableFluid(adjacent[2], level, fluid)) {
    makeBlockChange(x, y, z + 1, block + 1);
    handleFluidMovement(x, y, z + 1, fluid, block + 1);
  }
  if (isReplaceableFluid(adjacent[3], level, fluid)) {
    makeBlockChange(x, y, z - 1, block + 1);
    handleFluidMovement(x, y, z - 1, fluid, block + 1);
  }

}

void checkFluidUpdate (short x, uint8_t y, short z, uint8_t block) {

  uint8_t fluid;
  if (block >= B_water && block < B_water + 8) fluid = B_water;
  else if (block >= B_lava && block < B_lava + 4) fluid = B_lava;
  else return;

  handleFluidMovement(x, y, z, fluid, block);

}

#ifdef ENABLE_PICKUP_ANIMATION
// Plays the item pickup animation with the given item at the given coordinates
void playPickupAnimation (PlayerData *player, uint16_t item, double x, double y, double z) {

  // Spawn a new item entity at the input coordinates
  // ID -1 is safe, as elsewhere it's reserved as a placeholder
  // The player's name is used as the UUID as it's cheap and unique enough
  sc_spawnEntity(player->client_fd, -1, (uint8_t *)player->name, 69, x + 0.5, y + 0.5, z + 0.5, 0, 0);

  // Write a Set Entity Metadata packet for the item
  // There's no packets.c entry for this, as it's not cheaply generalizable
  writeVarInt(player->client_fd, 12 + sizeVarInt(item));
  writeByte(player->client_fd, 0x5C);
  writeVarInt(player->client_fd, -1);

  // Describe slot data array entry
  writeByte(player->client_fd, 8);
  writeByte(player->client_fd, 7);
  // Send slot data
  writeByte(player->client_fd, 1);
  writeVarInt(player->client_fd, item);
  writeByte(player->client_fd, 0);
  writeByte(player->client_fd, 0);
  // Terminate entity metadata array
  writeByte(player->client_fd, 0xFF);

  // Send the Pickup Item packet targeting this entity
  sc_pickupItem(player->client_fd, -1, player->client_fd, 1);

  // Remove the item entity from the client right away
  sc_removeEntity(player->client_fd, -1);

}
#endif

void handlePlayerAction (PlayerData *player, int action, short x, short y, short z) {

  // Re-sync slot when player drops an item
  if (action == 3 || action == 4) {
    sc_setContainerSlot(
      player->client_fd, 0,
      serverSlotToClientSlot(0, player->hotbar),
      player->inventory_count[player->hotbar],
      player->inventory_items[player->hotbar]
    );
    return;
  }

  // "Finish eating" action, called any time eating stops
  if (action == 5) {
    // Reset eating timer and clear eating flag
    player->flagval_16 = 0;
    player->flags &= ~0x10;
    // Also sent when a raised shield is lowered
    stopBlocking(player, -1);
  }

  // Swap the items in the main hand and off hand (F key). The client
  // doesn't do this on its own, it waits for the new slot contents.
  if (action == 6) {
    uint16_t item = player->inventory_items[player->hotbar];
    uint8_t count = player->inventory_count[player->hotbar];
    player->inventory_items[player->hotbar] = player->inventory_items[40];
    player->inventory_count[player->hotbar] = player->inventory_count[40];
    player->inventory_items[40] = item;
    player->inventory_count[40] = count;
    stopBlocking(player, -1);
    sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, player->hotbar), player->inventory_count[player->hotbar], player->inventory_items[player->hotbar]);
    sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, 40), player->inventory_count[40], player->inventory_items[40]);
    return;
  }

  // Ignore further actions not pertaining to mining blocks
  if (action != 0 && action != 2) return;

  // In creative, only the "start mining" action is sent
  // No additional verification is performed, the block is simply removed
  if (action == 0 && GAMEMODE == 1) {
    uint8_t broken = getBlockAt(x, y, z);
    makeBlockChange(x, y, z, 0);
    portalBlockBroken(x, y, z, broken);
    return;
  }

  uint8_t block = getBlockAt(x, y, z);

  // If this is a "start mining" packet, the block must be instamine
  if (action == 0 && !isInstantlyMined(player, block)) return;

  // Don't continue if the block change failed
  if (makeBlockChange(x, y, z, 0)) return;
  // A portal goes out when its frame breaks (portal.c)
  portalBlockBroken(x, y, z, block);

  uint16_t held_item = player->inventory_items[player->hotbar];
  uint16_t item = getMiningResult(held_item, block);
  bumpToolDurability(player);

  if (item) {
    #ifdef ENABLE_PICKUP_ANIMATION
    playPickupAnimation(player, item, x, y, z);
    #endif
    givePlayerItem(player, item, 1);
  }

  // Update nearby fluids
  uint8_t block_above = getBlockAt(x, y + 1, z);
  #ifdef DO_FLUID_FLOW
    checkFluidUpdate(x, y + 1, z, block_above);
    checkFluidUpdate(x - 1, y, z, getBlockAt(x - 1, y, z));
    checkFluidUpdate(x + 1, y, z, getBlockAt(x + 1, y, z));
    checkFluidUpdate(x, y, z - 1, getBlockAt(x, y, z - 1));
    checkFluidUpdate(x, y, z + 1, getBlockAt(x, y, z + 1));
  #endif

  // Check if any blocks above this should break, and if so,
  // iterate upward over all blocks in the column and break them
  uint8_t y_offset = 1;
  while (isColumnBlock(block_above)) {
    // Destroy the next block
    makeBlockChange(x, y + y_offset, z, 0);
    // Check for item drops *without a tool*
    uint16_t item = getMiningResult(0, block_above);
    if (item) givePlayerItem(player, item, 1);
    // Select the next block in the column
    y_offset ++;
    block_above = getBlockAt(x, y + y_offset, z);
  }
}

void handlePlayerUseItem (PlayerData *player, short x, short y, short z, uint8_t face) {

  // Get targeted block (if coordinates are provided)
  uint8_t target = face == 255 ? 0 : getBlockAt(x, y, z);
  // Get held item properties
  uint8_t *count = &player->inventory_count[player->hotbar];
  uint16_t *item = &player->inventory_items[player->hotbar];

  // Check interaction with containers when not sneaking
  if (!(player->flags & 0x04) && face != 255) {
    if (target == B_crafting_table) {
      sc_openScreen(player->client_fd, 12, "Crafting", 8);
      return;
    } else if (target == B_furnace) {
      sc_openScreen(player->client_fd, 14, "Furnace", 7);
      return;
    } else if (target == B_composter) {
      // Check if the player is holding anything
      if (*count == 0) return;
      // Check if the item is a valid compost item
      uint32_t compost_chance = isCompostItem(*item);
      if (compost_chance != 0) {
        // Take away composted item
        if ((*count -= 1) == 0) *item = 0;
        sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, player->hotbar), *count, *item);
        // Test compost chance and give bone meal on success
        if (fast_rand() < compost_chance) {
          givePlayerItem(player, I_bone_meal, 1);
        }
        return;
      }
    }
    #ifdef ALLOW_CHESTS
    else if (target == B_chest) {
      // Get a pointer to the entry following this chest in block_changes
      uint8_t *storage_ptr = NULL;
      for (int i = 0; i < block_changes_count; i ++) {
        if (block_changes[i].block != B_chest) continue;
        if (block_changes[i].x != x || block_changes[i].y != y || block_changes[i].z != z) continue;
        storage_ptr = (uint8_t *)(&block_changes[i + 1]);
        break;
      }
      if (storage_ptr == NULL) return;
      // Terrible memory hack!!
      // Copy the pointer into the player's crafting table item array.
      // This allows us to save some memory by repurposing a feature that
      // is mutually exclusive with chests, though it is otherwise a
      // terrible idea for obvious reasons.
      memcpy(player->craft_items, &storage_ptr, sizeof(storage_ptr));
      // Flag craft_items as locked due to holding a pointer
      player->flags |= 0x80;
      // Show the player the chest UI
      sc_openScreen(player->client_fd, 2, "Chest", 5);
      // Load the slots of the chest from the block_changes array.
      // This is a similarly dubious memcpy hack, but at least we're not
      // mixing data types? Kind of?
      for (int i = 0; i < 27; i ++) {
        uint16_t item;
        uint8_t count;
        memcpy(&item, storage_ptr + i * 3, 2);
        memcpy(&count, storage_ptr + i * 3 + 2, 1);
        sc_setContainerSlot(player->client_fd, 2, i, count, item);
      }
      return;
    }
    #endif
  }

  // If the selected slot doesn't hold any items, exit
  if (*count == 0) return;

  // Flint and steel lights fires and portals (portal.c)
  if (player->inventory_items[player->hotbar] == I_flint_and_steel) {
    if (face != 255) useFlintAndSteel(player, x, y, z, face);
    return;
  }

  // Check special item handling
  if (*item == I_bone_meal) {
    uint8_t target_below = getBlockAt(x, y - 1, z);
    if (target == B_oak_sapling) {
      // Consume the bone meal (yes, even before checks)
      // Wasting bone meal on misplanted saplings is vanilla behavior
      if ((*count -= 1) == 0) *item = 0;
      sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, player->hotbar), *count, *item);
      if ( // Saplings can only grow when placed on these blocks
        target_below == B_dirt ||
        target_below == B_grass_block ||
        target_below == B_snowy_grass_block ||
        target_below == B_mud
      ) {
        // Bone meal has a 25% chance of growing a tree from a sapling
        if ((fast_rand() & 3) == 0) placeTreeStructure(x, y, z);
      }
    }
  } else if (handlePlayerEating(player, true)) {
    // Reset eating timer and set eating flag
    player->flagval_16 = 0;
    player->flags |= 0x10;
  } else if (getItemDefensePoints(*item) != 0) {
    // For some reason, this action is sent twice when looking at a block
    // Ignore the variant that has coordinates
    if (face != 255) return;
    // Swap to held piece of armor
    uint8_t slot = getArmorItemSlot(*item);
    uint16_t prev_item = player->inventory_items[slot];
    player->inventory_items[slot] = *item;
    player->inventory_count[slot] = 1;
    player->inventory_items[player->hotbar] = prev_item;
    player->inventory_count[player->hotbar] = 1;
    // Update client inventory
    sc_setContainerSlot(player->client_fd, -2, serverSlotToClientSlot(0, slot), 1, *item);
    sc_setContainerSlot(player->client_fd, -2, serverSlotToClientSlot(0, player->hotbar), 1, prev_item);
    return;
  }

  // Don't proceed with block placement if no coordinates were provided
  if (face == 255) return;

  // If the selected item doesn't correspond to a block, exit
  uint8_t block = I_to_B(*item);
  if (block == 0) return;

  switch (face) {
    case 0: y -= 1; break;
    case 1: y += 1; break;
    case 2: z -= 1; break;
    case 3: z += 1; break;
    case 4: x -= 1; break;
    case 5: x += 1; break;
    default: break;
  }

  // Check if the block's placement conditions are met
  if (
    !( // Is player in the way?
      !isPassableBlock(block) &&
      x == player->x &&
      (y == player->y || y == player->y + 1) &&
      z == player->z
    ) &&
    isReplaceableBlock(getBlockAt(x, y, z)) &&
    (!isColumnBlock(block) || getBlockAt(x, y - 1, z) != B_air)
  ) {
    // Apply server-side block change
    if (makeBlockChange(x, y, z, block)) return;
    // Decrease item amount in selected slot
    *count -= 1;
    // Clear item id in slot if amount is zero
    if (*count == 0) *item = 0;
    // Calculate fluid flow
    #ifdef DO_FLUID_FLOW
      checkFluidUpdate(x, y + 1, z, getBlockAt(x, y + 1, z));
      checkFluidUpdate(x - 1, y, z, getBlockAt(x - 1, y, z));
      checkFluidUpdate(x + 1, y, z, getBlockAt(x + 1, y, z));
      checkFluidUpdate(x, y, z - 1, getBlockAt(x, y, z - 1));
      checkFluidUpdate(x, y, z + 1, getBlockAt(x, y, z + 1));
    #endif
  }

  // Sync hotbar contents to player
  sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, player->hotbar), *count, *item);

}

// Mob step rates (WALK_STEP_TICKS, PANIC_STEP_TICKS...) are in mobs.h

/*
 * Smooth mob movement. The server moves mobs a whole block at a time, but
 * players are sent a "rendered" position that glides toward the mob's block
 * a little every tick, so mobs walk instead of jumping from block to block.
 * The glide speed matches the mob's step rate (mobGlideStep), so a walking
 * mob's rendered position arrives just as it takes its next step.
 */
static struct {
  float x[MAX_MOBS], y[MAX_MOBS], z[MAX_MOBS]; // Position last sent to players
  uint8_t yaw[MAX_MOBS];   // Direction the mob faces, 256 steps per turn
  uint8_t flags[MAX_MOBS]; // 0x01 - valid, 0x02 - yaw changed since last sent
} mob_render;

uint8_t isPassiveMob (uint8_t type) {
  return (
    type == 25 || // Chicken
    type == 28 || // Cow
    type == 95 || // Pig
    type == 106 // Sheep
  );
}

// Whether this client can be sent entity packets. Players get a client_fd
// at login, but play packets sent during login or configuration break the
// connection, so wait for the play state.
uint8_t isInPlayState (int client_fd) {
  return client_fd != -1 && getClientState(client_fd) == STATE_PLAY;
}

// Places a mob's rendered position at its current block
static void resetMobRender (int i) {
  mob_render.x[i] = mob_data[i].x + 0.5f;
  mob_render.y[i] = mob_data[i].y;
  mob_render.z[i] = mob_data[i].z + 0.5f;
  mob_render.yaw[i] = 0;
  mob_render.flags[i] = 0x01;
}

// Where players see mob i (its feet, block centered)
void getMobRenderPos (int i, float *x, float *y, float *z) {
  if (!(mob_render.flags[i] & 0x01)) resetMobRender(i);
  *x = mob_render.x[i];
  *y = mob_render.y[i];
  *z = mob_render.z[i];
}

// Turns mob i to face `yaw`; broadcastMobMovement sends it
void setMobYaw (int i, uint8_t yaw) {
  if (mob_render.yaw[i] == yaw) return;
  mob_render.yaw[i] = yaw;
  mob_render.flags[i] |= 0x02;
}

// Shows mob i at its block right away instead of gliding there (an
// enderman teleporting)
void snapMobRender (int i) {
  uint8_t yaw = mob_render.yaw[i];
  resetMobRender(i);
  mob_render.yaw[i] = yaw;
  for (int j = 0; j < MAX_PLAYERS; j ++) {
    if (!isInPlayState(player_data[j].client_fd)) continue;
    sc_teleportEntity(
      player_data[j].client_fd, -2 - i,
      mob_render.x[i], mob_render.y[i], mob_render.z[i],
      yaw * 360.0f / 256.0f, 0
    );
  }
}

// Moves `from` toward `to` by at most `step`
static float approach (float from, float to, float step) {
  if (to > from + step) return from + step;
  if (to < from - step) return from - step;
  return to;
}

// Moves each mob's rendered position toward its block and sends the new
// positions to all players. Called at the end of every server tick.
static void broadcastMobMovement () {

  // What to send for each mob: 0x01 - position, 0x02 - head rotation
  uint8_t send[MAX_MOBS];
  uint8_t sending = false;

  for (int i = 0; i < MAX_MOBS; i ++) {
    send[i] = 0;
    // Skip free slots and dying mobs (their Y coordinate is a timer)
    if (mob_data[i].type == 0 || (mob_data[i].data & 31) == 0) continue;
    if (!(mob_render.flags[i] & 0x01)) resetMobRender(i);

    float x = mob_render.x[i], y = mob_render.y[i], z = mob_render.z[i];
    float tx = mob_data[i].x + 0.5f, ty = mob_data[i].y, tz = mob_data[i].z + 0.5f;

    if ((tx - x) * (tx - x) + (ty - y) * (ty - y) + (tz - z) * (tz - z) > 16.0f) {
      // More than 4 blocks off, jump straight there
      x = tx; y = ty; z = tz;
    } else {
      // Glide by up to one step per axis, at the mob's speed: walking,
      // running (panicking passive mobs, angry endermen) or flying
      float step = mobGlideStep(i);
      x = approach(x, tx, step);
      y = approach(y, ty, step);
      z = approach(z, tz, step);
    }

    if (x != mob_render.x[i] || y != mob_render.y[i] || z != mob_render.z[i]) send[i] |= 0x01;
    // The teleport packet carries the body yaw, so send it along with the head yaw
    if (mob_render.flags[i] & 0x02) send[i] |= 0x03;
    if (send[i]) sending = true;

    mob_render.x[i] = x;
    mob_render.y[i] = y;
    mob_render.z[i] = z;
    mob_render.flags[i] &= ~0x02;
  }

  if (!sending) return;

  // Go player by player, so that each player's packets get sent together
  for (int j = 0; j < MAX_PLAYERS; j ++) {
    if (!isInPlayState(player_data[j].client_fd)) continue;
    for (int i = 0; i < MAX_MOBS; i ++) {
      if (!send[i]) continue;
      // Stop if the player got disconnected while sending
      int client_fd = player_data[j].client_fd;
      if (client_fd == -1) break;
      sc_teleportEntity(
        client_fd, -2 - i,
        mob_render.x[i], mob_render.y[i], mob_render.z[i],
        mob_render.yaw[i] * 360.0f / 256.0f, 0
      );
      if (send[i] & 0x02) sc_setHeadRotation(client_fd, -2 - i, mob_render.yaw[i]);
    }
  }

}

// Removes every mob, e.g. when the group changes dimension. Clients drop
// their entities along with the old dimension, so nothing needs to be sent.
void removeAllMobs () {
  for (int i = 0; i < MAX_MOBS; i ++) {
    mob_data[i].type = 0;
    mob_render.flags[i] = 0;
  }
  // Projectiles and burning players too
  resetMobExtras();
}

void spawnMob (uint8_t type, short x, uint8_t y, short z, uint8_t health) {

  // Peaceful difficulty has no hostile mobs
  if (difficulty == 0 && !isPassiveMob(type)) return;

  for (int i = 0; i < MAX_MOBS; i ++) {
    // Look for type 0 (unallocated)
    if (mob_data[i].type != 0) continue;

    // Assign it the input parameters
    mob_data[i].type = type;
    mob_data[i].x = x;
    mob_data[i].y = y;
    mob_data[i].z = z;
    // Health above 31 (endermen) is kept in mobs.c, see onMobSpawned
    mob_data[i].data = health > 31 ? 31 : health;
    resetMobRender(i);

    // Forge a UUID from a random number and the mob's index
    uint8_t uuid[16] = { 0 };
    uint32_t r = fast_rand();
    memcpy(uuid, &r, 4);
    memcpy(uuid + 4, &i, 4);

    // Broadcast entity creation to all players
    for (int j = 0; j < MAX_PLAYERS; j ++) {
      if (!isInPlayState(player_data[j].client_fd)) continue;
      sc_spawnEntity(
        player_data[j].client_fd,
        -2 - i, // Use negative IDs to avoid conflicts with player IDs
        uuid, // Use the UUID generated above
        type, (double)x + 0.5f, y, (double)z + 0.5f,
        // Face opposite of the player, as if looking at them when spawning
        (player_data[j].yaw + 127) & 255, 0
      );
    }

    // Per-mob state and equipment (skeletons get their bow), src/mobs.c
    onMobSpawned(i, health);

    break;
  }

}

void interactEntity (int entity_id, int interactor_id) {

  PlayerData *player;
  if (getPlayerData(interactor_id, &player)) return;

  int mob_index = -entity_id - 2;
  if (mob_index < 0 || mob_index >= MAX_MOBS) return;
  MobData *mob = &mob_data[mob_index];

  switch (mob->type) {
    case 106: // Sheep
      if (player->inventory_items[player->hotbar] != I_shears)
        return;

      if ((mob->data >> 5) & 1) // Check if sheep has already been sheared
        return;

      mob->data |= 1 << 5; // Set sheared to true

      bumpToolDurability(player);

      #ifdef ENABLE_PICKUP_ANIMATION
      playPickupAnimation(player, I_white_wool, mob->x, mob->y, mob->z);
      #endif

      uint8_t item_count = 1 + (fast_rand() & 1); // 1-2
      givePlayerItem(player, I_white_wool, item_count);

      for (int i = 0; i < MAX_PLAYERS; i ++) {
        PlayerData* player = &player_data[i];
        int client_fd = player->client_fd;

        if (client_fd == -1) continue;
        if (player->flags & 0x20) continue;

        sc_entityAnimation(client_fd, interactor_id, 0);
      }

      broadcastMobMetadata(-1, entity_id);

      break;
  }
}

/*
 * Combat helpers. Directions are byte angles like mob yaw: 256 steps per
 * turn, 0 facing +Z (south), 64 facing -X (west), 128 -Z, 192 +X.
 */

// sound_event registry IDs (notchian/generated/reports/registries.json)
#define SOUND_PLAYER_ATTACK_CRIT 1165
#define SOUND_SHIELD_BLOCK 1298
// Sound category for sounds made by players
#define SOUND_CATEGORY_PLAYERS 7

// Ticks a shield has to be up before it blocks, rounded up
#define SHIELD_DELAY_TICKS ((uint8_t)(SHIELD_DELAY_SECONDS * TICKS_PER_SECOND + 0.999f))

/*
 * Set by hurtEntityFrom for one hurtEntity call: the hit flies in direction
 * x, z (a unit vector, or 0, 0 straight down), like an arrow. Shields and
 * knockback then go by that instead of the attacking mob's position.
 */
static struct {
  uint8_t set;
  uint8_t blocked; // Out: a shield stopped it
  float x, z;
} hit_from;

static int signOf (int v) {
  return (v > 0) - (v < 0);
}

// A player's yaw (stored as -127..127 for -180..180 degrees) as a byte angle
static uint8_t playerYaw (PlayerData *player) {
  return (uint8_t)(player->yaw * 128 / 127);
}

// The nearest of the 8 directions a byte angle points to, as -1, 0 or 1
// on each axis
static void yawToStep (uint8_t yaw, int *dx, int *dz) {
  static const int8_t step_x[8] = { 0, -1, -1, -1, 0, 1, 1, 1 };
  static const int8_t step_z[8] = { 1, 1, 0, -1, -1, -1, 0, 1 };
  uint8_t sector = (uint8_t)(yaw + 16) / 32;
  *dx = step_x[sector];
  *dz = step_z[sector];
}

// The byte angle of a direction given as -1, 0 or 1 on each axis
static uint8_t stepToYaw (int dx, int dz) {
  static const uint8_t yaw[9] = { 96, 64, 32, 128, 0, 0, 160, 192, 224 };
  return yaw[(dx + 1) * 3 + (dz + 1)];
}

static uint8_t isLava (uint8_t block) {
  return block >= B_lava && block < B_lava + 4;
}

// Tracks whether a player is on the ground or falling, from their movement
// packets. y is only given when has_y is set.
void updatePlayerMotion (int client_fd, uint8_t has_y, double y, uint8_t on_ground) {
  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return;
  int p = player - player_data;
  if (has_y) {
    double fy = y * 64;
    if (fy > 32767) fy = 32767;
    if (fy < -32768) fy = -32768;
    int dy = (int)fy - combat.y[p];
    combat.y[p] = (int16_t)fy;
    combat.dy[p] = dy > 127 ? 127 : (dy < -127 ? -127 : dy);
    // Falling means moving down; the way up of a jump doesn't count
    if (dy < 0) combat.flags[p] |= COMBAT_FALLING;
    else if (dy > 0) combat.flags[p] &= ~COMBAT_FALLING;
  }
  if (on_ground) combat.flags[p] = (combat.flags[p] | COMBAT_ON_GROUND) & ~COMBAT_FALLING;
  else combat.flags[p] &= ~COMBAT_ON_GROUND;
}

// Vanilla critical hit: the attacker is falling (in the air and moving
// down), isn't sprinting and isn't in water
static uint8_t isCriticalHit (PlayerData *player) {
  if (!(combat.flags[player - player_data] & COMBAT_FALLING)) return false;
  if (player->flags & 0x08) return false;
  uint8_t block = getBlockAt(player->x, player->y, player->z);
  return !(block >= B_water && block < B_water + 8);
}

// Raises a shield if the player holds one in that hand (0 main, 1 off).
// Returns whether they did.
uint8_t startBlocking (PlayerData *player, uint8_t hand) {
  uint8_t slot = hand ? 40 : player->hotbar;
  if (player->inventory_items[slot] != I_shield || player->inventory_count[slot] == 0) return false;
  int p = player - player_data;
  uint8_t flags = COMBAT_BLOCKING | (hand ? COMBAT_OFFHAND : 0);
  // If it's already up in that hand, keep counting from when it went up
  if ((combat.flags[p] & (COMBAT_BLOCKING | COMBAT_OFFHAND)) != flags) {
    combat.flags[p] = (combat.flags[p] & ~COMBAT_OFFHAND) | flags;
    combat.shield_ticks[p] = 0;
  }
  return true;
}

// Lowers the player's shield if it's up in the given hand (-1 for either)
void stopBlocking (PlayerData *player, int hand) {
  int p = player - player_data;
  if (!(combat.flags[p] & COMBAT_BLOCKING)) return;
  if (hand != -1 && hand != !!(combat.flags[p] & COMBAT_OFFHAND)) return;
  combat.flags[p] &= ~(COMBAT_BLOCKING | COMBAT_OFFHAND);
}

// Whether the player's shield stops a melee hit from this attacker (a
// player if attacker is set, otherwise a mob). Like vanilla, it has to
// have been up for SHIELD_DELAY_SECONDS, and the attacker has to be in
// front: within 90 degrees of where the player is looking.
static uint8_t shieldBlocks (PlayerData *player, int attacker_id, PlayerData *attacker) {
  int p = player - player_data;
  if (!(combat.flags[p] & COMBAT_BLOCKING)) return false;
  // The shield has to still be in the hand that raised it
  uint8_t slot = (combat.flags[p] & COMBAT_OFFHAND) ? 40 : player->hotbar;
  if (player->inventory_items[slot] != I_shield) {
    stopBlocking(player, -1);
    return false;
  }
  if (combat.shield_ticks[p] < SHIELD_DELAY_TICKS) return false;
  // Direction from the player toward the attacker
  uint8_t toward;
  if (attacker != NULL) {
    // Players look at what they hit, so they're seen from the opposite side
    toward = playerYaw(attacker) + 128;
  } else if (hit_from.set) {
    // A projectile comes from the opposite of the way it flies
    if (hit_from.x == 0 && hit_from.z == 0) return true;
    toward = (uint8_t)(int)floorf(atan2f(hit_from.x, -hit_from.z) * (128.0f / 3.14159265f) + 0.5f);
  } else {
    int m = -attacker_id - 2;
    if (m < 0 || m >= MAX_MOBS) return false;
    int dx = signOf(mob_data[m].x - player->x);
    int dz = signOf(mob_data[m].z - player->z);
    // In the same block: vanilla counts that as in front
    if (dx == 0 && dz == 0) return true;
    toward = stepToYaw(dx, dz);
  }
  int diff = (playerYaw(player) - toward) & 255;
  if (diff > 128) diff = 256 - diff;
  return diff <= 64;
}

// Plays the shield block sound for everyone. Clients since 1.21.5 ignore
// entity event 29; the server plays the shield's block sound instead.
static void playShieldBlock (PlayerData *player) {
  float pitch = 0.8f + (fast_rand() & 255) * (0.4f / 255);
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (!isInPlayState(player_data[i].client_fd)) continue;
    sc_entitySoundEffect(player_data[i].client_fd, SOUND_SHIELD_BLOCK, SOUND_CATEGORY_PLAYERS, player->client_fd, 1.0f, pitch);
  }
}

// Vanilla scales damage from mobs by difficulty: none on peaceful,
// min(d / 2 + 1, d) on easy, d on normal and d * 1.5 on hard. Health is
// in whole points here, so a leftover half point is carried over to the
// next hit: an easy zombie hits for 2, 3, 2, 3..., just like vanilla's 2.5
// looks on the health bar.
static uint8_t scaleMobDamage (PlayerData *player, uint8_t damage) {
  int p = player - player_data;
  int half; // Damage in half points
  if (difficulty == 0) return 0;
  else if (difficulty == 1) half = damage + 2 < 2 * damage ? damage + 2 : 2 * damage;
  else if (difficulty == 2) half = 2 * damage;
  else half = 3 * damage;
  // Healed back to full health, nothing is owed any more
  if (player->health >= 20) combat.flags[p] &= ~COMBAT_HALF_HP;
  if (combat.flags[p] & COMBAT_HALF_HP) half ++;
  if (half & 1) combat.flags[p] |= COMBAT_HALF_HP;
  else combat.flags[p] &= ~COMBAT_HALF_HP;
  half /= 2;
  return half > 255 ? 255 : half;
}

// Pushes a player who got hit away from the attacker, like vanilla
// knockback: away from a mob's block, or the way an attacking player looks
static void knockbackPlayer (PlayerData *player, int attacker_id, PlayerData *attacker) {
  if (!isInPlayState(player->client_fd)) return;
  int dx, dz;
  float h = KNOCKBACK_HORIZONTAL * 8000.0f;
  // Horizontal direction of the push, a unit vector
  float fx, fz;
  if (hit_from.set) {
    // Projectiles push along their path
    fx = hit_from.x;
    fz = hit_from.z;
  } else {
    if (attacker != NULL) {
      yawToStep(playerYaw(attacker), &dx, &dz);
    } else {
      int m = -attacker_id - 2;
      if (m < 0 || m >= MAX_MOBS || mob_data[m].type == 0) return;
      dx = signOf(player->x - mob_data[m].x);
      dz = signOf(player->z - mob_data[m].z);
      // In the same block, push them the way the mob is facing
      if (dx == 0 && dz == 0) yawToStep(mob_render.yaw[m], &dx, &dz);
    }
    fx = dx;
    fz = dz;
    if (dx != 0 && dz != 0) h *= 0.70710678f;
  }
  int p = player - player_data;
  // In the air, vanilla keeps the vertical speed, so send back the current
  // one (1/64 block per movement packet, about one per tick, = 125/8000)
  float vy = (combat.flags[p] & COMBAT_ON_GROUND)
    ? KNOCKBACK_VERTICAL * 8000.0f
    : combat.dy[p] * 125.0f;
  sc_setEntityVelocity(player->client_fd, player->client_fd, (int16_t)(fx * h), (int16_t)vy, (int16_t)(fz * h));
}

uint8_t hurtEntityFrom (int entity_id, int attacker_id, uint8_t damage_type, uint8_t damage, float dir_x, float dir_z) {
  float len = sqrtf(dir_x * dir_x + dir_z * dir_z);
  hit_from.set = true;
  hit_from.blocked = false;
  hit_from.x = len > 0 ? dir_x / len : 0;
  hit_from.z = len > 0 ? dir_z / len : 0;
  hurtEntity(entity_id, attacker_id, damage_type, damage);
  hit_from.set = false;
  return !hit_from.blocked;
}

// Whether a mob fits at this position: room for its feet and head, no lava
static uint8_t mobFits (short x, uint8_t y, short z) {
  uint8_t feet = getBlockAt(x, y, z), head = getBlockAt(x, y + 1, z);
  return isMobPassable(feet) && isMobPassable(head) && !isLava(feet) && !isLava(head);
}

// Knocks a mob one block away from the player who hit it (the way the
// player looks), if there's room. broadcastMobMovement glides it there.
static void knockbackMob (int i, PlayerData *attacker) {
  int dx, dz;
  yawToStep(playerYaw(attacker), &dx, &dz);
  short x = mob_data[i].x + dx, z = mob_data[i].z + dz;
  uint8_t y = mob_data[i].y;
  if (!mobFits(x, y, z)) return;
  // Don't cut corners: going diagonally needs both sides open too
  if (dx != 0 && dz != 0 && (
    !mobFits(mob_data[i].x + dx, y, mob_data[i].z) ||
    !mobFits(mob_data[i].x, y, mob_data[i].z + dz)
  )) return;
  // Don't push it into another mob
  for (int j = 0; j < MAX_MOBS; j ++) {
    if (j == i || mob_data[j].type == 0) continue;
    if (mob_data[j].x == x && mob_data[j].z == z && abs((int)mob_data[j].y - (int)y) < 2) return;
  }
  // Step down if there's nothing to stand on, like walking mobs do
  // (blazes fly)
  uint8_t below = getBlockAt(x, y - 1, z);
  if (isMobPassable(below) && !isLava(below) && mob_data[i].type != MOB_BLAZE) y --;
  mob_data[i].x = x;
  mob_data[i].y = y;
  mob_data[i].z = z;
}

// A player died. Unless keepInventory is on, everything they carry is gone:
// inventory, armor, off hand, crafting grid and the item on the cursor.
// Nothing drops, the items just vanish.
static void handlePlayerDeath (PlayerData *player) {
  int client_fd = player->client_fd;
  uint8_t in_play = isInPlayState(client_fd);
  resetCombatState(player - player_data);
  // flagval_16 and flagval_8 hold the cursor item, unless a timer uses them
  uint16_t cursor_item = 0;
  uint8_t cursor_count = 0;
  if (!(player->flags & (0x01 | 0x10 | 0x20))) {
    cursor_item = player->flagval_16;
    cursor_count = player->flagval_8;
  }
  // Stop the attack cooldown and eating timers as well
  player->flags &= ~(0x01 | 0x10);
  player->flagval_8 = 0;
  if (!(player->flags & 0x20)) player->flagval_16 = 0;

  if (keep_inventory) {
    // Respawning clears the crafting grid, so put it and the cursor item
    // back in the inventory (with flag 0x80, craft_items is a chest pointer)
    if (in_play && !(player->flags & 0x80)) {
      for (int i = 0; i < 9; i ++) givePlayerItem(player, player->craft_items[i], player->craft_count[i]);
    }
    if (in_play) givePlayerItem(player, cursor_item, cursor_count);
  } else {
    // All 41 slots: hotbar, inventory, armor (36-39) and off hand (40)
    for (uint8_t i = 0; i < 41; i ++) {
      player->inventory_items[i] = 0;
      player->inventory_count[i] = 0;
      if (in_play) sc_setContainerSlot(client_fd, 0, serverSlotToClientSlot(0, i), 0, 0);
    }
  }
  for (int i = 0; i < 9; i ++) {
    player->craft_items[i] = 0;
    player->craft_count[i] = 0;
  }
  player->flags &= ~0x80;
  if (in_play) sc_setCursorItem(client_fd, 0, 0);
}

void hurtEntity (int entity_id, int attacker_id, uint8_t damage_type, uint8_t damage) {

  // The attacking player, if a player attacked
  PlayerData *attacker = NULL;
  // Whether this is a critical hit
  uint8_t critical = false;

  if (attacker_id > 0) { // Attacker is a player

    PlayerData *player;
    if (getPlayerData(attacker_id, &player)) return;
    attacker = player;

    // Check if attack cooldown flag is set
    if (player->flags & 0x01) return;

    // Scale damage based on held item
    uint16_t held_item = player->inventory_items[player->hotbar];
    if (held_item == I_wooden_sword) damage *= 4;
    else if (held_item == I_golden_sword) damage *= 4;
    else if (held_item == I_stone_sword) damage *= 5;
    else if (held_item == I_iron_sword) damage *= 6;
    else if (held_item == I_diamond_sword) damage *= 7;
    else if (held_item == I_netherite_sword) damage *= 8;

    // Hits while falling are critical: 1.5x damage, rounded up
    if (isCriticalHit(player)) {
      critical = true;
      damage = (damage * 3 + 1) / 2;
    }

    // Enable attack cooldown
    player->flags |= 0x01;
    player->flagval_8 = 0;

  }

  // Whether this attack caused the target entity to die
  uint8_t entity_died = false;

  if (entity_id > 0) { // The attacked entity is a player

    PlayerData *player;
    if (getPlayerData(entity_id, &player)) return;

    // Don't continue if the player is already dead
    if (player->health == 0) return;

    // A raised shield stops hits from mobs and players in front entirely
    if (attacker_id != -1 && shieldBlocks(player, attacker_id, attacker)) {
      playShieldBlock(player);
      hit_from.blocked = true;
      return;
    }

    // Mob damage depends on the difficulty (none on peaceful)
    if (attacker_id < -1) {
      damage = scaleMobDamage(player, damage);
      if (damage == 0) return;
    }

    // Calculate damage reduction from player's armor
    uint8_t defense = getPlayerDefensePoints(player);
    // This uses the old (pre-1.9) protection calculation. Factors are
    // scaled up 256 times to avoid floating point math. Due to lost
    // precision, the 4% reduction factor drops to ~3.9%, although the
    // the resulting effective damage is then also rounded down.
    uint8_t effective_damage = damage * (256 - defense * 10) / 256;

    // Process health change on the server
    if (player->health <= effective_damage) {

      player->health = 0;
      entity_died = true;

      // Prepare death message in recv_buffer
      uint8_t player_name_len = strlen(player->name);
      strcpy((char *)recv_buffer, player->name);

      if (damage_type == D_fall && damage > 8) {
        // Killed by a greater than 5 block fall
        strcpy((char *)recv_buffer + player_name_len, " fell from a high place");
        recv_buffer[player_name_len + 23] = '\0';
      } else if (damage_type == D_fall) {
        // Killed by a less than 5 block fall
        strcpy((char *)recv_buffer + player_name_len, " hit the ground too hard");
        recv_buffer[player_name_len + 24] = '\0';
      } else if (damage_type == D_lava) {
        // Killed by being in lava
        strcpy((char *)recv_buffer + player_name_len, " tried to swim in lava");
        recv_buffer[player_name_len + 22] = '\0';
      } else if (damage_type == D_arrow) {
        strcpy((char *)recv_buffer + player_name_len, " was shot by a Skeleton");
      } else if (damage_type == D_fireball) {
        strcpy((char *)recv_buffer + player_name_len, " was fireballed by a Blaze");
      } else if (damage_type == D_on_fire) {
        strcpy((char *)recv_buffer + player_name_len, " burned to death");
      } else if (damage_type == D_in_fire) {
        // Standing in a fire block (vanilla's wording)
        strcpy((char *)recv_buffer + player_name_len, " went up in flames");
      } else if (attacker_id < -1) {
        // Killed by a mob
        strcpy((char *)recv_buffer + player_name_len, " was slain by a mob");
        recv_buffer[player_name_len + 19] = '\0';
      } else if (attacker != NULL) {
        // Killed by a player
        strcpy((char *)recv_buffer + player_name_len, " was slain by ");
        strcpy((char *)recv_buffer + player_name_len + 14, attacker->name);
        recv_buffer[player_name_len + 14 + strlen(attacker->name)] = '\0';
      } else if (damage_type == D_cactus) {
        // Killed by being near a cactus
        strcpy((char *)recv_buffer + player_name_len, " was pricked to death");
        recv_buffer[player_name_len + 21] = '\0';
      } else if (damage_type == D_out_of_world) {
        // Fell into the End's void
        strcpy((char *)recv_buffer + player_name_len, " fell out of the world");
      } else {
        // Unknown death reason
        strcpy((char *)recv_buffer + player_name_len, " died");
        recv_buffer[player_name_len + 5] = '\0';
      }

      // Their items are kept or vanish (doesn't touch recv_buffer)
      handlePlayerDeath(player);

    } else player->health -= effective_damage;

    // Update health on the client
    sc_setHealth(entity_id, player->health, player->hunger, player->saturation);

    // Getting hit by a mob or player knocks you back
    if (!entity_died && attacker_id != -1) knockbackPlayer(player, attacker_id, attacker);

  } else { // The attacked entity is a mob

    int mob_index = -entity_id - 2;
    if (mob_index < 0 || mob_index >= MAX_MOBS) return;
    MobData *mob = &mob_data[mob_index];

    uint8_t mob_health = mob->data & 31;

    // Don't continue if the mob is already dead
    if (mob_health == 0) return;

    // Blazes don't burn. Endermen keep the health above 31 that doesn't
    // fit in MobData in mobs.c, and lose that first.
    if (isMobImmune(mob_index, damage_type)) return;
    damage = absorbMobDamage(mob_index, damage);

    // Set the mob's panic timer
    mob->data |= (3 << 6);

    // Process health change on the server
    if (mob_health <= damage) {

      mob->data -= mob_health;
      mob->y = 0;
      entity_died = true;

      // Handle mob drops. Every kill by a player drops at least one of
      // the mob's main item (vanilla zombies drop 0-2 rotten flesh).
      if (attacker != NULL) {
        switch (mob->type) {
          case 25: givePlayerItem(attacker, I_chicken, 1); break;
          case 28: givePlayerItem(attacker, I_beef, 1 + (fast_rand() % 3)); break;
          case 95: givePlayerItem(attacker, I_porkchop, 1 + (fast_rand() % 3)); break;
          case 106: givePlayerItem(attacker, I_mutton, 1 + (fast_rand() & 1)); break;
          case 145: givePlayerItem(attacker, I_rotten_flesh, 1 + (fast_rand() & 1)); break;
          case MOB_SKELETON: {
            // 1-2 bones, and 0-2 arrows (vanilla: 0-2 of each)
            uint32_t r = fast_rand();
            givePlayerItem(attacker, I_bone, 1 + (r & 1));
            if ((r >> 1) % 3) givePlayerItem(attacker, I_arrow, (r >> 1) % 3);
            break;
          }
          // Always one blaze rod and one ender pearl (vanilla: 0-1)
          case MOB_BLAZE: givePlayerItem(attacker, I_blaze_rod, 1); break;
          case MOB_ENDERMAN: givePlayerItem(attacker, I_ender_pearl, 1); break;
          default: break;
        }
      }

    } else {
      mob->data -= damage;
      // Endermen get angry and may teleport away. Players knock other mobs
      // back a block.
      if (!onMobHurt(mob_index, attacker) && attacker != NULL) knockbackMob(mob_index, attacker);
    }

  }

  // Broadcast damage event to all players
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    int client_fd = player_data[i].client_fd;
    if (!isInPlayState(client_fd)) continue;
    sc_damageEvent(client_fd, entity_id, damage_type);
    if (critical) {
      // Critical hit particles around the target, and the crit sound
      sc_entityAnimation(client_fd, entity_id, 4);
      sc_entitySoundEffect(client_fd, SOUND_PLAYER_ATTACK_CRIT, SOUND_CATEGORY_PLAYERS, attacker_id, 1.0f, 1.0f);
    }
    // Below this, handle death events
    if (!entity_died) continue;
    sc_entityEvent(client_fd, entity_id, 3);
    if (entity_id >= 0) {
      // If a player died, broadcast their death message
      sc_systemChat(client_fd, (char *)recv_buffer, strlen((char *)recv_buffer));
    }
  }

}

// Simulates events scheduled for regular intervals
// Takes the time since the last tick in microseconds as the only arguemnt
void handleServerTick (int64_t time_since_last_tick) {

  // Update world time, one Minecraft tick per 50 ms of real time. Real time
  // is measured here, from the start of the previous call, so the day length
  // doesn't depend on how the caller schedules ticks. Leftover microseconds
  // carry over, otherwise short ticks would lose time and slow down the day.
  static int64_t last_tick_start = 0;
  static int32_t world_time_remainder = 0;
  int64_t tick_start = get_program_time();
  int64_t elapsed = last_tick_start ? tick_start - last_tick_start : time_since_last_tick;
  last_tick_start = tick_start;
  elapsed += world_time_remainder;
  world_time = (world_time + elapsed / 50000) % 24000;
  world_time_remainder = elapsed % 50000;
  // Increment server tick counter
  server_ticks ++;
  // Whether this tick runs events that happen once per second
  uint8_t second_tick = server_ticks % (uint32_t)TICKS_PER_SECOND == 0;

  // Update player events
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    PlayerData *player = &player_data[i];
    if (player->client_fd == -1) continue; // Skip offline players
    // Skip players still logging in: the loading timeout below would let
    // them "join" and get sent play packets (keep alive), which kicks them
    if (!isInPlayState(player->client_fd)) continue;
    if (player->flags & 0x20) { // Check "client loading" flag
      // If 3 seconds (60 vanilla ticks) have passed, assume player has loaded
      player->flagval_16 ++;
      if (player->flagval_16 > (uint16_t)(3 * TICKS_PER_SECOND)) {
        handlePlayerJoin(player);
      } else continue;
    }
    // Nether portals and fire (portal.c); skip the rest if everyone moved
    if (tickPlayerPortal(player)) continue;
    // Reset player attack cooldown
    if (player->flags & 0x01) {
      if (player->flagval_8 >= (uint8_t)(0.6f * TICKS_PER_SECOND)) {
        player->flags &= ~0x01;
        player->flagval_8 = 0;
      } else player->flagval_8 ++;
    }
    // Handle eating animation
    if (player->flags & 0x10) {
      if (player->flagval_16 >= (uint16_t)(1.6f * TICKS_PER_SECOND)) {
        handlePlayerEating(&player_data[i], false);
        player->flags &= ~0x10;
        player->flagval_16 = 0;
      } else player->flagval_16 ++;
    }
    // Reset movement update cooldown if not broadcasting every update
    // Effectively ties player movement updates to the tickrate
    #ifndef BROADCAST_ALL_MOVEMENT
      player->flags &= ~0x40;
    #endif
    // Count how long a raised shield has been up (see shieldBlocks)
    if ((combat.flags[i] & COMBAT_BLOCKING) && combat.shield_ticks[i] < 255) {
      combat.shield_ticks[i] ++;
    }
    // Below this, process events that happen once per second
    if (!second_tick) continue;
    // Send Keep Alive and Update Time packets
    sc_keepAlive(player->client_fd);
    sc_updateTime(player->client_fd, world_time);
    // Tick damage from lava
    uint8_t block = getBlockAt(player->x, player->y, player->z);
    if (block >= B_lava && block < B_lava + 4) {
      hurtEntity(player->client_fd, -1, D_lava, 8);
    }
    #ifdef ENABLE_CACTUS_DAMAGE
    // Tick damage from a cactus block if one is under/inside or around the player.
    if (block == B_cactus ||
      getBlockAt(player->x + 1, player->y, player->z) == B_cactus ||
      getBlockAt(player->x - 1, player->y, player->z) == B_cactus ||
      getBlockAt(player->x, player->y, player->z + 1) == B_cactus ||
      getBlockAt(player->x, player->y, player->z - 1) == B_cactus
    ) hurtEntity(player->client_fd, -1, D_cactus, 4);
    #endif
    // Heal from saturation if player is able and has enough food
    if (player->health >= 20 || player->health == 0) continue;
    if (player->hunger < 18) continue;
    if (player->saturation >= 600) {
      player->saturation -= 600;
      player->health ++;
    } else {
      player->hunger --;
      player->health ++;
    }
    sc_setHealth(player->client_fd, player->health, player->hunger, player->saturation);
  }

  // Perform regular checks for if it's time to write to disk
  writeDataToDiskOnInterval();

  /**
   * If the RNG seed ever hits 0, it'll never generate anything
   * else. This is because the fast_rand function uses a simple
   * XORshift. This isn't a common concern, so we only check for
   * this periodically. If it does become zero, we reset it to
   * the world seed as a good-enough fallback.
   */
  if (rng_seed == 0) rng_seed = world_seed;

  // Tick mob behavior
  for (int i = 0; i < MAX_MOBS; i ++) {
    if (mob_data[i].type == 0) continue;
    int entity_id = -2 - i;

    // Handle deallocation on mob death
    if ((mob_data[i].data & 31) == 0) {
      if (mob_data[i].y < (unsigned int)TICKS_PER_SECOND) {
        mob_data[i].y ++;
        continue;
      }
      mob_data[i].type = 0;
      mob_render.flags[i] = 0;
      for (int j = 0; j < MAX_PLAYERS; j ++) {
        if (!isInPlayState(player_data[j].client_fd)) continue;
        // Spawn death smoke particles
        sc_entityEvent(player_data[j].client_fd, entity_id, 60);
        // Remove the entity from the client
        sc_removeEntity(player_data[j].client_fd, entity_id);
      }
      continue;
    }

    uint8_t passive = isPassiveMob(mob_data[i].type);
    // Mob "panic" timer, set to 3 after being hit
    // Currently has no effect on hostile mobs
    uint8_t panic = (mob_data[i].data >> 6) & 3;

    // Hostile mobs vanish on peaceful (in a puff of smoke, next tick)
    if (!passive && difficulty == 0) {
      mob_data[i].data &= ~31;
      mob_data[i].y = (uint8_t)TICKS_PER_SECOND;
      continue;
    }

    // Burn zombies and skeletons if above ground during sunlight (only the
    // Overworld has any), once per second
    if (
      burnsInDaylight(mob_data[i].type) && second_tick && current_dimension == DIM_overworld &&
      (world_time < 13000 || world_time > 23460) && mob_data[i].y > 48
    ) {
      hurtEntity(entity_id, -1, D_on_fire, 2);
      // Don't move a mob that burned to death, its Y is now the death timer
      if ((mob_data[i].data & 31) == 0) continue;
    }

    uint32_t r = fast_rand();

    // Skeletons, blazes and endermen act on their own (src/mobs.c)
    if (isSpecialMob(mob_data[i].type)) {
      tickSpecialMob(i, second_tick, r);
      continue;
    }

    // Whether a hostile mob takes a step this tick
    uint8_t hostile_step = false;

    if (passive) {
      if (panic) {
        // Reset panic state after timer runs out
        // Each panic timer tick takes one second
        if (second_tick) {
          mob_data[i].data -= (1 << 6);
        }
        // If panicking, move randomly every PANIC_STEP_TICKS ticks
        if (server_ticks % PANIC_STEP_TICKS != 0) continue;
      } else {
        // When not panicking, move idly once per 4 seconds on average
        if (r % (4 * (unsigned int)TICKS_PER_SECOND) != 0) continue;
      }
    } else {
      // Hostile mobs step toward players every WALK_STEP_TICKS ticks,
      // and attack players next to them once per second
      hostile_step = server_ticks % WALK_STEP_TICKS == 0;
      if (!hostile_step && !second_tick) continue;
    }

    // Find the player closest to this mob
    PlayerData* closest_player = &player_data[0];
    uint32_t closest_dist = 2147483647;
    for (int j = 0; j < MAX_PLAYERS; j ++) {
      if (player_data[j].client_fd == -1) continue;
      uint16_t curr_dist = (
        abs(mob_data[i].x - player_data[j].x) +
        abs(mob_data[i].z - player_data[j].z)
      );
      if (curr_dist < closest_dist) {
        closest_dist = curr_dist;
        closest_player = &player_data[j];
      }
    }

    // Despawn mobs past a certain distance from nearest player
    if (closest_dist > MOB_DESPAWN_DISTANCE) {
      mob_data[i].type = 0;
      mob_render.flags[i] = 0;
      continue;
    }

    short old_x = mob_data[i].x, old_z = mob_data[i].z;
    uint8_t old_y = mob_data[i].y;

    short new_x = old_x, new_z = old_z;
    uint8_t yaw = 0;

    if (passive) { // Passive mob movement handling

      // Move by one block on the X or Z axis
      // Yaw is set to face in the direction of motion
      if ((r >> 2) & 1) {
        if ((r >> 1) & 1) { new_x += 1; yaw = 192; }
        else { new_x -= 1; yaw = 64; }
      } else {
        if ((r >> 1) & 1) { new_z += 1; yaw = 0; }
        else { new_z -= 1; yaw = 128; }
      }

    } else { // Hostile mob movement handling

      // If we're touching the player (in a neighboring block, diagonals
      // included, at most one block up or down), attack them once per
      // second and don't move. Players still logging in or loading can't
      // be sent damage; dead players and non-survival modes aren't attacked.
      if (
        abs(closest_player->x - old_x) <= 1 &&
        abs(closest_player->z - old_z) <= 1 &&
        abs(closest_player->y - old_y) <= 1
      ) {
        if (
          second_tick && difficulty != 0 &&
          (GAMEMODE == 0 || GAMEMODE == 2) &&
          isInPlayState(closest_player->client_fd) &&
          !(closest_player->flags & 0x20) &&
          closest_player->health != 0
        ) {
          // Swing the arm, for everyone to see
          for (int j = 0; j < MAX_PLAYERS; j ++) {
            if (!isInPlayState(player_data[j].client_fd)) continue;
            sc_entityAnimation(player_data[j].client_fd, entity_id, 0);
          }
          hurtEntity(closest_player->client_fd, entity_id, D_mob_attack, ZOMBIE_ATTACK_DAMAGE);
        }
        continue;
      }
      // Otherwise, only move on step ticks
      if (!hostile_step) continue;

      // Move towards the closest player on 8 axis
      // The condition nesting ensures a correct yaw at 45 degree turns
      if (closest_player->x < old_x) {
        new_x -= 1; yaw = 64;
        if (closest_player->z < old_z) { new_z -= 1; yaw += 32; }
        else if (closest_player->z > old_z) { new_z += 1; yaw -= 32; }
      }
      else if (closest_player->x > old_x) {
        new_x += 1; yaw = 192;
        if (closest_player->z < old_z) { new_z -= 1; yaw -= 32; }
        else if (closest_player->z > old_z) { new_z += 1; yaw += 32; }
      } else {
        if (closest_player->z < old_z) { new_z -= 1; yaw = 128; }
        else if (closest_player->z > old_z) { new_z += 1; yaw = 0; }
      }

    }

    // Take the step if the way is clear, climbing or dropping a block,
    // facing the direction of motion. Players are sent the new position
    // gradually, by broadcastMobMovement below. (src/mobs.c)
    moveMob(i, new_x, new_z, yaw, r, closest_player);

  }

  // Projectiles, burning players and blaze spawners (src/mobs.c)
  tickMobExtras(second_tick);

  // Glide mobs toward their new positions on players' screens
  broadcastMobMovement();

}

#ifdef ALLOW_CHESTS
// Broadcasts a chest slot update to all clients who have that chest open,
// except for the client who initiated the update.
void broadcastChestUpdate (int origin_fd, uint8_t *storage_ptr, uint16_t item, uint8_t count, uint8_t slot) {

  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (player_data[i].client_fd == -1) continue;
    if (player_data[i].flags & 0x20) continue;
    // Filter for players that have this chest open
    if (memcmp(player_data[i].craft_items, &storage_ptr, sizeof(storage_ptr)) != 0) continue;
    // Send slot update packet
    sc_setContainerSlot(player_data[i].client_fd, 2, slot, count, item);
  }

  #ifndef DISK_SYNC_BLOCKS_ON_INTERVAL
  writeChestChangesToDisk(storage_ptr, slot);
  #endif

}
#endif

ssize_t writeEntityData (int client_fd, EntityData *data) {
  writeByte(client_fd, data->index);
  writeVarInt(client_fd, data->type);

  switch (data->type) {
    case 0: // Byte
      return writeByte(client_fd, data->value.byte);
    case 21: // Pose
      writeVarInt(client_fd, data->value.pose);
      return 0;

    default: return -1;
  }
}

// Returns the networked size of an EntityData entry
int sizeEntityData (EntityData *data) {
  int value_size;

  switch (data->type) {
    case 0: // Byte
      value_size = 1;
      break;
    case 21: // Pose
      value_size = sizeVarInt(data->value.pose);
      break;

    default: return -1;
  }

  return 1 + sizeVarInt(data->type) + value_size;
}

// Returns the networked size of an array of EntityData entries
int sizeEntityMetadata (EntityData *metadata, size_t length) {
  int total_size = 0;
  for (size_t i = 0; i < length; i ++) {
    int size = sizeEntityData(&metadata[i]);
    if (size == -1) return -1;
    total_size += size;
  }
  return total_size;
}
