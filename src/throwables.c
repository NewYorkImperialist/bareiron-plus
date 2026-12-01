/*
 * bareiron+ player projectiles (see include/throwables.h): bows, snowballs,
 * eggs and ender pearls, with vanilla 1.21.8's values (BowItem,
 * AbstractArrow, ThrowableProjectile, Snowball, ThrownEgg,
 * ThrownEnderpearl).
 *
 * - A bow draws while Use Item is held and fires on Release Use Item. Its
 *   power grows with the draw time: (t^2 + 2t) / 3 for t = seconds, capped
 *   at 1; the arrow flies at 3 * power blocks per tick, a full draw is a
 *   critical arrow, and shots under power 0.1 don't fire. Arrows hit for
 *   ceil(speed * 2) when they land (crits add 0 to damage / 2 + 1 more).
 *   A player's arrow stuck in a block can be picked up again.
 * - Snowballs, eggs and ender pearls fly at 1.5 blocks per tick. Snowballs
 *   hit blazes for 3, they and eggs hit everything else for 0 (knockback);
 *   an egg makes a chicken 1 time in 8. An ender pearl takes its thrower to
 *   where it hit, for 5 damage, and resets their fall.
 * - Projectiles hit mobs, other players (never their own shooter), End
 *   crystals (endfight.c, any projectile destroys one) and the dragon
 *   (dragon.c). Endermen dodge them by teleporting.
 *
 * They fly in mobs.c's projectile slots, so a dimension change clears them
 * (resetMobExtras) and they need no RAM of their own. Player positions are
 * whole blocks here, so shots start from the middle of the shooter's block,
 * at their eyes.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "globals.h"
#include "tools.h"
#include "varnum.h"
#include "registries.h"
#include "worldgen.h"
#include "packets.h"
#include "procedures.h"
#include "dimension.h"
#include "mobs.h"
#include "endfight.h"
#include "dragon.h"
#include "vanilla.h"
#include "potions.h"
#include "throwables.h"

#define PI_F 3.14159265f

// Entity type IDs (notchian/generated/reports/registries.json)
#define TYPE_EGG 37
#define TYPE_ENDER_PEARL 42
#define TYPE_SNOWBALL 115
#define TYPE_SPLASH_POTION 100

// sound_event registry IDs, and sound categories
#define SOUND_ARROW_HIT 82
#define SOUND_ARROW_SHOOT 84
#define SOUND_EGG_THROW 488
#define SOUND_ENDER_PEARL_THROW 520
#define SOUND_ITEM_PICKUP 817
#define SOUND_PLAYER_TELEPORT 1185
#define SOUND_SNOWBALL_THROW 1413
#define SOUND_SPLASH_POTION_THROW 1429
// World event: a splash potion breaks (particles in its color, the sound)
#define EVENT_SPLASH_POTION 2002
#define CATEGORY_NEUTRAL 6
#define CATEGORY_PLAYERS 7

// Vanilla: projectiles start 0.1 below the eyes (1.62 standing, 1.27
// sneaking)
#define EYE_HEIGHT 1.62f
#define EYE_HEIGHT_SNEAKING 1.27f
// Spread per unit of inaccuracy (vanilla Projectile.getMovementToShoot)
#define SPREAD 0.0172275f
// Base arrow damage, multiplied by the speed when it lands
#define ARROW_DAMAGE 2.0f
// Ender pearl damage to the thrower on landing (vanilla: 5, ender_pearl
// damage, which bypasses armor)
#define ENDER_PEARL_DAMAGE 5
// Ender pearl cooldown in vanilla ticks
#define ENDER_PEARL_COOLDOWN 20
// Vanilla hit boxes count this much bigger for projectiles
#define HIT_MARGIN 0.3f
// How long a player's arrow stays stuck (and can be picked up). Vanilla:
// 60 s; kept within the 8-bit tick counter (it's the first to make room
// for a new projectile anyway).
#define PLAYER_ARROW_STUCK_SECONDS 20.0f

// A number of seconds as a whole number of server ticks, 1..255
#define SECONDS_TO_TICKS(s) ((s) * TICKS_PER_SECOND >= 255 ? 255 : (s) * TICKS_PER_SECOND >= 1 ? (uint8_t)((s) * TICKS_PER_SECOND + 0.5f) : 1)
// Server ticks a player's projectile may fly (they land long before)
#define FLIGHT_TICKS SECONDS_TO_TICKS(20.0f)
// Server ticks to wait for an ender pearl's thrower to arrive
#define PEARL_WAIT_TICKS SECONDS_TO_TICKS(3.0f)

/*
 * Per player, by player_data index. 49 bytes, plus 2.
 *   draw_start: vanilla tick (50 ms, mod 256) when they started drawing a
 *     bow, 0 when not drawing (a real 0 is stored as 1)
 *   draw_offhand: bit p set while player p draws with the off hand
 *   pearl_wait, pearl_y: an ender pearl just sent them to Y pearl_y; for
 *     pearl_wait more server ticks, falls are reset until they get there
 */
