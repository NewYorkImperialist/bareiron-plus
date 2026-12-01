#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "globals.h"
#include "tools.h"
#include "varnum.h"
#include "registries.h"
#include "potions.h"
#include "packets.h"
#include "procedures.h"
#include "worldgen.h"
#include "dimension.h"
#include "mobs.h"
#include "drops.h"

/*
 * Dropped items. Clients simulate an item's flight themselves; the server
 * runs the same vanilla motion (ItemEntity.tick: gravity 0.04, drag 0.98,
 * ground friction 0.6) twice per 10 Hz tick to know where it lands, then
 * tells clients the resting spot so everyone agrees on where to pick it up.
 */

#define VANILLA_STEPS ((int)(20 / TICKS_PER_SECOND + 0.5f))

typedef struct {
  float x, y, z;
  float vx, vy, vz;
  uint16_t item;
  uint8_t count;    // 0: slot free
  uint8_t dim;
  uint16_t age;     // server ticks since dropped
  uint8_t resting;
  uint8_t serial;   // makes each drop's UUID unique
  uint8_t pickup;   // server ticks before anyone can pick it up
} Drop;

static Drop drops[MAX_DROPS];
static uint8_t drop_serial;

static int dropId (int j) { return DROP_ENTITY_ID - j; }

// Solid for a dropped item: anything a mob can't walk through. Below the
// world is solid too, except in the End, which has no floor.
static uint8_t isSolidAt (float x, float y, float z) {
  if (y < 0) return current_dimension != DIM_the_end;
  if (y >= 256) return false;
  return !isMobPassable(getBlockAt((int)floorf(x), (int)floorf(y), (int)floorf(z)));
}

static block_t dropBlockAt (float x, float y, float z) {
  if (y < 0 || y >= 256) return B_air;
  return getBlockAt((int)floorf(x), (int)floorf(y), (int)floorf(z));
}

static uint8_t isWaterId (block_t b) {
  return b >= B_water && b < B_water + 8;
}

// Netherite and ancient debris (vanilla "fire_resistant" items): they
// don't burn, and float up in lava
static uint8_t isFireResistant (uint16_t item) {
  return item == I_ancient_debris || item == I_netherite_block ||
    item == I_netherite_ingot || item == I_netherite_scrap ||
    (item >= I_netherite_sword && item <= I_netherite_hoe) ||
    (item >= I_netherite_helmet && item <= I_netherite_boots);
}

// The fluid an item is in (vanilla: deeper than 0.1 block, with a source or
// full block's surface at 8/9): 1 water, 2 lava a fire resistant item
// floats in, else 0
static uint8_t dropFluid (Drop *d) {
  float y = d->y + 0.1f;
  if (y - floorf(y) > 0.889f) return 0;
  block_t b = dropBlockAt(d->x, y, d->z);
  if (isWaterId(b)) return 1;
  if (isLavaId(b) && isFireResistant(d->item)) return 2;
  return 0;
}

// Touching lava, fire or a cactus destroys an item (vanilla: they hurt it,
// and an item has 5 health). Fire resistant ones only fear cacti.
static uint8_t dropBurns (Drop *d) {
  block_t b = dropBlockAt(d->x, d->y, d->z);
  if (b == B_cactus || dropBlockAt(d->x, d->y - 0.05f, d->z) == B_cactus) return true;
  if (isFireResistant(d->item)) return false;
  return isLavaId(b) || b == B_fire || b == B_soul_fire;
}

// Whether a drop is in a loaded chunk: close enough to a player in the
// game that vanilla would tick it. Elsewhere it waits, neither moving nor
// aging, like a vanilla item in an unloaded chunk.
static uint8_t isDropLoaded (Drop *d) {
  int cx = div_floor((int)floorf(d->x), 16), cz = div_floor((int)floorf(d->z), 16);
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    PlayerData *player = &player_data[i];
    if (!seesDimension(i, d->dim)) continue;
    if (abs(div_floor(player->x, 16) - cx) > DROP_SIMULATION_CHUNKS) continue;
    if (abs(div_floor(player->z, 16) - cz) > DROP_SIMULATION_CHUNKS) continue;
    return true;
  }
  return false;
}

