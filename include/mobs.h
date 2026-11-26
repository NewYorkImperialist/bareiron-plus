#ifndef H_MOBS
#define H_MOBS

#include <stdint.h>

#include "globals.h"

/*
 * bareiron+ hostile mobs and projectiles (src/mobs.c): skeletons, blazes,
 * endermen, arrows and blaze fireballs. The mob loop in procedures.c
 * (handleServerTick) hands these mob types to tickSpecialMob and calls
 * tickMobExtras once per tick for projectiles, burning players and blaze
 * spawners. Damage to players goes through hurtEntity (difficulty scaling,
 * shields, armor, knockback), drops go straight to the killer.
 */

// Entity type IDs (notchian/generated/reports/registries.json)
#define MOB_BLAZE 14
#define MOB_CHICKEN 25
#define MOB_COW 28
#define MOB_ENDERMAN 39
#define MOB_PIG 95
#define MOB_SHEEP 106
#define MOB_SKELETON 110
#define MOB_ZOMBIE 145
#define ENTITY_ARROW 6
#define ENTITY_SMALL_FIREBALL 113

// Walking mobs move one block every WALK_STEP_TICKS ticks (2.5 blocks per
// second). Panicking passive mobs run one block every PANIC_STEP_TICKS ticks
// (5 blocks per second at 10 ticks per second). At 1 tick per second, both
// are 1 tick. Blazes fly at half the walking speed, angry endermen run at
// twice the walking speed.
#define WALK_STEP_TICKS (TICKS_PER_SECOND * 2 / 5 >= 1 ? (uint32_t)(TICKS_PER_SECOND * 2 / 5) : 1)
#define PANIC_STEP_TICKS (TICKS_PER_SECOND >= 4 ? (uint32_t)(TICKS_PER_SECOND / 4) : 1)
#define BLAZE_STEP_TICKS (WALK_STEP_TICKS * 2)
#define ENDERMAN_RUN_STEP_TICKS (WALK_STEP_TICKS >= 2 ? WALK_STEP_TICKS / 2 : 1)

// Health (vanilla: skeleton 20, blaze 20, enderman 40)
#define SKELETON_HEALTH 20
#define BLAZE_HEALTH 20
#define ENDERMAN_HEALTH 40

// Melee damage on normal difficulty, scaled by difficulty like zombies
// (vanilla: blaze 6, enderman 7)
#define BLAZE_ATTACK_DAMAGE 6
#define ENDERMAN_ATTACK_DAMAGE 7
// Arrows hit for ceil(speed * ARROW_BASE_DAMAGE), about 3-4 on normal;
// blaze fireballs for 5 and set the player on fire (both difficulty scaled)
#define ARROW_BASE_DAMAGE 2.0f
#define FIREBALL_DAMAGE 5
// Fire damage taken after a fireball hit, one point per second (vanilla:
// 5 seconds of fire, the first second absorbed by the hit's invulnerability)
#define FIREBALL_BURN_SECONDS 4

// Skeletons keep between SKELETON_MIN_DISTANCE and SKELETON_MAX_DISTANCE
// blocks from their target and shoot every SKELETON_SHOOT_SECONDS (vanilla:
// 2 s, 1 s on hard) while they can see it within SKELETON_RANGE blocks
#define SKELETON_MIN_DISTANCE 4
#define SKELETON_MAX_DISTANCE 12
#define SKELETON_RANGE 15
#define SKELETON_SHOOT_SECONDS 2.0f

// Blazes start a volley (charge, then 3 fireballs 0.3 s apart) every
// BLAZE_VOLLEY_SECONDS at players they see within BLAZE_RANGE blocks
// (vanilla: about 9 s, 48 blocks)
#define BLAZE_VOLLEY_SECONDS 4.0f
#define BLAZE_CHARGE_SECONDS 1.0f
#define BLAZE_SHOT_GAP_SECONDS 0.3f
#define BLAZE_RANGE 24
// Fortress spawners make a blaze every BLAZE_SPAWN_SECONDS while a player is
// within BLAZE_SPAWNER_RANGE blocks, until BLAZES_PER_SPAWNER are around
#define BLAZE_SPAWN_SECONDS 4
#define BLAZE_SPAWNER_RANGE 16
#define BLAZES_PER_SPAWNER 3

// Endermen get angry when hit or stared at (ENDERMAN_STARE_ANGER), stay
// angry for ENDERMAN_ANGER_SECONDS after the last provocation, teleport
// away from a hit one time in ENDERMAN_TELEPORT_ON_HIT, and teleport toward
// a target more than 16 blocks away
#define ENDERMAN_STARE_ANGER 1
#define ENDERMAN_ANGER_SECONDS 30
#define ENDERMAN_TELEPORT_ON_HIT 3

// Spawning in newly loaded chunks (see spawnMobsInNewChunk). Out of 16:
// how many night-time Overworld hostile spawns are endermen (if there's
// room); out of 4: how many new warped forest chunks get an enderman.
// Soul sand valleys get skeletons like vanilla if NETHER_SKELETONS is set.
#define OVERWORLD_ENDERMAN_CHANCE 1
#define WARPED_FOREST_ENDERMAN_CHANCE 2
#define NETHER_SKELETONS 1

