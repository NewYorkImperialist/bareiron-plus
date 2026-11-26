#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "globals.h"
#include "tools.h"
#include "registries.h"
#include "worldgen.h"
#include "procedures.h"
#include "packets.h"
#include "serialize.h"
#include "dimension.h"
#include "worldgen_nether.h"
#include "portal.h"

/*
 * Getting to the Nether, the vanilla way: gravel gives flint (worldgen.c),
 * flint and steel lights fire, buckets carry water and lava, water makes
 * obsidian out of lava sources, and fire in an obsidian frame lights a
 * portal. Standing in it for PORTAL_TRAVEL_SECONDS takes everyone to the
 * other dimension (switchDimension), into the nearest portal there, or a
 * new one built like vanilla's.
 *
 * Portal blocks only ever come from lighting a frame, so they're always
 * block changes: once the destination's changes are loaded (during the
 * switch), its portals are found by going through block_changes.
 */

// Level events (sounds and particles the client plays by itself)
#define LEVEL_EVENT_PORTAL_TRAVEL 1032
#define LEVEL_EVENT_LAVA_FIZZ 1501

// How far a bucket reaches (vanilla: block interaction range in survival)
#define BUCKET_REACH 4.5f

// Ticks in a portal before it takes everyone. Counted in 7 bits.
#define PORTAL_TRAVEL_TICKS ((uint8_t)(PORTAL_TRAVEL_SECONDS * TICKS_PER_SECOND > 127 ? 127 : PORTAL_TRAVEL_SECONDS * TICKS_PER_SECOND))

/*
 * Per player (by player_data slot): ticks spent in a portal (bits 0-6), and
 * PORTAL_MUST_LEAVE: portals don't work for them until they're seen outside
 * of one. Set for everyone at boot and after any dimension change (arrivals
 * are in a portal), and for the dead (respawns are where the group arrived).
 */
#define PORTAL_MUST_LEAVE 0x80
static uint8_t portal_state[MAX_PLAYERS] = { [0 ... MAX_PLAYERS - 1] = PORTAL_MUST_LEAVE };

// Fires that burn out (not on netherrack or magma): seconds left in the low
// 6 bits (0: free slot), the dimension in the top 2
#define FIRE_SLOTS 8
static struct {
  int16_t x, z;
  uint8_t y, timer;
} fires[FIRE_SLOTS];

// The last Use Item On, see noteUseItemOn
static struct {
  int client_fd, sequence;
  uint16_t item;            // Held at the time
  int16_t x, y, z;
  uint8_t face, cx, cy, cz; // Cursor on the block face, in 1/256 blocks
  uint8_t tick;             // Low byte of server_ticks then
} use_on = { .client_fd = -1 };

static uint32_t last_tick = 0xFFFFFFFF;  // server_ticks of the last world update
static uint8_t known_dimension = 0xFF;   // current_dimension as of then

// Block offsets by face (Use Item On order: down, up, north, south, west, east)
static const int8_t face_step[6][3] = {
  { 0, -1, 0 }, { 0, 1, 0 }, { 0, 0, -1 }, { 0, 0, 1 }, { -1, 0, 0 }, { 1, 0, 0 }
};

static uint8_t isPortalBlock (uint8_t block) {
  return block == B_nether_portal || block == B_nether_portal_z;
}

static uint8_t isWaterBlock (uint8_t block) {
  return block >= B_water && block < B_water + 8;
}

static uint8_t isLavaBlock (uint8_t block) {
  return block >= B_lava && block < B_lava + 4;
}

// getBlockAt within the build height: block changes only hold Y 0 to 255
static uint8_t blockAt (int x, int y, int z) {
  if (y < 0) return B_bedrock;
  if (y > 255) return B_air;
  return getBlockAt(x, y, z);
}

// Changes a block (telling everyone) unless it's already that block
static void setBlock (int x, int y, int z, uint8_t block) {
  if (y < 0 || y > 255 || blockAt(x, y, z) == block) return;
  makeBlockChange(x, y, z, block);
}

static void broadcastLevelEvent (int event, int x, int y, int z) {
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (!isInPlayState(player_data[i].client_fd)) continue;
    sc_levelEvent(player_data[i].client_fd, event, x, y, z, 0);
  }
}

/*
 * Portal frames, exactly like vanilla's PortalShape: from the lit spot, go
 * down through empty blocks (air, fire, portal), over to one side of the
 * frame along the bottom row (which needs obsidian under every block), then
 * measure the width to the other side and the height up to a full row of
 * obsidian, with obsidian on both sides of every row. Corners don't matter.
 */

