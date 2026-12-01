#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "globals.h"
#include "tools.h"
#include "varnum.h"
#include "registries.h"
#include "worldgen.h"
#include "worldgen_end.h"
#include "procedures.h"
#include "packets.h"
#include "dimension.h"
#include "endfight.h"
#include "dragon.h"
#include "vanilla.h"
#include "explosion.h"
#include "serialize.h"

/*
 * The Ender Dragon. There's one, in the End, and the server simulates it the
 * way vanilla's EnderDragon does, at vanilla speed (VANILLA_STEPS steps of
 * 50 ms per server tick): each phase picks a point to fly to, and the dragon
 * steers toward it with vanilla's turning, acceleration and drag (flyStep).
 * Clients only get its position, yaw and velocity; they work out the neck,
 * tail and wings, the flapping, the growl, the breath particles of a
 * landing or flaming dragon and the beam from a healing crystal themselves,
 * from the phase in its entity data. The phases (vanilla's IDs):
 *  - holding pattern: around the outer ring of vanilla's path nodes, 60
 *    blocks out at Y 73+, now and then off to strafe a player or
 *    to land (more often the fewer crystals are left);
 *  - strafe: flies at a player and spits a dragon fireball when lined up
 *    (it bursts into a cloud of dragon's breath that grows for 30 s);
 *  - landing approach and landing onto the exit portal's centre pillar,
 *    then perched: scanning (turns to the nearest player), roaring, then
 *    flaming (a cloud of breath in front of its head) for 10 s, up to 4
 *    times, then it takes off. 50 damage while perched (counted across
 *    perches, like vanilla) makes it take off early;
 *  - charge: straight at a player at speed;
 *  - dying: killed in flight, it first flies to the exit portal (with 1
 *    health left, like vanilla's DragonDeathPhase), then it rises for 10 s
 *    while clients play the light show, then it's removed and the exit
 *    portal opens.
 * Its head and neck hurt players they touch, its wings fling them away
 * (damage scaled by difficulty in hurtEntity). The nearest end crystal
 * within reach heals it. Everyone in the End sees its boss bar.
 *
 * Simplified: no path graph (it flies straight between targets), it doesn't
 * break blocks and climbs over terrain instead of flying through it. The
 * crystals, the exit portal, the egg and the credits are src/endfight.c's;
 * the dragon changes no blocks itself.
 */


#ifdef ESP_PLATFORM
  #define DRAGON_PATH "/littlefs/" DRAGON_FILE
#else
  #define DRAGON_PATH DRAGON_FILE
#endif

// Vanilla ticks (50 ms) simulated per server tick
#define VANILLA_STEPS ((int)(TIME_BETWEEN_TICKS / 50000) > 0 ? (int)(TIME_BETWEEN_TICKS / 50000) : 1)

#define DRAGON_HEALTH 200.0f
// Contact damage on normal difficulty, scaled for the others by hurtEntity
// (easy: 6 and 3.5). Vanilla: head and neck 10, wings 5.
#define DRAGON_HEAD_DAMAGE 10
#define DRAGON_WING_DAMAGE 5
// Damage per second inside a cloud: vanilla's instant damage at the half
// strength clouds give it, I for the breath (3), II for a fireball's (6)
#define DRAGON_BREATH_DAMAGE 3
#define DRAGON_FIREBALL_DAMAGE 6
// The holding pattern's ring of path nodes (vanilla: 12 nodes, 60 blocks
// from the middle, at least at Y 73)
#define RING_RADIUS 60.0f
#define RING_MIN_Y 73

// Vanilla's phase IDs (EnderDragonPhase), sent as entity data 16
#define PHASE_HOLDING 0
#define PHASE_STRAFE 1
#define PHASE_APPROACH 2
#define PHASE_LANDING 3
#define PHASE_TAKEOFF 4
#define PHASE_FLAMING 5
#define PHASE_SCANNING 6
#define PHASE_ROARING 7
#define PHASE_CHARGING 8
#define PHASE_DYING 9

#define FLAG_CLOCKWISE 0x01
#define FLAG_INITIALIZED 0x02 // position and health have been set up

// sound_event and particle_type registry IDs (registries.json)
#define SOUND_DRAGON_AMBIENT 501
#define SOUND_CATEGORY_HOSTILE 5
#define PARTICLE_DRAGON_BREATH 7
// level_event IDs
#define EVENT_DRAGON_SHOOT 1017
#define EVENT_DRAGON_DEATH 1028
#define EVENT_FIREBALL_BURST 2006

#define DEG 0.017453292f

// Chat with a string literal
#define CHAT(client_fd, text) sc_systemChat(client_fd, text, sizeof(text) - 1)

static struct {
  float x, y, z;       // Position (bottom centre, like the client's)
  float vx, vy, vz;    // Velocity, blocks per vanilla tick
  float yaw;           // Degrees; it flies toward (sin, -cos), the opposite of mobs
  float yaw_speed;     // Vanilla's yRotA
  float tx, ty, tz;    // Where it's flying
  float health;
  float sit_damage;    // Damage taken while perched (vanilla's int sittingDamageReceived)
  float sent_health;   // On the boss bars
  uint16_t phase_ticks;// Vanilla ticks in this phase
  uint16_t bar_mask;   // player_data slots that have the boss bar
  uint8_t phase;
  uint8_t active;      // Spawned in the loaded End
  uint8_t killed;      // Saved in DRAGON_FILE
  uint8_t loaded;      // DRAGON_FILE has been read
  uint8_t flags;
  int8_t target;       // player_data slot it strafes, or -1
  uint8_t charge;      // Strafe: ticks lined up; charge: ticks since it got there
  uint8_t hurt_ticks;  // Vanilla's hurtTime: no contact damage while hurt
  uint8_t heal_timer;
  uint8_t crystals;    // Crystals left (decides how often it lands)
  uint8_t perch_y;     // Feet when perched: above the portal's centre pillar
  uint8_t saved_health;
  int16_t heal_x, heal_z; // The crystal healing it (heal_y 0: none)
  uint8_t heal_y;
  uint8_t death_ticks;
  uint8_t flames;      // Breaths this perch (vanilla: 4, then it takes off)
} dragon;

// Clouds of dragon's breath, from the breath and from fireballs
typedef struct {
  float x, y, z, radius, grow; // grow: radius added per vanilla tick
  uint16_t ticks;              // Vanilla ticks left (0: no cloud)
  uint8_t wait;                // Vanilla ticks before it starts to hurt
  uint8_t damage;
} DragonCloud;
static DragonCloud clouds[2];

static struct {
  float x, y, z, vx, vy, vz;
  uint8_t ticks;  // Vanilla ticks it has flown (0: none)
  uint8_t fresh;  // Shot this tick: clients start moving it from the next
} fireball;

// Per player_data slot: vanilla ticks until the dragon can hurt them again
static uint8_t contact_cooldown[MAX_PLAYERS];

static const uint8_t dragon_uuid[16] = {
  0xE0, 0xD7, 0x4D, 0x2A, 0x91, 0x3C, 0x4F, 0x5B, 0x8E, 0x60, 0x1D, 0x7A, 0xC4, 0x22, 0x9F, 0x00
};
// The title {"translate":"entity.minecraft.ender_dragon"} as network NBT
static const uint8_t boss_title[] = {
  0x0A, 0x08, 0x00, 0x09, 't', 'r', 'a', 'n', 's', 'l', 'a', 't', 'e',
  0x00, 0x1D, 'e', 'n', 't', 'i', 't', 'y', '.', 'm', 'i', 'n', 'e', 'c', 'r', 'a', 'f', 't', '.',
  'e', 'n', 'd', 'e', 'r', '_', 'd', 'r', 'a', 'g', 'o', 'n', 0x00
};

