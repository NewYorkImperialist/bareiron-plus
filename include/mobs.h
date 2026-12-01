#ifndef H_MOBS
#define H_MOBS

#include <stdint.h>

#include "globals.h"

/*
 * bareiron+ hostile mobs and projectiles (src/mobs.c): skeletons, blazes,
 * endermen, creepers, spiders, arrows and blaze fireballs. The mob loop in procedures.c
 * (handleServerTick) hands these mob types to tickSpecialMob and calls
 * tickMobExtras once per tick for projectiles, burning players and blaze
 * spawners. Damage to players goes through hurtEntity (difficulty scaling,
 * shields, armor, knockback), drops go straight to the killer.
 */

// Entity type IDs (notchian/generated/reports/registries.json)
#define MOB_BLAZE 14
#define MOB_CHICKEN 25
#define MOB_COW 28
#define MOB_CREEPER 30
#define MOB_ENDERMAN 39
#define MOB_IRON_GOLEM 68
#define MOB_PIG 95
#define MOB_PIGLIN 96
#define MOB_SHEEP 106
#define MOB_SKELETON 110
#define MOB_SPIDER 119
#define MOB_ZOMBIE 145
#define MOB_WITHER_SKELETON 141
#define MOB_ZOMBIFIED_PIGLIN 148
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
// Spiders are a fifth faster than walking mobs (vanilla speed 0.3 vs 0.25)
#define SPIDER_STEP_TICKS (WALK_STEP_TICKS * 4 / 5 >= 1 ? (uint32_t)(WALK_STEP_TICKS * 4 / 5) : 1)

// Health (vanilla: skeleton 20, blaze 20, enderman 40)
#define SKELETON_HEALTH 20
#define BLAZE_HEALTH 20
#define ENDERMAN_HEALTH 40
// Creepers and spiders (vanilla: 20 and 16 health, spiders bite for 2,
// both notice players within 16 blocks)
#define CREEPER_HEALTH 20
#define SPIDER_HEALTH 16
#define SPIDER_ATTACK_DAMAGE 2
#define CREEPER_FOLLOW_RANGE 16
#define SPIDER_FOLLOW_RANGE 16
// A creeper swells for this many vanilla ticks (1.5 s) once a player it
// sees is within 3 blocks, and deflates when they're past 7 or out of sight
#define CREEPER_SWELL_TICKS 30
// A spider that was hit stays after the player this long (in the light it
// may lose interest sooner, like vanilla)
#define SPIDER_ANGER_SECONDS 30
// Iron golems (vanilla: 100 health; hits for 7.5 to 22.5 on normal, here
// GOLEM_DAMAGE_MIN to GOLEM_DAMAGE_MAX before difficulty scaling)
#define IRON_GOLEM_HEALTH 100
#define GOLEM_DAMAGE_MIN 7
#define GOLEM_DAMAGE_MAX 21
// Golems stay angry at a player this long after the last hit, and go after
// zombies and skeletons within GOLEM_HUNT_RANGE blocks
#define GOLEM_ANGER_SECONDS 30
#define GOLEM_HUNT_RANGE 16
// Villages whose golem has spawned are remembered (not respawned) until
// this many other villages have had theirs
#define GOLEM_VILLAGE_MEMORY 8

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
// Vanilla (BlazeAttackGoal): charges for 60 ticks, fires 3 shots 6 ticks
// apart, then rests 100 ticks: a volley every 8.6 s, with a 3 s warning
#define BLAZE_VOLLEY_SECONDS 8.6f
#define BLAZE_CHARGE_SECONDS 3.0f
#define BLAZE_SHOT_GAP_SECONDS 0.3f
#define BLAZE_RANGE 24
// Fortress spawners (vanilla's spawner defaults): active while a player is
// within BLAZE_SPAWNER_RANGE blocks, a wave of BLAZE_SPAWNER_COUNT tries
// within BLAZE_SPAWNER_SPREAD blocks every 10 to 40 s, none while
// BLAZE_SPAWNER_MAX_NEARBY blazes are around
#define BLAZE_SPAWNER_RANGE 16
#define BLAZE_SPAWNER_COUNT 4
#define BLAZE_SPAWNER_SPREAD 4
#define BLAZE_SPAWNER_MAX_NEARBY 6
// Blazes keep near their fortress's spawners: idle ones drift back past
// BLAZE_LEASH blocks, chasing ones don't follow past BLAZE_LEASH_CHASE
#define BLAZE_LEASH 10
#define BLAZE_LEASH_CHASE 18

