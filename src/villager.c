/*
 * bareiron+ level 1 (novice) villagers (see include/villager.h).
 *
 * Vanilla 1.21.8 references: Villager.mobInteract, startTrading and
 * updateTrades (two novice offers picked at random from the level 1
 * listings); MerchantMenu (slots 0-1 payment, 2 result, 3-38 the
 * inventory), MerchantContainer.updateSellItem, MerchantOffers.getRecipeFor,
 * MerchantOffer.satisfiedBy and take, MerchantResultSlot.onTake,
 * MerchantMenu.tryMoveItems (selecting a trade fills the payment slots).
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "globals.h"
#include "tools.h"
#include "varnum.h"
#include "registries.h"
#include "packets.h"
#include "procedures.h"
#include "dimension.h"
#include "mobs.h"
#include "worldstruct.h"
#include "villager.h"
#include "villager_data.h"
#include "worldgen.h"

#if MAX_MOBS > 32
  #error "villager.c keeps villager slots in a 32-bit mask"
#endif

// sound_event registry IDs (notchian/generated/reports/registries.json)
#define SOUND_VILLAGER_NO 1539
#define SOUND_VILLAGER_YES 1541
// Villagers are NEUTRAL sounds
#define SOUND_CATEGORY_NEUTRAL 6

// Entity metadata: AgeableMob baby (boolean), AbstractVillager unhappy
// counter (VarInt), Villager villager data (serializer 19: type,
// profession, level as VarInts)
#define META_BABY 16
#define META_UNHAPPY 17
#define META_VILLAGER_DATA 18
#define SER_INT 1
#define SER_BOOLEAN 8
#define SER_VILLAGER_DATA 19

// Mob extra state (mobExtBytes): byte 0 = profession (VP_*, VP_BABY) in the
// low 4 bits, villager type in bits 4-6; byte 1 = spot index in the low 5
// bits, trade seed in the top 3
#define VX_PROF(b) ((b) & 15)
#define VX_TYPE(b) (((b) >> 4) & 7)
#define VX_SPOT(b) ((b) & 31)
#define VX_SEED(b) ((b) >> 5)
#define MAX_SPOTS 32

static const char *const prof_names[VD_NPROFESSIONS] = {
  "none", "armorer", "butcher", "cartographer", "cleric", "farmer", "fisherman", "fletcher",
  "leatherworker", "librarian", "mason", "nitwit", "shepherd", "toolsmith", "weaponsmith"
};
// VillagerType registry IDs by village type (plains, desert, savanna,
// snowy, taiga)
static const uint8_t village_types[5] = { 2, 0, 3, 4, 6 };

// The villager each player trades with (mob index + 1, 0 none) and their
// selected trade (MerchantContainer.selectionHint) plus TS_RESULT: the
// result slot held something at the last update
static uint8_t trade_mob[MAX_PLAYERS];
static uint8_t trade_sel[MAX_PLAYERS];
#define TS_HINT 0x0F
#define TS_RESULT 0x80

// Villages whose villagers were killed: village key, and which spots
static uint32_t dead_key[VILLAGE_DEAD_MEMORY];
static uint32_t dead_mask[VILLAGE_DEAD_MEMORY];
static uint8_t dead_next;

// What spawnVillagers hands villagerSpawned for the mob it spawns
static uint8_t pending_ext[2];

/* ------------------------------------------------------------ helpers */

static uint8_t profOf (int i) { return VX_PROF(*mobExtBytes(i, 0)); }

static uint32_t villageKey (int32_t ax, int32_t az) {
  return ((uint32_t)(ax >> 4) << 16) ^ (uint32_t)(az >> 4) ^ 0x80000000u;
}

static uint8_t angleOf (float dx, float dz) {
  return (uint8_t)(int)floorf(atan2f(-dx, dz) * (128.0f / 3.14159265f) + 0.5f);
}

static uint8_t isLiveVillager (int i) {
  return i >= 0 && i < MAX_MOBS && mob_data[i].type == MOB_VILLAGER && (mob_data[i].data & 31);
}

// A villager's voice: 1.0 +- 0.2, a baby's 1.5 +- 0.2 (getVoicePitch)
static float voicePitch (int i) {
  uint32_t r = fast_rand();
  float base = profOf(i) == VP_BABY ? 1.5f : 1.0f;
  return base + (((r & 0xFF) - ((r >> 8) & 0xFF)) / 256.0f) * 0.2f;
}