// Blocks a portal can be lit through
static uint8_t isPortalEmpty (uint8_t block) {
  return block == B_air || block == B_fire || block == B_soul_fire || isPortalBlock(block);
}

// Vanilla getDistanceUntilEdgeAboveFrame: how far along dx, dz from x, y, z
// the frame's side is, with obsidian under every block before it (0: none)
static int distanceToFrameSide (int x, int y, int z, int dx, int dz) {
  for (int i = 0; i <= PORTAL_MAX_WIDTH; i ++) {
    uint8_t block = blockAt(x + dx * i, y, z + dz * i);
    if (!isPortalEmpty(block)) return block == B_obsidian ? i : 0;
    if (blockAt(x + dx * i, y - 1, z + dz * i) != B_obsidian) break;
  }
  return 0;
}

uint8_t findPortalFrame (int x, int y, int z, uint8_t axis, PortalFrame *frame) {

  // Vanilla measures the width toward the west (X axis) or south (Z axis)
  int dx = axis ? 0 : -1, dz = axis ? 1 : 0;

  // Bottom of the inside (at most 21 blocks down)
  int min_y = y - PORTAL_MAX_HEIGHT;
  if (min_y < 0) min_y = 0;
  while (y > min_y && isPortalEmpty(blockAt(x, y - 1, z))) y --;

  // Over to the frame on the other side
  int back = distanceToFrameSide(x, y, z, -dx, -dz) - 1;
  if (back < 0) return 0;
  x -= dx * back;
  z -= dz * back;

  int width = distanceToFrameSide(x, y, z, dx, dz);
  if (width < PORTAL_MIN_WIDTH || width > PORTAL_MAX_WIDTH) return 0;

  // Rows with the frame on both sides and only empty blocks in between
  int height, portal_blocks = 0;
  for (height = 0; height < PORTAL_MAX_HEIGHT; height ++) {
    if (blockAt(x - dx, y + height, z - dz) != B_obsidian) break;
    if (blockAt(x + dx * width, y + height, z + dz * width) != B_obsidian) break;
    int j;
    for (j = 0; j < width; j ++) {
      uint8_t block = blockAt(x + dx * j, y + height, z + dz * j);
      if (!isPortalEmpty(block)) break;
      if (isPortalBlock(block)) portal_blocks ++;
    }
    if (j < width) break;
  }
  if (height < PORTAL_MIN_HEIGHT) return 0;

  // A whole row of obsidian on top
  for (int j = 0; j < width; j ++) {
    if (blockAt(x + dx * j, y + height, z + dz * j) != B_obsidian) return 0;
  }

  frame->x = axis ? x : x - (width - 1);
  frame->z = z;
  frame->y = y;
  frame->axis = axis;
  frame->width = width;
  frame->height = height;
  frame->portal_blocks = portal_blocks;
  return 1;

}

static void fillPortal (const PortalFrame *frame) {
  uint8_t block = frame->axis ? B_nether_portal_z : B_nether_portal;
  for (int j = 0; j < frame->width; j ++) {
    for (int i = 0; i < frame->height; i ++) {
      makeBlockChange(frame->x + (frame->axis ? 0 : j), frame->y + i, frame->z + (frame->axis ? j : 0), block);
    }
  }
}

uint8_t lightPortal (int x, int y, int z) {
  // Vanilla has portals only in the Overworld and the Nether, and the fire
  // has to touch obsidian
  if (current_dimension == DIM_the_end) return false;
  uint8_t touching = false;
  for (int i = 0; i < 6 && !touching; i ++) {
    touching = blockAt(x + face_step[i][0], y + face_step[i][1], z + face_step[i][2]) == B_obsidian;
  }
  if (!touching) return false;
  for (uint8_t axis = 0; axis < 2; axis ++) {
    PortalFrame frame;
    if (!findPortalFrame(x, y, z, axis, &frame) || frame.portal_blocks != 0) continue;
    fillPortal(&frame);
    return true;
  }
  return false;
}

