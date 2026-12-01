/*
 * The way to the End (see include/stronghold.h): strongholds with their
 * portal rooms, eyes of ender that fly toward them, filling the frames and
 * End portal travel.
 *
 * Strongholds follow vanilla's concentric_rings placement (distance 32,
 * spread 3, count 128): 8 rings of 3, 6, 10, 15, 21, 28, 36 and 9, ring m
 * (4 + 6m) * 32 +- 40 chunks out, evenly spread from a random angle per
 * ring (ChunkGeneratorStructureState.generateRingPositions with a Java
 * Random), then moved to a random spot up to 112 blocks away (vanilla's
 * findBiomeHorizontal, which picks uniformly among the matching quarts:
 * here every quart matches). The first ring keeps the positions this
 * server has always used (the same distribution, with a smaller biome
 * shift), so existing worlds keep their strongholds.
 *
 * Each stronghold is then vanilla's own: StrongholdStructure.generatePieces
 * and StrongholdPieces (ow_stronghold.c), with the retry loop that makes
 * sure there's a portal room, moved below sea level the vanilla way (with
 * this world's floor, Y 0 plus bedrock, in place of vanilla's -64). The
 * assembled piece list is cached (strongholdGet) and blocks are worked out
 * from it for whatever is asked: a chunk section, a column, one block.
 * Like vanilla, the walls of the rooms (generateBox with alwaysReplace)
 * only replace blocks that aren't air, so caves leave holes in them.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "globals.h"
#include "tools.h"
#include "varnum.h"
#include "registries.h"
#include "worldgen.h"
#include "procedures.h"
#include "packets.h"
#include "dimension.h"
#include "stronghold.h"
#include "ow_stronghold.h"
#include "ow_stronghold_blocks.h"
#include "worldstruct.h"
#include "jrand.h"
#include "drops.h"
#include "serialize.h"

#define STRONGHOLD_COUNT 128
#define STRONGHOLD_RINGS 8
// moveBelowSeaLevel's world floor: the bottom of a stronghold stays 2 above
// it (vanilla uses the world's minimum Y, -64)
#define SH_WORLD_MIN_Y 6
// Pieces stay within 112 blocks of the start piece's corner (vanilla's
// generateAndAddPiece), plus their own size
#define SH_REACH (112 + 16)
// Above this, no stronghold (moveBelowSeaLevel puts the top at Y 52 at most,
// or right above the floor for one taller than 46 blocks: under Y 90)
#define SH_TOP_Y 128

// Level events and sounds (notchian/generated/reports/registries.json)
#define LEVEL_EVENT_END_PORTAL_SPAWN 1038
#define LEVEL_EVENT_FRAME_FILL 1503
#define LEVEL_EVENT_EYE_BREAK 2003
#define SOUND_ENDER_EYE_DEATH 508
#define SOUND_ENDER_EYE_LAUNCH 509
#define SOUND_CATEGORY_NEUTRAL 6
#define ENTITY_EYE_OF_ENDER 48

// Vanilla EyeOfEnder: lives 80 ticks (20 per second), aims 12 blocks
// ahead and 8 up while the target is farther than that
#define EYE_LIFE_TICKS 80
#define EYE_AIM_DISTANCE 12.0f
#define EYE_AIM_HEIGHT 8.0f
// Vanilla ticks per server tick
#define EYE_STEPS (20.0f / TICKS_PER_SECOND >= 1.5f ? (int)(20.0f / TICKS_PER_SECOND + 0.5f) : 1)

#define NO_BLOCK B_NONE

/* -------------------------------------------------------- placement */

// sin(k * pi / 192) * 32767 for k = 0 to 96: a quarter turn in 96 steps
static const int16_t quarter_sine[97] = {
  0, 536, 1072, 1608, 2143, 2678, 3212, 3745, 4277, 4808, 5338, 5866, 6393,
  6917, 7441, 7962, 8481, 8997, 9512, 10024, 10533, 11039, 11542, 12042,
  12539, 13033, 13523, 14010, 14492, 14971, 15446, 15917, 16383, 16846,
  17303, 17756, 18204, 18648, 19086, 19519, 19947, 20370, 20787, 21199,
  21605, 22005, 22399, 22788, 23170, 23546, 23915, 24279, 24636, 24986,
  25329, 25666, 25996, 26319, 26635, 26943, 27245, 27539, 27826, 28105,
  28377, 28641, 28898, 29147, 29388, 29621, 29846, 30064, 30273, 30474,
  30667, 30852, 31028, 31196, 31356, 31507, 31650, 31785, 31911, 32028,
  32137, 32238, 32329, 32412, 32487, 32552, 32609, 32657, 32697, 32728,
  32749, 32763, 32767
};

