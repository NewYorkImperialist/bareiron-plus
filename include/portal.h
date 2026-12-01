#ifndef H_PORTAL
#define H_PORTAL

#include <stdint.h>

#include "globals.h"

/*
 * Getting to the Nether (src/portal.c): fire and flint and steel, buckets,
 * lava and water meeting, and Nether portals. Standing in a portal takes the
 * whole group between the Overworld and the Nether (see dimension.c), into
 * a portal on the other side, found or built like vanilla.
 */

// Inside of a portal frame, in blocks (vanilla: 2 to 21 wide, 3 to 21 tall)
#define PORTAL_MIN_WIDTH 2
#define PORTAL_MAX_WIDTH 21
#define PORTAL_MIN_HEIGHT 3
#define PORTAL_MAX_HEIGHT 21

// How long a player stands in a portal before it takes everyone (vanilla:
// 80 ticks in survival)
#define PORTAL_TRAVEL_SECONDS 4

// How far from the scaled-down/up position a portal on the other side is
// looked for, in blocks (vanilla: 16 in the Nether, 128 in the Overworld)
#define PORTAL_SEARCH_NETHER 16
#define PORTAL_SEARCH_OVERWORLD 128

// How long fire burns on blocks other than netherrack and magma, in seconds
// (a random time between the two)
#define FIRE_BURN_MIN_SECONDS 4
#define FIRE_BURN_MAX_SECONDS 7

// The inside of an obsidian frame
typedef struct {
  short x, z;   // Lowest corner of the inside
  uint8_t y;
  uint8_t axis; // 0: the frame runs along X (B_nether_portal), 1: along Z
  uint8_t width, height;
  uint16_t portal_blocks; // Portal blocks already inside
} PortalFrame;

// Looks for a frame (vanilla PortalShape) whose inside contains the empty
// spot x, y, z, running along the given axis. Returns 1 if there is one.
uint8_t findPortalFrame (int x, int y, int z, uint8_t axis, PortalFrame *frame);

// Fills an empty frame around x, y, z with portal blocks (X axis first, like
// vanilla). Only in the Overworld and the Nether. Returns 1 if it did.
uint8_t lightPortal (int x, int y, int z);

// A block was broken at x, y, z (it was `block`). If it was part of a
// portal's frame or the portal itself, the portal goes out.
void portalBlockBroken (short x, uint8_t y, short z, block_t block);

// Use Item On with flint and steel: lights a fire or a portal on the
// clicked face of x, y, z
void useFlintAndSteel (PlayerData *player, short x, short y, short z, uint8_t face);

// Use Item On just arrived: remembers where it hit, so the Use Item the
// client sends right after (buckets) aims exactly
void noteUseItemOn (PlayerData *player, int x, int y, int z, uint8_t face, float cursor_x, float cursor_y, float cursor_z, int sequence);

// Use Item in the main hand with yaw/pitch from the packet. If the held item
// is a bucket, picks up or places a fluid where the player looks and returns
// 1; otherwise returns 0.
uint8_t useBucket (PlayerData *player, float yaw, float pitch, int sequence);

// Lava `lava` at x, y, z with water above or beside it turns into obsidian
// (a source) or cobblestone. Returns 1 if it did.
uint8_t hardenLava (short x, uint8_t y, short z, block_t lava);
// Lava flowing down into the water at x, y, z: the water turns into stone
void lavaOntoWater (short x, uint8_t y, short z);

// Every server tick, for each player in the game (in their dimension): the
// portal timer and trips, and burning in fire. Returns 1 if the rest of
// this tick's work for the player should be skipped (they went through a
// portal, or were disconnected).
uint8_t tickPlayerPortal (PlayerData *player);
// Once per server tick per loaded dimension: current_dimension's fires burn out
void tickFires ();

// Takes a player through the portal they stand in, if any (nobody else
// moves). Returns 0 if they changed dimension.
int travelThroughPortal (PlayerData *leader);

#endif