// Removes the portal that the portal block at x, y, z belongs to. Portals
// are filled as rectangles, so it's the rectangle of matching portal blocks
// through x, y, z (with a block missing from it, the other neighbors of the
// gap clear the rest).
static void clearPortal (int x, int y, int z, uint8_t block) {
  int ax = block == B_nether_portal, az = !ax;
  int lo = 0, hi = 0, bottom = 0, top = 0;
  while (lo > -PORTAL_MAX_WIDTH && blockAt(x + ax * (lo - 1), y, z + az * (lo - 1)) == block) lo --;
  while (hi < PORTAL_MAX_WIDTH && blockAt(x + ax * (hi + 1), y, z + az * (hi + 1)) == block) hi ++;
  while (bottom > -PORTAL_MAX_HEIGHT && blockAt(x, y + bottom - 1, z) == block) bottom --;
  while (top < PORTAL_MAX_HEIGHT && blockAt(x, y + top + 1, z) == block) top ++;
  for (int j = lo; j <= hi; j ++) {
    for (int i = bottom; i <= top; i ++) {
      int bx = x + ax * j, by = y + i, bz = z + az * j;
      if (blockAt(bx, by, bz) == block) makeBlockChange(bx, by, bz, B_air);
    }
  }
}

void portalBlockBroken (short x, uint8_t y, short z, uint8_t block) {
  if (block != B_obsidian && !isPortalBlock(block)) return;
  // Like vanilla, a portal block notices changes above, below and along its
  // own axis (not in front or behind), and goes out if its frame broke
  for (int i = 0; i < 6; i ++) {
    int nx = x + face_step[i][0], ny = y + face_step[i][1], nz = z + face_step[i][2];
    uint8_t neighbor = blockAt(nx, ny, nz);
    if (!isPortalBlock(neighbor)) continue;
    if (neighbor == B_nether_portal ? face_step[i][2] != 0 : face_step[i][0] != 0) continue;
    clearPortal(nx, ny, nz, neighbor);
  }
}

/*
 * Fire. Vanilla fire on blocks that don't burn forever goes out once it has
 * aged a while; here it burns FIRE_BURN_MIN_SECONDS to FIRE_BURN_MAX_SECONDS.
 * On netherrack and magma (and bedrock in the End) it stays, like soul fire
 * on soul sand and soul soil.
 */

static void burnOut (int i) {
  if (blockAt(fires[i].x, fires[i].y, fires[i].z) == B_fire) {
    makeBlockChange(fires[i].x, fires[i].y, fires[i].z, B_air);
  }
  fires[i].timer = 0;
}

static void trackFire (short x, uint8_t y, short z) {
  // A free slot, or else the fire in this dimension closest to going out
  // (which goes out now)
  int slot = -1;
  for (int i = 0; i < FIRE_SLOTS; i ++) {
    if ((fires[i].timer & 63) == 0) { slot = i; break; }
    if ((fires[i].timer >> 6) != current_dimension) continue;
    if (slot == -1 || (fires[i].timer & 63) < (fires[slot].timer & 63)) slot = i;
  }
  if (slot == -1) slot = 0;
  else if (fires[slot].timer & 63) burnOut(slot);
  uint8_t seconds = FIRE_BURN_MIN_SECONDS + fast_rand() % (FIRE_BURN_MAX_SECONDS - FIRE_BURN_MIN_SECONDS + 1);
  fires[slot].x = x;
  fires[slot].y = y;
  fires[slot].z = z;
  fires[slot].timer = (current_dimension << 6) | (seconds & 63);
}

// Flint and steel lasts 64 uses. Like the tools here, it breaks at random
// (1 in 64 per use) instead of keeping a durability count. Mining with it
// doesn't wear it (vanilla), so this isn't in bumpToolDurability.
static void wearFlintAndSteel (PlayerData *player) {
  if (fast_rand() >= 67108864) return;
  player->inventory_items[player->hotbar] = 0;
  player->inventory_count[player->hotbar] = 0;
  sc_entityEvent(player->client_fd, player->client_fd, 47);
  sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, player->hotbar), 0, 0);
}

void useFlintAndSteel (PlayerData *player, short x, short y, short z, uint8_t face) {

  if (face > 5) return;
  int fx = x + face_step[face][0], fy = y + face_step[face][1], fz = z + face_step[face][2];
  if (fy < 0 || fy > 255) return;

  // Fire only goes into air
  if (blockAt(fx, fy, fz) != B_air) return;

  // In an empty obsidian frame it lights the portal
  if (lightPortal(fx, fy, fz)) {
    wearFlintAndSteel(player);
    return;
  }

  // Elsewhere it needs something solid to burn on
  uint8_t below = blockAt(fx, fy - 1, fz);
  if (isPassableBlock(below)) return;

  uint8_t fire = (below == B_soul_sand || below == B_soul_soil) ? B_soul_fire : B_fire;
  if (makeBlockChange(fx, fy, fz, fire)) return;
  if (fire == B_fire && below != B_netherrack && below != B_magma_block &&
      !(below == B_bedrock && current_dimension == DIM_the_end)) {
    trackFire(fx, fy, fz);
  }
  wearFlintAndSteel(player);

}