// Sine of an angle in 384ths of a turn, times 32767
static int sineSteps (int a) {
  a = mod_abs(a, 384);
  int r = a % 96;
  switch (a / 96) {
    case 0: return quarter_sine[r];
    case 1: return quarter_sine[96 - r];
    case 2: return -quarter_sine[r];
    default: return -quarter_sine[96 - r];
  }
}

static uint64_t ringSeed () {
  return splitmix64(((uint64_t)world_seed << 20) ^ 0x5354524F4E47ull);
}

// The 64-bit seed vanilla's structure random starts from
static int64_t strongholdSeed () {
  return (int64_t)splitmix64(ringSeed() ^ 0x5348u);
}

// Stronghold i's start chunk
static void strongholdChunk (int i, int *chunk_x, int *chunk_z) {
  uint64_t base = ringSeed();
  uint64_t h = splitmix64(base + 1 + i);
  // Evenly spread around the ring from a random start
  int angle = (int)(base % 384) + i * 128;
  // 128 + (r - 0.5) * 80 chunks out (vanilla: 4 * distance + spread)
  int64_t dist = 88 * 256 + (int64_t)(((h & 0xFFFF) * (80 * 256)) >> 16); // 1/256 chunks
  int64_t cx = (int64_t)sineSteps(angle + 96) * dist;
  int64_t cz = (int64_t)sineSteps(angle) * dist;
  *chunk_x = (int)((cx + (1 << 22)) >> 23);
  *chunk_z = (int)((cz + (1 << 22)) >> 23);
  // Vanilla moves it to a preferred biome nearby
  *chunk_x += (int)((h >> 16) % 7) - 3;
  *chunk_z += (int)((h >> 24) % 7) - 3;
}

// The first stronghold of each ring (and the count, at the end)
static const uint8_t ring_first[STRONGHOLD_RINGS + 1] = { 0, 3, 9, 19, 34, 55, 83, 119, 128 };

// LegacyRandomSource.nextDouble
static double jrNextDouble (JRand *r) {
  int64_t hi = jrNext(r, 26), lo = jrNext(r, 27);
  return (double)((hi << 27) + lo) * (1.0 / 9007199254740992.0);
}

// The start chunks, worked out once per world seed (512 bytes)
static struct { uint32_t seed; uint8_t valid; int16_t cx[STRONGHOLD_COUNT], cz[STRONGHOLD_COUNT]; } sh_pos;

static void computeStrongholds () {
  JRand r;
  jrSetSeed(&r, (int64_t)ringSeed());
  double angle = jrNextDouble(&r) * M_PI * 2.0;
  int spread = 3, in_circle = 0, circle = 0;
  for (int n = 0; n < STRONGHOLD_COUNT; n ++) {
    double dist = (double)(4 * 32 + 32 * circle * 6) + (jrNextDouble(&r) - 0.5) * (32 * 2.5);
    // Math.round(cos(angle) * dist). Single-precision trig (the double
    // versions would add ~3.5 KB of flash): within a thousandth of a chunk
    // of vanilla's, so a start chunk can differ only when that lands on .5
    double turns = angle * (1.0 / (2.0 * M_PI));
    float a = (float)((turns - floor(turns)) * (2.0 * M_PI));
    int ix = (int)floor((double)cosf(a) * dist + 0.5);
    int iz = (int)floor((double)sinf(a) * dist + 0.5);
    // randomSource.fork(), then findBiomeHorizontal(radius 112) around the
    // middle of that chunk: a uniform pick among 57 x 57 quarts
    JRand biome;
    jrSetSeed(&biome, jrNextLong(&r));
    int pick = jrNextInt(&biome, 57 * 57);
    int qx = ix * 4 + 2 + pick % 57 - 28, qz = iz * 4 + 2 + pick / 57 - 28;
    if (n < 3) strongholdChunk(n, &ix, &iz);
    else { ix = qx >> 2; iz = qz >> 2; }
    sh_pos.cx[n] = (int16_t)ix; sh_pos.cz[n] = (int16_t)iz;
    angle += M_PI * 2.0 / spread;
    if (++ in_circle == spread) {
      circle ++;
      in_circle = 0;
      spread += 2 * spread / (circle + 1);
      if (spread > STRONGHOLD_COUNT - n) spread = STRONGHOLD_COUNT - n;
      angle += jrNextDouble(&r) * M_PI * 2.0;
    }
  }
}

