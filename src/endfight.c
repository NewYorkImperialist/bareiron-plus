/*
 * The End fight (see include/endfight.h): end crystals, the exit portal
 * and the win.
 *
 * - The 10 crystals are entities on top of the obsidian spikes
 *   (worldgen_end.c makes the spikes, with bedrock and fire on top). Every
 *   player in the End gets them when they spawn there. Any player hit or
 *   projectile destroys one, and so does an explosion that reaches it: a
 *   power 6 explosion like vanilla's (src/explosion.c: damage, knockback,
 *   its fire and a cage's iron bars blown away), and it's gone for good.
 * - Which crystals are gone is saved with the End's block changes: an air
 *   block in the middle of the spike, 1 block above its bottom, where
 *   nobody will ever see it. So it needs no file of its own, and goes along
 *   with the End's files (/newworld, /restoreworld).
 * - The exit portal is the bedrock fountain in the middle of the island
 *   (terrain); activateExitPortal (the dragon calls it when it dies) fills
 *   it with end portal blocks and puts the dragon egg on top, as block
 *   changes, so it stays open.
 * - Stepping into the open portal shows the End Poem and credits to that
 *   player, like vanilla. Once they finish them (or skip them), they go
 *   back to the Overworld: to their bed, or world spawn.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "globals.h"
#include "tools.h"
#include "varnum.h"
#include "registries.h"
#include "worldgen.h"
#include "worldgen_end.h"
#include "procedures.h"
#include "packets.h"
#include "dimension.h"
#include "mobs.h"
#include "endfight.h"
#include "explosion.h"
#include "vanilla.h"

#if MAX_PLAYERS > 16
  #error "endfight.c keeps who's watching the credits in 16 bits"
#endif
#if END_CRYSTAL_COUNT != END_SPIKE_COUNT
  #error "one crystal per spike"
#endif

// notchian/generated/reports: entity type, particle type and sound event
// registry IDs, play packet IDs
#define ENTITY_END_CRYSTAL 43
#define PACKET_GAME_EVENT 0x22
#define PACKET_SET_ENTITY_DATA 0x5C
// Game Event: win game, value 1 rolls the End Poem and credits
#define GAME_EVENT_WIN_GAME 4
// End crystal entity data (after Entity's 8): the beam target, an optional
// block position (serializer 11)
#define META_CRYSTAL_BEAM 8
#define META_OPTIONAL_BLOCK_POS 11

// Where a destroyed crystal's air block goes, inside its spike
#define CRYSTAL_MARKER_Y 1

#define ALL_CRYSTALS ((1u << END_CRYSTAL_COUNT) - 1)

// 14 bytes of state (with padding)
static struct {
  uint16_t dead;  // Bit i: crystal i is destroyed (a copy of the saved markers)
  uint16_t beam;  // Bit i: crystal i points its beam at beam_x/y/z
  uint16_t won;   // Bit p: player slot p was sent the credits
  int16_t beam_x, beam_y, beam_z;
  uint8_t flags;
} ef;
#define EF_LOADED 0x01       // dead and EF_PORTAL_OPEN were read from the End's block changes
#define EF_PORTAL_OPEN 0x02

static uint8_t inEnd (void) {
  return current_dimension == DIM_the_end;
}

// Reads the saved state from the End's block changes. It only changes in
// the End and the End's changes don't change while it's unloaded, so once
// is enough (a new world restarts the server).
static void ensureLoaded (void) {
  if ((ef.flags & EF_LOADED) || !inEnd()) return;
  EndSpike spikes[END_SPIKE_COUNT];
  getEndSpikes(spikes);
  ef.dead = 0;
  for (int i = 0; i < END_CRYSTAL_COUNT; i ++) {
    if (getBlockChange(spikes[i].x, CRYSTAL_MARKER_Y, spikes[i].z) == B_air) ef.dead |= 1u << i;
  }
  if (getBlockChange(1, getEndPortalY(), 0) == B_end_portal) ef.flags |= EF_PORTAL_OPEN;
  ef.flags |= EF_LOADED;
}

int endCrystalsLeft (void) {
  ensureLoaded();
  int left = 0;
  for (int i = 0; i < END_CRYSTAL_COUNT; i ++) left += !(ef.dead & (1u << i));
  return left;
}

uint8_t isExitPortalActive (void) {
  ensureLoaded();
  return (ef.flags & EF_PORTAL_OPEN) != 0;
}

/* ------------------------------------------------------------ packets */