/*
 * Buckets. Like vanilla, the client sends a plain Use Item for them (no
 * block), with its rotation, and the server traces the player's view: an
 * empty bucket stops at the first fluid source or solid block, a full one
 * ignores fluids and places its fluid against the face it hits. Positions
 * are whole blocks here, so the eyes are taken to be in the middle of the
 * player's block. When the client's crosshair was on a block, it sends a
 * Use Item On for it right before (one prediction sequence earlier): the
 * point it hit lies on the exact view line, which fixes the start.
 */

void noteUseItemOn (PlayerData *player, int x, int y, int z, uint8_t face, float cursor_x, float cursor_y, float cursor_z, int sequence) {
  float cursor[3] = { cursor_x, cursor_y, cursor_z };
  uint8_t bytes[3];
  for (int i = 0; i < 3; i ++) {
    // (also catches NaN)
    if (!(cursor[i] > 0.0f)) bytes[i] = 0;
    else if (cursor[i] >= 255.0f / 256.0f) bytes[i] = 255;
    else bytes[i] = (uint8_t)(cursor[i] * 256.0f);
  }
  use_on.client_fd = player->client_fd;
  use_on.sequence = sequence;
  use_on.item = player->inventory_items[player->hotbar];
  use_on.tick = (uint8_t)server_ticks;
  use_on.x = x;
  use_on.y = y;
  use_on.z = z;
  use_on.face = face;
  use_on.cx = bytes[0];
  use_on.cy = bytes[1];
  use_on.cz = bytes[2];
}

// sin of an angle in degrees, without libm (the build doesn't link it)
static float sinDegrees (float degrees) {
  // (clients don't wrap their yaw, but nobody turns a million degrees; this
  // also catches NaN)
  if (!(degrees > -1e6f && degrees < 1e6f)) return 0.0f;
  degrees -= 360.0f * (int)(degrees / 360.0f);
  if (degrees >= 180.0f) degrees -= 360.0f;
  else if (degrees < -180.0f) degrees += 360.0f;
  if (degrees > 90.0f) degrees = 180.0f - degrees;
  else if (degrees < -90.0f) degrees = -180.0f - degrees;
  float x = degrees * (3.14159265f / 180.0f), x2 = x * x;
  // Taylor series up to x^9, off by less than 4e-6 within +-90 degrees
  return x * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f * (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f))));
}

static int floorToInt (float v) {
  int i = (int)v;
  return v < (float)i ? i - 1 : i;
}

// Whether the main inventory has an empty slot
static uint8_t hasFreeSlot (PlayerData *player) {
  for (int i = 0; i < 36; i ++) {
    if (player->inventory_count[i] == 0) return true;
  }
  return false;
}

// Steps through the blocks on the ray from o along the unit vector d, up to
// `reach` blocks. Air, fire and fluids are looked through, except fluid
// sources when `sources` is set. Gives the first other block and the face
// the ray entered it through (-1 if it started inside). Returns 1 on a hit.
__attribute__((noinline))
static uint8_t traceBucket (const float o[3], const float d[3], float reach, uint8_t sources, int hit[4]) {
  int pos[3], step[3];
  float next[3], delta[3];
  for (int a = 0; a < 3; a ++) {
    pos[a] = floorToInt(o[a]);
    step[a] = d[a] > 0 ? 1 : -1;
    float ad = d[a] > 0 ? d[a] : -d[a];
    if (ad < 1e-6f) { delta[a] = next[a] = 1e30f; continue; }
    delta[a] = 1.0f / ad;
    next[a] = (d[a] > 0 ? pos[a] + 1 - o[a] : o[a] - pos[a]) * delta[a];
  }
  int entered = -1;
  for (int steps = 0; steps < 32; steps ++) {
    uint8_t block = blockAt(pos[0], pos[1], pos[2]);
    uint8_t through;
    if (isWaterBlock(block) || isLavaBlock(block)) through = !(sources && (block == B_water || block == B_lava));
    else through = block == B_air || block == B_fire || block == B_soul_fire;
    if (!through) {
      hit[0] = pos[0]; hit[1] = pos[1]; hit[2] = pos[2]; hit[3] = entered;
      return true;
    }
    // On to the nearest block boundary
    int a = next[0] <= next[1] ? (next[0] <= next[2] ? 0 : 2) : (next[1] <= next[2] ? 1 : 2);
    if (next[a] > reach) break;
    pos[a] += step[a];
    next[a] += delta[a];
    // Faces: 0/1 bottom/top, 2/3 north/south, 4/5 west/east
    static const int8_t faces[3][2] = { { 5, 4 }, { 1, 0 }, { 3, 2 } };
    entered = faces[a][step[a] > 0];
  }
  return false;
}