static int16_t toVelocity (float v) {
  if (v > 3.9f) v = 3.9f;
  if (v < -3.9f) v = -3.9f;
  return (int16_t)lrintf(v * 8000.0f); // blocks per vanilla tick, in 1/8000ths
}

// Item stack metadata (index 8, type 7: slot): count, ID, no components
static void sendDropItem (int client_fd, int j) {
  Drop *d = &drops[j];
  int id = dropId(j);
  writeVarInt(client_fd, 1 + sizeVarInt(id) + 2 + sizeVarInt(d->count) + sizeItemWire(d->item) + 1);
  writeByte(client_fd, 0x5C);
  writeVarInt(client_fd, id);
  writeByte(client_fd, 8);
  writeByte(client_fd, 7);
  writeVarInt(client_fd, d->count);
  writeItemWire(client_fd, d->item);
  writeByte(client_fd, 0xFF);
}

static void spawnDropFor (int client_fd, int j) {
  Drop *d = &drops[j];
  uint8_t uuid[16] = { 'd', 'r', 'o', 'p', (uint8_t)j, d->serial };
  sc_spawnEntityMoving(
    client_fd, dropId(j), uuid, 69, d->x, d->y, d->z, 0, 0, 0,
    d->resting ? 0 : toVelocity(d->vx),
    d->resting ? 0 : toVelocity(d->vy),
    d->resting ? 0 : toVelocity(d->vz)
  );
  sendDropItem(client_fd, j);
}

static void removeDrop (int j) {
  if (drops[j].count == 0) return;
  drops[j].count = 0;
  // Those in its dimension (which may not be the one being worked on: the
  // oldest drop of all can make room for a new one)
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (seesDimension(i, drops[j].dim)) sc_removeEntity(player_data[i].client_fd, dropId(j));
  }
}

// A free slot, or else the oldest drop makes room
static int claimDropSlot () {
  int j = 0;
  for (int k = 0; k < MAX_DROPS; k ++) {
    if (drops[k].count == 0) { j = k; break; }
    if (drops[k].age > drops[j].age) j = k;
  }
  removeDrop(j);
  return j;
}

// Fills in drop j and shows it to everyone
static void launchDrop (int j, float x, float y, float z, float vx, float vy, float vz, uint16_t item, uint8_t count, uint8_t pickup) {
  Drop *d = &drops[j];
  d->x = x; d->y = y; d->z = z;
  d->vx = vx; d->vy = vy; d->vz = vz;
  d->item = item;
  d->count = count;
  d->dim = current_dimension;
  d->age = 0;
  d->resting = false;
  d->serial = ++drop_serial;
  d->pickup = pickup;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    int fd = player_data[i].client_fd;
    if (seesHere(i)) spawnDropFor(fd, j);
  }
}

// Player.drop: from eye height - 0.3. Thrown: 0.3 blocks/tick where they
// look, tilted up by 0.1, with a little random spread. Scattered (death
// loot): up to 0.5 blocks/tick sideways in a random direction, 0.2 up.
static void launchFromPlayer (int j, PlayerData *player, uint16_t item, uint8_t count, uint8_t scatter) {
  float vx, vy, vz;
  uint32_t r = fast_rand();
  if (scatter) {
    float f = (r & 0xFFFF) / 65536.0f * 0.5f;
    float g = (r >> 16) / 65536.0f * 2 * (float)M_PI;
    vx = -sinf(g) * f;
    vy = 0.2f;
    vz = cosf(g) * f;
  } else {
    float yaw = player->yaw * (float)M_PI / 127.0f;
    float pitch = player->pitch * ((float)M_PI / 2) / 127.0f;
    float spread_angle = (r & 0xFFFF) / 65536.0f * 2 * (float)M_PI;
    float spread = ((r >> 16) & 0xFF) / 256.0f * 0.02f;
    vx = -sinf(yaw) * cosf(pitch) * 0.3f + cosf(spread_angle) * spread;
    vy = -sinf(pitch) * 0.3f + 0.1f + (((r >> 24) & 0xFF) / 256.0f - (((r >> 8) & 0xFF) / 256.0f)) * 0.1f;
    vz = cosf(yaw) * cosf(pitch) * 0.3f + sinf(spread_angle) * spread;
  }
  launchDrop(j,
    player->x + 0.5f, player->y + 1.62f - 0.3f, player->z + 0.5f, vx, vy, vz,
    item, count, (uint8_t)(DROP_PICKUP_DELAY_S * TICKS_PER_SECOND)
  );
}