static void startChunk (int i, int *cx, int *cz) {
  if (!sh_pos.valid || sh_pos.seed != world_seed) {
    computeStrongholds();
    sh_pos.seed = world_seed;
    sh_pos.valid = 1;
  }
  *cx = sh_pos.cx[i]; *cz = sh_pos.cz[i];
}

// Bit m set: ring m's strongholds may reach the block box x0..x1, z0..z1
// (ring m's starts are (128 + 192m) +- 40 chunks out, plus up to 11
// chunks of biome shift, plus the pieces' reach)
#define RING_LO(m) ((int64_t)(128 + 192 * (m) - 40 - 11) * 16 - SH_REACH - 32)
#define RING_HI(m) ((int64_t)(128 + 192 * (m) + 40 + 11) * 16 + SH_REACH + 32)
#define RING_SQ(v) ((v) * (v))
static const int64_t ring_lo2[STRONGHOLD_RINGS] = {
  RING_SQ(RING_LO(0)), RING_SQ(RING_LO(1)), RING_SQ(RING_LO(2)), RING_SQ(RING_LO(3)),
  RING_SQ(RING_LO(4)), RING_SQ(RING_LO(5)), RING_SQ(RING_LO(6)), RING_SQ(RING_LO(7))
};
static const int64_t ring_hi2[STRONGHOLD_RINGS] = {
  RING_SQ(RING_HI(0)), RING_SQ(RING_HI(1)), RING_SQ(RING_HI(2)), RING_SQ(RING_HI(3)),
  RING_SQ(RING_HI(4)), RING_SQ(RING_HI(5)), RING_SQ(RING_HI(6)), RING_SQ(RING_HI(7))
};
static uint8_t ringsNear (int x0, int z0, int x1, int z1) {
  int64_t nx = x0 > 0 ? x0 : x1 < 0 ? -x1 : 0, nz = z0 > 0 ? z0 : z1 < 0 ? -z1 : 0;
  int64_t fx = abs(x0) > abs(x1) ? abs(x0) : abs(x1), fz = abs(z0) > abs(z1) ? abs(z0) : abs(z1);
  int64_t near2 = nx * nx + nz * nz, far2 = fx * fx + fz * fz;
  uint8_t mask = 0;
  for (int m = 0; m < STRONGHOLD_RINGS && far2 >= ring_lo2[m]; m ++) {
    if (near2 <= ring_hi2[m]) mask |= 1 << m;
  }
  return mask;
}

// Runs the loop body for each stronghold i whose ring may reach the box
#define FOR_NEAR_STRONGHOLDS(i, x0, z0, x1, z1) \
  for (uint8_t _rings = ringsNear(x0, z0, x1, z1), _m = 0; _m < STRONGHOLD_RINGS; _m ++) \
    if (_rings & (1 << _m)) for (int i = ring_first[_m]; i < ring_first[_m + 1]; i ++)

// Whether stronghold i can reach the box x0..x1, y0..y1, z0..z1, without
// assembling it
static uint8_t mayReach (int i, int x0, int y0, int z0, int x1, int y1, int z1) {
  int cx, cz;
  startChunk(i, &cx, &cz);
  int sx = cx * 16 + 2, sz = cz * 16 + 2;
  return x1 >= sx - SH_REACH && x0 <= sx + SH_REACH && z1 >= sz - SH_REACH && z0 <= sz + SH_REACH &&
         y1 >= SH_WORLD_MIN_Y && y0 <= SH_TOP_Y;
}