static void villagerSound (int i, int sound) {
  float pitch = voicePitch(i);
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    PlayerData *pl = &player_data[p];
    if (!seesDimension(p, mob_dimension[i])) continue;
    int dx = pl->x - mob_data[i].x, dz = pl->z - mob_data[i].z;
    if (dx * dx + dz * dz > 16 * 16) continue;
    sc_entitySoundEffect(pl->client_fd, sound, SOUND_CATEGORY_NEUTRAL, -2 - i, 1.0f, pitch);
  }
}

// The player trading with villager i, or -1
static int traderOf (int i) {
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    if (trade_mob[p] != i + 1) continue;
    // A player who left stops trading
    if (player_data[p].client_fd == -1) { trade_mob[p] = 0; continue; }
    return p;
  }
  return -1;
}

/* ------------------------------------------------------------ offers */

// The villager's offers (Villager.updateTrades: two of its profession's
// level 1 listings, different ones, in the order picked). The pick comes
// from the world seed, its village's trade seed, spot and profession, so a
// villager that comes back has the same offers.
static int villagerOffers (int i, const VDTrade **out) {
  uint8_t prof = profOf(i);
  if (prof >= VD_NPROFESSIONS) return 0;
  int first = vd_prof_first[prof], n = vd_prof_first[prof + 1] - first;
  if (n <= 0) return 0;
  uint32_t h = world_seed ^ ((uint32_t)*mobExtBytes(i, 1) << 8) ^ ((uint32_t)prof << 20) ^ 0x5A17C0DEu;
  h ^= h >> 16; h *= 0x7FEB352Du; h ^= h >> 15; h *= 0x846CA68Bu; h ^= h >> 16;
  int a = h % n;
  out[0] = &vd_trades[first + a];
  if (n == 1) return 1;
  int b = (h >> 8) % (n - 1);
  if (b >= a) b ++;
  out[1] = &vd_trades[first + b];
  return 2;
}

// MerchantOffer.satisfiedBy
static uint8_t satisfied (const VDTrade *t, uint16_t ai, uint8_t ac, uint16_t bi, uint8_t bc) {
  if (ac == 0 || ai != t->a_item || ac < t->a_count) return false;
  if (!t->b_item) return bc == 0;
  return bc != 0 && bi == t->b_item && bc >= t->b_count;
}

// MerchantOffers.getRecipeFor (a hint of 0 means none, like vanilla's)
static const VDTrade *recipeFor (const VDTrade **offers, int n, int hint, uint16_t ai, uint8_t ac, uint16_t bi, uint8_t bc) {
  if (hint > 0 && hint < n) return satisfied(offers[hint], ai, ac, bi, bc) ? offers[hint] : NULL;
  for (int k = 0; k < n; k ++) if (satisfied(offers[k], ai, ac, bi, bc)) return offers[k];
  return NULL;
}

// MerchantContainer.updateSellItem: the offer the payment slots make
static const VDTrade *activeOffer (PlayerData *player) {
  int p = player - player_data;
  if (!trade_mob[p]) return NULL;
  const VDTrade *offers[2];
  int n = villagerOffers(trade_mob[p] - 1, offers);
  uint16_t i0 = player->craft_count[0] ? player->craft_items[0] : 0, i1 = player->craft_count[1] ? player->craft_items[1] : 0;
  uint8_t c0 = i0 ? player->craft_count[0] : 0, c1 = i1 ? player->craft_count[1] : 0;
  uint16_t ai = i0, bi = i1;
  uint8_t ac = c0, bc = c1;
  if (c0 == 0) { ai = i1; ac = c1; bi = 0; bc = 0; }
  if (ac == 0) return NULL;
  int hint = trade_sel[p] & TS_HINT;
  const VDTrade *t = recipeFor(offers, n, hint, ai, ac, bi, bc);
  if (t == NULL) t = recipeFor(offers, n, hint, bi, bc, ai, ac);
  return t;
}

/* ------------------------------------------------------------ packets */