// Endermen get angry when hit or stared at (ENDERMAN_STARE_ANGER), stay
// angry for ENDERMAN_ANGER_SECONDS after the last provocation, teleport
// away from a hit one time in ENDERMAN_TELEPORT_ON_HIT, and teleport toward
// a target more than 16 blocks away
#define ENDERMAN_STARE_ANGER 1
#define ENDERMAN_ANGER_SECONDS 30
#define ENDERMAN_TELEPORT_ON_HIT 0

// Spawning in newly loaded chunks (see spawnMobsInNewChunk). Out of 16:
// how many night-time Overworld hostile spawns are endermen (if there's
// room); out of 4: how many new warped forest chunks get an enderman.
// Soul sand valleys get skeletons like vanilla if NETHER_SKELETONS is set.
#define OVERWORLD_ENDERMAN_CHANCE 1
#define WARPED_FOREST_ENDERMAN_CHANCE 2
#define NETHER_SKELETONS 1
// Out of 4: new chunks inside a fortress piece that try a spawn from
// vanilla's fortress list (a blaze 10 times in 28), and new End chunks
// that get an enderman (vanilla's only End monster)
#define FORTRESS_SPAWN_CHANCE 2
#define END_ENDERMAN_CHANCE 2

// Piglins (vanilla 1.21.8: 16 health, golden sword: 5 + 3 attack damage
// on normal, speed 0.35 vs a zombie's 0.23). Hostile to players within
// PIGLIN_FOLLOW_RANGE they see unless they wear a piece of gold armor;
// angry for PIGLIN_ANGER_SECONDS at a player who hits one (and its
// neighbours within PIGLIN_ALERT_RANGE), opens a chest or breaks a gold
// block near them. A hit piglin refuses gold for PIGLIN_NO_ADMIRE_SECONDS.
#define PIGLIN_HEALTH 16
#define PIGLIN_ATTACK_DAMAGE 8
#define PIGLIN_FOLLOW_RANGE 16
#define PIGLIN_ALERT_RANGE 16
#define PIGLIN_ANGER_SECONDS 30
#define PIGLIN_NO_ADMIRE_SECONDS 20
// Bartering: a gold ingot (handed over or picked up) is admired this long
// (vanilla 119 ticks), then one roll of the barter table is thrown toward
// the nearest player. Piglins walk to gold ingots up to PIGLIN_ITEM_RANGE
// blocks away (vanilla GoToWantedItem 9).
#define PIGLIN_ADMIRE_SECONDS 6
#define PIGLIN_ITEM_RANGE 9
#define PIGLIN_STEP_TICKS (WALK_STEP_TICKS * 3 / 4 >= 1 ? (uint32_t)(WALK_STEP_TICKS * 3 / 4) : 1)
// Spawning, sharing the mob slots: crimson forest chunks get a piglin 2 in
// 4 times, nether wastes 1 in 8, while fewer than PIGLIN_BIOME_CAP piglins
// are around. Near a bastion (PIGLIN_BASTION_RANGE blocks from its center)
// one appears inside it every PIGLIN_SPAWN_SECONDS until it has
// PIGLINS_PER_BASTION, never past PIGLIN_CAP piglins in all. Piglins with
// no player within PIGLIN_DESPAWN_DISTANCE blocks (taxicab) despawn.
#define PIGLIN_BIOME_CAP 3
#define PIGLIN_CAP 6
#define PIGLINS_PER_BASTION 4
#define PIGLIN_BASTION_RANGE 48
#define PIGLIN_SPAWN_SECONDS 5
#define PIGLIN_DESPAWN_DISTANCE 80

// Zombified piglins (vanilla 1.21.8: 20 health, golden sword: 5 + 3
// attack damage on normal, speed 0.23, follow range 35). Neutral until a
// player hits one: then it and every zombified piglin within
// ZPIGLIN_ALERT_RANGE blocks sideways (10 up or down) go after that player
// for 20 to 39 seconds. Fire immune.
#define ZPIGLIN_HEALTH 20
#define ZPIGLIN_ATTACK_DAMAGE 8
#define ZPIGLIN_ALERT_RANGE 35
// Wither skeletons (vanilla: 20 health, stone sword: 4 + 4 attack damage
// on normal, 2.4 blocks tall, follow range 16). Melee, and every hit
// withers the player for WITHER_SECONDS. Fire immune.
#define WITHER_SKELETON_HEALTH 20
#define WITHER_SKELETON_ATTACK_DAMAGE 8
#define WITHER_SKELETON_FOLLOW_RANGE 16
#define WITHER_SECONDS 10
// Spawning, out of 4 new chunks: nether wastes get a zombified piglin
// ZPIGLIN_WASTES_CHANCE times (vanilla weight 100 of 168), while fewer
// than ZPIGLIN_CAP are around. In a fortress, FORTRESS_SPAWN_CHANCE (above)
// times a mob from vanilla's fortress list (blaze 10, wither skeleton 8,
// zombified piglin 5, skeleton 2 of 28; no magma cubes)
#define ZPIGLIN_WASTES_CHANCE 2
#define ZPIGLIN_CAP 5

