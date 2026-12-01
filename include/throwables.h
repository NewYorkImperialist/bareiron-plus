#ifndef H_THROWABLES
#define H_THROWABLES

#include <stdint.h>

#include "globals.h"

/*
 * bareiron+ player projectiles (src/throwables.c): bows, snowballs, eggs
 * and ender pearls. They fly in mobs.c's projectile slots (projectiles[],
 * with PROJECTILE_PLAYER set and the shooter's player_data index as owner)
 * with the vanilla client's physics, and hit mobs, other players, End
 * crystals (endfight.c) and the dragon (dragon.c).
 */

// Use Item (cs_useItem) with the item in `hand` (0 main, 1 off hand) and
// the exact rotation from the packet. A bow starts drawing, a snowball, egg
// or ender pearl is thrown. Returns true if the item was one of those.
uint8_t useThrowable (PlayerData *player, uint8_t hand, float yaw, float pitch);
// Release Use Item (Player Action 5): fires a drawn bow, if there is one
void releaseBow (PlayerData *player);
// Once per server tick (from tickMobExtras): ends stale bow draws, lets
// players pick up their stuck arrows, times out ender pearl arrivals
void tickThrowables ();
// One vanilla tick (50 ms) of the player's projectile in slot j (from
// mobs.c's tickProjectiles)
void stepPlayerProjectile (int j);
// From the movement handler (main.c) before fall damage: true while an
// ender pearl's teleport is on its way to the player (the fall is reset
// then, like vanilla). feet_y is where the packet puts their feet.
uint8_t pearlTeleportPending (PlayerData *player, int feet_y);
// A player is leaving current_dimension: their bow draw ends and their
// ender pearls in flight are gone
void throwablesPlayerLeft (PlayerData *player);

#endif