static int64_t packBlockPos (int x, int y, int z) {
  return (int64_t)(((uint64_t)(x & 0x3FFFFFF) << 38) | ((uint64_t)(z & 0x3FFFFFF) << 12) | (uint64_t)(y & 0xFFF));
}

// S->C Set Entity Data: crystal i's beam target (or none)
static void sendBeam (int client_fd, int i) {
  int id = END_CRYSTAL_ENTITY_ID - i;
  uint8_t has = (ef.beam >> i) & 1;
  writeVarInt(client_fd, 5 + sizeVarInt(id) + (has ? 8 : 0));
  writeByte(client_fd, PACKET_SET_ENTITY_DATA);
  writeVarInt(client_fd, id);
  writeByte(client_fd, META_CRYSTAL_BEAM);
  writeVarInt(client_fd, META_OPTIONAL_BLOCK_POS);
  writeByte(client_fd, has);
  if (has) writeUint64(client_fd, packBlockPos(ef.beam_x, ef.beam_y, ef.beam_z));
  writeByte(client_fd, 0xFF);
}

// Stays the same for each crystal of a world, so clients see one entity
static void crystalUuid (int i, uint8_t uuid[16]) {
  static const uint8_t base[16] = { 0xE7, 0xD0, 0xC7, 0x57, 0x2A, 0x6B, 0x40, 0x00, 0x80, 0x00 };
  memcpy(uuid, base, 16);
  uint32_t seed = world_seed;
  memcpy(uuid + 10, &seed, 4);
  uuid[15] = (uint8_t)i;
}

static void sendCrystal (int client_fd, int i, const EndSpike *spike) {
  uint8_t uuid[16];
  crystalUuid(i, uuid);
  // Vanilla gives each a random yaw; it spins anyway
  sc_spawnEntity(
    client_fd, END_CRYSTAL_ENTITY_ID - i, uuid, ENTITY_END_CRYSTAL,
    spike->x + 0.5, spike->height + 1, spike->z + 0.5, (uint8_t)(i * 71), 0
  );
  // The bottom plate shows by default, like on vanilla's spikes
  if (ef.beam & (1u << i)) sendBeam(client_fd, i);
}

static void sendGameEvent (int client_fd, uint8_t event, float value) {
  writeVarInt(client_fd, 6);
  writeByte(client_fd, PACKET_GAME_EVENT);
  writeByte(client_fd, event);
  writeFloat(client_fd, value);
}

static void reply (int client_fd, const char *text) {
  char message[96];
  int n = snprintf(message, sizeof(message), "%s", text);
  if (n > (int)sizeof(message) - 1) n = sizeof(message) - 1;
  sc_systemChat(client_fd, message, n);
}

/* ------------------------------------------------------------ crystals */

static void destroyCrystal (int i, const EndSpike *spike, int attacker) {
  int x = spike->x, y = spike->height + 1, z = spike->z;
  int entity_id = END_CRYSTAL_ENTITY_ID - i;
  ef.dead |= 1u << i;
  ef.beam &= ~(1u << i);
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    if (!seesDimension(p, DIM_the_end)) continue;
    sc_removeEntity(player_data[p].client_fd, entity_id);
  }
  // Remembered for good (nobody's told: it's inside the spike)
  storeBlockChange(x, CRYSTAL_MARKER_Y, z, B_air);
  // Vanilla: power 6, blocks break (its fire, a cage's iron bars), the
  // player who hit it is credited (src/explosion.c)
  PlayerData *source = NULL;
  if (attacker > 0 && getPlayerData(attacker, &source)) source = NULL;
  explode(x + 0.5, y, z + 0.5, END_CRYSTAL_EXPLOSION_POWER, EXPLODE_BREAK | EXPLODE_DECAY,
    source ? D_player_explosion : D_explosion, -1, source);
  // The explosion puts out the crystal's fire (if storage was too full to
  // break blocks)
  if (getBlockAt(x, y, z) == B_fire) makeBlockChange(x, y, z, B_air);
  printf("End crystal %d destroyed, %d left\n", i, endCrystalsLeft());
  dragonCrystalDestroyed(x, y, z);
}

