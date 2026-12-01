/*
 * bareiron+ hostile mobs and projectiles (see include/mobs.h):
 *
 * - Skeletons keep their distance and shoot arrows.
 * - Blazes come from Nether fortress spawners, hover, and fire volleys of
 *   three small fireballs that set players on fire.
 * - Endermen are neutral until hit or stared at, then chase and hit hard,
 *   and teleport around. They drop ender pearls.
 *
 * Projectiles fly with the same physics the client simulates (vanilla
 * 1.21.8, at 20 steps per second), so a projectile is only sent to players
 * when it's shot (with its velocity) and when it hits something.
 *
 * Mob positions stay whole blocks (MobData); procedures.c glides what
 * players see between them. Directions are byte angles like mob yaw: 256
 * steps per turn, 0 facing +Z (south), 64 facing -X (west).
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "globals.h"
#include "tools.h"
#include "registries.h"
#include "ow_struct_blocks.h"
#include "worldgen.h"
#include "worldgen_nether.h"
#include "packets.h"
#include "procedures.h"
#include "dimension.h"
#include "mobs.h"
#include "blockstore.h"
#include "throwables.h"
#include "worldstruct.h"
#include "varnum.h"
#include "explosion.h"
#include "ow_dungeon.h"
#include "drops.h"
#include "vanilla.h"
#include "villager.h"
#include "potions.h"

#if MAX_PLAYERS > 16 || MAX_MOBS > 16
  #error "mobs.c keeps an enderman's or golem's target in 4 bits"
#endif

#define PI_F 3.14159265f

// sound_event registry IDs (notchian/generated/reports/registries.json)
#define SOUND_ARROW_HIT 82
#define SOUND_BLAZE_SHOOT 166
#define SOUND_ENDERMAN_TELEPORT 515
#define SOUND_SKELETON_SHOOT 1334
#define SOUND_CREEPER_PRIMED 397
#define SOUND_PIGLIN_ADMIRING 1143
#define SOUND_PIGLIN_ANGRY 1145
#define SOUND_ZPIGLIN_ANGRY 1714
// Sound category for hostile mobs
#define SOUND_CATEGORY_HOSTILE 5

// Vanilla ticks (50 ms) per server tick: projectiles take this many
// physics steps per tick, like the client does in the same time
#define PROJECTILE_STEPS (20.0f / TICKS_PER_SECOND >= 1.5f ? (int)(20.0f / TICKS_PER_SECOND + 0.5f) : 1)

// A number of seconds as a whole number of ticks, at least 1
#define SECONDS_TO_TICKS(s) ((s) * TICKS_PER_SECOND >= 1 ? (uint8_t)((s) * TICKS_PER_SECOND + 0.5f) : 1)

Projectile projectiles[MAX_PROJECTILES];

/*
 * Per-mob state that doesn't fit in MobData, by mob slot. 3 bytes per mob.
 *   skeleton: timer = ticks until it may shoot; state = MS_SEES, MS_AIMING
 *   blaze:    timer = ticks until the next volley step; state = step (0-3)
 *             in the low bits, MS_CHARGED, MS_SEES
 *   enderman: timer = seconds of anger left; state = target player index
 *             in the low 4 bits, ME_FAR (2 bits), ME_STARED, ME_ANGRY
 *   golem:    timer = seconds left on its target; state = target index
 *             (player or mob) in the low 4 bits, GM_ANGRY or GM_HUNT
 *   creeper:  timer = swell, in vanilla ticks (0 to CREEPER_SWELL_TICKS);
 *             state = MS_SEES, CR_SWELLING
 *   spider:   timer = seconds left on its target; state = target player
 *             index in the low 4 bits, MS_SEES, SP_HUNTING, SP_BRIGHT,
 *             SP_ANGRY
 *   piglin:   timer = seconds of anger left; state = target player index
 *             in the low 4 bits, PG_HUNT, PG_AGGRO, PG_NOADMIRE, PG_ANGRY;
 *             bonus_hp (pg_admire) = ticks left admiring a gold ingot
 *   zombified piglin, wither skeleton: timer = seconds of anger left
 *             (zombified piglins); state = target player index in the low
 *             4 bits, MS_SEES, MT_AGGRO, MT_ANGRY
 *   zombie:   state = ZB_BABY
 *   zombie, skeleton: bonus_hp (fire_secs) = seconds left burning
 *   villager: timer = profession and villager type; state = spot index
 *             and trade seed (villager.c, through mobExtBytes)
 */
static struct {
  uint8_t timer[MAX_MOBS];
  uint8_t state[MAX_MOBS];
  uint8_t bonus_hp[MAX_MOBS]; // Health above the 31 that MobData holds
} ext;

#define MS_SEES 0x10    // Could see its target at the last check
#define MS_AIMING 0x20  // Skeleton: told players it's aiming (bow up)
#define MS_CHARGED 0x08 // Blaze: told players it's charging (on fire)
#define MS_STEP 0x07    // Blaze: volley step
#define ME_TARGET 0x0F  // Enderman: target player index
#define ME_FAR 0x30     // Enderman: seconds spent far from the target
#define ME_FAR_ONE 0x10
#define ME_STARED 0x40  // Enderman: was angered by being stared at
#define ME_ANGRY 0x80
#define GM_TARGET 0x0F  // Golem: target player or mob index
#define GM_HUNT 0x40    // Golem: after a zombie or skeleton
#define GM_ANGRY 0x80   // Golem: after a player who hit it
#define CR_SWELLING 0x20 // Creeper: told players it swells (swell_dir 1)
#define SP_TARGET 0x0F   // Spider: the player who hit it
#define SP_HUNTING 0x20  // Spider: after a player it saw (for timer seconds more)
#define SP_BRIGHT 0x40   // Spider: in light of 12 or more at the last check
#define SP_ANGRY 0x80    // Spider: after a player who hit it
#define PG_TARGET 0x0F   // Piglin: the player it's after
#define PG_HUNT 0x10     // Piglin: after a player without gold armor it saw
#define PG_AGGRO 0x20    // Piglin: told players it's aggressive (sword up)
#define PG_NOADMIRE 0x40 // Piglin: hit by a player lately, refuses gold
#define PG_ANGRY 0x80    // Piglin: angry at the target player
// Piglins' 16 health fits in MobData, so their bonus_hp holds the ticks
// left admiring a gold ingot instead (see absorbMobDamage)
#define pg_admire bonus_hp
#define MT_TARGET 0x0F   // Melee mob: the player it's after
#define MT_AGGRO 0x20    // Melee mob: told players it's aggressive (arms up)
#define MT_ANGRY 0x80    // Melee mob: has a target (zombified piglin: angry)
#define ZB_BABY 0x40     // Zombie: a baby
#define ZB_SHOWN_FIRE 0x80 // Zombie or skeleton: told players it's on fire
// Zombies' and skeletons' 20 health fits in MobData: their bonus_hp holds
// the seconds they keep burning instead
#define fire_secs bonus_hp
// ext.state for the next spawnMob (onMobSpawned): a baby zombie
static uint8_t next_spawn_state;

// Vanilla ticks (50 ms) per server tick
#define VANILLA_TICKS (20.0f / TICKS_PER_SECOND >= 1.5f ? (int)(20.0f / TICKS_PER_SECOND + 0.5f) : 1)

// Villages that have had their golem (see spawnVillageGolem)
static uint32_t golem_villages[GOLEM_VILLAGE_MEMORY];
static uint8_t golem_village_count, golem_village_next;

// Seconds each player keeps burning (see setPlayerOnFire)
static uint8_t player_fire[MAX_PLAYERS];
// Entities a spectral arrow hit: they glow (entity flag 0x40) for
// GLOW_SECONDS. Players' entity IDs are their client fd, mobs' -2 - index.
#define MAX_GLOWING 4
#define GLOW_SECONDS 10
static struct { int16_t id; uint8_t seconds; } glowing[MAX_GLOWING];
// Seconds until bastions are checked for piglins again
static uint8_t piglin_spawn_timer;
// Fortress spawners near players, each with its own delay (vanilla's
// BaseSpawner.spawnDelay, here in seconds): 0 = slot free
#define BLAZE_SPAWNER_SLOTS 2
static struct { short x, z; uint8_t y, delay, used; } blaze_spawners[BLAZE_SPAWNER_SLOTS];

/* ------------------------------------------------------------ helpers */

static int signOf (int v) {
  return (v > 0) - (v < 0);
}

// Uniform in [0, 1)
static float randFloat () {
  return (fast_rand() & 0xFFFFFF) * (1.0f / 16777216.0f);
}

// Vanilla's triangle distribution: -spread..spread, most likely 0
static float randTriangle (float spread) {
  return (randFloat() - randFloat()) * spread;
}

// Byte angle (256 per turn, 0 facing +Z) of a horizontal direction
static uint8_t angleOf (float dx, float dz) {
  return (uint8_t)(int)floorf(atan2f(-dx, dz) * (128.0f / PI_F) + 0.5f);
}

static uint8_t isWater (block_t block) {
  return block >= B_water && block < B_water + 8;
}

static uint8_t isLavaBlock (block_t block) {
  return isLavaId(block);
}

uint8_t isMobPassable (block_t b) {
  if (isPassableBlock(b)) return true;
  // Flowers and mushrooms, Nether fungi, roots and weeping vines
  if (b >= B_dandelion && b <= B_red_mushroom) return true;
  if (b >= B_crimson_fungus && b <= B_weeping_vines_plant) return true;
  switch (b) {
    case B_oak_sapling: case B_fern: case B_bush: case B_short_dry_grass:
    case B_tall_dry_grass: case B_seagrass: case B_wheat: case B_sugar_cane:
    case B_vine: case B_glow_lichen: case B_nether_sprouts:
    case B_twisting_vines: case B_twisting_vines_plant:
    case B_redstone_torch: case B_soul_torch: case B_rail: case B_powered_rail:
    case B_detector_rail: case B_activator_rail: case B_lever: case B_stone_button:
    case B_oak_button: case B_stone_pressure_plate: case B_oak_pressure_plate:
    case B_light_weighted_pressure_plate: case B_heavy_weighted_pressure_plate:
    case B_oak_sign: case B_tripwire_hook: case B_light: case B_cactus_flower:
    case B_nether_portal: case B_nether_portal_z:
    // Overworld structure blocks without collision (ow_struct_blocks.h):
    // crops, flowers, carpets, wall torches, ...
    OW_PASSABLE_CASES
    GROWN_CROP_CASES
    // No collision: mobs walk into cobwebs and get stuck (moveMob)
    case B_cobweb:
      return true;
  }
  return false;
}

static uint8_t isFireBlock (block_t block) {
  return block == B_fire || block == B_soul_fire;
}

// Somewhere a mob may appear: passable, not a fluid, fire or portal
static uint8_t isMobSpawnable (block_t b) {
  return (
    isMobPassable(b) && !isWater(b) && !isLavaBlock(b) && !isFireBlock(b) &&
    b != B_nether_portal && b != B_nether_portal_z
  );
}

// Whether projectiles and sight are stopped at this block
static uint8_t isSolidAt (int x, int y, int z) {
  if (y < 0) return true;
  if (y > 255) return false;
  return !isMobPassable(getBlockAt(x, y, z));
}

// Walks the blocks a segment passes through, from (x0, y0, z0) to (x1, y1,
// z1), not counting the block it starts in. Returns the fraction of the
// segment at which it enters the first solid block, or -1 if there's none.
static float traceSegment (float x0, float y0, float z0, float x1, float y1, float z1) {
  int cx = (int)floorf(x0), cy = (int)floorf(y0), cz = (int)floorf(z0);
  int ex = (int)floorf(x1), ey = (int)floorf(y1), ez = (int)floorf(z1);
  float dx = x1 - x0, dy = y1 - y0, dz = z1 - z0;
  int sx = dx > 0 ? 1 : -1, sy = dy > 0 ? 1 : -1, sz = dz > 0 ? 1 : -1;
  // How much of the segment one block takes along each axis, and how much
  // it takes to reach the first block boundary (2 = never)
  float tdx = dx != 0 ? fabsf(1.0f / dx) : 2.0f;
  float tdy = dy != 0 ? fabsf(1.0f / dy) : 2.0f;
  float tdz = dz != 0 ? fabsf(1.0f / dz) : 2.0f;
  float tx = dx == 0 ? 2.0f : (dx > 0 ? cx + 1 - x0 : x0 - cx) * tdx;
  float ty = dy == 0 ? 2.0f : (dy > 0 ? cy + 1 - y0 : y0 - cy) * tdy;
  float tz = dz == 0 ? 2.0f : (dz > 0 ? cz + 1 - z0 : z0 - cz) * tdz;
  for (int n = 0; n < 128; n ++) {
    if (cx == ex && cy == ey && cz == ez) return -1;
    float t;
    if (tx <= ty && tx <= tz) { t = tx; cx += sx; tx += tdx; }
    else if (ty <= tz) { t = ty; cy += sy; ty += tdy; }
    else { t = tz; cz += sz; tz += tdz; }
    if (t > 1.0f) return -1;
    if (isSolidAt(cx, cy, cz)) return t;
  }
  return -1;
}

uint8_t hasLineOfSight (float x0, float y0, float z0, float x1, float y1, float z1) {
  return traceSegment(x0, y0, z0, x1, y1, z1) < 0;
}

// Players a mob may target or hit: in the game, loaded, alive and in the
// dimension being ticked (the mob's)
static uint8_t isTargetable (PlayerData *player) {
  return (
    player_dimension[player - player_data] == current_dimension &&
    isInPlayState(player->client_fd) &&
    !(player->flags & 0x20) &&
    player->health != 0 &&
    (GAMEMODE == 0 || GAMEMODE == 2)
  );
}

// Whether a mob can attack now (not on peaceful)
static uint8_t canAttack (PlayerData *player) {
  return difficulty != 0 && isTargetable(player);
}

// Whether a mob at block (x, y, z) touches the player: neighboring blocks,
// diagonals included, at most one block up or down (like zombies)
static uint8_t isTouching (MobData *mob, PlayerData *player) {
  return (
    abs(player->x - mob->x) <= 1 &&
    abs(player->z - mob->z) <= 1 &&
    abs((int)player->y - (int)mob->y) <= 1
  );
}

// Line of sight from a mob's eyes to a player's eyes
static uint8_t mobSees (int i, float eye_height, PlayerData *player) {
  MobData *mob = &mob_data[i];
  return hasLineOfSight(
    mob->x + 0.5f, mob->y + eye_height, mob->z + 0.5f,
    player->x + 0.5f, player->y + 1.62f, player->z + 0.5f
  );
}

uint8_t zombieSees (int i, PlayerData *player) {
  return mobSees(i, 1.74f, player); // zombie eye height
}

uint8_t placedLightAtLeast (short x, uint8_t y, short z, int level) {
  // Light sources only exist as block changes (natural terrain has no
  // torches). A torch gives 14, the others 15, one less per block
  // (taxicab). Only pages that may hold a change in a chunk section that
  // close are read.
  int reach = 15 - level;
  if (reach < 0) return false;
  uint64_t near = 0;
  for (int sy = ((int)y - reach) >> 4; sy <= ((int)y + reach) >> 4; sy ++) {
    for (int sz = (z - reach) >> 4; sz <= (z + reach) >> 4; sz ++) {
      for (int sx = (x - reach) >> 4; sx <= (x + reach) >> 4; sx ++) near |= blockSectionBit(sx * 16, sy * 16, sz * 16);
    }
  }
  int pages = blockPagesUsed();
  for (int p = 0; p < pages; p ++) {
    if (!(block_page_sections[p] & near)) continue;
    const BlockChange *page = block_pages[p];
    int n = blockPageLength(p);
    for (int j = 0; j < n; j += blockRecordLength(page[j].block)) {
      block_t b = page[j].block;
      if (!isTorchBlock(b) && b != B_glowstone && b != B_jack_o_lantern && b != B_shroomlight) continue;
      int d = abs(page[j].x - x) + abs((int)page[j].y - (int)y) + abs(page[j].z - z);
      if ((isTorchBlock(b) ? 14 : 15) - d >= level) return true;
    }
  }
  return false;
}

uint8_t isNearPlacedLight (short x, uint8_t y, short z) {
  // Vanilla only spawns hostiles at block light 0
  return placedLightAtLeast(x, y, z, 1);
}

// Whether daylight reaches (x, y, z): only passable blocks, leaves and
// glass above it (sky light passes through leaves nearly unchanged, far
// too bright for hostiles)
static uint8_t seesSky (short x, uint8_t y, short z) {
  for (int yy = y; yy < 256; yy ++) {
    block_t b = getBlockAt(x, yy, z);
    if (b == B_oak_leaves || b == B_glass) continue;
    if (!isMobPassable(b)) return false;
  }
  return true;
}

