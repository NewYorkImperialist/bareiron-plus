#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <errno.h>
#ifdef _WIN32
#include <winsock2.h>
#endif

#ifdef ESP_PLATFORM
  #include "lwip/sockets.h"
#elif !defined(_WIN32)
  #include <sys/socket.h>
#endif
#include "globals.h"
#include "drops.h"
#include "tools.h"
#include "varnum.h"
#include "packets.h"
#include "registries.h"
#include "ow_struct_blocks.h"
#include "potions.h"
#include "worldgen.h"
#include "structures.h"
#include "serialize.h"
#include "procedures.h"
#include "nether_struct_blocks.h"
#include "worldgen_nether.h"
#include "portal.h"
#include "dimension.h"
#include "villager.h"
#include "mobs.h"
#include "stronghold.h"
#include "worldstruct.h"
#include "endfight.h"
#include "blockstore.h"
#include "dragon.h"
#include "throwables.h"
#include "explosion.h"
#include "vanilla.h"

int client_states[MAX_PLAYERS * 2];

// Game rules owners can change at runtime (!difficulty, !keepinv, !toolbreak)
uint8_t difficulty = DIFFICULTY;
uint8_t keep_inventory = KEEP_INVENTORY;
uint8_t tools_break = TOOLS_BREAK;

/*
 * Invulnerability after a hit (vanilla LivingEntity.hurtServer: 10 ticks).
 * Until it runs out, another hit only does the damage it has above the
 * biggest hit since it started, and nothing if it isn't bigger. 1 byte,
 * for every player and every mob.
 */
typedef struct {
  uint8_t ticks : 3; // Server ticks left
  uint8_t last : 5;  // That biggest hit, in half points (rounded up, at most 15.5)
} HurtTimer;
// Server ticks of invulnerability (vanilla: 10 ticks, 0.5 s), at most 7
#define HURT_TICKS ((uint8_t)(TICKS_PER_SECOND / 2 + 0.5f) < 7 ? (uint8_t)(TICKS_PER_SECOND / 2 + 0.5f) : 7)

/*
 * Combat state. Per player, by player_data slot: PlayerData is saved to
 * flash as raw bytes, so its layout can't change; this lives here instead
 * and starts over on every login and respawn. 6 bytes per player, and 1
 * per mob (mob_hurt, by mob_data slot).
 */
#define COMBAT_ON_GROUND 0x01 // The last movement packet said "on ground"
#define COMBAT_FALLING 0x02   // In the air and moving down (critical hits)
#define COMBAT_BLOCKING 0x04  // Holding up a shield...
#define COMBAT_OFFHAND 0x08   // ...in the off hand
#define COMBAT_HALF_HP 0x10   // Half a health point of damage is owed...
#define COMBAT_EAT_OFFHAND 0x20 // Eating (flag 0x10) from the off hand
#define COMBAT_HALF_AT_FULL 0x40 // ...by a hit that left 20 health showing
static struct {
  int16_t y[MAX_PLAYERS];  // Y from the last movement packet, in 1/64 blocks
  int8_t dy[MAX_PLAYERS];  // How much that changed Y, in 1/64 blocks
  uint8_t flags[MAX_PLAYERS];
  uint8_t shield_ticks[MAX_PLAYERS]; // Ticks the shield has been up (capped)
  HurtTimer hurt[MAX_PLAYERS];
  uint8_t air[MAX_PLAYERS]; // Seconds of air left under water (see AIR_SECONDS)
  // Mobs' invulnerability. Without it, the early attacks vanilla allows
  // (see getAttackCharge) would land at every click.
  HurtTimer mob_hurt[MAX_MOBS];
} combat;

/*
 * What vanilla's CombatTracker and kill credit remember about each player,
 * for death messages: who last hurt them (getKillCredit: a player, or else
 * a mob, for 100 vanilla ticks), and the hit before the latest one, which
 * decides whether a deadly fall was "doomed" by someone. Hits are forgotten
 * 5 s after the last one, or 15 s if a mob or player was in on it.
 */
static struct {
  int credit_id[MAX_PLAYERS];         // the last mob or player to hurt them
  uint16_t credit_tick[MAX_PLAYERS];  // server_ticks then (low 16 bits)
  uint8_t credit_player[MAX_PLAYERS]; // credit_id is a player's client_fd
  const char *last_source[MAX_PLAYERS]; // name of the entity behind the last hit
  uint16_t last_tick[MAX_PLAYERS];
  uint8_t last_kind[MAX_PLAYERS];     // 0 none, 1 a fall, 2 anything else
  uint8_t in_combat[MAX_PLAYERS];
} tracker;

// Vanilla air supply: 300 ticks (15 s) under water, then 2 damage every
// second. Clients run the same countdown for the bubbles on their own.
#define AIR_SECONDS 15

// The exact height a fall is measured from, while grounded_y is its block
// (see the movement handler in main.c); -1 after a respawn or teleport
float fall_peak[MAX_PLAYERS];

void invalidateFallPeak (int client_fd) {
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    if (player_data[p].client_fd == client_fd) fall_peak[p] = -1.0f;
  }
}

static void resetCombatState (int p) {
  fall_peak[p] = -1.0f;
  combat.y[p] = 0;
  combat.dy[p] = 0;
  combat.flags[p] = COMBAT_ON_GROUND;
  combat.shield_ticks[p] = 0;
  combat.hurt[p] = (HurtTimer){ 0, 0 };
  combat.air[p] = AIR_SECONDS;
  // A new life (or connection) starts with no one to blame
  tracker.credit_id[p] = 0;
  tracker.last_kind[p] = 0;
  tracker.in_combat[p] = 0;
  vanillaResetPlayer(p);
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

// Flight state by player_data slot (all PlayerData flag bits are taken).
// Cleared on every new connection; !fly is kept through deaths and
// dimensions, flying itself stops there (the client resets it).
#define FLIGHT_ALLOWED 0x01  // given flight with !fly
#define FLIGHT_ACTIVE  0x02  // flying, as the client last reported
static uint8_t flight[MAX_PLAYERS];

// Player Abilities flags for the player's flight: 0x04 allows flying, and
// !fly also sets 0x01 (invulnerable). The client only shows that flag; the
// server still applies damage, except from falls. Never 0x02 (flying):
// every Abilities packet the server sends stops the client's flight.
static uint8_t flightAbilities (PlayerData *player) {
  if (flight[player - player_data] & FLIGHT_ALLOWED) return 0x05;
  #ifdef ENABLE_PLAYER_FLIGHT
  if (GAMEMODE != 1 && GAMEMODE != 3) return 0x04;
  #endif
  return 0x00;
}

// Vanilla never applies fall damage to a player who's allowed to fly
uint8_t playerMayFly (PlayerData *player) {
  return (flightAbilities(player) & 0x04) != 0;
}

// The client mines 5x slower whenever it isn't on the ground, flying
// included (vanilla). While a player flies, the server makes up for it
// with the block_break_speed attribute: 5 while flying, back to 1 after.
void setPlayerFlying (PlayerData *player, uint8_t flying) {
  int i = player - player_data;
  flying = flying && playerMayFly(player);
  if (!flying == !(flight[i] & FLIGHT_ACTIVE)) return;
  if (flying) flight[i] |= FLIGHT_ACTIVE;
  else flight[i] &= ~FLIGHT_ACTIVE;
  sc_updateAttribute(player->client_fd, player->client_fd, ATTRIBUTE_BLOCK_BREAK_SPEED, flying ? 5.0 : 1.0);
}

uint8_t togglePlayerFlight (PlayerData *player) {
  int i = player - player_data;
  flight[i] ^= FLIGHT_ALLOWED;
  // The Abilities packet below lands the client either way
  setPlayerFlying(player, false);
  // A fall after flight is turned off counts from where it happened
  player->grounded_y = player->y;
  sc_playerAbilities(player->client_fd, flightAbilities(player));
  return flight[i] & FLIGHT_ALLOWED;
}

// Restores player data to initial state (fresh spawn)
void resetPlayerData (PlayerData *player) {
  flight[player - player_data] = 0;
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
      // A new connection isn't eating, sneaking or sprinting, has no attack
      // cooldown and nothing on the cursor (returned on disconnect)
      player_data[i].flags &= ~(0x01 | 0x04 | 0x08 | 0x10);
      player_data[i].flagval_8 = 0;
      // Nor a chest open: a chest pointer saved before a reboot is stale
      if (player_data[i].flags & 0x80) {
        memset(player_data[i].craft_items, 0, sizeof(player_data[i].craft_items));
        player_data[i].flags &= ~0x80;
      }
      // Reset their recently visited chunk list
      for (int j = 0; j < VISITED_HISTORY; j ++) {
        player_data[i].visited_x[j] = 32767;
        player_data[i].visited_z[j] = 32767;
      }
      resetCombatState(i);
      // A new connection starts without !fly, like the client does
      flight[i] = 0;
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
      player_data[i].flags &= ~(0x01 | 0x04 | 0x08 | 0x10);
      player_data[i].flagval_16 = 0;
      player_data[i].flagval_8 = 0;
      memcpy(player_data[i].uuid, uuid, 16);
      memcpy(player_data[i].name, name, 16);
      resetPlayerData(&player_data[i]);
      resetCombatState(i);
      vanillaNewPlayer(i);
      // New players start out in the Overworld, at world spawn
      player_dimension[i] = DIM_overworld;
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
    // Their pearls in flight land nowhere (they'd teleport them on rejoin)
    throwablesPlayerLeft(&player_data[i]);
    // Mark the player as being offline
    player_data[i].client_fd = -1;
    join_announced[i] = false;
    // This can come in the middle of handling someone in another dimension
    // (a send that timed out): work in the leaving player's, then go back
    uint8_t was = current_dimension;
    enterPlayerDimension(&player_data[i]);
    // Vanilla drops the crafting grid and cursor items at the player's feet:
    // they go back in the inventory instead, and an open chest is closed
    // (nothing is sent, the client is gone)
    returnCraftingItems(&player_data[i]);
    // Prepare leave message for broadcast
    uint8_t player_name_len = strlen(player_data[i].name);
    // Yellow, like vanilla ("§e" is 3 bytes)
    strcpy((char *)recv_buffer, "§e");
    strcpy((char *)recv_buffer + 3, player_data[i].name);
    strcpy((char *)recv_buffer + 3 + player_name_len, " left the game");
    // Broadcast this player's leave to all other connected clients
    for (int j = 0; j < MAX_PLAYERS; j ++) {
      if (player_data[j].client_fd == client_fd) continue;
      if (!isInPlayState(player_data[j].client_fd)) continue;
      // Remove leaving player's entity (in their dimension) and Tab list
      // entry (everyone, like vanilla; clients still loading in were sent
      // both too)
      if (player_dimension[j] == player_dimension[i]) sc_removeEntity(player_data[j].client_fd, client_fd);
      sc_playerInfoRemove(player_data[j].client_fd, player_data[i].uuid);
      if (player_data[j].flags & 0x20) continue;
      // Send chat message
      sc_systemChat(player_data[j].client_fd, (char *)recv_buffer, 17 + player_name_len);
    }
    setDimension(was);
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
  // Yellow, like vanilla ("§e" is 3 bytes)
  strcpy((char *)recv_buffer, "§e");
  strcpy((char *)recv_buffer + 3, player->name);
  strcpy((char *)recv_buffer + 3 + player_name_len, " joined the game");

  // Inform other clients (and the joining client) of the player's name
  // (everyone: the Tab list is global, like vanilla) and entity (those in
  // the same dimension)
  uint8_t dim = player_dimension[player - player_data];
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    // Skip offline slots and clients still logging in (play packets kick them)
    if (!isInPlayState(player_data[i].client_fd)) continue;
    if (announce) sc_systemChat(player_data[i].client_fd, (char *)recv_buffer, 19 + player_name_len);
    sc_playerInfoUpdateAddPlayer(player_data[i].client_fd, *player);
    if (player_data[i].client_fd != player->client_fd && player_dimension[i] == dim) {
      sc_spawnEntityPlayer(player_data[i].client_fd, *player);
    }
  }

  // Players' movement was held back from this client while it loaded:
  // everyone's next broadcast is a full sync
  resyncPlayerEntity(-1);

  // Clear "client loading" flag and fallback timer
  player->flags &= ~0x20;
  player->flagval_16 = 0;

  // Their advancements (once per connection: the client keeps them)
  if (announce) advancementsJoin(player);

  // What everyone holds and wears: this player's to the others, who just
  // spawned it, and theirs to this player, who got their entities when
  // joining (or right after a respawn or dimension change)
  broadcastEquipment(player);
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (&player_data[i] == player || (player_data[i].flags & 0x20)) continue;
    if (!seesDimension(i, dim)) continue;
    sc_setPlayerEquipment(player->client_fd, &player_data[i]);
  }

}

// Shows the other players what a player holds and wears (vanilla sends Set
// Equipment whenever one of these slots changes; see the callers)
void broadcastEquipment (PlayerData *player) {
  // Players still loading in haven't been shown to anyone yet
  if (player->client_fd == -1 || (player->flags & 0x20)) return;
  uint8_t dim = player_dimension[player - player_data];
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (&player_data[i] == player || (player_data[i].flags & 0x20)) continue;
    if (!seesDimension(i, dim)) continue;
    sc_setPlayerEquipment(player_data[i].client_fd, player);
  }
}

// The main loop's client slots. Timeouts deep inside a send or receive call
// disconnectClient with only a copy of the fd; without this, the closed fd
// number would stay in its slot and get mixed up with the next socket that
// reuses that number.
static int *client_slots = NULL;
void registerClientSlots (int *slots) {
  client_slots = slots;
}

#ifdef ENABLE_CACTUS_DAMAGE
// Per player: which neighbors of their block their hitbox reaches into,
// set from each position (main.c). 1 +x, 2 -x, 4 +z, 8 -z, 16 two up.
uint8_t hitbox_reach[MAX_PLAYERS];
#endif

uint8_t disconnect_depth = 0;
void disconnectClient (int *client_fd, int cause) {
  // Work on a copy: client_fd may point into client_slots, cleared below
  int fd = *client_fd;
  if (fd == -1) return;
  disconnect_depth ++;
  discard_send(fd);
  clearOwnerAuth(fd);
  setFramed(fd, false);
  setTrusted(fd, false);
  stopChunkQueue(fd);
  client_count --;
  setClientState(fd, STATE_NONE);
  handlePlayerDisconnect(fd);
  // A stalled connection (receive timeout -1, send timeout -2, low-heap
  // drop -3) still holds its unsent data in heap. Reset it so that memory
  // comes back right away, instead of after minutes of TCP retries.
  // (Players on the multiplexed link have no socket here: this tells the
  // VM instead, see mux.c.)
  closeClientSocket(fd, cause < 0);
  #ifdef _WIN32
  printf("Disconnected client %d, cause: %d, errno: %d\n", fd, cause, WSAGetLastError());
  #else
  printf("Disconnected client %d, cause: %d, errno: %d\n\n", fd, cause, errno);
  #endif
  *client_fd = -1;
  if (client_slots) {
    for (int i = 0; i < MAX_PLAYERS; i ++) {
      if (client_slots[i] == fd) client_slots[i] = -1;
    }
  }
  disconnect_depth --;
}

uint8_t serverSlotToClientSlot (int window_id, uint8_t slot) {

  if (window_id == 0) { // player inventory

    if (slot < 9) return slot + 36;
    if (slot >= 9 && slot <= 35) return slot;
    if (slot == 40) return 45;
    if (slot >= 36 && slot <= 39) return 44 - slot;
    // the 2x2 crafting grid (see clientSlotToServerSlot)
    if (slot == 41 || slot == 42) return slot - 40;
    if (slot == 44 || slot == 45) return slot - 41;

  } else if (window_id == 12) { // crafting table

    if (slot >= 41 && slot <= 49) return slot - 40;
    return serverSlotToClientSlot(0, slot - 1);

  } else if (window_id == 14) { // furnace

    if (slot >= 41 && slot <= 43) return slot - 41;
    return serverSlotToClientSlot(0, slot + 6);

  } else if (window_id == WINDOW_MERCHANT) { // villager trading

    // The payment slots are kept in the crafting grid, like the furnace's
    if (slot == 41 || slot == 42) return slot - 41;
    if (slot <= 35) return serverSlotToClientSlot(0, slot) - 6;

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

  } else if (window_id == WINDOW_MERCHANT) { // villager trading

    // Payment slots 0 and 1 in the crafting grid; slot 2 is the result,
    // which the server works out (villager.c)
    if (slot <= 1) return 41 + slot;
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

// Puts items in the inventory like vanilla's Inventory.add: first onto
// stacks of the same item (the selected slot, the off hand, then slots 0-35
// from the hotbar on), then into empty slots (hotbar first, never the off
// hand or armor), never past the item's stack size. Players in the play
// state are sent the slots that changed (unless `quiet`: the caller sends
// them, e.g. the whole window at once after a shift-click craft). Returns
// how many didn't fit.
int givePlayerItemEx (PlayerData *player, uint16_t item, uint8_t count, uint8_t quiet) {

  if (item == 0) return 0;

  uint8_t stack_size = getItemStackSize(item);
  uint8_t in_play = !quiet && isInPlayState(player->client_fd);

  for (int pass = 0; pass < 2 && count > 0; pass ++) {
    // -2: the selected slot, -1: the off hand, then slots 0-35
    for (int i = -2; i < 36 && count > 0; i ++) {
      uint8_t slot = i == -2 ? player->hotbar : (i == -1 ? 40 : i);
      uint8_t held = player->inventory_items[slot] ? player->inventory_count[slot] : 0;
      if (pass == 0) {
        if (held == 0 || held >= stack_size || player->inventory_items[slot] != item) continue;
      } else if (held != 0 || i < 0) continue;
      uint8_t moved = stack_size - held < count ? stack_size - held : count;
      player->inventory_items[slot] = item;
      player->inventory_count[slot] = held + moved;
      count -= moved;
      if (in_play) sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), held + moved, item);
    }
  }

  return count;

}

int givePlayerItem (PlayerData *player, uint16_t item, uint8_t count) {
  return givePlayerItemEx(player, item, count, 0);
}

#ifdef ALLOW_CHESTS
static void soundNear (int sound, int category, double x, double y, double z, float volume, float pitch, PlayerData *except);
#define SOUND_CHEST_OPEN 306
#define SOUND_CHEST_CLOSE 304
#define CHEST_BLOCK_REGISTRY_ID 188
// Vanilla's chest lid: whenever someone opens or closes a chest, everyone
// gets a Block Action with how many have it open (the lid opens while
// that isn't 0), and block.chest.open / close plays when the first one
// opens it or the last one closes it. storage_ptr is the chest's items
// (the entry after its own, see getChestStorage).
__attribute__((noinline)) static void chestLidEvent (uint8_t *storage_ptr, uint8_t opening) {
  const BlockChange *chest = (const BlockChange *)storage_ptr - 1;
  short x = chest->x, z = chest->z;
  uint8_t y = chest->y;
  uint8_t viewers = 0;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if ((player_data[i].flags & 0x80) && memcmp(player_data[i].craft_items, &storage_ptr, sizeof(storage_ptr)) == 0) viewers ++;
  }
  uint64_t pos = (((uint64_t)x & 0x3FFFFFF) << 38) | (((uint64_t)z & 0x3FFFFFF) << 12) | ((uint64_t)y & 0xFFF);
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    int fd = player_data[i].client_fd;
    if (!seesHere(i) || (player_data[i].flags & 0x20)) continue;
    writeVarInt(fd, 1 + 8 + 2 + sizeVarInt(CHEST_BLOCK_REGISTRY_ID));
    writeByte(fd, 0x07); // Block Action
    writeUint64(fd, pos);
    writeByte(fd, 1); // action 1: the number of players with it open
    writeByte(fd, viewers);
    writeVarInt(fd, CHEST_BLOCK_REGISTRY_ID);
  }
  if (opening ? viewers == 1 : viewers == 0) {
    soundNear(opening ? SOUND_CHEST_OPEN : SOUND_CHEST_CLOSE, 4, x + 0.5, y + 0.5, z + 0.5, 0.5f, (fast_rand() & 0xFF) / 2560.0f + 0.9f, NULL);
  }
}
#endif

// Puts the crafting grid or furnace items and the cursor item back in the
// inventory, like closing the inventory does. While a chest is open,
// craft_items holds a pointer to it instead: then the chest just closes.
void returnCraftingItems (PlayerData *player) {
  // An open furnace keeps its items (src/vanilla.c)
  furnaceDetach(player);
  if (player->flags & 0x80) {
    player->flags &= ~0x80;
    #ifdef ALLOW_CHESTS
    uint8_t *storage_ptr;
    memcpy(&storage_ptr, player->craft_items, sizeof(storage_ptr));
    chestLidEvent(storage_ptr, false);
    #endif
  }
  else for (int i = 0; i < 9; i ++) givePlayerItem(player, player->craft_items[i], player->craft_count[i]);
  memset(player->craft_items, 0, sizeof(player->craft_items));
  memset(player->craft_count, 0, sizeof(player->craft_count));
  // flagval_16 and flagval_8 hold the cursor item unless a timer uses them
  if (!(player->flags & (0x01 | 0x10 | 0x20))) {
    givePlayerItem(player, player->flagval_16, player->flagval_8);
    player->flagval_16 = 0;
    player->flagval_8 = 0;
  }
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

static uint8_t isTerrainOffered (int client_fd);

// Sends the nearest chunk the player is missing. Returns 1 if one was sent.
int sendNextChunk (PlayerData *player) {
  int p = player - player_data;
  if (!chunk_queue_active[p]) return 0;
  // The VM terrain proxy sends this player's chunks (see setTerrainProxied)
  if (isTerrainProxied(player->client_fd)) return 0;
  // Offered to one (sync v3): nothing until it answers or the wait ends
  if (isTerrainOffered(player->client_fd)) return 0;
  // Just offered to one: the chunk under the player only, until it answers
  if (terrain_proxy_wait && chunk_loaded[p] && isTrustedProxy(player->client_fd)) return 0;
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
  setTerrainProxied(client_fd, false);
}

/*
 * VM terrain proxy (relay/terrain_proxy). On Velocity connections the board
 * sends a bareiron:sync message (sc_terrainSync); a proxy between Velocity
 * and the relay answers with a bareiron:terrain plugin message, and from
 * then on it generates and sends that player's chunks itself, from the same
 * generator code. Without an answer (no proxy), the board sends chunks as
 * before. One bit per player slot.
 */
#if MAX_PLAYERS > 32
  #error "terrain_proxied holds one bit per player slot"
#endif
uint8_t terrain_proxy_enabled = TERRAIN_PROXY;
static uint32_t terrain_proxied = 0;
// Server ticks left to wait for a proxy's answer after a bareiron:sync,
// during which Velocity connections only get the chunk under the player.
// Without a proxy, the board then sends the rest as before.
uint8_t terrain_proxy_wait = 0;
#define TERRAIN_PROXY_WAIT_TICKS (uint8_t)(2 * TICKS_PER_SECOND)

// Players offered the world with a fingerprint (sync v3) and not answered
// yet: the board sends them no chunks at all, the proxy serves even the
// first one. Without an answer within TERRAIN_PROXY_WAIT_TICKS (no proxy,
// or one whose terrain differs) they get the board's chunks as before.
static uint32_t terrain_offered = 0;

void waitForTerrainProxy (void) {
  terrain_proxy_wait = TERRAIN_PROXY_WAIT_TICKS;
}

static void setPlayerBit (uint32_t *mask, int client_fd, uint8_t on) {
  if (client_fd == -1) return;
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    if (player_data[p].client_fd != client_fd) continue;
    if (on) *mask |= 1u << p;
    else *mask &= ~(1u << p);
  }
}

void offerTerrainToProxy (int client_fd) {
  setPlayerBit(&terrain_offered, client_fd, true);
  waitForTerrainProxy();
}

void setTerrainProxied (int client_fd, uint8_t on) {
  setPlayerBit(&terrain_proxied, client_fd, on);
  setPlayerBit(&terrain_offered, client_fd, false);
}

static uint8_t isTerrainOffered (int client_fd) {
  if (!terrain_offered || client_fd == -1) return false;
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    if (player_data[p].client_fd == client_fd) return (terrain_offered >> p) & 1;
  }
  return false;
}

uint8_t isTerrainProxied (int client_fd) {
  if (!terrain_proxied || client_fd == -1) return false;
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    if (player_data[p].client_fd == client_fd) return (terrain_proxied >> p) & 1;
  }
  return false;
}