static float clampf (float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

static float wrapDegrees (float a) {
  a = fmodf(a, 360.0f);
  if (a >= 180.0f) a -= 360.0f;
  if (a < -180.0f) a += 360.0f;
  return a;
}

static float randomFloat () {
  return (fast_rand() & 0xFFFF) / 65536.0f;
}

static uint8_t isSitting (uint8_t phase) {
  return phase >= PHASE_FLAMING && phase <= PHASE_ROARING;
}

// Players the dragon goes after and can hurt: in the End, in the game,
// loaded, alive
static uint8_t isTargetable (PlayerData *player) {
  return player_dimension[player - player_data] == DIM_the_end &&
    isInPlayState(player->client_fd) && !(player->flags & 0x20) && player->health != 0;
}

// The targetable player nearest to x, y, z within max_distance (and
// max_dy blocks up or down), as a player_data slot, or -1
static int nearestPlayer (float x, float y, float z, float max_distance, float max_dy) {
  int best = -1;
  float best_d = max_distance * max_distance;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    PlayerData *player = &player_data[i];
    if (!isTargetable(player)) continue;
    float dx = player->x + 0.5f - x, dy = player->y - y, dz = player->z + 0.5f - z;
    if (fabsf(dy) > max_dy) continue;
    float d = dx * dx + dy * dy + dz * dz;
    if (d < best_d) { best_d = d; best = i; }
  }
  return best;
}

// Solid End terrain (pillars and the island; players' blocks don't count)
static uint8_t isSolid (float x, float y, float z) {
  if (y < 0 || y > 255) return false;
  block_t block = getTerrainBlock((int)floorf(x), (int)floorf(y), (int)floorf(z));
  return block != B_air && block != B_fire;
}

// Whether no terrain is in the way between two points
static uint8_t clearPath (float x0, float y0, float z0, float x1, float y1, float z1) {
  float dx = x1 - x0, dy = y1 - y0, dz = z1 - z0;
  int steps = (int)sqrtf(dx * dx + dy * dy + dz * dz) + 1;
  for (int i = 1; i < steps; i ++) {
    float t = (float)i / steps;
    if (isSolid(x0 + dx * t, y0 + dy * t, z0 + dz * t)) return false;
  }
  return true;
}

/* ------------------------------------------------------------ packets */

#define BOSS_ADD 0
#define BOSS_REMOVE 1
#define BOSS_PROGRESS 2

// S->C Boss Event: add (pink, unnotched, boss music and world fog like
// vanilla's dragon bar), remove, or update the health
static void sendBossEvent (int client_fd, uint8_t action) {
  int size = 1 + 16 + 1;
  if (action == BOSS_ADD) size += sizeof(boss_title) + 4 + 3;
  else if (action == BOSS_PROGRESS) size += 4;
  writeVarInt(client_fd, size);
  writeByte(client_fd, 0x09);
  // The bar's UUID: the dragon's, with a different last byte
  send_all(client_fd, dragon_uuid, 15);
  writeByte(client_fd, 0xB0);
  writeByte(client_fd, action);
  if (action == BOSS_REMOVE) return;
  if (action == BOSS_ADD) send_all(client_fd, boss_title, sizeof(boss_title));
  writeFloat(client_fd, clampf(dragon.health / DRAGON_HEALTH, 0.0f, 1.0f));
  if (action == BOSS_ADD) {
    writeByte(client_fd, 0); // Color: pink
    writeByte(client_fd, 0); // Overlay: progress (no notches)
    writeByte(client_fd, 0x02 | 0x04); // Play boss music, create world fog
  }
}

// S->C Set Entity Metadata: health (9, float) and phase (16, VarInt)
static void sendDragonData (int client_fd) {
  writeVarInt(client_fd, 1 + sizeVarInt(DRAGON_ENTITY_ID) + 6 + 3 + 1);
  writeByte(client_fd, 0x5C);
  writeVarInt(client_fd, DRAGON_ENTITY_ID);
  writeByte(client_fd, 9);
  writeByte(client_fd, 3);
  writeFloat(client_fd, dragon.health);
  writeByte(client_fd, 16);
  writeByte(client_fd, 1);
  writeByte(client_fd, dragon.phase);
  writeByte(client_fd, 0xFF);
}

// S->C World Event, heard everywhere if global (the death roar)
static void sendLevelEvent (int client_fd, int event, float x, float y, float z, int data, uint8_t global) {
  int bx = (int)floorf(x), by = (int)floorf(y), bz = (int)floorf(z);
  writeVarInt(client_fd, 18);
  writeByte(client_fd, 0x28);
  writeUint32(client_fd, event);
  writeUint64(client_fd, (((uint64_t)bx & 0x3FFFFFF) << 38) | (((uint64_t)bz & 0x3FFFFFF) << 12) | ((uint64_t)by & 0xFFF));
  writeUint32(client_fd, data);
  writeByte(client_fd, global);
}

// S->C Set Entity Metadata for a cloud: radius (8, float), waiting (9,
// boolean) and, when it's new, its particle (10): dragon's breath
static void sendCloudData (int client_fd, int i, uint8_t with_particle) {
  int id = DRAGON_CLOUD_ENTITY_ID - i;
  writeVarInt(client_fd, 1 + sizeVarInt(id) + 6 + 3 + (with_particle ? 3 : 0) + 1);
  writeByte(client_fd, 0x5C);
  writeVarInt(client_fd, id);
  writeByte(client_fd, 8);
  writeByte(client_fd, 3);
  writeFloat(client_fd, clouds[i].radius);
  writeByte(client_fd, 9);
  writeByte(client_fd, 8);
  writeByte(client_fd, clouds[i].wait > 0);
  if (with_particle) {
    writeByte(client_fd, 10);
    writeByte(client_fd, 17);
    writeByte(client_fd, PARTICLE_DRAGON_BREATH);
  }
  writeByte(client_fd, 0xFF);
}

static void sendCloud (int client_fd, int i) {
  uint8_t uuid[16];
  memcpy(uuid, dragon_uuid, 16);
  uuid[15] = 0xC0 + i;
  sc_spawnEntity(client_fd, DRAGON_CLOUD_ENTITY_ID - i, uuid, 3, clouds[i].x, clouds[i].y, clouds[i].z, 0, 0);
  sendCloudData(client_fd, i, true);
}

static int16_t velocityShort (float v) {
  return (int16_t)(clampf(v, -3.9f, 3.9f) * 8000.0f);
}

static uint8_t byteAngle (float degrees) {
  return (uint8_t)(int)floorf(degrees * 256.0f / 360.0f);
}

// The dragon, its entity data and its boss bar, for a player in the End
static void sendDragonTo (int client_fd, int slot) {
  sc_spawnEntity(client_fd, DRAGON_ENTITY_ID, (uint8_t *)dragon_uuid, 41, dragon.x, dragon.y, dragon.z, byteAngle(dragon.yaw), 0);
  sendDragonData(client_fd);
  sc_setEntityVelocity(client_fd, DRAGON_ENTITY_ID, velocityShort(dragon.vx), velocityShort(dragon.vy), velocityShort(dragon.vz));
  sendBossEvent(client_fd, BOSS_ADD);
  dragon.bar_mask |= 1 << slot;
}

// Calls fn for every player in the play state in the End
#define FOR_PLAYERS_IN_PLAY(i) for (int i = 0; i < MAX_PLAYERS; i ++) if (seesDimension(i, DIM_the_end))

static void broadcastDragonData () {
  FOR_PLAYERS_IN_PLAY(i) sendDragonData(player_data[i].client_fd);
}

// Global events (the death sound) go to everyone, in every dimension, like
// vanilla's globalLevelEvent
static void broadcastLevelEvent (int event, float x, float y, float z, int data, uint8_t global) {
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (global ? !isInPlayState(player_data[i].client_fd) : !seesDimension(i, DIM_the_end)) continue;
    sendLevelEvent(player_data[i].client_fd, event, x, y, z, data, global);
  }
}

// Boss bars only go to those who were sent one: an update for a bar a
// client doesn't have would crash it
static void broadcastBossProgress () {
  FOR_PLAYERS_IN_PLAY(i) {
    if (dragon.bar_mask & (1 << i)) sendBossEvent(player_data[i].client_fd, BOSS_PROGRESS);
  }
  dragon.sent_health = dragon.health;
}

/* ------------------------------------------------------------ saving */