// Byte angle from a mob toward a player
static uint8_t angleToward (int i, PlayerData *player) {
  return angleOf(player->x - mob_data[i].x, player->z - mob_data[i].z);
}

static void playMobSound (int entity_id, int sound) {
  float pitch = 0.8f + randFloat() * 0.4f;
  for (int j = 0; j < MAX_PLAYERS; j ++) {
    if (!seesHere(j)) continue;
    sc_entitySoundEffect(player_data[j].client_fd, sound, SOUND_CATEGORY_HOSTILE, entity_id, 1.0f, pitch);
  }
}

// Sends entity metadata entries (index, serializer, 1-byte value) of mob i
static void broadcastMobData (int i, const uint8_t *entries, int count) {
  for (int j = 0; j < MAX_PLAYERS; j ++) {
    if (!seesHere(j)) continue;
    sc_setEntityDataBytes(player_data[j].client_fd, -2 - i, entries, count);
  }
}

// Entity metadata indices and serializers (1.21.8)
#define META_BYTE 0
#define META_BOOLEAN 8
#define META_MOB_FLAGS 15     // Byte, 0x04 = aggressive (skeletons aim)
#define META_BLAZE_FLAGS 16   // Byte, 0x01 = charged (on fire)
#define META_ENDERMAN_CREEPY 17 // Boolean, screaming
#define META_ENDERMAN_STARED 18 // Boolean, the client plays the stare sound
#define META_VARINT 1
#define META_CREEPER_SWELL 16   // VarInt, 1 swelling or -1
#define META_PIGLIN_IMMUNE 16   // Boolean, immune to zombification
#define META_ZOMBIE_BABY 16     // Boolean, a baby zombie

/* ---------------------------------------------------------- movement */

// Whether a walking mob fits into column (x, z) coming from height y:
// room for its body above its feet, and its feet free or room to step up
static uint8_t columnOpen (short x, uint8_t y, short z, uint8_t tall) {
  if (!isMobPassable(getBlockAt(x, y + 1, z))) return false;
  uint8_t feet = isMobPassable(getBlockAt(x, y, z));
  if (tall) {
    // Endermen are 3 blocks tall
    if (!isMobPassable(getBlockAt(x, y + 2, z))) return false;
    return feet || isMobPassable(getBlockAt(x, y + 3, z));
  }
  return feet || isMobPassable(getBlockAt(x, y + 2, z));
}

// How far a mob stepping into (x, y, z) would fall: the open blocks below
// it, 0 onto water, 99 into lava or deeper than 24
static int dropDepth (short x, int y, short z) {
  for (int d = 0; d < 24; d ++) {
    if (y - d - 1 < 0) return d;
    block_t b = getBlockAt(x, y - d - 1, z);
    if (isWater(b)) return 0;
    if (isLavaBlock(b)) return 99;
    if (!isMobPassable(b)) return d;
  }
  return 99;
}

// The highest drop a mob's pathfinding walks off (vanilla
// Mob.getMaxFallDistance): 3 blocks, or while chasing a player more the
// healthier it is (on normal, 9 more at 20 health)
static int maxFall (int i, PlayerData *toward) {
  if (toward == NULL) return 3;
  int extra = (int)((mob_data[i].data & 31) - 20 * 0.33f) - (3 - difficulty) * 4;
  return 3 + (extra > 0 ? extra : 0);
}

void mobGravity (int i) {
  MobData *mob = &mob_data[i];
  // Blazes fly, spiders cling to walls (tickSpider makes them fall)
  if (mob->type == MOB_BLAZE || mob->type == MOB_SPIDER) return;
  int y = mob->y, land = y;
  block_t feet = getBlockAt(mob->x, y, mob->z);
  if (isLavaBlock(feet)) {
    // Standing in lava burns (vanilla: 4, every half second with the
    // invulnerability), unless it's fire immune (isMobImmune)
    hurtEntity(-2 - i, -1, D_lava, 4);
    return;
  }
  // Mobs stay afloat in water
  if (isWater(feet)) return;
  while (land > 0 && y - land < 64) {
    block_t below = getBlockAt(mob->x, land - 1, mob->z);
    if (!isMobPassable(below)) break;
    land --;
    if (isWater(below) || isLavaBlock(below)) break;
  }
  if (land == y) return;
  mob->y = land;
  // Into the End's void
  if (land == 0 && current_dimension == DIM_the_end) {
    hurtEntity(-2 - i, -1, D_out_of_world, 255);
    return;
  }
  // Falls of more than 3 blocks hurt, not into water (vanilla: a point a
  // block past 3)
  if (y - land > 3 && !isWater(getBlockAt(mob->x, land, mob->z))) hurtEntity(-2 - i, -1, D_fall, y - land - 3);
}

uint8_t moveMob (int i, short new_x, short new_z, uint8_t yaw, uint32_t r, PlayerData *toward) {

  short old_x = mob_data[i].x, old_z = mob_data[i].z;
  uint8_t old_y = mob_data[i].y, new_y = old_y;
  // In a cobweb a mob moves at a quarter of its speed (vanilla
  // makeStuckInBlock, 0.25 sideways); spiders aren't slowed
  if (mob_data[i].type != MOB_SPIDER && ((r >> 20) & 3) != 0 &&
      (getBlockAt(old_x, old_y, old_z) == B_cobweb || getBlockAt(old_x, old_y + 1, old_z) == B_cobweb)) return false;
  // Endermen, golems and wither skeletons are 3 blocks tall
  uint8_t tall = mob_data[i].type == MOB_ENDERMAN || mob_data[i].type == MOB_IRON_GOLEM ||
    mob_data[i].type == MOB_WITHER_SKELETON;

  // Holds the block that the mob is moving into
  block_t block = getBlockAt(new_x, new_y, new_z);
  // Holds the block above the target block, i.e. the "head" block
  block_t block_above = getBlockAt(new_x, new_y + 1, new_z);

  // Validate movement on X axis
  if (new_x != old_x && !columnOpen(new_x, new_y, old_z, tall)) {
    new_x = old_x;
    block = getBlockAt(old_x, new_y, new_z);
    block_above = getBlockAt(old_x, new_y + 1, new_z);
  }
  // Validate movement on Z axis
  if (new_z != old_z && !columnOpen(old_x, new_y, new_z, tall)) {
    new_z = old_z;
    block = getBlockAt(new_x, new_y, old_z);
    block_above = getBlockAt(new_x, new_y + 1, old_z);
  }
  // Validate diagonal movement
  if (new_x != old_x && new_z != old_z && !columnOpen(new_x, new_y, new_z, tall)) {
    // We know that movement along just one axis is fine thanks to the
    // checks above, pick one based on proximity.
    int dist_x = toward ? abs(old_x - toward->x) : 0;
    int dist_z = toward ? abs(old_z - toward->z) : 0;
    if (dist_x < dist_z) new_z = old_z;
    else new_x = old_x;
    block = getBlockAt(new_x, new_y, new_z);
    block_above = getBlockAt(new_x, new_y + 1, new_z);
  }

  // Check if we're supposed to climb a block
  // The checks above already ensure that there's enough space to climb.
  // Drops are left to mobGravity, and like vanilla's pathfinding a mob
  // doesn't walk off one higher than maxFall (nor into lava).
  if (!isMobPassable(block)) new_y += 1;
  // Vanilla's pathfinding never walks into lava
  else if (isLavaBlock(block) || isLavaBlock(block_above)) return false;
  else if (isMobPassable(getBlockAt(new_x, new_y - 1, new_z)) &&
           dropDepth(new_x, new_y, new_z) > maxFall(i, toward)) return false;

  // Exit early if all movement was cancelled
  if (new_x == old_x && new_z == old_z && new_y == old_y) return false;

  // Prevent collisions with other mobs
  for (int j = 0; j < MAX_MOBS; j ++) {
    if (j == i) continue;
    if (mob_data[j].type == 0 || mob_dimension[j] != current_dimension) continue;
    if (
      mob_data[j].x == new_x &&
      mob_data[j].z == new_z &&
      abs((int)mob_data[j].y - (int)new_y) < 2
    ) return false;
  }

  // Hurt mobs that stumble into lava or fire
  if (isLavaBlock(block) || isLavaBlock(block_above)) {
    hurtEntity(-2 - i, -1, D_lava, 8);
    // If that killed it, keep its Y coordinate as the death timer
    if ((mob_data[i].data & 31) == 0) return false;
  } else if (isFireBlock(block) || isFireBlock(block_above)) {
    hurtEntity(-2 - i, -1, D_in_fire, 1);
    if ((mob_data[i].data & 31) == 0) return false;
  }
  // Endermen teleport away from such hurt: they're somewhere else now
  if (mob_data[i].x != old_x || mob_data[i].y != old_y || mob_data[i].z != old_z) return false;

  // Store new mob position
  mob_data[i].x = new_x;
  mob_data[i].y = new_y;
  mob_data[i].z = new_z;

  // Vary the yaw angle to look just a little less robotic, and face the
  // direction of motion. Players are sent the new position gradually, by
  // broadcastMobMovement in procedures.c.
  yaw += ((r >> 7) & 31) - 16;
  setMobYaw(i, yaw);

  return true;
}

// One block in a random direction on X or Z, like idle passive mobs
static void wander (int i, uint32_t r) {
  short x = mob_data[i].x, z = mob_data[i].z;
  uint8_t yaw;
  if ((r >> 2) & 1) {
    if ((r >> 1) & 1) { x += 1; yaw = 192; }
    else { x -= 1; yaw = 64; }
  } else {
    if ((r >> 1) & 1) { z += 1; yaw = 0; }
    else { z -= 1; yaw = 128; }
  }
  moveMob(i, x, z, yaw, r, NULL);
}

// One step toward (dir 1) or away from (dir -1) a player, on 8 axes,
// facing the player
static uint8_t stepRelative (int i, PlayerData *player, int dir, uint32_t r) {
  int sx = signOf(player->x - mob_data[i].x) * dir;
  int sz = signOf(player->z - mob_data[i].z) * dir;
  if (sx == 0 && sz == 0) return false;
  return moveMob(i, mob_data[i].x + sx, mob_data[i].z + sz, angleToward(i, player), r, player);
}

// Whether a flying mob (blaze, 2 blocks tall) fits at this position
static uint8_t flyerFits (int i, short x, int y, short z) {
  if (y < 1 || y > 250) return false;
  block_t feet = getBlockAt(x, y, z), head = getBlockAt(x, y + 1, z);
  if (!isMobPassable(feet) || !isMobPassable(head)) return false;
  if (isLavaBlock(feet) || isLavaBlock(head)) return false;
  for (int j = 0; j < MAX_MOBS; j ++) {
    if (j == i || mob_data[j].type == 0 || mob_dimension[j] != current_dimension) continue;
    if (mob_data[j].x == x && mob_data[j].z == z && abs((int)mob_data[j].y - y) < 2) return false;
  }
  return true;
}

// Moves a flying mob by up to one block on each axis, trying one axis at
// a time if the whole move is blocked. Returns whether it moved.
static uint8_t flyMob (int i, int sx, int sy, int sz) {
  short x = mob_data[i].x, z = mob_data[i].z;
  int y = mob_data[i].y;
  // Diagonal moves need both sides open, so they don't cut corners
  if (
    flyerFits(i, x + sx, y + sy, z + sz) &&
    (sx == 0 || sz == 0 || (flyerFits(i, x + sx, y + sy, z) && flyerFits(i, x, y + sy, z + sz)))
  ) {
    x += sx; y += sy; z += sz;
  } else if (sx && flyerFits(i, x + sx, y, z)) x += sx;
  else if (sz && flyerFits(i, x, y, z + sz)) z += sz;
  else if (sy && flyerFits(i, x, y + sy, z)) y += sy;
  else return false;
  mob_data[i].x = x;
  mob_data[i].y = y;
  mob_data[i].z = z;
  return true;
}

/* -------------------------------------------------------- projectiles */

static void removeProjectile (int j) {
  projectiles[j].type = 0;
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    if (!seesDimension(k, projectiles[j].dim)) continue;
    sc_removeEntity(player_data[k].client_fd, PROJECTILE_ENTITY_ID - j);
  }
}

static int16_t velocityShort (float v) {
  if (v > 3.9f) v = 3.9f;
  if (v < -3.9f) v = -3.9f;
  return (int16_t)(v * 8000.0f);
}

int spawnProjectile (uint8_t type, int owner, float x, float y, float z, float vx, float vy, float vz) {

  // A free slot, or else the stuck arrow that's due to go first
  int j = -1;
  for (int k = 0; k < MAX_PROJECTILES; k ++) {
    if (projectiles[k].type == 0) { j = k; break; }
    if (!(projectiles[k].flags & PROJECTILE_STUCK)) continue;
    if (j == -1 || projectiles[k].ticks < projectiles[j].ticks) j = k;
  }
  if (j == -1) return -1;
  if (projectiles[j].type != 0) removeProjectile(j);

  Projectile *p = &projectiles[j];
  p->x = x; p->y = y; p->z = z;
  p->vx = vx; p->vy = vy; p->vz = vz;
  // A spectral arrow is an arrow with a flag here; clients get its own type
  uint8_t spectral = type == ENTITY_SPECTRAL_ARROW;
  p->type = spectral ? ENTITY_ARROW : type;
  p->owner = owner;
  p->ticks = SECONDS_TO_TICKS(PROJECTILE_MAX_SECONDS);
  p->flags = PROJECTILE_FRESH | (spectral ? PROJECTILE_SPECTRAL : 0);
  p->dim = current_dimension;

  uint8_t uuid[16];
  for (int k = 0; k < 16; k += 4) {
    uint32_t r = fast_rand();
    memcpy(uuid + k, &r, 4);
  }
  // Arrows face along their flight (their yaw is atan2(vx, vz), the
  // opposite of other entities), fireballs are drawn facing the camera
  uint8_t yaw = 0, pitch = 0;
  if (p->type == ENTITY_ARROW) {
    yaw = (uint8_t)(int)floorf(atan2f(vx, vz) * (128.0f / PI_F));
    pitch = (uint8_t)(int)floorf(atan2f(vy, sqrtf(vx * vx + vz * vz)) * (128.0f / PI_F));
  }
  // The data field holds the shooter's entity ID
  int data = owner >= 0 ? -2 - owner : 0;
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    if (!seesHere(k)) continue;
    sc_spawnEntityMoving(
      player_data[k].client_fd, PROJECTILE_ENTITY_ID - j, uuid, type,
      x, y, z, yaw, pitch, data,
      velocityShort(vx), velocityShort(vy), velocityShort(vz)
    );
  }
  return j;
}

// Where along the segment (0..1) it enters the box, or -1 if it misses
static float segmentHitsBox (
  float x0, float y0, float z0, float dx, float dy, float dz,
  float min_x, float min_y, float min_z, float max_x, float max_y, float max_z
) {
  float t0 = 0.0f, t1 = 1.0f;
  float from[3] = { x0, y0, z0 }, d[3] = { dx, dy, dz };
  float lo[3] = { min_x, min_y, min_z }, hi[3] = { max_x, max_y, max_z };
  for (int a = 0; a < 3; a ++) {
    if (d[a] == 0) {
      if (from[a] < lo[a] || from[a] > hi[a]) return -1;
      continue;
    }
    float ta = (lo[a] - from[a]) / d[a], tb = (hi[a] - from[a]) / d[a];
    if (ta > tb) { float s = ta; ta = tb; tb = s; }
    if (ta > t0) t0 = ta;
    if (tb < t1) t1 = tb;
    if (t0 > t1) return -1;
  }
  return t0;
}

// The first player in the way of a projectile moving from (x0, y0, z0) by
// (dx, dy, dz). Like vanilla, players' boxes count 0.3 blocks bigger. Only
// whole-block player positions are known, so the box sits in the middle
// of the block: 1.2 wide, from 0.3 below the feet to 2.1 above.
PlayerData *projectilePlayerHit (float x0, float y0, float z0, float dx, float dy, float dz, PlayerData *skip, float *t_out) {
  PlayerData *victim = NULL;
  float best = 2.0f;
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    PlayerData *player = &player_data[k];
    if (player == skip || player->client_fd == -1 || !isTargetable(player)) continue;
    float t = segmentHitsBox(
      x0, y0, z0, dx, dy, dz,
      player->x - 0.1f, player->y - 0.3f, player->z - 0.1f,
      player->x + 1.1f, player->y + 2.1f, player->z + 1.1f
    );
    if (t >= 0 && t < best) { best = t; victim = player; }
  }
  if (t_out) *t_out = best;
  return victim;
}