// Set Entity Metadata: villager data (type, profession, level 1), and
// baby for babies
static void sendVillagerData (int client_fd, int i) {
  uint8_t b0 = *mobExtBytes(i, 0);
  uint8_t prof = VX_PROF(b0), baby = prof == VP_BABY;
  if (baby) prof = VP_NONE;
  int id = -2 - i;
  writeVarInt(client_fd, 1 + sizeVarInt(id) + 5 + (baby ? 3 : 0) + 1);
  writeByte(client_fd, 0x5C);
  writeVarInt(client_fd, id);
  writeByte(client_fd, META_VILLAGER_DATA);
  writeByte(client_fd, SER_VILLAGER_DATA);
  writeByte(client_fd, village_types[VX_TYPE(b0) % 5]);
  writeByte(client_fd, prof);
  writeByte(client_fd, 1);
  if (baby) {
    writeByte(client_fd, META_BABY);
    writeByte(client_fd, SER_BOOLEAN);
    writeByte(client_fd, 1);
  }
  writeByte(client_fd, 0xFF);
}

// Open Screen for the merchant menu, titled like vanilla (the villager's
// name, "entity.minecraft.villager.<profession>"; the client adds " -
// Novice")
static void sendOpenMerchant (int client_fd, uint8_t prof) {
  char key[48] = "entity.minecraft.villager.";
  strcat(key, prof_names[prof]);
  uint16_t len = (uint16_t)strlen(key);
  writeVarInt(client_fd, 1 + 1 + 1 + 1 + (1 + 2 + 9 + 2 + len) + 1);
  writeByte(client_fd, 0x34);
  writeVarInt(client_fd, WINDOW_MERCHANT);
  writeVarInt(client_fd, WINDOW_MERCHANT);
  // A text component as network NBT: { translate: key }
  writeByte(client_fd, 10);
  writeByte(client_fd, 8);
  writeUint16(client_fd, 9);
  send_all(client_fd, "translate", 9);
  writeUint16(client_fd, len);
  send_all(client_fd, key, len);
  writeByte(client_fd, 0);
}

// Merchant Offers: the offers, level 1 (Novice), no XP yet, progress bar
// shown, can restock (vanilla villagers send true)
static void sendOffers (int client_fd, const VDTrade **offers, int n) {
  int size = 1 + sizeVarInt(WINDOW_MERCHANT) + sizeVarInt(n) + 1 + 1 + 2;
  for (int k = 0; k < n; k ++) {
    const VDTrade *t = offers[k];
    size += sizeVarInt(t->a_item) + sizeVarInt(t->a_count) + 1;
    size += sizeVarInt(t->out_count) + sizeVarInt(t->out_item) + 2;
    size += 1 + (t->b_item ? sizeVarInt(t->b_item) + sizeVarInt(t->b_count) + 1 : 0);
    size += 1 + 4 * 4 + 4 + 4;
  }
  writeVarInt(client_fd, size);
  writeByte(client_fd, 0x2D);
  writeVarInt(client_fd, WINDOW_MERCHANT);
  writeVarInt(client_fd, n);
  for (int k = 0; k < n; k ++) {
    const VDTrade *t = offers[k];
    // Cost A: item, count, no component predicates
    writeVarInt(client_fd, t->a_item);
    writeVarInt(client_fd, t->a_count);
    writeVarInt(client_fd, 0);
    // Result: an item stack without components
    writeVarInt(client_fd, t->out_count);
    writeVarInt(client_fd, t->out_item);
    writeVarInt(client_fd, 0);
    writeVarInt(client_fd, 0);
    // Cost B, optional
    writeByte(client_fd, t->b_item ? 1 : 0);
    if (t->b_item) {
      writeVarInt(client_fd, t->b_item);
      writeVarInt(client_fd, t->b_count);
      writeVarInt(client_fd, 0);
    }
    writeByte(client_fd, 0);          // out of stock
    writeUint32(client_fd, 0);        // uses
    writeUint32(client_fd, t->max_uses);
    writeUint32(client_fd, t->xp);
    writeUint32(client_fd, 0);        // special price
    writeFloat(client_fd, t->mult / 100.0f);
    writeUint32(client_fd, 0);        // demand
  }
  writeVarInt(client_fd, 1);  // villager level
  writeVarInt(client_fd, 0);  // villager XP
  writeByte(client_fd, 1);    // show progress
  writeByte(client_fd, 1);    // can restock
}

/* ------------------------------------------------------------ spawning */