// Strongholds are assembled into the shared structure cache (with the
// Nether's structures and the Overworld's villages and mineshafts), keyed by
// their index
void strongholdAssemble (int i, SHStronghold *s) {
  int cx, cz;
  startChunk(i, &cx, &cz);
  shAssemble(strongholdSeed(), cx, cz, SH_WORLD_MIN_Y, s);
}

const SHStronghold *strongholdGet (int i) {
  return (const SHStronghold *)sharedStructSlot(NS_OW_STRONGHOLD, i, 0, 0);
}

uint8_t isInsideStronghold (int x, int y, int z) {
  for (int i = 0; i < STRONGHOLD_COUNT; i ++) {
    if (mayReach(i, x, y, z, x, y, z) && shInsidePiece(strongholdGet(i), x, y, z)) return 1;
  }
  return 0;
}

/* --------------------------------------------------------- the blocks */

static const block_t sh_blocks[SH_STATE_COUNT] = STRONGHOLD_BLOCKS;

// isAir: what generateBox(alwaysReplace = true) leaves alone
static inline uint8_t isAirBlock (block_t b) {
  return b == B_air;
}

// Where stronghold blocks go: a chunk section, or a column run out[y - y0]
typedef struct {
  int x0, y0, z0;
  block_t *out;
  uint8_t column;
} SHTarget;

static void putStronghold (void *ctx, int x, int y, int z, uint8_t st, uint8_t ifSolid) {
  SHTarget *t = (SHTarget *)ctx;
  block_t *b;
  if (t->column) b = &t->out[y - t->y0];
  else {
    // Each run of 8 blocks is stored in reverse (see buildChunkSection)
    unsigned address = (unsigned)((x - t->x0) + ((z - t->z0) << 4) + ((y - t->y0) << 8));
    b = &t->out[(address & ~7u) | (7u - (address & 7u))];
  }
  if (ifSolid && isAirBlock(*b)) return;
  *b = sh_blocks[st];
}

block_t strongholdOverlay (int x, int y, int z, block_t terrain) {
  if (current_dimension != DIM_overworld || y < SH_WORLD_MIN_Y || y > SH_TOP_Y) return terrain;
  FOR_NEAR_STRONGHOLDS(i, x, z, x, z) {
    if (!mayReach(i, x, y, z, x, y, z)) continue;
    SHTarget t = { x, y, z, &terrain, 1 };
    shRender(strongholdGet(i), x, y, z, x, y, z, putStronghold, &t);
  }
  return terrain;
}

void strongholdOverlayColumn (int x, int z, int y0, int n, block_t *out) {
  if (current_dimension != DIM_overworld) return;
  int a = y0 > SH_WORLD_MIN_Y ? y0 : SH_WORLD_MIN_Y, b = y0 + n - 1 < SH_TOP_Y ? y0 + n - 1 : SH_TOP_Y;
  if (a > b) return;
  FOR_NEAR_STRONGHOLDS(i, x, z, x, z) {
    if (!mayReach(i, x, a, z, x, b, z)) continue;
    SHTarget t = { x, y0, z, out, 1 };
    shRender(strongholdGet(i), x, a, z, x, b, z, putStronghold, &t);
  }
}

void applyStrongholdSection (int cx, int cy, int cz) {
  if (current_dimension != DIM_overworld) return;
  FOR_NEAR_STRONGHOLDS(i, cx, cz, cx + 15, cz + 15) {
    if (!mayReach(i, cx, cy, cz, cx + 15, cy + 15, cz + 15)) continue;
    SHTarget t = { cx, cy, cz, chunk_section, 0 };
    shRender(strongholdGet(i), cx, cy, cz, cx + 15, cy + 15, cz + 15, putStronghold, &t);
  }
}

int strongholdChests (int x0, int z0, int32_t (*out)[3], uint8_t *loot, int max) {
  if (current_dimension != DIM_overworld) return 0;
  int n = 0;
  FOR_NEAR_STRONGHOLDS(i, x0, z0, x0 + 15, z0 + 15) {
    if (n >= max) break;
    if (!mayReach(i, x0, SH_WORLD_MIN_Y, z0, x0 + 15, SH_TOP_Y, z0 + 15)) continue;
    n += shChests(strongholdGet(i), x0, z0, x0 + 15, z0 + 15, out + n, loot + n, max - n);
  }
  return n;
}