static void hitPlayer (int j, PlayerData *player) {
  Projectile *p = &projectiles[j];
  uint8_t arrow = p->type == ENTITY_ARROW;
  // Damage scales with difficulty, so it has to come from a mob: the
  // shooter, or an unused mob ID for projectiles without one
  int attacker = p->owner >= 0 ? -2 - p->owner : -2 - MAX_MOBS;
  uint8_t damage = FIREBALL_DAMAGE;
  if (arrow) {
    // Vanilla: ceil(speed * base damage), speed in blocks per tick
    float speed = sqrtf(p->vx * p->vx + p->vy * p->vy + p->vz * p->vz);
    int d = (int)ceilf(speed * ARROW_BASE_DAMAGE);
    damage = d < 1 ? 1 : (d > 20 ? 20 : d);
    playMobSound(PROJECTILE_ENTITY_ID - j, SOUND_ARROW_HIT);
  }
  float dir_x = p->vx, dir_z = p->vz;
  removeProjectile(j);
  uint8_t landed = hurtEntityFrom(player->client_fd, attacker, arrow ? D_arrow : D_fireball, damage, dir_x, dir_z);
  // Fireballs that land set players on fire (not through a shield)
  if (!arrow && landed && player->health != 0 && difficulty != 0) {
    setPlayerOnFire(player, FIREBALL_BURN_SECONDS);
  }
}

// One vanilla tick (50 ms) of projectile j's flight
static void stepProjectile (int j) {
  Projectile *p = &projectiles[j];
  uint8_t arrow = p->type == ENTITY_ARROW;
  // Nether terrain is slow to look up and has no water: skip it there
  uint8_t in_water = current_dimension != DIM_the_nether &&
    isWater(getBlockAt((int)floorf(p->x), (int)floorf(p->y), (int)floorf(p->z)));

  if (!arrow) {
    // Fireballs speed up along their path by 0.1 blocks per tick, before
    // moving, then lose 5% (20% in water)
    float len = sqrtf(p->vx * p->vx + p->vy * p->vy + p->vz * p->vz);
    float drag = in_water ? 0.8f : 0.95f;
    if (len > 0) {
      float k = 0.1f / len;
      p->vx += p->vx * k; p->vy += p->vy * k; p->vz += p->vz * k;
    }
    p->vx *= drag; p->vy *= drag; p->vz *= drag;
  } else if (in_water) {
    // Arrows slow down a lot in water
    p->vx *= 0.6f; p->vy *= 0.6f; p->vz *= 0.6f;
  }

  float nx = p->x + p->vx, ny = p->y + p->vy, nz = p->z + p->vz;
  float t = traceSegment(p->x, p->y, p->z, nx, ny, nz);
  float reach = t >= 0 ? t : 1.0f;

  // Players in the way, up to the block it hits
  PlayerData *victim = projectilePlayerHit(p->x, p->y, p->z, p->vx * reach, p->vy * reach, p->vz * reach, NULL, NULL);
  if (victim != NULL) {
    hitPlayer(j, victim);
    return;
  }

  if (t >= 0) {
    if (arrow) {
      // Arrows stick in the block for a moment, like on the client
      p->x += p->vx * t; p->y += p->vy * t; p->z += p->vz * t;
      p->flags |= PROJECTILE_STUCK;
      p->ticks = SECONDS_TO_TICKS(ARROW_STUCK_SECONDS);
      playMobSound(PROJECTILE_ENTITY_ID - j, SOUND_ARROW_HIT);
    } else removeProjectile(j);
    return;
  }

  p->x = nx; p->y = ny; p->z = nz;
  if (p->y < -64.0f || p->y > 320.0f) {
    removeProjectile(j);
    return;
  }
  if (arrow) {
    // Air drag, then gravity
    if (!in_water) { p->vx *= 0.99f; p->vy *= 0.99f; p->vz *= 0.99f; }
    p->vy -= 0.05f;
  }
}

static void tickProjectiles () {
  for (int j = 0; j < MAX_PROJECTILES; j ++) {
    Projectile *p = &projectiles[j];
    // Each loaded dimension's tick moves its own
    if (p->type == 0 || p->dim != current_dimension) continue;
    // Shot this tick: clients start moving it once they get it
    if (p->flags & PROJECTILE_FRESH) {
      p->flags &= ~PROJECTILE_FRESH;
      continue;
    }
    if (p->ticks <= 1) {
      removeProjectile(j);
      continue;
    }
    p->ticks --;
    // Until it hits something (stepProjectile frees or sticks it)
    for (int s = 0; s < PROJECTILE_STEPS && p->type != 0 && !(p->flags & PROJECTILE_STUCK); s ++) {
      if (p->flags & PROJECTILE_PLAYER) stepPlayerProjectile(j); // throwables.c
      else stepProjectile(j);
    }
  }
}

/* --------------------------------------------------------- burning */

uint8_t playerFireSeconds (PlayerData *player) {
  return player_fire[player - player_data];
}

uint8_t isGlowing (int entity_id) {
  for (int k = 0; k < MAX_GLOWING; k ++) if (glowing[k].seconds && glowing[k].id == entity_id) return 0x40;
  return 0;
}

// Tells everyone whether a player is on fire (entity flag 0x01), along
// with their sneaking, sprinting and glowing flags, which share the byte
static void broadcastFireFlag (PlayerData *player, uint8_t on) {
  uint8_t entry[3] = { 0, META_BYTE, isGlowing(player->client_fd) };
  if (on) entry[2] |= 0x01;
  if (player->flags & 0x04) entry[2] |= 0x02;
  if (player->flags & 0x08) entry[2] |= 0x08;
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    if (!seesDimension(k, player_dimension[player - player_data])) continue;
    sc_setEntityDataBytes(player_data[k].client_fd, player->client_fd, entry, 1);
  }
}

void setPlayerOnFire (PlayerData *player, uint8_t seconds) {
  int p = player - player_data;
  uint8_t was = player_fire[p];
  if (seconds > player_fire[p]) player_fire[p] = seconds;
  if (!was && player_fire[p]) broadcastFireFlag(player, true);
}

// Once per second: burning players take a point of damage, water puts
// the fire out
static void tickBurningPlayers () {
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    if (!player_fire[p]) continue;
    // Each loaded dimension's tick does its own players
    if (player_dimension[p] != current_dimension && player_data[p].client_fd != -1) continue;
    PlayerData *player = &player_data[p];
    // The dead and the disconnected stop burning (a respawn starts fresh)
    if (!isInPlayState(player->client_fd) || player->health == 0) {
      player_fire[p] = 0;
      continue;
    }
    if (
      isWater(getBlockAt(player->x, player->y, player->z)) ||
      isWater(getBlockAt(player->x, player->y + 1, player->z))
    ) {
      player_fire[p] = 0;
      broadcastFireFlag(player, false);
      continue;
    }
    player_fire[p] --;
    // No burn damage on top of lava's or a fire block's own: vanilla skips
    // it in lava, and in fire its invulnerability ticks absorb it
    block_t feet = getBlockAt(player->x, player->y, player->z);
    if (!isLavaBlock(feet) && !isFireBlock(feet))
      hurtEntity(player->client_fd, -1, D_on_fire, 1);
    if (player->health == 0) { player_fire[p] = 0; continue; }
    // Sent again each second, as sneaking or sprinting resends the byte
    broadcastFireFlag(player, player_fire[p] != 0);
  }
}

/* ------------------------------------------------------------ skeleton */

static void setSkeletonAiming (int i, uint8_t aiming) {
  if (!!(ext.state[i] & MS_AIMING) == aiming) return;
  ext.state[i] ^= MS_AIMING;
  uint8_t entry[3] = { META_MOB_FLAGS, META_BYTE, aiming ? 0x04 : 0x00 };
  broadcastMobData(i, entry, 1);
}

static void shootArrow (int i, PlayerData *target) {
  float x, y, z;
  getMobRenderPos(i, &x, &y, &z);
  // From just below the eyes (1.74) at a third of the player's height
  y += 1.64f;
  float dx = target->x + 0.5f - x;
  float dy = target->y + 0.6f - y;
  float dz = target->z + 0.5f - z;
  // Aim a little high to make up for the drop
  dy += sqrtf(dx * dx + dz * dz) * 0.2f;
  float len = sqrtf(dx * dx + dy * dy + dz * dz);
  if (len < 0.01f) return;
  // Vanilla: speed 1.6, spread 14 - 4 * difficulty
  float spread = 0.0172275f * (14 - difficulty * 4);
  dx = dx / len + randTriangle(spread);
  dy = dy / len + randTriangle(spread);
  dz = dz / len + randTriangle(spread);
  spawnProjectile(ENTITY_ARROW, i, x, y, z, dx * 1.6f, dy * 1.6f, dz * 1.6f);
  playMobSound(-2 - i, SOUND_SKELETON_SHOOT);
}

static void tickSkeleton (int i, PlayerData *target, int dist2, uint8_t second_tick, uint32_t r) {

  if (ext.timer[i]) ext.timer[i] --;
  // Skeletons notice players within 24 blocks
  if (target && dist2 > 24 * 24) target = NULL;

  if (target == NULL) {
    ext.state[i] &= ~MS_SEES;
    setSkeletonAiming(i, false);
    // Wander once per 4 seconds on average
    if (r % (4 * (unsigned int)TICKS_PER_SECOND) == 0) wander(i, r);
    return;
  }

  // Look for the target once per second
  if (second_tick) {
    if (mobSees(i, 1.74f, target)) ext.state[i] |= MS_SEES;
    else ext.state[i] &= ~MS_SEES;
  }
  uint8_t sees = ext.state[i] & MS_SEES;

  // Raise the bow at a target in range, then shoot every 2 seconds (once
  // per second on hard), starting a second after it took aim
  uint8_t aiming = sees && dist2 <= SKELETON_RANGE * SKELETON_RANGE && canAttack(target);
  if (aiming && !(ext.state[i] & MS_AIMING)) {
    uint8_t draw = SECONDS_TO_TICKS(1.0f);
    if (ext.timer[i] < draw) ext.timer[i] = draw;
  }
  setSkeletonAiming(i, aiming);
  if (aiming && ext.timer[i] == 0) {
    shootArrow(i, target);
    ext.timer[i] = SECONDS_TO_TICKS(difficulty == 3 ? SKELETON_SHOOT_SECONDS / 2 : SKELETON_SHOOT_SECONDS);
  }

  // Walk on step ticks: back off when too close, close in when too far or
  // out of sight, otherwise stand and face the target
  if (server_ticks % WALK_STEP_TICKS != 0) return;
  int dx = target->x - mob_data[i].x, dz = target->z - mob_data[i].z;
  int horizontal2 = dx * dx + dz * dz;
  uint8_t moved = false;
  if (horizontal2 < SKELETON_MIN_DISTANCE * SKELETON_MIN_DISTANCE) moved = stepRelative(i, target, -1, r);
  else if (horizontal2 > SKELETON_MAX_DISTANCE * SKELETON_MAX_DISTANCE || !sees) moved = stepRelative(i, target, 1, r);
  if (!moved) setMobYaw(i, angleToward(i, target));

}

/* --------------------------------------------------------------- blaze */

static void setBlazeCharged (int i, uint8_t charged) {
  if (!!(ext.state[i] & MS_CHARGED) == charged) return;
  ext.state[i] ^= MS_CHARGED;
  uint8_t entry[3] = { META_BLAZE_FLAGS, META_BYTE, charged ? 0x01 : 0x00 };
  broadcastMobData(i, entry, 1);
}

static void shootFireball (int i, PlayerData *target) {
  float x, y, z;
  getMobRenderPos(i, &x, &y, &z);
  // Aimed from the blaze's middle (0.9) at the player's middle, launched
  // half a block higher, more scattered the farther away the player is
  float dx = target->x + 0.5f - x;
  float dy = (float)target->y - y;
  float dz = target->z + 0.5f - z;
  float h = sqrtf(sqrtf(dx * dx + dy * dy + dz * dz)) * 0.5f;
  dx += randTriangle(2.297f * h);
  dz += randTriangle(2.297f * h);
  float len = sqrtf(dx * dx + dy * dy + dz * dz);
  if (len < 0.01f) return;
  // Starts at 0.1 blocks per tick and speeds up (see stepProjectile)
  float k = 0.1f / len;
  spawnProjectile(ENTITY_SMALL_FIREBALL, i, x, y + 1.4f, z, dx * k, dy * k, dz * k);
  playMobSound(-2 - i, SOUND_BLAZE_SHOOT);
}

static void tickBlaze (int i, PlayerData *target, int dist2, uint8_t second_tick, uint32_t r) {

  MobData *mob = &mob_data[i];
  if (ext.timer[i]) ext.timer[i] --;
  if (target && dist2 > 32 * 32) target = NULL;

  if (target && second_tick) {
    if (mobSees(i, 1.53f, target)) ext.state[i] |= MS_SEES;
    else ext.state[i] &= ~MS_SEES;
  }
  uint8_t sees = target && (ext.state[i] & MS_SEES);
  uint8_t in_range = sees && dist2 <= BLAZE_RANGE * BLAZE_RANGE && canAttack(target);

  // Volleys: charge (on fire), then 3 fireballs, then cool down
  uint8_t step = ext.state[i] & MS_STEP;
  if (step == 0) {
    if (ext.timer[i] == 0 && in_range) {
      step = 1;
      ext.timer[i] = SECONDS_TO_TICKS(BLAZE_CHARGE_SECONDS);
      setBlazeCharged(i, true);
    }
  } else if (!in_range) {
    // Lost the target halfway: start over
    step = 0;
    ext.timer[i] = SECONDS_TO_TICKS(BLAZE_CHARGE_SECONDS);
    setBlazeCharged(i, false);
  } else if (ext.timer[i] == 0) {
    shootFireball(i, target);
    if (step < 3) {
      step ++;
      ext.timer[i] = SECONDS_TO_TICKS(BLAZE_SHOT_GAP_SECONDS);
    } else {
      step = 0;
      float rest = BLAZE_VOLLEY_SECONDS - BLAZE_CHARGE_SECONDS - 2 * BLAZE_SHOT_GAP_SECONDS;
      ext.timer[i] = SECONDS_TO_TICKS(rest > 0 ? rest : 0.1f);
      setBlazeCharged(i, false);
    }
  }
  ext.state[i] = (ext.state[i] & ~MS_STEP) | step;

  // Hits players it touches once per second
  if (target && second_tick && isTouching(mob, target) && canAttack(target)) {
    hurtEntity(target->client_fd, -2 - i, D_mob_attack, BLAZE_ATTACK_DAMAGE);
  }

  // Fly on step ticks
  if (server_ticks % BLAZE_STEP_TICKS != 0) return;
  int sx = 0, sy = 0, sz = 0;

  // The nearest spawner of the fortress it's in: its leash
  int hx = 0, hz = 0, leashed = 0;
  {
    int xs[4], ys[4], zs[4];
    int n = getNetherFortressSpawners(mob->x, mob->z, xs, ys, zs, 4);
    int best = 0x7FFFFFFF;
    for (int k = 0; k < n; k ++) {
      int dx = xs[k] - mob->x, dz = zs[k] - mob->z;
      if (dx * dx + dz * dz < best) { best = dx * dx + dz * dz; hx = xs[k]; hz = zs[k]; leashed = 1; }
    }
    // Far from any spawner (a blaze from elsewhere): no leash
    if (best > 48 * 48) leashed = 0;
  }
  int far_home = leashed && (abs(mob->x - hx) > BLAZE_LEASH || abs(mob->z - hz) > BLAZE_LEASH);

  if (target && leashed && (abs(target->x - hx) > BLAZE_LEASH_CHASE || abs(target->z - hz) > BLAZE_LEASH_CHASE)) {
    // The player left the spawner's area: hover back home, keep shooting
    // if it still sees them (in_range above)
    sx = signOf(hx - mob->x) * (abs(hx - mob->x) > BLAZE_LEASH);
    sz = signOf(hz - mob->z) * (abs(hz - mob->z) > BLAZE_LEASH);
    if (mob->y < target->y + 1) sy = 1;
    else if (mob->y > target->y + 3) sy = -1;
  } else if (target) {
    int dx = target->x - mob->x, dz = target->z - mob->z;
    // Hover 1 to 3 blocks above the target's feet
    if (mob->y < target->y + 1) sy = 1;
    else if (mob->y > target->y + 3) sy = -1;
    // Close in when far away or out of sight, drift around otherwise
    if (dx * dx + dz * dz > 10 * 10 || !sees) {
      sx = signOf(dx); sz = signOf(dz);
    } else if ((r & 3) == 0) {
      sx = (int)((r >> 2) % 3) - 1; sz = (int)((r >> 4) % 3) - 1;
    }
  } else if (far_home) {
    // Idle and away from its spawner: drift back
    sx = signOf(hx - mob->x); sz = signOf(hz - mob->z);
  } else if (r % (3 * (unsigned int)TICKS_PER_SECOND / BLAZE_STEP_TICKS + 1) == 0) {
    // Drift about idly every few seconds
    sx = (int)((r >> 2) % 3) - 1; sz = (int)((r >> 4) % 3) - 1;
    sy = ((r >> 6) & 3) == 0 ? (int)((r >> 8) & 1) * 2 - 1 : 0;
  }
  if (sx || sy || sz) flyMob(i, sx, sy, sz);
  if (target) setMobYaw(i, angleToward(i, target));
  else if (sx || sz) setMobYaw(i, angleOf(sx, sz));

}