static void saveDragonState () {
  dragon.saved_health = (uint8_t)ceilf(clampf(dragon.health, 0.0f, DRAGON_HEALTH));
  #ifdef SYNC_WORLD_TO_DISK
  FILE *file = openSaveFile(DRAGON_PATH, "wb");
  if (!file) return;
  uint8_t data[2] = { dragon.killed, dragon.saved_health };
  fwrite(data, 1, sizeof(data), file);
  fclose(file);
  #endif
}

static void loadDragonState () {
  if (dragon.loaded) return;
  dragon.loaded = true;
  dragon.health = DRAGON_HEALTH;
  dragon.target = -1;
  #ifdef SYNC_WORLD_TO_DISK
  FILE *file = openSaveFile(DRAGON_PATH, "rb");
  if (!file) return;
  uint8_t data[2] = { 0, 0 };
  size_t got = fread(data, 1, sizeof(data), file);
  fclose(file);
  if (got >= 1) dragon.killed = data[0] == 1;
  if (got >= 2 && data[1] > 0 && data[1] <= DRAGON_HEALTH) dragon.health = data[1];
  #endif
  dragon.saved_health = (uint8_t)dragon.health;
}

// Saves the health every 20 points, so a restart mid-fight doesn't heal it
static void maybeSaveHealth () {
  if ((int)(dragon.health + 0.999f) / 20 != dragon.saved_health / 20) saveDragonState();
}

/* ------------------------------------------------------------ the parts */

// Width and height of each part: head, neck, body, 3 tail pieces, 2 wings
static const uint8_t part_size[DRAGON_PART_COUNT][2] = {
  { 1, 1 }, { 3, 3 }, { 5, 3 }, { 2, 2 }, { 2, 2 }, { 2, 2 }, { 4, 2 }, { 4, 2 }
};

// Bottom centre of part `part` (0 head ... 7 second wing), placed like
// vanilla's EnderDragon.aiStep does, with the vertical speed standing in
// for its flight history
static void partPosition (int part, float *px, float *py, float *pz) {
  float yaw = dragon.yaw * DEG;
  float s = sinf(yaw), c = cosf(yaw);
  uint8_t sitting = isSitting(dragon.phase);
  // Climbing tilts the body up (vanilla: 10 degrees per block over 5 ticks)
  float pitch = sitting ? 0.0f : clampf(dragon.vy * 50.0f, -40.0f, 40.0f) * DEG;
  float cp = cosf(pitch), sp = sinf(pitch);
  float dx, dy, dz;
  if (part <= 1) {
    // Head and neck, ahead, swung a little by the turning
    float r = part == 0 ? 6.5f : 5.5f;
    float hy = yaw - dragon.yaw_speed * 0.01f;
    dx = sinf(hy) * r * cp;
    dy = (sitting ? -1.0f : -5.0f * dragon.vy) + sp * r;
    dz = -cosf(hy) * r * cp;
  } else if (part == 2) {
    dx = s * 0.5f; dy = 0.0f; dz = -c * 0.5f;
  } else if (part <= 5) {
    // The tail, behind
    float r = 1.5f + (part - 2) * 2.0f;
    dx = -s * r * cp; dy = 1.5f - r * sp; dz = c * r * cp;
  } else {
    float side = part == 6 ? 4.5f : -4.5f;
    dx = c * side; dy = 2.0f; dz = s * side;
  }
  *px = dragon.x + dx;
  *py = dragon.y + dy;
  *pz = dragon.z + dz;
}

// The part whose box (grown by `margin`) holds x, y, z, or -1. The head
// is checked first.
static int partAt (float x, float y, float z, float margin) {
  for (int part = 0; part < DRAGON_PART_COUNT; part ++) {
    float px, py, pz;
    partPosition(part, &px, &py, &pz);
    float half = part_size[part][0] / 2.0f + margin;
    if (fabsf(x - px) > half || fabsf(z - pz) > half) continue;
    if (y < py - margin || y > py + part_size[part][1] + margin) continue;
    return part;
  }
  return -1;
}

// Whether a player's box touches part `part` grown by grow_xz sideways and
// by grow_y up and down, then moved down by drop
static uint8_t playerTouchesPart (PlayerData *player, int part, float grow_xz, float grow_y, float drop) {
  float px, py, pz;
  partPosition(part, &px, &py, &pz);
  float half = part_size[part][0] / 2.0f + grow_xz + 0.3f;
  if (fabsf(player->x + 0.5f - px) > half || fabsf(player->z + 0.5f - pz) > half) return false;
  float bottom = py - grow_y - drop, top = py + part_size[part][1] + grow_y - drop;
  return player->y + 1.8f > bottom && player->y < top;
}

/* ------------------------------------------------------------ phases */

static void setNodeTarget (int node) {
  float angle = node * (3.14159265f / 6.0f);
  float x = floorf(RING_RADIUS * cosf(angle)), z = floorf(RING_RADIUS * sinf(angle));
  int y = getEndSurfaceY((int)x, (int)z) + 5;
  if (y < RING_MIN_Y) y = RING_MIN_Y;
  dragon.tx = x;
  dragon.tz = z;
  // Vanilla flies to a random height up to 20 blocks above the node
  dragon.ty = y + randomFloat() * 20.0f;
}

static void beginPhase (uint8_t phase, int slot) {
  dragon.phase = phase;
  dragon.phase_ticks = 0;
  dragon.charge = 0;
  dragon.target = slot;
  if (phase == PHASE_APPROACH) {
    // Come in from the side away from the player nearest to the portal,
    // facing them, from above the pillars' ring
    int p = nearestPlayer(0.5f, dragon.perch_y, 0.5f, 256.0f, 256.0f);
    float dx = 1.0f, dz = 0.0f;
    if (p >= 0) {
      float px = player_data[p].x + 0.5f, pz = player_data[p].z + 0.5f;
      float len = sqrtf(px * px + pz * pz);
      if (len > 1.0f) { dx = -px / len; dz = -pz / len; }
    }
    dragon.tx = dx * 30.0f;
    dragon.ty = dragon.perch_y + 20.0f;
    dragon.tz = dz * 30.0f;
  } else if (phase == PHASE_LANDING) {
    dragon.tx = 0.5f; dragon.ty = dragon.perch_y; dragon.tz = 0.5f;
  } else if (phase == PHASE_TAKEOFF) {
    // Up and away the way it faces
    dragon.tx = 0.5f + sinf(dragon.yaw * DEG) * 25.0f;
    dragon.ty = dragon.perch_y + 30.0f;
    dragon.tz = 0.5f - cosf(dragon.yaw * DEG) * 25.0f;
  } else if (phase == PHASE_CHARGING && slot >= 0) {
    // At where the player is now
    dragon.tx = player_data[slot].x + 0.5f;
    dragon.ty = player_data[slot].y;
    dragon.tz = player_data[slot].z + 0.5f;
  }
  if (dragon.active) broadcastDragonData();
}

// Settles on the exit portal's centre pillar
static void perch () {
  dragon.x = 0.5f; dragon.y = dragon.perch_y; dragon.z = 0.5f;
  dragon.vx = dragon.vy = dragon.vz = 0.0f;
  dragon.yaw_speed = 0.0f;
  // Vanilla's resetFlameCount. The damage it took while perched before
  // carries over (sittingDamageReceived is only reset when it takes off
  // because of it).
  dragon.flames = 0;
  beginPhase(PHASE_SCANNING, -1);
}

// The ring node nearest to the dragon
static int closestNode () {
  float angle = atan2f(dragon.z, dragon.x);
  int node = (int)floorf(angle / (3.14159265f / 6.0f) + 0.5f);
  return ((node % 12) + 12) % 12;
}