uint8_t useBucket (PlayerData *player, float yaw, float pitch, int sequence) {

  uint8_t slot = player->hotbar;
  uint16_t item = player->inventory_items[slot];
  if (player->inventory_count[slot] == 0) return false;
  if (item != I_bucket && item != I_water_bucket && item != I_lava_bucket) return false;

  // Vanilla's view vector
  float cos_pitch = sinDegrees(pitch + 90.0f);
  float d[3] = { -sinDegrees(yaw) * cos_pitch, -sinDegrees(pitch), sinDegrees(yaw + 90.0f) * cos_pitch };
  float o[3] = { player->x + 0.5f, player->y + ((player->flags & 0x04) ? 1.27f : 1.62f), player->z + 0.5f };
  float reach = BUCKET_REACH;

  // The Use Item On sent along with this, if any (see above): one prediction
  // sequence earlier, with the same bucket, just now. (A Use Item On that
  // did something by itself isn't followed by a Use Item, so the next click
  // has the next sequence as well.)
  uint8_t aimed = use_on.client_fd == player->client_fd && use_on.sequence + 1 == sequence &&
    use_on.item == item && (uint8_t)((uint8_t)server_ticks - use_on.tick) <= 2;
  int aim[4] = { use_on.x, use_on.y, use_on.z, use_on.face };
  if (aimed) {
    float h[3] = { use_on.x + use_on.cx / 256.0f, use_on.y + use_on.cy / 256.0f, use_on.z + use_on.cz / 256.0f };
    float t = (h[0] - o[0]) * d[0] + (h[1] - o[1]) * d[1] + (h[2] - o[2]) * d[2];
    if (t > 0.0f && t < BUCKET_REACH + 2.0f) {
      for (int a = 0; a < 3; a ++) o[a] = h[a] - d[a] * t;
      reach = t + 0.01f;
    } else aimed = false;
  }
  use_on.client_fd = -1;

  int hit[4];
  if (item == I_bucket) {

    if (!traceBucket(o, d, reach, true, hit)) goto sync;
    uint8_t block = blockAt(hit[0], hit[1], hit[2]);
    uint16_t filled = block == B_water ? I_water_bucket : (block == B_lava ? I_lava_bucket : 0);
    if (!filled) goto sync;
    // The filled bucket takes the place of the last empty one, or goes in
    // the inventory (if there's no room, nothing happens)
    uint8_t stacked = player->inventory_count[slot] > 1;
    if (stacked && !hasFreeSlot(player)) goto sync;
    if (makeBlockChange(hit[0], hit[1], hit[2], B_air)) goto sync;
    if (stacked) {
      player->inventory_count[slot] --;
      givePlayerItem(player, filled, 1);
    } else player->inventory_items[slot] = filled;
    #ifdef DO_FLUID_FLOW
    // Fluid around flows into the gap, or dries up without its source
    checkFluidUpdate(hit[0], hit[1] + 1, hit[2], blockAt(hit[0], hit[1] + 1, hit[2]));
    for (int i = 2; i < 6; i ++) {
      int nx = hit[0] + face_step[i][0], nz = hit[2] + face_step[i][2];
      checkFluidUpdate(nx, hit[1], nz, blockAt(nx, hit[1], nz));
    }
    #endif

  } else {

    // Where the crosshair was is exactly where vanilla's trace ends
    if (aimed) memcpy(hit, aim, sizeof(hit));
    else if (!traceBucket(o, d, reach, false, hit)) goto sync;
    if (hit[3] < 0 || hit[3] > 5) goto sync;
    int x = hit[0] + face_step[hit[3]][0], y = hit[1] + face_step[hit[3]][1], z = hit[2] + face_step[hit[3]][2];
    if (y < 0 || y > 255 || !isReplaceableBlock(blockAt(x, y, z))) goto sync;
    if (item == I_water_bucket && current_dimension == DIM_the_nether) {
      // Water boils away in the Nether (the client shows the smoke itself)
    } else {
      uint8_t fluid = item == I_water_bucket ? B_water : B_lava;
      if (makeBlockChange(x, y, z, fluid)) goto sync;
      #ifdef DO_FLUID_FLOW
      checkFluidUpdate(x, y, z, fluid);
      #endif
    }
    player->inventory_items[slot] = I_bucket;

  }

sync:
  // The client has already changed the bucket in its hand: confirm or undo
  sc_setContainerSlot(player->client_fd, 0, serverSlotToClientSlot(0, slot), player->inventory_count[slot], player->inventory_items[slot]);
  return true;

}