/* ------------------------------------------------------------ enderman */

// Finds a Y near y to stand at in column (x, z): solid ground, room for a
// mob `height` blocks tall, no fluids. Returns -1 if there's none.
static int findStandY (short x, int y, short z, int height) {
  int top = current_dimension == DIM_the_nether ? 120 : 250;
  for (int fy = y + 4; fy >= y - 4; fy --) {
    if (fy < 1 || fy > top) continue;
    if (isMobPassable(getBlockAt(x, fy - 1, z))) continue;
    int ok = true;
    for (int h = 0; h < height && ok; h ++) ok = isMobSpawnable(getBlockAt(x, fy + h, z));
    if (ok) return fy;
  }
  return -1;
}

int mobStandY (short x, int y, short z, int height) {
  return findStandY(x, y, z, height);
}

// Teleports a mob to a free spot near (x, y, z), within `range` blocks
// sideways. Returns whether it went.
static uint8_t teleportMob (int i, int x, int y, int z, int range) {
  for (int attempt = 0; attempt < 8; attempt ++) {
    uint32_t r = fast_rand();
    short tx = x + (int)(r % (2 * range + 1)) - range;
    short tz = z + (int)((r >> 12) % (2 * range + 1)) - range;
    int ty = findStandY(tx, y, tz, mob_data[i].type == MOB_ENDERMAN ? 3 : 2);
    if (ty < 0) continue;
    if (tx == mob_data[i].x && tz == mob_data[i].z) continue;
    int taken = false;
    for (int j = 0; j < MAX_MOBS && !taken; j ++) {
      if (j == i || mob_data[j].type == 0 || mob_dimension[j] != current_dimension) continue;
      taken = mob_data[j].x == tx && mob_data[j].z == tz && abs((int)mob_data[j].y - ty) < 3;
    }
    if (taken) continue;
    mob_data[i].x = tx;
    mob_data[i].y = ty;
    mob_data[i].z = tz;
    // Straight there, with portal particles and the teleport sound
    snapMobRender(i);
    for (int k = 0; k < MAX_PLAYERS; k ++) {
      if (!seesHere(k)) continue;
      sc_entityEvent(player_data[k].client_fd, -2 - i, 46);
    }
    playMobSound(-2 - i, SOUND_ENDERMAN_TELEPORT);
    return true;
  }
  return false;
}

// Up to 16 blocks toward a player (vanilla), give or take 4
static uint8_t teleportToward (int i, PlayerData *player) {
  float dx = player->x - mob_data[i].x, dy = (float)player->y - mob_data[i].y, dz = player->z - mob_data[i].z;
  float len = sqrtf(dx * dx + dy * dy + dz * dz);
  if (len < 1.0f) return false;
  float k = (len > 16.0f ? 16.0f : len - 2.0f) / len;
  return teleportMob(i, mob_data[i].x + (int)(dx * k), mob_data[i].y + (int)(dy * k), mob_data[i].z + (int)(dz * k), 4);
}

static void angerEnderman (int i, PlayerData *player, uint8_t stared) {
  uint8_t was_angry = ext.state[i] & ME_ANGRY;
  uint8_t state = ME_ANGRY | (uint8_t)(player - player_data);
  if (stared || (was_angry && (ext.state[i] & ME_STARED))) state |= ME_STARED;
  ext.state[i] = state;
  ext.timer[i] = ENDERMAN_ANGER_SECONDS;
  if (was_angry) return;
  // Mouth open; "stared at" first, so the client plays the stare sound
  uint8_t entries[6] = {
    META_ENDERMAN_STARED, META_BOOLEAN, (state & ME_STARED) ? 1 : 0,
    META_ENDERMAN_CREEPY, META_BOOLEAN, 1
  };
  broadcastMobData(i, entries, 2);
}

static void calmEnderman (int i) {
  uint8_t was_angry = ext.state[i] & ME_ANGRY;
  ext.state[i] = 0;
  ext.timer[i] = 0;
  if (!was_angry) return;
  uint8_t entry[3] = { META_ENDERMAN_CREEPY, META_BOOLEAN, 0 };
  broadcastMobData(i, entry, 1);
}

// Whether a player looks at an enderman's head (vanilla: within an angle
// that shrinks with distance). Only whole-block player positions are known,
// so the angle is a little wider to make up for that.
static uint8_t isStaredAt (int i, PlayerData *player) {
  if (player->inventory_items[39] == I_carved_pumpkin) return false;
  float ex, ey, ez;
  getMobRenderPos(i, &ex, &ey, &ez);
  ey += 2.55f;
  float px = player->x + 0.5f, py = player->y + 1.62f, pz = player->z + 0.5f;
  float dx = ex - px, dy = ey - py, dz = ez - pz;
  float d = sqrtf(dx * dx + dy * dy + dz * dz);
  if (d < 1.0f || d > 64.0f) return false;
  float yaw = player->yaw * (PI_F / 127.0f);
  float pitch = player->pitch * (PI_F / 2.0f / 127.0f);
  float cp = cosf(pitch);
  float dot = (-sinf(yaw) * cp * dx - sinf(pitch) * dy + cosf(yaw) * cp * dz) / d;
  // Vanilla: dot > 1 - 0.025 / d, an angle of about sqrt(0.05 / d)
  if (dot < cosf(sqrtf(0.05f / d) + 0.4f / d)) return false;
  return hasLineOfSight(px, py, pz, ex, ey, ez);
}

static void tickEnderman (int i, PlayerData *nearest, int nearest_dist2, uint8_t second_tick, uint32_t r) {

  MobData *mob = &mob_data[i];
  PlayerData *target = NULL;
  if (ext.state[i] & ME_ANGRY) {
    target = &player_data[ext.state[i] & ME_TARGET];
    if (target->client_fd == -1 || !isTargetable(target)) {
      calmEnderman(i);
      target = NULL;
    }
  }

  if (target == NULL) {
    // Neutral: gets angry at players who stare at it
    if (ENDERMAN_STARE_ANGER && second_tick && nearest && nearest_dist2 <= 64 * 64) {
      for (int k = 0; k < MAX_PLAYERS; k ++) {
        PlayerData *player = &player_data[k];
        if (player->client_fd == -1 || !isTargetable(player)) continue;
        if (abs(player->x - mob->x) + abs(player->z - mob->z) > 64) continue;
        if (!isStaredAt(i, player)) continue;
        angerEnderman(i, player, true);
        target = player;
        break;
      }
    }
    if (target == NULL) {
      if (r % (4 * (unsigned int)TICKS_PER_SECOND) == 0) wander(i, r);
      return;
    }
  }

  int dx = target->x - mob->x, dy = (int)target->y - mob->y, dz = target->z - mob->z;
  uint8_t touching = isTouching(mob, target);

  if (second_tick) {
    // Calms down a while after the last hit or stare
    if (ext.timer[i] <= 1) {
      calmEnderman(i);
      return;
    }
    ext.timer[i] --;
    // More than 16 blocks away for 2 seconds: teleports closer
    if (dx * dx + dy * dy + dz * dz > 16 * 16) {
      uint8_t far = (ext.state[i] & ME_FAR) + ME_FAR_ONE;
      if (far >= 2 * ME_FAR_ONE) {
        far = 0;
        teleportToward(i, target);
      }
      ext.state[i] = (ext.state[i] & ~ME_FAR) | (far & ME_FAR);
    } else ext.state[i] &= ~ME_FAR;
    // Hits a player it touches, once per second
    if (touching && canAttack(target)) {
      for (int k = 0; k < MAX_PLAYERS; k ++) {
        if (!seesHere(k)) continue;
        sc_entityAnimation(player_data[k].client_fd, -2 - i, 0);
      }
      hurtEntity(target->client_fd, -2 - i, D_mob_attack, ENDERMAN_ATTACK_DAMAGE);
      return;
    }
  }

  // Runs at the target
  if (touching || server_ticks % ENDERMAN_RUN_STEP_TICKS != 0) return;
  if (!stepRelative(i, target, 1, r)) setMobYaw(i, angleToward(i, target));

}

/* ------------------------------------------------------------ creeper */

// Set Entity Data: the creeper's swell direction (index 16, a VarInt):
// 1 swells, -1 deflates; the client animates it from that
static void sendCreeperSwell (int client_fd, int i, int dir) {
  int id = -2 - i;
  uint32_t v = (uint32_t)dir;
  writeVarInt(client_fd, 1 + sizeVarInt(id) + 2 + sizeVarInt(v) + 1);
  writeByte(client_fd, 0x5C);
  writeVarInt(client_fd, id);
  writeByte(client_fd, META_CREEPER_SWELL);
  writeByte(client_fd, META_VARINT);
  writeVarInt(client_fd, v);
  writeByte(client_fd, 0xFF);
}

static void setCreeperSwelling (int i, uint8_t on) {
  if (!!(ext.state[i] & CR_SWELLING) == on) return;
  ext.state[i] ^= CR_SWELLING;
  for (int j = 0; j < MAX_PLAYERS; j ++) {
    if (!seesHere(j)) continue;
    sendCreeperSwell(player_data[j].client_fd, i, on ? 1 : -1);
  }
}

// One step toward a target on the axis with farther to go (the other if
// that's blocked), like zombies and golems. Returns whether it moved.
static uint8_t stepToward (int i, short tx, short tz, uint32_t r, PlayerData *toward) {
  MobData *mob = &mob_data[i];
  int dx = tx - mob->x, dz = tz - mob->z;
  if (dx == 0 && dz == 0) return false;
  uint8_t yaw = angleOf(dx, dz);
  int ax1 = abs(dx) > abs(dz) || (abs(dx) == abs(dz) && (r & 1));
  short x1 = mob->x + (ax1 ? signOf(dx) : 0), z1 = mob->z + (ax1 ? 0 : signOf(dz));
  short x2 = mob->x + (ax1 ? 0 : signOf(dx)), z2 = mob->z + (ax1 ? signOf(dz) : 0);
  if (moveMob(i, x1, z1, yaw, r, toward)) return true;
  if ((x2 != mob->x || z2 != mob->z) && moveMob(i, x2, z2, yaw, r, toward)) return true;
  setMobYaw(i, yaw);
  return false;
}

// Vanilla Creeper: walks at players it sees within 16 blocks; within 3 it
// stops and swells (hissing) for 1.5 s, then blows up (power 3, blocks
// break, 1 in 3 drop). Past 7 blocks or out of sight it deflates again.
static void tickCreeper (int i, PlayerData *target, int dist2, uint8_t second_tick, uint32_t r) {

  MobData *mob = &mob_data[i];
  if (target && (dist2 > CREEPER_FOLLOW_RANGE * CREEPER_FOLLOW_RANGE || !canAttack(target))) target = NULL;
  if (!target) ext.state[i] &= ~MS_SEES;
  else if (second_tick || !(ext.state[i] & MS_SEES)) {
    if (mobSees(i, 1.45f, target)) ext.state[i] |= MS_SEES;
    else ext.state[i] &= ~MS_SEES;
  }
  uint8_t sees = target && (ext.state[i] & MS_SEES);

  // SwellGoal: runs while swelling or with the target within 3 blocks,
  // swells while it's within 7 and in sight
  uint8_t swell_goal = target && ((ext.state[i] & CR_SWELLING) || dist2 < 3 * 3);
  int dir = swell_goal && dist2 <= 7 * 7 && sees ? 1 : -1;
  int swell = ext.timer[i];
  if (dir > 0 && swell == 0) {
    // The hiss (vanilla: pitch 0.5)
    for (int j = 0; j < MAX_PLAYERS; j ++) {
      if (!seesHere(j)) continue;
      sc_entitySoundEffect(player_data[j].client_fd, SOUND_CREEPER_PRIMED, SOUND_CATEGORY_HOSTILE, -2 - i, 1.0f, 0.5f);
    }
  }
  setCreeperSwelling(i, dir > 0);
  swell += dir * VANILLA_TICKS;
  if (swell < 0) swell = 0;
  if (swell >= CREEPER_SWELL_TICKS) {
    // At its feet; it isn't hurt by its own blast, and goes without a death
    // animation or drops (vanilla discard)
    explode(mob->x + 0.5, mob->y, mob->z + 0.5, CREEPER_EXPLOSION_POWER,
      EXPLODE_BREAK | EXPLODE_DECAY, D_player_explosion, i, NULL);
    removeMob(i);
    return;
  }
  ext.timer[i] = (uint8_t)swell;

  // Swelling (the goal holds it still), facing the player
  if (swell_goal) {
    setMobYaw(i, angleToward(i, target));
    return;
  }
  if (!sees) {
    if (r % (4 * (unsigned int)TICKS_PER_SECOND) == 0) wander(i, r);
    return;
  }
  if (server_ticks % WALK_STEP_TICKS != 0) return;
  stepToward(i, target->x, target->z, r, target);

}

/* ------------------------------------------------------------- spider */

// Whether a spider is in the light that keeps it calm (vanilla: brightness
// 0.5, block or sky light 12): the Overworld's daylight under open sky, or
// near a placed light
static uint8_t spiderInLight (int i) {
  MobData *mob = &mob_data[i];
  uint8_t day = world_time < 13000 || world_time > 23460;
  if (current_dimension == DIM_overworld && day && seesSky(mob->x, mob->y + 1, mob->z)) return true;
  return placedLightAtLeast(mob->x, mob->y, mob->z, 12);
}

// Whether a wall touches the spider's side (it clings to it, vanilla's
// horizontalCollision makes it climb)
static uint8_t spiderOnWall (int i) {
  MobData *mob = &mob_data[i];
  static const int8_t sides[4][2] = { {1, 0}, {-1, 0}, {0, 1}, {0, -1} };
  for (int k = 0; k < 4; k ++) {
    if (!isMobPassable(getBlockAt(mob->x + sides[k][0], mob->y, mob->z + sides[k][1]))) return true;
  }
  return false;
}

// Vanilla Spider: hunts players it sees within 16 blocks in the dark (and
// keeps after them 3 s out of sight), leaves them alone in light of 12 or
// more (daylight) unless hit, bites for 2 once a second, leaps the last
// few blocks, and climbs walls in its way.
static void tickSpider (int i, PlayerData *nearest, int nearest_dist2, uint8_t second_tick, uint32_t r) {

  MobData *mob = &mob_data[i];
  if (second_tick) {
    if (spiderInLight(i)) ext.state[i] |= SP_BRIGHT;
    else ext.state[i] &= ~SP_BRIGHT;
    if (ext.timer[i] && -- ext.timer[i] == 0) ext.state[i] &= ~(SP_ANGRY | SP_HUNTING);
  }
  uint8_t bright = ext.state[i] & SP_BRIGHT;

  PlayerData *target = NULL;
  if (ext.state[i] & (SP_ANGRY | SP_HUNTING)) {
    target = &player_data[ext.state[i] & SP_TARGET];
    if (target->client_fd == -1 || !canAttack(target)) {
      ext.state[i] &= ~(SP_ANGRY | SP_HUNTING);
      target = NULL;
    }
  }
  uint8_t tracked = target != NULL;
  if (!tracked && !bright && nearest && nearest_dist2 <= SPIDER_FOLLOW_RANGE * SPIDER_FOLLOW_RANGE && canAttack(nearest)) target = nearest;
  // In the light it loses interest (vanilla: 1 in 100 per tick, about 18%
  // per second)
  if (target && bright && second_tick && r % 100 < 18) {
    ext.state[i] &= ~(SP_ANGRY | SP_HUNTING);
    target = NULL;
    tracked = false;
  }
  if (target && (second_tick || !tracked)) {
    if (mobSees(i, 0.65f, target)) ext.state[i] |= MS_SEES;
    else ext.state[i] &= ~MS_SEES;
  }
  uint8_t sees = target && (ext.state[i] & MS_SEES);
  if (target && !tracked) {
    // A new target: only one it sees
    if (sees) {
      ext.state[i] = (ext.state[i] & ~SP_TARGET) | SP_HUNTING | (uint8_t)(target - player_data);
      ext.timer[i] = 3;
    } else target = NULL;
  } else if (target && sees && !(ext.state[i] & SP_ANGRY)) {
    // Seen again: remembered for another 3 s
    ext.timer[i] = 3;
  }

  // Nothing under it and no wall to cling to: it falls
  block_t below = mob->y > 0 ? getBlockAt(mob->x, mob->y - 1, mob->z) : B_bedrock;
  uint8_t on_wall = spiderOnWall(i);
  uint8_t airborne = isMobPassable(below) && !isWater(below);
  if (airborne && !on_wall) {
    mob->y --;
    return;
  }

  if (target == NULL) {
    if (!airborne && r % (4 * (unsigned int)TICKS_PER_SECOND) == 0) wander(i, r);
    return;
  }

  if (isTouching(mob, target)) {
    if (second_tick) hurtEntity(target->client_fd, -2 - i, D_mob_attack, SPIDER_ATTACK_DAMAGE);
    setMobYaw(i, angleToward(i, target));
    return;
  }
  if (server_ticks % SPIDER_STEP_TICKS != 0) return;

  int dx = target->x - mob->x, dz = target->z - mob->z;
  // The way to go: the axis with farther to go
  int sx = 0, sz = 0;
  if (abs(dx) > abs(dz) || (abs(dx) == abs(dz) && (r & 1))) sx = signOf(dx);
  else sz = signOf(dz);

  if (airborne) {
    // On a wall: over the top if there's room, else further up
    short nx = mob->x + sx, nz = mob->z + sz;
    if ((sx || sz) && isMobPassable(getBlockAt(nx, mob->y, nz)) && isMobPassable(getBlockAt(nx, mob->y + 1, nz))) {
      mob->x = nx;
      mob->z = nz;
      setMobYaw(i, angleOf(sx, sz));
    } else if (mob->y < 250 && isMobPassable(getBlockAt(mob->x, mob->y + 2, mob->z))) {
      mob->y ++;
    }
    return;
  }

  // Leaps at a player 2 to 4 blocks away (vanilla LeapAtTargetGoal): two
  // blocks in one step, now and then
  int steps = (dx * dx + dz * dz >= 4 && dx * dx + dz * dz <= 16 && ((r >> 3) & 1)) ? 2 : 1;
  for (int s = 0; s < steps; s ++) {
    if (stepToward(i, target->x, target->z, r, target)) continue;
    // A wall in the way: up it, if there's room above
    if ((sx || sz) && !isMobPassable(getBlockAt(mob->x + sx, mob->y + 1, mob->z + sz)) &&
        mob->y < 250 && isMobPassable(getBlockAt(mob->x, mob->y + 2, mob->z))) {
      mob->y ++;
    }
    break;
  }

}

