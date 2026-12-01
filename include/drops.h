#ifndef H_DROPS
#define H_DROPS

#include <stdint.h>
#include "globals.h"

/*
 * Dropped items (Q, Ctrl+Q, dragging an item out of the inventory).
 * They fall, land, and are picked up by whoever walks over them. Each is
 * an item entity with ID DROP_ENTITY_ID - index. Only MAX_DROPS exist at
 * once: a new drop past that replaces the oldest. Drops stay in their
 * dimension and reappear when the group comes back.
 * Without keepInventory a death drops up to 46 stacks (41 slots, the
 * crafting grid, the cursor), so there's room for more. Each slot is 36
 * bytes of RAM.
 */
#if KEEP_INVENTORY
#define MAX_DROPS 24
#else
#define MAX_DROPS 64
#endif
#define DROP_ENTITY_ID -200
// Vanilla: 40 ticks (2 s) before a thrown item can be picked up, gone after 5 min
#define DROP_PICKUP_DELAY_S 2
#define DROP_DESPAWN_S 300
// Vanilla: items from broken blocks can be picked up after 10 ticks (0.5 s)
#define DROP_MINED_PICKUP_DELAY_TICKS (TICKS_PER_SECOND / 2)
// Drops only age and move in chunks this close to a player (vanilla
// server.properties simulation-distance, 10 chunks)
#define DROP_SIMULATION_CHUNKS 10

// Throws count of item from the player's eyes in the direction they look
void dropItemFromPlayer (PlayerData *player, uint16_t item, uint8_t count);
// A dead player's item (vanilla Player.drop from dropAllDeathLoot): from
// their eyes, scattered in a random direction if scatter is set (the
// inventory), otherwise thrown where they look (the crafting grid and the
// cursor). It never replaces another drop: with every slot taken it stacks
// onto drops of the same item nearby, and returns how many didn't fit.
uint8_t dropItemOnDeath (PlayerData *player, uint16_t item, uint8_t count, uint8_t scatter);
// Drops what a broken block gives at x, y, z (merging with a drop of the
// same item next to it). Returns 0 if every drop slot is taken: the caller
// then gives the item to the player directly, so nothing is lost.
uint8_t dropItemFromBlock (short x, uint8_t y, short z, uint16_t item, uint8_t count);
// Throws count of item from (x, y, z) at (vx, vy, vz) blocks per vanilla
// tick, like a mob tossing it (piglins' barter loot); anyone can pick it up
// after pickup_ticks server ticks. Past MAX_DROPS it replaces the oldest.
void dropItemThrown (float x, float y, float z, float vx, float vy, float vz, uint16_t item, uint8_t count, uint8_t pickup_ticks);
// The nearest drop of item at most range blocks away sideways and 3 up or
// down from (x, y, z): its slot (or -1) and position; *ready is set if
// its pickup delay is over
int findDropNear (float x, float y, float z, uint16_t item, float range, float *ox, float *oy, float *oz, uint8_t *ready);
// Entity collector_id takes one item from drop j (pickup animation)
void takeOneFromDrop (int j, int collector_id);
// An item entity at x, y, z (vanilla's new ItemEntity: a little random
// hop, no pickup delay), e.g. an eye of ender that survived its flight.
// Returns 0 if every drop slot is taken.
uint8_t dropItemAt (float x, float y, float z, uint16_t item, uint8_t count);
// Falling, pickup and despawning, once per server tick
void tickDrops ();
// Shows this dimension's drops to a client (joining, or after a dimension change)
void sendDropsTo (int client_fd);

#endif