// Whether a player gets block updates of current_dimension: those in it.
// Players still loading in don't,
// except on Velocity connections already in the play state while the VM
// terrain proxy is on: the proxy's copy of the block changes has to see
// every change from its bareiron:sync on (vanilla ignores updates for
// chunks it doesn't have).
static uint8_t getsBlockUpdates (PlayerData *player) {
  if (player->client_fd == -1) return false;
  // Only for the dimension they're in
  if (player_dimension[player - player_data] != current_dimension) return false;
  if (!(player->flags & 0x20)) return true;
  return terrain_proxy_enabled && isInPlayState(player->client_fd) && isTrustedProxy(player->client_fd);
}
uint8_t playerGetsBlockUpdates (PlayerData *player) {
  return getsBlockUpdates(player);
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
    // The terrain under a saved position can change between versions (a
    // new generator): never log someone in inside blocks. If the feet or
    // head block is solid, move them to a safe spot (in the Nether, the
    // nearest standable spot, else on top of the column).
    if (!isPassableBlock(getBlockAt(player->x, player->y, player->z)) ||
        !isPassableBlock(getBlockAt(player->x, player->y + 1, player->z))) {
      int x = player->x, y = -1, z = player->z;
      if (current_dimension == DIM_the_nether) {
        int ax, ay, az;
        if (findNetherArrival(player->x, player->z, &ax, &ay, &az)) { x = ax; y = ay; z = az; }
      } else {
        // Up from where they were to the first two clear blocks over solid
        for (int k = player->y + 1; k < 254; k ++) {
          if (isPassableBlock(getBlockAt(x, k, z)) && isPassableBlock(getBlockAt(x, k + 1, z)) &&
              !isPassableBlock(getBlockAt(x, k - 1, z))) { y = k; break; }
        }
      }
      if (y > 0) {
        printf("Moved %s out of solid blocks at %d %d %d to %d %d %d\n", player->name, player->x, player->y, player->z, x, y, z);
        player->x = x; player->y = y; player->z = z;
      }
    }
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

  // The client starts with an empty crafting grid and cursor (after a
  // dimension change too): put what's left there back in the inventory,
  // which is sent below, and unlock craft_items
  returnCraftingItems(player);

  // Sync client inventory and hotbar
  for (uint8_t i = 0; i < 41; i ++) {
    sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, i), player->inventory_count[i], player->inventory_items[i]);
  }
  sc_setHeldItem(player->client_fd, player->hotbar);
  syncCombatAttributes(player);
  // Sync client health and hunger
  sc_setHealth(player->client_fd, player->health, player->hunger, player->saturation);
  // Sync client clock time
  sc_updateTime(player->client_fd, world_time);

  // The client forgets its abilities on every respawn and dimension change,
  // so flight from !fly (or ENABLE_PLAYER_FLIGHT) is granted again. It
  // isn't flying anymore, so its mining speed goes back to normal too.
  setPlayerFlying(player, false);
  if (flightAbilities(player)) sc_playerAbilities(player->client_fd, flightAbilities(player));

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
  endFightPlayerEntered(player->client_fd); // End crystals, in the End only (src/endfight.c)
  dragonPlayerEntered(player->client_fd); // The dragon and its boss bar (src/dragon.c)

}

// Broadcasts a player's entity metadata (sneak/sprint state) to other players
void broadcastPlayerMetadata (PlayerData *player) {
  uint8_t sneaking = (player->flags & 0x04) != 0;
  uint8_t sprinting = (player->flags & 0x08) != 0;

  uint8_t entity_bit_mask = isGlowing(player->client_fd);
  if (playerFireSeconds(player)) entity_bit_mask |= 0x01;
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
    if (player_dimension[i] != player_dimension[player - player_data]) continue;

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

  // On the stack: a failed malloc here (low heap) would crash the board
  EntityData metadata[1];
  size_t length;

  switch (mob->type) {
    case 106: // Sheep
      if (!((mob->data >> 5) & 1)) // Don't send metadata if sheep isn't sheared
        return;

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
      if (player_dimension[i] != mob_dimension[mob_index]) continue;

      sc_setEntityMetadata(client_fd, entity_id, metadata, length);
    }
  } else {
    sc_setEntityMetadata(client_fd, entity_id, metadata, length);
  }
}

block_t getBlockChange (short x, uint8_t y, short z) {
  // Only pages whose Bloom filter may hold this position are read
  uint32_t hash = blockCoordHash(x, y, z);
  int pages = blockPagesUsed();
  for (int p = 0; p < pages; p ++) {
    if (!blockPageMayHold(p, hash)) continue;
    const BlockChange *page = block_pages[p];
    int n = blockPageLength(p);
    // Chests are followed by their contents: blockRecordLength skips them
    for (int j = 0; j < n; j += blockRecordLength(page[j].block)) {
      if (page[j].block == B_NONE) continue;
      if (page[j].x == x && page[j].y == y && page[j].z == z) return page[j].block;
    }
  }
  return B_NONE;
}

// Handle running out of memory for new block changes
void failBlockChange (short x, uint8_t y, short z, block_t block) {

  // Get previous block at this location
  block_t before = getBlockAt(x, y, z);

  // Broadcast a new update to all players
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (!getsBlockUpdates(&player_data[i])) continue;
    // Reset the block they tried to change
    sc_blockUpdate(player_data[i].client_fd, x, y, z, before);
    // Broadcast a chat message warning about the limit
    sc_systemChat(player_data[i].client_fd, "Block changes limit exceeded. Restore original terrain to continue.", 67);
  }

}

uint8_t makeBlockChange (short x, uint8_t y, short z, block_t block) {

  // A furnace that's gone drops its items (src/vanilla.c)
  furnaceBlockChanged(x, y, z, block);

  // Transmit block update to all in-game clients
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (!getsBlockUpdates(&player_data[i])) continue;
    sc_blockUpdate(player_data[i].client_fd, x, y, z, block);
  }

  return storeBlockChange(x, y, z, block);

}

#ifdef ALLOW_CHESTS
// The items of the chest at x, y, z: the 14 block_changes entries after its
// own, 3 bytes per slot (item ID, count), see chestSlot. NULL if there's no
// chest there.
static uint8_t *getChestStorage (short x, uint8_t y, short z) {
  uint32_t hash = blockCoordHash(x, y, z);
  int pages = blockPagesUsed();
  for (int p = 0; p < pages; p ++) {
    if (!blockPageMayHold(p, hash)) continue;
    BlockChange *page = block_pages[p];
    int n = blockPageLength(p);
    for (int j = 0; j < n; j += blockRecordLength(page[j].block)) {
      if (page[j].block != B_chest) continue;
      if (page[j].x != x || page[j].y != y || page[j].z != z) continue;
      // Its items must be in the same page (finishLoadingBlockChanges)
      if (j + 15 > BLOCK_PAGE_ENTRIES) return NULL;
      return (uint8_t *)&page[j + 1];
    }
  }
  return NULL;
}

// A chest's entries are about to be freed: close it for everyone who has it
// open, so no pointer to it stays in craft_items (vanilla closes the menus
// of a container that's gone, putting the cursor item in the inventory).
// Not inlined: storeBlockChange runs under fluid flow, keep its frame small.
__attribute__((noinline)) static void closeChestViewers (uint8_t *storage_ptr) {
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (!(player_data[i].flags & 0x80)) continue;
    if (memcmp(player_data[i].craft_items, &storage_ptr, sizeof(storage_ptr)) != 0) continue;
    returnCraftingItems(&player_data[i]);
    if (isInPlayState(player_data[i].client_fd)) sc_closeContainer(player_data[i].client_fd, 2);
  }
}
#endif

#ifdef ALLOW_CHESTS
// A natural chest (worldstruct.c) that's opened or broken for the first
// time: until now it cost nothing, now it gets a chest record like a placed
// chest (15 entries in one page), holding its loot (from the seed and its
// position). Returns its items, or NULL if there's no natural chest there
// (or no room). Not inlined: its loot buffer stays off callers' frames.
__attribute__((noinline)) static uint8_t *openNaturalChest (short x, uint8_t y, short z) {
  if (current_dimension == DIM_the_end) return NULL;
  if (getBlockChange(x, y, z) != B_NONE || getTerrainBlock(x, y, z) != B_chest) return NULL;
  uint8_t loot[27 * 3];
  if (!structChestLoot(x, y, z, loot)) return NULL;
  int i = allocChestRecord();
  if (i < 0) return NULL;
  BC(i) = (BlockChange){ .x = x, .z = z, .y = y, .block = B_chest };
  for (int j = 1; j < 15; j ++) BC(i + j) = (BlockChange){ 0, 0, 0, 0 };
  uint8_t *storage = (uint8_t *)&BC(i + 1);
  for (int k = 0; k < 27; k ++) memcpy(chestSlot(storage, k), loot + k * 3, 3);
  noteBlockChange(i);
  #ifndef DISK_SYNC_BLOCKS_ON_INTERVAL
  writeBlockChangesToDisk(i, i + 14);
  #endif
  return storage;
}
#endif

// Records a block change (and saves it) without telling any client. For
// changes clients get with their chunks, like a dimension's arrival spot.
// The VM terrain proxy only hears of these with the next bareiron:sync
// (sc_terrainSync), so they must come before one, as in switchDimension.
uint8_t storeBlockChange (short x, uint8_t y, short z, block_t block) {

  // Calculate terrain at these coordinates and compare it to the input block.
  // Since block changes get overlayed on top of terrain, we don't want to
  // store blocks that don't differ from the base terrain.
  uint8_t is_base_block = block == getTerrainBlock(x, y, z);

  // Look for an entry with matching coordinates and replace it. This
  // prevents having conflicting entries for one set of coordinates.
  // A gap (block B_NONE) is a missing/restored entry.
  int found = -1;
  uint32_t hash = blockCoordHash(x, y, z);
  int pages = blockPagesUsed();
  for (int p = 0; p < pages && found < 0; p ++) {
    if (!blockPageMayHold(p, hash)) continue;
    const BlockChange *page = block_pages[p];
    int n = blockPageLength(p);
    // Chest contents are skipped: item bytes are neither gaps nor blocks
    for (int j = 0; j < n; j += blockRecordLength(page[j].block)) {
      if (page[j].block == B_NONE) continue;
      if (page[j].x == x && page[j].y == y && page[j].z == z) {
        found = (p << BLOCK_PAGE_SHIFT) + j;
        break;
      }
    }
  }

  if (found >= 0) {
    int i = found;
    // Last entry touched by this change, so all of it gets saved
    int last = i;
    #ifdef ALLOW_CHESTS
    // When replacing chests, clear following 14 entries too (item data).
    // They must be saved as well: otherwise the old item bytes come back
    // from flash after a reboot and load as random block changes.
    // Whoever has the chest open gets it closed first.
    if (BC(i).block == B_chest) {
      closeChestViewers((uint8_t *)&BC(i + 1));
      for (int j = 1; j < 15; j ++) BC(i + j).block = B_NONE;
      last = i + 14;
    }
    #endif
    // When placing a chest, the old entry is freed and the chest gets 15
    // free entries below
    uint8_t new_chest = false;
    #ifdef ALLOW_CHESTS
    new_chest = !is_base_block && block == B_chest;
    #endif
    if (is_base_block || new_chest) BC(i).block = B_NONE;
    else BC(i).block = block;
    #ifndef DISK_SYNC_BLOCKS_ON_INTERVAL
    writeBlockChangesToDisk(i, last);
    #endif
    // Freed entries (only once saved: freeing can drop pages)
    if (BC(i).block == B_NONE) releasedBlockChanges(i, last);
    else if (last > i) releasedBlockChanges(i + 1, last);
    if (!new_chest) return 0;
  }

  // Don't create a new entry if it contains the base terrain block
  if (is_base_block) return 0;

  #ifdef ALLOW_CHESTS
  if (block == B_chest) {
    // Chests require 15 consecutive entries in one page: the chest, then
    // 14 entries for the item data (27 slots, 3 bytes each)
    int i = allocChestRecord();
    if (i < 0) { // No more space or memory
      failBlockChange(x, y, z, block);
      return 1;
    }
    BC(i) = (BlockChange){ .x = x, .z = z, .y = y, .block = block };
    // Zero out the following 14 entries for item data
    for (int j = 1; j < 15; j ++) BC(i + j) = (BlockChange){ 0, 0, 0, 0 };
    noteBlockChange(i);
    // Write changes to disk (if applicable)
    #ifndef DISK_SYNC_BLOCKS_ON_INTERVAL
    writeBlockChangesToDisk(i, i + 14);
    #endif
    return 0;
  }
  #endif

  // Store the change at the first free entry
  int i = allocBlockChange();
  // Handle running out of memory for new block changes
  if (i < 0) {
    failBlockChange(x, y, z, block);
    return 1;
  }
  BC(i) = (BlockChange){ .x = x, .z = z, .y = y, .block = block };
  noteBlockChange(i);
  // Write change to disk (if applicable)
  #ifndef DISK_SYNC_BLOCKS_ON_INTERVAL
  writeBlockChangesToDisk(i, i);
  #endif

  return 0;
}

// A natural container (village furnace) opened for the first time: one
// block change entry with its own terrain block marks it as opened, so its
// loot is never rolled again (storeBlockChange would drop an entry equal to
// the terrain, so it's written directly, like a natural chest's record).
// Returns 0 if it's marked now, 1 if it was already (or there's no room).
uint8_t markNaturalBlock (short x, uint8_t y, short z) {
  if (getBlockChange(x, y, z) != B_NONE) return 1;
  int i = allocBlockChange();
  if (i < 0) return 1;
  BC(i) = (BlockChange){ .x = x, .z = z, .y = y, .block = getTerrainBlock(x, y, z) };
  noteBlockChange(i);
  #ifndef DISK_SYNC_BLOCKS_ON_INTERVAL
  writeBlockChangesToDisk(i, i);
  #endif
  return 0;
}

/*
 * Mining rules of the 1.21.8 server, for the palette: block hardness and
 * requiresCorrectToolForDrops() come from its Blocks class, tool kinds from
 * the tags/block/mineable tags and tiers from needs_{stone,iron,diamond}_tool.
 * Clients predict mining from the same tags (build_registries.js).
 */
#define TOOL_SWORD 0
#define TOOL_SHOVEL 1
#define TOOL_PICKAXE 2
#define TOOL_AXE 3
#define TOOL_HOE 4
// The item registry lists each material's sword, shovel, pickaxe, axe and
// hoe in a row: wooden, stone, golden, iron, diamond, netherite
_Static_assert(I_golden_sword == I_wooden_sword + 10 && I_netherite_hoe == I_wooden_sword + 29, "tool item IDs moved");

// The held item's tier if it's a tool of this kind, else 0. Tiers follow
// the incorrect_for_*_tool tags: wood and gold 1, stone 2, iron 3, diamond
// and netherite 4.
static uint8_t toolTier (uint16_t item, uint8_t kind) {
  static const uint8_t tiers[6] = { 1, 2, 1, 3, 4, 4 };
  if (item < I_wooden_sword || item > I_netherite_hoe) return 0;
  uint8_t i = item - I_wooden_sword;
  return i % 5 == kind ? tiers[i / 5] : 0;
}

// Mining speed of the held item on blocks of a tool kind (items.json
// "minecraft:tool"); 1 for the hand and other items
static uint8_t toolSpeed (uint16_t item, uint8_t kind) {
  static const uint8_t speeds[6] = { 2, 4, 12, 6, 8, 9 };
  if (!toolTier(item, kind)) return 1;
  return speeds[(item - I_wooden_sword) / 5];
}

// Whether the held item lets a block drop anything: blocks with
// requiresCorrectToolForDrops() need a tool of their kind and tier
static uint8_t isCorrectToolForDrops (uint16_t held_item, block_t block) {
  switch (block) {
    case B_stone: case B_cobblestone: case B_stone_slab: case B_cobblestone_slab:
    case B_cobblestone_stairs: case B_cobblestone_wall: case B_mossy_cobblestone:
    case B_mossy_cobblestone_wall: case B_granite: case B_polished_granite:
    case B_diorite: case B_polished_diorite: case B_andesite: case B_polished_andesite:
    case B_stone_bricks: case B_mossy_stone_bricks: case B_cracked_stone_bricks:
    case B_chiseled_stone_bricks: case B_stone_brick_stairs: case B_bricks:
    case B_brick_stairs: case B_mud_bricks: case B_mud_brick_stairs:
    case B_sandstone: case B_chiseled_sandstone: case B_cut_sandstone:
    case B_smooth_sandstone: case B_sandstone_stairs: case B_coal_ore: case B_coal_block:
    case B_nether_gold_ore: case B_nether_quartz_ore: case B_redstone_block:
    case B_quartz_block: case B_chiseled_quartz_block: case B_quartz_pillar:
    case B_quartz_stairs: case B_furnace: case B_dispenser: case B_dropper:
    case B_hopper: case B_spawner: case B_enchanting_table: case B_cauldron:
    case B_anvil: case B_chipped_anvil: case B_damaged_anvil: case B_iron_bars:
    case B_iron_trapdoor: case B_chain: case B_bone_block: case B_end_stone:
    case B_end_stone_bricks: case B_prismarine_brick_stairs:
    case B_netherrack: case B_crimson_nylium: case B_warped_nylium:
    case B_magma_block: case B_basalt: case B_polished_basalt:
    case B_blackstone: case B_gilded_blackstone: case B_polished_blackstone_bricks:
    case B_cracked_polished_blackstone_bricks: case B_nether_bricks:
    case B_nether_brick_fence: case B_nether_brick_stairs:
    // Nether structure blocks: blackstone stairs, slabs and walls, lanterns,
    // fence and stair variants (nether_struct_blocks.h)
    STRUCT_PICKAXE_CASES
    // Overworld structure blocks (ow_struct_blocks.h)
    OW_PICKAXE_CASES
      return toolTier(held_item, TOOL_PICKAXE) >= 1;
    case B_iron_ore: case B_iron_block: case B_copper_ore: case B_copper_block:
    case B_lapis_ore: case B_lapis_block:
      return toolTier(held_item, TOOL_PICKAXE) >= 2;
    case B_gold_ore: case B_gold_block: case B_diamond_ore: case B_diamond_block:
    case B_redstone_ore: case B_emerald_ore: case B_emerald_block:
      return toolTier(held_item, TOOL_PICKAXE) >= 3;
    case B_obsidian: case B_crying_obsidian: case B_ancient_debris:
      return toolTier(held_item, TOOL_PICKAXE) >= 4;
    case B_snow: case B_snow_block: OW_SNOW_CASES
      return toolTier(held_item, TOOL_SHOVEL) >= 1;
    case B_cobweb:
      return toolTier(held_item, TOOL_SWORD) || held_item == I_shears;
    default:
      return true;
  }
}

// Returns the result of mining a block: its vanilla loot table without
// enchantments, if the held tool is good enough (getMiningCount says how
// many). Blocks that drop an item other than themselves are in
// build_registries.js (blockToItemOverrides).
// Probability numbers obtained with this formula: N = floor(P * (2 ^ 32))
uint16_t getMiningResult (uint16_t held_item, block_t block) {

  if (!isCorrectToolForDrops(held_item, block)) return 0;

  switch (block) {

    case B_oak_leaves:
      if (held_item == I_shears) return I_oak_leaves;
      // Vanilla rolls these separately; at most one here, each with its
      // own chance, so the averages stay the same
      uint32_t r = fast_rand();
      if (r < 21474836) return I_apple; // 0.5%
      if (r < 107374182) return I_stick; // 2%
      if (r < 322122547) return I_oak_sapling; // 5%
      return 0;

    case B_gravel:
      // Flint 10% of the time, like vanilla (no Fortune here)
      return fast_rand() < 429496730u ? I_flint : I_gravel;

    // The plant itself with shears, otherwise wheat seeds 12.5% of the time
    case B_short_grass:
    case B_fern:
      if (held_item == I_shears) return B_to_I[block];
      return fast_rand() < 536870912 ? I_wheat_seeds : 0;

    // Only with shears
    case B_bush:
    case B_short_dry_grass:
    case B_tall_dry_grass:
    case B_seagrass:
    case B_vine:
    case B_glow_lichen:
    case B_nether_sprouts:
      return held_item == I_shears ? B_to_I[block] : 0;

    case B_dead_bush:
      // The bush with shears, otherwise 0-2 sticks (1 in 3: none)
      if (held_item == I_shears) return I_dead_bush;
      return fast_rand() < 1431655765 ? 0 : I_stick;

    // With shears, otherwise 33% of the time
    case B_weeping_vines:
    case B_weeping_vines_plant:
    case B_twisting_vines:
    case B_twisting_vines_plant:
      if (held_item == I_shears) return B_to_I[block];
      return fast_rand() < 1417339207 ? B_to_I[block] : 0;

    // Grown crops (vanilla loot_table/blocks): wheat and a beetroot (their
    // seeds, also dropped by vanilla, aren't: one item per block here);
    // carrots and potatoes 1-4 (getMiningCount)
    case B_wheat_a7: return I_wheat;
    case B_beetroots_a3: return I_beetroot;
    case B_carrots_a7: return I_carrot;
    case B_potatoes_a7: return I_potato;

    case B_cobweb:
      // Shears keep the cobweb, a sword gets string
      return held_item == I_shears ? I_cobweb : I_string;

    case B_gilded_blackstone:
      // 10%: gold nuggets instead of the block
      return fast_rand() < 429496729 ? I_gold_nugget : I_gilded_blackstone;

    case B_brown_mushroom_block:
    case B_red_mushroom_block:
      // 0-2 mushrooms, none 7 times in 9
      return fast_rand() < 954437176 ? B_to_I[block] : 0;

    default: break;
  }

  return B_to_I[block];

}

// How many of an item getMiningResult gave for a block (vanilla set_count)
uint8_t getMiningCount (uint16_t item, block_t block) {
  switch (block) {
    case B_copper_ore: return 2 + fast_rand() % 4; // 2-5 raw copper
    case B_carrots_a7: case B_potatoes_a7: {
      // Vanilla: 1, plus 3 tries at 4 in 7 (binomial_with_bonus_count)
      uint32_t r = fast_rand();
      return 1 + ((r & 0xFFFF) % 7 < 4) + (((r >> 16) & 0xFF) % 7 < 4) + ((r >> 24) % 7 < 4);
    }
    case B_nether_gold_ore: return 2 + fast_rand() % 5; // 2-6 gold nuggets
    case B_redstone_ore: return 4 + fast_rand() % 2; // 4-5 redstone
    case B_lapis_ore: return 4 + fast_rand() % 6; // 4-9 lapis lazuli
    case B_glowstone: return 2 + fast_rand() % 3; // 2-4 glowstone dust
    case B_melon: return 3 + fast_rand() % 5; // 3-7 melon slices
    case B_snow_block: return 4; // snowballs
    case B_clay: return 4; // clay balls
    case B_bookshelf: return 3; // books
    case B_ender_chest: return 8; // obsidian
    case B_gilded_blackstone: return item == I_gold_nugget ? 2 + fast_rand() % 4 : 1;
    // 1-2 sticks or mushrooms (the chance of none is in getMiningResult)
    case B_oak_leaves:
    case B_dead_bush:
      return item == I_stick ? 1 + (fast_rand() & 1) : 1;
    case B_brown_mushroom_block:
    case B_red_mushroom_block:
      return 1 + (fast_rand() & 1);
    default: return 1;
  }
}

// Ice broken over something solid or a liquid turns into water, except in
// the Nether (vanilla IceBlock.playerDestroy). Call after breaking it.
void meltBrokenIce (short x, uint8_t y, short z) {
  if (current_dimension == DIM_the_nether) return;
  block_t below = getBlockAt(x, y - 1, z);
  uint8_t liquid = (below >= B_water && below < B_water + 8) || isLavaId(below);
  if (isPassableBlock(below) && !liquid) return;
  if (makeBlockChange(x, y, z, B_water)) return;
  #ifdef DO_FLUID_FLOW
  updateFluidsAround(x, y, z);
  #endif
}