/* ------------------------------------------------------------- piglin */

// Vanilla 1.21.8 gameplay/piglin_bartering, one roll per gold ingot, all
// 19 entries at their weights (total 469: ender pearls 10/469 = 2.1% a
// trade). The potions, water bottle and Soul Speed book (level 1 to 3,
// like enchant_randomly) carry their components (src/potions.c). The Soul
// Speed iron boots come without the enchantment, and the dried ghast is
// only an item here (it can't be placed).
typedef struct { uint16_t item; uint8_t min, max, weight; } BarterEntry;
static const BarterEntry barter_table[] = {
  { VI_SOUL_SPEED_BOOK, 1, 1, 5 }, { I_iron_boots, 1, 1, 8 },
  { VI_FIRE_RES_POTION, 1, 1, 8 }, { VI_FIRE_RES_SPLASH, 1, 1, 8 }, { VI_WATER_BOTTLE, 1, 1, 10 },
  { I_iron_nugget, 10, 36, 10 }, { I_ender_pearl, 2, 4, 10 }, { I_dried_ghast, 1, 1, 10 },
  { I_string, 3, 9, 20 }, { I_quartz, 5, 12, 20 }, { I_obsidian, 1, 1, 40 },
  { I_crying_obsidian, 1, 3, 40 }, { I_fire_charge, 1, 1, 40 }, { I_leather, 2, 4, 40 },
  { I_soul_sand, 2, 8, 40 }, { I_nether_brick, 2, 8, 40 }, { I_spectral_arrow, 6, 12, 40 },
  { I_gravel, 8, 16, 40 }, { I_blackstone, 8, 16, 40 }
};
#define BARTER_ENTRIES (sizeof(barter_table) / sizeof(barter_table[0]))

// Piglin eye height (vanilla 1.79)
#define PIGLIN_EYES 1.79f

// (in the dimension being worked on)
static uint8_t isLivePiglin (int j) {
  return mob_data[j].type == MOB_PIGLIN && (mob_data[j].data & 31) != 0 && mob_dimension[j] == current_dimension;
}

// Any piece of gold armor keeps piglins neutral (#piglin_safe_armor)
static uint8_t wearsGold (PlayerData *player) {
  for (int s = 36; s < 40; s ++) {
    uint16_t item = player->inventory_items[s];
    if (item >= I_golden_helmet && item <= I_golden_boots) return true;
  }
  return false;
}

uint8_t isPiglinGuarded (int block) {
  // Vanilla #guarded_by_piglins, of the blocks bareiron has
  return block == B_gold_block || block == B_gold_ore || block == B_nether_gold_ore ||
    block == B_gilded_blackstone || block == B_chest || block == B_ender_chest;
}

static void setPiglinAggro (int i, uint8_t on) {
  if (!!(ext.state[i] & PG_AGGRO) == on) return;
  ext.state[i] ^= PG_AGGRO;
  // Aggressive with a sword in hand: the client raises it
  uint8_t entry[3] = { META_MOB_FLAGS, META_BYTE, on ? 0x04 : 0x00 };
  broadcastMobData(i, entry, 1);
}

// The off hand shows the gold being admired (the client's admiring pose)
static void setPiglinOffhand (int i, uint16_t item) {
  for (int j = 0; j < MAX_PLAYERS; j ++) {
    if (!seesHere(j)) continue;
    sc_setEquipment(player_data[j].client_fd, -2 - i, 1, item);
  }
}

static void angerPiglin (int i, PlayerData *player) {
  uint8_t was = ext.state[i] & PG_ANGRY;
  ext.state[i] = (ext.state[i] & (PG_AGGRO | PG_NOADMIRE)) | PG_ANGRY | (uint8_t)(player - player_data);
  ext.timer[i] = PIGLIN_ANGER_SECONDS;
  if (!was) playMobSound(-2 - i, SOUND_PIGLIN_ANGRY);
}

void angerPiglinsNear (short x, int y, short z, PlayerData *player, uint8_t need_sight) {
  if (player == NULL || !isTargetable(player)) return;
  for (int j = 0; j < MAX_MOBS; j ++) {
    if (!isLivePiglin(j)) continue;
    MobData *mob = &mob_data[j];
    if (abs(mob->x - x) > PIGLIN_ALERT_RANGE || abs(mob->z - z) > PIGLIN_ALERT_RANGE || abs((int)mob->y - y) > PIGLIN_ALERT_RANGE) continue;
    if (need_sight) {
      // Vanilla angerNearbyPiglins: only idle ones (not admiring gold)
      // that see the player
      if (ext.pg_admire[j]) continue;
      if (!mobSees(j, PIGLIN_EYES, player)) continue;
    }
    angerPiglin(j, player);
  }
}

static void startAdmiring (int i) {
  ext.pg_admire[i] = SECONDS_TO_TICKS(PIGLIN_ADMIRE_SECONDS);
  setPiglinAggro(i, false);
  setPiglinOffhand(i, I_gold_ingot);
  playMobSound(-2 - i, SOUND_PIGLIN_ADMIRING);
}

// Whether piglin i takes a gold ingot now: not busy with one, and not
// hit by a player lately
static uint8_t wantsGold (int i) {
  return ext.pg_admire[i] == 0 && !(ext.state[i] & PG_NOADMIRE);
}

// Done admiring: one roll of the barter table, thrown toward the nearest
// player within 16 blocks (vanilla throwItemsTowardPlayer: from 0.3 below
// the eyes at 0.3 blocks per tick), else in a random direction
static void barter (int i) {
  uint32_t r = fast_rand();
  int total = 0;
  for (unsigned k = 0; k < BARTER_ENTRIES; k ++) total += barter_table[k].weight;
  int pick = (int)(r % (uint32_t)total);
  const BarterEntry *e = &barter_table[0];
  for (unsigned k = 0; k < BARTER_ENTRIES; k ++) {
    if (pick < barter_table[k].weight) { e = &barter_table[k]; break; }
    pick -= barter_table[k].weight;
  }
  uint8_t count = e->min + (uint8_t)((r >> 16) % (uint32_t)(e->max - e->min + 1));
  uint16_t item = e->item;
  if (item == VI_SOUL_SPEED_BOOK) item += (r >> 24) % 3;

  float x, y, z;
  getMobRenderPos(i, &x, &y, &z);
  y += PIGLIN_EYES - 0.3f;
  PlayerData *to = NULL;
  int best = 16 * 16 + 1;
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    PlayerData *player = &player_data[k];
    if (!seesHere(k) || player->health == 0) continue;
    int dx = player->x - mob_data[i].x, dy = (int)player->y - mob_data[i].y, dz = player->z - mob_data[i].z;
    int d = dx * dx + dy * dy + dz * dz;
    if (d < best) { best = d; to = player; }
  }
  float dx, dy, dz;
  if (to != NULL) {
    dx = to->x + 0.5f - x;
    dy = to->y + 1.0f - y;
    dz = to->z + 0.5f - z;
    setMobYaw(i, angleToward(i, to));
  } else {
    float a = randFloat() * 2 * PI_F;
    dx = cosf(a); dy = 0.0f; dz = sinf(a);
  }
  float len = sqrtf(dx * dx + dy * dy + dz * dz);
  if (len < 0.01f) { dx = 0; dy = 1; dz = 0; len = 1; }
  float k = 0.3f / len;
  dropItemThrown(x, y, z, dx * k, dy * k, dz * k, item, count, SECONDS_TO_TICKS(0.5f));
}

// Hit or killed by a player: the piglins around it go after them too
static void alertPiglins (int i, PlayerData *player) {
  angerPiglinsNear(mob_data[i].x, mob_data[i].y, mob_data[i].z, player, false);
}

uint8_t onMobInteract (int i, PlayerData *player) {
  if (!isLivePiglin(i) || player->health == 0) return false;
  // A gold ingot in the main hand, or else the off hand
  uint8_t slot = player->hotbar;
  if (player->inventory_items[slot] != I_gold_ingot || player->inventory_count[slot] == 0) slot = 40;
  if (player->inventory_items[slot] != I_gold_ingot || player->inventory_count[slot] == 0) return false;
  if (!wantsGold(i)) return false;
  if (GAMEMODE != 1) {
    if (-- player->inventory_count[slot] == 0) player->inventory_items[slot] = 0;
  }
  sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), player->inventory_count[slot], player->inventory_items[slot]);
  startAdmiring(i);
  return true;
}

void onMobKilled (int i, PlayerData *killer, uint32_t r) {
  if (mob_data[i].type != MOB_PIGLIN) return;
  if (killer != NULL) {
    alertPiglins(i, killer);
    // The gold it held (picked-up items always drop), and its sword 8.5%
    // of the time (vanilla equipment drop chance)
    if (ext.pg_admire[i]) givePlayerItem(killer, I_gold_ingot, 1);
    if ((r >> 16) % 200 < 17) givePlayerItem(killer, I_golden_sword, 1);
  }
  ext.pg_admire[i] = 0;
}

static void tickPiglin (int i, uint8_t second_tick, uint32_t r) {

  MobData *mob = &mob_data[i];
  uint8_t st = ext.state[i];

  // Anger wears off PIGLIN_ANGER_SECONDS after the last provocation; gold
  // is welcome again PIGLIN_NO_ADMIRE_SECONDS after the last hit
  if (second_tick && (st & PG_ANGRY)) {
    if (ext.timer[i] <= 1) {
      st &= ~(PG_ANGRY | PG_NOADMIRE);
      ext.timer[i] = 0;
    } else if (-- ext.timer[i] <= PIGLIN_ANGER_SECONDS - PIGLIN_NO_ADMIRE_SECONDS) st &= ~PG_NOADMIRE;
  }

  // Admiring a gold ingot: stands still, then barters
  if (ext.pg_admire[i]) {
    ext.state[i] = st;
    setPiglinAggro(i, false);
    if (-- ext.pg_admire[i] == 0) {
      setPiglinOffhand(i, 0);
      barter(i);
    }
    return;
  }

  PlayerData *target = NULL;
  if (st & PG_ANGRY) {
    target = &player_data[st & PG_TARGET];
    if (target->client_fd == -1 || !isTargetable(target)) {
      st &= ~(PG_ANGRY | PG_NOADMIRE);
      ext.timer[i] = 0;
      target = NULL;
    }
  } else if (st & PG_HUNT) {
    // Stops as soon as the player puts on gold
    target = &player_data[st & PG_TARGET];
    if (target->client_fd == -1 || !canAttack(target) || wearsGold(target)) {
      st &= ~PG_HUNT;
      target = NULL;
    }
  }
  // Once a second: the nearest player without gold armor it can see
  if (second_tick && !(st & PG_ANGRY)) {
    PlayerData *best = NULL;
    int best_d = PIGLIN_FOLLOW_RANGE * PIGLIN_FOLLOW_RANGE + 1;
    for (int k = 0; k < MAX_PLAYERS; k ++) {
      PlayerData *player = &player_data[k];
      if (player->client_fd == -1 || !canAttack(player) || wearsGold(player)) continue;
      int dx = player->x - mob->x, dy = (int)player->y - mob->y, dz = player->z - mob->z;
      int d = dx * dx + dy * dy + dz * dz;
      if (d >= best_d || !mobSees(i, PIGLIN_EYES, player)) continue;
      best_d = d;
      best = player;
    }
    if (best) st = (st & ~PG_TARGET) | PG_HUNT | (uint8_t)(best - player_data);
    else st &= ~PG_HUNT;
    target = best;
  }
  ext.state[i] = st;

  // Gold ingots lying around draw it away from anything but a fight it was
  // provoked into (vanilla: a hit piglin doesn't want gold for 20 s)
  if (!(st & PG_NOADMIRE) && (second_tick || server_ticks % PIGLIN_STEP_TICKS == 0)) {
    float ox, oy, oz;
    uint8_t ready;
    float cx = mob->x + 0.5f, cz = mob->z + 0.5f;
    int d = findDropNear(cx, mob->y, cz, I_gold_ingot, PIGLIN_ITEM_RANGE, &ox, &oy, &oz, &ready);
    if (d >= 0) {
      setPiglinAggro(i, false);
      float ddy = oy - mob->y;
      if (fabsf(ox - cx) <= 1.5f && fabsf(oz - cz) <= 1.5f && ddy > -1.0f && ddy < 2.0f) {
        // Within reach: picks one up once it can be
        if (ready) {
          takeOneFromDrop(d, -2 - i);
          startAdmiring(i);
        }
        return;
      }
      if (server_ticks % PIGLIN_STEP_TICKS == 0) stepToward(i, (short)floorf(ox), (short)floorf(oz), r, NULL);
      return;
    }
  }

  setPiglinAggro(i, target != NULL);
  if (target == NULL) {
    if (r % (4 * (unsigned int)TICKS_PER_SECOND) == 0) wander(i, r);
    return;
  }

  // Golden sword: hits a player it touches and sees, once a second
  if (isTouching(mob, target)) {
    setMobYaw(i, angleToward(i, target));
    if (second_tick && canAttack(target) && mobSees(i, PIGLIN_EYES, target)) {
      for (int k = 0; k < MAX_PLAYERS; k ++) {
        if (!seesHere(k)) continue;
        sc_entityAnimation(player_data[k].client_fd, -2 - i, 0);
      }
      hurtEntity(target->client_fd, -2 - i, D_mob_attack, PIGLIN_ATTACK_DAMAGE);
    }
    return;
  }
  if (server_ticks % PIGLIN_STEP_TICKS != 0) return;
  stepToward(i, target->x, target->z, r, target);

}

/* --------------------------------------------------------- iron golem */

// Vanilla golems go after hostile mobs, but never creepers
static uint8_t isGolemPrey (uint8_t type) {
  return type == MOB_ZOMBIE || type == MOB_SKELETON || type == MOB_SPIDER;
}

