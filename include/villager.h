#ifndef H_VILLAGER
#define H_VILLAGER

#include <stdint.h>

#include "globals.h"

/*
 * bareiron+ level 1 (novice) villagers (src/villager.c). They live in the
 * shared mob slots like the iron golem: when a player comes near a village,
 * the villagers its "villagers" pieces hold appear at their spots (nearest
 * first, a few at a time), with the profession of the job site they'd
 * claim, and leave again once nobody is near (coming back brings the same
 * villagers, with the same trades). Killed ones stay dead while the
 * village is remembered (VILLAGE_DEAD_MEMORY).
 *
 * Per villager, two bytes of the mob's extra state (mobs.c): profession and
 * villager type, spot index and a trade seed. Trades are vanilla's novice
 * offers (src/villager_data.c), two per villager picked from the seed.
 * No restocking, levelling up, breeding, gossip or schedules.
 */

#define MOB_VILLAGER 134
#define VILLAGER_HEALTH 20
// Villagers of one village present at once, mob slots kept free for other
// mobs, how near a spot has to be to a player (blocks, on both axes) and
// how far (Manhattan) the nearest player may get before one leaves
#define VILLAGERS_PER_VILLAGE 8
#define VILLAGER_FREE_SLOTS 4
#define VILLAGER_SPAWN_RANGE 48
#define VILLAGER_DESPAWN_DISTANCE 96
// Animals farther than this from every player (on some axis) give their
// slot to a villager when the slots run short
#define VILLAGER_EVICT_RANGE 64
// Villages whose killed villagers are remembered
#define VILLAGE_DEAD_MEMORY 8
// Villagers stray at most this far from the meeting point
#define VILLAGER_LEASH 48

// The merchant menu (window type and the ID used for it)
#define WINDOW_MERCHANT 19

// A player's view moved to chunk (chunk_x, chunk_z): villagers of a
// village there appear (from spawnMobsInNewChunk)
void spawnVillagers (short chunk_x, short chunk_z);
// Retries spawnVillagers around every player now and then (once a second
// tick, from tickMobExtras)
void tickVillagers (uint8_t second_tick);
// One tick of villager i (from tickSpecialMob)
void tickVillager (int i, uint8_t second_tick, uint32_t r);
// Villager i was put in its slot (onMobSpawned): its state and looks
void villagerSpawned (int i);
// Its looks (villager data, baby) for a player who joins
void sendVillagerMeta (int client_fd, int i);
// Villager i died, or is leaving (too far from everyone)
void villagerDied (int i);
void villagerRemoved (int i);
// Whether villager i is trading with someone (its ambient sound)
uint8_t villagerIsTrading (int i);
// Right-clicking an entity: returns true if it was a villager (handled)
uint8_t villagerInteract (int entity_id, int client_fd, uint8_t hand);

// The merchant screen (packets.c). Whether the player trades right now;
// selecting a trade; a click on the result slot (mode 0 pick up, 1 shift),
// done here with the server's items; after any other click, the result
// slot is worked out again; closing the screen.
uint8_t isTrading (PlayerData *player);
void villagerSelectTrade (PlayerData *player, int index);
void villagerTakeResult (PlayerData *player, uint8_t mode);
void villagerUpdateResult (PlayerData *player);
void villagerCloseTrade (PlayerData *player);

#endif