// Baby zombies: this many zombie spawns in 100 (vanilla 5%), 1.5x faster
#define BABY_ZOMBIE_PERCENT 5

// Passive mobs (cows, pigs, sheep, chickens) never take more than this
// many of the MAX_MOBS shared slots, so hostiles have room at night
#define PASSIVE_MOB_CAP 6
// Vanilla despawning: a mob with no player within MOB_DESPAWN_INSTANT
// blocks is removed; past MOB_DESPAWN_RANDOM blocks one in
// MOB_DESPAWN_ODDS each second (vanilla: 1 in 800 per tick). Animals and
// golems only go past MOB_DESPAWN_INSTANT.
#define MOB_DESPAWN_INSTANT 128
#define MOB_DESPAWN_RANDOM 32
#define MOB_DESPAWN_ODDS 40
// Zombies and skeletons in daylight under the open sky catch fire, and
// keep burning this long once out of it (vanilla 8 s)
#define SUN_BURN_SECONDS 8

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
uint8_t isMobPassable (block_t block);
// Whether nothing solid is on the straight line between two points
uint8_t hasLineOfSight (float x0, float y0, float z0, float x1, float y1, float z1);
// Whether zombie i can see the player (line of sight, eyes to eyes)
uint8_t zombieSees (int i, PlayerData *player);
// Whether a placed torch (or other light) lights up this block: no hostile spawns
uint8_t isNearPlacedLight (short x, uint8_t y, short z);
// Whether placed lights give this block at least `level` block light
uint8_t placedLightAtLeast (short x, uint8_t y, short z, int level);
// Zombies notice and chase players within this many blocks, if they see them (vanilla follow range)
#define ZOMBIE_FOLLOW_RANGE 35

// Mob types handled here (skeleton, blaze, enderman, golem, creeper, spider)
uint8_t isSpecialMob (uint8_t type);
// Zombies and skeletons burn in the Overworld's daylight
uint8_t burnsInDaylight (uint8_t type);
// Runs one tick of a skeleton, blaze or enderman (every tick while it's
// alive); r is the mob's random number for this tick
void tickSpecialMob (int i, uint8_t second_tick, uint32_t r);
// Projectiles, burning players and blaze spawners of current_dimension,
// once per tick per loaded dimension
void tickMobExtras (uint8_t second_tick);
// Clears current_dimension's projectiles and free slots' per-mob state
// (the dimension is being unloaded)
void resetMobExtras ();

// Moves a walking mob one block toward new_x/new_z if the way is clear,
// climbing or dropping one block, facing `yaw` (plus a little jitter from
// r). `toward` breaks ties for blocked diagonal moves. Returns whether it
// moved. Endermen need 3 blocks of room, other mobs 2.
uint8_t moveMob (int i, short new_x, short new_z, uint8_t yaw, uint32_t r, PlayerData *toward);