static uint8_t draw_start[MAX_PLAYERS];
static uint16_t draw_offhand;
static uint8_t pearl_wait[MAX_PLAYERS];
static uint8_t pearl_y[MAX_PLAYERS];

/* ------------------------------------------------------------ helpers */

// Uniform in [0, 1)
static float randFloat () {
  return (fast_rand() & 0xFFFFFF) * (1.0f / 16777216.0f);
}

// Vanilla's triangle distribution: -spread..spread, most likely 0
static float randTriangle (float spread) {
  return (randFloat() - randFloat()) * spread;
}

// Vanilla ticks (50 ms) since boot, mod 256
static uint8_t nowTicks () {
  return (uint8_t)(get_program_time() / 50000);
}

static uint8_t isWater (block_t block) {
  return block >= B_water && block < B_water + 8;
}

// (for the players in current_dimension, where the entity is)
static void playSound (int entity_id, int sound, uint8_t category, float volume, float pitch) {
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    if (!seesHere(k)) continue;
    sc_entitySoundEffect(player_data[k].client_fd, sound, category, entity_id, volume, pitch);
  }
}

static void playArrowHit (int j) {
  playSound(PROJECTILE_ENTITY_ID - j, SOUND_ARROW_HIT, CATEGORY_NEUTRAL, 1.0f, 1.2f / (randFloat() * 0.2f + 0.9f));
}

// Sends a one-byte entity metadata entry of player p's entity to everyone
// in their dimension but them
static void broadcastByte (int p, uint8_t index, uint8_t value) {
  int entity_id = player_data[p].client_fd;
  uint8_t entry[3] = { index, 0, value }; // Serializer 0: byte
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    int fd = player_data[k].client_fd;
    if (k == p || !seesDimension(k, player_dimension[p])) continue;
    sc_setEntityDataBytes(fd, entity_id, entry, 1);
  }
}

// Shows a container slot's contents to its player again
static void syncSlot (PlayerData *player, uint8_t slot) {
  sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), player->inventory_count[slot], player->inventory_items[slot]);
}

// Uses up one item from a slot (unless in creative)
static void useOne (PlayerData *player, uint8_t slot) {
  if (GAMEMODE != 1 && player->inventory_count[slot] != 0) {
    player->inventory_count[slot] --;
    if (player->inventory_count[slot] == 0) player->inventory_items[slot] = 0;
  }
  syncSlot(player, slot);
}

// The arrows a bow shoots, like vanilla Player.getProjectile: the off
// hand, the main hand, then the inventory from slot 0. -1 if none.
#define isArrowItem(it) ((it) == I_arrow || (it) == I_spectral_arrow)
static int findArrow (PlayerData *player) {
  if (isArrowItem(player->inventory_items[40]) && player->inventory_count[40]) return 40;
  if (isArrowItem(player->inventory_items[player->hotbar]) && player->inventory_count[player->hotbar]) return player->hotbar;
  for (int i = 0; i < 36; i ++) {
    if (isArrowItem(player->inventory_items[i]) && player->inventory_count[i]) return i;
  }
  return -1;
}

// The player's rotation in degrees from PlayerData, which keeps it in
// steps of 180/127 (yaw, after truncating to whole degrees) and 90/127
// (pitch), rounded toward zero: this undoes the bias
static float storedYaw (PlayerData *player) {
  float y = player->yaw;
  if (y > 0) y += 0.5f;
  else if (y < 0) y -= 0.5f;
  return y * (180.0f / 127.0f) + 0.5f;
}

static float storedPitch (PlayerData *player) {
  float p = player->pitch;
  if (p > 0) p += 0.5f;
  else if (p < 0) p -= 0.5f;
  return p * (90.0f / 127.0f);
}

// The shooter of a player's projectile, if they're still in the game (and
// in its dimension)
static PlayerData *projectileOwner (Projectile *p) {
  if (p->owner < 0 || p->owner >= MAX_PLAYERS) return NULL;
  return seesDimension(p->owner, p->dim) ? &player_data[p->owner] : NULL;
}

/* ----------------------------------------------------------- shooting */