void endCrystalsInExplosion (double cx, double cy, double cz, double radius, int attacker) {
  if (!inEnd()) return;
  ensureLoaded();
  if (ef.dead == ALL_CRYSTALS) return;
  EndSpike spikes[END_SPIKE_COUNT];
  getEndSpikes(spikes);
  for (int i = 0; i < END_CRYSTAL_COUNT; i ++) {
    if (ef.dead & (1u << i)) continue;
    double dx = spikes[i].x + 0.5 - cx, dy = spikes[i].height + 1 - cy, dz = spikes[i].z + 0.5 - cz;
    if (dx * dx + dy * dy + dz * dz > radius * radius) continue;
    destroyCrystal(i, &spikes[i], attacker);
  }
}

int handleCrystalHit (int entity_id, int attacker) {
  int i = END_CRYSTAL_ENTITY_ID - entity_id;
  if (i < 0 || i >= END_CRYSTAL_COUNT) return 0;
  if (!inEnd()) return 1;
  ensureLoaded();
  if (ef.dead & (1u << i)) return 1;
  // Any hit does it in vanilla, however weak
  EndSpike spike;
  getEndSpike(i, &spike);
  destroyCrystal(i, &spike, attacker);
  return 1;
}

// Where the segment enters the box, 0..1, or -1 if it misses
static float segmentBox (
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

float endCrystalSegmentHit (float x0, float y0, float z0, float dx, float dy, float dz, float margin, int *entity_id) {
  if (!inEnd()) return -1;
  ensureLoaded();
  if (ef.dead == ALL_CRYSTALS) return -1;
  EndSpike spikes[END_SPIKE_COUNT];
  getEndSpikes(spikes);
  float best = -1;
  for (int i = 0; i < END_CRYSTAL_COUNT; i ++) {
    if (ef.dead & (1u << i)) continue;
    // A 2x2x2 box standing on the bedrock
    float cx = spikes[i].x + 0.5f, cy = spikes[i].height + 1, cz = spikes[i].z + 0.5f;
    float t = segmentBox(
      x0, y0, z0, dx, dy, dz,
      cx - 1 - margin, cy - margin, cz - 1 - margin,
      cx + 1 + margin, cy + 2 + margin, cz + 1 + margin
    );
    if (t < 0 || (best >= 0 && t >= best)) continue;
    best = t;
    if (entity_id) *entity_id = END_CRYSTAL_ENTITY_ID - i;
  }
  return best;
}

int endCrystalProjectileHit (float x0, float y0, float z0, float dx, float dy, float dz, int shooter) {
  int entity_id;
  if (endCrystalSegmentHit(x0, y0, z0, dx, dy, dz, 0.3f, &entity_id) < 0) return 0;
  return handleCrystalHit(entity_id, shooter);
}

int endCrystalNearest (double x, double y, double z, int *cx, int *cy, int *cz) {
  if (!inEnd()) return -1;
  ensureLoaded();
  EndSpike spikes[END_SPIKE_COUNT];
  getEndSpikes(spikes);
  int best = -1;
  double best_d2 = 0;
  for (int i = 0; i < END_CRYSTAL_COUNT; i ++) {
    if (ef.dead & (1u << i)) continue;
    double dx = spikes[i].x + 0.5 - x, dy = spikes[i].height + 1 - y, dz = spikes[i].z + 0.5 - z;
    double d2 = dx * dx + dy * dy + dz * dz;
    if (best != -1 && d2 >= best_d2) continue;
    best = i;
    best_d2 = d2;
  }
  if (best != -1) {
    if (cx) *cx = spikes[best].x;
    if (cy) *cy = spikes[best].height + 1;
    if (cz) *cz = spikes[best].z;
  }
  return best;
}

void setCrystalBeam (int crystal, int has_target, int tx, int ty, int tz) {
  int i = crystal;
  if (i < 0 || i >= END_CRYSTAL_COUNT) i = END_CRYSTAL_ENTITY_ID - crystal;
  if (i < 0 || i >= END_CRYSTAL_COUNT || !inEnd()) return;
  ensureLoaded();
  uint16_t bit = 1u << i;
  if (ef.dead & bit) return;
  // All beams share one target: a new target moves the others too
  uint16_t send;
  if (has_target) {
    uint8_t moved = ef.beam_x != tx || ef.beam_y != ty || ef.beam_z != tz;
    if ((ef.beam & bit) && !moved) return;
    ef.beam_x = tx;
    ef.beam_y = ty;
    ef.beam_z = tz;
    send = moved ? (ef.beam | bit) : bit;
    ef.beam |= bit;
  } else {
    if (!(ef.beam & bit)) return;
    ef.beam &= ~bit;
    send = bit;
  }
  for (int j = 0; j < END_CRYSTAL_COUNT; j ++) {
    if (!(send & (1u << j))) continue;
    for (int p = 0; p < MAX_PLAYERS; p ++) {
      if (!seesDimension(p, DIM_the_end)) continue;
      sendBeam(player_data[p].client_fd, j);
    }
  }
}

/* --------------------------------------------------------- exit portal */

// Inside the fountain, at its Y: the 20 portal blocks around the pillar
static uint8_t isPortalSpot (int x, int z) {
  int d2 = x * x + z * z;
  return d2 != 0 && d2 <= 6;
}

void activateExitPortal (void) {
  if (!inEnd()) return;
  ensureLoaded();
  int portal_y = getEndPortalY();
  // Vanilla EndPodiumFeature(active) replaces whatever is in the way
  for (int x = -3; x <= 3; x ++) {
    for (int z = -3; z <= 3; z ++) {
      for (int y = portal_y - 1; y <= portal_y + 3; y ++) {
        block_t block = getEndPodiumBlock(x, y, z, portal_y);
        if (block == B_NONE) continue;
        if (y == portal_y && isPortalSpot(x, z)) block = B_end_portal;
        if (getBlockAt(x, y, z) != block) makeBlockChange(x, y, z, block);
      }
    }
  }
  // The dragon egg on top of the pillar
  if (getBlockAt(0, portal_y + 4, 0) != B_dragon_egg) makeBlockChange(0, portal_y + 4, 0, B_dragon_egg);
  ef.flags |= EF_PORTAL_OPEN;
  printf("The exit portal is open\n");
}

void endFightChunkSent (int client_fd, int chunk_x, int chunk_z) {
  // The portal blocks are within 2 blocks of 0, 0: chunks -1 and 0
  if (chunk_x < -1 || chunk_x > 0 || chunk_z < -1 || chunk_z > 0 || !inEnd()) return;
  ensureLoaded();
  if (!(ef.flags & EF_PORTAL_OPEN)) return;
  int portal_y = getEndPortalY();
  for (int x = chunk_x * 16; x < chunk_x * 16 + 16; x ++) {
    if (x < -2 || x > 2) continue;
    for (int z = chunk_z * 16; z < chunk_z * 16 + 16; z ++) {
      if (z < -2 || z > 2 || !isPortalSpot(x, z)) continue;
      if (getBlockAt(x, portal_y, z) != B_end_portal) continue;
      // A change of block makes the client create the block entity
      sc_blockUpdate(client_fd, x, portal_y, z, B_air);
      sc_blockUpdate(client_fd, x, portal_y, z, B_end_portal);
    }
  }
}

/* ----------------------------------------------------------- the win */

// Credits for whoever went through (vanilla)
static void winGame (PlayerData *traveler) {
  int p = traveler - player_data;
  printf("%s entered the exit portal: credits\n", traveler->name);
  ef.won |= 1u << p;
  sendGameEvent(traveler->client_fd, GAME_EVENT_WIN_GAME, 1.0f);
}

int endFightRespawn (PlayerData *player) {
  int p = player - player_data;
  if (p < 0 || p >= MAX_PLAYERS || !(ef.won & (1u << p))) return 0;
  ef.won &= ~(1u << p);
  if (player_dimension[p] == DIM_the_end) {
    printf("%s finished the credits: back to the Overworld\n", player->name);
    // World spawn, or their bed (vanilla)
    int x = 8, y = DIMENSION_FIND_Y, z = 8;
    setDimension(DIM_overworld);
    if (bedRespawn(player)) { x = player->x; y = player->y; z = player->z; }
    setDimension(DIM_the_end);
    switchDimension(player, DIM_overworld, x, y, z);
  }
  return 1;
}

/* ---------------------------------------------------------- hooks */

void endFightPlayerEntered (int client_fd) {
  if (!inEnd()) return;
  ensureLoaded();
  // Spawning ends the credits for them
  PlayerData *player;
  if (!getPlayerData(client_fd, &player)) ef.won &= ~(1u << (player - player_data));
  if (ef.dead == ALL_CRYSTALS) return;
  EndSpike spikes[END_SPIKE_COUNT];
  getEndSpikes(spikes);
  for (int i = 0; i < END_CRYSTAL_COUNT; i ++) {
    if (!(ef.dead & (1u << i))) sendCrystal(client_fd, i, &spikes[i]);
  }
}

void endFightTick (void) {
  if (!inEnd()) return;
  ensureLoaded();

  // The credits end with the connection
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    if ((ef.won & (1u << p)) && player_data[p].client_fd == -1) ef.won &= ~(1u << p);
  }

  // Crystals relight their fire when it's put out (vanilla checks every
  // tick; once a second does)
  if (server_ticks % (uint32_t)TICKS_PER_SECOND == 0 && ef.dead != ALL_CRYSTALS) {
    EndSpike spikes[END_SPIKE_COUNT];
    getEndSpikes(spikes);
    for (int i = 0; i < END_CRYSTAL_COUNT; i ++) {
      if (ef.dead & (1u << i)) continue;
      int x = spikes[i].x, y = spikes[i].height + 1, z = spikes[i].z;
      if (getBlockAt(x, y, z) == B_air) makeBlockChange(x, y, z, B_fire);
    }
  }

  // Players who step into the open exit portal
  if (!(ef.flags & EF_PORTAL_OPEN)) return;
  int portal_y = getEndPortalY();
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    PlayerData *player = &player_data[p];
    if (!seesDimension(p, DIM_the_end) || (player->flags & 0x20) || player->health == 0) continue;
    if (ef.won & (1u << p)) continue;
    if (player->y != portal_y || !isPortalSpot(player->x, player->z)) continue;
    if (getBlockAt(player->x, player->y, player->z) != B_end_portal) continue;
    winGame(player);
    return;
  }
}