/*
 * Lava and water, like vanilla: lava with water above it or beside it turns
 * into obsidian if it's a source, cobblestone if it's flowing; lava flowing
 * down into water turns the water into stone. The two never flow into each
 * other (isReplaceableFluid).
 */

static void hardenLava (short x, uint8_t y, short z, uint8_t lava) {
  makeBlockChange(x, y, z, lava == B_lava ? B_obsidian : B_cobblestone);
  broadcastLevelEvent(LEVEL_EVENT_LAVA_FIZZ, x, y, z);
  #ifdef DO_FLUID_FLOW
  // Flowing lava it fed dries up
  for (int i = 2; i < 6; i ++) {
    int nx = x + face_step[i][0], nz = z + face_step[i][2];
    uint8_t block = blockAt(nx, y, nz);
    if (isLavaBlock(block) && block != B_lava) checkFluidUpdate(nx, y, nz, block);
  }
  #endif
}

uint8_t fluidContact (short x, uint8_t y, short z, uint8_t fluid, uint8_t block) {

  if (fluid == B_lava) {
    uint8_t touched = isWaterBlock(blockAt(x, y + 1, z));
    for (int i = 2; i < 6 && !touched; i ++) {
      touched = isWaterBlock(blockAt(x + face_step[i][0], y, z + face_step[i][2]));
    }
    if (touched) {
      hardenLava(x, y, z, block);
      return true;
    }
    if (y > 0 && isWaterBlock(blockAt(x, y - 1, z))) {
      makeBlockChange(x, y - 1, z, B_stone);
      broadcastLevelEvent(LEVEL_EVENT_LAVA_FIZZ, x, y - 1, z);
    }
    return false;
  }

  // Water: lava beside or below hardens
  for (int i = 0; i < 6; i ++) {
    if (i == 1) continue; // Lava above flows into the water instead
    int nx = x + face_step[i][0], ny = y + face_step[i][1], nz = z + face_step[i][2];
    uint8_t neighbor = blockAt(nx, ny, nz);
    if (isLavaBlock(neighbor)) hardenLava(nx, ny, nz, neighbor);
  }
  if (isLavaBlock(blockAt(x, y + 1, z))) {
    makeBlockChange(x, y, z, B_stone);
    broadcastLevelEvent(LEVEL_EVENT_LAVA_FIZZ, x, y, z);
    return true;
  }
  return false;

}

/*
 * Portal trips. The destination's block changes are only loaded during the
 * switch, so the switch goes to where the group last arrived there when
 * that's within the search radius (that's normally the portal), otherwise
 * to a safe spot near the scaled position. Then the nearest portal is
 * looked for, and if there's none, one is built where everyone arrived.
 * Players only get moved again if they aren't in that portal already.
 */

// The portal block nearest to x, y, z, at most `radius` blocks away on X
// and Z, lowest first on ties (vanilla's portal search)
static uint8_t findNearestPortal (int x, int y, int z, int radius, int *ox, int *oy, int *oz) {
  long best = -1;
  for (int i = 0; i < block_changes_count; i ++) {
    uint8_t block = block_changes[i].block;
    if (block == 0xFF) continue;
    #ifdef ALLOW_CHESTS
    // Skip chest contents
    if (block == B_chest) { i += 14; continue; }
    #endif
    if (!isPortalBlock(block)) continue;
    int dx = block_changes[i].x - x, dy = block_changes[i].y - y, dz = block_changes[i].z - z;
    if (dx > radius || dx < -radius || dz > radius || dz < -radius) continue;
    long distance = (long)dx * dx + (long)dy * dy + (long)dz * dz;
    if (best >= 0 && (distance > best || (distance == best && block_changes[i].y >= *oy))) continue;
    best = distance;
    *ox = block_changes[i].x;
    *oy = block_changes[i].y;
    *oz = block_changes[i].z;
  }
  return best >= 0;
}