// Neutral: walks around until a player hits it (onMobHurt) or a zombie or
// skeleton comes near, then goes after it and hits it once a second
static void tickGolem (int i, uint8_t second_tick, uint32_t r) {

  MobData *mob = &mob_data[i];
  uint8_t state = ext.state[i];
  int t = state & GM_TARGET;
  PlayerData *player = NULL;
  int prey = -1;

  if (state & GM_ANGRY) {
    player = &player_data[t];
    if (player->client_fd == -1 || !isTargetable(player)) player = NULL;
  } else if (state & GM_HUNT) {
    if (mob_data[t].type != 0 && (mob_data[t].data & 31) && isGolemPrey(mob_data[t].type) && mob_dimension[t] == current_dimension) prey = t;
  }

  if (second_tick) {
    if (ext.timer[i] && -- ext.timer[i] == 0) { player = NULL; prey = -1; }
    if (player == NULL && prey < 0) {
      // The nearest zombie or skeleton in range
      int best = 0x7FFFFFFF;
      for (int j = 0; j < MAX_MOBS; j ++) {
        if (j == i || !isGolemPrey(mob_data[j].type) || !(mob_data[j].data & 31) || mob_dimension[j] != current_dimension) continue;
        int dx = mob_data[j].x - mob->x, dz = mob_data[j].z - mob->z, dy = (int)mob_data[j].y - mob->y;
        if (abs(dx) > GOLEM_HUNT_RANGE || abs(dz) > GOLEM_HUNT_RANGE || abs(dy) > 6) continue;
        if (dx * dx + dz * dz < best) { best = dx * dx + dz * dz; prey = j; }
      }
      if (prey >= 0) ext.timer[i] = 20;
    }
  }
  if (player == NULL && prey < 0) {
    ext.state[i] = 0;
    // Vanilla golems keep to their village: one that strays more than 20
    // blocks from the well walks back (a step a second), else wanders
    if (second_tick) {
      int32_t ax, az; int ay;
      if (villageNear(mob->x, mob->z, &ax, &ay, &az)) {
        int hx = ax - mob->x, hz = az - mob->z;
        if (abs(hx) > 20 || abs(hz) > 20) {
          short nx = mob->x, nz = mob->z;
          if (abs(hx) >= abs(hz)) nx += signOf(hx); else nz += signOf(hz);
          moveMob(i, nx, nz, angleOf(nx - mob->x, nz - mob->z), r, NULL);
          return;
        }
      }
    }
    if (r % (4 * (unsigned int)TICKS_PER_SECOND) == 0) wander(i, r);
    return;
  }
  ext.state[i] = player ? (GM_ANGRY | t) : (GM_HUNT | prey);

  short tx = player ? player->x : mob_data[prey].x;
  short tz = player ? player->z : mob_data[prey].z;
  int ty = player ? player->y : mob_data[prey].y;
  // Vanilla's melee reach: the golem's box (2.7 tall) widened sideways, so
  // it reaches feet up to 2 blocks above it (a 3-block pillar is safe) and
  // a player at most 1 block below
  int rel_y = ty - (int)mob->y;
  uint8_t touching = abs(tx - mob->x) <= 1 && abs(tz - mob->z) <= 1 && rel_y >= -1 && rel_y <= 2;

  if (touching && second_tick) {
    if (player && !canAttack(player)) return;
    // Checked again as the hit lands, against the player's latest position
    // and where players see the golem (its glide can trail its block):
    // vanilla's reach is under 2 blocks per axis between the centers, 2.5
    // here for the whole-block player position. No hits from afar after lag.
    if (player) {
      float gx, gy, gz;
      getMobRenderPos(i, &gx, &gy, &gz);
      float hx = player->x + 0.5f - gx, hz = player->z + 0.5f - gz, hy = (float)player->y - gy;
      if (hx * hx + hz * hz > 2.5f * 2.5f || hy < -1.5f || hy > 2.5f) return;
    }
    // Entity event 4: arms swing up, with the attack sound
    for (int k = 0; k < MAX_PLAYERS; k ++) {
      if (!seesHere(k)) continue;
      sc_entityEvent(player_data[k].client_fd, -2 - i, 4);
    }
    uint8_t damage = GOLEM_DAMAGE_MIN + (uint8_t)((r >> 8) % (GOLEM_DAMAGE_MAX - GOLEM_DAMAGE_MIN + 1));
    hurtEntity(player ? player->client_fd : -2 - prey, -2 - i, D_mob_attack, damage);
    return;
  }

  if (touching || server_ticks % WALK_STEP_TICKS != 0) return;
  // One axis per step, like zombies (no faster diagonal steps): the longer
  // way first, the other if that's blocked
  int dx = tx - mob->x, dz = tz - mob->z;
  uint8_t yaw = angleOf(dx, dz);
  int ax1 = abs(dx) >= abs(dz);
  short x1 = mob->x + (ax1 ? signOf(dx) : 0), z1 = mob->z + (ax1 ? 0 : signOf(dz));
  short x2 = mob->x + (ax1 ? 0 : signOf(dx)), z2 = mob->z + (ax1 ? signOf(dz) : 0);
  if (moveMob(i, x1, z1, yaw, r, player)) return;
  if ((x2 != mob->x || z2 != mob->z) && moveMob(i, x2, z2, yaw, r, player)) return;
  setMobYaw(i, yaw);

}

void spawnVillageGolem (short chunk_x, short chunk_z) {

  if (current_dimension != DIM_overworld) return;
  int32_t px = chunk_x * 16 + 8, pz = chunk_z * 16 + 8, ax, az;
  int ay;
  if (!villageNear(px, pz, &ax, &ay, &az)) return;
  // Only once the village is in view (VIEW_DISTANCE chunks around the player)
  int range = (VIEW_DISTANCE + 1) * 16;
  if (abs(ax - px) > range || abs(az - pz) > range) return;

  uint32_t key = ((uint32_t)(ax >> 4) << 16) ^ (uint32_t)(az >> 4) ^ 0x80000000u;
  for (int k = 0; k < golem_village_count; k ++) if (golem_villages[k] == key) return;

  // Needs a free mob slot (the shared mob cap); without one it tries again
  // the next time
  int free = 0;
  for (int j = 0; j < MAX_MOBS; j ++) if (mob_data[j].type == 0) free = 1;
  if (!free) return;

  // A spot on the paths around the well
  static const int8_t spots[8][2] = { {4, 0}, {-4, 0}, {0, 4}, {0, -4}, {4, 4}, {-4, -4}, {4, -4}, {-4, 4} };
  for (int s = 0; s < 8; s ++) {
    short x = ax + spots[s][0], z = az + spots[s][1];
    int y = findStandY(x, ay + 1, z, 3);
    if (y < 0) continue;
    spawnMob(MOB_IRON_GOLEM, x, y, z, IRON_GOLEM_HEALTH);
    break;
  }
  // Remembered even if there was no room for it, so it doesn't try every time
  golem_villages[golem_village_next] = key;
  golem_village_next = (golem_village_next + 1) % GOLEM_VILLAGE_MEMORY;
  if (golem_village_count < GOLEM_VILLAGE_MEMORY) golem_village_count ++;

}

/* ------------------------------------------------------------ dispatch */

/* ------------------------------- zombified piglin, wither skeleton */

static void setMeleeAggro (int i, uint8_t on) {
  if (!!(ext.state[i] & MT_AGGRO) == on) return;
  ext.state[i] ^= MT_AGGRO;
  uint8_t entry[3] = { META_MOB_FLAGS, META_BYTE, on ? 0x04 : 0x00 };
  broadcastMobData(i, entry, 1);
}

// A player hit zombified piglin i: it and the others within
// ZPIGLIN_ALERT_RANGE blocks sideways and 10 up or down (vanilla
// ZombifiedPiglin.alertOthers) go after them for 20 to 39 seconds
static void alertZombifiedPiglins (int i, PlayerData *player) {
  if (player == NULL || !isTargetable(player)) return;
  for (int j = 0; j < MAX_MOBS; j ++) {
    if (mob_data[j].type != MOB_ZOMBIFIED_PIGLIN || (mob_data[j].data & 31) == 0) continue;
    if (j != i && (abs(mob_data[j].x - mob_data[i].x) > ZPIGLIN_ALERT_RANGE ||
        abs(mob_data[j].z - mob_data[i].z) > ZPIGLIN_ALERT_RANGE ||
        abs((int)mob_data[j].y - (int)mob_data[i].y) > 10)) continue;
    // The angry sound when it starts (vanilla playAngerSound)
    if (!(ext.state[j] & MT_ANGRY) && j == i) playMobSound(-2 - j, SOUND_ZPIGLIN_ANGRY);
    ext.state[j] = (ext.state[j] & ~MT_TARGET) | MT_ANGRY | (uint8_t)(player - player_data);
    ext.timer[j] = 20 + fast_rand() % 20;
  }
}

// Zombified piglins: wander until angered (alertZombifiedPiglins), then go
// after that player wherever they are. Wither skeletons: go after the
// nearest player they see within 16 blocks. Both hit once a second when
// next to the player, wither skeletons also wither them.
static void tickMeleeMob (int i, PlayerData *nearest, int nearest_dist2, uint8_t second_tick, uint32_t r) {

  MobData *mob = &mob_data[i];
  uint8_t zp = mob->type == MOB_ZOMBIFIED_PIGLIN;
  if (second_tick && zp && ext.timer[i] && -- ext.timer[i] == 0) ext.state[i] &= ~MT_ANGRY;

  PlayerData *target = NULL;
  if (zp) {
    if (ext.state[i] & MT_ANGRY) {
      target = &player_data[ext.state[i] & MT_TARGET];
      int dx = target->x - mob->x, dz = target->z - mob->z;
      if (target->client_fd == -1 || !canAttack(target) || dx * dx + dz * dz > 48 * 48) {
        ext.state[i] &= ~MT_ANGRY;
        target = NULL;
      }
    }
  } else if (nearest && nearest_dist2 <= WITHER_SKELETON_FOLLOW_RANGE * WITHER_SKELETON_FOLLOW_RANGE && canAttack(nearest)) {
    // Seen at the last check (once a second), or just now
    uint8_t same = (ext.state[i] & MT_ANGRY) && &player_data[ext.state[i] & MT_TARGET] == nearest;
    if (second_tick || !same) {
      if (mobSees(i, 2.1f, nearest)) ext.state[i] = (ext.state[i] & ~MT_TARGET) | MT_ANGRY | (uint8_t)(nearest - player_data);
      else ext.state[i] &= ~MT_ANGRY;
    }
    if (ext.state[i] & MT_ANGRY) target = nearest;
  } else ext.state[i] &= ~MT_ANGRY;

  setMeleeAggro(i, target != NULL);
  if (target == NULL) {
    if (r % (4 * (unsigned int)TICKS_PER_SECOND) == 0) wander(i, r);
    return;
  }

  if (isTouching(mob, target)) {
    setMobYaw(i, angleToward(i, target));
    if (!second_tick) return;
    for (int j = 0; j < MAX_PLAYERS; j ++) {
      if (!seesHere(j)) continue;
      sc_entityAnimation(player_data[j].client_fd, -2 - i, 0);
    }
    uint8_t before = target->health;
    hurtEntity(target->client_fd, -2 - i, D_mob_attack, zp ? ZPIGLIN_ATTACK_DAMAGE : WITHER_SKELETON_ATTACK_DAMAGE);
    // A hit that landed (not on a shield) withers
    if (!zp && target->client_fd != -1 && target->health != 0 && target->health < before) applyWither(target, WITHER_SECONDS);
    return;
  }
  if (server_ticks % WALK_STEP_TICKS != 0) return;
  stepToward(i, target->x, target->z, r, target);

}

/* ---------------------------------------------------- sun, despawning */

// Whether daylight at full strength reaches (x, y, z), so a zombie there
// burns (vanilla canSeeSky: sky light 15; leaves dim it, glass doesn't).
// Below the terrain's surface it doesn't, and past 16 blocks above it
// (above the trees) nothing is in the way.
static uint8_t inFullSun (short x, uint8_t y, short z) {
  int top = getHeightAt(x, z);
  if (y <= top) return false;
  for (int yy = y; yy < 256 && yy <= top + 16; yy ++) {
    block_t b = getBlockAt(x, yy, z);
    if (b == B_glass) continue;
    if (!isMobPassable(b)) return false;
  }
  return true;
}

static void showMobFire (int i, uint8_t on) {
  if (!!(ext.state[i] & ZB_SHOWN_FIRE) == on) return;
  ext.state[i] ^= ZB_SHOWN_FIRE;
  uint8_t entry[3] = { 0, META_BYTE, (uint8_t)((on ? 0x01 : 0x00) | isGlowing(-2 - i)) };
  broadcastMobData(i, entry, 1);
}

uint8_t tickMobBurning (int i) {
  MobData *mob = &mob_data[i];
  if (!burnsInDaylight(mob->type)) return false;
  uint8_t day = world_time < 13000 || world_time > 23460;
  uint8_t sun = current_dimension == DIM_overworld && day && inFullSun(mob->x, mob->y + 1, mob->z);
  // Water puts the fire out
  if (isWater(getBlockAt(mob->x, mob->y, mob->z)) || isWater(getBlockAt(mob->x, mob->y + 1, mob->z))) {
    sun = false;
    ext.fire_secs[i] = 0;
  }
  if (sun) ext.fire_secs[i] = SUN_BURN_SECONDS;
  if (ext.fire_secs[i] == 0) {
    showMobFire(i, false);
    return false;
  }
  showMobFire(i, true);
  if (!sun) ext.fire_secs[i] --;
  // In the sun it burns every tick, which the invulnerability after a hit
  // makes 2 a second (vanilla); after that 1 a second
  hurtEntity(-2 - i, -1, D_on_fire, sun ? 2 : 1);
  return (mob->data & 31) == 0;
}

// Hostile mobs that despawn like vanilla's monsters (see MOB_DESPAWN_*)
static uint8_t despawnsLikeMonster (uint8_t type) {
  return type == MOB_ZOMBIE || type == MOB_SKELETON || type == MOB_CREEPER || type == MOB_SPIDER ||
    type == MOB_ENDERMAN || type == MOB_BLAZE || type == MOB_ZOMBIFIED_PIGLIN || type == MOB_WITHER_SKELETON;
}

uint8_t mobDespawns (int i, uint8_t second_tick) {
  MobData *mob = &mob_data[i];
  uint8_t monster = despawnsLikeMonster(mob->type);
  if (!monster && !isPassiveMob(mob->type)) return 0xFF;
  // The nearest player online, straight-line
  uint32_t best = 0xFFFFFFFF;
  for (int j = 0; j < MAX_PLAYERS; j ++) {
    PlayerData *player = &player_data[j];
    if (player->client_fd == -1) continue;
    int dx = player->x - mob->x, dy = (int)player->y - (int)mob->y, dz = player->z - mob->z;
    if (abs(dx) > MOB_DESPAWN_INSTANT || abs(dz) > MOB_DESPAWN_INSTANT || abs(dy) > MOB_DESPAWN_INSTANT) continue;
    uint32_t d2 = dx * dx + dy * dy + dz * dz;
    if (d2 < best) best = d2;
  }
  if (best > MOB_DESPAWN_INSTANT * MOB_DESPAWN_INSTANT) return true;
  if (!monster || !second_tick || best <= MOB_DESPAWN_RANDOM * MOB_DESPAWN_RANDOM) return false;
  return fast_rand() % MOB_DESPAWN_ODDS == 0;
}

uint8_t *mobExtBytes (int i, int k) {
  return k ? &ext.state[i] : &ext.timer[i];
}

uint8_t isSpecialMob (uint8_t type) {
  return type == MOB_SKELETON || type == MOB_BLAZE || type == MOB_ENDERMAN || type == MOB_IRON_GOLEM ||
    type == MOB_CREEPER || type == MOB_SPIDER || type == MOB_PIGLIN ||
    type == MOB_ZOMBIFIED_PIGLIN || type == MOB_WITHER_SKELETON || type == MOB_VILLAGER;
}

uint8_t burnsInDaylight (uint8_t type) {
  return type == MOB_ZOMBIE || type == MOB_SKELETON;
}