void villagerSpawned (int i) {
  uint8_t *b0 = mobExtBytes(i, 0), *b1 = mobExtBytes(i, 1);
  *b0 = pending_ext[0];
  *b1 = pending_ext[1];
  // Nobody trades with a villager that just arrived (a trade with the
  // slot's last villager may be left over from a dimension change)
  for (int p = 0; p < MAX_PLAYERS; p ++) if (trade_mob[p] == i + 1) { trade_mob[p] = 0; trade_sel[p] = 0; }
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    if (!seesDimension(p, mob_dimension[i])) continue;
    sendVillagerData(player_data[p].client_fd, i);
  }
}

void sendVillagerMeta (int client_fd, int i) {
  sendVillagerData(client_fd, i);
}

// Frees the slot of an animal no player is near (more than
// VILLAGER_EVICT_RANGE blocks away on some axis from all of them): the
// mob slots are shared, and animals out of everyone's view would
// otherwise keep villagers from appearing. Returns whether it did.
static uint8_t freeFarAnimal (void) {
  for (int j = 0; j < MAX_MOBS; j ++) {
    if (!isPassiveMob(mob_data[j].type) || !(mob_data[j].data & 31)) continue;
    uint8_t near = false;
    for (int p = 0; p < MAX_PLAYERS && !near; p ++) {
      PlayerData *pl = &player_data[p];
      if (pl->client_fd == -1) continue;
      near = abs(pl->x - mob_data[j].x) <= VILLAGER_EVICT_RANGE && abs(pl->z - mob_data[j].z) <= VILLAGER_EVICT_RANGE;
    }
    if (near) continue;
    removeMob(j);
    return true;
  }
  return false;
}

static uint32_t deadSpots (uint32_t key) {
  for (int k = 0; k < VILLAGE_DEAD_MEMORY; k ++) if (dead_key[k] == key) return dead_mask[k];
  return 0;
}

void spawnVillagers (short chunk_x, short chunk_z) {

  if (current_dimension != DIM_overworld) return;
  int32_t px = chunk_x * 16 + 8, pz = chunk_z * 16 + 8, ax, az;
  int ay;
  if (!villageNear(px, pz, &ax, &ay, &az)) return;
  // Villager pieces are at most about 80 blocks from the meeting point
  int reach = 96 + VILLAGER_SPAWN_RANGE;
  if (abs(ax - px) > reach || abs(az - pz) > reach) return;

  int free = 0;
  for (int j = 0; j < MAX_MOBS; j ++) if (mob_data[j].type == 0) free ++;

  VillagerSpot spots[MAX_SPOTS];
  uint8_t biome;
  int n = villageVillagers(px, pz, spots, MAX_SPOTS, &biome, &ax, &az);
  if (n == 0) return;
  uint32_t key = villageKey(ax, az);
  uint32_t done = deadSpots(key);

  // Which of them are here already
  int present = 0;
  for (int j = 0; j < MAX_MOBS; j ++) {
    if (mob_data[j].type != MOB_VILLAGER) continue;
    int32_t bx, bz; int by;
    if (!villageNear(mob_data[j].x, mob_data[j].z, &bx, &by, &bz) || villageKey(bx, bz) != key) continue;
    present ++;
    done |= 1u << VX_SPOT(*mobExtBytes(j, 1));
  }

  uint32_t hk = key * 0x9E3779B1u;
  uint8_t seed = (uint8_t)(hk >> 29);
  while (present < VILLAGERS_PER_VILLAGE) {
    // Of the spots within range of a player, the one nearest the meeting
    // point: the same villagers come first whichever way players arrive
    int best = -1, best_d = 0x7FFFFFFF;
    for (int s = 0; s < n; s ++) {
      if (done & (1u << s)) continue;
      uint8_t near = false;
      for (int p = 0; p < MAX_PLAYERS && !near; p ++) {
        PlayerData *pl = &player_data[p];
        if (pl->client_fd == -1) continue;
        near = abs(pl->x - spots[s].x) <= VILLAGER_SPAWN_RANGE && abs(pl->z - spots[s].z) <= VILLAGER_SPAWN_RANGE;
      }
      if (!near) continue;
      int dx = spots[s].x - ax, dz = spots[s].z - az;
      if (dx * dx + dz * dz < best_d) { best_d = dx * dx + dz * dz; best = s; }
    }
    if (best < 0) break;
    if (free <= VILLAGER_FREE_SLOTS) {
      if (!freeFarAnimal()) break;
      free ++;
    }
    done |= 1u << best;
    VillagerSpot *v = &spots[best];
    int y = -1;
    for (int d = 0; d < 5 && y < 0; d ++) {
      int fy = v->y + (d & 1 ? (d + 1) / 2 : -(d / 2));
      if (fy < 1 || fy > 253) continue;
      if (isMobPassable(getBlockAt(v->x, fy - 1, v->z))) continue;
      if (isMobPassable(getBlockAt(v->x, fy, v->z)) && isMobPassable(getBlockAt(v->x, fy + 1, v->z))) y = fy;
    }
    if (y < 0) continue;
    int slot = -1;
    for (int j = 0; j < MAX_MOBS && slot < 0; j ++) if (mob_data[j].type == 0) slot = j;
    if (slot < 0) break;
    pending_ext[0] = (v->prof & 15) | ((biome % 5) << 4);
    pending_ext[1] = (best & 31) | (seed << 5);
    spawnMob(MOB_VILLAGER, v->x, y, v->z, VILLAGER_HEALTH);
    if (mob_data[slot].type != MOB_VILLAGER) break;
    present ++;
    free --;
  }

}