uint8_t strongholdChestLoot (int x, int y, int z) {
  int32_t pos[8][3];
  uint8_t loot[8];
  int n = strongholdChests(x & ~15, z & ~15, pos, loot, 8);
  for (int k = 0; k < n; k ++) if (pos[k][0] == x && pos[k][1] == y && pos[k][2] == z) return loot[k];
  return 0;
}

// The stronghold nearest to x, z the way vanilla's
// getNearestGeneratedStructure measures it: to the middle of its start chunk
static int nearestStronghold (int x, int z) {
  int64_t best = -1;
  int bi = 0;
  for (int i = 0; i < STRONGHOLD_COUNT; i ++) {
    int cx, cz;
    startChunk(i, &cx, &cz);
    int64_t dx = cx * 16 + 8 - x, dz = cz * 16 + 8 - z;
    int64_t d = dx * dx + dz * dz;
    if (best >= 0 && d >= best) continue;
    best = d;
    bi = i;
  }
  return bi;
}

int findNearestStronghold (int x, int z, int *ox, int *oy, int *oz) {
  int bi = nearestStronghold(x, z);
  // The middle of its portal (the stronghold always has one)
  SHPortalRoom r;
  const SHStronghold *s = strongholdGet(bi);
  if (!shPortalRoom(s, &r)) {
    int cx, cz;
    startChunk(bi, &cx, &cz);
    *ox = cx * 16 + 2; *oy = s->bb[1]; *oz = cz * 16 + 2;
    return 1;
  }
  *ox = r.middle[0];
  *oy = r.middle[1];
  *oz = r.middle[2];
  return 1;
}

/* ------------------------------------------------------- frames */

static uint8_t isEmptyFrame (block_t b) {
  return b == B_end_portal_frame || b == B_end_portal_frame_south || b == B_end_portal_frame_west || b == B_end_portal_frame_east;
}

static uint8_t isFilledFrame (block_t b) {
  return b == B_end_portal_frame_eye || b == B_end_portal_frame_eye_south || b == B_end_portal_frame_eye_west || b == B_end_portal_frame_eye_east;
}

static block_t withEye (block_t b) {
  if (b == B_end_portal_frame_south) return B_end_portal_frame_eye_south;
  if (b == B_end_portal_frame_west) return B_end_portal_frame_eye_west;
  if (b == B_end_portal_frame_east) return B_end_portal_frame_eye_east;
  return B_end_portal_frame_eye;
}

// The 12 places of a ring's frames around its middle, and the eye frame
// facing the middle there (the side at -Z faces south, and so on)
static const int8_t ring_offset[12][2] = {
  { -1, -2 }, { 0, -2 }, { 1, -2 }, { -1, 2 }, { 0, 2 }, { 1, 2 },
  { -2, -1 }, { -2, 0 }, { -2, 1 }, { 2, -1 }, { 2, 0 }, { 2, 1 }
};

static block_t inwardEyeFrame (int k) {
  if (k < 3) return B_end_portal_frame_eye_south;
  if (k < 6) return B_end_portal_frame_eye;
  if (k < 9) return B_end_portal_frame_eye_east;
  return B_end_portal_frame_eye_west;
}

static block_t outwardEyeFrame (int k) {
  if (k < 3) return B_end_portal_frame_eye;
  if (k < 6) return B_end_portal_frame_eye_south;
  if (k < 9) return B_end_portal_frame_eye_west;
  return B_end_portal_frame_eye_east;
}

static void broadcastLevelEvent (int event, int x, int y, int z, uint8_t global) {
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    int fd = player_data[i].client_fd;
    if (!isInPlayState(fd)) continue;
    if (!global) {
      if (seesHere(i)) sc_levelEvent(fd, event, x, y, z, 0);
      continue;
    }
    // World Event, heard everywhere (vanilla globalLevelEvent)
    writeVarInt(fd, 18);
    writeByte(fd, 0x28);
    writeUint32(fd, event);
    writeUint64(fd, (((uint64_t)x & 0x3FFFFFF) << 38) | (((uint64_t)z & 0x3FFFFFF) << 12) | ((uint64_t)y & 0xFFF));
    writeUint32(fd, 0);
    writeByte(fd, true);
  }
}