// The holding pattern reached its node (or just began): vanilla's
// DragonHoldingPatternPhase.findNewTarget
static void holdingPatternNext (uint8_t arrived) {
  if (arrived) {
    if (fast_rand() % (dragon.crystals + 3) == 0) {
      beginPhase(PHASE_APPROACH, -1);
      return;
    }
    // The player nearest to the portal, more likely the closer they are
    int p = nearestPlayer(0.5f, dragon.perch_y, 0.5f, 256.0f, 256.0f);
    if (p >= 0) {
      float dx = player_data[p].x + 0.5f, dy = player_data[p].y - dragon.perch_y, dz = player_data[p].z + 0.5f;
      uint32_t odds = (uint32_t)((dx * dx + dy * dy + dz * dz) / 512.0f + 2.0f);
      if (fast_rand() % odds == 0 || fast_rand() % (dragon.crystals + 2) == 0) {
        // Vanilla's strafePlayer (it only charges from its perch)
        beginPhase(PHASE_STRAFE, p);
        return;
      }
    }
  }
  int node = closestNode();
  if (fast_rand() % 8 == 0) {
    dragon.flags ^= FLAG_CLOCKWISE;
    node += 6;
  }
  node += (dragon.flags & FLAG_CLOCKWISE) ? 1 : -1;
  setNodeTarget(((node % 12) + 12) % 12);
}

// The top of the exit portal's centre pillar, plus one
static uint8_t findPerchY () {
  int y = 160;
  while (y > 1 && !isSolid(0.5f, y, 0.5f)) y --;
  return y + 1;
}

// One vanilla tick of flight toward tx, ty, tz (EnderDragon.aiStep).
// climb limits how steeply it climbs or dives, landing turns faster.
static void flyStep (float climb, uint8_t landing) {
  float dx = dragon.tx - dragon.x, dy = dragon.ty - dragon.y, dz = dragon.tz - dragon.z;
  float distance2 = dx * dx + dy * dy + dz * dz;
  float horizontal = sqrtf(dx * dx + dz * dz);
  float rise = horizontal > 0 ? clampf(dy / horizontal, -climb, climb) : dy;
  dragon.vy += rise * 0.01f;
  dragon.yaw = wrapDegrees(dragon.yaw);

  // How well it faces the target
  float fx = sinf(dragon.yaw * DEG), fz = -cosf(dragon.yaw * DEG), fy = dragon.vy;
  float facing_len = sqrtf(fx * fx + fy * fy + fz * fz);
  fx /= facing_len; fy /= facing_len; fz /= facing_len;
  float distance = sqrtf(distance2);
  float lined_up = distance > 0 ? (fx * dx + fy * dy + fz * dz) / distance : 1.0f;
  lined_up = fmaxf((lined_up + 0.5f) / 1.5f, 0.0f);

  // Turn toward it
  if (fabsf(dx) > 1.0e-5f || fabsf(dz) > 1.0e-5f) {
    float speed = sqrtf(dragon.vx * dragon.vx + dragon.vz * dragon.vz) + 1.0f;
    float capped = fminf(speed, 40.0f);
    float turn = landing ? capped / speed : 0.7f / capped / speed;
    float wanted = clampf(wrapDegrees(180.0f - atan2f(dx, dz) / DEG - dragon.yaw), -50.0f, 50.0f);
    dragon.yaw_speed = dragon.yaw_speed * 0.8f + wanted * turn;
    dragon.yaw += dragon.yaw_speed * 0.1f;
  }

  // Speed up along where it faces, less when close to the target
  float near = 2.0f / (distance2 + 1.0f);
  float accel = 0.06f * (lined_up * near + (1.0f - near));
  dragon.vx += accel * sinf(dragon.yaw * DEG);
  dragon.vz -= accel * cosf(dragon.yaw * DEG);

  // Vanilla flies through terrain (spikes too); this one won't go into it
  // sideways, it climbs up the face instead and over
  float nx = dragon.x + dragon.vx, nz = dragon.z + dragon.vz;
  if (isSolid(nx, dragon.y, nz) || isSolid(nx, dragon.y + 2.0f, nz)) {
    dragon.vx *= 0.5f;
    dragon.vz *= 0.5f;
    dragon.y += 1.5f;
    if (dragon.vy < 0.3f) dragon.vy = 0.3f;
  } else {
    dragon.x = nx;
    dragon.z = nz;
    dragon.y += dragon.vy;
  }

  // Drag: less when flying the way it faces
  float speed = sqrtf(dragon.vx * dragon.vx + dragon.vy * dragon.vy + dragon.vz * dragon.vz);
  float along = speed > 0 ? (dragon.vx * fx + dragon.vy * fy + dragon.vz * fz) / speed : 0.0f;
  float drag = 0.8f + 0.15f * (along + 1.0f) / 2.0f;
  dragon.vx *= drag;
  dragon.vy *= 0.91f;
  dragon.vz *= drag;

  // Out of anything it ended up in (diving), and up early when terrain is
  // ahead: the spikes are up to ~40 blocks taller than the island
  if (isSolid(dragon.x, dragon.y, dragon.z) || isSolid(dragon.x, dragon.y + 2.0f, dragon.z)) {
    dragon.y += 1.0f;
    if (dragon.vy < 0.1f) dragon.vy = 0.1f;
  } else {
    for (int k = 4; k <= 12; k += 4) {
      float ax = dragon.x + dragon.vx * k, az = dragon.z + dragon.vz * k;
      if (isSolid(ax, dragon.y + dragon.vy * k, az) || isSolid(ax, dragon.y + 3.0f + dragon.vy * k, az)) {
        dragon.vy += 0.15f;
        break;
      }
    }
  }
  // Nor does it leave the world
  if (dragon.y > 250.0f) { dragon.y = 250.0f; if (dragon.vy > 0) dragon.vy = 0; }
}

static uint8_t reachedTarget () {
  float dx = dragon.tx - dragon.x, dy = dragon.ty - dragon.y, dz = dragon.tz - dragon.z;
  float d = dx * dx + dy * dy + dz * dz;
  return d < 100.0f || d > 22500.0f;
}

/* ------------------------------------------------------------ attacks */

static void spawnCloud (float x, float y, float z, float radius, float grow, uint16_t ticks, uint8_t damage) {
  // The breath gets the first slot, fireballs the second
  int i = damage == DRAGON_BREATH_DAMAGE ? 0 : 1;
  FOR_PLAYERS_IN_PLAY(k) {
    if (clouds[i].ticks) sc_removeEntity(player_data[k].client_fd, DRAGON_CLOUD_ENTITY_ID - i);
  }
  clouds[i] = (DragonCloud){ x, y, z, radius, grow, ticks, 20, damage };
  FOR_PLAYERS_IN_PLAY(k) sendCloud(player_data[k].client_fd, i);
}

// The flaming dragon breathes a cloud on the ground 2.5 blocks in front of
// its head (vanilla: radius 5, 10 s)
static void breathCloud () {
  float hx, hy, hz;
  partPosition(0, &hx, &hy, &hz);
  float dx = hx - dragon.x, dz = hz - dragon.z;
  float len = sqrtf(dx * dx + dz * dz);
  if (len < 0.01f) return;
  float cx = hx + dx / len * 2.5f, cz = hz + dz / len * 2.5f;
  float top = hy + 0.5f, y = top;
  while (!isSolid(cx, y, cz)) {
    if (-- y < 0) { y = top; break; }
  }
  spawnCloud(cx, floorf(y) + 1.0f, cz, 5.0f, 0.0f, 200, DRAGON_BREATH_DAMAGE);
}

static void removeFireball () {
  if (!fireball.ticks) return;
  fireball.ticks = 0;
  FOR_PLAYERS_IN_PLAY(i) sc_removeEntity(player_data[i].client_fd, DRAGON_FIREBALL_ENTITY_ID);
}