// Launches a projectile from the player's eyes in direction yaw/pitch
// (degrees) like vanilla shootFromRotation, from the player's exact
// position and carrying their movement (vertical only in the air), as
// vanilla adds the shooter's known movement. Returns its slot or -1 (all
// slots in flight).
static int launch (PlayerData *player, uint8_t type, float yaw, float pitch, float pitch_offset, float speed, uint8_t flags) {
  float eye = (player->flags & 0x04) ? EYE_HEIGHT_SNEAKING : EYE_HEIGHT;
  float x, y, z, mx, my, mz;
  getPlayerExactMotion(player, &x, &y, &z, &mx, &my, &mz);
  y += eye - 0.1f;
  float yr = yaw * (PI_F / 180.0f), pr = pitch * (PI_F / 180.0f);
  // A unit vector already, like vanilla's normalize(); inaccuracy 1
  float dx = -sinf(yr) * cosf(pr), dy = -sinf(pr + pitch_offset * (PI_F / 180.0f)), dz = cosf(yr) * cosf(pr);
  dx += randTriangle(SPREAD);
  dy += randTriangle(SPREAD);
  dz += randTriangle(SPREAD);
  int j = spawnProjectile(type, -1, x, y, z, dx * speed + mx, dy * speed + my, dz * speed + mz);
  if (j < 0) return -1;
  Projectile *p = &projectiles[j];
  p->owner = (int8_t)(player - player_data);
  p->flags |= PROJECTILE_PLAYER | flags;
  p->ticks = FLIGHT_TICKS;
  return j;
}

// Vanilla BowItem.getPowerForTime, from the draw time in vanilla ticks
static float bowPower (int ticks) {
  float f = ticks / 20.0f;
  f = (f * f + f * 2.0f) / 3.0f;
  return f > 1.0f ? 1.0f : f;
}

// Other players see the bow drawn while a living entity's hand is active
// (metadata 8: 0x01 hand active, 0x02 off hand)
static void stopDraw (int p) {
  if (!draw_start[p]) return;
  draw_start[p] = 0;
  broadcastByte(p, 8, 0);
}

// Starts drawing the bow in `hand`, if there are arrows to shoot (vanilla)
static void startDraw (PlayerData *player, uint8_t hand) {
  int p = player - player_data;
  if (GAMEMODE != 1 && findArrow(player) < 0) {
    stopDraw(p);
    return;
  }
  uint8_t t = nowTicks();
  draw_start[p] = t ? t : 1;
  if (hand) draw_offhand |= (uint16_t)(1u << p);
  else draw_offhand &= (uint16_t)~(1u << p);
  broadcastByte(p, 8, hand ? 0x03 : 0x01);
}

// S->C Cooldown: greys out the item's group (here: its own ID) for
// `ticks` vanilla ticks
static void sendCooldown (int client_fd, const char *group, int ticks) {
  int len = strlen(group);
  writeVarInt(client_fd, 1 + sizeVarInt(len) + len + sizeVarInt(ticks));
  writeByte(client_fd, 0x16);
  writeVarInt(client_fd, len);
  send_all(client_fd, group, len);
  writeVarInt(client_fd, ticks);
}

// Throws the snowball, egg or ender pearl in `slot` along the rotation
// from the Use Item packet
static void throwItem (PlayerData *player, uint8_t slot, uint16_t item, float yaw, float pitch) {
  uint8_t type = item == I_ender_pearl ? TYPE_ENDER_PEARL : item == I_egg ? TYPE_EGG : TYPE_SNOWBALL;
  int sound = item == I_ender_pearl ? SOUND_ENDER_PEARL_THROW : item == I_egg ? SOUND_EGG_THROW : SOUND_SNOWBALL_THROW;
  // Vanilla plays the throw sound first, at the thrower
  playSound(player->client_fd, sound, CATEGORY_NEUTRAL, 0.5f, 0.4f / (randFloat() * 0.4f + 0.8f));
  int j = launch(player, type, yaw, pitch, 0.0f, 1.5f, 0);
  // No free slot: the client used the item already, give it back
  if (j < 0) {
    syncSlot(player, slot);
    return;
  }
  if (item == I_ender_pearl) sendCooldown(player->client_fd, "minecraft:ender_pearl", ENDER_PEARL_COOLDOWN);
  useOne(player, slot);
}

// Throws a splash potion (vanilla: 20 degrees up from the look, at 0.5
// blocks per tick); others see it in its color
static void throwSplashPotion (PlayerData *player, uint8_t slot, uint16_t item, float yaw, float pitch) {
  playSound(player->client_fd, SOUND_SPLASH_POTION_THROW, CATEGORY_PLAYERS, 0.5f, 0.4f / (randFloat() * 0.4f + 0.8f));
  int j = launch(player, TYPE_SPLASH_POTION, yaw, pitch, -20.0f, 0.5f, 0);
  if (j < 0) {
    syncSlot(player, slot);
    return;
  }
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    if (seesHere(k)) sendThrownItem(player_data[k].client_fd, PROJECTILE_ENTITY_ID - j, item);
  }
  useOne(player, slot);
}