// Rolls a random number to determine whether the player's tool should break
void bumpToolDurability (PlayerData *player) {

  if (!tools_break) return;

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

// Checks whether the given block would be mined instantly with the held
// tool. Clients only send "start digging" for those, so this has to agree
// with them: speed / hardness / 30 >= 1 (vanilla getDestroyProgress)
uint8_t isInstantlyMined (PlayerData *player, block_t block) {

  uint16_t held_item = player->inventory_items[player->hotbar];

  switch (block) {
    // Hardness 0: anything breaks these at once. Punching fire puts it out.
    case B_fire: case B_soul_fire: case B_torch: case B_soul_torch:
    case B_wall_torch: case B_wall_torch_south: case B_wall_torch_west: case B_wall_torch_east:
    case B_redstone_torch: case B_oak_sapling: case B_short_grass: case B_fern:
    case B_dead_bush: case B_bush: case B_short_dry_grass: case B_tall_dry_grass:
    case B_seagrass: case B_dandelion: case B_torchflower: case B_poppy:
    case B_blue_orchid: case B_allium: case B_azure_bluet: case B_red_tulip:
    case B_orange_tulip: case B_white_tulip: case B_pink_tulip: case B_oxeye_daisy:
    case B_cornflower: case B_wither_rose: case B_lily_of_the_valley:
    case B_cactus_flower: case B_brown_mushroom: case B_red_mushroom:
    case B_sugar_cane: case B_lily_pad: case B_wheat: case B_nether_wart:
    case B_crimson_fungus: case B_warped_fungus: case B_crimson_roots:
    case B_warped_roots: case B_nether_sprouts: case B_weeping_vines:
    case B_weeping_vines_plant: case B_twisting_vines: case B_twisting_vines_plant:
    case B_tnt: case B_slime_block: case B_repeater: case B_comparator:
    case B_tripwire_hook: case B_flower_pot: case B_potted_poppy:
    OW_INSTANT_CASES
    GROWN_CROP_CASES
      return true;
    // Hardness 0.1 takes speed 3 (stone tools), 0.2 takes 6 (iron, diamond,
    // netherite, gold) and 0.4 takes 12 (gold)
    case B_snow: OW_SNOW_CASES
      return toolSpeed(held_item, TOOL_SHOVEL) >= 3;
    case B_moss_carpet:
      return toolSpeed(held_item, TOOL_HOE) >= 3;
    case B_snow_block:
      return toolSpeed(held_item, TOOL_SHOVEL) >= 6;
    case B_oak_leaves: OW_LEAVES_CASES
      // Shears mine leaves at speed 15
      return held_item == I_shears || toolSpeed(held_item, TOOL_HOE) >= 6;
    case B_vine: OW_VINE_CASES case B_glow_lichen: case B_brown_mushroom_block:
    case B_red_mushroom_block: case B_mushroom_stem: case B_daylight_detector:
      return toolSpeed(held_item, TOOL_AXE) >= 6;
    case B_netherrack: case B_crimson_nylium: case B_warped_nylium:
      return toolSpeed(held_item, TOOL_PICKAXE) >= 12;
    case B_ladder: OW_LADDER_CASES
      return toolSpeed(held_item, TOOL_AXE) >= 12;
    default:
      return false;
  }

}

// Checks whether the given block has to have something beneath it
uint8_t isColumnBlock (block_t block) {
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
    block == B_soul_fire ||
    // Plants and torches pop off too: no floating flowers
    block == B_dandelion || block == B_torchflower || block == B_poppy || block == B_blue_orchid ||
    block == B_allium || block == B_azure_bluet || block == B_red_tulip || block == B_orange_tulip ||
    block == B_white_tulip || block == B_pink_tulip || block == B_oxeye_daisy || block == B_cornflower ||
    block == B_wither_rose || block == B_lily_of_the_valley || block == B_cactus_flower ||
    block == B_fern || block == B_bush || block == B_short_dry_grass || block == B_tall_dry_grass ||
    block == B_sugar_cane || block == B_brown_mushroom || block == B_red_mushroom ||
    block == B_wheat || block == B_nether_wart || block == B_soul_torch || block == B_redstone_torch ||
    block == B_crimson_fungus || block == B_warped_fungus || block == B_crimson_roots ||
    block == B_warped_roots || block == B_nether_sprouts
  );
}

// Checks whether the given block is non-solid
uint8_t isPassableBlock (block_t block) {
  return (
    block == B_air ||
    (block >= B_water && block < B_water + 8) ||
    isLavaId(block) ||
    block == B_snow ||
    block == B_moss_carpet ||
    block == B_short_grass ||
    block == B_dead_bush ||
    isTorchBlock(block) ||
    block == B_fire ||
    block == B_soul_fire ||
    block == B_nether_portal ||
    block == B_nether_portal_z
  );
}
// Checks whether the given block is non-solid and spawnable
uint8_t isPassableSpawnBlock (block_t block) {
    if ((block >= B_water && block < B_water + 8) ||
        isLavaId(block) ||
        block == B_fire || block == B_soul_fire ||
        block == B_nether_portal || block == B_nether_portal_z)
    {
        return 0;
    }
    return isPassableBlock(block);
}

// Checks whether the given block can be replaced by another block
uint8_t isReplaceableBlock (block_t block) {
  return (
    block == B_air ||
    (block >= B_water && block < B_water + 8) ||
    isLavaId(block) ||
    block == B_short_grass ||
    block == B_snow ||
    block == B_fire ||
    block == B_soul_fire
  );
}

/*
 * Glass panes and iron bars join their neighbors like vanilla's
 * IronBarsBlock: one block state per set of joined sides (palette entries
 * glass_pane_mN, iron_bars_mN). Clients don't work this out themselves, so
 * the server sends the right state when one is placed and when a block
 * next to one is placed or broken by a player.
 */
static const block_t glass_pane_by_mask[16] = {
  B_glass_pane_m0, B_glass_pane_m1, B_glass_pane_m2, B_glass_pane_m3,
  B_glass_pane_m4, B_glass_pane_ns, B_glass_pane_m6, B_glass_pane_m7,
  B_glass_pane_m8, B_glass_pane_m9, B_glass_pane_ew, B_glass_pane_m11,
  B_glass_pane_m12, B_glass_pane_m13, B_glass_pane_m14, B_glass_pane_m15
};
static const block_t iron_bars_by_mask[16] = {
  B_iron_bars, B_iron_bars_m1, B_iron_bars_m2, B_iron_bars_m3,
  B_iron_bars_m4, B_iron_bars_m5, B_iron_bars_m6, B_iron_bars_m7,
  B_iron_bars_m8, B_iron_bars_m9, B_iron_bars_m10, B_iron_bars_m11,
  B_iron_bars_m12, B_iron_bars_m13, B_iron_bars_m14, B_iron_bars_m15
};

uint8_t paneKind (block_t block) {
  if (block == B_glass_pane_ns || block == B_glass_pane_ew || (block >= B_glass_pane_m0 && block <= B_glass_pane_m15)) return 1;
  if (block == B_iron_bars || (block >= B_iron_bars_m1 && block <= B_iron_bars_m15)) return 2;
  return 0;
}

block_t paneWithMask (block_t block, int mask) {
  uint8_t kind = paneKind(block);
  if (kind == 1) return glass_pane_by_mask[mask & 15];
  if (kind == 2) return iron_bars_by_mask[mask & 15];
  return block;
}

static uint8_t isDoorBlock (block_t block);
uint8_t isSturdyBlock (block_t block) {
  if (isMobPassable(block) || paneKind(block)) return false;
  // Every bed and door (ow_struct_blocks.h)
  if (isBedBlock(block) || isDoorBlock(block)) return false;
  switch (block) {
    // Blocks whose sides aren't full squares
    case B_oak_slab: case B_stone_slab: case B_cobblestone_slab:
    case B_oak_stairs: case B_oak_stairs_south: case B_cobblestone_stairs:
    case B_brick_stairs: case B_stone_brick_stairs: case B_mud_brick_stairs:
    case B_nether_brick_stairs: case B_sandstone_stairs: case B_quartz_stairs:
    case B_spruce_stairs: case B_spruce_stairs_south: case B_acacia_stairs:
    case B_acacia_stairs_south: case B_prismarine_brick_stairs:
    case B_chest: case B_ender_chest: case B_oak_fence: case B_nether_brick_fence:
    case B_cobblestone_wall: case B_mossy_cobblestone_wall:
    case B_oak_door: case B_oak_door_upper: case B_oak_door_east: case B_oak_door_east_upper:
    case B_oak_door_open: case B_oak_door_open_upper: case B_oak_door_east_open:
    case B_oak_door_east_open_upper:
    case B_white_bed: case B_white_bed_head: case B_red_bed: case B_red_bed_head:
    case B_cake: case B_cactus: case B_farmland: case B_dirt_path: case B_ladder:
    case B_enchanting_table: case B_brewing_stand: case B_dragon_egg: case B_chain:
    case B_end_portal_frame: case B_end_portal_frame_eye:
    case B_end_portal_frame_south: case B_end_portal_frame_west: case B_end_portal_frame_east:
    case B_end_portal_frame_eye_south: case B_end_portal_frame_eye_west: case B_end_portal_frame_eye_east:
    case B_flower_pot: case B_potted_poppy: case B_wither_skeleton_skull:
    case B_anvil: case B_chipped_anvil: case B_damaged_anvil: case B_hopper:
    case B_daylight_detector: case B_bell: case B_lily_pad: case B_iron_trapdoor:
    case B_snow: case B_end_portal:
      return false;
  }
  return !isTorchBlock(block);
}

// Vanilla IronBarsBlock.attachsTo: other panes and bars, walls, and full
// faces, except those of leaves, pumpkins, melons and barriers
static uint8_t paneAttachesTo (block_t block) {
  switch (block) {
    case B_oak_leaves: case B_carved_pumpkin: case B_jack_o_lantern:
    case B_pumpkin: case B_melon: case B_barrier:
      return false;
  }
  return paneKind(block) || block == B_cobblestone_wall || block == B_mossy_cobblestone_wall || isSturdyBlock(block);
}

// North, east, south and west, as in the masks above
static const int8_t pane_dirs[4][2] = { { 0, -1 }, { 1, 0 }, { 0, 1 }, { -1, 0 } };

int paneMaskAt (int x, int y, int z) {
  int mask = 0;
  for (int d = 0; d < 4; d ++) {
    if (paneAttachesTo(getBlockAt(x + pane_dirs[d][0], y, z + pane_dirs[d][1]))) mask |= 1 << d;
  }
  return mask;
}

void updatePanesAround (short x, uint8_t y, short z) {
  for (int d = 0; d < 4; d ++) {
    short nx = x + pane_dirs[d][0], nz = z + pane_dirs[d][1];
    block_t block = getBlockAt(nx, y, nz);
    if (!paneKind(block)) continue;
    block_t joined = paneWithMask(block, paneMaskAt(nx, y, nz));
    if (joined != block) makeBlockChange(nx, y, nz, joined);
  }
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

// Returns the maximum stack size of an item: max_stack_size in vanilla's
// items.json, for every item. Each range is a run of consecutive item IDs
// (1.21.8) with the same size.
uint8_t getItemStackSize (uint16_t item) {

  // Potions and enchanted books with components (src/potions.c)
  if (isVariantItem(item)) return 1;
  if (
    (item >= I_shulker_box && item <= I_black_shulker_box) ||
    // Saddle, harnesses, minecarts, carrot and warped fungus on a stick
    (item >= I_saddle && item <= I_warped_fungus_on_a_stick) ||
    // Elytra, boats and rafts
    (item >= I_elytra && item <= I_bamboo_chest_raft) ||
    item == I_turtle_helmet ||
    item == I_wolf_armor ||
    item == I_flint_and_steel ||
    item == I_bow ||
    // Swords, shovels, pickaxes, axes and hoes
    (item >= I_wooden_sword && item <= I_netherite_hoe) ||
    item == I_mushroom_stew ||
    // Armor
    (item >= I_leather_helmet && item <= I_netherite_boots) ||
    (item >= I_water_bucket && item <= I_powder_snow_bucket) ||
    (item >= I_milk_bucket && item <= I_tadpole_bucket) ||
    // Bundles, fishing rod
    (item >= I_bundle && item <= I_fishing_rod) ||
    item == I_spyglass ||
    // Cake, beds
    (item >= I_cake && item <= I_black_bed) ||
    item == I_shears ||
    item == I_potion ||
    item == I_writable_book ||
    item == I_mace ||
    item == I_enchanted_book ||
    item == I_rabbit_stew ||
    (item >= I_iron_horse_armor && item <= I_leather_horse_armor) ||
    item == I_command_block_minecart ||
    item == I_beetroot_soup ||
    item == I_splash_potion ||
    // Lingering potion, shield, totem of undying
    (item >= I_lingering_potion && item <= I_totem_of_undying) ||
    // Knowledge book, debug stick, music discs
    (item >= I_knowledge_book && item <= I_music_disc_tears) ||
    item == I_trident ||
    item == I_crossbow ||
    item == I_suspicious_stew ||
    // Banner patterns, goat horn
    (item >= I_flower_banner_pattern && item <= I_goat_horn) ||
    item == I_brush
  ) return 1;

  if (
    // Signs, hanging signs, bucket
    (item >= I_oak_sign && item <= I_bucket) ||
    item == I_snowball ||
    (item >= I_egg && item <= I_brown_egg) ||
    item == I_ender_pearl ||
    item == I_written_book ||
    item == I_armor_stand ||
    (item >= I_white_banner && item <= I_black_banner) ||
    item == I_honey_bottle
  ) return 16;

  return 64;
}

// Returns defense points for the given piece of armor (its armor
// attribute in items.json). If the input item is not armor, returns 0
uint8_t getItemDefensePoints (uint16_t item) {

  switch (item) {
    case I_leather_helmet: return 1;
    case I_golden_helmet: return 2;
    case I_chainmail_helmet: return 2;
    case I_iron_helmet: return 2;
    case I_turtle_helmet: return 2;
    case I_diamond_helmet: // Same as netherite
    case I_netherite_helmet: return 3;
    case I_leather_chestplate: return 3;
    case I_golden_chestplate: return 5;
    case I_chainmail_chestplate: return 5;
    case I_iron_chestplate: return 6;
    case I_diamond_chestplate: // Same as netherite
    case I_netherite_chestplate: return 8;
    case I_leather_leggings: return 2;
    case I_golden_leggings: return 3;
    case I_chainmail_leggings: return 4;
    case I_iron_leggings: return 5;
    case I_diamond_leggings: // Same as netherite
    case I_netherite_leggings: return 6;
    case I_leather_boots: return 1;
    case I_golden_boots: return 1;
    case I_chainmail_boots: return 1;
    case I_iron_boots: return 2;
    case I_diamond_boots: // Same as netherite
    case I_netherite_boots: return 3;
    default: break;
  }

  return 0;
}

// Armor toughness of a piece of armor (items.json): diamond 2, netherite 3
static uint8_t getItemToughness (uint16_t item) {
  switch (item) {
    case I_diamond_helmet:
    case I_diamond_chestplate:
    case I_diamond_leggings:
    case I_diamond_boots:
      return 2;
    case I_netherite_helmet:
    case I_netherite_chestplate:
    case I_netherite_leggings:
    case I_netherite_boots:
      return 3;
    default: return 0;
  }
}

// Total armor toughness of the player's equipped armor
static uint8_t getPlayerToughness (PlayerData *player) {
  uint8_t toughness = 0;
  for (int i = 36; i < 40; i ++) toughness += getItemToughness(player->inventory_items[i]);
  return toughness;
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
    case I_chainmail_helmet:
    case I_iron_helmet:
    case I_turtle_helmet:
    case I_diamond_helmet:
    case I_netherite_helmet:
      return 39;
    case I_leather_chestplate:
    case I_golden_chestplate:
    case I_chainmail_chestplate:
    case I_iron_chestplate:
    case I_diamond_chestplate:
    case I_netherite_chestplate:
      return 38;
    case I_leather_leggings:
    case I_golden_leggings:
    case I_chainmail_leggings:
    case I_iron_leggings:
    case I_diamond_leggings:
    case I_netherite_leggings:
      return 37;
    case I_leather_boots:
    case I_golden_boots:
    case I_chainmail_boots:
    case I_iron_boots:
    case I_diamond_boots:
    case I_netherite_boots:
      return 36;
    default: break;
  }

  return 255;
}

// Returns the food points an item gives (0 if it isn't food) and sets its
// saturation. The saturation ratio from vanilla to here is about 1:500.
static uint8_t getFoodValue (uint16_t item, uint16_t *saturation) {
  switch (item) {
    case I_chicken: *saturation = 600; return 2;
    case I_beef: *saturation = 900; return 3;
    case I_porkchop: *saturation = 900; return 3;
    case I_mutton: *saturation = 600; return 2;
    case I_cooked_chicken: *saturation = 3600; return 6;
    case I_cooked_beef: *saturation = 6400; return 8;
    case I_cooked_porkchop: *saturation = 6400; return 8;
    case I_cooked_mutton: *saturation = 4800; return 6;
    case I_rotten_flesh: *saturation = 400; return 4;
    case I_apple: *saturation = 1200; return 4;
    // Found in chests, or dropped (zombies, spiders, melons)
    case I_bread: *saturation = 3000; return 5;
    case I_baked_potato: *saturation = 3000; return 5;
    case I_potato: *saturation = 300; return 1;
    case I_poisonous_potato: *saturation = 600; return 2;
    case I_carrot: *saturation = 1800; return 3;
    case I_golden_carrot: *saturation = 7200; return 6;
    case I_golden_apple: *saturation = 4800; return 4;
    case I_enchanted_golden_apple: *saturation = 4800; return 4;
    case I_cooked_cod: *saturation = 3000; return 5;
    case I_cooked_salmon: *saturation = 4800; return 6;
    case I_spider_eye: *saturation = 1600; return 2;
    case I_melon_slice: *saturation = 600; return 2;
    default: *saturation = 0; return 0;
  }
}

static void soundNear (int sound, int category, double x, double y, double z, float volume, float pitch, PlayerData *except);
#define SOUND_PLAYER_BURP 1173
#define SOUND_SHEEP_SHEAR 1295

// Handles the player eating the item in the hand they eat with: the
// selected slot, or the off hand with COMBAT_EAT_OFFHAND (set when eating
// starts, see handlePlayerUseItem)
// Returns whether the operation was succesful (item was consumed)
// If `just_check` is set to true, the item doesn't get consumed
uint8_t handlePlayerEating (PlayerData *player, uint8_t just_check) {

  uint8_t slot = (combat.flags[player - player_data] & COMBAT_EAT_OFFHAND) ? 40 : player->hotbar;
  uint16_t item = player->inventory_items[slot];
  uint8_t count = player->inventory_count[slot];

  // Exit early if player isn't holding anything
  if (item == 0 || count == 0) return false;

  // A potion (src/potions.c): its effect, and the glass bottle is left
  if (isDrinkable(item)) {
    if (just_check) return true;
    if (GAMEMODE != 1) {
      player->inventory_items[slot] = I_glass_bottle;
      player->inventory_count[slot] = 1;
    }
    sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), player->inventory_count[slot], player->inventory_items[slot]);
    if (item == VI_FIRE_RES_POTION) giveFireResistance(player, FIRE_RES_POTION_TICKS);
    return true;
  }

  uint16_t saturation;
  uint8_t food = getFoodValue(item, &saturation);

  // Only food gets eaten: the hand may hold something else by now (the
  // player switched slots), which must not be used up instead
  if (food == 0) return false;
  // A full player only eats golden apples and chorus fruit
  if (player->hunger >= 20 && !canAlwaysEat(item)) return false;

  // If just checking the item, return before making any changes
  if (just_check) return true;

  // Apply saturation and food boost (vanilla: saturation never goes
  // above the food level)
  player->hunger += food;
  if (player->hunger > 20) player->hunger = 20;
  uint32_t sat = player->saturation + saturation;
  player->saturation = sat > player->hunger * 500u ? player->hunger * 500u : sat;
  uint16_t eaten = item;

  // Consume held item
  count -= 1;
  if (count == 0) item = 0;
  player->inventory_items[slot] = item;
  player->inventory_count[slot] = count;

  // Update the client of these changes, and burp (vanilla: for everyone)
  sc_entityEvent(player->client_fd, player->client_fd, 9);
  soundNear(SOUND_PLAYER_BURP, 7, player->x + 0.5, player->y, player->z + 0.5, 0.5f, (fast_rand() & 0xFF) / 2560.0f + 0.9f, NULL);
  sc_setHealth(player->client_fd, player->health, player->hunger, player->saturation);
  sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), count, item);
  applyFoodEffects(player, eaten);
  grantAdvancement(player, ADV_HUSBANDRY_ROOT);

  return true;
}

/*
 * Fluids, like vanilla 1.21 (FlowingFluid, WaterFluid, LavaFluid and
 * LiquidBlock). A fluid block that may have to change gets a scheduled
 * tick: water 5 game ticks later, lava 30 (10 in the Nether). The tick
 * works its level out again from its neighbors (drying up when nothing
 * feeds it anymore), then the fluid flows down, or else sideways, toward
 * the nearest drop within 4 blocks (lava outside the Nether: 2), or every
 * way if there's none. Each block that changes schedules its neighbors, so
 * flowing and drying up both go one block per tick, as in vanilla. Lava
 * with water above or beside it hardens at once (portal.c); lava flowing
 * down into water turns that into stone.
 *
 * Falling fluid (vanilla's level 8) has no block state here: flowing fluid
 * with the same fluid right above it is falling. It's stored as water
 * level 1 or lava level 2, and the client draws it full height anyway
 * because of the fluid above. So a waterfall dries up like vanilla once
 * its source is gone, instead of leaving sources behind.
 *
 * Pending ticks live in a fixed array (no recursion, nothing big on the
 * stack: recursive flow once overflowed the game task's stack). Each
 * server tick runs two game ticks' worth, but starts no more of them once
 * FLUID_BUDGET_US have gone by (half of it for the first game tick): the
 * rest waits, so a flood slows down instead of stalling the server. Fluid stops flowing into new
 * blocks while fewer than FLUID_BLOCK_RESERVE block changes are left
 * (drying up still works), so players keep room to build.
 */
#ifndef FLUID_TICKS
#define FLUID_TICKS 192
#endif
#ifndef FLUID_BUDGET_US
#define FLUID_BUDGET_US 8000
#endif
#ifndef FLUID_BLOCK_RESERVE
#define FLUID_BLOCK_RESERVE 1000
#endif
#ifdef ESP_PLATFORM
  #include "esp_system.h"
#endif

typedef struct { short x, z; uint8_t y, due; } FluidTick;
static FluidTick fluid_ticks[FLUID_TICKS];
// The dimension of each pending tick (every loaded dimension's fluid flows)
static uint8_t fluid_tick_dims[FLUID_TICKS];
static uint16_t fluid_tick_count = 0;
// Game tick of the fluid ticks being run (low byte; 2 per server tick),
// per dimension
static uint8_t fluid_clock[DIMENSION_COUNT];
#define fluid_now (fluid_clock[current_dimension])
#ifdef FLUID_DEBUG
static uint32_t fluid_work = 0; // Block reads
#endif
// A bit per hash of each queued position (stale bits only cost a search)
static uint32_t fluid_queued[8];
#define FLUID_TICK_DONE ((short)-32768)

// +X, -X, +Z, -Z: the opposite of direction d is d ^ 1
static const int8_t fluid_dirs[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };

static inline uint8_t fluidHash (short x, uint8_t y, short z) {
  return (uint8_t)(x * 73 ^ z * 151 ^ y * 29);
}

static block_t fluidAt (int x, int y, int z) {
  if (y < 0) return B_bedrock;
  if (y > 255) return B_air;
  #ifdef FLUID_DEBUG
  fluid_work ++;
  #endif
  return getBlockAt(x, y, z);
}

// B_water, B_lava, or 0 for anything else
static block_t fluidOf (block_t block) {
  if (block >= B_water && block < B_water + 8) return B_water;
  if (isLavaId(block)) return B_lava;
  return 0;
}

// Vanilla's level: 0 for a source, then 1 more per block (lava outside
// the Nether: 2 more)
static uint8_t fluidLevel (block_t block) {
  if (block >= B_water && block < B_water + 8) return block - B_water;
  if (block >= B_lava && block < B_lava + 4) return (block - B_lava) * 2;
  if (block == B_lava_1) return 1;
  if (block == B_lava_3) return 3;
  if (block == B_lava_5) return 5;
  return 7;
}

static block_t fluidBlock (block_t fluid, uint8_t level) {
  static const block_t odd_lava[4] = { B_lava_1, B_lava_3, B_lava_5, B_lava_7 };
  if (fluid == B_water) return B_water + level;
  return (level & 1) ? odd_lava[level >> 1] : B_lava + level / 2;
}

// How falling fluid is stored (see above)
#define FLUID_FALLING(fluid) ((fluid) + 1)

static uint8_t fluidDropOff (block_t fluid) {
  return fluid == B_lava && current_dimension != DIM_the_nether ? 2 : 1;
}

// In game ticks
static uint8_t fluidDelay (block_t fluid) {
  if (fluid == B_water) return 5;
  return current_dimension == DIM_the_nether ? 10 : 30;
}

static void scheduleFluidTick (short x, uint8_t y, short z, uint8_t delay) {
  // Already scheduled: the earlier tick stays (vanilla)
  uint8_t h = fluidHash(x, y, z);
  if (fluid_queued[h >> 5] & (1u << (h & 31))) {
    for (int i = 0; i < fluid_tick_count; i ++) {
      if (fluid_ticks[i].x == x && fluid_ticks[i].z == z && fluid_ticks[i].y == y &&
          fluid_tick_dims[i] == current_dimension) return;
    }
  }
  // Full: the block stays as it is until something next to it changes
  if (fluid_tick_count >= FLUID_TICKS) return;
  fluid_queued[h >> 5] |= 1u << (h & 31);
  fluid_tick_dims[fluid_tick_count] = current_dimension;
  fluid_ticks[fluid_tick_count ++] = (FluidTick){ .x = x, .z = z, .y = y, .due = (uint8_t)(fluid_now + delay) };
}

// current_dimension is unloaded: its fluid stops where it is
static void dropFluidTicks (void) {
  int kept = 0;
  for (int i = 0; i < fluid_tick_count; i ++) {
    if (fluid_tick_dims[i] == current_dimension) continue;
    fluid_tick_dims[kept] = fluid_tick_dims[i];
    fluid_ticks[kept ++] = fluid_ticks[i];
  }
  fluid_tick_count = kept;
}

// Whether fluid may take a block that isn't fluid yet (a new block change)
static uint8_t fluidHasRoom (void) {
  if (block_changes_count + FLUID_BLOCK_RESERVE >= MAX_BLOCK_CHANGES) return false;
  #ifdef ESP_PLATFORM
  // The next change may need a new page (ensurePage), with heap to spare
  if ((block_changes_count & BLOCK_PAGE_MASK) == 0 &&
      esp_get_free_heap_size() < BLOCK_PAGE_ALLOC_BYTES + BLOCK_PAGE_HEAP_RESERVE + 4096) return false;
  #endif
  return true;
}

