#ifndef H_ENDFIGHT
#define H_ENDFIGHT

#include <stdint.h>

#include "globals.h"

/*
 * The End fight (src/endfight.c): the end crystals on the obsidian spikes,
 * the exit portal opening, and the win: End Poem and credits, then back to
 * the Overworld. The spikes and the portal's fountain are terrain
 * (worldgen_end.c). The dragon itself lives elsewhere and uses the crystal
 * and portal functions below.
 *
 * Crystals are numbered like the spikes (0-9, see getEndSpikes) and sit at
 * the spike's (x, height + 1, z) block: the entity at x + 0.5, height + 1,
 * z + 0.5. A destroyed crystal is gone for good: that's saved with the End's
 * block changes (an air block hidden inside its spike), and so is the open
 * portal (its portal blocks and the dragon egg).
 */

#define END_CRYSTAL_COUNT 10
// Crystal i is entity END_CRYSTAL_ENTITY_ID - i (mobs are -2 - i,
// projectiles -32 - i)
#define END_CRYSTAL_ENTITY_ID -100
// Explosion power of a crystal (vanilla: 6)
#define END_CRYSTAL_EXPLOSION_POWER 6.0f

/* -------------------------------------------------------------- hooks */

// Once per server tick while the group is in the End (handleServerTick):
// keeps the fire under the crystals lit, and takes players who step into
// the open exit portal to the credits
void endFightTick (void);
// A player spawned in the End: joined, respawned, arrived with the group,
// or !spawn / !reload (spawnPlayer). Sends them the crystals that are left.
// Does nothing outside of the End.
void endFightPlayerEntered (int client_fd);
// A player attacked an entity (cs_interact). Returns 1 if entity_id is a
// crystal (and destroys it if it's still there): don't treat it as a mob.
// attacker: the player's client_fd, or -1 for no player (that also works
// for projectiles that already know which crystal they hit).
int handleCrystalHit (int entity_id, int attacker);
// Client Status "perform respawn" (cs_clientStatus): a player who was shown
// the credits finished them. Takes the group back to the Overworld (world
// spawn) and returns 1; returns 0 if the player wasn't watching the credits.
int endFightRespawn (PlayerData *player);
// A chunk was just sent to a client (Nether and End chunk data). End
// portal blocks only show when the client makes their block entity, which
// a block update does and chunk data doesn't, so the open exit portal's
// blocks in this chunk are sent again as block updates.
void endFightChunkSent (int client_fd, int chunk_x, int chunk_z);
// Owner commands for testing: "!endportal" opens the exit portal,
// "!endbeam <crystal> [x y z]" sets or clears a crystal's beam.
// Returns 1 if cmd was one of them.
int endFightCommand (int client_fd, const char *cmd);

/* --------------------------------------------------------- projectiles */

// For player projectiles (arrows, snowballs, eggs, ender pearls all destroy
// crystals in vanilla). Where the segment from x0, y0, z0 along dx, dy, dz
// first enters a living crystal's box (2x2x2, grown by `margin` on every
// side; vanilla uses 0.3 for arrows): returns the fraction 0..1 along the
// segment, or -1 if it hits none, and stores that crystal's entity ID.
float endCrystalSegmentHit (float x0, float y0, float z0, float dx, float dy, float dz, float margin, int *entity_id);
// An explosion at cx, cy, cz reaching `radius` blocks (2 * power): every
// living crystal within it blows up (vanilla: any damage does it).
// attacker: the credited player's client_fd, or -1.
void endCrystalsInExplosion (double cx, double cy, double cz, double radius, int attacker);
// The same test, and destroys the crystal it hits (shooter: the player's
// client_fd or -1). Returns 1 if it hit one: the projectile is used up.
int endCrystalProjectileHit (float x0, float y0, float z0, float dx, float dy, float dz, int shooter);

/* -------------------------------------------------------- dragon API */

// The nearest living crystal to x, y, z (the dragon heals from it): its
// number 0-9, and its block in cx, cy, cz (any may be NULL). -1 if all are
// destroyed or the group isn't in the End. No distance limit (vanilla heals
// from crystals within 32 blocks of the dragon's box).
int endCrystalNearest (double x, double y, double z, int *cx, int *cy, int *cz);
// Points a crystal's beam (crystal number 0-9 or its entity ID) at block
// tx, ty, tz, or turns it off (has_target 0). Clients draw the beam from the
// crystal's entity data. Vanilla clients already draw the healing beam from
// the nearest crystal to an ender_dragon entity on their own; this is the
// respawn-style beam. Only sent when it changes.
void setCrystalBeam (int crystal, int has_target, int tx, int ty, int tz);
// Opens the exit portal like vanilla when the dragon dies: rebuilds the
// fountain, fills it with end portal blocks and puts the dragon egg on top.
// Saved as block changes.
void activateExitPortal (void);
uint8_t isExitPortalActive (void);
// How many crystals are left (0-10)
int endCrystalsLeft (void);

// Provided by the dragon: a crystal was destroyed. x, y, z is the crystal's
// block (the explosion was at x + 0.5, y, z + 0.5). endfight.c has an empty
// weak fallback.
void dragonCrystalDestroyed (int x, int y, int z);

#endif