// Spits a fireball from its mouth at a player
static void shootFireball (PlayerData *player) {
  float hx, hy, hz;
  partPosition(0, &hx, &hy, &hz);
  float sx = hx + sinf(dragon.yaw * DEG), sy = hy + 1.0f, sz = hz - cosf(dragon.yaw * DEG);
  float dx = player->x + 0.5f - sx, dy = player->y + 0.9f - sy, dz = player->z + 0.5f - sz;
  float len = sqrtf(dx * dx + dy * dy + dz * dz);
  if (len < 0.01f) return;
  removeFireball();
  // Vanilla: 0.1 blocks per tick to start with, speeding up
  fireball.x = sx; fireball.y = sy; fireball.z = sz;
  fireball.vx = dx / len * 0.1f; fireball.vy = dy / len * 0.1f; fireball.vz = dz / len * 0.1f;
  fireball.ticks = 1;
  fireball.fresh = true;
  uint8_t uuid[16];
  memcpy(uuid, dragon_uuid, 16);
  uuid[15] = 0xF0 | (fast_rand() & 15);
  FOR_PLAYERS_IN_PLAY(i) {
    int fd = player_data[i].client_fd;
    sc_spawnEntityMoving(fd, DRAGON_FIREBALL_ENTITY_ID, uuid, 35, sx, sy, sz, 0, 0, DRAGON_ENTITY_ID,
      velocityShort(fireball.vx), velocityShort(fireball.vy), velocityShort(fireball.vz));
    sendLevelEvent(fd, EVENT_DRAGON_SHOOT, dragon.x, dragon.y, dragon.z, 0, false);
  }
}

// The fireball hit something at x, y, z: a burst of breath particles and
// a cloud that grows from radius 3 to 7 over 30 s, on whoever is within 4
// blocks (vanilla DragonFireball.onHit)
static void burstFireball (float x, float y, float z) {
  removeFireball();
  broadcastLevelEvent(EVENT_FIREBALL_BURST, x, y, z, 1, false);
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    PlayerData *player = &player_data[i];
    if (!isTargetable(player)) continue;
    float dx = player->x + 0.5f - x, dy = player->y - y, dz = player->z + 0.5f - z;
    if (dx * dx + dy * dy + dz * dz >= 16.0f) continue;
    x = player->x + 0.5f; y = player->y; z = player->z + 0.5f;
    break;
  }
  spawnCloud(x, y, z, 3.0f, 4.0f / 600.0f, 600, DRAGON_FIREBALL_DAMAGE);
}

// One vanilla tick of the fireball: it speeds up by 0.1 blocks per tick
// along its path, then loses 5% (like the client simulates it)
static void stepFireball () {
  float len = sqrtf(fireball.vx * fireball.vx + fireball.vy * fireball.vy + fireball.vz * fireball.vz);
  if (len > 0) {
    float k = 0.1f / len;
    fireball.vx += fireball.vx * k; fireball.vy += fireball.vy * k; fireball.vz += fireball.vz * k;
  }
  fireball.vx *= 0.95f; fireball.vy *= 0.95f; fireball.vz *= 0.95f;
  // Players and terrain along the way, a quarter of the move at a time
  for (int s = 1; s <= 4; s ++) {
    float x = fireball.x + fireball.vx * s / 4, y = fireball.y + fireball.vy * s / 4, z = fireball.z + fireball.vz * s / 4;
    for (int i = 0; i < MAX_PLAYERS; i ++) {
      PlayerData *player = &player_data[i];
      if (!isTargetable(player)) continue;
      if (fabsf(player->x + 0.5f - x) > 0.8f || fabsf(player->z + 0.5f - z) > 0.8f) continue;
      if (y < player->y - 0.5f || y > player->y + 2.3f) continue;
      burstFireball(x, y, z);
      return;
    }
    if (isSolid(x, y, z)) {
      burstFireball(x, y, z);
      return;
    }
  }
  fireball.x += fireball.vx; fireball.y += fireball.vy; fireball.z += fireball.vz;
  // Lost in the void
  if (++ fireball.ticks > 200 || fireball.y < -64.0f) removeFireball();
}

static void tickFireball () {
  if (!fireball.ticks) return;
  if (fireball.fresh) { fireball.fresh = false; return; }
  for (int s = 0; s < VANILLA_STEPS && fireball.ticks; s ++) stepFireball();
}

// Clouds hurt the players standing in them once a second, after a 1 s wait
static void tickClouds () {
  uint8_t hurt = server_ticks % (uint32_t)TICKS_PER_SECOND == 0;
  for (int i = 0; i < 2; i ++) {
    DragonCloud *cloud = &clouds[i];
    if (!cloud->ticks) continue;
    if (cloud->ticks <= VANILLA_STEPS) {
      cloud->ticks = 0;
      FOR_PLAYERS_IN_PLAY(k) sc_removeEntity(player_data[k].client_fd, DRAGON_CLOUD_ENTITY_ID - i);
      continue;
    }
    cloud->ticks -= VANILLA_STEPS;
    cloud->radius += cloud->grow * VANILLA_STEPS;
    uint8_t was_waiting = cloud->wait > 0;
    cloud->wait = cloud->wait > VANILLA_STEPS ? cloud->wait - VANILLA_STEPS : 0;
    // Tell clients when it's done waiting, and how big it has grown
    if ((was_waiting && !cloud->wait) || (cloud->grow > 0 && hurt)) {
      FOR_PLAYERS_IN_PLAY(k) sendCloudData(player_data[k].client_fd, i, false);
    }
    if (cloud->wait || !hurt) continue;
    for (int k = 0; k < MAX_PLAYERS; k ++) {
      PlayerData *player = &player_data[k];
      if (!isTargetable(player)) continue;
      // Its box is half a block tall, standing on the ground it's in
      if (player->y + 1.8f <= cloud->y || player->y >= cloud->y + 0.5f) continue;
      float dx = player->x + 0.5f - cloud->x, dz = player->z + 0.5f - cloud->z;
      if (dx * dx + dz * dz > cloud->radius * cloud->radius) continue;
      hurtEntity(player->client_fd, DRAGON_ENTITY_ID, D_dragon_breath, cloud->damage);
    }
  }
}

/* ------------------------------------------------------------ damage */

// Health 0 starts the light show on clients (and the 10 s rise here)
static void beginDeathShow () {
  dragon.health = 0.0f;
  dragon.vx = dragon.vy = dragon.vz = 0.0f;
  dragon.death_ticks = 0;
  broadcastDragonData();
  broadcastBossProgress();
  broadcastLevelEvent(EVENT_DRAGON_DEATH, dragon.x, dragon.y, dragon.z, 0, true);
}

static void startDeath (PlayerData *killer) {
  uint8_t sitting = isSitting(dragon.phase);
  removeFireball();
  // Vanilla: perched, it dies on the spot; in flight it keeps 1 health
  // and flies to the portal first (DragonDeathPhase), then dies there
  dragon.health = 1.0f;
  beginPhase(PHASE_DYING, -1);
  dragon.tx = 0.5f; dragon.ty = dragon.perch_y; dragon.tz = 0.5f;
  if (sitting || reachedTarget()) beginDeathShow();
  else broadcastBossProgress();
  // Vanilla has no chat message for this, only the advancement: Free the
  // End for the killer (everyone in the End if a crystal did it)
  if (killer != NULL) grantAdvancement(killer, ADV_END_KILL_DRAGON);
  else FOR_PLAYERS_IN_PLAY(i) grantAdvancement(&player_data[i], ADV_END_KILL_DRAGON);
  printf("The Ender Dragon was killed\n");
}

static void finishDeath () {
  FOR_PLAYERS_IN_PLAY(i) {
    sc_removeEntity(player_data[i].client_fd, DRAGON_ENTITY_ID);
    if (dragon.bar_mask & (1 << i)) sendBossEvent(player_data[i].client_fd, BOSS_REMOVE);
  }
  dragon.bar_mask = 0;
  dragon.active = false;
  dragon.killed = true;
  dragon.flags &= ~FLAG_INITIALIZED;
  saveDragonState();
  activateExitPortal();
}

