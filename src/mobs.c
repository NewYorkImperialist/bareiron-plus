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
#include "worldgen.h"
#include "worldgen_nether.h"
#include "packets.h"
#include "procedures.h"
#include "dimension.h"
#include "mobs.h"

#if MAX_PLAYERS > 16
  #error "mobs.c keeps an enderman's target player in 4 bits"
#endif

#define PI_F 3.14159265f

// sound_event registry IDs (notchian/generated/reports/registries.json)
#define SOUND_ARROW_HIT 82
#define SOUND_BLAZE_SHOOT 166
#define SOUND_ENDERMAN_TELEPORT 515
#define SOUND_SKELETON_SHOOT 1334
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

// Seconds each player keeps burning (see setPlayerOnFire)
static uint8_t player_fire[MAX_PLAYERS];
// Seconds until fortress spawners may make the next blaze
static uint8_t blaze_spawn_timer;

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

static uint8_t isWater (uint8_t block) {
  return block >= B_water && block < B_water + 8;
}

static uint8_t isLavaBlock (uint8_t block) {
  return block >= B_lava && block < B_lava + 4;
}

uint8_t isMobPassable (uint8_t b) {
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
      return true;
  }
  return false;
}

static uint8_t isFireBlock (uint8_t block) {
  return block == B_fire || block == B_soul_fire;
}