// Every few seconds, villagers that couldn't appear before (no free mob
// slot, a player standing still) get another chance
void tickVillagers (uint8_t second_tick) {
  // Villages are in the Overworld (each loaded dimension's tick calls this)
  if (current_dimension != DIM_overworld) return;
  static uint8_t seconds;
  if (!second_tick || ++ seconds < 3) return;
  seconds = 0;
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    PlayerData *pl = &player_data[p];
    if (!seesDimension(p, DIM_overworld) || (pl->flags & 0x20)) continue;
    spawnVillagers(pl->x >> 4, pl->z >> 4);
  }
}

/* ------------------------------------------------------------ trading */

static void getCursor (PlayerData *player, uint16_t *item, uint8_t *count) {
  if (player->flags & (0x01 | 0x10 | 0x20) || player->flagval_8 == 0) { *item = 0; *count = 0; return; }
  *item = player->flagval_16;
  *count = player->flagval_8;
}

static void setCursor (PlayerData *player, uint16_t item, uint8_t count) {
  if (count) {
    player->flags &= ~(0x01 | 0x10);
    player->flagval_16 = item;
    player->flagval_8 = count;
  } else if (!(player->flags & (0x01 | 0x10 | 0x20))) {
    player->flagval_16 = 0;
    player->flagval_8 = 0;
  }
  sc_setCursorItem(player->client_fd, count ? item : 0, count);
}

// The merchant menu's slot for inventory slot s (0-8 hotbar, 9-35)
static uint8_t merchantSlot (int s) {
  return s < 9 ? 30 + s : s - 6;
}

static void sendInvSlot (PlayerData *player, int s) {
  uint16_t item = player->inventory_count[s] ? player->inventory_items[s] : 0;
  sc_setContainerSlot(player->client_fd, WINDOW_MERCHANT, merchantSlot(s), player->inventory_count[s], item);
}

static void sendPayment (PlayerData *player) {
  for (int k = 0; k < 2; k ++) {
    uint8_t c = player->craft_items[k] ? player->craft_count[k] : 0;
    sc_setContainerSlot(player->client_fd, WINDOW_MERCHANT, k, c, c ? player->craft_items[k] : 0);
  }
}

// AbstractContainerMenu.moveItemStackTo(stack, 3, 39, true) for the
// merchant menu: onto stacks of the same item, then into empty slots,
// from the last hotbar slot back to the first inventory slot. Moves what
// fits unless all_or_nothing; returns how many are left.
static int moveToInventory (PlayerData *player, uint16_t item, int count, uint8_t all_or_nothing) {
  uint8_t max = getItemStackSize(item);
  for (int dry = all_or_nothing ? 1 : 0; dry >= 0; dry --) {
    int left = count;
    for (int pass = 0; pass < 2 && left > 0; pass ++) {
      for (int k = 0; k < 36 && left > 0; k ++) {
        int s = k < 9 ? 8 - k : 35 - (k - 9);
        uint8_t held = player->inventory_items[s] ? player->inventory_count[s] : 0;
        if (pass == 0 ? (held == 0 || held >= max || player->inventory_items[s] != item) : held != 0) continue;
        int moved = max - held < left ? max - held : left;
        left -= moved;
        if (dry) continue;
        player->inventory_items[s] = item;
        player->inventory_count[s] = held + moved;
        sendInvSlot(player, s);
      }
    }
    if (dry && left > 0) return left;
    if (!dry) return left;
  }
  return count;
}

