#ifndef H_PROCEDURES
#define H_PROCEDURES

#include <unistd.h>

#include "globals.h"
#include "registries.h"

extern int client_states[MAX_PLAYERS * 2];

// Game rules owners can change at runtime (DIFFICULTY, KEEP_INVENTORY, TOOLS_BREAK)
extern uint8_t difficulty;
extern uint8_t keep_inventory;
extern uint8_t tools_break;

void setClientState (int client_fd, int new_state);
int getClientState (int client_fd);
int getClientIndex (int client_fd);
// Whether this client can be sent play packets (not logging in or configuring)
uint8_t isInPlayState (int client_fd);
#ifdef ENABLE_CACTUS_DAMAGE
extern uint8_t hitbox_reach[MAX_PLAYERS];
#endif
// Whether the player in slot i can be sent play packets and is in dimension
// `dim`: who gets the block, entity and sound packets of that dimension
uint8_t seesDimension (int i, uint8_t dim);
// The same for current_dimension
#define seesHere(i) seesDimension(i, current_dimension)

void resetPlayerData (PlayerData *player);
void respawnPlayer (PlayerData *player);
// Whether the player is allowed to fly (!fly, or ENABLE_PLAYER_FLIGHT)
uint8_t playerMayFly (PlayerData *player);
// Turns !fly flight on or off and returns the new state
uint8_t togglePlayerFlight (PlayerData *player);
// The client reported starting or stopping flight (Player Abilities)
void setPlayerFlying (PlayerData *player, uint8_t flying);
int reservePlayerData (int client_fd, uint8_t *uuid, char* name);
int getPlayerData (int client_fd, PlayerData **output);
PlayerData *getPlayerByName (int start_offset, int end_offset, uint8_t *buffer);
void handlePlayerDisconnect (int client_fd);
void handlePlayerJoin (PlayerData* player);
// A coordinate in 1/4096 block, rounded like vanilla's relative moves
int32_t packetCoord (double v);
// Player movement broadcasts (relative moves, see procedures.c): the
// next one of this player (-1: everyone) is a full position sync
void resyncPlayerEntity (int client_fd);
void broadcastPlayerMovement (PlayerData *player, uint8_t has_pos, uint8_t has_rot, double x, double y, double z, float yaw, float pitch);
// Sends a player's held items and armor to everyone else (Set Equipment)
void broadcastEquipment (PlayerData *player);
void disconnectClient (int *client_fd, int cause);
// Nonzero while disconnectClient runs (it tells the others, which can stall)
extern uint8_t disconnect_depth;
// Returns how many items didn't fit
int givePlayerItem (PlayerData *player, uint16_t item, uint8_t count);
int givePlayerItemEx (PlayerData *player, uint16_t item, uint8_t count, uint8_t quiet);
// Crafting grid / furnace and cursor items back to the inventory (or closes the open chest)
void returnCraftingItems (PlayerData *player);
void spawnPlayer (PlayerData *player);
void recenterChunks (PlayerData *player, short new_x, short new_z);
int sendNextChunk (PlayerData *player);
void stopChunkQueue (int client_fd);
extern uint8_t terrain_proxy_enabled;
extern uint8_t terrain_proxy_wait;
void waitForTerrainProxy (void);
void offerTerrainToProxy (int client_fd);
void setTerrainProxied (int client_fd, uint8_t on);
uint8_t isTerrainProxied (int client_fd);
void registerClientSlots (int *slots);

void broadcastPlayerMetadata (PlayerData *player);
void broadcastMobMetadata (int client_fd, int entity_id);

uint8_t serverSlotToClientSlot (int window_id, uint8_t slot);
uint8_t clientSlotToServerSlot (int window_id, uint8_t slot);

block_t getBlockChange (short x, uint8_t y, short z);
uint8_t markNaturalBlock (short x, uint8_t y, short z);
uint8_t makeBlockChange (short x, uint8_t y, short z, block_t block);
uint8_t storeBlockChange (short x, uint8_t y, short z, block_t block);

uint8_t isInstantlyMined (PlayerData *player, block_t block);
uint8_t isColumnBlock (block_t block);
uint8_t isPassableBlock (block_t block);
uint8_t isPassableSpawnBlock (block_t block);
uint8_t isReplaceableBlock (block_t block);
uint32_t isCompostItem (uint16_t item);
uint8_t getItemStackSize (uint16_t item);

uint16_t getMiningResult (uint16_t held_item, block_t block);
// How many of the item getMiningResult returned the block drops
uint8_t getMiningCount (uint16_t item, block_t block);
// Turns ice that was just broken into water, like vanilla
void meltBrokenIce (short x, uint8_t y, short z);
void bumpToolDurability (PlayerData *player);
void handlePlayerAction (PlayerData *player, int action, short x, short y, short z);
// hand: 0 main hand, 1 off hand; face 255: used on nothing
void handlePlayerUseItem (PlayerData *player, uint8_t hand, short x, short y, short z, uint8_t face);

// Lava blocks: the source, levels 2, 4 and 6 (B_lava + 1 to 3), and the
// odd levels that only lava in the Nether flows with. Water is B_water to
// B_water + 7 (source, levels 1 to 7).
static inline uint8_t isLavaId (block_t block) {
  return (block >= B_lava && block < B_lava + 4) ||
    block == B_lava_1 || block == B_lava_3 || block == B_lava_5 || block == B_lava_7;
}