uint8_t useThrowable (PlayerData *player, uint8_t hand, float yaw, float pitch) {
  uint8_t slot = hand ? 40 : player->hotbar;
  if (player->inventory_count[slot] == 0 || player->health == 0) return false;
  uint16_t item = player->inventory_items[slot];
  if (item == I_bow) {
    startDraw(player, hand);
    return true;
  }
  if (item == I_snowball || item == I_egg || item == I_ender_pearl) {
    throwItem(player, slot, item, yaw, pitch);
    return true;
  }
  if (item == VI_FIRE_RES_SPLASH) {
    throwSplashPotion(player, slot, item, yaw, pitch);
    return true;
  }
  return false;
}

void releaseBow (PlayerData *player) {
  int p = player - player_data;
  if (p < 0 || p >= MAX_PLAYERS || !draw_start[p]) return;
  uint8_t ticks = (uint8_t)(nowTicks() - draw_start[p]);
  uint8_t hand = (draw_offhand >> p) & 1;
  stopDraw(p);

  // The bow has to still be in the hand that drew it
  uint8_t slot = hand ? 40 : player->hotbar;
  if (player->inventory_items[slot] != I_bow || player->inventory_count[slot] == 0) return;
  if (player->health == 0) return;
  float power = bowPower(ticks);
  if (power < 0.1f) return;
  int arrow_slot = findArrow(player);
  if (arrow_slot < 0 && GAMEMODE != 1) return;

  uint8_t crit = power == 1.0f;
  // Arrows used up can be picked up again (vanilla: not in creative)
  uint8_t flags = (crit ? PROJECTILE_CRIT : 0) | (GAMEMODE != 1 ? PROJECTILE_PICKUP : 0);
  uint8_t spectral = arrow_slot >= 0 && player->inventory_items[arrow_slot] == I_spectral_arrow;
  int j = launch(player, spectral ? ENTITY_SPECTRAL_ARROW : ENTITY_ARROW, storedYaw(player), storedPitch(player), 0.0f, power * 3.0f, flags);
  if (j < 0) {
    // No free slot: show the arrows the client took back
    if (arrow_slot >= 0) syncSlot(player, arrow_slot);
    return;
  }
  // Critical arrows trail particles (arrow metadata 8, 0x01)
  if (crit) {
    // Its critical flag (entity data 8), for everyone there
    uint8_t entry[3] = { 8, 0, 0x01 };
    for (int k = 0; k < MAX_PLAYERS; k ++) {
      if (seesHere(k)) sc_setEntityDataBytes(player_data[k].client_fd, PROJECTILE_ENTITY_ID - j, entry, 1);
    }
  }
  if (arrow_slot >= 0) useOne(player, arrow_slot);
  playSound(player->client_fd, SOUND_ARROW_SHOOT, CATEGORY_PLAYERS, 1.0f, 1.0f / (randFloat() * 0.4f + 1.2f) + power * 0.5f);

  // With !toolbreak, bows break after 384 shots on average (vanilla
  // durability), like bumpToolDurability does for tools
  if (tools_break && fast_rand() < 11184810u) {
    player->inventory_items[slot] = 0;
    player->inventory_count[slot] = 0;
    sc_entityEvent(player->client_fd, player->client_fd, hand ? 48 : 47);
    syncSlot(player, slot);
  }
}

/* ------------------------------------------------------------ hitting */

// Vanilla hit box size by mob type: half the width, and the height
static void mobSize (uint8_t type, float *half_width, float *height) {
  float w = 0.3f, h = 1.8f;
  switch (type) {
    case MOB_CHICKEN: w = 0.2f; h = 0.7f; break;
    case MOB_COW: w = 0.45f; h = 1.4f; break;
    case MOB_PIG: w = 0.45f; h = 0.9f; break;
    case MOB_SHEEP: w = 0.45f; h = 1.3f; break;
    case MOB_ZOMBIE: case MOB_PIGLIN: h = 1.95f; break;
    case MOB_SKELETON: h = 1.99f; break;
    case MOB_ZOMBIFIED_PIGLIN: h = 1.95f; break;
    case MOB_WITHER_SKELETON: w = 0.35f; h = 2.4f; break;
    case MOB_ENDERMAN: h = 2.9f; break;
    case MOB_IRON_GOLEM: w = 0.7f; h = 2.7f; break;
    case 134: h = 1.95f; break; // villager (babies: half that)
    default: break;
  }
  *half_width = w;
  *height = h;
}