// Builds a 2 by 3 portal whose inside starts at x, y, z and runs along the
// axis, with an obsidian frame, room to step out on both sides and obsidian
// to stand on there if there's nothing (vanilla's platform)
__attribute__((noinline))
static void buildPortal (int x, int y, int z, uint8_t axis) {
  int ax = !axis, az = axis;
  uint8_t portal = axis ? B_nether_portal_z : B_nether_portal;
  for (int i = -1; i <= 2; i ++) {
    for (int j = -1; j <= 3; j ++) {
      uint8_t frame = i < 0 || i > 1 || j < 0 || j > 2;
      setBlock(x + ax * i, y + j, z + az * i, frame ? B_obsidian : portal);
    }
  }
  for (int side = -1; side <= 1; side += 2) {
    for (int i = 0; i <= 1; i ++) {
      int bx = x + ax * i + az * side, bz = z + az * i + ax * side;
      if (isPassableBlock(blockAt(bx, y - 1, bz))) setBlock(bx, y - 1, bz, B_obsidian);
      for (int j = 0; j <= 2; j ++) setBlock(bx, y + j, bz, B_air);
    }
  }
  // On flash before anyone can arrive here again
  syncJournal();
}

// Puts everyone at the (new) arrival point and tells the players in the game
__attribute__((noinline))
static void movePlayersToArrival () {
  placeAllPlayersAtArrival();
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    PlayerData *player = &player_data[i];
    if (!isInPlayState(player->client_fd)) continue;
    sc_synchronizePlayerPosition(player->client_fd, player->x + 0.5, player->y, player->z + 0.5,
      player->yaw * 180.0f / 127.0f, player->pitch * 90.0f / 127.0f);
    short cx = div_floor(player->x, 16), cz = div_floor(player->z, 16);
    if (cx != player->visited_x[VISITED_HISTORY - 1] || cz != player->visited_z[VISITED_HISTORY - 1]) {
      recenterChunks(player, cx, cz);
    }
  }
  writePlayerDataToDisk();
  writeDimensionState(current_dimension, current_dimension);
}

// The portal sound, and who took everyone along
__attribute__((noinline))
static void announceTrip (PlayerData *leader) {
  char message[64];
  int length = snprintf(message, sizeof(message), "§7%.16s took everyone through the portal", leader->name);
  if (length >= (int)sizeof(message)) length = sizeof(message) - 1;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (!isInPlayState(player_data[i].client_fd)) continue;
    sc_levelEvent(player_data[i].client_fd, LEVEL_EVENT_PORTAL_TRAVEL, 0, 0, 0, 0);
    sc_systemChat(player_data[i].client_fd, message, length);
  }
}

// Ends the trip in the destination: into the nearest portal, or a new one
__attribute__((noinline))
static void arriveThroughPortal (int x, int y, int z, int radius, uint8_t axis) {
  DimensionAnchor *anchor = &dimension_anchor[current_dimension];
  int px, py, pz;
  if (findNearestPortal(x, y, z, radius, &px, &py, &pz)) {
    // Arrive at the bottom of its column
    uint8_t block = blockAt(px, py, pz);
    for (int i = 0; i < PORTAL_MAX_HEIGHT && blockAt(px, py - 1, pz) == block; i ++) py --;
    // Already standing in it (the usual case: the switch went to where the
    // group arrived last time)?
    if (
      blockAt(anchor->x, anchor->y, anchor->z) == block &&
      (block == B_nether_portal ? anchor->z == pz : anchor->x == px) &&
      abs(anchor->x - px) + abs(anchor->z - pz) <= PORTAL_MAX_WIDTH &&
      abs(anchor->y - py) <= PORTAL_MAX_HEIGHT
    ) return;
    *anchor = (DimensionAnchor){ (int16_t)px, (int16_t)pz, (uint8_t)py, true };
  } else {
    // Build one around the spot where everyone arrived. Players next to it
    // may now be in its frame: they all get placed again.
    buildPortal(anchor->x, anchor->y, anchor->z, axis);
  }
  movePlayersToArrival();
}

