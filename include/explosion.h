#ifndef H_EXPLOSION
#define H_EXPLOSION

#include <stdint.h>

#include "globals.h"

/*
 * Explosions (src/explosion.c): one function for creepers, primed TNT, beds
 * used outside the Overworld and End crystals. It follows vanilla 1.21's
 * ServerExplosion:
 *
 *  - 1352 rays from the centre (the surface of a 16x16x16 grid), each with
 *    power * (0.7..1.3) intensity, losing 0.225 per 0.3-block step plus
 *    (blast resistance + 0.3) * 0.3 in each non-air block; every block a
 *    ray reaches with intensity left is blown up. The blocks within 7 of
 *    the centre are looked up once (cached in chunk_section, no heap, no
 *    stack); rays stop at that edge, which only matters past power 4.
 *  - Players, mobs, End crystals and the Ender Dragon within 2 * power
 *    take ((e * e + e) / 2 * 7 * 2 * power + 1) damage, where
 *    e = (1 - distance / (2 * power)) * exposure, scaled by difficulty for
 *    players; players are pushed by e blocks per tick (in the Explode
 *    packet, which everyone within 64 blocks gets for the particles and
 *    the sound).
 *  - Broken blocks: one Update Section Blocks packet per chunk section
 *    (single Block Updates for VM terrain proxy connections, whose proxy
 *    only mirrors those), drops with chance 1 / power (EXPLODE_DECAY) or
 *    always, TNT in the blast primed with a short fuse, chests drop their
 *    contents, fires for beds (EXPLODE_FIRE). Fewer or no blocks break
 *    when block change storage is nearly full; entities are still hurt.
 *
 * An explosion set off by another one (a crystal in the blast) runs right
 * after it, up to EXPLOSION_QUEUE of them.
 */

#define EXPLODE_BREAK 0x01 // Breaks blocks
#define EXPLODE_DECAY 0x02 // A broken block drops its item 1 time in `power` (else always)
#define EXPLODE_FIRE 0x04  // Sets fires on 1 in 3 blown-up spots (beds)

// Vanilla powers
#define CREEPER_EXPLOSION_POWER 3.0f
#define TNT_EXPLOSION_POWER 4.0f
#define BED_EXPLOSION_POWER 5.0f

// Primed TNT entities at once (more TNT in a blast stays a block), their
// fuse in vanilla ticks (80 = 4 s) and their entity IDs (TNT_ENTITY_ID - i)
#define MAX_PRIMED_TNT 4
#define TNT_FUSE_TICKS 80
#define TNT_ENTITY_ID -400
// Explosions from primed TNT per server tick at most (the rest wait a tick)
#define TNT_EXPLOSIONS_PER_TICK 2

// Block change entries an explosion leaves free for players
#define EXPLOSION_SPARE_CHANGES 128

/*
 * An explosion of `power` at x, y, z. damage_type: D_explosion,
 * D_player_explosion or D_bad_respawn_point. source_mob: the mob index of
 * the creeper that blew up (it isn't hurt, and death messages name it), or
 * -1. source_player: the player who lit the TNT (death messages, kill
 * credit), or NULL.
 */
void explode (double x, double y, double z, float power, uint8_t flags, uint8_t damage_type, int source_mob, PlayerData *source_player);

// Primes the TNT block at x, y, z (removes it, spawns a primed TNT entity).
// fuse in vanilla ticks; igniter may be NULL. Returns 0 if there was no
// TNT there or no free entity slot (the block stays).
uint8_t primeTnt (short x, uint8_t y, short z, uint8_t fuse, PlayerData *igniter);
// Primed TNT in current_dimension, once per server tick per loaded
// dimension (does nothing when there's none)
extern uint8_t primed_tnt_count;
void tickPrimedTnt (void);
// Shows current_dimension's primed TNT to a player who just arrived there
void sendPrimedTntTo (int client_fd);
// current_dimension is unloaded: its primed TNT is gone
void resetExplosions (void);

// Vanilla blast resistance of a block
float blastResistance (block_t block);
// The share (0, 1/3, 2/3 or 1) of an entity `height` tall standing at x, y,
// z (bottom centre) that sees the explosion centre cx, cy, cz (vanilla
// getSeenPercent, with 3 points up the middle)
float explosionExposure (double cx, double cy, double cz, float x, float y, float z, float height);

#endif