void dropItemFromPlayer (PlayerData *player, uint16_t item, uint8_t count) {
  if (item == 0 || count == 0) return;
  launchFromPlayer(claimDropSlot(), player, item, count, false);
}

uint8_t dropItemOnDeath (PlayerData *player, uint16_t item, uint8_t count, uint8_t scatter) {
  if (item == 0 || count == 0) return 0;
  for (int k = 0; k < MAX_DROPS; k ++) {
    if (drops[k].count != 0) continue;
    launchFromPlayer(k, player, item, count, scatter);
    return 0;
  }
  // Every slot is taken: stack onto drops of the same item close by
  // (vanilla merges item entities the same way, keeping the youngest age)
  float x = player->x + 0.5f, y = player->y + 1.0f, z = player->z + 0.5f;
  uint8_t max = getItemStackSize(item);
  for (int k = 0; k < MAX_DROPS && count > 0; k ++) {
    Drop *d = &drops[k];
    if (d->item != item || d->dim != current_dimension || d->count >= max) continue;
    if (fabsf(d->x - x) > 4.0f || fabsf(d->z - z) > 4.0f || fabsf(d->y - y) > 4.0f) continue;
    uint8_t n = max - d->count < count ? max - d->count : count;
    d->count += n;
    count -= n;
    d->age = 0;
    d->pickup = (uint8_t)(DROP_PICKUP_DELAY_S * TICKS_PER_SECOND);
    for (int i = 0; i < MAX_PLAYERS; i ++) {
      int fd = player_data[i].client_fd;
      if (seesHere(i)) sendDropItem(fd, k);
    }
  }
  return count;
}

void dropItemThrown (float x, float y, float z, float vx, float vy, float vz, uint16_t item, uint8_t count, uint8_t pickup_ticks) {
  if (item == 0 || count == 0) return;
  launchDrop(claimDropSlot(), x, y, z, vx, vy, vz, item, count, pickup_ticks);
}

int findDropNear (float x, float y, float z, uint16_t item, float range, float *ox, float *oy, float *oz, uint8_t *ready) {
  int best = -1;
  float best_d = 0;
  for (int k = 0; k < MAX_DROPS; k ++) {
    Drop *d = &drops[k];
    if (d->count == 0 || d->item != item || d->dim != current_dimension) continue;
    float dx = d->x - x, dz = d->z - z, dy = d->y - y;
    if (fabsf(dx) > range || fabsf(dz) > range || fabsf(dy) > 3.0f) continue;
    float dist = dx * dx + dz * dz;
    if (best < 0 || dist < best_d) { best = k; best_d = dist; }
  }
  if (best >= 0) {
    *ox = drops[best].x; *oy = drops[best].y; *oz = drops[best].z;
    *ready = drops[best].age >= drops[best].pickup;
  }
  return best;
}

void takeOneFromDrop (int j, int collector_id) {
  if (j < 0 || j >= MAX_DROPS || drops[j].count == 0) return;
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    int fd = player_data[k].client_fd;
    if (seesHere(k)) sc_pickupItem(fd, dropId(j), collector_id, 1);
  }
  if (-- drops[j].count == 0) {
    drops[j].count = 1; // so removeDrop tells clients
    removeDrop(j);
    return;
  }
  for (int k = 0; k < MAX_PLAYERS; k ++) {
    int fd = player_data[k].client_fd;
    if (seesHere(k)) sendDropItem(fd, j);
  }
}