// Schedules the fluid next to x, y, z (no hardening right now)
static void scheduleFluidsAround (short x, uint8_t y, short z) {
  for (int i = 0; i < 6; i ++) {
    int nx = x, ny = y, nz = z;
    if (i < 4) { nx += fluid_dirs[i][0]; nz += fluid_dirs[i][1]; }
    else ny += i == 4 ? 1 : -1;
    if (ny < 0 || ny > 255) continue;
    block_t fluid = fluidOf(fluidAt(nx, ny, nz));
    if (fluid) scheduleFluidTick(nx, ny, nz, fluidDelay(fluid));
  }
}

// LiquidBlock.onPlace / neighborChanged
void checkFluidUpdate (short x, uint8_t y, short z, block_t block) {
  block_t fluid = fluidOf(block);
  if (!fluid) return;
  if (fluid == B_lava && hardenLava(x, y, z, block)) {
    scheduleFluidsAround(x, y, z);
    return;
  }
  scheduleFluidTick(x, y, z, fluidDelay(fluid));
}

void updateFluidsAround (short x, uint8_t y, short z) {
  checkFluidUpdate(x, y, z, fluidAt(x, y, z));
  for (int i = 0; i < 6; i ++) {
    int nx = x, ny = y, nz = z;
    if (i < 4) { nx += fluid_dirs[i][0]; nz += fluid_dirs[i][1]; }
    else ny += i == 4 ? 1 : -1;
    if (ny < 0 || ny > 255) continue;
    checkFluidUpdate(nx, ny, nz, fluidAt(nx, ny, nz));
  }
}

// Sets a block for the fluid code and updates the fluid around it
static uint8_t setFluidBlock (short x, uint8_t y, short z, block_t block) {
  if (makeBlockChange(x, y, z, block)) return false;
  updateFluidsAround(x, y, z);
  return true;
}

// FlowingFluid.getNewLiquid: what the fluid at x, y, z should be now, from
// its neighbors. B_air if it dries up.
static block_t newFluidAt (short x, int y, short z, block_t fluid) {
  uint8_t max = 0, sources = 0;
  for (int d = 0; d < 4; d ++) {
    short nx = x + fluid_dirs[d][0], nz = z + fluid_dirs[d][1];
    block_t block = fluidAt(nx, y, nz);
    if (fluidOf(block) != fluid) continue;
    uint8_t amount;
    if (block == fluid) { sources ++; amount = 8; }
    else if (max < 8 && fluidOf(fluidAt(nx, y + 1, nz)) == fluid) amount = 8; // Falling
    else amount = 8 - fluidLevel(block);
    if (amount > max) max = amount;
  }
  // Infinite water: between two sources, over something solid or a source
  if (fluid == B_water && sources >= 2) {
    block_t below = fluidAt(x, y - 1, z);
    if (below == B_water || !isPassableBlock(below)) return B_water;
  }
  if (fluidOf(fluidAt(x, y + 1, z)) == fluid) return FLUID_FALLING(fluid);
  int amount = max - fluidDropOff(fluid);
  return amount <= 0 ? B_air : fluidBlock(fluid, 8 - amount);
}

/*
 * Where fluid spreading sideways goes (FlowingFluid.getSpread): toward the
 * nearest drop within `reach` blocks. The blocks around are read once per
 * spread into this cache (dx, dz up to 5 away), not on the stack.
 */
#define SLOPE_SIDE 11
static struct {
  short x, z;
  int y;
  block_t fluid;
  uint8_t reach;
  block_t block[SLOPE_SIDE * SLOPE_SIDE];
  uint8_t hole[SLOPE_SIDE * SLOPE_SIDE];
} slope;

static block_t slopeBlock (int dx, int dz) {
  block_t *block = &slope.block[(dx + 5) * SLOPE_SIDE + dz + 5];
  if (*block == B_NONE) *block = fluidAt(slope.x + dx, slope.y, slope.z + dz);
  return *block;
}

// Something fluid could flow down into below dx, dz
static uint8_t slopeHole (int dx, int dz) {
  uint8_t *hole = &slope.hole[(dx + 5) * SLOPE_SIDE + dz + 5];
  if (*hole == 0xFF) *hole = isReplaceableBlock(fluidAt(slope.x + dx, slope.y - 1, slope.z + dz));
  return *hole;
}

// Fluid can pass a block it could flow into, or the same fluid that isn't a source
static uint8_t slopePassable (block_t block) {
  return block != slope.fluid && isReplaceableBlock(block);
}

static int slopeDistance (int dx, int dz, int distance, int from) {
  int best = 1000;
  for (int d = 0; d < 4; d ++) {
    if (d == from) continue;
    int nx = dx + fluid_dirs[d][0], nz = dz + fluid_dirs[d][1];
    if (!slopePassable(slopeBlock(nx, nz))) continue;
    if (slopeHole(nx, nz)) return distance;
    if (distance < slope.reach) {
      int found = slopeDistance(nx, nz, distance + 1, d ^ 1);
      if (found < best) best = found;
    }
  }
  return best;
}

// FlowingFluid.spreadToSides
static void spreadFluidSideways (short x, uint8_t y, short z, block_t fluid, block_t block, uint8_t falling) {

  int amount = falling ? 7 : (block == fluid ? 8 : 8 - fluidLevel(block)) - fluidDropOff(fluid);
  if (amount <= 0) return;

  // Fluid only flows into blocks that aren't fluid (the same fluid updates
  // its own level, lava next to water hardens, water stops lava): nothing
  // else to work out if there's none of those around
  block_t around[4];
  uint8_t open = false;
  for (int d = 0; d < 4; d ++) {
    around[d] = fluidAt(x + fluid_dirs[d][0], y, z + fluid_dirs[d][1]);
    if (!fluidOf(around[d]) && isReplaceableBlock(around[d])) open = true;
  }
  if (!open) return;

  slope.x = x; slope.y = y; slope.z = z;
  slope.fluid = fluid;
  slope.reach = fluid == B_lava && current_dimension != DIM_the_nether ? 2 : 4;
  memset(slope.block, 0xFF, sizeof(slope.block)); // B_NONE
  memset(slope.hole, 0xFF, sizeof(slope.hole)); // not worked out yet
  for (int d = 0; d < 4; d ++) {
    slope.block[(fluid_dirs[d][0] + 5) * SLOPE_SIDE + fluid_dirs[d][1] + 5] = around[d];
  }

  int nearest = 1000;
  uint8_t flows = 0;
  block_t into[4];
  for (int d = 0; d < 4; d ++) {
    if (!slopePassable(around[d])) continue;
    int dx = fluid_dirs[d][0], dz = fluid_dirs[d][1];
    int distance = slopeHole(dx, dz) ? 0 : slopeDistance(dx, dz, 1, d ^ 1);
    if (distance < nearest) flows = 0;
    if (distance <= nearest) {
      nearest = distance;
      if (!fluidOf(around[d])) {
        into[d] = newFluidAt(x + dx, y, z + dz, fluid);
        if (into[d]) flows |= 1 << d;
      }
    }
  }

  if (!flows || !fluidHasRoom()) return;
  for (int d = 0; d < 4; d ++) {
    if (flows & (1 << d)) setFluidBlock(x + fluid_dirs[d][0], y, z + fluid_dirs[d][1], into[d]);
  }

}

// FlowingFluid.spread: down if possible, else sideways
static void spreadFluid (short x, uint8_t y, short z, block_t fluid, block_t block) {

  block_t below = fluidAt(x, y - 1, z);
  // Fluid of the same kind below that isn't a source updates by itself
  if (y > 0 && below != fluid && isReplaceableBlock(below) && fluidOf(below) != fluid) {
    block_t under = fluidOf(below);
    if (under == B_water) {
      // Lava flowing down into water: stone
      lavaOntoWater(x, y - 1, z);
      scheduleFluidsAround(x, y - 1, z);
    } else if (under == B_lava) {
      // Water above lava: the lava hardens
      if (hardenLava(x, y - 1, z, below)) scheduleFluidsAround(x, y - 1, z);
      return;
    } else {
      if (!fluidHasRoom()) return;
      setFluidBlock(x, y - 1, z, newFluidAt(x, y - 1, z, fluid));
    }
    // Falling fluid spreads sideways too with 3 sources around it
    uint8_t sources = 0;
    for (int d = 0; d < 4; d ++) sources += fluidAt(x + fluid_dirs[d][0], y, z + fluid_dirs[d][1]) == fluid;
    if (sources >= 3) spreadFluidSideways(x, y, z, fluid, block, false);
    return;
  }

  // Over a drop (or the same fluid), only a source spreads sideways
  if (block != fluid && isReplaceableBlock(below)) return;
  uint8_t falling = block != fluid && fluidOf(fluidAt(x, y + 1, z)) == fluid;
  spreadFluidSideways(x, y, z, fluid, block, falling);

}

// FlowingFluid.tick
static void fluidTick (short x, uint8_t y, short z) {

  block_t block = fluidAt(x, y, z);
  block_t fluid = fluidOf(block);
  if (!fluid) return;
  if (fluid == B_lava && hardenLava(x, y, z, block)) {
    scheduleFluidsAround(x, y, z);
    return;
  }

  if (block != fluid) {
    block_t next = newFluidAt(x, y, z, fluid);
    if (next == B_air) {
      setFluidBlock(x, y, z, B_air);
      return;
    }
    if (next != block) {
      uint8_t delay = fluidDelay(fluid);
      // LavaFluid.getSpreadDelay: lava rising (not falling) is mostly slower
      if (fluid == B_lava && next != fluid && fluidLevel(next) < fluidLevel(block) &&
          fluidOf(fluidAt(x, y + 1, z)) != fluid && (fast_rand() & 3) != 0) delay *= 4;
      scheduleFluidTick(x, y, z, delay);
      if (!setFluidBlock(x, y, z, next)) return;
      block = next;
    }
  }

  spreadFluid(x, y, z, fluid, block);

}

void tickFluids (void) {

  // Nothing to do (the usual case)
  if (fluid_tick_count == 0) return;
  uint8_t any = false;
  for (int i = 0; i < fluid_tick_count && !any; i ++) any = fluid_tick_dims[i] == current_dimension;
  if (!any) return;

  int64_t start = get_program_time();
  for (int pass = 0; pass < 2; pass ++) {
    fluid_now ++;
    int64_t until = start + FLUID_BUDGET_US / 2 * (pass + 1);
    #ifdef FLUID_DEBUG
    fluid_work = 0;
    #endif
    // Ticks scheduled while these run go after them, at least 5 game ticks later
    int n = fluid_tick_count;
    for (int i = 0; i < n; i ++) {
      FluidTick tick = fluid_ticks[i];
      // Other dimensions' ticks wait for their own dimension's turn
      if (fluid_tick_dims[i] != current_dimension) continue;
      if (tick.x == FLUID_TICK_DONE || (int8_t)(uint8_t)(tick.due - fluid_now) > 0) continue;
      if (get_program_time() >= until) break;
      fluid_ticks[i].x = FLUID_TICK_DONE;
      fluidTick(tick.x, tick.y, tick.z);
    }
    // Drop the finished ticks (and stale bits). Ticks left over for lack
    // of time stay due, without wrapping around into the future.
    memset(fluid_queued, 0, sizeof(fluid_queued));
    int kept = 0;
    int mine = 0;
    for (int i = 0; i < fluid_tick_count; i ++) {
      FluidTick tick = fluid_ticks[i];
      uint8_t dim = fluid_tick_dims[i];
      if (tick.x == FLUID_TICK_DONE) continue;
      if (dim == current_dimension) {
        if ((int8_t)(uint8_t)(tick.due - fluid_now) < -64) tick.due = fluid_now;
        mine ++;
      }
      uint8_t h = fluidHash(tick.x, tick.y, tick.z);
      fluid_queued[h >> 5] |= 1u << (h & 31);
      fluid_tick_dims[kept] = dim;
      fluid_ticks[kept ++] = tick;
    }
    fluid_tick_count = kept;
    #ifdef FLUID_DEBUG
    static uint32_t max_count = 0, max_work = 0;
    if (n > max_count || fluid_work > max_work) {
      if (n > max_count) max_count = n;
      if (fluid_work > max_work) max_work = fluid_work;
      printf("[FLUID] most queued %u, most reads in a game tick %u\n", (unsigned)max_count, (unsigned)max_work);
    }
    #endif
    if (mine == 0) break;
  }
  #ifdef FLUID_DEBUG
  static int64_t max_us = 0;
  int64_t us = get_program_time() - start;
  if (us > max_us) { max_us = us; printf("[FLUID] longest server tick of fluid work %lld us\n", (long long)us); }
  #endif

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
  writeVarInt(player->client_fd, 10 + sizeItemWire(item));
  writeByte(player->client_fd, 0x5C);
  writeVarInt(player->client_fd, -1);

  // Describe slot data array entry
  writeByte(player->client_fd, 8);
  writeByte(player->client_fd, 7);
  // Send slot data
  writeByte(player->client_fd, 1);
  writeItemWire(player->client_fd, item);
  // Terminate entity metadata array
  writeByte(player->client_fd, 0xFF);

  // Send the Pickup Item packet targeting this entity
  sc_pickupItem(player->client_fd, -1, player->client_fd, 1);

  // Remove the item entity from the client right away
  sc_removeEntity(player->client_fd, -1);

}
#endif

// Each palette block's sound group, for place sounds other players hear:
// 0 stone, 1 wood, 2 gravel, 3 grass, 4 sand, 5 glass, 6 wool, 7 metal,
// 8 snow, 9 netherrack, 10 nether bricks, 11 none. Made from the block
// names in registries.h (regenerate it if the palette changes).
static const uint8_t block_sound_group[] = {
  11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 3, 2, 3, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 2,
  2, 2, 0, 1, 3, 0, 4, 0, 2, 2, 0, 0, 7, 0, 9, 1, 1, 1, 1, 3, 3, 0, 0, 0, 5, 0, 0, 0, 0, 0, 0, 7,
  6, 6, 11, 11, 11, 0, 11, 11, 0, 0, 9, 9, 1, 1, 6, 6, 0, 0, 1, 0, 3, 3, 3, 3, 3, 3, 3, 1, 6, 6, 1, 1,
  1, 1, 1, 0, 0, 0, 0, 0, 0, 1, 1, 1, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 7, 7, 0, 0,
  1, 0, 3, 0, 0, 0, 0, 1, 1, 0, 7, 1, 3, 2, 0, 1, 1, 1, 7, 0, 1, 0, 1, 1, 1, 0, 0, 0, 8, 5, 8, 3,
  3, 2, 3, 1, 1, 9, 0, 0, 0, 0, 0, 5, 3, 0, 0, 0, 1, 0, 3, 0, 0, 0, 0, 3, 3, 1, 7, 7, 5, 3, 3, 3,
  3, 3, 5, 0, 0, 0, 3, 3, 3, 3, 3, 3, 3, 3, 10, 10, 10, 3, 0, 0, 7, 0, 0, 0, 11, 0, 0, 1, 0, 7, 11, 11,
  0, 3, 3, 0, 3, 0, 7, 7, 7, 11, 1, 1, 0, 0, 0, 9, 7, 0, 0, 0, 0, 7, 0, 0, 11, 11, 7, 0, 0, 3, 3, 0,
  0, 0, 7, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 10, 10, 10, 10, 10, 10, 10,
  10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10,
  // 331 and up: wall torches, glass panes and iron bars (as their base blocks)
  0, 0, 0, 0, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
  // 364, 365: the halves of a double chest
  1, 1,
  // 366 on (Overworld structures): include/ow_struct_blocks.h
  BLOCK_SOUND_TAIL
  // Grown village crops (carrots_a7, potatoes_a7, beetroots_a3): crop sounds
  3, 3, 3,
};
_Static_assert(sizeof(block_sound_group) == B_COUNT, "block_sound_group needs one entry per block ID");
// block.*.place sound event IDs, by group
static const uint16_t place_sounds[11] = { 1447, 1688, 677, 672, 1253, 639, 1693, 881, 1422, 1047, 984 };

// Plays a sound for everyone in this dimension within earshot (vanilla:
// 16 blocks per unit of volume), except `except` (whose own client already
// played it), or NULL
static void soundNear (int sound, int category, double x, double y, double z, float volume, float pitch, PlayerData *except) {
  double range = 16.0 * (volume > 1.0f ? volume : 1.0f);
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    PlayerData *p = &player_data[i];
    if (p == except || !seesHere(i)) continue;
    double dx = p->x + 0.5 - x, dy = p->y - y, dz = p->z + 0.5 - z;
    if (dx * dx + dy * dy + dz * dz > range * range) continue;
    sc_sound(p->client_fd, sound, category, x, y, z, volume, pitch);
  }
}

// Another player broke a block: everyone else gets vanilla's level event
// 2001 (the block's break sound and particles)
static void blockBrokenEffects (PlayerData *breaker, short x, uint8_t y, short z, block_t block) {
  if (block == B_air || block_sound_group[block] == 11) return;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    PlayerData *p = &player_data[i];
    if (p == breaker || !seesHere(i)) continue;
    int dx = p->x - x, dz = p->z - z;
    if (dx * dx + dz * dz > 32 * 32) continue;
    sc_levelEvent(p->client_fd, 2001, x, y, z, block_palette[block]);
  }
}

// Vanilla's place sound (the block's sound type, volume (1+1)/2, pitch
// 0.8) for everyone but the player who placed it
static void blockPlacedSound (PlayerData *placer, short x, uint8_t y, short z, block_t block) {
  uint8_t g = block_sound_group[block];
  if (g >= 11) return;
  soundNear(place_sounds[g], 4, x + 0.5, y + 0.5, z + 0.5, 1.0f, 0.8f, placer);
}

// A mob's idle sound now and then (vanilla: about every 4-8 s on average)
void playMobAmbient (int i) {
  int sound = -1, category = 5;
  switch (mob_data[i].type) {
    case MOB_ZOMBIE: sound = 1701; break;
    case MOB_SKELETON: sound = 1322; break;
    case MOB_ENDERMAN: sound = 510; break;
    case MOB_BLAZE: sound = 162; break;
    case MOB_SPIDER: sound = 1424; break; // entity.spider.ambient (creepers make no idle sound)
    case MOB_PIGLIN: sound = 1144; break; // entity.piglin.ambient
    case MOB_ZOMBIFIED_PIGLIN: sound = 1713; break;
    case MOB_WITHER_SKELETON: sound = 1624; break;
    case MOB_COW: sound = 369; category = 6; break;
    case MOB_PIG: sound = 1138; category = 6; break;
    case MOB_SHEEP: sound = 1292; category = 6; break;
    case MOB_CHICKEN: sound = 307; category = 6; break;
    case MOB_VILLAGER: {
      // entity.villager.ambient, or .trade while trading; babies are higher
      sound = villagerIsTrading(i) ? 1540 : 1535; category = 6;
      uint32_t r = fast_rand();
      float base = (mobExtBytes(i, 0)[0] & 15) == 15 ? 1.5f : 1.0f;
      float pitch = (((r & 0xFF) - ((r >> 8) & 0xFF)) / 256.0f) * 0.2f + base;
      soundNear(sound, category, mob_data[i].x + 0.5, mob_data[i].y + 1.0, mob_data[i].z + 0.5, 1.0f, pitch, NULL);
      return;
    }
    default: return;
  }
  uint32_t r = fast_rand();
  // Babies sound higher (vanilla: pitch 1.5 instead of 1)
  float pitch = (((r & 0xFF) - ((r >> 8) & 0xFF)) / 256.0f) * 0.2f + (isBabyZombie(i) ? 1.5f : 1.0f);
  soundNear(sound, category, mob_data[i].x + 0.5, mob_data[i].y + 1.0, mob_data[i].z + 0.5, 1.0f, pitch, NULL);
}

#ifdef ALLOW_CHESTS
// Puts everything in the chest at x, y, z in the player's inventory
static void giveChestContents (PlayerData *player, short x, uint8_t y, short z) {
  uint8_t *storage_ptr = getChestStorage(x, y, z);
  // A natural chest nobody opened yet: its loot (storing it first, then
  // breaking it frees the entries again)
  if (storage_ptr == NULL) storage_ptr = openNaturalChest(x, y, z);
  if (storage_ptr == NULL) return;
  for (int i = 0; i < 27; i ++) {
    uint16_t item;
    uint8_t *slot = chestSlot(storage_ptr, i);
    memcpy(&item, slot, 2);
    givePlayerItem(player, item, slot[2]);
  }
}

void dropChestContents (short x, uint8_t y, short z) {
  uint8_t *storage_ptr = getChestStorage(x, y, z);
  if (storage_ptr == NULL) storage_ptr = openNaturalChest(x, y, z);
  if (storage_ptr == NULL) return;
  for (int i = 0; i < 27; i ++) {
    uint16_t item;
    uint8_t *slot = chestSlot(storage_ptr, i);
    memcpy(&item, slot, 2);
    dropItemFromBlock(x, y, z, item, slot[2]);
  }
}
#endif

// Doors and beds of every kind the palette has (ow_struct_blocks.h, from
// the block report), sorted by block for a binary search
typedef struct { block_t b, toggled, other; uint8_t flags; } DoorInfo;  // flags: 1 upper, 2 iron
static const DoorInfo door_table[OW_DOOR_COUNT] = OW_DOOR_TABLE;
typedef struct { block_t b, other; int8_t dx, dz; uint8_t head; uint16_t item; } BedInfo;
static const BedInfo bed_table[OW_BED_COUNT] = OW_BED_TABLE;
typedef struct { uint16_t item; block_t foot, head; } BedPlace;
typedef struct { uint16_t item; block_t lower[4], upper[4]; } DoorPlace;
static const DoorPlace door_place[] = OW_DOOR_PLACE_TABLE;
static const BedPlace bed_place[] = OW_BED_PLACE_TABLE;

static const DoorInfo *doorInfo (block_t b) {
  int a = 0, z = OW_DOOR_COUNT - 1;
  while (a <= z) {
    int m = (a + z) >> 1;
    if (door_table[m].b == b) return &door_table[m];
    if (door_table[m].b < b) a = m + 1; else z = m - 1;
  }
  return NULL;
}

const BedInfo *bedInfo (block_t b);
const BedInfo *bedInfo (block_t b) {
  int a = 0, z = OW_BED_COUNT - 1;
  while (a <= z) {
    int m = (a + z) >> 1;
    if (bed_table[m].b == b) return &bed_table[m];
    if (bed_table[m].b < b) a = m + 1; else z = m - 1;
  }
  return NULL;
}

uint8_t isBedBlock (block_t b) { return bedInfo(b) != NULL; }
static uint8_t isDoorBlock (block_t b) { return doorInfo(b) != NULL; }

static uint8_t isFurnaceBlock (block_t b) {
  switch (b) { OW_FURNACE_CASES return 1; default: return 0; }
}

static uint8_t isStoneButton (block_t b) {
  if (b == B_stone_button) return 1;
  switch (b) { OW_STONE_BUTTON_CASES return 1; default: return 0; }
}

uint8_t pairedHalfOf (block_t b, int *dx, int *dy, int *dz, uint8_t *dropless) {
  *dx = *dy = *dz = 0; *dropless = 0;
  const DoorInfo *d = doorInfo(b);
  if (d) { *dy = (d->flags & 1) ? -1 : 1; *dropless = d->flags & 1; return 1; }
  const BedInfo *e = bedInfo(b);
  if (e) { *dx = e->dx; *dz = e->dz; *dropless = e->head; return 1; }
  return 0;
}

// A broken door or bed takes its other half with it (without a second
// drop)
void breakOtherHalf (short x, uint8_t y, short z, block_t block) {
  const DoorInfo *d = doorInfo(block);
  if (d) {
    int oy = (d->flags & 1) ? y - 1 : y + 1;
    if (oy >= 0 && oy <= 255 && getBlockAt(x, oy, z) == d->other) makeBlockChange(x, oy, z, 0);
    return;
  }
  const BedInfo *e = bedInfo(block);
  if (e && getBlockAt(x + e->dx, y, z + e->dz) == e->other) makeBlockChange(x + e->dx, y, z + e->dz, 0);
}

// A chest was placed or broken at x, y, z: the chests in its row pair up
// again (sc_blockUpdate works out how each one looks)
void refreshChestRow (short x, uint8_t y, short z) {
  for (int dir = -1; dir <= 1; dir += 2) {
    for (int k = 1; k <= 16; k ++) {
      short cx = x + dir * k;
      if (getBlockAt(cx, y, z) != B_chest) break;
      for (int i = 0; i < MAX_PLAYERS; i ++) {
        if (getsBlockUpdates(&player_data[i])) sc_blockUpdate(player_data[i].client_fd, cx, y, z, B_chest);
      }
    }
  }
}