#define TARGET_MOB 1
#define TARGET_PLAYER 2
#define TARGET_CRYSTAL 3

// The first mob, player (not the shooter) or End crystal a projectile at
// (x, y, z) moving by (dx, dy, dz) hits up to fraction `reach` of the way,
// other than mob `skip_mob`: sets *t and *target (mob slot, player index
// or crystal entity ID), returns TARGET_* or 0 for nothing
static uint8_t findTarget (
  float x, float y, float z, float dx, float dy, float dz, float reach,
  PlayerData *shooter, int skip_mob, int *target, float *t
) {
  uint8_t kind = 0;
  float best = reach;

  for (int i = 0; i < MAX_MOBS; i ++) {
    MobData *m = &mob_data[i];
    if (m->type == 0 || (m->data & 31) == 0 || i == skip_mob) continue;
    if (mob_dimension[i] != current_dimension) continue;
    float mx, my, mz, w, h;
    getMobRenderPos(i, &mx, &my, &mz);
    // Nowhere near this step (projectiles move 3 blocks at most)
    if (fabsf(mx - x) > 6.0f || fabsf(mz - z) > 6.0f) continue;
    mobSize(m->type, &w, &h);
    w += HIT_MARGIN;
    float hit = projectileBoxHit(
      x, y, z, dx, dy, dz,
      mx - w, my - HIT_MARGIN, mz - w, mx + w, my + h + HIT_MARGIN, mz + w
    );
    if (hit < 0 || hit > best) continue;
    best = hit;
    *target = i;
    kind = TARGET_MOB;
  }

  float hit;
  PlayerData *victim = projectilePlayerHit(x, y, z, dx * best, dy * best, dz * best, shooter, &hit);
  if (victim != NULL && hit <= 1.0f) {
    best *= hit;
    *target = victim - player_data;
    kind = TARGET_PLAYER;
  }

  // End crystals sit on the spikes, 42 blocks from the middle at Y 77-107:
  // skip the lookup anywhere else
  float r2 = x * x + z * z;
  if (current_dimension == DIM_the_end && r2 > 30.0f * 30.0f && r2 < 54.0f * 54.0f && y > 68.0f && y < 116.0f) {
    int crystal;
    hit = endCrystalSegmentHit(x, y, z, dx * best, dy * best, dz * best, HIT_MARGIN, &crystal);
    if (hit >= 0) {
      best *= hit;
      *target = crystal;
      kind = TARGET_CRYSTAL;
    }
  }

  *t = best;
  return kind;
}

// Sends the player to x, y, z keeping their rotation and speed, like
// vanilla's ender pearl teleport (Synchronize Player Position with
// relative rotation and velocity: flags 0x08 | 0x10 | 0x20-0x100)
static void sendPearlTeleport (int client_fd, double x, double y, double z) {
  writeVarInt(client_fd, 61 + sizeVarInt(-1));
  writeByte(client_fd, 0x41);
  writeVarInt(client_fd, -1); // Teleport ID
  writeDouble(client_fd, x);
  writeDouble(client_fd, y);
  writeDouble(client_fd, z);
  writeDouble(client_fd, 0); // Velocity (relative: unchanged)
  writeDouble(client_fd, 0);
  writeDouble(client_fd, 0);
  writeFloat(client_fd, 0); // Yaw and pitch (relative: unchanged)
  writeFloat(client_fd, 0);
  writeUint32(client_fd, 0x08 | 0x10 | 0x20 | 0x40 | 0x80 | 0x100);
}

// The ender pearl in slot j hit something at its position: its thrower
// goes there and takes 5 damage
static void landPearl (int j) {
  Projectile *p = &projectiles[j];
  PlayerData *player = projectileOwner(p);
  float x = p->x, y = p->y, z = p->z;
  freeProjectile(j);
  // Vanilla: nothing happens if the thrower is gone or dead
  if (player == NULL || player->health == 0 || (player->flags & 0x20)) return;
  if (y < -64.0f) return;
  int pi = player - player_data;
  int dest_y = (int)floorf(y);
  if (dest_y < 0) dest_y = 0;
  if (dest_y > 255) dest_y = 255;
  // A teleport isn't a fall (vanilla resets the fall distance). Movement
  // packets the client sent before it got the teleport still come from
  // here: falls are reset until it arrives (pearlTeleportPending).
  player->grounded_y = (uint8_t)dest_y;
  pearl_y[pi] = (uint8_t)dest_y;
  pearl_wait[pi] = PEARL_WAIT_TICKS;
  sendPearlTeleport(player->client_fd, x, y, z);
  playSound(player->client_fd, SOUND_PLAYER_TELEPORT, CATEGORY_PLAYERS, 1.0f, 1.0f);
  hurtEntity(player->client_fd, -1, D_ender_pearl, ENDER_PEARL_DAMAGE);
}