void tickSpecialMob (int i, uint8_t second_tick, uint32_t r) {

  MobData *mob = &mob_data[i];

  // The nearest player of all (for despawning) and the nearest one that
  // can be targeted
  uint32_t closest = 0xFFFFFFFF;
  PlayerData *target = NULL;
  int target_dist2 = 0x7FFFFFFF;
  for (int j = 0; j < MAX_PLAYERS; j ++) {
    PlayerData *player = &player_data[j];
    // Only players in the mob's dimension keep it around
    if (player->client_fd == -1 || player_dimension[j] != current_dimension) continue;
    int dx = player->x - mob->x, dy = (int)player->y - mob->y, dz = player->z - mob->z;
    uint32_t manhattan = abs(dx) + abs(dz);
    if (manhattan < closest) closest = manhattan;
    if (!isTargetable(player)) continue;
    int dist2 = dx * dx + dy * dy + dz * dz;
    if (dist2 < target_dist2) { target_dist2 = dist2; target = player; }
  }

  // Villagers leave when nobody is near, and come back at their spots
  // when someone is (spawnVillagers), to keep the shared mob slots free
  if (mob->type == MOB_VILLAGER && closest > VILLAGER_DESPAWN_DISTANCE) {
    villagerRemoved(i);
    removeMob(i);
    return;
  }

  // Despawn mobs past a certain distance from the nearest player (piglins
  // sooner, so they don't hold mob slots the player left behind; not with
  // gold in hand)
  // Monsters like vanilla (mobDespawns), golems and piglins as before
  uint8_t gone = mobDespawns(i, second_tick);
  if (gone == 0xFF) gone = closest > MOB_DESPAWN_DISTANCE;
  if (gone || (mob->type == MOB_PIGLIN && closest > PIGLIN_DESPAWN_DISTANCE && !ext.pg_admire[i])) {
    // A golem that goes out of range is forgotten by its village, so the
    // village has its golem again when someone comes back (vanilla golems
    // never despawn; this keeps the shared mob slots free meanwhile)
    if (mob->type == MOB_IRON_GOLEM) {
      int32_t ax, az; int ay;
      if (villageNear(mob->x, mob->z, &ax, &ay, &az)) {
        uint32_t key = ((uint32_t)(ax >> 4) << 16) ^ (uint32_t)(az >> 4) ^ 0x80000000u;
        for (int k = 0; k < golem_village_count; k ++) if (golem_villages[k] == key) golem_villages[k] = 0;
      }
    }
    mob->type = 0;
    for (int j = 0; j < MAX_PLAYERS; j ++) {
      if (!seesHere(j)) continue;
      sc_removeEntity(player_data[j].client_fd, -2 - i);
    }
    return;
  }

  switch (mob->type) {
    case MOB_SKELETON: tickSkeleton(i, target, target_dist2, second_tick, r); break;
    case MOB_BLAZE: tickBlaze(i, target, target_dist2, second_tick, r); break;
    case MOB_ENDERMAN: tickEnderman(i, target, target_dist2, second_tick, r); break;
    case MOB_IRON_GOLEM: tickGolem(i, second_tick, r); break;
    case MOB_CREEPER: tickCreeper(i, target, target_dist2, second_tick, r); break;
    case MOB_SPIDER: tickSpider(i, target, target_dist2, second_tick, r); break;
    case MOB_PIGLIN: tickPiglin(i, second_tick, r); break;
    case MOB_ZOMBIFIED_PIGLIN:
    case MOB_WITHER_SKELETON: tickMeleeMob(i, target, target_dist2, second_tick, r); break;
    case MOB_VILLAGER: tickVillager(i, second_tick, r); break;
    default: break;
  }

}

void onMobSpawned (int i, uint8_t health) {
  ext.timer[i] = 0;
  ext.state[i] = mob_data[i].type == MOB_ZOMBIE ? next_spawn_state : 0;
  next_spawn_state = 0;
  // A new mob in the slot doesn't glow on from the last one
  for (int k = 0; k < MAX_GLOWING; k ++) if (glowing[k].id == -2 - i) glowing[k].seconds = 0;
  ext.bonus_hp[i] = health > 31 ? health - 31 : 0;
  // Babies, zombified piglins' and wither skeletons' swords
  if ((ext.state[i] & ZB_BABY) || mob_data[i].type == MOB_ZOMBIFIED_PIGLIN || mob_data[i].type == MOB_WITHER_SKELETON) {
    for (int j = 0; j < MAX_PLAYERS; j ++) {
      if (!seesDimension(j, mob_dimension[i])) continue;
      sendMobExtras(player_data[j].client_fd, i);
    }
  }
  // A villager's profession, type, spot and trade seed, and its looks
  if (mob_data[i].type == MOB_VILLAGER) villagerSpawned(i);
  // A spider knows from the start whether it's in the light
  if (mob_data[i].type == MOB_SPIDER && spiderInLight(i)) ext.state[i] = SP_BRIGHT;
  // Piglins carry a golden sword (no crossbows here)
  if (mob_data[i].type == MOB_PIGLIN) {
    for (int j = 0; j < MAX_PLAYERS; j ++) {
      if (!seesHere(j)) continue;
      sendMobExtras(player_data[j].client_fd, i);
    }
  }
  // Skeletons carry a bow
  if (mob_data[i].type == MOB_SKELETON) {
    for (int j = 0; j < MAX_PLAYERS; j ++) {
      if (!seesHere(j)) continue;
      sc_setEquipment(player_data[j].client_fd, -2 - i, 0, I_bow);
    }
  }
}

void sendMobExtras (int client_fd, int i) {
  int entity_id = -2 - i;
  uint8_t on_fire = (ext.state[i] & ZB_SHOWN_FIRE) && burnsInDaylight(mob_data[i].type);
  if (on_fire || isGlowing(entity_id)) {
    uint8_t entry[3] = { 0, META_BYTE, (uint8_t)((on_fire ? 0x01 : 0x00) | isGlowing(entity_id)) };
    sc_setEntityDataBytes(client_fd, entity_id, entry, 1);
  }
  switch (mob_data[i].type) {
    case MOB_ZOMBIE:
      if (ext.state[i] & ZB_BABY) {
        uint8_t entry[3] = { META_ZOMBIE_BABY, META_BOOLEAN, 1 };
        sc_setEntityDataBytes(client_fd, entity_id, entry, 1);
      }
      break;
    case MOB_ZOMBIFIED_PIGLIN:
    case MOB_WITHER_SKELETON: {
      sc_setEquipment(client_fd, entity_id, 0, mob_data[i].type == MOB_WITHER_SKELETON ? I_stone_sword : I_golden_sword);
      uint8_t entry[3] = { META_MOB_FLAGS, META_BYTE, (ext.state[i] & MT_AGGRO) ? 0x04 : 0x00 };
      sc_setEntityDataBytes(client_fd, entity_id, entry, 1);
      break;
    }
    case MOB_SKELETON:
      sc_setEquipment(client_fd, entity_id, 0, I_bow);
      if (ext.state[i] & MS_AIMING) {
        uint8_t entry[3] = { META_MOB_FLAGS, META_BYTE, 0x04 };
        sc_setEntityDataBytes(client_fd, entity_id, entry, 1);
      }
      break;
    case MOB_BLAZE:
      if (ext.state[i] & MS_CHARGED) {
        uint8_t entry[3] = { META_BLAZE_FLAGS, META_BYTE, 0x01 };
        sc_setEntityDataBytes(client_fd, entity_id, entry, 1);
      }
      break;
    case MOB_ENDERMAN:
      if (ext.state[i] & ME_ANGRY) {
        uint8_t entry[3] = { META_ENDERMAN_CREEPY, META_BOOLEAN, 1 };
        sc_setEntityDataBytes(client_fd, entity_id, entry, 1);
      }
      break;
    case MOB_CREEPER:
      if (ext.state[i] & CR_SWELLING) sendCreeperSwell(client_fd, i, 1);
      break;
    case MOB_PIGLIN: {
      sc_setEquipment(client_fd, entity_id, 0, I_golden_sword);
      if (ext.pg_admire[i]) sc_setEquipment(client_fd, entity_id, 1, I_gold_ingot);
      // Immune to zombification (else a client outside the Nether shows
      // it shaking), and aggressive if it is
      uint8_t entries[6] = {
        META_PIGLIN_IMMUNE, META_BOOLEAN, 1,
        META_MOB_FLAGS, META_BYTE, (ext.state[i] & PG_AGGRO) ? 0x04 : 0x00
      };
      sc_setEntityDataBytes(client_fd, entity_id, entries, 2);
      break;
    }
    case MOB_VILLAGER:
      sendVillagerMeta(client_fd, i);
      break;
    default: break;
  }
}

uint8_t isMobImmune (int i, uint8_t damage_type) {
  // Blazes, zombified piglins and wither skeletons don't burn
  uint8_t type = mob_data[i].type;
  return (type == MOB_BLAZE || type == MOB_ZOMBIFIED_PIGLIN || type == MOB_WITHER_SKELETON) && (
    damage_type == D_on_fire || damage_type == D_in_fire ||
    damage_type == D_lava || damage_type == D_fireball
  );
}

uint8_t absorbMobDamage (int i, uint8_t damage) {
  if (mob_data[i].type == MOB_PIGLIN) return damage; // bonus_hp is pg_admire
  if (burnsInDaylight(mob_data[i].type)) return damage; // bonus_hp is fire_secs
  uint8_t bonus = ext.bonus_hp[i];
  if (bonus >= damage) {
    ext.bonus_hp[i] = bonus - damage;
    return 0;
  }
  ext.bonus_hp[i] = 0;
  return damage - bonus;
}

uint8_t onMobHurt (int i, PlayerData *attacker) {
  if (mob_data[i].type == MOB_ZOMBIFIED_PIGLIN) {
    alertZombifiedPiglins(i, attacker);
    return false;
  }
  if (mob_data[i].type == MOB_PIGLIN) {
    // Vanilla PiglinAi.wasHurtBy (a living attacker): drops what it was
    // admiring (the gold is gone, no barter), refuses gold for a while and
    // goes after the player with the piglins around it
    if (attacker == NULL) return false;
    if (ext.pg_admire[i]) {
      ext.pg_admire[i] = 0;
      setPiglinOffhand(i, 0);
    }
    if (isTargetable(attacker)) {
      angerPiglin(i, attacker);
      ext.state[i] |= PG_NOADMIRE;
      alertPiglins(i, attacker);
    }
    return false;
  }
  if (mob_data[i].type == MOB_SPIDER) {
    // Goes after whoever hit it, even in daylight
    if (attacker != NULL) {
      ext.state[i] = (ext.state[i] & ~(SP_TARGET | SP_HUNTING)) | SP_ANGRY | (uint8_t)(attacker - player_data);
      ext.timer[i] = SPIDER_ANGER_SECONDS;
    }
    return false;
  }
  if (mob_data[i].type == MOB_IRON_GOLEM) {
    // Goes after the player who hit it; never knocked back (vanilla's
    // knockback resistance is 1)
    if (attacker != NULL) {
      ext.state[i] = GM_ANGRY | (uint8_t)(attacker - player_data);
      ext.timer[i] = GOLEM_ANGER_SECONDS;
    }
    return true;
  }
  if (mob_data[i].type != MOB_ENDERMAN) return false;
  if (attacker != NULL) angerEnderman(i, attacker, false);
  // Teleports away from some hits (vanilla: most hits from non-mobs, like
  // fire and lava)
  uint32_t r = fast_rand();
  // A player's melee hit never makes one teleport in vanilla (only damage
  // from non-living sources does, 9 times in 10; arrows are dodged
  // separately). ENDERMAN_TELEPORT_ON_HIT 0 means never.
  uint8_t go = attacker != NULL ? (ENDERMAN_TELEPORT_ON_HIT && r % ENDERMAN_TELEPORT_ON_HIT == 0) : r % 10 != 0;
  if (!go) return false;
  return teleportMob(i, mob_data[i].x, mob_data[i].y, mob_data[i].z, 8);
}

float mobGlideStep (int i) {
  uint8_t type = mob_data[i].type;
  if ((isPassiveMob(type) || type == MOB_VILLAGER) && ((mob_data[i].data >> 6) & 3)) return 1.0f / PANIC_STEP_TICKS;
  if (type == MOB_BLAZE) return 1.0f / BLAZE_STEP_TICKS;
  if (type == MOB_ENDERMAN && (ext.state[i] & ME_ANGRY)) return 1.0f / ENDERMAN_RUN_STEP_TICKS;
  if (type == MOB_SPIDER) return 1.0f / SPIDER_STEP_TICKS;
  if (type == MOB_PIGLIN) return 1.0f / PIGLIN_STEP_TICKS;
  if (type == MOB_ZOMBIE && (ext.state[i] & ZB_BABY)) return 1.5f / WALK_STEP_TICKS;
  return 1.0f / WALK_STEP_TICKS;
}

/* ------------------------------------------------------------ spawning */

// The Nether generator's spawner lookup, with a fallback for builds
// without it (like dimension.c's)
__attribute__((weak)) int getNetherFortressSpawners (int x, int z, int *xs, int *ys, int *zs, int max) {
  (void)x; (void)z; (void)xs; (void)ys; (void)zs; (void)max;
  return 0;
}

// Vanilla's BaseSpawner for a blaze spawner: active while a player is
// within 16 blocks; when its delay runs out (first 1 s, then 10 to 40 s
// after each wave) it tries 4 times to put a blaze within 4 blocks
// (triangular spread, a block up or down), stopping once 6 blazes are in
// the 9x9x9 box around it. Runs once a second.
static void tickBlazeSpawner (int xs, int ys, int zs) {
  // This spawner's slot (a new one starts at vanilla's 20 ticks)
  int slot = -1, free = -1;
  for (int k = 0; k < BLAZE_SPAWNER_SLOTS; k ++) {
    if (blaze_spawners[k].used && blaze_spawners[k].x == xs && blaze_spawners[k].z == zs && blaze_spawners[k].y == ys) slot = k;
    else if (free < 0 && (!blaze_spawners[k].used || blaze_spawners[k].used == 1)) free = k;
  }
  if (slot < 0) {
    if (free < 0) return;
    slot = free;
    blaze_spawners[slot].x = xs; blaze_spawners[slot].z = zs; blaze_spawners[slot].y = ys;
    blaze_spawners[slot].delay = 1;
  }
  blaze_spawners[slot].used = 3; // seen this second
  if (blaze_spawners[slot].delay > 1) { blaze_spawners[slot].delay --; return; }
  uint8_t spawned = false, full = false;
  for (int attempt = 0; attempt < BLAZE_SPAWNER_COUNT; attempt ++) {
    int count = 0;
    for (int j = 0; j < MAX_MOBS; j ++) {
      if (mob_data[j].type != MOB_BLAZE || (mob_data[j].data & 31) == 0 || mob_dimension[j] != current_dimension) continue;
      // Its 0.6 x 1.8 box meets the spawner's block inflated by 4
      if (abs(mob_data[j].x - xs) <= 4 && abs(mob_data[j].z - zs) <= 4 &&
          (int)mob_data[j].y - ys <= 4 && (int)mob_data[j].y - ys >= -5) count ++;
    }
    if (count >= BLAZE_SPAWNER_MAX_NEARBY) { full = true; break; }
    uint32_t r = fast_rand();
    // (nextDouble() - nextDouble()) * 4 + 0.5, a block up or down
    float ox = ((int)(r & 0xFF) - (int)((r >> 8) & 0xFF)) / 256.0f * BLAZE_SPAWNER_SPREAD + 0.5f;
    float oz = ((int)((r >> 16) & 0xFF) - (int)((r >> 24) & 0xFF)) / 256.0f * BLAZE_SPAWNER_SPREAD + 0.5f;
    short x = xs + (short)floorf(ox), z = zs + (short)floorf(oz);
    int y = ys + (int)(fast_rand() % 3) - 1;
    if (!isMobSpawnable(getBlockAt(x, y, z)) || !isMobSpawnable(getBlockAt(x, y + 1, z))) continue;
    if (!flyerFits(-1, x, y, z)) continue;
    spawnMob(MOB_BLAZE, x, y, z, BLAZE_HEALTH);
    spawned = true;
  }
  // A wave that spawned something (or found 6 around) waits 200 to 799
  // ticks; one that spawned nothing tries again
  if (spawned || full) blaze_spawners[slot].delay = (uint8_t)((200 + fast_rand() % 600) / 20);
}

static void tickBlazeSpawners () {
  if (current_dimension != DIM_the_nether || difficulty == 0) return;
  // Slots not seen for a second are forgotten (vanilla's spawner keeps
  // its delay while nobody is near, but a fresh one starts at 1 s anyway)
  for (int k = 0; k < BLAZE_SPAWNER_SLOTS; k ++) if (blaze_spawners[k].used) blaze_spawners[k].used --;
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    PlayerData *player = &player_data[k];
    if (player->client_fd == -1 || !isTargetable(player)) continue;
    int xs[2], ys[2], zs[2];
    int n = getNetherFortressSpawners(player->x, player->z, xs, ys, zs, 2);
    for (int s = 0; s < n; s ++) {
      // A player within 16 blocks of its middle (and not mined)
      float dx = xs[s] + 0.5f - (player->x + 0.5f), dy = ys[s] + 0.5f - (float)player->y, dz = zs[s] + 0.5f - (player->z + 0.5f);
      if (dx * dx + dy * dy + dz * dz > BLAZE_SPAWNER_RANGE * BLAZE_SPAWNER_RANGE) continue;
      if (getBlockAt(xs[s], ys[s], zs[s]) != B_spawner) continue;
      // Each spawner once a second, however many players are near
      uint8_t done = false;
      for (int j = 0; j < BLAZE_SPAWNER_SLOTS; j ++) {
        if (blaze_spawners[j].used == 3 && blaze_spawners[j].x == xs[s] && blaze_spawners[j].z == zs[s] && blaze_spawners[j].y == ys[s]) done = true;
      }
      if (!done) tickBlazeSpawner(xs[s], ys[s], zs[s]);
    }
  }
}

// The Nether generator's bastion lookup, with a fallback like the one above
__attribute__((weak)) int findNearestNetherBastion (int x, int z, int *ox, int *oy, int *oz) {
  (void)x; (void)z; (void)ox; (void)oy; (void)oz;
  return 0;
}
__attribute__((weak)) int isInsideNetherBastion (int x, int y, int z) {
  (void)x; (void)y; (void)z;
  return 0;
}