int endFightCommand (int client_fd, const char *cmd) {
  // "!endbeam <crystal> [x y z]": points a crystal's beam at a block, or
  // turns it off (for testing setCrystalBeam)
  if (!strncmp(cmd, "!endbeam", 8)) {
    int crystal = -1, x = 0, y = 0, z = 0;
    int n = sscanf(cmd + 8, "%d %d %d %d", &crystal, &x, &y, &z);
    if (n != 1 && n != 4) reply(client_fd, "§7Usage: !endbeam <crystal 0-9> [x y z]");
    else setCrystalBeam(crystal, n == 4, x, y, z);
    return 1;
  }
  if (strncmp(cmd, "!endportal", 10) != 0) return 0;
  if (!inEnd()) {
    reply(client_fd, "§7The exit portal is in the End");
    return 1;
  }
  activateExitPortal();
  char message[64];
  int n = snprintf(message, sizeof(message), "§aOpened the exit portal (%d crystals left)", endCrystalsLeft());
  if (n > (int)sizeof(message) - 1) n = sizeof(message) - 1;
  sc_systemChat(client_fd, message, n);
  return 1;
}

// The dragon (another file) replaces this
__attribute__((weak)) void dragonCrystalDestroyed (int x, int y, int z) {
  (void)x; (void)y; (void)z;
}