// A frame at x, y, z just got its eye: if it completes a ring of 12 eyes
// (all facing in, or all out), the portal opens in the middle (vanilla
// EnderEyeItem.useOn)
static void tryOpenPortal (int x, int y, int z) {
  for (int k = 0; k < 12; k ++) {
    int cx = x - ring_offset[k][0], cz = z - ring_offset[k][1];
    uint8_t inward = true, outward = true;
    for (int j = 0; j < 12 && (inward || outward); j ++) {
      block_t b = getBlockAt(cx + ring_offset[j][0], y, cz + ring_offset[j][1]);
      if (b != inwardEyeFrame(j)) inward = false;
      if (b != outwardEyeFrame(j)) outward = false;
    }
    if (!inward && !outward) continue;
    for (int i = -1; i <= 1; i ++) {
      for (int j = -1; j <= 1; j ++) {
        if (getBlockAt(cx + i, y, cz + j) != B_end_portal) makeBlockChange(cx + i, y, cz + j, B_end_portal);
      }
    }
    broadcastLevelEvent(LEVEL_EVENT_END_PORTAL_SPAWN, cx, y, cz, true);
    printf("End portal opened at %d %d %d\n", cx, y, cz);
    return;
  }
}

/* ------------------------------------------------------- eyes */

// An eye in flight: position, velocity (1/8000 block per vanilla tick,
// like Set Entity Velocity), target, vanilla ticks lived, and state
typedef struct {
  float x, y, z;
  int16_t vx, vy, vz;
  float tx, ty, tz;   // exact, so the flight's angle is vanilla's
  uint8_t life;
  uint8_t state; // EYE_ACTIVE, EYE_SURVIVES, thrower's player index << 4
} EnderEye;
#define EYE_ACTIVE 0x01
#define EYE_SURVIVES 0x02

static EnderEye eyes[MAX_ENDER_EYES];
// Each player's exact X and Z (player_data keeps whole blocks)
static float exact_x[MAX_PLAYERS], exact_z[MAX_PLAYERS];

void notePlayerExactPos (PlayerData *player, double x, double z) {
  int i = player - player_data;
  if (i < 0 || i >= MAX_PLAYERS) return;
  exact_x[i] = (float)x; exact_z[i] = (float)z;
}
// The last frame clicked (Use Item On): player index + 1, low byte of
// server_ticks. The Use Item that follows it mustn't throw the eye.
static uint8_t frame_click_player, frame_click_tick;
// Low byte of server_ticks when eyes last moved
static uint8_t eyes_tick;

static int16_t toVelocity (float v) {
  if (v > 4.0f) v = 4.0f;
  if (v < -4.0f) v = -4.0f;
  return (int16_t)lrintf(v * 8000.0f);
}

// Takes one eye of ender from the hand's slot
static void takeEye (PlayerData *player, uint8_t slot) {
  uint8_t count = player->inventory_count[slot];
  if (count == 0) return;
  count --;
  player->inventory_count[slot] = count;
  if (count == 0) player->inventory_items[slot] = 0;
  sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), count, player->inventory_items[slot]);
}

// The eye's flight is over (EyeOfEnder.tick past 80 ticks): 4 times in 5
// it drops as an item where it hovers, otherwise it shatters
static void endEye (int j) {
  EnderEye *eye = &eyes[j];
  if (!(eye->state & EYE_ACTIVE)) return;
  eye->state &= ~EYE_ACTIVE;
  int id = ENDER_EYE_ENTITY_ID - j;
  // Eyes fly in the Overworld (only ticked there): those there see it go
  uint8_t survives = (eye->state & EYE_SURVIVES) != 0;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    int fd = player_data[i].client_fd;
    if (!seesDimension(i, DIM_overworld)) continue;
    {
      sc_entitySoundEffect(fd, SOUND_ENDER_EYE_DEATH, SOUND_CATEGORY_NEUTRAL, id, 1.0f, 1.0f);
      if (!survives) sc_levelEvent(fd, LEVEL_EVENT_EYE_BREAK, (int)floorf(eye->x), (int)floorf(eye->y), (int)floorf(eye->z), 0);
    }
    sc_removeEntity(fd, id);
  }
  if (!survives) return;
  // With every drop slot taken, the thrower gets it back instead (nothing
  // is lost)
  if (!dropItemAt(eye->x, eye->y, eye->z, I_ender_eye, 1)) {
    PlayerData *owner = &player_data[eye->state >> 4];
    if (owner->client_fd != -1) givePlayerItem(owner, I_ender_eye, 1);
  }
}