// An item entity at cx, cy, cz with ItemEntity's random hop; spread: how
// far it may start from there (Block.popResource: a quarter block)
static uint8_t spawnDropAt (float cx, float cy, float cz, float spread, uint8_t pickup, uint16_t item, uint8_t count) {
  if (item == 0 || count == 0) return 0;

  // Stack onto a drop of the same item close by (vanilla merges item
  // entities), so mining a vein doesn't use up the slots
  uint8_t max = getItemStackSize(item);
  for (int k = 0; k < MAX_DROPS; k ++) {
    Drop *d = &drops[k];
    if (d->count == 0 || d->item != item || d->dim != current_dimension) continue;
    if (d->count + count > max) continue;
    if (fabsf(d->x - cx) > 1.5f || fabsf(d->z - cz) > 1.5f || fabsf(d->y - cy) > 1.5f) continue;
    d->count += count;
    d->age = 0;
    for (int i = 0; i < MAX_PLAYERS; i ++) {
      int fd = player_data[i].client_fd;
      if (seesHere(i)) sendDropItem(fd, k);
    }
    return 1;
  }

  // A free slot only: a mined item never pushes another drop out. With
  // none free, the caller puts it straight in the inventory instead.
  int j = -1;
  for (int k = 0; k < MAX_DROPS; k ++) if (drops[k].count == 0) { j = k; break; }
  if (j < 0) return 0;

  // Block.popResource: from the middle of the block, give or take a
  // quarter block, with a little random sideways motion and a hop
  uint32_t r = fast_rand();
  Drop *d = &drops[j];
  d->x = cx + ((r & 0xFF) / 256.0f - 0.5f) * spread;
  d->y = cy + (((r >> 8) & 0xFF) / 256.0f - 0.5f) * spread;
  d->z = cz + (((r >> 16) & 0xFF) / 256.0f - 0.5f) * spread;
  r = fast_rand();
  d->vx = ((r & 0xFF) / 256.0f) * 0.2f - 0.1f;
  d->vy = 0.2f;
  d->vz = (((r >> 8) & 0xFF) / 256.0f) * 0.2f - 0.1f;
  d->item = item;
  d->count = count;
  d->dim = current_dimension;
  d->age = 0;
  d->resting = false;
  d->serial = ++drop_serial;
  d->pickup = pickup;

  for (int i = 0; i < MAX_PLAYERS; i ++) {
    int fd = player_data[i].client_fd;
    if (seesHere(i)) spawnDropFor(fd, j);
  }
  return 1;
}

uint8_t dropItemFromBlock (short x, uint8_t y, short z, uint16_t item, uint8_t count) {
  return spawnDropAt(x + 0.5f, y + 0.25f, z + 0.5f, 0.5f, (uint8_t)(DROP_MINED_PICKUP_DELAY_TICKS), item, count);
}

uint8_t dropItemAt (float x, float y, float z, uint16_t item, uint8_t count) {
  return spawnDropAt(x, y, z, 0.0f, 0, item, count);
}

// Whether an item floats at the top of the fluid it's in: water (or lava
// for netherite) in its block, none above
static uint8_t isAtSurface (Drop *d) {
  block_t b = dropBlockAt(d->x, d->y + 0.1f, d->z);
  uint8_t lava = isFireResistant(d->item) && isLavaId(b);
  if (!isWaterId(b) && !lava) return false;
  if (d->y + 0.1f - floorf(d->y + 0.1f) < 0.6f) return false;
  block_t above = dropBlockAt(d->x, d->y + 1.1f, d->z);
  return !isWaterId(above) && !(lava && isLavaId(above));
}

// Whether a drop that lies still still has its support: the ground under
// it, or the fluid it floats on
static uint8_t stillSupported (Drop *d) {
  if (isAtSurface(d)) return true;
  if (dropFluid(d)) return false;
  return isSolidAt(d->x, d->y - 0.05f, d->z);
}