// Sends the result slot for the payment as it is now, with vanilla's
// villager.yes / villager.no when it fills or empties (notifyTradeUpdated)
void villagerUpdateResult (PlayerData *player) {
  int p = player - player_data;
  if (!trade_mob[p]) return;
  const VDTrade *t = activeOffer(player);
  sc_setContainerSlot(player->client_fd, WINDOW_MERCHANT, 2, t ? t->out_count : 0, t ? t->out_item : 0);
  uint8_t had = (trade_sel[p] & TS_RESULT) != 0, has = t != NULL;
  if (had != has) {
    villagerSound(trade_mob[p] - 1, has ? SOUND_VILLAGER_YES : SOUND_VILLAGER_NO);
    trade_sel[p] = (trade_sel[p] & ~TS_RESULT) | (has ? TS_RESULT : 0);
  }
}

// MerchantOffer.take on the payment slots (either order), as
// MerchantResultSlot.onTake does
static uint8_t takePayment (PlayerData *player, const VDTrade *t) {
  uint16_t i0 = player->craft_count[0] ? player->craft_items[0] : 0, i1 = player->craft_count[1] ? player->craft_items[1] : 0;
  uint8_t c0 = i0 ? player->craft_count[0] : 0, c1 = i1 ? player->craft_count[1] : 0;
  int a, b;
  if (satisfied(t, i0, c0, i1, c1)) { a = 0; b = 1; }
  else if (satisfied(t, i1, c1, i0, c0)) { a = 1; b = 0; }
  else return false;
  player->craft_count[a] -= t->a_count;
  if (t->b_item) player->craft_count[b] -= t->b_count;
  for (int k = 0; k < 2; k ++) if (player->craft_count[k] == 0) player->craft_items[k] = 0;
  return true;
}

void villagerTakeResult (PlayerData *player, uint8_t mode) {
  int p = player - player_data;
  if (!trade_mob[p]) return;
  int trades = 0;
  const VDTrade *t = activeOffer(player);
  if (t != NULL && mode == 0) {
    // Picked up: onto the cursor, if it's empty or holds the same item
    // with room for it
    uint16_t item; uint8_t count;
    getCursor(player, &item, &count);
    if (count == 0 || (item == t->out_item && count + t->out_count <= getItemStackSize(item))) {
      if (takePayment(player, t)) {
        setCursor(player, t->out_item, count + t->out_count);
        trades = 1;
      }
    }
  } else if (t != NULL && mode == 1) {
    // Shift-click: trades again and again while the payment lasts and the
    // result fits in the inventory (AbstractContainerMenu QUICK_MOVE)
    while (t != NULL && trades < 64) {
      // (activeOffer is satisfied by the payment, so takePayment succeeds)
      if (moveToInventory(player, t->out_item, t->out_count, true) != 0) break;
      takePayment(player, t);
      trades ++;
      const VDTrade *next = activeOffer(player);
      if (next != t) break;
    }
  }
  // AbstractVillager.notifyTrade: villager.yes
  if (trades) villagerSound(trade_mob[p] - 1, SOUND_VILLAGER_YES);
  // What the server has, for whatever the client predicted
  sendPayment(player);
  t = activeOffer(player);
  sc_setContainerSlot(player->client_fd, WINDOW_MERCHANT, 2, t ? t->out_count : 0, t ? t->out_item : 0);
  trade_sel[p] = (trade_sel[p] & ~TS_RESULT) | (t ? TS_RESULT : 0);
  if (mode != 0 || !trades) {
    uint16_t item; uint8_t count;
    getCursor(player, &item, &count);
    sc_setCursorItem(player->client_fd, item, count);
  }
}