// A block at x, y, z was broken by a player: wall torches hanging on its
// sides drop (like the blocks standing on it, see below), and glass panes
// and iron bars next to it come loose from it
static void breakAttachedBlocks (PlayerData *player, short x, uint8_t y, short z) {
  // The torch north of the block points north, and so on
  static const block_t hanging[4] = { B_wall_torch, B_wall_torch_east, B_wall_torch_south, B_wall_torch_west };
  static const int8_t dirs[4][2] = { { 0, -1 }, { 1, 0 }, { 0, 1 }, { -1, 0 } };
  for (int d = 0; d < 4; d ++) {
    short nx = x + dirs[d][0], nz = z + dirs[d][1];
    block_t torch = getBlockAt(nx, y, nz);
    if (torch != hanging[d] || makeBlockChange(nx, y, nz, B_air)) continue;
    uint16_t item = getMiningResult(0, torch);
    if (item && !dropItemFromBlock(nx, y, nz, item, 1)) givePlayerItem(player, item, 1);
  }
  updatePanesAround(x, y, z);
  refreshChestRow(x, y, z);
}

void handlePlayerAction (PlayerData *player, int action, short x, short y, short z) {

  // Q drops one of the held item, Ctrl+Q the whole stack
  if (action == 3 || action == 4) {
    uint8_t slot = player->hotbar;
    uint8_t have = player->inventory_count[slot];
    uint8_t n = action == 3 ? have : (have ? 1 : 0);
    if (n) {
      dropItemFromPlayer(player, player->inventory_items[slot], n);
      player->inventory_count[slot] -= n;
      if (player->inventory_count[slot] == 0) player->inventory_items[slot] = 0;
      broadcastEquipment(player);
    }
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
    // Releasing a drawn bow fires it (throwables.c)
    releaseBow(player);
    // Others see the hands come down
    if (player->flags & 0x10) broadcastUsingItem(player, 0);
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
    // Swapping hands stops eating too (vanilla stopUsingItem)
    if (player->flags & 0x10) broadcastUsingItem(player, 0);
    player->flags &= ~0x10;
    player->flagval_16 = 0;
    sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, player->hotbar), player->inventory_count[player->hotbar], player->inventory_items[player->hotbar]);
    sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, 40), player->inventory_count[40], player->inventory_items[40]);
    broadcastEquipment(player);
    return;
  }

  // Ignore further actions not pertaining to mining blocks
  if (action != 0 && action != 2) return;

  // Block changes only store Y 0-255: there's nothing to mine outside that
  // (the acknowledged sequence undoes what the client predicted)
  if (y < 0 || y > 255) return;

  // In creative, only the "start mining" action is sent
  // No additional verification is performed, the block is simply removed
  if (action == 0 && GAMEMODE == 1) {
    block_t broken = getBlockAt(x, y, z);
    #ifdef ALLOW_CHESTS
    if (broken == B_chest) giveChestContents(player, x, y, z);
    #endif
    makeBlockChange(x, y, z, 0);
    portalBlockBroken(x, y, z, broken);
    breakOtherHalf(x, y, z, broken);
    breakAttachedBlocks(player, x, y, z);
    return;
  }

  block_t block = getBlockAt(x, y, z);

  // If this is a "start mining" packet, the block must be instamine
  if (action == 0 && !isInstantlyMined(player, block)) return;

  #ifdef ALLOW_CHESTS
  // A broken chest gives its items to the breaker (vanilla drops them),
  // before makeBlockChange frees them and closes it for everyone
  if (block == B_chest) giveChestContents(player, x, y, z);
  #endif

  // Don't continue if the block change failed
  if (makeBlockChange(x, y, z, 0)) return;
  blockBrokenEffects(player, x, y, z, block);
  // Gold blocks, gold ores and chests are guarded by piglins (mobs.c)
  if (isPiglinGuarded(block)) angerPiglinsNear(player->x, player->y, player->z, player, false);
  // A portal goes out when its frame breaks (portal.c)
  portalBlockBroken(x, y, z, block);
  breakOtherHalf(x, y, z, block);

  uint16_t held_item = player->inventory_items[player->hotbar];
  uint16_t item = getMiningResult(held_item, block);
  bumpToolDurability(player);
  addExhaustion(player, 5); // vanilla: 0.005 per block mined

  if (item) {
    // Vanilla: the block drops its item where it was; walking over it
    // picks it up. If every drop slot is in use, straight to the inventory.
    uint8_t count = getMiningCount(item, block);
    if (!dropItemFromBlock(x, y, z, item, count)) givePlayerItem(player, item, count);
  }
  if (block == B_ice) meltBrokenIce(x, y, z);
  breakAttachedBlocks(player, x, y, z);

  // Update nearby fluids
  block_t block_above = getBlockAt(x, y + 1, z);
  #ifdef DO_FLUID_FLOW
    updateFluidsAround(x, y, z);
  #endif

  // Check if any blocks above this should break, and if so,
  // iterate upward over all blocks in the column and break them
  uint8_t y_offset = 1;
  while (isColumnBlock(block_above)) {
    // Sand and gravel fall instead (with whatever stands on them)
    if (isFallingBlock(block_above)) {
      checkFalling(x, y + y_offset, z);
      break;
    }
    // Destroy the next block
    makeBlockChange(x, y + y_offset, z, 0);
    // Check for item drops *without a tool*
    uint16_t item = getMiningResult(0, block_above);
    if (item) {
      uint8_t count = getMiningCount(item, block_above);
      if (!dropItemFromBlock(x, y + y_offset, z, item, count)) givePlayerItem(player, item, count);
    }
    // Select the next block in the column
    y_offset ++;
    block_above = getBlockAt(x, y + y_offset, z);
  }
}

// Blocks that a placed block takes the place of (vanilla's #replaceable
// tag): placing one against them puts it there instead of next to them
static uint8_t isReplacedByPlacing (block_t block) {
  return (
    isReplaceableBlock(block) ||
    block == B_fern ||
    block == B_dead_bush ||
    block == B_bush ||
    block == B_short_dry_grass ||
    block == B_tall_dry_grass ||
    block == B_seagrass ||
    block == B_vine ||
    block == B_glow_lichen ||
    block == B_light ||
    block == B_nether_sprouts ||
    block == B_crimson_roots ||
    block == B_warped_roots
  );
}

// Uses the item in a hand (0 main, 1 off hand) on the block at x, y, z,
// clicked on `face`, or on nothing (face 255)

/* -------------------------------------------------------------- sleeping */

// Who is in bed (vanilla: everyone online asleep for 100 ticks makes it
// morning). Kept apart from PlayerData's flags, which are all in use.
static uint8_t sleeping[MAX_PLAYERS];
static uint8_t sleep_ticks; // server ticks everyone has been asleep

// Tells everyone (the sleeper too) a player's pose: lying in the bed at
// bx, by, bz, or standing again
static void sendSleepState (PlayerData *player, uint8_t asleep, short bx, uint8_t by, short bz) {
  int id = player->client_fd;
  uint8_t pose = asleep ? 2 : ((player->flags & 0x04) ? 5 : 0); // SLEEPING / CROUCHING / STANDING
  uint64_t pos = (((uint64_t)bx & 0x3FFFFFF) << 38) | (((uint64_t)bz & 0x3FFFFFF) << 12) | ((uint64_t)by & 0xFFF);
  int len = 1 + sizeVarInt(id) + 3 + 3 + (asleep ? 8 : 0) + 1;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    int fd = player_data[i].client_fd;
    if (!seesDimension(i, player_dimension[player - player_data])) continue;
    writeVarInt(fd, len);
    writeByte(fd, 0x5C);   // Set Entity Data
    writeVarInt(fd, id);
    writeByte(fd, 6); writeByte(fd, 21); writeByte(fd, pose);   // Pose
    writeByte(fd, 14); writeByte(fd, 11); writeByte(fd, asleep); // Sleeping position (optional)
    if (asleep) writeUint64(fd, pos);
    writeByte(fd, 0xFF);
    // Others see the "leave bed" animation when they get up
    if (!asleep && fd != id) sc_entityAnimation(fd, id, 2);
  }
}

static void wakePlayer (PlayerData *player) {
  int i = player - player_data;
  if (!sleeping[i]) return;
  sleeping[i] = 0;
  sendSleepState(player, 0, 0, 0, 0);
}

uint8_t isPlayerSleeping (PlayerData *player) {
  return sleeping[player - player_data];
}

void leaveBed (PlayerData *player) {
  wakePlayer(player);
}

// Right-clicking a bed (either half) in the Overworld: vanilla's rules for
// lying down. Elsewhere it's left to the bed explosion code, if any.
static void useBed (PlayerData *player, short x, uint8_t y, short z, block_t block) {
  if (current_dimension != DIM_overworld) return;
  // The foot and the head (beds face any way: village beds, and the
  // bed table in ow_struct_blocks.h)
  const BedInfo *e = bedInfo(block);
  if (!e) return;
  short fx = e->head ? x + e->dx : x, fz = e->head ? z + e->dz : z;
  short hx = e->head ? x : x + e->dx, hz = e->head ? z : z + e->dz;
  block_t head = e->head ? block : e->other;
  // Too far (vanilla: within 3 blocks sideways, 2 up/down of either half)
  if (abs(player->y - y) > 2 || ((abs(player->x - fx) > 3 || abs(player->z - fz) > 3) &&
      (abs(player->x - hx) > 3 || abs(player->z - hz) > 3))) {
    sc_systemChatOverlay(player->client_fd, "You may not rest now; the bed is too far away");
    return;
  }
  // Vanilla sets the respawn point before checking the time (the bed's
  // head, if it has one)
  if (getBlockAt(hx, y, hz) == head) setBedSpawn(player, hx, y, hz);
  // Vanilla: night is 12542 to 23459 (no thunderstorms here)
  if (world_time < 12542 || world_time > 23459) {
    sc_systemChatOverlay(player->client_fd, "You can sleep only at night or during thunderstorms");
    return;
  }
  // Monsters within 8 blocks sideways, 5 up or down
  for (int j = 0; j < MAX_MOBS; j ++) {
    if (mob_data[j].type == 0 || !(mob_data[j].data & 31) || isPassiveMob(mob_data[j].type)) continue;
    if (mob_data[j].type == MOB_IRON_GOLEM || mob_data[j].type == MOB_VILLAGER || mob_dimension[j] != current_dimension) continue;
    if (abs(mob_data[j].x - hx) <= 8 && abs(mob_data[j].z - hz) <= 8 && abs((int)mob_data[j].y - y) <= 5) {
      sc_systemChatOverlay(player->client_fd, "You may not rest now; there are monsters nearby");
      return;
    }
  }
  int i = player - player_data;
  sleeping[i] = 1;
  sleep_ticks = 0;
  // Lie in the head half, like vanilla
  player->grounded_y = y;
  sc_synchronizePlayerPosition(player->client_fd, hx + 0.5, y + 0.5625, hz + 0.5, player->yaw * 180.0f / 127.0f, 0);
  sendSleepState(player, 1, hx, y, hz);
  grantAdvancement(player, ADV_ADVENTURE_SLEEP_IN_BED);
}

// Once per server tick: everyone online in the Overworld asleep for 100
// vanilla ticks (5 s) makes it morning and wakes them all (vanilla: the
// players in other dimensions don't count)
static void tickSleep (void) {
  int asleep = 0, awake = 0;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (!isInPlayState(player_data[i].client_fd)) { sleeping[i] = 0; continue; }
    if (player_dimension[i] != DIM_overworld) { sleeping[i] = 0; continue; }
    if (sleeping[i]) asleep ++; else awake ++;
  }
  if (!asleep || awake) { sleep_ticks = 0; return; }
  if (++ sleep_ticks < (uint8_t)(5 * TICKS_PER_SECOND)) return;
  sleep_ticks = 0;
  world_time = 0;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (!isInPlayState(player_data[i].client_fd)) continue;
    sc_updateTime(player_data[i].client_fd, world_time);
    wakePlayer(&player_data[i]);
  }
}

void handlePlayerUseItem (PlayerData *player, uint8_t hand, short x, short y, short z, uint8_t face) {

  // The hand's slot: the selected hotbar slot, or the off hand
  uint8_t slot = hand ? 40 : player->hotbar;
  // Get targeted block (if coordinates are provided). Nothing is stored
  // outside Y 0-255: air.
  block_t target = (face == 255 || y < 0 || y > 255) ? B_air : getBlockAt(x, y, z);
  // Get held item properties
  uint8_t count = player->inventory_count[slot];
  uint16_t item = player->inventory_items[slot];

  // Check interaction with containers, unless sneaking with something in
  // either hand (vanilla)
  uint8_t sneak_use = (player->flags & 0x04) && (player->inventory_count[player->hotbar] || player->inventory_count[40]);
  if (!sneak_use && face != 255) {
    // Doors open and shut, both halves (main hand only, like vanilla's
    // interaction order)
    const DoorInfo *door = doorInfo(target);
    if (door && !(door->flags & 2)) {
      // Wooden doors open and shut by hand (iron ones need redstone)
      if (hand != 0) return;
      short lower_y = (door->flags & 1) ? y - 1 : y;
      block_t lower = (door->flags & 1) ? door->other : target, upper = (door->flags & 1) ? target : door->other;
      const DoorInfo *dl = doorInfo(lower), *du = doorInfo(upper);
      if (dl && lower_y >= 0 && getBlockAt(x, lower_y, z) == lower) makeBlockChange(x, lower_y, z, dl->toggled);
      if (du && lower_y < 255 && getBlockAt(x, lower_y + 1, z) == upper) makeBlockChange(x, lower_y + 1, z, du->toggled);
      // block.wooden_door.open / close for the others (the player's own
      // client plays it), vanilla volume 1, pitch 0.9-1.0
      soundNear((door->flags & 4) ? 1677 : 1678, 4, x + 0.5, lower_y + 0.5, z + 0.5, 1.0f, (fast_rand() & 0xFF) / 2560.0f + 0.9f, player);
      return;
    }
    // A stone button opens the iron doors next to the block it's on
    // (vanilla powers that block for a second; here the doors stay open
    // until pressed again)
    if (hand == 0 && isStoneButton(target)) {
      for (int dx = -2; dx <= 2; dx ++) for (int dz = -2; dz <= 2; dz ++) for (int dy = -1; dy <= 0; dy ++) {
        int ny = y + dy;
        if (ny < 0 || ny > 254) continue;
        block_t b = getBlockAt(x + dx, ny, z + dz);
        const DoorInfo *d = doorInfo(b);
        if (!d || (d->flags & 3) != 2) continue;
        const DoorInfo *du = doorInfo(d->other);
        makeBlockChange(x + dx, ny, z + dz, d->toggled);
        if (du && getBlockAt(x + dx, ny + 1, z + dz) == d->other) makeBlockChange(x + dx, ny + 1, z + dz, du->toggled);
        // block.iron_door.open / close, for everyone (redstone opens it,
        // not the player)
        soundNear((d->flags & 4) ? 801 : 802, 4, x + dx + 0.5, ny + 0.5, z + dz + 0.5, 1.0f, (fast_rand() & 0xFF) / 2560.0f + 0.9f, NULL);
      }
      return;
    }
    // Beds: lie down at night (main hand)
    if (hand == 0 && isBedBlock(target) && current_dimension == DIM_overworld) {
      useBed(player, x, (uint8_t)y, z, target);
      return;
    }
    // Nobody sleeps outside the Overworld: the bed blows up (vanilla
    // BedBlock, power 5 at the head's centre, with fires), both halves gone.
    if (hand == 0 && current_dimension != DIM_overworld && isBedBlock(target)) {
      const BedInfo *e = bedInfo(target);
      short hx = e->head ? x : x + e->dx, hz = e->head ? z : z + e->dz;
      // A foot without its head does nothing
      block_t head = e->head ? target : e->other;
      if (getBlockAt(hx, y, hz) != head) return;
      const BedInfo *h = bedInfo(head);
      makeBlockChange(hx, y, hz, B_air);
      if (getBlockAt(hx + h->dx, y, hz + h->dz) == h->other) makeBlockChange(hx + h->dx, y, hz + h->dz, B_air);
      explode(hx + 0.5, y + 0.5, hz + 0.5, BED_EXPLOSION_POWER, EXPLODE_BREAK | EXPLODE_DECAY | EXPLODE_FIRE,
        D_bad_respawn_point, -1, NULL);
      return;
    }
    // A fire charge lights TNT, like flint and steel (portal.c)
    if (hand == 0 && target == B_tnt && item == I_fire_charge && count) {
      if (primeTnt(x, y, z, TNT_FUSE_TICKS, player)) {
        if (-- count == 0) item = 0;
        player->inventory_items[slot] = item;
        player->inventory_count[slot] = count;
        sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), count, item);
      }
      return;
    }
    // Crafting tables, furnaces and chests open with the main hand only
    if (hand == 0 && target == B_crafting_table) {
      sc_openScreen(player->client_fd, 12, "Crafting", 8);
      return;
    } else if (hand == 0 && (target == B_furnace || isFurnaceBlock(target))) {
      // A furnace that smelts over time, like vanilla (src/vanilla.c):
      // furnaces, and the smokers and blast furnaces of villages, whose
      // first open finds their loot; with every furnace slot in use, one
      // that smelts at once
      if (!furnaceOpen(player, x, y, z)) sc_openScreen(player->client_fd, 14, "Furnace", 7);
      return;
    } else if (target == B_composter) {
      // Check if the player is holding anything
      if (count == 0) return;
      // Check if the item is a valid compost item
      uint32_t compost_chance = isCompostItem(item);
      if (compost_chance != 0) {
        // Take away composted item
        if ((count -= 1) == 0) item = 0;
        player->inventory_items[slot] = item;
        player->inventory_count[slot] = count;
        sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), count, item);
        // Test compost chance and give bone meal on success
        if (fast_rand() < compost_chance) {
          givePlayerItem(player, I_bone_meal, 1);
        }
        return;
      }
    }
    #ifdef ALLOW_CHESTS
    else if (hand == 0 && target == B_chest) {
      // Get a pointer to the entry following this chest in block_changes
      uint8_t *storage_ptr = getChestStorage(x, y, z);
      if (storage_ptr == NULL) storage_ptr = openNaturalChest(x, y, z);
      if (storage_ptr == NULL) return;
      // Whatever is still in the crafting grid would be overwritten below
      returnCraftingItems(player);
      // Terrible memory hack!!
      // Copy the pointer into the player's crafting table item array.
      // This allows us to save some memory by repurposing a feature that
      // is mutually exclusive with chests, though it is otherwise a
      // terrible idea for obvious reasons.
      memcpy(player->craft_items, &storage_ptr, sizeof(storage_ptr));
      // Flag craft_items as locked due to holding a pointer
      player->flags |= 0x80;
      chestLidEvent(storage_ptr, true);
      // Piglins that see it get angry (vanilla ChestBlock)
      angerPiglinsNear(player->x, player->y, player->z, player, true);
      // Show the player the chest UI
      sc_openScreen(player->client_fd, 2, "Chest", 5);
      // Load the slots of the chest from the block_changes array.
      // This is a similarly dubious memcpy hack, but at least we're not
      // mixing data types? Kind of?
      for (int i = 0; i < 27; i ++) {
        uint16_t item;
        uint8_t count;
        memcpy(&item, chestSlot(storage_ptr, i), 2);
        memcpy(&count, chestSlot(storage_ptr, i) + 2, 1);
        sc_setContainerSlot(player->client_fd, 2, i, count, item);
      }
      return;
    }
    #endif
  }

  // If the hand doesn't hold any items, exit
  if (count == 0) return;
  if (item == I_ender_eye) { useEnderEye(player, hand, x, y, z, face); return; }

  // Flint and steel lights fires and portals (portal.c). It wears out the
  // selected hotbar slot, so only from the main hand.
  if (item == I_flint_and_steel) {
    if (face != 255 && hand == 0) useFlintAndSteel(player, x, y, z, face);
    return;
  }

  uint16_t saturation;

  // Check special item handling
  if (item == I_bone_meal) {
    block_t target_below = getBlockAt(x, y - 1, z);
    if (target == B_oak_sapling) {
      // Consume the bone meal (yes, even before checks)
      // Wasting bone meal on misplanted saplings is vanilla behavior
      if ((count -= 1) == 0) item = 0;
      player->inventory_items[slot] = item;
      player->inventory_count[slot] = count;
      sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), count, item);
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
  } else if (isDrinkable(item) || (getFoodValue(item, &saturation) != 0 && (player->hunger < 20 || canAlwaysEat(item)))) {
    // Potions are drunk like food is eaten (vanilla: 32 ticks, either)
    // Reset eating timer and set eating flag. The server tick eats the
    // food after 1.6 s, from this hand (handlePlayerEating).
    player->flagval_16 = 0;
    player->flags |= 0x10;
    if (hand) combat.flags[player - player_data] |= COMBAT_EAT_OFFHAND;
    else combat.flags[player - player_data] &= ~COMBAT_EAT_OFFHAND;
    // Others see the food raised to the mouth
    broadcastUsingItem(player, hand ? 0x03 : 0x01);
  } else if (getItemDefensePoints(item) != 0) {
    // For some reason, this action is sent twice when looking at a block
    // Ignore the variant that has coordinates
    if (face != 255) return;
    // Swap with the piece worn in its slot, like vanilla's Equippable:
    // nothing happens if the same item is worn already
    uint8_t armor_slot = getArmorItemSlot(item);
    uint16_t worn = player->inventory_items[armor_slot];
    uint8_t worn_count = worn ? player->inventory_count[armor_slot] : 0;
    if (worn == item) return;
    player->inventory_items[armor_slot] = item;
    player->inventory_count[armor_slot] = 1;
    if (count > 1) {
      // One from a stack (armor stacked before it was limited to 1): the
      // piece taken off goes in the inventory
      player->inventory_count[slot] = count - 1;
      givePlayerItem(player, worn, worn_count);
    } else {
      player->inventory_items[slot] = worn;
      player->inventory_count[slot] = worn_count;
    }
    // Update client inventory (window 0: clients since 1.21.2 ignore -2)
    sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, armor_slot), 1, item);
    sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), player->inventory_count[slot], player->inventory_items[slot]);
    broadcastEquipment(player);
    return;
  }

  // Don't proceed with block placement if no coordinates were provided
  if (face == 255) return;

  // If the selected item doesn't correspond to a block, exit. (Glass
  // panes have one block state per set of joined sides, worked out below.)
  block_t block = item == I_glass_pane ? B_glass_pane_m0 : I_to_B(item);
  if (block == 0) return;

  // Placed against a replaceable block (snow layer, short grass, fire...)
  // that isn't the same block, it takes that block's place; otherwise it
  // goes next to the clicked face (vanilla's BlockPlaceContext)
  if (!isReplacedByPlacing(target) || target == block) {
    switch (face) {
      case 0: y -= 1; break;
      case 1: y += 1; break;
      case 2: z -= 1; break;
      case 3: z += 1; break;
      case 4: x -= 1; break;
      case 5: x += 1; break;
      default: break;
    }
  }

  // A torch placed on the side of a block hangs on it, pointing away from
  // it, if that side is solid (vanilla's wall torch); otherwise it stands
  if (block == B_torch && face >= 2 && face <= 5) {
    static const block_t wall_torches[4] = { B_wall_torch, B_wall_torch_south, B_wall_torch_west, B_wall_torch_east };
    int sx = x + (face == 4) - (face == 5), sz = z + (face == 2) - (face == 3);
    if (y >= 0 && y <= 255 && isSturdyBlock(getBlockAt(sx, y, sz))) block = wall_torches[face - 2];
  }
  // Glass panes and iron bars join what's around them
  if (paneKind(block) && y >= 0 && y <= 255) block = paneWithMask(block, paneMaskAt(x, y, z));

  // Doors take two blocks, facing the way the player looks (north-south
  // and east-west doors look the same from either side)
  block_t door_upper = 0;
  for (unsigned k = 0; k < sizeof(door_place) / sizeof(door_place[0]); k ++) {
    if (door_place[k].item != item) continue;
    // The way the player looks: yaw 0 south, 64 west, 128 north, 192 east
    static const uint8_t facing_of[4] = { 2, 3, 0, 1 };
    int f = facing_of[(((uint8_t)(player->yaw * 128 / 127) + 32) >> 6) & 3];
    block = door_place[k].lower[f];
    door_upper = door_place[k].upper[f];
  }

  // Beds take two blocks: the head goes north of the foot (the palette's
  // beds all face north)
  short bed_head_z = z - 1;
  block_t bed_head = 0;
  for (unsigned k = 0; k < sizeof(bed_place) / sizeof(bed_place[0]); k ++) if (bed_place[k].foot == block) bed_head = bed_place[k].head;

  // Check if the block's placement conditions are met. Block changes only
  // store Y 0-255 (the Overworld client builds up to 319): elsewhere,
  // acknowledging the sequence undoes what the client predicted.
  block_t replaced = (y >= 0 && y <= 255) ? getBlockAt(x, y, z) : B_air;
  if (
    y >= 0 && y <= 255 &&
    (!door_upper || (y < 255 && isReplacedByPlacing(getBlockAt(x, y + 1, z)))) &&
    (!bed_head || (isReplacedByPlacing(getBlockAt(x, y, bed_head_z)) &&
      !(x == player->x && (y == player->y || y == player->y + 1) && bed_head_z == player->z))) &&
    !( // Is player in the way?
      !isPassableBlock(block) &&
      x == player->x &&
      (y == player->y || y == player->y + 1) &&
      z == player->z
    ) &&
    isReplacedByPlacing(replaced) && replaced != block &&
    (!isColumnBlock(block) || isFallingBlock(block) || getBlockAt(x, y - 1, z) != B_air) &&
    // Apply server-side block change
    !makeBlockChange(x, y, z, block)
  ) {
    if (door_upper) makeBlockChange(x, y + 1, z, door_upper);
    if (bed_head) makeBlockChange(x, y, bed_head_z, bed_head);
    updatePanesAround(x, y, z);
    if (block == B_chest) refreshChestRow(x, y, z);
    blockPlacedSound(player, x, y, z, block);
    // Decrease item amount in the hand's slot
    count -= 1;
    // Clear item id in slot if amount is zero
    if (count == 0) item = 0;
    player->inventory_items[slot] = item;
    player->inventory_count[slot] = count;
    // Calculate fluid flow
    #ifdef DO_FLUID_FLOW
      updateFluidsAround(x, y, z);
    #endif
    // Sand and gravel placed over nothing fall
    checkFalling(x, y, z);
  }

  // Sync the hand's slot to the player
  sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), count, item);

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
  // 0x01 - valid, 0x02 - yaw changed since last sent,
  // 0x04 - moved since the last full position sync
  uint8_t flags[MAX_MOBS];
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