// A snowball or egg burst (entity event 3: item particles) and is gone.
// An egg makes a chicken 1 time in 8 (vanilla: a baby, sometimes 4).
static void popThrown (int j) {
  Projectile *p = &projectiles[j];
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    if (!seesHere(k)) continue;
    sc_entityEvent(player_data[k].client_fd, PROJECTILE_ENTITY_ID - j, 3);
  }
  if (p->type == TYPE_EGG && (fast_rand() & 7) == 0 && p->y >= 1.0f && p->y < 255.0f) {
    short x = (short)floorf(p->x), z = (short)floorf(p->z);
    uint8_t y = (uint8_t)p->y;
    if (isMobPassable(getBlockAt(x, y, z))) spawnMob(MOB_CHICKEN, x, y, z, 4);
  }
  freeProjectile(j);
}

// A splash potion broke: players within 4 blocks get fire resistance, for
// less the farther they are (vanilla applySplash: 1 - distance / 4; the
// one it hit directly, `direct`, gets all of it)
static void splashPotion (int j, int direct) {
  Projectile *p = &projectiles[j];
  int bx = (int)floorf(p->x), by = (int)floorf(p->y), bz = (int)floorf(p->z);
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    PlayerData *player = &player_data[k];
    if (!seesDimension(k, p->dim)) continue;
    sc_levelEvent(player->client_fd, EVENT_SPLASH_POTION, bx, by, bz, FIRE_RES_COLOR);
    if (player->health == 0) continue;
    float dx = player->x + 0.5f - p->x, dy = player->y - p->y, dz = player->z + 0.5f - p->z;
    float d2 = dx * dx + dy * dy + dz * dz;
    if (k != direct && d2 >= 16.0f) continue;
    float scale = k == direct ? 1.0f : 1.0f - sqrtf(d2) / 4.0f;
    int ticks = (int)(scale * FIRE_RES_POTION_TICKS + 0.5f);
    if (ticks > 20) giveFireResistance(player, (uint16_t)ticks);
  }
  freeProjectile(j);
}

// The projectile in slot j is done (hit something): arrows are used up,
// snowballs and eggs burst, pearls land
static void finishProjectile (int j) {
  uint8_t type = projectiles[j].type;
  if (type == ENTITY_ARROW) {
    playArrowHit(j);
    freeProjectile(j);
  } else if (type == TYPE_ENDER_PEARL) landPearl(j);
  else if (type == TYPE_SPLASH_POTION) splashPotion(j, -1);
  else popThrown(j);
}

// Projectile j hit target `kind` (see findTarget). Returns true if the
// projectile is gone, false if it flies on (an enderman dodged).
static uint8_t hitTarget (int j, uint8_t kind, int target) {
  Projectile *p = &projectiles[j];
  PlayerData *shooter = projectileOwner(p);
  uint8_t type = p->type;
  uint8_t spectral = (p->flags & PROJECTILE_SPECTRAL) != 0;
  float dir_x = p->vx, dir_z = p->vz;

  // Arrow damage: ceil(speed * 2), crits add up to half of that plus 1
  uint8_t damage = 0;
  if (type == ENTITY_ARROW) {
    float speed = sqrtf(p->vx * p->vx + p->vy * p->vy + p->vz * p->vz);
    int d = (int)ceilf(speed * ARROW_DAMAGE);
    if (d < 0) d = 0;
    if (p->flags & PROJECTILE_CRIT) d += fast_rand() % (d / 2 + 2);
    damage = d > 255 ? 255 : d;
  }

  // A splash potion breaks on whatever it hits, hurting nothing
  if (type == TYPE_SPLASH_POTION) {
    splashPotion(j, kind == TARGET_PLAYER ? target : -1);
    return true;
  }

  if (kind == TARGET_CRYSTAL) {
    // Any projectile destroys an End crystal (vanilla)
    handleCrystalHit(target, shooter != NULL ? shooter->client_fd : -1);
    finishProjectile(j);
    return true;
  }

  int entity_id;
  uint8_t damage_type = type == ENTITY_ARROW ? D_arrow : D_thrown;
  if (kind == TARGET_PLAYER) {
    entity_id = player_data[target].client_fd;
    // Snowballs and eggs push, pearls don't hurt (they land below)
    if (type == TYPE_ENDER_PEARL) {
      finishProjectile(j);
      return true;
    }
  } else {
    entity_id = -2 - target;
    if (mob_data[target].type == MOB_ENDERMAN) {
      // Endermen never take projectile damage: they teleport away
      // (onMobHurt does most of the time). An arrow flies on past a
      // dodge, other projectiles are spent.
      uint8_t dodged = onMobHurt(target, NULL);
      if (dodged && type == ENTITY_ARROW) return false;
      finishProjectile(j);
      return true;
    }
    // Snowballs hit blazes for 3
    if (type == TYPE_SNOWBALL && mob_data[target].type == MOB_BLAZE) damage = 3;
  }

  // Arrows: the sound first, it plays at the arrow
  if (type == ENTITY_ARROW) playArrowHit(j);
  if (type == ENTITY_ARROW) freeProjectile(j);
  else if (type == TYPE_ENDER_PEARL) {
    // Still a hit (0 damage) on a mob, then the thrower lands
    hurtEntityShot(entity_id, shooter, damage_type, 0, dir_x, dir_z);
    landPearl(j);
    return true;
  } else popThrown(j);
  hurtEntityShot(entity_id, shooter, damage_type, damage, dir_x, dir_z);
  // A spectral arrow makes what it hit glow for 10 s (vanilla
  // SpectralArrow.doPostHurtEffects), if it's still alive
  if (spectral && (kind == TARGET_PLAYER ? player_data[target].client_fd != -1 && player_data[target].health != 0 :
      mob_data[target].type != 0 && (mob_data[target].data & 31) != 0)) startGlowing(entity_id);
  return true;
}