// Projectiles in flight at once (8 is plenty for a few skeletons and
// blazes), how long arrows stay stuck in a block, and how long any
// projectile may fly before it's removed
#define MAX_PROJECTILES 8
#define ARROW_STUCK_SECONDS 2.0f
#define PROJECTILE_MAX_SECONDS 5.0f
// Projectiles are entity IDs PROJECTILE_ENTITY_ID - index (mobs use -2 - i)
#define PROJECTILE_ENTITY_ID -32

// Whether a mob can be in this block: no collision (air, fluids, plants,
// torches...). Fluids and fire are checked separately where it matters.
uint8_t isMobPassable (uint8_t block);
// Whether nothing solid is on the straight line between two points
uint8_t hasLineOfSight (float x0, float y0, float z0, float x1, float y1, float z1);

// Mob types handled here (skeleton, blaze, enderman)
uint8_t isSpecialMob (uint8_t type);
// Zombies and skeletons burn in the Overworld's daylight
uint8_t burnsInDaylight (uint8_t type);
// Runs one tick of a skeleton, blaze or enderman (every tick while it's
// alive); r is the mob's random number for this tick
void tickSpecialMob (int i, uint8_t second_tick, uint32_t r);
// Projectiles, burning players and blaze spawners, once per tick
void tickMobExtras (uint8_t second_tick);
// Clears projectiles, burning players and per-mob state (dimension change)
void resetMobExtras ();

// Moves a walking mob one block toward new_x/new_z if the way is clear,
// climbing or dropping one block, facing `yaw` (plus a little jitter from
// r). `toward` breaks ties for blocked diagonal moves. Returns whether it
// moved. Endermen need 3 blocks of room, other mobs 2.
uint8_t moveMob (int i, short new_x, short new_z, uint8_t yaw, uint32_t r, PlayerData *toward);

// Per-mob hooks, called from procedures.c
void onMobSpawned (int i, uint8_t health);
// Damage the mob doesn't take at all (fire and lava for blazes)
uint8_t isMobImmune (int i, uint8_t damage_type);
// Takes damage from a mob's extra health (above the 31 MobData holds)
// first, returns what's left for MobData
uint8_t absorbMobDamage (int i, uint8_t damage);
// A mob survived a hit. Endermen get angry and may teleport; returns true
// if the mob teleported (no knockback then)
uint8_t onMobHurt (int i, PlayerData *attacker);
// Equipment and metadata a player joining the game needs to see for mob i
void sendMobExtras (int client_fd, int i);
// How far a mob's rendered position glides per tick
float mobGlideStep (int i);

// A projectile in flight, for tests: type is ENTITY_ARROW or
// ENTITY_SMALL_FIREBALL, owner a mob index (or -1), velocity in blocks per
// vanilla tick (50 ms) like the client simulates. Returns its slot or -1.
int spawnProjectile (uint8_t type, int owner, float x, float y, float z, float vx, float vy, float vz);
typedef struct {
  float x, y, z;    // Position (bottom center, like the client's)
  float vx, vy, vz; // Velocity, blocks per vanilla tick
  uint8_t type;     // 0 (free), ENTITY_ARROW or ENTITY_SMALL_FIREBALL
  uint8_t ticks;    // Server ticks left before it's removed
  int8_t owner;     // Mob index of the shooter, or -1
  uint8_t flags;    // PROJECTILE_STUCK, PROJECTILE_FRESH
} Projectile;
#define PROJECTILE_STUCK 0x01 // An arrow in a block, waiting to be removed
#define PROJECTILE_FRESH 0x02 // Spawned this tick, moves from the next one
extern Projectile projectiles[MAX_PROJECTILES];

// Sets a player on fire for this many seconds (one damage per second);
// water puts it out
void setPlayerOnFire (PlayerData *player, uint8_t seconds);
uint8_t playerFireSeconds (PlayerData *player);

// Mob spawning when a player's view moves to new chunks (from the movement
// handler in main.c): passive mobs by day and zombies, skeletons and the
// odd enderman by night or underground in the Overworld, endermen in the
// Nether's warped forests (and skeletons in soul sand valleys). chunk_x/z
// is the player's new chunk, dx/dz the direction they moved, y their feet.
void spawnMobsInNewChunk (short chunk_x, short chunk_z, short dx, short dz, int y);

// Mob render helpers (procedures.c)
void getMobRenderPos (int i, float *x, float *y, float *z);
void setMobYaw (int i, uint8_t yaw);
void snapMobRender (int i);
uint8_t isPassiveMob (uint8_t type);
// Hurts an entity with something flying in direction dir_x, dir_z (a
// projectile): shields and knockback go by that instead of the attacker's
// position. Returns false if a shield blocked it.
uint8_t hurtEntityFrom (int entity_id, int attacker_id, uint8_t damage_type, uint8_t damage, float dir_x, float dir_z);

#endif