uint8_t seesDimension (int i, uint8_t dim) {
  return player_dimension[i] == dim && isInPlayState(player_data[i].client_fd);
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

// The direction players see mob i face
uint8_t getMobRenderYaw (int i) {
  if (!(mob_render.flags[i] & 0x01)) resetMobRender(i);
  return mob_render.yaw[i];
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
    if (!seesDimension(j, mob_dimension[i])) continue;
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

// A coordinate as clients hold it for relative moves: 1/4096 block,
// rounded like vanilla's VecDeltaCodec (Math.round)
int32_t packetCoord (double v) {
  return (int32_t)floor(v * 4096.0 + 0.5);
}

// How often a moving mob's exact position is sent again, in ticks (3 s,
// vanilla's 60 game ticks). Moves are counted from the rounded position
// clients hold, so rounding never adds up; this only puts every client
// back on the exact spot whatever else went wrong.
#define MOB_SYNC_TICKS 30

// Moves the rendered position of each mob in current_dimension toward its
// block and sends the moves to the players there. Called at the end of
// every server tick, for each loaded dimension. Like vanilla, a
// mob that moved gets a relative move (Update Entity Position, ~14 bytes)
// and a full Entity Position Sync (~64 bytes) only every MOB_SYNC_TICKS,
// after a jump of more than 8 blocks or after the link was backed up;
// one that didn't move or turn gets nothing.
static void broadcastMobMovement () {

  // What to send for each mob: 0x01 - position, 0x02 - rotation (body and
  // head), 0x04 - full position sync instead of a relative move
  uint8_t send[MAX_MOBS];
  int16_t delta[MAX_MOBS][3];
  uint8_t sending = false;
  // Updates held back while the VM link was backed up (see mux.c): moves
  // owed become a full sync, turns are sent as they are
  static uint8_t owed[MAX_MOBS];
  // Spreads the mobs' full syncs over MOB_SYNC_TICKS ticks
  // (one per dimension: each loaded dimension calls this every tick)
  static uint8_t sync_clocks[DIMENSION_COUNT];
  uint8_t sync_clock = sync_clocks[current_dimension];
  if (++ sync_clock >= MOB_SYNC_TICKS) sync_clock = 0;
  sync_clocks[current_dimension] = sync_clock;

  for (int i = 0; i < MAX_MOBS; i ++) {
    send[i] = 0;
    // Mobs in other dimensions are someone else's (keep what they're owed)
    if (mob_dimension[i] != current_dimension) continue;
    // Skip free slots and dying mobs (their Y coordinate is a timer)
    if (mob_data[i].type == 0 || (mob_data[i].data & 31) == 0) { owed[i] = 0; continue; }
    if (!(mob_render.flags[i] & 0x01)) resetMobRender(i);

    float x = mob_render.x[i], y = mob_render.y[i], z = mob_render.z[i];
    float tx = mob_data[i].x + 0.5f, ty = mob_data[i].y, tz = mob_data[i].z + 0.5f;

    // A fall (target below) doesn't count toward the jump, it glides down
    float rise = ty > y ? ty - y : 0.0f;
    if ((tx - x) * (tx - x) + rise * rise + (tz - z) * (tz - z) > 16.0f) {
      // More than 4 blocks off, jump straight there
      x = tx; y = ty; z = tz;
    } else {
      // Glide by up to one step per axis, at the mob's speed: walking,
      // running (panicking passive mobs, angry endermen) or flying.
      // Falling mobs drop 1.5 blocks a tick (blazes float down).
      float step = mobGlideStep(i);
      x = approach(x, tx, step);
      y = approach(y, ty, ty < y && mob_data[i].type != MOB_BLAZE ? 1.5f : step);
      z = approach(z, tz, step);
    }

    if (x != mob_render.x[i] || y != mob_render.y[i] || z != mob_render.z[i]) {
      // Clients hold the last position sent rounded to 1/4096 block: the
      // move is from there
      int32_t d[3] = {
        packetCoord(x) - packetCoord(mob_render.x[i]),
        packetCoord(y) - packetCoord(mob_render.y[i]),
        packetCoord(z) - packetCoord(mob_render.z[i])
      };
      mob_render.flags[i] |= 0x04;
      if (d[0] || d[1] || d[2]) send[i] |= 0x01;
      for (int k = 0; k < 3; k ++) {
        if (d[k] > 32767 || d[k] < -32768) send[i] |= 0x04;
        else delta[i][k] = d[k];
      }
    }
    if (mob_render.flags[i] & 0x02) send[i] |= 0x02;
    if ((mob_render.flags[i] & 0x04) && sync_clock == i % MOB_SYNC_TICKS) send[i] |= 0x04;
    send[i] |= owed[i];
    if (send[i]) sending = true;

    mob_render.x[i] = x;
    mob_render.y[i] = y;
    mob_render.z[i] = z;
    mob_render.flags[i] &= ~0x02;
  }

  if (!sending) return;
  // Optional while the link is backed up: what's held back goes out with
  // the next batch, the moves as a full sync
  if (muxCongested()) {
    for (int i = 0; i < MAX_MOBS; i ++) if (mob_dimension[i] == current_dimension) owed[i] = ((send[i] & 0x05) ? 0x04 : 0) | (send[i] & 0x02);
    return;
  }
  for (int i = 0; i < MAX_MOBS; i ++) if (mob_dimension[i] == current_dimension) owed[i] = 0;

  // The same packets go to every player there: one broadcast (sent once on
  // the VM link, see bcastStart)
  bcastStart();
  for (int j = 0; j < MAX_PLAYERS; j ++) {
    if (!seesHere(j)) continue;
    bcastAdd(player_data[j].client_fd);
  }
  for (int i = 0; i < MAX_MOBS; i ++) {
    if (!send[i]) continue;
    uint8_t yaw = mob_render.yaw[i];
    if (send[i] & 0x04) {
      sc_teleportEntity(
        BCAST_FD, -2 - i,
        mob_render.x[i], mob_render.y[i], mob_render.z[i],
        yaw * 360.0f / 256.0f, 0
      );
      mob_render.flags[i] &= ~0x04;
    } else if (send[i] & 0x01) {
      sc_moveEntity(BCAST_FD, -2 - i, delta[i][0], delta[i][1], delta[i][2], send[i] & 0x02, yaw, 0);
    } else if (send[i] & 0x02) {
      sc_updateEntityRotation(BCAST_FD, -2 - i, yaw, 0);
    }
    if (send[i] & 0x02) sc_setHeadRotation(BCAST_FD, -2 - i, yaw);
  }
  bcastEnd();

}

/*
 * Player movement broadcasts, the same way: a relative move from the
 * rounded position the other clients hold, rotation and head yaw only
 * when they changed, and a full Entity Position Sync every
 * PLAYER_SYNC_MOVES moves, after a jump of more than 8 blocks, and after
 * the player's entity was spawned for anyone (they get it at a block
 * center, see resyncPlayerEntity).
 */
#define PLAYER_SYNC_MOVES 40
static struct {
  int32_t x, y, z;           // What the other clients hold, 1/4096 block
  uint8_t yaw, pitch, head;  // and the angles, 256 steps per turn
  uint8_t moves;             // Relative moves since the last full sync, 0 = sync next
} player_sent[MAX_PLAYERS];

// Degrees to an angle byte, like vanilla's Mth.packDegrees
static uint8_t packDegrees (float degrees) {
  return (uint8_t)(int)floorf(degrees * 256.0f / 360.0f);
}

// The next movement broadcast of this player (client_fd -1: of everyone)
// is a full sync
void resyncPlayerEntity (int client_fd) {
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    if (client_fd == -1 || player_data[p].client_fd == client_fd) player_sent[p].moves = 0;
  }
}

// Writes a player's movement to BCAST_FD (the caller picks the recipients):
// has_pos / has_rot say which of x, y, z and yaw, pitch the client sent
void broadcastPlayerMovement (PlayerData *player, uint8_t has_pos, uint8_t has_rot, double x, double y, double z, float yaw, float pitch) {
  int p = player - player_data, id = player->client_fd;
  uint8_t ayaw = player_sent[p].yaw, apitch = player_sent[p].pitch;
  if (has_rot) {
    ayaw = packDegrees(yaw);
    apitch = packDegrees(pitch);
  }
  uint8_t turned = ayaw != player_sent[p].yaw || apitch != player_sent[p].pitch;
  uint8_t synced = false;

  if (has_pos) {
    int32_t q[3] = { packetCoord(x), packetCoord(y), packetCoord(z) };
    int32_t d[3] = { q[0] - player_sent[p].x, q[1] - player_sent[p].y, q[2] - player_sent[p].z };
    uint8_t far = false;
    for (int k = 0; k < 3; k ++) if (d[k] > 32767 || d[k] < -32768) far = true;
    if (far || player_sent[p].moves == 0 || player_sent[p].moves > PLAYER_SYNC_MOVES) {
      if (!has_rot) {
        // The rotation the clients were sent last (yaw, pitch: the caller's
        // stored rotation, used before anything was sent)
        if (player_sent[p].moves != 0) {
          yaw = ayaw * 360.0f / 256.0f;
          pitch = apitch * 360.0f / 256.0f;
        } else {
          ayaw = packDegrees(yaw);
          apitch = packDegrees(pitch);
        }
      }
      sc_teleportEntity(BCAST_FD, id, x, y, z, yaw, pitch);
      player_sent[p].moves = 1;
      synced = true;
    } else if (d[0] || d[1] || d[2] || turned) {
      sc_moveEntity(BCAST_FD, id, d[0], d[1], d[2], turned, ayaw, apitch);
      player_sent[p].moves ++;
    }
    player_sent[p].x = q[0];
    player_sent[p].y = q[1];
    player_sent[p].z = q[2];
  } else if (turned) {
    sc_updateEntityRotation(BCAST_FD, id, ayaw, apitch);
  }
  player_sent[p].yaw = ayaw;
  player_sent[p].pitch = apitch;

  // The head turns with the body; resent with every full sync
  if (synced || ayaw != player_sent[p].head) {
    sc_setHeadRotation(BCAST_FD, id, ayaw);
    player_sent[p].head = ayaw;
  }
}

static void dropFluidTicks (void);

// current_dimension is unloaded with nobody in it, so nothing needs to be sent
void removeDimensionEntities () {
  for (int i = 0; i < MAX_MOBS; i ++) {
    if (mob_dimension[i] != current_dimension) continue;
    mob_data[i].type = 0;
    mob_render.flags[i] = 0;
  }
  // Projectiles and primed TNT, falling blocks and flowing fluid too
  resetMobExtras();
  resetExplosions();
  resetFalling();
  dropFluidTicks();
}

void playerLeavesDimension (PlayerData *player) {
  int p = player - player_data;
  wakePlayer(player);
  stopBlocking(player, -1);
  // Their pearls in flight and a drawn bow (throwables.c)
  throwablesPlayerLeft(player);
  for (int j = 0; j < MAX_PLAYERS; j ++) {
    if (j == p || !seesHere(j)) continue;
    sc_removeEntity(player_data[j].client_fd, player->client_fd);
  }
}

__attribute__((noinline)) void sendDimensionEntitiesTo (PlayerData *player) {
  int p = player - player_data;
  int client_fd = player->client_fd;
  // The players there, and this player to them (players still loading in
  // get everyone when they're done, see handlePlayerJoin)
  for (int j = 0; j < MAX_PLAYERS; j ++) {
    if (j == p || !seesHere(j) || (player_data[j].flags & 0x20)) continue;
    sc_spawnEntityPlayer(client_fd, player_data[j]);
    sc_setPlayerEquipment(client_fd, &player_data[j]);
    if (player->flags & 0x20) continue;
    sc_spawnEntityPlayer(player_data[j].client_fd, *player);
    sc_setPlayerEquipment(player_data[j].client_fd, player);
  }
  // Its mobs: a random number for the first half of the UUID, the mob's
  // index for the second
  uint8_t uuid[16] = { 0 };
  uint32_t r = fast_rand();
  memcpy(uuid, &r, 4);
  for (int i = 0; i < MAX_MOBS; i ++) {
    if (mob_data[i].type == 0 || (mob_data[i].data & 31) == 0) continue;
    if (mob_dimension[i] != current_dimension) continue;
    memcpy(uuid + 4, &i, 4);
    float x, y, z;
    getMobRenderPos(i, &x, &y, &z);
    sc_spawnEntity(client_fd, -2 - i, uuid, mob_data[i].type, x, y, z, getMobRenderYaw(i), 0);
    broadcastMobMetadata(client_fd, -2 - i);
  }
  sendDropsTo(client_fd);
  sendPrimedTntTo(client_fd);
  // Player entities were just spawned at block centers: everyone's next
  // movement broadcast is a full sync (see broadcastPlayerMovement)
  resyncPlayerEntity(-1);
}

void removeMob (int i) {
  mob_data[i].type = 0;
  mob_render.flags[i] = 0;
  for (int j = 0; j < MAX_PLAYERS; j ++) {
    if (!seesDimension(j, mob_dimension[i])) continue;
    sc_removeEntity(player_data[j].client_fd, -2 - i);
  }
}

void spawnMob (uint8_t type, short x, uint8_t y, short z, uint8_t health) {

  // Peaceful difficulty has no hostile mobs (iron golems stay)
  if (difficulty == 0 && !isPassiveMob(type) && type != MOB_IRON_GOLEM && type != MOB_VILLAGER) return;

  for (int i = 0; i < MAX_MOBS; i ++) {
    // Look for type 0 (unallocated)
    if (mob_data[i].type != 0) continue;

    // Assign it the input parameters
    mob_data[i].type = type;
    mob_data[i].x = x;
    mob_data[i].y = y;
    mob_data[i].z = z;
    mob_dimension[i] = current_dimension;
    // Health above 31 (endermen) is kept in mobs.c, see onMobSpawned
    mob_data[i].data = health > 31 ? 31 : health;
    resetMobRender(i);

    // Forge a UUID from a random number and the mob's index
    uint8_t uuid[16] = { 0 };
    uint32_t r = fast_rand();
    memcpy(uuid, &r, 4);
    memcpy(uuid + 4, &i, 4);

    // Broadcast entity creation to all players in its dimension
    for (int j = 0; j < MAX_PLAYERS; j ++) {
      if (!seesHere(j)) continue;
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
  // Only mobs in the player's own dimension
  if (mob_dimension[mob_index] != player_dimension[player - player_data]) return;

  switch (mob->type) {
    case MOB_PIGLIN: // Takes a gold ingot to barter (src/mobs.c)
      onMobInteract(mob_index, player);
      break;
    case 106: // Sheep
      if (player->inventory_items[player->hotbar] != I_shears)
        return;

      if ((mob->data >> 5) & 1) // Check if sheep has already been sheared
        return;

      mob->data |= 1 << 5; // Set sheared to true

      bumpToolDurability(player);

      // The wool pops off the sheep (vanilla), with the shearing sound
      uint8_t item_count = 1 + (fast_rand() % 3); // 1-3 (shearing/sheep/white)
      if (!dropItemFromBlock(mob->x, mob->y + 1, mob->z, I_white_wool, item_count)) givePlayerItem(player, I_white_wool, item_count);
      soundNear(SOUND_SHEEP_SHEAR, 7, mob->x + 0.5, mob->y + 0.5, mob->z + 0.5, 1.0f, 1.0f, NULL);

      for (int i = 0; i < MAX_PLAYERS; i ++) {
        PlayerData* player = &player_data[i];
        int client_fd = player->client_fd;

        if (client_fd == -1) continue;
        if (player->flags & 0x20) continue;
        if (player_dimension[i] != mob_dimension[mob_index]) continue;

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
  PlayerData *shooter; // A player's projectile (hurtEntityShot), or NULL
  // Explosions (hurtEntityExplosion): the damage as a float, scaled by
  // difficulty for players however it was caused, and no melee knockback
  // (the Explode packet pushes players; HIT_PUSH moves a mob a block)
  float amount;
  uint8_t explosion;
} hit_from;
#define HIT_EXPLOSION 0x01
#define HIT_PUSH 0x02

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

static uint8_t isLava (block_t block) {
  return isLavaId(block);
}

// Tracks whether a player is on the ground or falling, from their movement
// packets. y is only given when has_y is set.
void updatePlayerMotion (int client_fd, uint8_t has_y, double y, uint8_t on_ground) {
  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return;
  int p = player - player_data;
  if (has_y && y > -1.0e5 && y < 1.0e5) { // (not NaN)
    double fy = y * 64;
    if (fy > 32767) fy = 32767;
    if (fy < -32768) fy = -32768;
    int dy = (int)fy - combat.y[p];
    // Leaving the ground going up is a jump (vanilla's check in
    // handleMovePlayer): 0.2 exhaustion sprinting, else 0.05
    if ((combat.flags[p] & COMBAT_ON_GROUND) && !on_ground && dy > 0) addExhaustion(player, (player->flags & 0x08) ? 200 : 50);
    combat.y[p] = (int16_t)fy;
    combat.dy[p] = dy > 127 ? 127 : (dy < -127 ? -127 : dy);
    // Falling means moving down; the way up of a jump doesn't count
    if (dy < 0) combat.flags[p] |= COMBAT_FALLING;
    else if (dy > 0) combat.flags[p] &= ~COMBAT_FALLING;
  }
  if (on_ground) combat.flags[p] = (combat.flags[p] | COMBAT_ON_GROUND) & ~COMBAT_FALLING;
  else combat.flags[p] &= ~COMBAT_ON_GROUND;
}

// Where the player is (feet) and the last movement packet's step in
// blocks per client tick: what vanilla calls the player's known movement,
// which thrown and shot projectiles inherit (the vertical part only in
// the air). Before the first movement packet: the block center, standing.
void getPlayerExactMotion (PlayerData *player, float *x, float *y, float *z, float *mx, float *my, float *mz) {
  int p = player - player_data;
  uint8_t known = vanillaExactXZ(player, x, z, mx, mz);
  if (!known) {
    *x = player->x + 0.5f; *z = player->z + 0.5f;
    *mx = *mz = 0;
  }
  *y = player->y;
  *my = 0;
  if (known) {
    // The same packets set combat.y (1/64 block); trust it near player->y
    float fy = combat.y[p] / 64.0f;
    if (fy > player->y - 2.0f && fy < player->y + 2.0f) *y = fy;
    if (known == 2 && !(combat.flags[p] & COMBAT_ON_GROUND)) *my = combat.dy[p] / 64.0f;
  }
}

// A player's attack with an item in the main hand: the player's base 1
// damage and 4 attacks per second, plus the item's attribute_modifiers
// (notchian items.json). Anything that isn't a weapon or tool hits like a
// fist.
typedef struct {
  uint8_t damage; // Attack damage, in half points
  uint8_t speed;  // Attack speed, in tenths of an attack per second
} AttackStats;

static AttackStats getAttackStats (uint16_t item) {
  switch (item) {
    case I_wooden_sword:
    case I_golden_sword: return (AttackStats){ 8, 16 };
    case I_stone_sword: return (AttackStats){ 10, 16 };
    case I_iron_sword: return (AttackStats){ 12, 16 };
    case I_diamond_sword: return (AttackStats){ 14, 16 };
    case I_netherite_sword: return (AttackStats){ 16, 16 };
    case I_wooden_axe: return (AttackStats){ 14, 8 };
    case I_stone_axe: return (AttackStats){ 18, 8 };
    case I_iron_axe: return (AttackStats){ 18, 9 };
    case I_golden_axe: return (AttackStats){ 14, 10 };
    case I_diamond_axe: return (AttackStats){ 18, 10 };
    case I_netherite_axe: return (AttackStats){ 20, 10 };
    case I_wooden_pickaxe:
    case I_golden_pickaxe: return (AttackStats){ 4, 12 };
    case I_stone_pickaxe: return (AttackStats){ 6, 12 };
    case I_iron_pickaxe: return (AttackStats){ 8, 12 };
    case I_diamond_pickaxe: return (AttackStats){ 10, 12 };
    case I_netherite_pickaxe: return (AttackStats){ 12, 12 };
    case I_wooden_shovel:
    case I_golden_shovel: return (AttackStats){ 5, 10 };
    case I_stone_shovel: return (AttackStats){ 7, 10 };
    case I_iron_shovel: return (AttackStats){ 9, 10 };
    case I_diamond_shovel: return (AttackStats){ 11, 10 };
    case I_netherite_shovel: return (AttackStats){ 13, 10 };
    case I_wooden_hoe:
    case I_golden_hoe: return (AttackStats){ 2, 10 };
    case I_stone_hoe: return (AttackStats){ 2, 20 };
    case I_iron_hoe: return (AttackStats){ 2, 30 };
    case I_diamond_hoe:
    case I_netherite_hoe: return (AttackStats){ 2, 40 };
    case I_trident: return (AttackStats){ 18, 11 };
    case I_mace: return (AttackStats){ 12, 6 };
    default: return (AttackStats){ 2, 40 };
  }
}

// Vanilla ticks (50 ms) per server tick
#define VANILLA_TICKS_PER_TICK (20.0f / TICKS_PER_SECOND)

// How full the attack indicator is, from 0 to 1. Vanilla
// (Player.getAttackStrengthScale): the ticks since the last attack plus
// half a tick, over 20 / attack speed ticks. Here flagval_8 counts server
// ticks while the 0x01 flag is set, and half of one stands in for the time
// since the last of them.
static float getAttackCharge (PlayerData *player) {
  if (!(player->flags & 0x01)) return 1.0f;
  float speed = getAttackStats(player->inventory_items[player->hotbar]).speed / 10.0f;
  float charge = (player->flagval_8 + 0.5f) * VANILLA_TICKS_PER_TICK * speed / 20.0f;
  return charge < 1.0f ? charge : 1.0f;
}

// Tells the client the attack speed of the held item, for its attack
// indicator. Vanilla sends the attribute with the item's modifier, and the
// client never applies item modifiers itself.
static void sendAttackSpeed (PlayerData *player) {
  double speed = getAttackStats(player->inventory_items[player->hotbar]).speed / 10.0;
  sc_updateAttribute(player->client_fd, player->client_fd, ATTRIBUTE_ATTACK_SPEED, speed);
}

// The player switched hotbar slots. Like vanilla (Player.tick), holding a
// different item starts the attack cooldown over, and the client empties
// its attack indicator too. Vanilla doesn't for two of the same item, but
// slots rarely hold the same item, and the client only reports changes.
void syncAttackSpeed (PlayerData *player) {
  player->flags |= 0x01;
  player->flagval_8 = 0;
  sendAttackSpeed(player);
}

// Tells the client the attributes the equipment sets: the held item's
// attack speed, and the armor and toughness of the armor worn (the armor
// bar). Doesn't restart the attack cooldown: the client's indicator has
// usually filled up again by the time an inventory screen is closed.
void syncCombatAttributes (PlayerData *player) {
  sendAttackSpeed(player);
  sc_updateAttribute(player->client_fd, player->client_fd, ATTRIBUTE_ARMOR, getPlayerDefensePoints(player));
  sc_updateAttribute(player->client_fd, player->client_fd, ATTRIBUTE_ARMOR_TOUGHNESS, getPlayerToughness(player));
}

// Vanilla critical hit: a (nearly) full attack indicator, and the attacker
// is falling (in the air and moving down), isn't sprinting and isn't in
// water
static uint8_t isCriticalHit (PlayerData *player, float charge) {
  if (charge <= 0.9f) return false;
  if (!(combat.flags[player - player_data] & COMBAT_FALLING)) return false;
  if (player->flags & 0x08) return false;
  block_t block = getBlockAt(player->x, player->y, player->z);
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
    // Others see the shield go up
    broadcastUsingItem(player, hand ? 0x03 : 0x01);
  }
  return true;
}

// Lowers the player's shield if it's up in the given hand (-1 for either)
void stopBlocking (PlayerData *player, int hand) {
  int p = player - player_data;
  if (!(combat.flags[p] & COMBAT_BLOCKING)) return;
  if (hand != -1 && hand != !!(combat.flags[p] & COMBAT_OFFHAND)) return;
  combat.flags[p] &= ~(COMBAT_BLOCKING | COMBAT_OFFHAND);
  broadcastUsingItem(player, 0);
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
    if (!seesDimension(i, player_dimension[player - player_data])) continue;
    sc_entitySoundEffect(player_data[i].client_fd, SOUND_SHIELD_BLOCK, SOUND_CATEGORY_PLAYERS, player->client_fd, 1.0f, pitch);
  }
}

// Vanilla scales damage from mobs by difficulty (Player.hurtServer): none
// on peaceful, min(d / 2 + 1, d) on easy, d on normal and d * 1.5 on hard
static float scaleMobDamage (float damage) {
  if (difficulty == 0) return 0;
  if (difficulty == 1) return damage / 2 + 1 < damage ? damage / 2 + 1 : damage;
  if (difficulty == 3) return damage * 1.5f;
  return damage;
}

// A hit of `amount` against an entity's invulnerability (see HurtTimer).
// Returns false if it does nothing at all. Otherwise *amount is what's left
// of it, and *fresh says whether it started a new invulnerability: vanilla
// only plays the hurt animation and knocks back for those.
static uint8_t applyHurtTimer (HurtTimer *timer, float *amount, uint8_t *fresh) {
  // Rounded up, so that the same hit again does nothing
  float half = *amount * 2.0f;
  uint8_t last = half < 31.0f ? (uint8_t)ceilf(half) : 31;
  if (timer->ticks) {
    if (*amount <= timer->last * 0.5f) return false;
    *amount -= timer->last * 0.5f;
    *fresh = false;
  } else {
    timer->ticks = HURT_TICKS;
    *fresh = true;
  }
  timer->last = last;
  return true;
}

// Damage that armor doesn't reduce (tags/damage_type/bypasses_armor.json)
static uint8_t bypassesArmor (uint8_t damage_type) {
  switch (damage_type) {
    case D_on_fire: case D_in_wall: case D_cramming: case D_drown:
    case D_fly_into_wall: case D_generic: case D_wither: case D_dragon_breath:
    case D_starve: case D_fall: case D_ender_pearl: case D_freeze:
    case D_stalagmite: case D_magic: case D_indirect_magic: case D_out_of_world:
    case D_generic_kill: case D_sonic_boom: case D_outside_border:
      return true;
    default: return false;
  }
}

// Vanilla armor (CombatRules.getDamageAfterAbsorb): each armor point takes
// off 4%, but big hits get through more unless the armor is tough. At
// least a fifth of the points always count, and at most 20 of them do.
static float reduceByArmor (PlayerData *player, float amount) {
  float armor = getPlayerDefensePoints(player);
  float toughness = getPlayerToughness(player);
  float points = armor - amount / (2.0f + toughness / 4.0f);
  if (points < armor * 0.2f) points = armor * 0.2f;
  if (points > 20.0f) points = 20.0f;
  return amount * (1.0f - points / 25.0f);
}

// Rounds up or down at random, in proportion: 2.3 is 3 three times in ten.
// Small hits still add up to what they should.
static uint8_t roundAtRandom (float amount) {
  if (amount <= 0) return 0;
  if (amount >= 255.0f) return 255;
  uint8_t whole = (uint8_t)amount;
  float fraction = amount - whole;
  if (fraction > 0 && (fast_rand() & 0xFFFF) < (uint32_t)(fraction * 65536.0f)) whole ++;
  return whole;
}

// Player health is kept in whole points (vanilla's is a float). Half a
// point of damage is carried over to the next hit in COMBAT_HALF_HP: an
// easy zombie hits for 2, 3, 2, 3..., just like vanilla's 2.5 looks on the
// health bar. Anything finer (armor) is rounded to half points at random,
// in proportion. Returns the whole points to take off the player's health
// (at most 127, more than anyone has).
static uint8_t takeOwedDamage (PlayerData *player, float amount) {
  int p = player - player_data;
  // Healed back to full health, nothing is owed any more (vanilla health
  // stops at 20). A hit for less than a point leaves 20 showing too: that
  // half point stays owed, unless the player has the food to regenerate
  // (18), which would have healed it by now.
  if (player->health >= 20 && (!(combat.flags[p] & COMBAT_HALF_AT_FULL) || player->hunger >= 18)) {
    combat.flags[p] &= ~COMBAT_HALF_HP;
  }
  int half = roundAtRandom(amount * 2.0f + ((combat.flags[p] & COMBAT_HALF_HP) ? 1 : 0));
  combat.flags[p] &= ~(COMBAT_HALF_HP | COMBAT_HALF_AT_FULL);
  if (half & 1) {
    combat.flags[p] |= COMBAT_HALF_HP;
    if (player->health >= 20 && half < 2) combat.flags[p] |= COMBAT_HALF_AT_FULL;
  }
  return half / 2;
}

// What players call a mob in death messages (en_us.json entity.minecraft.*)
static const char *getMobName (int mob_index) {
  if (mob_index == -DRAGON_ENTITY_ID - 2) return "Ender Dragon";
  if (mob_index < 0 || mob_index >= MAX_MOBS) return NULL;
  switch (mob_data[mob_index].type) {
    case MOB_ZOMBIE: return "Zombie";
    case MOB_SKELETON: return "Skeleton";
    case MOB_BLAZE: return "Blaze";
    case MOB_ENDERMAN: return "Enderman";
    case MOB_IRON_GOLEM: return "Iron Golem";
    case MOB_VILLAGER: return "Villager";
    case MOB_CREEPER: return "Creeper";
    case MOB_SPIDER: return "Spider";
    case MOB_PIGLIN: return "Piglin";
    case MOB_ZOMBIFIED_PIGLIN: return "Zombified Piglin";
    case MOB_WITHER_SKELETON: return "Wither Skeleton";
    case MOB_CHICKEN: return "Chicken";
    case MOB_COW: return "Cow";
    case MOB_PIG: return "Pig";
    case MOB_SHEEP: return "Sheep";
    default: return NULL;
  }
}

#define CREDIT_TICKS ((uint16_t)(5 * TICKS_PER_SECOND))

static uint16_t ticksSince (uint16_t tick) {
  return (uint16_t)((uint16_t)server_ticks - tick);
}

// getKillCredit: whoever hurt the player in the last 5 s, if still around
static const char *killCredit (int p) {
  if (!tracker.credit_id[p] || ticksSince(tracker.credit_tick[p]) > CREDIT_TICKS) return NULL;
  int id = tracker.credit_id[p];
  if (tracker.credit_player[p]) {
    PlayerData *other;
    if (getPlayerData(id, &other) || other->health == 0) return NULL;
    return other->name;
  }
  int m = -id - 2;
  if (id != DRAGON_ENTITY_ID && (m < 0 || m >= MAX_MOBS || (mob_data[m].data & 31) == 0)) return NULL;
  return getMobName(m);
}

// A hit that hurt the player (CombatTracker.recordDamage, setLastHurtByMob)
static void recordPlayerDamage (int p, int attacker_id, PlayerData *attacker, uint8_t damage_type) {
  // The living entity behind it (DamageSource.getEntity)
  int id = 0;
  uint8_t is_player = false;
  if (attacker != NULL) { id = attacker->client_fd; is_player = true; }
  else if (hit_from.shooter != NULL) { id = hit_from.shooter->client_fd; is_player = true; }
  else if (attacker_id < -1) id = attacker_id;
  const char *source = NULL;
  if (is_player) source = attacker != NULL ? attacker->name : hit_from.shooter->name;
  else if (id) source = getMobName(-id - 2);
  if (source == NULL) id = 0;
  // A player's credit outlasts a mob hitting them after
  if (id && (is_player || !tracker.credit_player[p] || ticksSince(tracker.credit_tick[p]) > CREDIT_TICKS)) {
    tracker.credit_id[p] = id;
    tracker.credit_player[p] = is_player;
    tracker.credit_tick[p] = (uint16_t)server_ticks;
  }
  // Earlier hits are forgotten after a quiet spell
  if (ticksSince(tracker.last_tick[p]) > (tracker.in_combat[p] ? 3 : 1) * CREDIT_TICKS) tracker.in_combat[p] = false;
  if (source != NULL) tracker.in_combat[p] = true;
  tracker.last_source[p] = source;
  tracker.last_kind[p] = (damage_type == D_fall || damage_type == D_ender_pearl) ? 1 : 2;
  tracker.last_tick[p] = (uint16_t)server_ticks;
}

// The hit before this one, as it was before recordPlayerDamage: 0 if it's
// been forgotten
static uint8_t previousHitKind (int p) {
  if (!tracker.last_kind[p]) return 0;
  if (ticksSince(tracker.last_tick[p]) > (tracker.in_combat[p] ? 3 : 1) * CREDIT_TICKS) return 0;
  return tracker.last_kind[p];
}

// Writes a player's death message to recv_buffer, worded like vanilla's
// (en_us.json death.attack.*, death.fell.*), and returns its length.
// `damage` is what the hit was called with, before difficulty and armor.
// Call it before recordPlayerDamage for the killing hit.
static int writeDeathMessage (PlayerData *player, int attacker_id, PlayerData *attacker, uint8_t damage_type, uint8_t damage) {
  int p = player - player_data;
  const char *text, *killer = NULL;
  const char *mob = getMobName(-attacker_id - 2);
  // With no entity behind the hit, vanilla names whoever gets the kill
  // credit: "... while trying to escape Zombie" (death.attack.*.player)
  const char *credit = killCredit(p);
  #define BY_CREDIT(alone, escaping) do { \
    if (credit != NULL) { text = escaping; killer = credit; } else text = alone; \
  } while (0)
  switch (damage_type) {
    case D_fall:
      // A fall of more than 5 blocks (3 damage or more) is the most
      // significant fall. Vanilla then blames the hit just before it:
      // nothing or another fall is an accident, a mob or player "doomed"
      // them, anything else just doomed them.
      if (damage >= 3) {
        uint8_t prev = previousHitKind(p);
        if (prev != 2) text = " fell from a high place";
        else if (tracker.last_source[p] != NULL) {
          text = " was doomed to fall by ";
          killer = tracker.last_source[p];
        } else text = " was doomed to fall";
        break;
      }
      // fallthrough
    // Ender pearl damage dies like a short fall (vanilla msgId "fall")
    case D_ender_pearl: BY_CREDIT(" hit the ground too hard", " hit the ground too hard while trying to escape "); break;
    case D_lava: BY_CREDIT(" tried to swim in lava", " tried to swim in lava to escape "); break;
    case D_on_fire: BY_CREDIT(" burned to death", " was burned to a crisp while fighting "); break;
    case D_in_fire: BY_CREDIT(" went up in flames", " walked into fire while fighting "); break;
    case D_cactus: BY_CREDIT(" was pricked to death", " walked into a cactus while trying to escape "); break;
    case D_hot_floor: BY_CREDIT(" discovered the floor was lava", " walked into the danger zone due to "); break;
    case D_out_of_world: BY_CREDIT(" fell out of the world", " didn't want to live in the same world as "); break;
    case D_starve: BY_CREDIT(" starved to death", " starved to death while fighting "); break;
    case D_drown: BY_CREDIT(" drowned", " drowned while trying to escape "); break;
    case D_wither: BY_CREDIT(" withered away", " withered away while fighting "); break;
    case D_in_wall: BY_CREDIT(" suffocated in a wall", " suffocated in a wall while fighting "); break;
    case D_magic: BY_CREDIT(" was killed by magic", " was killed by magic while trying to escape "); break;
    case D_dragon_breath: BY_CREDIT(" was roasted in dragon's breath", " was roasted in dragon's breath by "); break;
    // Explosions: a creeper's or lit TNT's (death.attack.explosion.player),
    // TNT nobody lit, and beds outside the Overworld (badRespawnPoint)
    case D_player_explosion:
    case D_explosion:
      killer = mob != NULL ? mob : attacker != NULL ? attacker->name : hit_from.shooter != NULL ? hit_from.shooter->name : credit;
      text = killer != NULL ? " was blown up by " : " blew up";
      break;
    case D_bad_respawn_point: text = " was killed by [Intentional Game Design]"; break;
    case D_arrow:
      // Named after the shooter, or the arrow if it has none
      text = " was shot by ";
      killer = mob != NULL ? mob : hit_from.shooter != NULL ? hit_from.shooter->name : "Arrow";
      break;
    case D_fireball:
      // A fireball nobody shot just burns (unattributed_fireball, "onFire")
      if (mob != NULL) {
        text = " was fireballed by ";
        killer = mob;
      } else BY_CREDIT(" burned to death", " was burned to a crisp while fighting ");
      break;
    default:
      if (attacker != NULL) killer = attacker->name;
      else if (hit_from.shooter != NULL) killer = hit_from.shooter->name;
      else killer = mob;
      text = killer != NULL ? " was slain by " : " died";
      break;
  }
  #undef BY_CREDIT
  int len = strnlen(player->name, 16);
  memcpy(recv_buffer, player->name, len);
  int text_len = strlen(text);
  memcpy(recv_buffer + len, text, text_len);
  len += text_len;
  if (killer != NULL) {
    int killer_len = strnlen(killer, 16);
    memcpy(recv_buffer + len, killer, killer_len);
    len += killer_len;
  }
  recv_buffer[len] = '\0';
  return len;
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
  } else if (attacker != NULL) {
    yawToStep(playerYaw(attacker), &dx, &dz);
    fx = dx;
    fz = dz;
    if (dx != 0 && dz != 0) h *= 0.70710678f;
  } else {
    int m = -attacker_id - 2;
    if (m < 0 || m >= MAX_MOBS || mob_data[m].type == 0) return;
    // Vanilla pushes straight away from the attacker: from where players
    // see the mob to the player's exact position
    float px, py, pz, mx, my, mz, ex, ey, ez;
    getPlayerExactMotion(player, &px, &py, &pz, &mx, &my, &mz);
    getMobRenderPos(m, &ex, &ey, &ez);
    fx = px - ex;
    fz = pz - ez;
    if (fx * fx + fz * fz < 0.0001f) {
      // On top of each other: push them the way the mob is facing
      yawToStep(mob_render.yaw[m], &dx, &dz);
      fx = dx;
      fz = dz;
    }
    float len = sqrtf(fx * fx + fz * fz);
    if (len < 0.0001f) return;
    fx /= len;
    fz /= len;
  }
  int p = player - player_data;
  // In the air, vanilla keeps the vertical speed, so send back the current
  // one (1/64 block per movement packet, about one per tick, = 125/8000)
  float vy = (combat.flags[p] & COMBAT_ON_GROUND)
    ? KNOCKBACK_VERTICAL * 8000.0f
    : combat.dy[p] * 125.0f;
  // Iron golems throw players up in the air (vanilla adds 0.4 up)
  if (attacker == NULL && !hit_from.set) {
    int m = -attacker_id - 2;
    if (mob_data[m].type == MOB_IRON_GOLEM) vy += 0.4f * 8000.0f;
  }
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

uint8_t hurtEntityShot (int entity_id, PlayerData *shooter, uint8_t damage_type, uint8_t damage, float dir_x, float dir_z) {
  hit_from.shooter = shooter;
  uint8_t landed = hurtEntityFrom(entity_id, -1, damage_type, damage, dir_x, dir_z);
  hit_from.shooter = NULL;
  return landed;
}

uint8_t hurtEntityExplosion (int entity_id, int attacker_id, PlayerData *source, uint8_t damage_type, float amount, float dir_x, float dir_z, uint8_t push) {
  if (amount <= 0.0f) return true;
  hit_from.shooter = source;
  hit_from.amount = amount;
  hit_from.explosion = HIT_EXPLOSION | (push ? HIT_PUSH : 0);
  uint8_t landed = hurtEntityFrom(entity_id, attacker_id, damage_type, amount >= 255.0f ? 255 : (uint8_t)ceilf(amount), dir_x, dir_z);
  hit_from.explosion = 0;
  hit_from.shooter = NULL;
  return landed;
}

// Whether a mob fits at this position: room for its feet and head, no lava
static uint8_t mobFits (short x, uint8_t y, short z) {
  block_t feet = getBlockAt(x, y, z), head = getBlockAt(x, y + 1, z);
  return isMobPassable(feet) && isMobPassable(head) && !isLava(feet) && !isLava(head);
}

// Knocks a mob one block away from the player who hit it (the way the
// player looks, or with attacker NULL the way hit_from flies), if there's
// room. broadcastMobMovement glides it there.
static void knockbackMob (int i, PlayerData *attacker) {
  int dx, dz;
  uint8_t yaw = attacker != NULL ? playerYaw(attacker)
    : (uint8_t)(int)floorf(atan2f(-hit_from.x, hit_from.z) * (128.0f / 3.14159265f) + 0.5f);
  yawToStep(yaw, &dx, &dz);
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
    if (j == i || mob_data[j].type == 0 || mob_dimension[j] != mob_dimension[i]) continue;
    if (mob_data[j].x == x && mob_data[j].z == z && abs((int)mob_data[j].y - (int)y) < 2) return;
  }
  // With nothing to stand on it falls (mobGravity, next tick)
  mob_data[i].x = x;
  mob_data[i].y = y;
  mob_data[i].z = z;
}

// A player died. Unless keepInventory is on, everything they carry drops
// where they died, like vanilla: inventory, armor and off hand scattered
// around (Inventory.dropAll), the crafting grid and the cursor item thrown
// ahead (the inventory menu closing). If every drop slot is taken even
// after stacking, what's left stays in their inventory rather than vanish.
static void handlePlayerDeath (PlayerData *player) {
  int client_fd = player->client_fd;
  uint8_t in_play = isInPlayState(client_fd);
  resetCombatState(player - player_data);
  // flagval_16 and flagval_8 hold the cursor item, unless a timer uses
  // them. With the attack cooldown (0x01) on, flagval_16 is still the
  // cursor item, and flagval_8 its count if there is one (see
  // handleServerTick).
  uint16_t cursor_item = 0;
  uint8_t cursor_count = 0;
  if (!(player->flags & (0x10 | 0x20))) {
    cursor_item = player->flagval_16;
    cursor_count = player->flagval_8;
  }
  // Stop the attack cooldown and eating timers as well
  player->flags &= ~(0x01 | 0x10);
  player->flagval_8 = 0;
  if (!(player->flags & 0x20)) player->flagval_16 = 0;
  // An open furnace keeps its items
  furnaceDetach(player);

  if (keep_inventory) {
    // Respawning clears the crafting grid, so put it and the cursor item
    // back in the inventory (with flag 0x80, craft_items is a chest pointer)
    if (in_play && !(player->flags & 0x80)) {
      for (int i = 0; i < 9; i ++) givePlayerItem(player, player->craft_items[i], player->craft_count[i]);
    }
    if (in_play) givePlayerItem(player, cursor_item, cursor_count);
  } else {
    // All 41 slots: hotbar, inventory, armor (36-39) and off hand (40)
    int kept = 0;
    for (uint8_t i = 0; i < 41; i ++) {
      uint16_t item = player->inventory_items[i];
      uint8_t left = dropItemOnDeath(player, item, player->inventory_count[i], true);
      if (left == 0) player->inventory_items[i] = 0;
      else kept ++;
      player->inventory_count[i] = left;
      if (in_play) sc_setContainerSlot(client_fd, 0, serverSlotToClientSlot(0, i), left, left ? item : 0);
    }
    // With flag 0x80, craft_items is a chest pointer, not items. Whatever
    // doesn't drop goes back in the inventory (lost only if that's full).
    int lost = 0;
    for (int i = 0; i < 10; i ++) {
      if (i < 9 && (player->flags & 0x80)) continue;
      uint16_t item = i < 9 ? player->craft_items[i] : cursor_item;
      uint8_t left = dropItemOnDeath(player, item, i < 9 ? player->craft_count[i] : cursor_count, false);
      if (!left) continue;
      kept ++;
      lost += givePlayerItem(player, item, left);
    }
    if (kept) printf("Drops full: %d of %s's stacks kept, %d items lost\n", kept, player->name, lost);
  }
  for (int i = 0; i < 9; i ++) {
    player->craft_items[i] = 0;
    player->craft_count[i] = 0;
  }
  player->flags &= ~0x80;
  if (in_play) sc_setCursorItem(client_fd, 0, 0);
}

// A player's melee hit on the Ender Dragon (src/dragon.c), worked out like
// one on a mob in hurtEntity below
float dragonPlayerAttackDamage (PlayerData *player) {
  float charge = getAttackCharge(player);
  float amount = getAttackStats(player->inventory_items[player->hotbar]).damage * 0.5f;
  amount *= 0.2f + charge * charge * 0.8f;
  if (isCriticalHit(player, charge)) amount *= 1.5f;
  player->flags |= 0x01;
  player->flagval_8 = 0;
  return amount;
}

// A killed mob's loot: dropped where it died, or straight to the killer if
// every drop slot is in use
static void dropMobLoot (short x, uint8_t y, short z, PlayerData *killer, uint16_t item, uint8_t count) {
  if (item == 0 || count == 0) return;
  if (!dropItemFromBlock(x, y, z, item, count)) givePlayerItem(killer, item, count);
}

void hurtEntity (int entity_id, int attacker_id, uint8_t damage_type, uint8_t damage) {

  // The attacking player, if a player attacked
  PlayerData *attacker = NULL;
  // Whether this is a critical hit
  uint8_t critical = false;
  // The damage in health points, a float like vanilla's
  float amount = (hit_from.explosion & HIT_EXPLOSION) ? hit_from.amount : damage;

  // The dimension the victim is in: only players there see the hit
  uint8_t victim_dim = current_dimension;
  if (entity_id > 0) {
    PlayerData *victim;
    if (getPlayerData(entity_id, &victim)) return;
    victim_dim = player_dimension[victim - player_data];
  } else if (-entity_id - 2 >= 0 && -entity_id - 2 < MAX_MOBS) {
    victim_dim = mob_dimension[-entity_id - 2];
  }

  if (attacker_id > 0) { // Attacker is a player

    if (getPlayerData(attacker_id, &attacker)) return;
    // Nobody reaches into another dimension (a stale or forged entity ID)
    if (player_dimension[attacker - player_data] != victim_dim) return;

    // Vanilla Player.attack: the held item's attack damage (`damage` isn't
    // used), times 0.2 + 0.8 * charge^2 if the attack indicator isn't full
    float charge = getAttackCharge(attacker);
    amount = getAttackStats(attacker->inventory_items[attacker->hotbar]).damage * 0.5f;
    amount *= 0.2f + charge * charge * 0.8f;

    // Hits while falling are critical: 1.5x damage
    if (isCriticalHit(attacker, charge)) {
      critical = true;
      amount *= 1.5f;
    }

    // Every attack, early or not, starts the cooldown over
    attacker->flags |= 0x01;
    attacker->flagval_8 = 0;
    addExhaustion(attacker, 100); // vanilla: 0.1 per attack

  }

  // Getting hurt wakes a sleeping player (vanilla)
  if (entity_id > 0) {
    PlayerData *victim;
    if (!getPlayerData(entity_id, &victim)) wakePlayer(victim);
  }

  // Whether this attack caused the target entity to die
  uint8_t entity_died = false;
  // Whether the hit started a new invulnerability (see applyHurtTimer)
  uint8_t fresh = true;
  // Length of the death message in recv_buffer, if a player died
  int message_len = 0;

  if (entity_id > 0) { // The attacked entity is a player

    PlayerData *player;
    if (getPlayerData(entity_id, &player)) return;

    // Don't continue if the player is already dead
    if (player->health == 0) return;
    // Fire Resistance: fire, lava, magma and fireballs do nothing
    if (isFireDamage(damage_type) && hasFireResistance(player)) return;

    // A raised shield stops hits from mobs and players in front entirely
    if ((attacker_id != -1 || hit_from.set) && shieldBlocks(player, attacker_id, attacker)) {
      playShieldBlock(player);
      // Not Today, Thank You: a projectile blocked
      if (damage_type == D_arrow || damage_type == D_mob_projectile || damage_type == D_trident ||
          damage_type == D_fireball || damage_type == D_thrown) grantAdvancement(player, ADV_STORY_DEFLECT_ARROW);
      hit_from.blocked = true;
      return;
    }

    // Mob damage depends on the difficulty (none on peaceful), and so does
    // any explosion's (damage_type "scaling": "always")
    if (attacker_id < -1 || (hit_from.explosion & HIT_EXPLOSION)) {
      amount = scaleMobDamage(amount);
      if (amount <= 0) return;
    }

    // Right after another hit, only damage above that one counts
    if (!applyHurtTimer(&combat.hurt[player - player_data], &amount, &fresh)) return;

    // Armor takes its share, except from fire, falls, the void...
    if (!bypassesArmor(damage_type)) amount = reduceByArmor(player, amount);
    // Getting hurt costs food (vanilla: the damage type's exhaustion)
    addExhaustion(player, damageExhaustion(damage_type));
    // Absorption hearts go first (golden apples)
    amount = absorbDamage(player, amount);

    uint8_t effective_damage = takeOwedDamage(player, amount);
    uint8_t killed = player->health <= effective_damage;

    // The death message looks at the hits before this one
    if (killed) message_len = writeDeathMessage(player, attacker_id, attacker, damage_type, damage);
    if (amount > 0) recordPlayerDamage(player - player_data, attacker_id, attacker, damage_type);

    // Process health change on the server
    if (killed) {

      player->health = 0;
      entity_died = true;

      // Adventure: killed by something (the root of the tab)
      grantAdvancement(player, ADV_ADVENTURE_ROOT);

      // Their items are kept or vanish (doesn't touch recv_buffer)
      handlePlayerDeath(player);

      // The death screen shows the cause too
      if (isInPlayState(entity_id)) sc_playerCombatKill(entity_id, entity_id, (char *)recv_buffer, message_len);

    } else player->health -= effective_damage;

    // Update health on the client
    sc_setHealth(entity_id, player->health, player->hunger, player->saturation);

    // Getting hit by a mob or player knocks you back
    if (!entity_died && fresh && (attacker_id != -1 || hit_from.set) && !(hit_from.explosion & HIT_EXPLOSION)) knockbackPlayer(player, attacker_id, attacker);

  } else { // The attacked entity is a mob

    int mob_index = -entity_id - 2;
    if (mob_index < 0 || mob_index >= MAX_MOBS) return;
    MobData *mob = &mob_data[mob_index];

    uint8_t mob_health = mob->data & 31;

    // Don't continue if the mob is already dead, or gone: mobs that despawn
    // far away aren't removed from clients, which can still attack them
    if (mob->type == 0 || mob_health == 0) return;

    // Blazes don't burn
    if (isMobImmune(mob_index, damage_type)) return;

    // Right after another hit, only damage above that one counts. Without
    // a panic timer it hasn't been hurt since it spawned, so the timer is
    // left from the slot's last mob (hits set the panic timer, and passive
    // mobs take 3 s to count it down).
    if (!(mob->data >> 6)) combat.mob_hurt[mob_index] = (HurtTimer){ 0, 0 };
    if (!applyHurtTimer(&combat.mob_hurt[mob_index], &amount, &fresh)) return;

    // Mob health is in whole points. Endermen keep the health above 31
    // that doesn't fit in MobData in mobs.c, and lose that first.
    damage = absorbMobDamage(mob_index, roundAtRandom(amount));

    // Set the mob's panic timer
    mob->data |= (3 << 6);

    // Process health change on the server
    if (mob_health <= damage) {

      mob->data -= mob_health;
      uint8_t death_y = mob->y; // y becomes the removal timer
      mob->y = 0;
      entity_died = true;
      // A killed villager stays dead; its trader's screen closes
      if (mob->type == MOB_VILLAGER) villagerDied(mob_index);

      // Drops go straight to the player who killed it, by hand or with a
      // projectile (vanilla loot_table/entities, without looting)
      PlayerData *killer = attacker != NULL ? attacker : hit_from.shooter;
      advancementKill(killer, !isPassiveMob(mob->type) && mob->type != MOB_IRON_GOLEM);
      if (killer != NULL) {
        uint32_t r = fast_rand();
        // The loot lands where the mob died, like vanilla (to the killer
        // only if every drop slot is taken)
        #define givePlayerItem(pl, it, n) dropMobLoot(mob->x, death_y, mob->z, pl, it, n)
        switch (mob->type) {
          case MOB_CHICKEN:
            givePlayerItem(killer, I_chicken, 1);
            givePlayerItem(killer, I_feather, r % 3);
            break;
          case MOB_COW:
            givePlayerItem(killer, I_beef, 1 + r % 3);
            givePlayerItem(killer, I_leather, (r >> 8) % 3);
            break;
          case MOB_PIG: givePlayerItem(killer, I_porkchop, 1 + r % 3); break;
          case MOB_SHEEP:
            givePlayerItem(killer, I_mutton, 1 + r % 2);
            // Its wool, unless it was sheared
            if (!((mob->data >> 5) & 1)) givePlayerItem(killer, I_white_wool, 1);
            break;
          case MOB_ZOMBIE:
            givePlayerItem(killer, I_rotten_flesh, 1 + r % 2); // drops always happen (design)
            // One kill in 40 also drops an iron ingot, a carrot or a potato
            if ((r >> 8) % 40 == 0) {
              static const uint16_t rare[3] = { I_iron_ingot, I_carrot, I_potato };
              givePlayerItem(killer, rare[(r >> 16) % 3], 1);
            }
            break;
          case MOB_SKELETON:
            givePlayerItem(killer, I_bone, 1 + r % 2); // drops always happen (design)
            givePlayerItem(killer, I_arrow, (r >> 8) % 3);
            // Its bow 8.5% of the time (vanilla equipment drop chance)
            if ((r >> 16) % 200 < 17) givePlayerItem(killer, I_bow, 1);
            break;
          // Vanilla: 0-1 blaze rods (killed by a player) and 0-1 ender
          // pearls, half the time each (no looting here)
          case MOB_BLAZE: givePlayerItem(killer, I_blaze_rod, r & 1); break;
          case MOB_ENDERMAN: givePlayerItem(killer, I_ender_pearl, r & 1); break;
          case MOB_CREEPER: givePlayerItem(killer, I_gunpowder, r % 3); break; // vanilla: 0-2
          case MOB_SPIDER:
            // Vanilla: 0-2 string, and a spider eye 1 time in 3 (killed by a player)
            givePlayerItem(killer, I_string, r % 3);
            if ((r >> 8) % 3 == 0) givePlayerItem(killer, I_spider_eye, 1);
            break;
          case MOB_ZOMBIFIED_PIGLIN:
            // Vanilla: 0-1 rotten flesh, 0-1 gold nuggets, a gold ingot
            // 2.5% (killed by a player), its golden sword 8.5%
            givePlayerItem(killer, I_rotten_flesh, r & 1);
            givePlayerItem(killer, I_gold_nugget, (r >> 1) & 1);
            if ((r >> 8) % 40 == 0) givePlayerItem(killer, I_gold_ingot, 1);
            if ((r >> 16) % 200 < 17) givePlayerItem(killer, I_golden_sword, 1);
            // The ones around go after the killer (mobs.c)
            onZombifiedPiglinKilled(mob_index, killer);
            break;
          case MOB_WITHER_SKELETON:
            // Vanilla: coal 1 time in 3 (uniform -1..1), 0-2 bones, its
            // skull 2.5% (killed by a player), its stone sword 8.5%
            givePlayerItem(killer, I_coal, r % 3 == 0);
            givePlayerItem(killer, I_bone, (r >> 4) % 3);
            if ((r >> 8) % 40 == 0) givePlayerItem(killer, I_wither_skeleton_skull, 1);
            if ((r >> 16) % 200 < 17) givePlayerItem(killer, I_stone_sword, 1);
            break;
          // Piglins: their sword now and then, gold they held (mobs.c)
          case MOB_PIGLIN: onMobKilled(mob_index, killer, r); break;
          case MOB_IRON_GOLEM:
            // Vanilla: 3-5 iron ingots, 0-2 poppies
            givePlayerItem(killer, I_iron_ingot, 3 + r % 3);
            givePlayerItem(killer, I_poppy, (r >> 8) % 3);
            break;
          default: break;
        }
        #undef givePlayerItem
      }

    } else {
      mob->data -= damage;
      // Endermen get angry and may teleport away. Players knock other mobs
      // back a block, but not again while they're still invulnerable.
      // A player's projectile knocks it back along its flight.
      // Golems also go after players who shoot them
      PlayerData *blamed = attacker == NULL && (mob->type == MOB_IRON_GOLEM || mob->type == MOB_PIGLIN || mob->type == MOB_ZOMBIFIED_PIGLIN) ? hit_from.shooter : attacker;
      uint8_t pushed = (hit_from.explosion & HIT_EXPLOSION) ? (hit_from.explosion & HIT_PUSH) : (attacker != NULL || hit_from.shooter != NULL);
      if (!onMobHurt(mob_index, blamed) && pushed && fresh) knockbackMob(mob_index, attacker);
    }

  }

  // Broadcast damage event to the players in the victim's dimension (a
  // death message goes to everyone, like vanilla)
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    int client_fd = player_data[i].client_fd;
    if (!isInPlayState(client_fd)) continue;
    if (player_dimension[i] != victim_dim) {
      if (entity_died && entity_id >= 0) sc_systemChat(client_fd, (char *)recv_buffer, message_len);
      continue;
    }
    // A hit that only adds to the last one's damage doesn't flash red
    if (fresh) sc_damageEvent(client_fd, entity_id, damage_type);
    if (critical) {
      // Critical hit particles around the target, and the crit sound
      sc_entityAnimation(client_fd, entity_id, 4);
      sc_entitySoundEffect(client_fd, SOUND_PLAYER_ATTACK_CRIT, SOUND_CATEGORY_PLAYERS, attacker_id, 1.0f, 1.0f);
    }
    // Below this, handle death events
    if (!entity_died) continue;
    sc_entityEvent(client_fd, entity_id, 3);
    if (entity_id >= 0) {
      // Others see the player fall over: entity event 3 only does that
      // for mobs, players need their health at 0
      if (client_fd != entity_id) sc_setEntityHealth(client_fd, entity_id, 0.0f);
      // Broadcast their death message
      sc_systemChat(client_fd, (char *)recv_buffer, message_len);
    }
  }

}