void stepPlayerProjectile (int j) {
  Projectile *p = &projectiles[j];
  uint8_t arrow = p->type == ENTITY_ARROW;
  // Nether terrain is slow to look up and has no water: skip it there
  uint8_t in_water = current_dimension == DIM_overworld &&
    isWater(getBlockAt((int)floorf(p->x), (int)floorf(p->y), (int)floorf(p->z)));

  if (arrow) {
    // Arrows lose 40% in water before moving (air drag comes after)
    if (in_water) { p->vx *= 0.6f; p->vy *= 0.6f; p->vz *= 0.6f; }
  } else {
    // Snowballs, eggs and pearls: gravity, then drag, then the move
    // (splash potions: 0.05, ThrownSplashPotion's gravity)
    p->vy -= p->type == TYPE_SPLASH_POTION ? 0.05f : 0.03f;
    float drag = in_water ? 0.8f : 0.99f;
    p->vx *= drag; p->vy *= drag; p->vz *= drag;
  }

  float ox = p->x, oy = p->y, oz = p->z;
  float nx = ox + p->vx, ny = oy + p->vy, nz = oz + p->vz;
  float block_t = projectileBlockHit(ox, oy, oz, nx, ny, nz);
  float reach = block_t >= 0 ? block_t : 1.0f;
  PlayerData *shooter = projectileOwner(p);

  // The dragon first (dragon.c works out the part and the damage; a perched
  // dragon swallows arrows). Arrows hurt it, snowballs and eggs do nothing,
  // pearls land on it.
  if (current_dimension == DIM_the_end) {
    float damage = 0.0f;
    if (arrow) {
      float speed = sqrtf(p->vx * p->vx + p->vy * p->vy + p->vz * p->vz);
      damage = ceilf(speed * ARROW_DAMAGE);
      if (p->flags & PROJECTILE_CRIT) damage += fast_rand() % ((int)damage / 2 + 2);
    }
    if (dragonProjectileHit(ox, oy, oz, p->vx * reach, p->vy * reach, p->vz * reach, damage, shooter)) {
      finishProjectile(j);
      return;
    }
  }

  // Mobs, players and crystals in the way, up to the block it hits. An
  // enderman that dodges is skipped and the rest checked again.
  int skip_mob = -1;
  for (int tries = 0; tries < 2; tries ++) {
    int target = 0;
    float t = 0;
    uint8_t kind = findTarget(ox, oy, oz, p->vx, p->vy, p->vz, reach, shooter, skip_mob, &target, &t);
    if (kind == 0) break;
    p->x = ox + p->vx * t; p->y = oy + p->vy * t; p->z = oz + p->vz * t;
    if (hitTarget(j, kind, target)) return;
    p->x = ox; p->y = oy; p->z = oz;
    skip_mob = target;
  }

  if (block_t >= 0) {
    p->x = ox + p->vx * block_t; p->y = oy + p->vy * block_t; p->z = oz + p->vz * block_t;
    if (arrow) {
      // Arrows stick in the block, like on the client. Players' arrows
      // stay a while to be picked up.
      p->flags |= PROJECTILE_STUCK;
      p->ticks = (p->flags & PROJECTILE_PICKUP) ? SECONDS_TO_TICKS(PLAYER_ARROW_STUCK_SECONDS) : SECONDS_TO_TICKS(ARROW_STUCK_SECONDS);
      playArrowHit(j);
    } else finishProjectile(j);
    return;
  }

  p->x = nx; p->y = ny; p->z = nz;
  // Out of the world: gone (a pearl does nothing)
  if (p->y < -64.0f || p->y > 400.0f) {
    freeProjectile(j);
    return;
  }
  if (arrow) {
    // Air drag, then gravity
    if (!in_water) { p->vx *= 0.99f; p->vy *= 0.99f; p->vz *= 0.99f; }
    p->vy -= 0.05f;
  }
}