// One vanilla tick of an eye (EyeOfEnder.tick and updateDeltaMovement)
static void stepEye (EnderEye *eye) {
  float vx = eye->vx / 8000.0f, vy = eye->vy / 8000.0f, vz = eye->vz / 8000.0f;
  float nx = eye->x + vx, ny = eye->y + vy, nz = eye->z + vz;
  float hx = eye->tx - nx, hz = eye->tz - nz;
  float dist = sqrtf(hx * hx + hz * hz);
  float speed = sqrtf(vx * vx + vz * vz);
  speed += 0.0025f * (dist - speed);
  if (dist < 1.0f) {
    speed *= 0.8f;
    vy *= 0.8f;
  }
  float up = eye->y < eye->ty ? 1.0f : -1.0f;
  if (dist > 0.0001f) {
    eye->vx = toVelocity(hx * speed / dist);
    eye->vz = toVelocity(hz * speed / dist);
  } else eye->vx = eye->vz = 0;
  eye->vy = toVelocity(vy + (up - vy) * 0.015f);
  eye->x = nx; eye->y = ny; eye->z = nz;
  eye->life ++;
}

void tickEnderEyes () {
  // Eyes only fly in the Overworld (which is always loaded)
  if (current_dimension != DIM_overworld) return;
  if (eyes_tick == (uint8_t)server_ticks) return;
  eyes_tick = (uint8_t)server_ticks;
  for (int j = 0; j < MAX_ENDER_EYES; j ++) {
    EnderEye *eye = &eyes[j];
    if (!(eye->state & EYE_ACTIVE)) continue;
    for (int s = 0; s < EYE_STEPS && eye->life <= EYE_LIFE_TICKS; s ++) stepEye(eye);
    if (eye->life > EYE_LIFE_TICKS) { endEye(j); continue; }
    int id = ENDER_EYE_ENTITY_ID - j;
    for (int i = 0; i < MAX_PLAYERS; i ++) {
      int fd = player_data[i].client_fd;
      if (!seesHere(i)) continue;
      // Clients move it by its velocity every tick in between
      sc_teleportEntity(fd, id, eye->x, eye->y, eye->z, 0, 0);
      sc_setEntityVelocity(fd, id, eye->vx, eye->vy, eye->vz);
    }
  }
}