// Damage from a player (or a crystal blowing up), after the part rule
static void hurtDragon (float damage, PlayerData *attacker) {
  if (!dragon.active || dragon.phase == PHASE_DYING || damage < 0.01f) return;
  float before = dragon.health;
  dragon.health -= damage;
  dragon.hurt_ticks = 10;
  // Red flash and hurt sound on clients
  FOR_PLAYERS_IN_PLAY(i) sc_damageEvent(player_data[i].client_fd, DRAGON_ENTITY_ID, D_player_attack);
  if (dragon.health <= 0.0f) {
    startDeath(attacker);
  } else if (isSitting(dragon.phase)) {
    // Enough damage while perched makes it take off (vanilla: a quarter
    // of its health), counted in whole points like vanilla's int
    dragon.sit_damage = (float)(int)(dragon.sit_damage + (before - dragon.health));
    if (dragon.sit_damage > DRAGON_HEALTH / 4) {
      dragon.sit_damage = 0.0f;
      beginPhase(PHASE_TAKEOFF, -1);
    }
  }
  maybeSaveHealth();
}

uint8_t handleDragonHit (int entity_id, PlayerData *attacker) {
  int part = entity_id - DRAGON_ENTITY_ID; // 0 the dragon, 1-8 its parts
  if (part < 0 || part > DRAGON_PART_COUNT) return false;
  if (attacker == NULL || attacker->health == 0 || !dragon.active || current_dimension != DIM_the_end) return true;
  float damage = dragonPlayerAttackDamage(attacker);
  if (damage <= 0.0f) return true;
  // Only the head takes full damage
  if (part != 1) damage = damage / 4.0f + fminf(damage, 1.0f);
  hurtDragon(damage, attacker);
  return true;
}

uint8_t dragonProjectileHit (float x, float y, float z, float dx, float dy, float dz, float damage, PlayerData *shooter) {
  if (!dragon.active || dragon.phase == PHASE_DYING || current_dimension != DIM_the_end) return false;
  // Nowhere near
  float ox = x - dragon.x, oz = z - dragon.z;
  if (ox * ox + oz * oz > 900.0f) return false;
  float len = sqrtf(dx * dx + dy * dy + dz * dz);
  int steps = (int)(len * 2.0f) + 1;
  for (int s = 0; s <= steps; s ++) {
    float t = (float)s / steps;
    int part = partAt(x + dx * t, y + dy * t, z + dz * t, 0.25f);
    if (part < 0) continue;
    // A perched dragon shrugs arrows off (vanilla)
    if (isSitting(dragon.phase)) return true;
    if (part != 0) damage = damage / 4.0f + fminf(damage, 1.0f);
    hurtDragon(damage, shooter);
    return true;
  }
  return false;
}

void dragonExplosionHit (double cx, double cy, double cz, float power, PlayerData *source) {
  if (!dragon.active || dragon.phase == PHASE_DYING || current_dimension != DIM_the_end) return;
  double reach = power * 2.0;
  // Nowhere near (the parts reach about 10 blocks from its position)
  double ox = dragon.x - cx, oy = dragon.y - cy, oz = dragon.z - cz;
  if (ox * ox + oy * oy + oz * oz > (reach + 12.0) * (reach + 12.0)) return;
  // Each part takes the blast like an entity of its own (distance from its
  // bottom centre, its exposure), the head in full and the others / 4 + 1,
  // all of it while perched too (vanilla only shrugs arrows off then).
  // Within one hit's invulnerability only the excess counts, so the dragon
  // takes the most any part got.
  float best = 0.0f;
  for (int part = 0; part < DRAGON_PART_COUNT; part ++) {
    float px, py, pz;
    partPosition(part, &px, &py, &pz);
    double dx = px - cx, dy = py - cy, dz = pz - cz;
    double d = sqrt(dx * dx + dy * dy + dz * dz) / reach;
    if (d > 1.0) continue;
    double e = (1.0 - d) * explosionExposure(cx, cy, cz, px, py, pz, part_size[part][1]);
    float damage = (float)((e * e + e) / 2.0 * 7.0 * reach + 1.0);
    if (part != 0) damage = damage / 4.0f + fminf(damage, 1.0f);
    if (damage > best) best = damage;
  }
  if (best <= 0.0f) return;
  // Vanilla invulnerableTime: for 10 ticks after a hit, only damage above
  // that hit's counts (a crystal the bed set off right after it)
  static float last_hit;
  float amount = best;
  if (dragon.hurt_ticks) {
    if (best <= last_hit) return;
    amount = best - last_hit;
  }
  last_hit = best;
  hurtDragon(amount, source);
}

void dragonCrystalDestroyed (int x, int y, int z) {
  if (dragon.crystals > 0) dragon.crystals --;
  if (!dragon.heal_y) return;
  if (abs(dragon.heal_x - x) > 1 || abs(dragon.heal_y - y) > 2 || abs(dragon.heal_z - z) > 1) return;
  // It was healing the dragon: that hurts (vanilla: 10, as to the head)
  dragon.heal_y = 0;
  hurtDragon(10.0f, NULL);
}

// Every 10 vanilla ticks: the nearest crystal within 32 blocks of its box
// heals it by 1. Clients draw the beam themselves.
static void healFromCrystal () {
  int cx, cy, cz;
  int crystal = endCrystalNearest(dragon.x, dragon.y + 4.0, dragon.z, &cx, &cy, &cz);
  dragon.heal_y = 0;
  if (crystal < 0) return;
  // The dragon's box is 16 wide and 8 tall
  if (fabsf(cx + 0.5f - dragon.x) > 40.0f || fabsf(cz + 0.5f - dragon.z) > 40.0f) return;
  if (cy < dragon.y - 32.0f || cy > dragon.y + 40.0f) return;
  dragon.heal_x = cx; dragon.heal_y = cy > 0 ? cy : 1; dragon.heal_z = cz;
  if (dragon.health < DRAGON_HEALTH && dragon.phase != PHASE_DYING) {
    dragon.health = fminf(dragon.health + 1.0f, DRAGON_HEALTH);
    maybeSaveHealth();
  }
}

// Head and neck hurt, wings fling (vanilla: only while it isn't hurt
// itself; perched, the wings don't hurt)
static void contactDamage () {
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    contact_cooldown[i] = contact_cooldown[i] > VANILLA_STEPS ? contact_cooldown[i] - VANILLA_STEPS : 0;
  }
  if (dragon.hurt_ticks || dragon.phase == PHASE_DYING) return;
  uint8_t sitting = isSitting(dragon.phase);
  float bx, by, bz;
  partPosition(2, &bx, &by, &bz);
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    PlayerData *player = &player_data[i];
    if (!isTargetable(player) || contact_cooldown[i]) continue;
    uint8_t damage = 0;
    float fling = 0.0f;
    if (!sitting && (playerTouchesPart(player, 6, 4.0f, 2.0f, 2.0f) || playerTouchesPart(player, 7, 4.0f, 2.0f, 2.0f))) {
      damage = DRAGON_WING_DAMAGE;
      fling = 4.0f;
    }
    if (playerTouchesPart(player, 0, 1.0f, 1.0f, 0.0f) || playerTouchesPart(player, 1, 1.0f, 1.0f, 0.0f)) {
      damage = DRAGON_HEAD_DAMAGE;
    }
    if (!damage) continue;
    contact_cooldown[i] = 10;
    // Away from the body: the wings push harder the closer you are
    float dx = player->x + 0.5f - bx, dz = player->z + 0.5f - bz;
    float d2 = fmaxf(dx * dx + dz * dz, 0.1f), d = sqrtf(d2);
    float vx = dx / d * KNOCKBACK_HORIZONTAL + dx / d2 * fling;
    float vz = dz / d * KNOCKBACK_HORIZONTAL + dz / d2 * fling;
    float h = sqrtf(vx * vx + vz * vz);
    if (h > 2.5f) { vx *= 2.5f / h; vz *= 2.5f / h; }
    float vy = KNOCKBACK_VERTICAL + (fling > 0 ? 0.2f : 0.0f);
    hurtEntity(player->client_fd, DRAGON_ENTITY_ID, D_mob_attack, damage);
    if (player->health != 0 && isInPlayState(player->client_fd)) {
      sc_setEntityVelocity(player->client_fd, player->client_fd, velocityShort(vx), velocityShort(vy), velocityShort(vz));
    }
  }
}

/* ------------------------------------------------------------ the tick */