// Mob i falls if nothing is under it (taking fall damage past 3 blocks),
// stays afloat in water, and burns standing in lava. Not blazes or spiders.
void mobGravity (int i);
// Once a second: zombies and skeletons catch fire in the sun (shown to
// players) and burn; returns true if that killed it
uint8_t tickMobBurning (int i);
// Whether mob i despawns now (see MOB_DESPAWN_*), 0xFF if it isn't a mob
// that despawns that way
uint8_t mobDespawns (int i, uint8_t second_tick);
// Whether zombie i is a baby (1.5x faster); the next zombie spawned is a
// baby after markNextSpawnBaby (for !summon)
void markNextSpawnBaby (void);
uint8_t isBabyZombie (int i);
// A player killed zombified piglin i: the ones around go after them
void onZombifiedPiglinKilled (int i, PlayerData *killer);
// Two bytes of mob i's extra state (k 0 or 1), for villager.c
uint8_t *mobExtBytes (int i, int k);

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
// A player right-clicked mob i: piglins take a gold ingot from the hand
// and start admiring it (returns true if the mob used the click)
uint8_t onMobInteract (int i, PlayerData *player);
// Mob i was killed (killer may be NULL): piglins alert their neighbours,
// give back gold they held and maybe their sword
void onMobKilled (int i, PlayerData *killer, uint32_t r);
// Piglins within PIGLIN_ALERT_RANGE of (x, y, z) get angry at the player;
// with need_sight only those that can see the player (opening a chest)
void angerPiglinsNear (short x, int y, short z, PlayerData *player, uint8_t need_sight);
// Blocks piglins guard: breaking one near them makes them angry (an int,
// so it works with any block ID width)
uint8_t isPiglinGuarded (int block);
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
  int8_t owner;     // Mob index of the shooter, or -1 (PROJECTILE_PLAYER: player_data index)
  uint8_t flags;    // PROJECTILE_*
  uint8_t dim;      // The dimension it flies in
} Projectile;
#define PROJECTILE_STUCK 0x01 // An arrow in a block, waiting to be removed
#define PROJECTILE_FRESH 0x02 // Spawned this tick, moves from the next one
// Players' arrows, snowballs, eggs and ender pearls (src/throwables.c)
// share the slots: throwables.c moves them (stepPlayerProjectile)
#define PROJECTILE_PLAYER 0x04 // Shot or thrown by a player
#define PROJECTILE_CRIT 0x08   // A fully drawn bow's arrow (critical)
#define PROJECTILE_PICKUP 0x10 // A player's arrow that can be picked up once stuck
#define PROJECTILE_SPECTRAL 0x20 // A spectral arrow (clients see ENTITY_SPECTRAL_ARROW)
#define ENTITY_SPECTRAL_ARROW 118
// A spectral arrow hit entity_id (a player's client fd, or -2 - mob index):
// it glows for 10 s (entity flag 0x40); isGlowing returns 0x40 or 0
void startGlowing (int entity_id);
uint8_t isGlowing (int entity_id);
extern Projectile projectiles[MAX_PROJECTILES];

// For throwables.c: where along the segment (0..1) it enters a solid block
// or the box (-1 if it doesn't), the first player in the way of a
// projectile (not `skip`; *t is set to the fraction), and freeing a slot
// (tells players)
float projectileBlockHit (float x0, float y0, float z0, float x1, float y1, float z1);
float projectileBoxHit (
  float x0, float y0, float z0, float dx, float dy, float dz,
  float min_x, float min_y, float min_z, float max_x, float max_y, float max_z
);
PlayerData *projectilePlayerHit (float x0, float y0, float z0, float dx, float dy, float dz, PlayerData *skip, float *t);
void freeProjectile (int j);

// Sets a player on fire for this many seconds (one damage per second);
// water puts it out
void setPlayerOnFire (PlayerData *player, uint8_t seconds);
uint8_t playerFireSeconds (PlayerData *player);

// Mob spawning when a player's view moves to new chunks (from the movement
// handler in main.c): passive mobs by day and zombies, skeletons and the
// odd enderman by night or underground in the Overworld, endermen in the
// Nether's warped forests (and skeletons and the odd enderman in soul sand
// valleys), blazes inside fortresses and endermen in the End. chunk_x/z
// is the player's new chunk, dx/dz the direction they moved, y their feet.
void spawnMobsInNewChunk (short chunk_x, short chunk_z, short dx, short dz, int y);

// Gives the village near a player's new chunk (chunk coordinates) its iron
// golem the first time the player comes near it (see GOLEM_VILLAGE_MEMORY)
void spawnVillageGolem (short chunk_x, short chunk_z);

// A Y within 4 of y to stand at in column (x, z): solid ground, room for
// a mob `height` blocks tall, no fluids; -1 if there's none
int mobStandY (short x, int y, short z, int height);

// Mob render helpers (procedures.c)
void getMobRenderPos (int i, float *x, float *y, float *z);
uint8_t getMobRenderYaw (int i);
void setMobYaw (int i, uint8_t yaw);
void snapMobRender (int i);
uint8_t isPassiveMob (uint8_t type);
// Hurts an entity with something flying in direction dir_x, dir_z (a
// projectile): shields and knockback go by that instead of the attacker's
// position. Returns false if a shield blocked it.
uint8_t hurtEntityFrom (int entity_id, int attacker_id, uint8_t damage_type, uint8_t damage, float dir_x, float dir_z);

#endif