// One vanilla tick of motion; returns true once it lies still on the ground
static uint8_t stepDrop (Drop *d) {
  // In water (or lava, for netherite) an item drifts up instead of falling
  // (vanilla setUnderwaterMovement, setUnderLavaMovement)
  uint8_t fluid = dropFluid(d);
  if (fluid) {
    float drag = fluid == 1 ? 0.99f : 0.95f;
    d->vx *= drag;
    d->vz *= drag;
    if (d->vy < 0.06f) d->vy += 5.0E-4f;
  } else d->vy -= 0.04f;

  // Vertical first, then each horizontal axis, stopping at solid blocks
  float ny = d->y + d->vy;
  uint8_t on_ground = false;
  if (d->vy < 0 && isSolidAt(d->x, ny, d->z)) {
    ny = floorf(ny) + 1.0f;
    d->vy = 0;
    on_ground = true;
  } else if (d->vy > 0 && isSolidAt(d->x, ny + 0.25f, d->z)) {
    ny = d->y;
    d->vy = 0;
  }
  d->y = ny;
  float nx = d->x + d->vx;
  if (isSolidAt(nx, d->y + 0.01f, d->z)) d->vx = 0;
  else d->x = nx;
  float nz = d->z + d->vz;
  if (isSolidAt(d->x, d->y + 0.01f, nz)) d->vz = 0;
  else d->z = nz;

  float friction = on_ground ? 0.6f * 0.98f : 0.98f;
  d->vx *= friction;
  d->vz *= friction;
  d->vy *= 0.98f;
  if (on_ground) d->vy *= -0.5f;

  uint8_t still = fabsf(d->vx) < 0.003f && fabsf(d->vz) < 0.003f;
  // Bobbing at the top of water or lava: clients keep it bobbing there
  // on their own, so it counts as lying still
  if (still && isAtSurface(d)) {
    d->y = floorf(d->y + 0.1f) + 0.8f;
    d->vy = 0;
    return true;
  }
  return on_ground && !fluid && still && fabsf(d->vy) < 0.02f;
}

// Gives the drop to a player standing on it, if anyone is
static void tryPickup (int j) {
  Drop *d = &drops[j];
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    PlayerData *player = &player_data[i];
    if (!seesHere(i)) continue;
    if (player->flags & 0x20) continue; // still loading in
    if (player->health == 0) continue;
    // Vanilla grows the player's box by 1 block sideways and 0.5 up/down;
    // positions here are whole blocks, so this is a little more generous
    float dx = d->x - (player->x + 0.5f), dz = d->z - (player->z + 0.5f);
    float dy = d->y - player->y;
    if (dx < -1.5f || dx > 1.5f || dz < -1.5f || dz > 1.5f) continue;
    if (dy < -1.0f || dy > 2.3f) continue;

    uint8_t left = givePlayerItem(player, d->item, d->count);
    uint8_t taken = d->count - left;
    if (taken == 0) continue;
    for (int k = 0; k < MAX_PLAYERS; k ++) {
      int fd = player_data[k].client_fd;
      if (seesHere(k)) sc_pickupItem(fd, dropId(j), player->client_fd, taken);
    }
    if (left == 0) {
      removeDrop(j);
      return;
    }
    d->count = left;
    for (int k = 0; k < MAX_PLAYERS; k ++) {
      int fd = player_data[k].client_fd;
      if (seesHere(k)) sendDropItem(fd, j);
    }
  }
}

void tickDrops () {
  for (int j = 0; j < MAX_DROPS; j ++) {
    Drop *d = &drops[j];
    if (d->count == 0 || d->dim != current_dimension) continue;
    // In an unloaded chunk nothing happens to it, not even aging
    if (!isDropLoaded(d)) continue;

    if (++d->age > DROP_DESPAWN_S * TICKS_PER_SECOND) {
      removeDrop(j);
      continue;
    }

    // Lying still: only check (once a second) that the ground is still
    // there, and that no lava or fire has reached it
    if (d->resting) {
      if (d->age % (int)TICKS_PER_SECOND == 0) {
        if (dropBurns(d)) {
          removeDrop(j);
          continue;
        }
        if (!stillSupported(d)) d->resting = false;
      }
    } else {
      for (int s = 0; s < VANILLA_STEPS && !d->resting; s ++) {
        if (stepDrop(d)) d->resting = true;
      }
      // Burnt, or fallen out of the world (vanilla: 64 below its bottom)
      if (d->y < -64.0f || dropBurns(d)) {
        removeDrop(j);
        continue;
      }
      // Landed: make sure every client shows it where the server has it
      if (d->resting) {
        for (int i = 0; i < MAX_PLAYERS; i ++) {
          int fd = player_data[i].client_fd;
          if (seesHere(i)) sc_teleportEntity(fd, dropId(j), d->x, d->y, d->z, 0, 0);
        }
      }
    }

    if (d->age >= d->pickup) tryPickup(j);
  }
}

void sendDropsTo (int client_fd) {
  for (int j = 0; j < MAX_DROPS; j ++) {
    if (drops[j].count && drops[j].dim == current_dimension) spawnDropFor(client_fd, j);
  }
}