// Throws the eye in `slot` toward the nearest stronghold (EnderEyeItem.use)
static void throwEye (PlayerData *player, uint8_t hand, uint8_t slot) {

  // There are no strongholds in the Nether and the End: nothing happens
  if (current_dimension != DIM_overworld) return;

  // A free slot, or the oldest eye makes room
  int j = 0;
  for (int k = 0; k < MAX_ENDER_EYES; k ++) {
    if (!(eyes[k].state & EYE_ACTIVE)) { j = k; break; }
    if (eyes[k].life > eyes[j].life) j = k;
  }
  endEye(j);

  // Vanilla's findNearestMapStructure: the corner of the nearest
  // stronghold's start chunk at Y 0 (near its first staircase, not the
  // portal room)
  int ox, oz, sc_x, sc_z;
  startChunk(nearestStronghold(player->x, player->z), &sc_x, &sc_z);
  ox = sc_x * 16; oz = sc_z * 16;
  // From the middle of the player (they're 1.8 high)
  int pi = player - player_data;
  float sx = player->x + 0.5f, sy = player->y + 0.9f, sz = player->z + 0.5f;
  // The exact spot if it's still in the block the server has for them
  if (floorf(exact_x[pi]) == player->x && floorf(exact_z[pi]) == player->z) { sx = exact_x[pi]; sz = exact_z[pi]; }
  float tx = ox, ty = 0.0f, tz = oz;
  // vanilla signalTo: farther than 12 blocks, aim 12 blocks that way, 8 up
  float dx = tx - sx, dz = tz - sz, d = sqrtf(dx * dx + dz * dz);
  if (d > EYE_AIM_DISTANCE) {
    tx = sx + dx / d * EYE_AIM_DISTANCE;
    tz = sz + dz / d * EYE_AIM_DISTANCE;
    ty = sy + EYE_AIM_HEIGHT;
  }

  EnderEye *eye = &eyes[j];
  eye->x = sx; eye->y = sy; eye->z = sz;
  eye->vx = eye->vy = eye->vz = 0;
  eye->tx = tx;
  eye->ty = ty;
  eye->tz = tz;
  eye->life = 0;
  eye->state = EYE_ACTIVE | ((player - player_data) << 4);
  if (fast_rand() % 5 > 0) eye->state |= EYE_SURVIVES;

  uint8_t uuid[16];
  for (int k = 0; k < 16; k += 4) {
    uint32_t r = fast_rand();
    memcpy(uuid + k, &r, 4);
  }
  // Launch sound, pitch 0.33 to 0.5
  float pitch = 0.33f + (fast_rand() & 0xFFFF) / 65536.0f * 0.17f;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    int fd = player_data[i].client_fd;
    if (!seesHere(i)) continue;
    sc_spawnEntityMoving(fd, ENDER_EYE_ENTITY_ID - j, uuid, ENTITY_EYE_OF_ENDER, sx, sy, sz, 0, 0, 0, 0, 0, 0);
    sc_entitySoundEffect(fd, SOUND_ENDER_EYE_LAUNCH, SOUND_CATEGORY_NEUTRAL, player->client_fd, 1.0f, pitch);
    // The server swings the thrower's arm, for everyone (themselves too)
    sc_entityAnimation(fd, player->client_fd, hand ? 3 : 0);
  }
  if (GAMEMODE != 1) takeEye(player, slot);
  int px, py, pz;
  findNearestStronghold(player->x, player->z, &px, &py, &pz);
  printf("%.16s threw an eye of ender toward %d 0 %d (portal room %d %d %d)\n", player->name, ox, oz, px, py, pz);

}

void useEnderEye (PlayerData *player, uint8_t hand, short x, short y, short z, uint8_t face) {

  uint8_t slot = hand ? 40 : player->hotbar;
  uint8_t index = player - player_data;

  if (face == 255) {
    // Looking at a frame (its Use Item On came first): vanilla does nothing
    if (frame_click_player == index + 1 && (uint8_t)(server_ticks - frame_click_tick) <= 1) return;
    throwEye(player, hand, slot);
    return;
  }

  if (y < 0 || y > 255) return;
  block_t block = getBlockAt(x, y, z);
  if (!isEmptyFrame(block) && !isFilledFrame(block)) return;
  frame_click_player = index + 1;
  frame_click_tick = (uint8_t)server_ticks;
  if (!isEmptyFrame(block)) return;

  // Put the eye in (vanilla EnderEyeItem.useOn)
  makeBlockChange(x, y, z, withEye(block));
  takeEye(player, slot);
  broadcastLevelEvent(LEVEL_EVENT_FRAME_FILL, x, y, z, false);
  tryOpenPortal(x, y, z);

}

/* ------------------------------------------------------- travel */

uint8_t tickPlayerStronghold (PlayerData *player) {

  // End portals in the Overworld take the player to the End, right away
  if (current_dimension != DIM_overworld || player->health == 0) return 0;
  block_t feet = getBlockAt(player->x, player->y, player->z);
  block_t below = player->y > 0 ? getBlockAt(player->x, player->y - 1, player->z) : B_bedrock;
  if (feet != B_end_portal && below != B_end_portal) return 0;

  char name[17];
  memcpy(name, player->name, 16);
  name[16] = 0;
  printf("%s entered an End portal at %d %d %d\n", name, player->x, player->y, player->z);
  int x, y, z;
  getDefaultArrival(DIM_the_end, player->x, player->y, player->z, &x, &y, &z);
  if (switchDimension(player, DIM_the_end, x, y, z)) return 0;
  // Coming back from the End leads to world spawn, like vanilla (and not
  // into this portal again)
  dimension_anchor[DIM_overworld].set = false;
  saveDimensionState(-1);
  return 1;

}