// Simulates events scheduled for regular intervals
// Takes the time since the last tick in microseconds as the only arguemnt
// Slow-tick profiler (release-28c): prints where a tick over 100 ms went
// (on the PC with -DSLOW_TICK_PROFILE; SLOW_TICK_US sets the threshold)
#if defined(ESP_PLATFORM) || defined(SLOW_TICK_PROFILE)
#ifndef SLOW_TICK_US
  #define SLOW_TICK_US 100000
#endif
static int64_t prof_t[12]; static const char *prof_n[12]; static int prof_k;
#define PROF_MARK(name) do { if (prof_k < 12) { prof_t[prof_k] = get_program_time(); prof_n[prof_k ++] = (name); } } while (0)
#define PROF_REPORT() do { if (prof_k > 1 && prof_t[prof_k - 1] - prof_t[0] > SLOW_TICK_US) { \
    printf("[SLOW] tick %lld ms:", (long long)((prof_t[prof_k - 1] - prof_t[0]) / 1000)); \
    for (int pi = 1; pi < prof_k; pi ++) { int64_t d = prof_t[pi] - prof_t[pi - 1]; if (d >= 5000) printf(" %s=%lld", prof_n[pi], (long long)(d / 1000)); } \
    printf("\n"); } } while (0)
#else
static int prof_k;
#define PROF_MARK(name) do { (void)prof_k; } while (0)
#define PROF_REPORT() do { } while (0)
#endif
static void tickDimension (uint8_t second_tick);

