#ifndef H_PROCEDURES
#define H_PROCEDURES

#include <unistd.h>

#include "globals.h"

extern int client_states[MAX_PLAYERS * 2];

// Game rules owners can change at runtime (DIFFICULTY, KEEP_INVENTORY)
extern uint8_t difficulty;
extern uint8_t keep_inventory;

void setClientState (int client_fd, int new_state);
int getClientState (int client_fd);
int getClientIndex (int client_fd);
// Whether this client can be sent play packets (not logging in or configuring)
uint8_t isInPlayState (int client_fd);

void resetPlayerData (PlayerData *player);
void respawnPlayer (PlayerData *player);
int reservePlayerData (int client_fd, uint8_t *uuid, char* name);
int getPlayerData (int client_fd, PlayerData **output);
PlayerData *getPlayerByName (int start_offset, int end_offset, uint8_t *buffer);
void handlePlayerDisconnect (int client_fd);
void handlePlayerJoin (PlayerData* player);
void disconnectClient (int *client_fd, int cause);
int givePlayerItem (PlayerData *player, uint16_t item, uint8_t count);
void spawnPlayer (PlayerData *player);
void recenterChunks (PlayerData *player, short new_x, short new_z);
int sendNextChunk (PlayerData *player);
void stopChunkQueue (int client_fd);
void registerClientSlots (int *slots);

void broadcastPlayerMetadata (PlayerData *player);
void broadcastMobMetadata (int client_fd, int entity_id);

uint8_t serverSlotToClientSlot (int window_id, uint8_t slot);
uint8_t clientSlotToServerSlot (int window_id, uint8_t slot);

uint8_t getBlockChange (short x, uint8_t y, short z);
uint8_t makeBlockChange (short x, uint8_t y, short z, uint8_t block);
uint8_t storeBlockChange (short x, uint8_t y, short z, uint8_t block);

uint8_t isInstantlyMined (PlayerData *player, uint8_t block);
uint8_t isColumnBlock (uint8_t block);
uint8_t isPassableBlock (uint8_t block);
uint8_t isPassableSpawnBlock (uint8_t block);
uint8_t isReplaceableBlock (uint8_t block);
uint32_t isCompostItem (uint16_t item);
uint8_t getItemStackSize (uint16_t item);

uint16_t getMiningResult (uint16_t held_item, uint8_t block);
void bumpToolDurability (PlayerData *player);
void handlePlayerAction (PlayerData *player, int action, short x, short y, short z);
void handlePlayerUseItem (PlayerData *player, short x, short y, short z, uint8_t face);

void checkFluidUpdate (short x, uint8_t y, short z, uint8_t block);

void spawnMob (uint8_t type, short x, uint8_t y, short z, uint8_t health);
// Mob spawning when a player's view moves to new chunks (src/mobs.c)
void spawnMobsInNewChunk (short chunk_x, short chunk_z, short dx, short dz, int y);
void removeAllMobs ();
void interactEntity (int entity_id, int interactor_id);
void hurtEntity (int entity_id, int attacker_id, uint8_t damage_type, uint8_t damage);
void updatePlayerMotion (int client_fd, uint8_t has_y, double y, uint8_t on_ground);
uint8_t startBlocking (PlayerData *player, uint8_t hand);
void stopBlocking (PlayerData *player, int hand);
void handleServerTick (int64_t time_since_last_tick);

void broadcastChestUpdate (int origin_fd, uint8_t *storage_ptr, uint16_t item, uint8_t count, uint8_t slot);

ssize_t writeEntityData (int client_fd, EntityData *data);

int sizeEntityData (EntityData *data);
int sizeEntityMetadata (EntityData *metadata, size_t length);

#endif