int travelThroughPortal (PlayerData *leader) {

  // Portals only connect the Overworld and the Nether
  if (current_dimension == DIM_the_end) return 1;
  uint8_t portal = getBlockAt(leader->x, leader->y, leader->z);
  if (!isPortalBlock(portal)) return 1;
  uint8_t target = current_dimension == DIM_overworld ? DIM_the_nether : DIM_overworld;

  // The matching spot: Nether distances are NETHER_SCALE times shorter
  int x, y = leader->y, z, radius;
  if (target == DIM_the_nether) {
    x = div_floor(leader->x, NETHER_SCALE);
    z = div_floor(leader->z, NETHER_SCALE);
    if (y > 120) y = 120; // Below the bedrock roof
    radius = PORTAL_SEARCH_NETHER;
  } else {
    x = leader->x * NETHER_SCALE;
    z = leader->z * NETHER_SCALE;
    if (x > 32000) x = 32000;
    if (x < -32000) x = -32000;
    if (z > 32000) z = 32000;
    if (z < -32000) z = -32000;
    radius = PORTAL_SEARCH_OVERWORLD;
  }

  // Where to switch to: where the group arrived last time, if it's close
  DimensionAnchor *anchor = &dimension_anchor[target];
  int sx = x, sy = DIMENSION_FIND_Y, sz = z;
  if (anchor->set && abs(anchor->x - x) <= radius && abs(anchor->z - z) <= radius) {
    sx = anchor->x;
    sy = anchor->y;
    sz = anchor->z;
  } else if (target == DIM_the_nether && !findNetherArrival(x, z, &sx, &sy, &sz)) {
    // A new Nether portal goes within 16 blocks of the spot, like vanilla's
    // (so the way back finds the portal it came from), on ground the
    // terrain has there. Over the lava sea, it's built on a platform at
    // the height vanilla picks.
    sx = x;
    sz = z;
    sy = y < 70 ? 70 : (y > 118 ? 118 : y);
  }

  printf("%.16s used a portal to dimension %d (target %d %d %d)\n", leader->name, target, x, y, z);
  if (switchDimension(target, sx, sy, sz, leader)) return 1;

  arriveThroughPortal(x, y, z, radius, portal == B_nether_portal_z);

  // Everyone arrived in or next to a portal: it doesn't work for them
  // until they step out
  memset(portal_state, PORTAL_MUST_LEAVE, sizeof(portal_state));
  known_dimension = current_dimension;
  announceTrip(leader);
  return 0;

}

// Once per server tick, for the whole world
static void tickWorld () {
  // A dimension change (also with !dim) puts everyone somewhere new, maybe
  // in a portal: nobody's portal works until they step out
  if (known_dimension != current_dimension) {
    if (known_dimension != 0xFF) memset(portal_state, PORTAL_MUST_LEAVE, sizeof(portal_state));
    known_dimension = current_dimension;
  }
  // Fires burn down, once per second
  if (server_ticks % (uint32_t)TICKS_PER_SECOND != 0) return;
  for (int i = 0; i < FIRE_SLOTS; i ++) {
    if ((fires[i].timer & 63) == 0 || (fires[i].timer >> 6) != current_dimension) continue;
    fires[i].timer --;
    if ((fires[i].timer & 63) == 0) burnOut(i);
  }
}

uint8_t tickPlayerPortal (PlayerData *player) {

  if (last_tick != server_ticks) {
    last_tick = server_ticks;
    tickWorld();
  }

  int p = player - player_data;
  uint8_t feet = getBlockAt(player->x, player->y, player->z);

  if (player->health == 0) {
    // The dead come back where the group arrived, which may be a portal
    portal_state[p] = PORTAL_MUST_LEAVE;
  } else if (!isPortalBlock(feet)) {
    // Out of portals: they work again, and time spent in one wears off
    // four times as fast as it builds up (vanilla)
    uint8_t ticks = portal_state[p] & 0x7F;
    portal_state[p] = ticks > 4 ? ticks - 4 : 0;
  } else if (!(portal_state[p] & PORTAL_MUST_LEAVE)) {
    portal_state[p] ++;
    if (portal_state[p] >= PORTAL_TRAVEL_TICKS) {
      if (travelThroughPortal(player) == 0) return true;
      portal_state[p] = 0;
    }
  }

  // Burning in fire, once per second (vanilla: 1 health point every half
  // second, 2 in soul fire)
  if (server_ticks % (uint32_t)TICKS_PER_SECOND == 0 && (feet == B_fire || feet == B_soul_fire)) {
    hurtEntity(player->client_fd, -1, D_in_fire, feet == B_soul_fire ? 4 : 2);
  }

  return player->client_fd == -1;

}