// Somewhere a mob may appear: passable, not a fluid, fire or portal
static uint8_t isMobSpawnable (uint8_t b) {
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

// Players a mob may target or hit: in the game, loaded and alive
static uint8_t isTargetable (PlayerData *player) {
  return (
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

// Byte angle from a mob toward a player
static uint8_t angleToward (int i, PlayerData *player) {
  return angleOf(player->x - mob_data[i].x, player->z - mob_data[i].z);
}

static void playMobSound (int entity_id, int sound) {
  float pitch = 0.8f + randFloat() * 0.4f;
  for (int j = 0; j < MAX_PLAYERS; j ++) {
    if (!isInPlayState(player_data[j].client_fd)) continue;
    sc_entitySoundEffect(player_data[j].client_fd, sound, SOUND_CATEGORY_HOSTILE, entity_id, 1.0f, pitch);
  }
}

// Sends entity metadata entries (index, serializer, 1-byte value) of mob i
static void broadcastMobData (int i, const uint8_t *entries, int count) {
  for (int j = 0; j < MAX_PLAYERS; j ++) {
    if (!isInPlayState(player_data[j].client_fd)) continue;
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

uint8_t moveMob (int i, short new_x, short new_z, uint8_t yaw, uint32_t r, PlayerData *toward) {

  short old_x = mob_data[i].x, old_z = mob_data[i].z;
  uint8_t old_y = mob_data[i].y, new_y = old_y;
  uint8_t tall = mob_data[i].type == MOB_ENDERMAN;

  // Holds the block that the mob is moving into
  uint8_t block = getBlockAt(new_x, new_y, new_z);
  // Holds the block above the target block, i.e. the "head" block
  uint8_t block_above = getBlockAt(new_x, new_y + 1, new_z);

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

  // Check if we're supposed to climb/drop one block
  // The checks above already ensure that there's enough space to climb
  if (!isMobPassable(block)) new_y += 1;
  else if (isMobPassable(getBlockAt(new_x, new_y - 1, new_z))) new_y -= 1;

  // Exit early if all movement was cancelled
  if (new_x == old_x && new_z == old_z && new_y == old_y) return false;

  // Prevent collisions with other mobs
  for (int j = 0; j < MAX_MOBS; j ++) {
    if (j == i) continue;
    if (mob_data[j].type == 0) continue;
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
  uint8_t feet = getBlockAt(x, y, z), head = getBlockAt(x, y + 1, z);
  if (!isMobPassable(feet) || !isMobPassable(head)) return false;
  if (isLavaBlock(feet) || isLavaBlock(head)) return false;
  for (int j = 0; j < MAX_MOBS; j ++) {
    if (j == i || mob_data[j].type == 0) continue;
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
    if (!isInPlayState(player_data[k].client_fd)) continue;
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
  p->type = type;
  p->owner = owner;
  p->ticks = SECONDS_TO_TICKS(PROJECTILE_MAX_SECONDS);
  p->flags = PROJECTILE_FRESH;

  uint8_t uuid[16];
  for (int k = 0; k < 16; k += 4) {
    uint32_t r = fast_rand();
    memcpy(uuid + k, &r, 4);
  }
  // Arrows face along their flight (their yaw is atan2(vx, vz), the
  // opposite of other entities), fireballs are drawn facing the camera
  uint8_t yaw = 0, pitch = 0;
  if (type == ENTITY_ARROW) {
    yaw = (uint8_t)(int)floorf(atan2f(vx, vz) * (128.0f / PI_F));
    pitch = (uint8_t)(int)floorf(atan2f(vy, sqrtf(vx * vx + vz * vz)) * (128.0f / PI_F));
  }
  // The data field holds the shooter's entity ID
  int data = owner >= 0 ? -2 - owner : 0;
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    if (!isInPlayState(player_data[k].client_fd)) continue;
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
static PlayerData *projectileVictim (float x0, float y0, float z0, float dx, float dy, float dz) {
  PlayerData *victim = NULL;
  float best = 2.0f;
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    PlayerData *player = &player_data[k];
    if (player->client_fd == -1 || !isTargetable(player)) continue;
    float t = segmentHitsBox(
      x0, y0, z0, dx, dy, dz,
      player->x - 0.1f, player->y - 0.3f, player->z - 0.1f,
      player->x + 1.1f, player->y + 2.1f, player->z + 1.1f
    );
    if (t >= 0 && t < best) { best = t; victim = player; }
  }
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
  PlayerData *victim = projectileVictim(p->x, p->y, p->z, p->vx * reach, p->vy * reach, p->vz * reach);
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
    if (p->type == 0) continue;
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
      stepProjectile(j);
    }
  }
}

/* --------------------------------------------------------- burning */

uint8_t playerFireSeconds (PlayerData *player) {
  return player_fire[player - player_data];
}

// Tells everyone whether a player is on fire (entity flag 0x01), along
// with their sneaking and sprinting flags, which share the byte
static void broadcastFireFlag (PlayerData *player, uint8_t on) {
  uint8_t entry[3] = { 0, META_BYTE, 0 };
  if (on) entry[2] |= 0x01;
  if (player->flags & 0x04) entry[2] |= 0x02;
  if (player->flags & 0x08) entry[2] |= 0x08;
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    if (!isInPlayState(player_data[k].client_fd)) continue;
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
  if (target) {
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
      if (j == i || mob_data[j].type == 0) continue;
      taken = mob_data[j].x == tx && mob_data[j].z == tz && abs((int)mob_data[j].y - ty) < 3;
    }
    if (taken) continue;
    mob_data[i].x = tx;
    mob_data[i].y = ty;
    mob_data[i].z = tz;
    // Straight there, with portal particles and the teleport sound
    snapMobRender(i);
    for (int k = 0; k < MAX_PLAYERS; k ++) {
      if (!isInPlayState(player_data[k].client_fd)) continue;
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
        if (!isInPlayState(player_data[k].client_fd)) continue;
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

/* ------------------------------------------------------------ dispatch */

uint8_t isSpecialMob (uint8_t type) {
  return type == MOB_SKELETON || type == MOB_BLAZE || type == MOB_ENDERMAN;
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
    if (player->client_fd == -1) continue;
    int dx = player->x - mob->x, dy = (int)player->y - mob->y, dz = player->z - mob->z;
    uint32_t manhattan = abs(dx) + abs(dz);
    if (manhattan < closest) closest = manhattan;
    if (!isTargetable(player)) continue;
    int dist2 = dx * dx + dy * dy + dz * dz;
    if (dist2 < target_dist2) { target_dist2 = dist2; target = player; }
  }

  // Despawn mobs past a certain distance from the nearest player
  if (closest > MOB_DESPAWN_DISTANCE) {
    mob->type = 0;
    for (int j = 0; j < MAX_PLAYERS; j ++) {
      if (!isInPlayState(player_data[j].client_fd)) continue;
      sc_removeEntity(player_data[j].client_fd, -2 - i);
    }
    return;
  }

  switch (mob->type) {
    case MOB_SKELETON: tickSkeleton(i, target, target_dist2, second_tick, r); break;
    case MOB_BLAZE: tickBlaze(i, target, target_dist2, second_tick, r); break;
    case MOB_ENDERMAN: tickEnderman(i, target, target_dist2, second_tick, r); break;
    default: break;
  }

}

void onMobSpawned (int i, uint8_t health) {
  ext.timer[i] = 0;
  ext.state[i] = 0;
  ext.bonus_hp[i] = health > 31 ? health - 31 : 0;
  // Skeletons carry a bow
  if (mob_data[i].type == MOB_SKELETON) {
    for (int j = 0; j < MAX_PLAYERS; j ++) {
      if (!isInPlayState(player_data[j].client_fd)) continue;
      sc_setEquipment(player_data[j].client_fd, -2 - i, 0, I_bow);
    }
  }
}

void sendMobExtras (int client_fd, int i) {
  int entity_id = -2 - i;
  switch (mob_data[i].type) {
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
    default: break;
  }
}

uint8_t isMobImmune (int i, uint8_t damage_type) {
  // Blazes don't burn
  return mob_data[i].type == MOB_BLAZE && (
    damage_type == D_on_fire || damage_type == D_in_fire ||
    damage_type == D_lava || damage_type == D_fireball
  );
}

uint8_t absorbMobDamage (int i, uint8_t damage) {
  uint8_t bonus = ext.bonus_hp[i];
  if (bonus >= damage) {
    ext.bonus_hp[i] = bonus - damage;
    return 0;
  }
  ext.bonus_hp[i] = 0;
  return damage - bonus;
}

uint8_t onMobHurt (int i, PlayerData *attacker) {
  if (mob_data[i].type != MOB_ENDERMAN) return false;
  if (attacker != NULL) angerEnderman(i, attacker, false);
  // Teleports away from some hits (vanilla: most hits from non-mobs, like
  // fire and lava)
  uint32_t r = fast_rand();
  uint8_t go = attacker != NULL ? r % ENDERMAN_TELEPORT_ON_HIT == 0 : r % 10 != 0;
  if (!go) return false;
  return teleportMob(i, mob_data[i].x, mob_data[i].y, mob_data[i].z, 8);
}

float mobGlideStep (int i) {
  uint8_t type = mob_data[i].type;
  if (isPassiveMob(type) && ((mob_data[i].data >> 6) & 3)) return 1.0f / PANIC_STEP_TICKS;
  if (type == MOB_BLAZE) return 1.0f / BLAZE_STEP_TICKS;
  if (type == MOB_ENDERMAN && (ext.state[i] & ME_ANGRY)) return 1.0f / ENDERMAN_RUN_STEP_TICKS;
  return 1.0f / WALK_STEP_TICKS;
}

/* ------------------------------------------------------------ spawning */

// The Nether generator's spawner lookup, with a fallback for builds
// without it (like dimension.c's)
__attribute__((weak)) int getNetherFortressSpawners (int x, int z, int *xs, int *ys, int *zs, int max) {
  (void)x; (void)z; (void)xs; (void)ys; (void)zs; (void)max;
  return 0;
}

// Once every BLAZE_SPAWN_SECONDS: a blaze appears near a fortress spawner
// that a player is close to, unless enough blazes are around it already
static void tickBlazeSpawners () {
  if (current_dimension != DIM_the_nether || difficulty == 0) return;
  if (blaze_spawn_timer) {
    blaze_spawn_timer --;
    return;
  }
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    PlayerData *player = &player_data[k];
    if (player->client_fd == -1 || !isTargetable(player)) continue;
    int xs[2], ys[2], zs[2];
    int n = getNetherFortressSpawners(player->x, player->z, xs, ys, zs, 2);
    for (int s = 0; s < n; s ++) {
      int dx = xs[s] - player->x, dy = ys[s] - (int)player->y, dz = zs[s] - player->z;
      if (dx * dx + dy * dy + dz * dz > BLAZE_SPAWNER_RANGE * BLAZE_SPAWNER_RANGE) continue;
      // Mined spawners don't spawn
      if (getBlockAt(xs[s], ys[s], zs[s]) != B_spawner) continue;
      int count = 0;
      for (int j = 0; j < MAX_MOBS; j ++) {
        if (mob_data[j].type != MOB_BLAZE || (mob_data[j].data & 31) == 0) continue;
        if (abs(mob_data[j].x - xs[s]) <= 8 && abs(mob_data[j].z - zs[s]) <= 8 && abs((int)mob_data[j].y - ys[s]) <= 8) count ++;
      }
      if (count >= BLAZES_PER_SPAWNER) continue;
      // A free spot up to 3 blocks from the spawner, a block up or down
      for (int attempt = 0; attempt < 6; attempt ++) {
        uint32_t r = fast_rand();
        short x = xs[s] + (int)(r % 7) - 3;
        short z = zs[s] + (int)((r >> 8) % 7) - 3;
        int y = ys[s] + (int)((r >> 16) % 3) - 1;
        if (!isMobSpawnable(getBlockAt(x, y, z)) || !isMobSpawnable(getBlockAt(x, y + 1, z))) continue;
        if (!flyerFits(-1, x, y, z)) continue;
        spawnMob(MOB_BLAZE, x, y, z, BLAZE_HEALTH);
        blaze_spawn_timer = BLAZE_SPAWN_SECONDS > 1 ? BLAZE_SPAWN_SECONDS - 1 : 0;
        return;
      }
    }
  }
}

void spawnMobsInNewChunk (short chunk_x, short chunk_z, short dx, short dz, int y) {

  uint32_t r = fast_rand();
  uint8_t nether = current_dimension == DIM_the_nether;
  if (current_dimension != DIM_overworld && !nether) return;

  // The mob is placed in the middle of the new chunk row,
  // at a random position within the chunk
  short mob_x = (chunk_x + dx * VIEW_DISTANCE) * 16 + ((r >> 4) & 15);
  short mob_z = (chunk_z + dz * VIEW_DISTANCE) * 16 + ((r >> 8) & 15);

  // What to spawn in the Nether, by biome (nothing elsewhere)
  uint8_t nether_mob = 0;
  if (nether) {
    uint8_t biome = getNetherBiomeAt(mob_x, mob_z);
    if (biome == W_warped_forest && (r & 3) < WARPED_FOREST_ENDERMAN_CHANCE) nether_mob = MOB_ENDERMAN;
    else if (NETHER_SKELETONS && biome == W_soul_sand_valley && (r & 3) == 0) nether_mob = MOB_SKELETON;
    if (!nether_mob) return;
  } else if ((r & 3) != 0) {
    // One in every 4 new Overworld chunks spawns a mob
    return;
  }

  // Start 8 below the player's feet and move upward until a valid space
  // is found: something solid below, room for feet and head (and below
  // the Nether's bedrock roof)
  int top = nether ? 120 : 255;
  uint8_t mob_y = y - 8;
  uint8_t b_low = getBlockAt(mob_x, mob_y - 1, mob_z);
  uint8_t b_mid = getBlockAt(mob_x, mob_y, mob_z);
  uint8_t b_top = getBlockAt(mob_x, mob_y + 1, mob_z);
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

  if (nether) {
    if (nether_mob == MOB_ENDERMAN && !room_for_3) return;
    spawnMob(nether_mob, mob_x, mob_y, mob_z, nether_mob == MOB_ENDERMAN ? ENDERMAN_HEALTH : SKELETON_HEALTH);
    return;
  }

  // Spawn passive mobs above ground during the day,
  // or hostiles underground and during the night
  uint8_t day = world_time < 13000 || world_time > 23460;
  if (day && mob_y > 48) {
    uint32_t mob_choice = (r >> 12) & 3;
    if (mob_choice == 0) spawnMob(MOB_CHICKEN, mob_x, mob_y, mob_z, 4);
    else if (mob_choice == 1) spawnMob(MOB_COW, mob_x, mob_y, mob_z, 10);
    else if (mob_choice == 2) spawnMob(MOB_PIG, mob_x, mob_y, mob_z, 10);
    else spawnMob(MOB_SHEEP, mob_x, mob_y, mob_z, 8);
  } else if (!day && ((r >> 16) & 15) < OVERWORLD_ENDERMAN_CHANCE && room_for_3) {
    spawnMob(MOB_ENDERMAN, mob_x, mob_y, mob_z, ENDERMAN_HEALTH);
  } else if ((r >> 14) & 1) {
    spawnMob(MOB_SKELETON, mob_x, mob_y, mob_z, SKELETON_HEALTH);
  } else {
    spawnMob(MOB_ZOMBIE, mob_x, mob_y, mob_z, 20);
  }

}

void tickMobExtras (uint8_t second_tick) {
  tickProjectiles();
  if (!second_tick) return;
  tickBurningPlayers();
  tickBlazeSpawners();
}

void resetMobExtras () {
  // Clients drop their entities when changing dimension, nothing to send
  for (int j = 0; j < MAX_PROJECTILES; j ++) projectiles[j].type = 0;
  for (int i = 0; i < MAX_MOBS; i ++) {
    ext.timer[i] = 0;
    ext.state[i] = 0;
    ext.bonus_hp[i] = 0;
  }
  for (int p = 0; p < MAX_PLAYERS; p ++) player_fire[p] = 0;
  blaze_spawn_timer = 0;
}