// Live piglins within range blocks of (x, z), or anywhere if range < 0
static int countPiglins (int x, int z, int range) {
  int n = 0;
  for (int j = 0; j < MAX_MOBS; j ++) {
    if (!isLivePiglin(j) || mob_dimension[j] != current_dimension) continue;
    if (range >= 0 && (abs(mob_data[j].x - x) > range || abs(mob_data[j].z - z) > range)) continue;
    n ++;
  }
  return n;
}

// Vanilla bastions come with their piglins. Here, every
// PIGLIN_SPAWN_SECONDS, a bastion a player is near gets one more somewhere
// on its floors until it has PIGLINS_PER_BASTION (and PIGLIN_CAP in all)
static void tickPiglinSpawns () {
  if (current_dimension != DIM_the_nether || difficulty == 0) return;
  if (piglin_spawn_timer) {
    piglin_spawn_timer --;
    return;
  }
  piglin_spawn_timer = PIGLIN_SPAWN_SECONDS > 1 ? PIGLIN_SPAWN_SECONDS - 1 : 0;
  if (countPiglins(0, 0, -1) >= PIGLIN_CAP) return;
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    PlayerData *player = &player_data[k];
    if (player->client_fd == -1 || !isTargetable(player)) continue;
    int bx, by, bz;
    if (!findNearestNetherBastion(player->x, player->z, &bx, &by, &bz)) continue;
    if (abs(bx - player->x) > PIGLIN_BASTION_RANGE || abs(bz - player->z) > PIGLIN_BASTION_RANGE) continue;
    if (countPiglins(bx, bz, 32) >= PIGLINS_PER_BASTION) continue;
    for (int attempt = 0; attempt < 8; attempt ++) {
      uint32_t r = fast_rand();
      // A column of one of the bastion's pieces near its start, then a
      // floor in it, from a random level down (and around from the top):
      // vanilla bastions have their piglins on every level
      int box[6];
      if (!netherBastionPiece(bx, bz, r & 0xFF, box)) break;
      int x0 = box[0] > bx - 20 ? box[0] : bx - 20, x1 = box[3] < bx + 20 ? box[3] : bx + 20;
      int z0 = box[2] > bz - 20 ? box[2] : bz - 20, z1 = box[5] < bz + 20 ? box[5] : bz + 20;
      if (x0 > x1 || z0 > z1) continue;
      short x = x0 + (int)((r >> 8) % (uint32_t)(x1 - x0 + 1));
      short z = z0 + (int)((r >> 16) % (uint32_t)(z1 - z0 + 1));
      // findStandY looks 4 up and 4 down: one level every 9 blocks
      int levels = (box[4] - box[1]) / 9 + 1, y = -1;
      for (int l = 0; l < levels && y < 0; l ++) {
        int c = box[4] - 4 - 9 * (int)(((r >> 24) + l) % levels);
        y = findStandY(x, c, z, 2);
        if (y >= 0 && !isInsideNetherBastion(x, y - 1, z)) y = -1;
      }
      if (y < 0) continue;
      // Not right in front of the player
      if (abs(x - player->x) + abs(z - player->z) < 6 && abs(y - (int)player->y) < 4) continue;
      int taken = false;
      for (int j = 0; j < MAX_MOBS && !taken; j ++) {
        taken = mob_data[j].type != 0 && mob_dimension[j] == current_dimension && mob_data[j].x == x && mob_data[j].z == z && abs((int)mob_data[j].y - y) < 2;
      }
      if (taken) continue;
      spawnMob(MOB_PIGLIN, x, y, z, PIGLIN_HEALTH);
      return;
    }
  }
}

void spawnMobsInNewChunk (short chunk_x, short chunk_z, short dx, short dz, int y) {

  uint32_t r = fast_rand();
  uint8_t nether = current_dimension == DIM_the_nether;
  uint8_t end = current_dimension == DIM_the_end;
  if (current_dimension != DIM_overworld && !nether && !end) return;
  // A village coming into view gets its iron golem, and its villagers
  if (!nether && !end) spawnVillageGolem(chunk_x, chunk_z);
  if (!nether && !end) spawnVillagers(chunk_x, chunk_z);

  // The mob is placed in the middle of the new chunk row,
  // at a random position within the chunk
  short mob_x = (chunk_x + dx * VIEW_DISTANCE) * 16 + ((r >> 4) & 15);
  short mob_z = (chunk_z + dz * VIEW_DISTANCE) * 16 + ((r >> 8) & 15);
  // The End's islands are small: there it's somewhere 24 to 47 blocks from
  // the player (vanilla spawns from 24 blocks out), so endermen land on
  // the island the player is on rather than in the void
  if (end) {
    int ox = 24 + (int)((r >> 4) & 15) + (int)((r >> 24) & 7), oz = (int)((r >> 8) & 63) - 32;
    if ((r >> 27) & 1) { int t = ox; ox = oz; oz = t; }
    if ((r >> 28) & 1) ox = -ox;
    if ((r >> 29) & 1) oz = -oz;
    mob_x = chunk_x * 16 + 8 + ox;
    mob_z = chunk_z * 16 + 8 + oz;
  }

  // What to spawn in the Nether, by biome (nothing elsewhere), and in the
  // End (endermen only, vanilla's End biomes)
  uint8_t nether_mob = 0, fortress = false;
  if (nether) {
    // Inside a fortress piece vanilla's spawn_overrides replace the
    // biome's: blaze 10, wither skeleton 8, zombified piglin 5, magma
    // cube 3, skeleton 2 (out of 28); no magma cubes here
    fortress = isInsideNetherFortress(mob_x, y, mob_z);
    uint8_t biome = getNetherBiomeAt(mob_x, mob_z);
    uint32_t pick = (r >> 20) % 28;
    if (fortress) {
      if ((r & 3) < FORTRESS_SPAWN_CHANCE) nether_mob =
        pick < 10 ? MOB_BLAZE : pick < 12 ? (NETHER_SKELETONS ? MOB_SKELETON : 0) :
        pick < 17 ? MOB_ZOMBIFIED_PIGLIN : pick < 25 ? MOB_WITHER_SKELETON : 0;
    } else if (biome == W_nether_wastes && ((r >> 28) & 3) < ZPIGLIN_WASTES_CHANCE) nether_mob = MOB_ZOMBIFIED_PIGLIN;
    else if (biome == W_warped_forest && (r & 3) < WARPED_FOREST_ENDERMAN_CHANCE) nether_mob = MOB_ENDERMAN;
    else if (NETHER_SKELETONS && biome == W_soul_sand_valley && (r & 3) == 0) {
      // Vanilla: skeleton 20, enderman 1 (and ghasts, not here)
      nether_mob = (r >> 20) % 21 == 0 ? MOB_ENDERMAN : MOB_SKELETON;
    }
    else if (
      ((biome == W_crimson_forest && (r & 3) < 2) || (biome == W_nether_wastes && (r & 7) == 0)) &&
      countPiglins(0, 0, -1) < PIGLIN_BIOME_CAP
    ) nether_mob = MOB_PIGLIN;
    if (nether_mob == MOB_ZOMBIFIED_PIGLIN) {
      int n = 0;
      for (int j = 0; j < MAX_MOBS; j ++) n += mob_data[j].type == MOB_ZOMBIFIED_PIGLIN;
      if (n >= ZPIGLIN_CAP) nether_mob = 0;
    }
    if (!nether_mob) return;
  } else if (end) {
    if ((r & 3) >= END_ENDERMAN_CHANCE) return;
    nether_mob = MOB_ENDERMAN;
  } else if ((r & 3) != 0) {
    // One in every 4 new Overworld chunks spawns a mob
    return;
  }

  // Start 8 below the player's feet and move upward until a valid space
  // is found: something solid below, room for feet and head (and below
  // the Nether's bedrock roof)
  int top = nether ? 120 : 255;
  uint8_t mob_y = y - 8;
  block_t b_low = getBlockAt(mob_x, mob_y - 1, mob_z);
  block_t b_mid = getBlockAt(mob_x, mob_y, mob_z);
  block_t b_top = getBlockAt(mob_x, mob_y + 1, mob_z);
  while (mob_y < top) {
    if (!isMobPassable(b_low) && isMobSpawnable(b_mid) && isMobSpawnable(b_top)) break;
    b_low = b_mid;
    b_mid = b_top;
    b_top = getBlockAt(mob_x, mob_y + 2, mob_z);
    mob_y ++;
  }
  if (mob_y >= top) return;
  // Endermen are 3 blocks tall
  uint8_t room_for_3 = isMobSpawnable(getBlockAt(mob_x, mob_y + 2, mob_z));

  if (nether || end) {
    if ((nether_mob == MOB_ENDERMAN || nether_mob == MOB_WITHER_SKELETON) && !room_for_3) return;
    // A fortress spawn must still be inside a piece where it stands
    if (fortress && !isInsideNetherFortress(mob_x, mob_y, mob_z)) return;
    if (nether_mob == MOB_BLAZE && !flyerFits(-1, mob_x, mob_y, mob_z)) return;
    uint8_t health = nether_mob == MOB_ENDERMAN ? ENDERMAN_HEALTH : nether_mob == MOB_BLAZE ? BLAZE_HEALTH :
      nether_mob == MOB_PIGLIN ? PIGLIN_HEALTH : nether_mob == MOB_ZOMBIFIED_PIGLIN ? ZPIGLIN_HEALTH :
      nether_mob == MOB_WITHER_SKELETON ? WITHER_SKELETON_HEALTH : SKELETON_HEALTH;
    spawnMob(nether_mob, mob_x, mob_y, mob_z, health);
    return;
  }

  // Passive mobs spawn under the open sky by day. Hostiles need darkness
  // (vanilla: block light 0, and no daylight): not under the open sky by
  // day, and never near a torch or other placed light.
  uint8_t day = world_time < 13000 || world_time > 23460;
  uint8_t sky = seesSky(mob_x, mob_y + 2, mob_z);
  if (day && sky) {
    // Animals keep to their share of the slots (PASSIVE_MOB_CAP)
    int animals = 0;
    for (int j = 0; j < MAX_MOBS; j ++) animals += mob_data[j].type != 0 && isPassiveMob(mob_data[j].type);
    if (animals >= PASSIVE_MOB_CAP) return;
    uint32_t mob_choice = (r >> 12) & 3;
    if (mob_choice == 0) spawnMob(MOB_CHICKEN, mob_x, mob_y, mob_z, 4);
    else if (mob_choice == 1) spawnMob(MOB_COW, mob_x, mob_y, mob_z, 10);
    else if (mob_choice == 2) spawnMob(MOB_PIG, mob_x, mob_y, mob_z, 10);
    else spawnMob(MOB_SHEEP, mob_x, mob_y, mob_z, 8);
  } else if (isNearPlacedLight(mob_x, mob_y, mob_z)) {
    return;
  } else if (((r >> 16) & 15) < OVERWORLD_ENDERMAN_CHANCE && room_for_3) {
    // Night, or anywhere dark without sky (caves) by day, like vanilla
    spawnMob(MOB_ENDERMAN, mob_x, mob_y, mob_z, ENDERMAN_HEALTH);
  } else {
    // Vanilla's monster weights: zombie 95 (+5 zombie villagers),
    // skeleton, creeper and spider 100 each: a quarter each
    switch ((r >> 14) & 3) {
      case 0:
        // Some are babies (vanilla 5%)
        if (fast_rand() % 100 < BABY_ZOMBIE_PERCENT) next_spawn_state = ZB_BABY;
        spawnMob(MOB_ZOMBIE, mob_x, mob_y, mob_z, 20);
        next_spawn_state = 0;
        break;
      case 1: spawnMob(MOB_SKELETON, mob_x, mob_y, mob_z, SKELETON_HEALTH); break;
      case 2: spawnMob(MOB_CREEPER, mob_x, mob_y, mob_z, CREEPER_HEALTH); break;
      default: spawnMob(MOB_SPIDER, mob_x, mob_y, mob_z, SPIDER_HEALTH); break;
    }
  }

}

void markNextSpawnBaby (void) {
  next_spawn_state = ZB_BABY;
}

uint8_t isBabyZombie (int i) {
  return mob_data[i].type == MOB_ZOMBIE && (ext.state[i] & ZB_BABY);
}

void onZombifiedPiglinKilled (int i, PlayerData *killer) {
  alertZombifiedPiglins(i, killer);
}

// Sends entity flags (byte 0) of a glowing or no longer glowing entity
static void sendGlowFlags (int entity_id) {
  if (entity_id >= 0) {
    PlayerData *player;
    if (getPlayerData(entity_id, &player)) return;
    broadcastFireFlag(player, player_fire[player - player_data] != 0);
    return;
  }
  int i = -2 - entity_id;
  if (i < 0 || i >= MAX_MOBS || mob_data[i].type == 0) return;
  uint8_t on_fire = (ext.state[i] & ZB_SHOWN_FIRE) && burnsInDaylight(mob_data[i].type);
  uint8_t entry[3] = { 0, META_BYTE, (uint8_t)((on_fire ? 0x01 : 0x00) | isGlowing(entity_id)) };
  for (int j = 0; j < MAX_PLAYERS; j ++) {
    if (!seesDimension(j, mob_dimension[i])) continue;
    sc_setEntityDataBytes(player_data[j].client_fd, entity_id, entry, 1);
  }
}

void startGlowing (int entity_id) {
  int k = 0;
  for (int j = 0; j < MAX_GLOWING; j ++) {
    if (glowing[j].seconds && glowing[j].id == entity_id) { k = j; break; }
    // Else a free entry, or the one closest to running out
    if (glowing[j].seconds < glowing[k].seconds) k = j;
  }
  if (glowing[k].seconds && glowing[k].id != entity_id) {
    int old = glowing[k].id;
    glowing[k].seconds = 0;
    sendGlowFlags(old);
  }
  glowing[k].id = (int16_t)entity_id;
  glowing[k].seconds = GLOW_SECONDS;
  sendGlowFlags(entity_id);
  // A player also gets the effect itself (icon and outline on their screen)
  PlayerData *player;
  if (entity_id >= 0 && !getPlayerData(entity_id, &player)) applyGlowingEffect(player, GLOW_SECONDS * 20);
}

static void tickGlowing () {
  for (int k = 0; k < MAX_GLOWING; k ++) {
    if (!glowing[k].seconds) continue;
    // Death ends it (vanilla removes effects on death)
    int id = glowing[k].id;
    PlayerData *player;
    uint8_t dead = id >= 0 ? getPlayerData(id, &player) || player->health == 0 :
      mob_data[-2 - id].type == 0 || (mob_data[-2 - id].data & 31) == 0;
    if (dead) { glowing[k].seconds = 0; continue; }
    if (-- glowing[k].seconds) continue;
    sendGlowFlags(id);
  }
}

void tickMobExtras (uint8_t second_tick) {
  tickProjectiles();
  tickThrowables(); // Players' bows, arrow pickup, ender pearls (throwables.c)
  tickVillagers(second_tick); // Villagers that are still to appear (villager.c)
  tickDungeonSpawners(); // Dungeon spawners (ow_dungeon.c)
  if (!second_tick) return;
  // (once a second for every dimension: the Overworld is always loaded)
  if (current_dimension == DIM_overworld) tickGlowing();
  tickBurningPlayers();
  tickBlazeSpawners();
  tickPiglinSpawns();
}

void resetMobExtras () {
  // current_dimension is unloaded, with nobody there to tell: its
  // projectiles go, and so does the state of its mobs (removed already)
  for (int j = 0; j < MAX_PROJECTILES; j ++) {
    if (projectiles[j].dim == current_dimension) projectiles[j].type = 0;
  }
  for (int i = 0; i < MAX_MOBS; i ++) {
    if (mob_data[i].type != 0) continue;
    ext.timer[i] = 0;
    ext.state[i] = 0;
    ext.bonus_hp[i] = 0;
  }
  // The Nether's spawners and piglin timer go with it, the Overworld's
  // dungeon spawners with the Overworld
  if (current_dimension == DIM_the_nether) {
    piglin_spawn_timer = 0;
    memset(blaze_spawners, 0, sizeof(blaze_spawners));
  }
  if (current_dimension == DIM_overworld) resetDungeonSpawners();
}

/* ------------------------- for players' projectiles (src/throwables.c) */

float projectileBlockHit (float x0, float y0, float z0, float x1, float y1, float z1) {
  return traceSegment(x0, y0, z0, x1, y1, z1);
}

float projectileBoxHit (
  float x0, float y0, float z0, float dx, float dy, float dz,
  float min_x, float min_y, float min_z, float max_x, float max_y, float max_z
) {
  return segmentHitsBox(x0, y0, z0, dx, dy, dz, min_x, min_y, min_z, max_x, max_y, max_z);
}

void freeProjectile (int j) {
  removeProjectile(j);
}