void handleServerTick (int64_t time_since_last_tick) {

  // Update world time, one Minecraft tick per 50 ms of real time. Real time
  // is measured here, from the start of the previous call, so the day length
  // doesn't depend on how the caller schedules ticks. Leftover microseconds
  // carry over, otherwise short ticks would lose time and slow down the day.
  static int64_t last_tick_start = 0;
  static int32_t world_time_remainder = 0;
  int64_t tick_start = get_program_time();
  prof_k = 0; PROF_MARK("start");

  if (terrain_proxy_wait && -- terrain_proxy_wait == 0) terrain_offered = 0; // no answer: the board sends
  int64_t elapsed = last_tick_start ? tick_start - last_tick_start : time_since_last_tick;
  last_tick_start = tick_start;
  elapsed += world_time_remainder;
  world_time = (world_time + elapsed / 50000) % 24000;
  world_time_remainder = elapsed % 50000;
  // Increment server tick counter
  server_ticks ++;
  // Whether this tick runs events that happen once per second
  uint8_t second_tick = server_ticks % (uint32_t)TICKS_PER_SECOND == 0;
  tickSleep();
  PROF_MARK("sleep");

  // Update player events, each in their own dimension
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    PlayerData *player = &player_data[i];
    if (player->client_fd == -1) continue; // Skip offline players
    // Skip players still logging in: the loading timeout below would let
    // them "join" and get sent play packets (keep alive), which kicks them
    if (!isInPlayState(player->client_fd)) continue;
    enterPlayerDimension(player);
    if (player->flags & 0x20) { // Check "client loading" flag
      // If 3 seconds (60 vanilla ticks) have passed, assume player has loaded
      player->flagval_16 ++;
      if (player->flagval_16 > (uint16_t)(3 * TICKS_PER_SECOND)) {
        handlePlayerJoin(player);
      } else continue;
    }
    // Nether portals and fire (portal.c); skip the rest if they went
    // through one (or were disconnected)
    if (tickPlayerPortal(player)) continue;
    if (tickPlayerStronghold(player)) continue;
    // Attack cooldown: flagval_8 counts ticks until the attack indicator is
    // full again (see getAttackCharge). An item picked up with the cursor
    // takes flagval_8 over (inventory screens aren't reported to the
    // server): then the cooldown just ends, the cursor count stays.
    if (player->flags & 0x01) {
      if (!(player->flags & (0x10 | 0x20)) && player->flagval_16) {
        player->flags &= ~0x01;
      } else {
        player->flagval_8 ++;
        if (getAttackCharge(player) >= 1.0f) {
          player->flags &= ~0x01;
          player->flagval_8 = 0;
        }
      }
    }
    // Invulnerability after a hit runs out (see HurtTimer)
    if (combat.hurt[i].ticks) combat.hurt[i].ticks --;
    // Handle eating animation
    if (player->flags & 0x10) {
      if (player->flagval_16 >= (uint16_t)(1.6f * TICKS_PER_SECOND)) {
        handlePlayerEating(&player_data[i], false);
        player->flags &= ~0x10;
        player->flagval_16 = 0;
        broadcastUsingItem(player, 0);
      } else {
        player->flagval_16 ++;
        eatingTick(player, player->flagval_16);
      }
    }
    // Hunger, regeneration and food effects (src/vanilla.c)
    vanillaFoodTick(player);
    if (player->client_fd == -1) continue;
    // Suffocation: the eyes inside a full block, 1 damage every 0.5 s
    // ("suffocated in a wall"). The eyes are 1.62 above the feet (1.27
    // sneaking), from the last movement packet's Y.
    // Only once a movement packet since the last (re)spawn gave the Y, and
    // it still matches the stored position (not right after a teleport)
    if (player->health != 0 && server_ticks % (uint32_t)(TICKS_PER_SECOND / 2) == 0 &&
        vanillaKnowsPosition(player) && abs((int)floorf(combat.y[i] / 64.0f) - player->y) <= 1) {
      int eye_y = (int)floorf(combat.y[i] / 64.0f + ((player->flags & 0x04) ? 1.27f : 1.62f));
      if (eye_y >= 0 && eye_y <= 255 && isSuffocatingBlock(getBlockAt(player->x, eye_y, player->z))) {
        hurtEntity(player->client_fd, -1, D_in_wall, 1);
        if (player->client_fd == -1) continue;
      }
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
    // Tick damage from lava, which also sets the player on fire for 15
    // seconds (vanilla), renewed every second in it
    block_t block = getBlockAt(player->x, player->y, player->z);
    if (isLavaId(block)) {
      hurtEntity(player->client_fd, -1, D_lava, 8);
      if (player->health != 0 && player->client_fd != -1) setPlayerOnFire(player, 15);
    }
    // Drowning: the head under water uses up air, then hurts; above water
    // air comes back at 4 per tick (vanilla), so 4 s per second here
    block_t head = getBlockAt(player->x, player->y + 1, player->z);
    if (head >= B_water && head < B_water + 8) {
      if (combat.air[i]) combat.air[i] --;
      else if (player->health != 0) hurtEntity(player->client_fd, -1, D_drown, 2);
    } else combat.air[i] = combat.air[i] + 4 < AIR_SECONDS ? combat.air[i] + 4 : AIR_SECONDS;
    if (player->client_fd == -1) continue;
    // Magma blocks burn feet unless sneaking (vanilla: 1 per 0.5 s)
    if (player->y > 0 && !(player->flags & 0x04) && player->health != 0 &&
        getBlockAt(player->x, player->y - 1, player->z) == B_magma_block) {
      hurtEntity(player->client_fd, -1, D_hot_floor, 2);
      if (player->client_fd == -1) continue;
    }
    // (Starving is in vanillaFoodTick, with vanilla's food timer)
    #ifdef ENABLE_CACTUS_DAMAGE
    // Cactus damage, like vanilla: only when the hitbox reaches into a
    // cactus block (the cactus is 1/16 thinner than its block, so pushing
    // against one does, standing beside one doesn't). See hitbox_reach.
    {
      uint8_t reach = hitbox_reach[i], touching = false;
      for (int dx = (reach & 2) ? -1 : 0; dx <= ((reach & 1) ? 1 : 0) && !touching; dx ++)
        for (int dz = (reach & 8) ? -1 : 0; dz <= ((reach & 4) ? 1 : 0) && !touching; dz ++)
          for (int dy = 0; dy <= ((reach & 16) ? 2 : 1) && !touching; dy ++)
            if (player->y + dy <= 255) touching = getBlockAt(player->x + dx, player->y + dy, player->z + dz) == B_cactus;
      if (touching) hurtEntity(player->client_fd, -1, D_cactus, 2); // vanilla: 1 per 0.5 s
    }
    #endif
    if (player->client_fd == -1) continue;
    // Advancements for what they carry and where they are (src/vanilla.c)
    advancementsScan(player);
  }

  PROF_MARK("players");
  // Perform regular checks for if it's time to write to disk
  writeDataToDiskOnInterval();
  // Named after what it wrote (e.g. "save:compact world16.bin 5/38")
  PROF_MARK(saveStepLabel());

  /**
   * If the RNG seed ever hits 0, it'll never generate anything
   * else. This is because the fast_rand function uses a simple
   * XORshift. This isn't a common concern, so we only check for
   * this periodically. If it does become zero, we reset it to
   * the world seed as a good-enough fallback.
   */
  if (rng_seed == 0) rng_seed = world_seed;

  // Then every loaded dimension: its fluids, furnaces, falling sand, mobs,
  // projectiles, drops and so on
  for (uint8_t d = 0; d < DIMENSION_COUNT; d ++) {
    if (!isDimensionLoaded(d)) continue;
    setDimension(d);
    tickDimension(second_tick);
  }

  // Mobs' invulnerability after a hit runs out
  for (int i = 0; i < MAX_MOBS; i ++) {
    if (combat.mob_hurt[i].ticks) combat.mob_hurt[i].ticks --;
  }

  // The Nether and the End unload once nobody has been there for a while
  setDimension(DIM_overworld);
  tickDimensions();
  PROF_MARK("dims"); PROF_REPORT();

}

// One server tick of current_dimension (handleServerTick)
static void tickDimension (uint8_t second_tick) {

  #ifdef DO_FLUID_FLOW
  // Fluid flow due by now (nothing to do unless fluid is moving)
  tickFluids();
  PROF_MARK("fluids");
  #endif
  // Furnaces smelting and sand falling (src/vanilla.c)
  furnacesTick();
  fallingTick();
  PROF_MARK("furn+fall");
  // Fires burning out (portal.c), eyes of ender flying (stronghold.c)
  tickFires();
  tickEnderEyes();

  // Tick mob behavior
  for (int i = 0; i < MAX_MOBS; i ++) {
    if (mob_data[i].type == 0 || mob_dimension[i] != current_dimension) continue;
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
        if (!seesHere(j)) continue;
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
    if (!passive && difficulty == 0 && mob_data[i].type != MOB_IRON_GOLEM && mob_data[i].type != MOB_VILLAGER) {
      mob_data[i].data &= ~31;
      mob_data[i].y = (uint8_t)TICKS_PER_SECOND;
      continue;
    }

    // Mobs fall when there's nothing under them (src/mobs.c), checked
    // every other tick within 32 blocks of a player; farther away once a
    // second, spread over the mobs (each check costs terrain lookups)
    uint8_t near = false;
    for (int j = 0; j < MAX_PLAYERS && !near; j ++) {
      if (player_data[j].client_fd == -1 || player_dimension[j] != current_dimension) continue;
      near = abs(player_data[j].x - mob_data[i].x) <= 32 && abs(player_data[j].z - mob_data[i].z) <= 32;
    }
    if (near ? !(server_ticks & 1) : (server_ticks + i) % (uint32_t)TICKS_PER_SECOND == 0) {
      mobGravity(i);
      // A fall or lava that killed it: its Y is now the death timer
      if ((mob_data[i].data & 31) == 0) continue;
    }

    // Zombies and skeletons burn under the open sky during sunlight (only
    // the Overworld has any), and a while after; once per second
    if (second_tick && tickMobBurning(i)) continue;

    uint32_t r = fast_rand();

    // Idle sounds, once in a while
    if (second_tick && ((r >> 24) & 7) == 0) playMobAmbient(i);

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
      // Hostile mobs step toward players every WALK_STEP_TICKS ticks (baby
      // zombies 3 times in 2), and attack players next to them once per second
      hostile_step = isBabyZombie(i) ? (server_ticks * 3) % (2 * WALK_STEP_TICKS) < 3 : server_ticks % WALK_STEP_TICKS == 0;
      if (!hostile_step && !second_tick) continue;
    }

    // Find the player closest to this mob, in its dimension
    PlayerData* closest_player = &player_data[0];
    uint32_t closest_dist = 2147483647;
    for (int j = 0; j < MAX_PLAYERS; j ++) {
      if (player_data[j].client_fd == -1 || player_dimension[j] != current_dimension) continue;
      uint16_t curr_dist = (
        abs(mob_data[i].x - player_data[j].x) +
        abs(mob_data[i].z - player_data[j].z)
      );
      if (curr_dist < closest_dist) {
        closest_dist = curr_dist;
        closest_player = &player_data[j];
      }
    }

    // Despawn mobs far from every player (vanilla's rules, src/mobs.c)
    uint8_t gone = mobDespawns(i, second_tick);
    if (gone == 0xFF) gone = closest_dist > MOB_DESPAWN_DISTANCE;
    if (gone) {
      // Gone for players too (they could still see it this close)
      removeMob(i);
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

      // Vanilla zombies only go after a player they can see within their
      // follow range (35 blocks). Otherwise they wander, like animals.
      int tdx = closest_player->x - old_x, tdz = closest_player->z - old_z;
      uint8_t chasing = closest_player->client_fd != -1 &&
        tdx * tdx + tdz * tdz <= ZOMBIE_FOLLOW_RANGE * ZOMBIE_FOLLOW_RANGE &&
        abs((int)closest_player->y - (int)old_y) <= ZOMBIE_FOLLOW_RANGE &&
        zombieSees(i, closest_player);

      if (!chasing) {
        // Wander one block about every 4 seconds
        if (!hostile_step || r % (4 * (unsigned int)TICKS_PER_SECOND / WALK_STEP_TICKS) != 0) continue;
        if ((r >> 2) & 1) {
          if ((r >> 1) & 1) { new_x += 1; yaw = 192; }
          else { new_x -= 1; yaw = 64; }
        } else {
          if ((r >> 1) & 1) { new_z += 1; yaw = 0; }
          else { new_z -= 1; yaw = 128; }
        }
        moveMob(i, new_x, new_z, yaw, r, NULL);
        continue;
      }

      // If we're touching the player (in a neighboring block, diagonals
      // included, at most one block up or down), attack them once per
      // second and don't move. Players still logging in or loading can't
      // be sent damage; dead players and non-survival modes aren't attacked.
      // (Seeing them is checked above, so there's no hitting through walls.)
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
          // Swing the arm, for everyone there to see
          for (int j = 0; j < MAX_PLAYERS; j ++) {
            if (!seesHere(j)) continue;
            sc_entityAnimation(player_data[j].client_fd, entity_id, 0);
          }
          hurtEntity(closest_player->client_fd, entity_id, D_mob_attack, ZOMBIE_ATTACK_DAMAGE);
        }
        continue;
      }
      // Otherwise, only move on step ticks
      if (!hostile_step) continue;

      // Step along one axis at a time, the one with farther to go (ties
      // alternate at random). A diagonal step would cover 1.41 blocks and
      // make zombies 41% faster than vanilla when coming in at an angle.
      if (tdx != 0 && tdz != 0) {
        int ax = abs(tdx), az = abs(tdz);
        if (ax > az || (ax == az && (r & 1))) {
          new_x += tdx < 0 ? -1 : 1; yaw = tdx < 0 ? 64 : 192;
        } else {
          new_z += tdz < 0 ? -1 : 1; yaw = tdz < 0 ? 128 : 0;
        }
      }
      // Move towards the closest player on 8 axis
      // The condition nesting ensures a correct yaw at 45 degree turns
      else if (closest_player->x < old_x) {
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

  PROF_MARK("mobs");
  // Projectiles, burning players and blaze spawners (src/mobs.c)
  tickMobExtras(second_tick);
  PROF_MARK("extras");
  tickPrimedTnt(); // Nothing to do without primed TNT (src/explosion.c)
  tickDrops();
  PROF_MARK("tnt+drops");
  if (current_dimension == DIM_the_end) dragonTick(); // The Ender Dragon (src/dragon.c)
  endFightTick(); // End crystals and the exit portal, in the End only (src/endfight.c)
  PROF_MARK("end");

  // Glide mobs toward their new positions on players' screens
  broadcastMobMovement();
  PROF_MARK("mobmove");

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