// One vanilla tick of the phase, then its flight
static void stepDragon () {
  dragon.phase_ticks ++;
  if (dragon.hurt_ticks) dragon.hurt_ticks --;
  if (++ dragon.heal_timer >= 10) {
    dragon.heal_timer = 0;
    healFromCrystal();
  }

  switch (dragon.phase) {

    case PHASE_HOLDING:
      if (reachedTarget()) holdingPatternNext(true);
      if (dragon.phase == PHASE_HOLDING) flyStep(0.6f, false);
      break;

    case PHASE_STRAFE: {
      PlayerData *player = dragon.target >= 0 ? &player_data[dragon.target] : NULL;
      if (player == NULL || !isTargetable(player) || dragon.phase_ticks > 400) {
        beginPhase(PHASE_HOLDING, -1);
        holdingPatternNext(false);
        break;
      }
      float px = player->x + 0.5f, py = player->y, pz = player->z + 0.5f;
      float dx = px - dragon.x, dy = py - dragon.y, dz = pz - dragon.z;
      float horizontal = sqrtf(dx * dx + dz * dz);
      // Aim a little above them, more the farther they are
      dragon.tx = px;
      dragon.ty = py + fminf(0.4f + horizontal / 80.0f - 1.0f, 10.0f);
      dragon.tz = pz;
      if (dx * dx + dy * dy + dz * dz < 4096.0f && clearPath(dragon.x, dragon.y + 4.0f, dragon.z, px, py + 1.6f, pz)) {
        dragon.charge ++;
        // Fire when it has faced them (within 10 degrees) for 5 ticks
        float facing = horizontal > 0 ? (sinf(dragon.yaw * DEG) * dx - cosf(dragon.yaw * DEG) * dz) / horizontal : 1.0f;
        float angle = acosf(clampf(facing, -1.0f, 1.0f)) / DEG + 0.5f;
        if (dragon.charge >= 5 && angle < 10.0f) {
          shootFireball(player);
          beginPhase(PHASE_HOLDING, -1);
          holdingPatternNext(false);
          break;
        }
      } else if (dragon.charge > 0) dragon.charge --;
      flyStep(0.6f, false);
      break;
    }

    case PHASE_APPROACH:
      if (reachedTarget() || dragon.phase_ticks > 600) beginPhase(PHASE_LANDING, -1);
      flyStep(0.6f, false);
      break;

    case PHASE_LANDING: {
      float dx = dragon.tx - dragon.x, dy = dragon.ty - dragon.y, dz = dragon.tz - dragon.z;
      float d = dx * dx + dy * dy + dz * dz;
      // Vanilla settles within a block; it gets some slack if it circles
      if (d < 1.0f || (dragon.phase_ticks > 200 && d < 36.0f) || dragon.phase_ticks > 600) perch();
      else flyStep(1.5f, true);
      break;
    }

    case PHASE_SCANNING: {
      // Turns to the nearest player within 20 blocks, then roars at them.
      // With nobody near for 5 s, it charges the nearest within 150.
      int slot = nearestPlayer(dragon.x, dragon.y, dragon.z, 20.0f, 10.0f);
      if (slot >= 0) {
        PlayerData *player = &player_data[slot];
        float hx, hy, hz;
        partPosition(0, &hx, &hy, &hz);
        float px = player->x + 0.5f, pz = player->z + 0.5f;
        float dx = px - dragon.x, dz = pz - dragon.z;
        float len = sqrtf(dx * dx + dz * dz);
        float facing = len > 0 ? (sinf(dragon.yaw * DEG) * dx - cosf(dragon.yaw * DEG) * dz) / len : 1.0f;
        uint8_t turned = acosf(clampf(facing, -1.0f, 1.0f)) / DEG + 0.5f <= 10.0f;
        // Vanilla roars after 25 ticks wherever it faces (turning to
        // them until then), and flames up to 4 times per perch
        if (dragon.phase_ticks > 25) {
          beginPhase(PHASE_ROARING, -1);
          break;
        }
        if (!turned) {
          float hdx = px - hx, hdz = pz - hz;
          float wanted = clampf(wrapDegrees(180.0f - atan2f(hdx, hdz) / DEG - dragon.yaw), -100.0f, 100.0f);
          float near = sqrtf(hdx * hdx + hdz * hdz) + 1.0f;
          dragon.yaw_speed = dragon.yaw_speed * 0.8f + wanted * (0.7f / fminf(near, 40.0f) / near);
          dragon.yaw = wrapDegrees(dragon.yaw + dragon.yaw_speed);
        }
      } else if (dragon.phase_ticks >= 100) {
        int far = nearestPlayer(dragon.x, dragon.y, dragon.z, 150.0f, 256.0f);
        if (far >= 0) beginPhase(PHASE_CHARGING, far);
        else beginPhase(PHASE_TAKEOFF, -1);
      }
      break;
    }

    case PHASE_ROARING:
      // Clients play the growl
      if (dragon.phase_ticks >= 40) beginPhase(PHASE_FLAMING, -1);
      break;

    case PHASE_FLAMING:
      if (dragon.phase_ticks == 10) breathCloud();
      // DragonSittingFlamingPhase: after the 4th breath it takes off,
      // before that it scans for a player again
      if (dragon.phase_ticks >= 200) beginPhase(++ dragon.flames >= 4 ? PHASE_TAKEOFF : PHASE_SCANNING, -1);
      break;

    case PHASE_TAKEOFF: {
      float dx = dragon.x - 0.5f, dy = dragon.y - dragon.perch_y, dz = dragon.z - 0.5f;
      if (dx * dx + dy * dy + dz * dz > 100.0f) {
        beginPhase(PHASE_HOLDING, -1);
        holdingPatternNext(false);
      }
      flyStep(0.6f, false);
      break;
    }

    case PHASE_CHARGING:
      // Until 10 ticks after it gets within 10 blocks of where they were
      if (dragon.charge > 0) {
        if (++ dragon.charge >= 10 || dragon.phase_ticks > 400) {
          beginPhase(PHASE_HOLDING, -1);
          holdingPatternNext(false);
          flyStep(0.6f, false);
          break;
        }
      } else if (reachedTarget() || dragon.phase_ticks > 400) dragon.charge = 1;
      flyStep(3.0f, false);
      break;

    default:
      break;
  }
}

// Puts the dragon in the world (it hasn't been killed). Returns false if
// it has.
static uint8_t activateDragon () {
  if (dragon.killed) return false;
  if (!(dragon.flags & FLAG_INITIALIZED)) {
    // Vanilla's dragon starts above the portal
    dragon.x = 0.0f; dragon.y = 128.0f; dragon.z = 0.0f;
    dragon.vx = dragon.vy = dragon.vz = 0.0f;
    dragon.yaw = randomFloat() * 360.0f - 180.0f;
    dragon.flags |= FLAG_INITIALIZED;
  }
  if (dragon.health <= 0.0f) dragon.health = DRAGON_HEALTH;
  dragon.perch_y = findPerchY();
  dragon.crystals = (uint8_t)endCrystalsLeft();
  dragon.hurt_ticks = 0;
  dragon.heal_y = 0;
  dragon.active = true;
  // Whatever it was doing, it goes back to circling
  dragon.phase = PHASE_HOLDING;
  dragon.phase_ticks = 0;
  dragon.target = -1;
  holdingPatternNext(false);
  dragon.sent_health = dragon.health;
  return true;
}

static void deactivateDragon () {
  dragon.active = false;
  dragon.bar_mask = 0;
  fireball.ticks = 0;
  clouds[0].ticks = clouds[1].ticks = 0;
}

void dragonPlayerEntered (int client_fd) {
  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return;
  int slot = player - player_data;
  if (player_dimension[slot] != DIM_the_end) {
    // Out of the End: no boss bar, and once nobody is left there the
    // dragon waits for someone to come back
    if (dragon.bar_mask & (1 << slot)) sendBossEvent(client_fd, BOSS_REMOVE);
    dragon.bar_mask &= ~(1 << slot);
    uint8_t anyone = false;
    FOR_PLAYERS_IN_PLAY(i) anyone = true;
    if (dragon.active && !anyone) deactivateDragon();
    return;
  }
  loadDragonState();
  for (int i = 0; i < 2; i ++) if (clouds[i].ticks) sendCloud(client_fd, i);
  if (!dragon.active && !activateDragon()) return;
  sendDragonTo(client_fd, slot);
}