// MerchantMenu.moveFromInventoryToPaymentSlot: up to a full stack of what
// the trade costs, from the inventory (slots 9-35, then the hotbar)
static void fillPayment (PlayerData *player, int k, uint16_t cost) {
  uint8_t max = getItemStackSize(cost);
  for (int m = 0; m < 36; m ++) {
    int s = m < 27 ? m + 9 : m - 27;
    if (!player->inventory_count[s] || player->inventory_items[s] != cost) continue;
    uint8_t have = player->craft_items[k] ? player->craft_count[k] : 0;
    if (have && player->craft_items[k] != cost) return;
    int move = max - have < player->inventory_count[s] ? max - have : player->inventory_count[s];
    player->craft_items[k] = cost;
    player->craft_count[k] = have + move;
    player->inventory_count[s] -= move;
    if (player->inventory_count[s] == 0) player->inventory_items[s] = 0;
    sendInvSlot(player, s);
    if (player->craft_count[k] >= max) return;
  }
}

void villagerSelectTrade (PlayerData *player, int index) {
  int p = player - player_data;
  if (!trade_mob[p]) return;
  const VDTrade *offers[2];
  int n = villagerOffers(trade_mob[p] - 1, offers);
  if (index < 0 || index >= n) return;
  trade_sel[p] = (trade_sel[p] & ~TS_HINT) | index;
  // MerchantMenu.tryMoveItems: the payment goes back to the inventory, then
  // if both slots are empty, the selected trade's costs come out of it
  for (int k = 0; k < 2; k ++) {
    if (!player->craft_items[k] || !player->craft_count[k]) continue;
    int left = moveToInventory(player, player->craft_items[k], player->craft_count[k], false);
    if (left == player->craft_count[k]) { sendPayment(player); villagerUpdateResult(player); return; }
    player->craft_count[k] = left;
    if (!left) player->craft_items[k] = 0;
  }
  if (!player->craft_count[0] && !player->craft_count[1]) {
    player->craft_items[0] = player->craft_items[1] = 0;
    fillPayment(player, 0, offers[index]->a_item);
    if (offers[index]->b_item) fillPayment(player, 1, offers[index]->b_item);
  }
  sendPayment(player);
  villagerUpdateResult(player);
}

uint8_t isTrading (PlayerData *player) {
  int p = player - player_data;
  return trade_mob[p] && isLiveVillager(trade_mob[p] - 1);
}

void villagerCloseTrade (PlayerData *player) {
  int p = player - player_data;
  trade_mob[p] = 0;
  trade_sel[p] = 0;
}

// The server ends a trade (villager gone or too far): the screen closes and
// the payment goes back to the inventory (MerchantMenu.removed)
static void endTrade (int p) {
  PlayerData *player = &player_data[p];
  trade_mob[p] = 0;
  trade_sel[p] = 0;
  if (!isInPlayState(player->client_fd)) return;
  sc_closeContainer(player->client_fd, WINDOW_MERCHANT);
  returnCraftingItems(player);
  sc_setCursorItem(player->client_fd, 0, 0);
}

uint8_t villagerInteract (int entity_id, int client_fd, uint8_t hand) {
  int i = -entity_id - 2;
  if (i < 0 || i >= MAX_MOBS || mob_data[i].type != MOB_VILLAGER) return false;
  if (!(mob_data[i].data & 31) || hand != 0) return true;
  PlayerData *player;
  if (getPlayerData(client_fd, &player)) return true;
  // Sneaking (secondary use) doesn't trade; one player at a time
  if (player->flags & 0x04) return true;
  int p = player - player_data;
  int other = traderOf(i);
  if (other >= 0 && other != p) return true;
  const VDTrade *offers[2];
  int n = villagerOffers(i, offers);
  if (n == 0) {
    // Babies, the unemployed and nitwits shake their head (setUnhappy:
    // unhappy counter 40, villager.no)
    uint8_t entry[3] = { META_UNHAPPY, SER_INT, 40 };
    for (int k = 0; k < MAX_PLAYERS; k ++) {
      if (!seesDimension(k, mob_dimension[i])) continue;
      sc_setEntityDataBytes(player_data[k].client_fd, entity_id, entry, 1);
    }
    villagerSound(i, SOUND_VILLAGER_NO);
    return true;
  }
  // Anything left in the crafting slots goes back first
  returnCraftingItems(player);
  trade_mob[p] = i + 1;
  trade_sel[p] = 0;
  sendOpenMerchant(client_fd, profOf(i));
  sendOffers(client_fd, offers, n);
  setMobYaw(i, angleOf(player->x - mob_data[i].x, player->z - mob_data[i].z));
  return true;
}