/* --------------------------------------------------------------- tick */

// A player touching a stuck arrow of a player picks it up (vanilla grows
// their box by 1 block sideways and 0.5 up and down; positions are whole
// blocks here, so this is a little more generous, like drops.c)
static void tickArrowPickup () {
  for (int j = 0; j < MAX_PROJECTILES; j ++) {
    Projectile *a = &projectiles[j];
    if (a->type != ENTITY_ARROW || a->dim != current_dimension) continue;
    if ((a->flags & (PROJECTILE_STUCK | PROJECTILE_PICKUP)) != (PROJECTILE_STUCK | PROJECTILE_PICKUP)) continue;
    for (int k = 0; k < MAX_PLAYERS; k ++) {
      PlayerData *player = &player_data[k];
      if (!seesHere(k) || (player->flags & 0x20) || player->health == 0) continue;
      float dx = a->x - (player->x + 0.5f), dz = a->z - (player->z + 0.5f), dy = a->y - player->y;
      if (dx < -1.5f || dx > 1.5f || dz < -1.5f || dz > 1.5f || dy < -0.5f || dy > 2.3f) continue;
      if (givePlayerItem(player, (a->flags & PROJECTILE_SPECTRAL) ? I_spectral_arrow : I_arrow, 1) != 0) continue;
      for (int q = 0; q < MAX_PLAYERS; q ++) {
        int fd = player_data[q].client_fd;
        if (!seesHere(q)) continue;
        sc_pickupItem(fd, PROJECTILE_ENTITY_ID - j, player->client_fd, 1);
      }
      playSound(player->client_fd, SOUND_ITEM_PICKUP, CATEGORY_PLAYERS, 0.2f, (randFloat() - randFloat()) * 1.4f + 2.0f);
      freeProjectile(j);
      break;
    }
  }
}

void tickThrowables () {
  uint8_t now = nowTicks();

  for (int p = 0; p < MAX_PLAYERS; p ++) {
    PlayerData *player = &player_data[p];
    // Each loaded dimension's tick does its own players (the Overworld's
    // also those who are offline)
    if (player->client_fd == -1 ? current_dimension != DIM_overworld : player_dimension[p] != current_dimension) continue;
    uint8_t in_game = isInPlayState(player->client_fd) && player->health != 0;

    if (draw_start[p]) {
      uint8_t slot = ((draw_offhand >> p) & 1) ? 40 : player->hotbar;
      if (!isInPlayState(player->client_fd)) draw_start[p] = 0;
      else if (!in_game || player->inventory_items[slot] != I_bow) {
        // Died, switched slots or moved the bow: the draw is over (the
        // client sends no release then)
        stopDraw(p);
      } else if ((uint8_t)(now - draw_start[p]) > 100) {
        // Held for good: keep the time from wrapping around (power is
        // full after 20)
        uint8_t t = now - 100;
        draw_start[p] = t ? t : 1;
      }
    }

    if (pearl_wait[p]) {
      pearl_wait[p] --;
      if (!in_game) pearl_wait[p] = 0;
    }
  }

  tickArrowPickup();
}

void throwablesPlayerLeft (PlayerData *player) {
  int p = player - player_data;
  // Clients stop using items when they change dimension, without saying
  stopDraw(p);
  pearl_wait[p] = 0;
  // Their ender pearls in flight land nowhere (vanilla would follow them
  // through the portal)
  for (int j = 0; j < MAX_PROJECTILES; j ++) {
    Projectile *q = &projectiles[j];
    if (q->type == TYPE_ENDER_PEARL && (q->flags & PROJECTILE_PLAYER) && q->owner == p) freeProjectile(j);
  }
}

uint8_t pearlTeleportPending (PlayerData *player, int feet_y) {
  int p = player - player_data;
  if (p < 0 || p >= MAX_PLAYERS || !pearl_wait[p]) return false;
  // Arrived: falls count from here on
  if (abs(feet_y - (int)pearl_y[p]) <= 1) pearl_wait[p] = 0;
  return true;
}