void dragonTick () {
  loadDragonState();
  // Nobody to fight: everything waits
  uint8_t anyone = false;
  FOR_PLAYERS_IN_PLAY(i) anyone = true;
  if (!anyone) return;

  tickFireball();
  tickClouds();

  if (!dragon.active) {
    if (dragon.killed || !activateDragon()) return;
    FOR_PLAYERS_IN_PLAY(i) sendDragonTo(player_data[i].client_fd, i);
  }

  if (dragon.phase == PHASE_DYING && dragon.health > 0.0f) {
    // Flying to the portal at vanilla's death speed (3); within 10 blocks
    // of it (or after a minute) the light show starts
    for (int s = 0; s < VANILLA_STEPS && dragon.health > 0.0f; s ++) {
      dragon.phase_ticks ++;
      flyStep(3.0f, false);
      if (reachedTarget() || dragon.phase_ticks > 1200) beginDeathShow();
    }
    FOR_PLAYERS_IN_PLAY(i) {
      int fd = player_data[i].client_fd;
      sc_teleportEntity(fd, DRAGON_ENTITY_ID, dragon.x, dragon.y, dragon.z, dragon.yaw, 0.0f);
      sc_setEntityVelocity(fd, DRAGON_ENTITY_ID, velocityShort(dragon.vx), velocityShort(dragon.vy), velocityShort(dragon.vz));
    }
    return;
  }
  if (dragon.phase == PHASE_DYING) {
    // Rises 0.1 blocks per vanilla tick for 10 s; clients move it themselves
    dragon.y += 0.1f * VANILLA_STEPS;
    dragon.death_ticks += VANILLA_STEPS;
    if (dragon.death_ticks >= 200) finishDeath();
    return;
  }

  float old_x = dragon.x, old_y = dragon.y, old_z = dragon.z, old_yaw = dragon.yaw;
  for (int s = 0; s < VANILLA_STEPS && dragon.phase != PHASE_DYING; s ++) stepDragon();
  if (dragon.phase == PHASE_DYING) return;

  contactDamage();
  if (!dragon.active || dragon.phase == PHASE_DYING) return;

  // Where it is now, and how fast it flies (clients flap by that)
  if (old_x != dragon.x || old_y != dragon.y || old_z != dragon.z || old_yaw != dragon.yaw) {
    FOR_PLAYERS_IN_PLAY(i) {
      int fd = player_data[i].client_fd;
      sc_teleportEntity(fd, DRAGON_ENTITY_ID, dragon.x, dragon.y, dragon.z, dragon.yaw, 0.0f);
      sc_setEntityVelocity(fd, DRAGON_ENTITY_ID, velocityShort(dragon.vx), velocityShort(dragon.vy), velocityShort(dragon.vz));
    }
  }

  if (fabsf(dragon.health - dragon.sent_health) >= 0.5f || (dragon.health >= DRAGON_HEALTH && dragon.sent_health < DRAGON_HEALTH)) {
    broadcastBossProgress();
  }

  // Now and then a roar (vanilla: the mob ambient sound, at volume 5)
  if (fast_rand() % (uint32_t)(8 * TICKS_PER_SECOND) == 0) {
    float pitch = (randomFloat() - randomFloat()) * 0.2f + 1.0f;
    FOR_PLAYERS_IN_PLAY(i) {
      sc_entitySoundEffect(player_data[i].client_fd, SOUND_DRAGON_AMBIENT, SOUND_CATEGORY_HOSTILE, DRAGON_ENTITY_ID, 5.0f, pitch);
    }
  }
}

/* ------------------------------------------------------------ !dragon */

void handleDragonCommand (PlayerData *player, const char *args) {
  char reply[96];
  int n;
  while (*args == ' ') args ++;
  loadDragonState();

  if (current_dimension != DIM_the_end) {
    n = snprintf(reply, sizeof(reply), "§7The dragon is in the End (%s, %d HP)", dragon.killed ? "killed" : "alive", (int)ceilf(dragon.health));
    sc_systemChat(player->client_fd, reply, n);
    return;
  }

  if (!strncmp(args, "reset", 5)) {
    // A new dragon, as if it had never been killed
    FOR_PLAYERS_IN_PLAY(i) {
      if (dragon.active) sc_removeEntity(player_data[i].client_fd, DRAGON_ENTITY_ID);
    }
    deactivateDragon();
    dragon.killed = false;
    dragon.health = DRAGON_HEALTH;
    dragon.flags &= ~FLAG_INITIALIZED;
    saveDragonState();
    activateDragon();
    FOR_PLAYERS_IN_PLAY(i) sendDragonTo(player_data[i].client_fd, i);
    CHAT(player->client_fd, "§aA new Ender Dragon");
    return;
  }

  if (*args >= '0' && *args <= '9') {
    int hp = atoi(args);
    if (hp > (int)DRAGON_HEALTH) hp = DRAGON_HEALTH;
    if (!dragon.active) {
      // Brings it back if it was killed
      dragon.killed = false;
      dragon.health = hp > 0 ? hp : 1;
      if (!activateDragon()) return;
      FOR_PLAYERS_IN_PLAY(i) sendDragonTo(player_data[i].client_fd, i);
    }
    if (dragon.phase == PHASE_DYING) {
      CHAT(player->client_fd, "§7The dragon is dying");
      return;
    }
    if (hp <= 0) {
      startDeath(player);
    } else {
      dragon.health = hp;
      broadcastBossProgress();
      saveDragonState();
    }
    n = snprintf(reply, sizeof(reply), "§aDragon health: %d", hp);
    sc_systemChat(player->client_fd, reply, n);
    return;
  }

  if (!dragon.active && !dragon.killed) activateDragon();
  if (!dragon.active || dragon.phase == PHASE_DYING) {
    CHAT(player->client_fd, "§7The dragon is dead (!dragon reset)");
    return;
  }

  // Phases on demand, to test the fight
  int slot = player - player_data;
  if (!strncmp(args, "land", 4)) beginPhase(PHASE_APPROACH, -1);
  else if (!strncmp(args, "perch", 5)) perch();
  else if (!strncmp(args, "charge", 6)) {
    // From 40 blocks away, a little above them, like a charge off the
    // perch (from its ring it would pass far overhead)
    float px = player->x + 0.5f, pz = player->z + 0.5f;
    float dx = dragon.x - px, dz = dragon.z - pz, len = sqrtf(dx * dx + dz * dz);
    if (len < 1.0f) { dx = 1.0f; dz = 0.0f; len = 1.0f; }
    dragon.x = px + dx / len * 40.0f;
    dragon.z = pz + dz / len * 40.0f;
    dragon.y = player->y + 4.0f;
    while (dragon.y < 250.0f && (isSolid(dragon.x, dragon.y, dragon.z) || isSolid(dragon.x, dragon.y + 2.0f, dragon.z))) dragon.y += 1.0f;
    dragon.yaw = wrapDegrees(180.0f - atan2f(px - dragon.x, pz - dragon.z) / DEG);
    dragon.yaw_speed = 0.0f;
    dragon.vx = sinf(dragon.yaw * DEG) * 0.8f;
    dragon.vy = 0.0f;
    dragon.vz = -cosf(dragon.yaw * DEG) * 0.8f;
    beginPhase(PHASE_CHARGING, slot);
  }
  else if (!strncmp(args, "strafe", 6)) beginPhase(PHASE_STRAFE, slot);
  else if (*args != '\0') {
    CHAT(player->client_fd, "§7Usage: !dragon [<hp>|reset|land|perch|charge|strafe]");
    return;
  }
  n = snprintf(reply, sizeof(reply), "§7Dragon: %.1f HP, phase %d, at %d %d %d, %d crystals",
    dragon.health, dragon.phase, (int)dragon.x, (int)dragon.y, (int)dragon.z, dragon.crystals);
  sc_systemChat(player->client_fd, reply, n);
}