/* ------------------------------------------------------------ life */

void villagerDied (int i) {
  int32_t ax, az; int ay;
  if (villageNear(mob_data[i].x, mob_data[i].z, &ax, &ay, &az)) {
    uint32_t key = villageKey(ax, az);
    int k = 0;
    while (k < VILLAGE_DEAD_MEMORY && dead_key[k] != key) k ++;
    if (k == VILLAGE_DEAD_MEMORY) {
      k = dead_next;
      dead_next = (dead_next + 1) % VILLAGE_DEAD_MEMORY;
      dead_key[k] = key;
      dead_mask[k] = 0;
    }
    dead_mask[k] |= 1u << VX_SPOT(*mobExtBytes(i, 1));
  }
  villagerRemoved(i);
}

void villagerRemoved (int i) {
  int p = traderOf(i);
  if (p >= 0) endTrade(p);
}

void tickVillager (int i, uint8_t second_tick, uint32_t r) {

  MobData *mob = &mob_data[i];

  // Trading: stands still, facing the trader, until they're too far
  // (MerchantMenu.stillValid: within interaction reach)
  int p = traderOf(i);
  if (p >= 0) {
    PlayerData *pl = &player_data[p];
    int dx = pl->x - mob->x, dy = (int)pl->y - mob->y, dz = pl->z - mob->z;
    if (dx * dx + dy * dy + dz * dz > 8 * 8) {
      endTrade(p);
    } else {
      setMobYaw(i, angleOf(dx, dz));
      return;
    }
  }

  // Hurt: runs about at a panicking animal's speed for a few seconds
  // (vanilla: VillagerPanicTrigger)
  uint8_t panic = (mob->data >> 6) & 3;
  if (panic) {
    if (second_tick) mob->data -= (1 << 6);
    if (server_ticks % PANIC_STEP_TICKS != 0) return;
    short x = mob->x, z = mob->z;
    uint8_t yaw;
    if ((r >> 2) & 1) { if ((r >> 1) & 1) { x ++; yaw = 192; } else { x --; yaw = 64; } }
    else { if ((r >> 1) & 1) { z ++; yaw = 0; } else { z --; yaw = 128; } }
    moveMob(i, x, z, yaw, r, NULL);
    return;
  }

  if (second_tick) {
    // Keeps to its village
    int32_t ax, az; int ay;
    if (villageNear(mob->x, mob->z, &ax, &ay, &az)) {
      int hx = ax - mob->x, hz = az - mob->z;
      if (abs(hx) > VILLAGER_LEASH || abs(hz) > VILLAGER_LEASH) {
        short nx = mob->x, nz = mob->z;
        if (abs(hx) >= abs(hz)) nx += hx > 0 ? 1 : -1; else nz += hz > 0 ? 1 : -1;
        moveMob(i, nx, nz, angleOf(nx - mob->x, nz - mob->z), r, NULL);
        return;
      }
    }
    // Looks at a player within 8 blocks now and then
    // (SetEntityLookTargetSometimes)
    PlayerData *near = NULL;
    int best = 8 * 8 + 1;
    for (int k = 0; k < MAX_PLAYERS; k ++) {
      PlayerData *pl = &player_data[k];
      if (pl->client_fd == -1) continue;
      int dx = pl->x - mob->x, dy = (int)pl->y - mob->y, dz = pl->z - mob->z;
      int d = dx * dx + dy * dy + dz * dz;
      if (d < best) { best = d; near = pl; }
    }
    if (near != NULL && ((r >> 9) & 1)) {
      setMobYaw(i, angleOf(near->x - mob->x, near->z - mob->z));
      return;
    }
  }

  // Strolls a block now and then (about every 4 seconds)
  if (r % (4 * (unsigned int)TICKS_PER_SECOND) == 0) {
    short x = mob->x, z = mob->z;
    uint8_t yaw;
    if ((r >> 2) & 1) { if ((r >> 1) & 1) { x ++; yaw = 192; } else { x --; yaw = 64; } }
    else { if ((r >> 1) & 1) { z ++; yaw = 0; } else { z --; yaw = 128; } }
    moveMob(i, x, z, yaw, r, NULL);
  }

}

// Whether villager i is trading (for its ambient sound)
uint8_t villagerIsTrading (int i) {
  return traderOf(i) >= 0;
}