// Torches on a wall: B_wall_torch (pointing north, away from a wall to its
// south), then _south, _west and _east
static inline uint8_t isWallTorch (block_t block) {
  return block >= B_wall_torch && block <= B_wall_torch_east;
}
static inline uint8_t isTorchBlock (block_t block) {
  return block == B_torch || isWallTorch(block);
}
// Glass panes and iron bars: 1 for a glass pane, 2 for iron bars, else 0
uint8_t paneKind (block_t block);
// The glass pane or iron bars `block` joined to the sides in `mask` (bit 1
// north, 2 east, 4 south, 8 west)
block_t paneWithMask (block_t block, int mask);
// The sides a pane or bars at x, y, z join (vanilla IronBarsBlock.attachsTo)
int paneMaskAt (int x, int y, int z);
// x, y, z changed: glass panes and iron bars next to it join or leave it
void updatePanesAround (short x, uint8_t y, short z);
// A chest was placed or broken at x, y, z: its row pairs up again
void refreshChestRow (short x, uint8_t y, short z);
// Whether a torch can hang on this block's side (a full, solid face)
uint8_t isSturdyBlock (block_t block);

// Fluid at x, y, z (the given block) got an update from a neighbor: lava
// touching water hardens, other fluid schedules a flow tick
void checkFluidUpdate (short x, uint8_t y, short z, block_t block);
// The block at x, y, z just changed: updates the fluid there and around it
void updateFluidsAround (short x, uint8_t y, short z);
// Runs current_dimension's fluid flow ticks that are due (from
// handleServerTick, for each loaded dimension)
void tickFluids (void);

void spawnMob (uint8_t type, short x, uint8_t y, short z, uint8_t health);
// Mob spawning when a player's view moves to new chunks (src/mobs.c)
void spawnMobsInNewChunk (short chunk_x, short chunk_z, short dx, short dz, int y);
// Clears what moves in current_dimension (mobs, projectiles, primed TNT,
// falling blocks, fluid flow), without telling anyone: it's being unloaded
void removeDimensionEntities ();
// A player is leaving current_dimension for another: the others there stop
// seeing them, and they stop sleeping, drawing a bow and so on
void playerLeavesDimension (PlayerData *player);
// Shows a player who just arrived in their dimension (current_dimension)
// who and what is there: other players, mobs, drops, primed TNT
void sendDimensionEntitiesTo (PlayerData *player);
void interactEntity (int entity_id, int interactor_id);
void hurtEntity (int entity_id, int attacker_id, uint8_t damage_type, uint8_t damage);
// Hurts an entity with a player's projectile flying along dir_x, dir_z:
// no melee damage rules, no difficulty scaling, shields and knockback by
// that direction, mob drops and death messages credit the shooter (may be
// NULL). Returns false if a shield blocked it.
uint8_t hurtEntityShot (int entity_id, PlayerData *shooter, uint8_t damage_type, uint8_t damage, float dir_x, float dir_z);
// Hurts an entity with an explosion (src/explosion.c): `amount` health
// points as a float, scaled by difficulty for players whoever caused it,
// shields by the direction dir_x, dir_z the blast travels; no melee
// knockback (the Explode packet pushes players), a mob is pushed a block
// that way if `push`. attacker_id: the creeper's entity ID or -1; source:
// the player credited (lit the TNT), or NULL. Returns false if a shield
// blocked it.
uint8_t hurtEntityExplosion (int entity_id, int attacker_id, PlayerData *source, uint8_t damage_type, float amount, float dir_x, float dir_z, uint8_t push);
// Removes mob i at once, no death animation (a creeper that blew up)
void removeMob (int i);
// Whether a player is sent block updates now
uint8_t playerGetsBlockUpdates (PlayerData *player);
// A broken door or bed half takes its other half with it (no drop)
void breakOtherHalf (short x, uint8_t y, short z, block_t block);
// The other half of a door or bed: its offset, and whether this half drops
// nothing when broken (upper door halves, bed heads). 0 if b isn't one.
uint8_t pairedHalfOf (block_t b, int *dx, int *dy, int *dz, uint8_t *dropless);
uint8_t isBedBlock (block_t b);
// The chest at x, y, z is about to break: its items drop where it is
void dropChestContents (short x, uint8_t y, short z);
// The player switched hotbar slots: restarts the attack cooldown and sends
// the new attack speed (from the end of cs_setHeldItem)
void syncAttackSpeed (PlayerData *player);
// Sends the attack speed, armor and armor toughness attributes for what
// the player holds and wears (spawning, closing an inventory screen)
void syncCombatAttributes (PlayerData *player);
void updatePlayerMotion (int client_fd, uint8_t has_y, double y, uint8_t on_ground);
extern float fall_peak[MAX_PLAYERS];
void invalidateFallPeak (int client_fd);
void getPlayerExactMotion (PlayerData *player, float *x, float *y, float *z, float *mx, float *my, float *mz);
uint8_t startBlocking (PlayerData *player, uint8_t hand);
void stopBlocking (PlayerData *player, int hand);
void handleServerTick (int64_t time_since_last_tick);

void broadcastChestUpdate (int origin_fd, uint8_t *storage_ptr, uint16_t item, uint8_t count, uint8_t slot);

ssize_t writeEntityData (int client_fd, EntityData *data);

int sizeEntityData (EntityData *data);
int sizeEntityMetadata (EntityData *metadata, size_t length);

// Sleeping (procedures.c): whether a player is in bed, and getting up
uint8_t isPlayerSleeping (PlayerData *player);
void leaveBed (PlayerData *player);

#endif
