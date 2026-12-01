#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "globals.h"
#include "tools.h"
#include "varnum.h"
#include "packets.h"
#include "registries.h"
#include "procedures.h"
#include "serialize.h"
#include "worldgen.h"
#include "dimension.h"
#include "drops.h"
#include "worldgen_nether.h"
#include "stronghold.h"
#include "vanilla.h"
#include "potions.h"
#include "worldstruct.h"

/*
 * Small vanilla behaviors, kept out of PlayerData (saved as raw bytes) and
 * out of the bigger files. RAM: the saved block (11 bytes per player, 21
 * per furnace slot), 17 bytes of runtime state per player and 10 per
 * falling block.
 */

// Vanilla game ticks (20 per second) per server tick
#define VANILLA_STEPS ((int)(20 / TICKS_PER_SECOND + 0.5f) > 0 ? (int)(20 / TICKS_PER_SECOND + 0.5f) : 1)

#define SOUND_CATEGORY_BLOCK 4
#define SOUND_CATEGORY_PLAYER 7
#define SOUND_GENERIC_EAT 614
#define SOUND_GENERIC_DRINK 613

#define EFFECT_REGENERATION 9
#define EFFECT_FIRE_RESISTANCE 11
#define EFFECT_HUNGER 16
#define EFFECT_POISON 18
#define EFFECT_WITHER 19
#define EFFECT_ABSORPTION 21

#define FURNACE_SLOTS 8
#define FURNACE_WINDOW 14
#define FURNACE_COOK_TICKS 200

typedef struct __attribute__((packed)) {
  short x, z;
  uint8_t y;
  uint8_t used;        // 0: slot free, else the dimension + 1
  uint16_t item[3];    // input, fuel, output
  uint8_t count[3];
  uint16_t burn;       // vanilla ticks of fuel left
  uint16_t burn_total; // how long the fuel burning now lasts
  uint8_t cook;        // vanilla ticks the input has smelted
  uint8_t lit;         // the lit state players were last sent
} Furnace;

// Saved after player_data (see serialize.c): a magic, player_extra, furnaces
static const char save_magic[4] = { 'V', 'N', 'L', '1' };
PlayerExtra player_extra[MAX_PLAYERS];
static Furnace furnaces[FURNACE_SLOTS];

// Runtime state, by player_data slot
static struct {
  uint16_t exhaustion[MAX_PLAYERS];   // thousandths
  uint8_t food_timer[MAX_PLAYERS];    // vanilla ticks (FoodData.tickTimer)
  float last_x[MAX_PLAYERS];          // last position from a movement packet
  float last_z[MAX_PLAYERS];
  float move_x[MAX_PLAYERS];          // how far that packet moved the player
  float move_z[MAX_PLAYERS];          // (vanilla's "known movement")
  uint8_t move_tick[MAX_PLAYERS];     // when, in vanilla ticks (50 ms, wraps)
  uint8_t moved[MAX_PLAYERS];         // last_x/z are set
  uint8_t regen[MAX_PLAYERS];         // Regeneration II, vanilla ticks left
  uint8_t poison[MAX_PLAYERS];        // Poison I, vanilla ticks left
  uint8_t wither[MAX_PLAYERS];        // Wither I, vanilla ticks left
  uint16_t absorb_ticks[MAX_PLAYERS]; // Absorption, vanilla ticks left
  uint8_t absorb[MAX_PLAYERS];        // absorption hearts, quarter points
  uint16_t hunger[MAX_PLAYERS];       // Hunger, vanilla ticks left
  uint16_t heal[MAX_PLAYERS];         // fractional healing, 1/3000 points
  uint16_t fire_res[MAX_PLAYERS];     // Fire Resistance, vanilla ticks left
} vs;

/* ------------------------------------------------------------- saving */

int vanillaWrite (FILE *file) {
  return fwrite(save_magic, 1, 4, file) != 4 ||
    fwrite(player_extra, 1, sizeof(player_extra), file) != sizeof(player_extra) ||
    fwrite(furnaces, 1, sizeof(furnaces), file) != sizeof(furnaces);
}

size_t vanillaSaveSize (void) {
  return 4 + sizeof(player_extra) + sizeof(furnaces);
}

void vanillaSnapshot (uint8_t *out) {
  memcpy(out, save_magic, 4);
  memcpy(out + 4, player_extra, sizeof(player_extra));
  memcpy(out + 4 + sizeof(player_extra), furnaces, sizeof(furnaces));
}

void vanillaRead (FILE *file) {
  char magic[4];
  if (fread(magic, 1, 4, file) != 4 || memcmp(magic, save_magic, 4) != 0 ||
      fread(player_extra, 1, sizeof(player_extra), file) != sizeof(player_extra) ||
      fread(furnaces, 1, sizeof(furnaces), file) != sizeof(furnaces)) {
    // A save from before this block existed (or a damaged one)
    memset(player_extra, 0, sizeof(player_extra));
    memset(furnaces, 0, sizeof(furnaces));
  }
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    // A furnace was open when this was saved: its items are in the
    // furnace, craft_items only mirrored them
    if (player_extra[p].furnace) {
      for (int i = 0; i < 3; i ++) { player_data[p].craft_items[i] = 0; player_data[p].craft_count[i] = 0; }
      player_extra[p].furnace = 0;
    }
  }
  for (int i = 0; i < FURNACE_SLOTS; i ++) furnaces[i].lit = 0;
}

uint32_t vanillaHash (uint32_t hash) {
  const uint8_t *b = (const uint8_t *)player_extra;
  for (size_t i = 0; i < sizeof(player_extra); i ++) hash = (hash ^ b[i]) * 16777619u;
  b = (const uint8_t *)furnaces;
  for (size_t i = 0; i < sizeof(furnaces); i ++) hash = (hash ^ b[i]) * 16777619u;
  return hash;
}

void vanillaNewPlayer (int p) {
  memset(&player_extra[p], 0, sizeof(PlayerExtra));
}

void vanillaResetPlayer (int p) {
  vs.exhaustion[p] = 0;
  vs.food_timer[p] = 0;
  vs.moved[p] = 0;
  vs.move_x[p] = vs.move_z[p] = 0;
  vs.regen[p] = 0;
  vs.poison[p] = 0;
  vs.wither[p] = 0;
  vs.absorb_ticks[p] = 0;
  vs.absorb[p] = 0;
  vs.hunger[p] = 0;
  vs.heal[p] = 0;
  vs.fire_res[p] = 0;
}

/* ------------------------------------------------- hunger and effects */

void addExhaustion (PlayerData *player, uint16_t milli) {
  int p = player - player_data;
  uint32_t e = vs.exhaustion[p] + milli;
  vs.exhaustion[p] = e > 40000 ? 40000 : e; // vanilla caps it at 40
}

// Damage types with "exhaustion": 0.1 (by D_ id, from the 1.21.8 data)
uint16_t damageExhaustion (uint8_t damage_type) {
  return damage_type < 64 && ((0x17f2c7730fa8fULL >> damage_type) & 1) ? 100 : 0;
}

static void sendEffect (PlayerData *player, int effect, int amplifier, int duration) {
  int fd = player->client_fd;
  writeVarInt(fd, 2 + sizeVarInt(fd) + sizeVarInt(effect) + sizeVarInt(amplifier) + sizeVarInt(duration));
  writeByte(fd, 0x7D);
  writeVarInt(fd, fd);
  writeVarInt(fd, effect);
  writeVarInt(fd, amplifier);
  writeVarInt(fd, duration);
  writeByte(fd, 0x06); // particles and icon, like food effects
}

static void removeEffect (PlayerData *player, int effect) {
  int fd = player->client_fd;
  writeVarInt(fd, 1 + sizeVarInt(fd) + sizeVarInt(effect));
  writeByte(fd, 0x47);
  writeVarInt(fd, fd);
  writeVarInt(fd, effect);
}

// Absorption hearts (Player data index 15, a float), sent to the player
static void sendAbsorption (PlayerData *player) {
  int fd = player->client_fd;
  writeVarInt(fd, 8 + sizeVarInt(fd));
  writeByte(fd, 0x5C);
  writeVarInt(fd, fd);
  writeByte(fd, 15);
  writeByte(fd, 3);
  writeFloat(fd, vs.absorb[player - player_data] / 4.0f);
  writeByte(fd, 0xFF);
}

uint8_t canAlwaysEat (uint16_t item) {
  return item == I_golden_apple || item == I_enchanted_golden_apple || item == I_chorus_fruit;
}

void applyFoodEffects (PlayerData *player, uint16_t item) {
  int p = player - player_data;
  uint32_t r = fast_rand() & 0xFFFF;
  switch (item) {
    case I_golden_apple:
    case I_enchanted_golden_apple: {
      // Regeneration II for 5 s (the enchanted one: 20 s) and Absorption
      // (2 min: 2 hearts, the enchanted one 8)
      uint8_t regen = item == I_golden_apple ? 100 : 255;
      if (vs.regen[p] < regen) vs.regen[p] = regen;
      vs.absorb_ticks[p] = 2400;
      uint8_t absorb = item == I_golden_apple ? 16 : 64;
      if (vs.absorb[p] < absorb) vs.absorb[p] = absorb;
      sendEffect(player, EFFECT_REGENERATION, 1, vs.regen[p]);
      sendEffect(player, EFFECT_ABSORPTION, item == I_golden_apple ? 0 : 3, 2400);
      sendAbsorption(player);
      break;
    }
    case I_poisonous_potato:
    case I_spider_eye:
      // Poison I for 5 s (the potato 60% of the time)
      if (item == I_spider_eye || r < 39322) {
        vs.poison[p] = 100;
        sendEffect(player, EFFECT_POISON, 0, 100);
      }
      break;
    case I_rotten_flesh:
    case I_chicken:
      // Hunger for 30 s (rotten flesh 80%, raw chicken 30% of the time)
      if (r < (item == I_rotten_flesh ? 52429u : 19661u)) {
        vs.hunger[p] = 600;
        sendEffect(player, EFFECT_HUNGER, 0, 600);
      }
      break;
    default: break;
  }
}

void giveFireResistance (PlayerData *player, uint16_t ticks) {
  int p = player - player_data;
  if (vs.fire_res[p] < ticks) vs.fire_res[p] = ticks;
  sendEffect(player, EFFECT_FIRE_RESISTANCE, 0, vs.fire_res[p]);
}

uint8_t hasFireResistance (PlayerData *player) {
  return vs.fire_res[player - player_data] != 0;
}

uint8_t isFireDamage (uint8_t damage_type) {
  // The is_fire damage type tag
  return damage_type == D_in_fire || damage_type == D_campfire || damage_type == D_on_fire ||
    damage_type == D_lava || damage_type == D_hot_floor || damage_type == D_unattributed_fireball ||
    damage_type == D_fireball;
}

float absorbDamage (PlayerData *player, float amount) {
  int p = player - player_data;
  if (vs.absorb[p] == 0 || amount <= 0) return amount;
  float have = vs.absorb[p] / 4.0f;
  float used = amount < have ? amount : have;
  int left = (int)lrintf((have - used) * 4.0f);
  vs.absorb[p] = left < 0 ? 0 : left;
  if (isInPlayState(player->client_fd)) sendAbsorption(player);
  return amount - used;
}

// Whether an effect that applies every `interval` ticks (vanilla
// duration % interval == 0) does so in the ticks from `left` down
static uint8_t effectFires (int left, int interval) {
  for (int k = 0; k < VANILLA_STEPS; k ++) {
    if (left - k > 0 && (left - k) % interval == 0) return true;
  }
  return false;
}

static uint8_t countDown8 (uint8_t *v) {
  if (*v == 0) return false;
  *v = *v > VANILLA_STEPS ? *v - VANILLA_STEPS : 0;
  return *v == 0;
}

static uint8_t countDown16 (uint16_t *v) {
  if (*v == 0) return false;
  *v = *v > VANILLA_STEPS ? *v - VANILLA_STEPS : 0;
  return *v == 0;
}

#define EFFECT_GLOWING 23
void applyGlowingEffect (PlayerData *player, int ticks) {
  if (player->client_fd == -1 || player->health == 0) return;
  sendEffect(player, EFFECT_GLOWING, 0, ticks);
}

void applyWither (PlayerData *player, uint8_t seconds) {
  int p = player - player_data;
  if (player->client_fd == -1 || player->health == 0) return;
  vs.wither[p] = seconds * 20;
  sendEffect(player, EFFECT_WITHER, 0, vs.wither[p]);
}

void vanillaFoodTick (PlayerData *player) {
  int p = player - player_data;
  if (player->health == 0) return;
  uint8_t health = player->health, hunger = player->hunger;
  uint8_t sat_zero = player->saturation == 0;

  // Effects
  if (vs.regen[p]) {
    // Regeneration II: a point every 25 ticks
    if (effectFires(vs.regen[p], 25) && player->health < 20) player->health ++;
    if (countDown8(&vs.regen[p])) removeEffect(player, EFFECT_REGENERATION);
  }
  if (vs.poison[p]) {
    // Poison I: a point every 25 ticks, never the last one
    if (effectFires(vs.poison[p], 25) && player->health > 1) {
      hurtEntity(player->client_fd, -1, D_magic, 1);
      if (player->client_fd == -1 || player->health == 0) return;
    }
    if (countDown8(&vs.poison[p])) removeEffect(player, EFFECT_POISON);
  }
  if (vs.wither[p]) {
    // Wither I: a point every 40 ticks, and it can kill ("withered away")
    if (effectFires(vs.wither[p], 40)) {
      hurtEntity(player->client_fd, -1, D_wither, 1);
      if (player->client_fd == -1 || player->health == 0) return;
    }
    if (countDown8(&vs.wither[p])) removeEffect(player, EFFECT_WITHER);
  }
  if (vs.hunger[p]) {
    addExhaustion(player, 5 * VANILLA_STEPS); // 0.005 a tick
    if (countDown16(&vs.hunger[p])) removeEffect(player, EFFECT_HUNGER);
  }
  if (vs.fire_res[p] && countDown16(&vs.fire_res[p])) removeEffect(player, EFFECT_FIRE_RESISTANCE);
  if (vs.absorb_ticks[p] && countDown16(&vs.absorb_ticks[p])) {
    removeEffect(player, EFFECT_ABSORPTION);
    vs.absorb[p] = 0;
    sendAbsorption(player);
  }

  // Vanilla FoodData.tick, once per game tick
  for (int k = 0; k < VANILLA_STEPS && player->health != 0; k ++) {
    if (vs.exhaustion[p] > 4000) {
      vs.exhaustion[p] -= 4000;
      if (player->saturation > 0) player->saturation = player->saturation > 500 ? player->saturation - 500 : 0;
      else if (difficulty != 0 && player->hunger > 0) player->hunger --;
    }
    uint8_t hurt = player->health < 20;
    if (hurt && player->saturation > 0 && player->hunger >= 20) {
      // The saturation boost: heal fast while full
      if (++ vs.food_timer[p] >= 10) {
        uint16_t f = player->saturation < 3000 ? player->saturation : 3000; // at most 6.0
        // Heals f / 6 points: whole points here, the rest carried over
        vs.heal[p] += f;
        if (vs.heal[p] >= 3000) { vs.heal[p] -= 3000; player->health ++; }
        addExhaustion(player, f * 2); // 1/500 units to thousandths
        vs.food_timer[p] = 0;
      }
    } else if (hurt && player->hunger >= 18) {
      if (++ vs.food_timer[p] >= 80) {
        player->health ++;
        addExhaustion(player, 6000);
        vs.food_timer[p] = 0;
      }
    } else if (player->hunger == 0) {
      if (++ vs.food_timer[p] >= 80) {
        vs.food_timer[p] = 0;
        if (difficulty != 0 && (player->health > 10 || difficulty == 3 || (player->health > 1 && difficulty == 2))) {
          hurtEntity(player->client_fd, -1, D_starve, 1);
          if (player->client_fd == -1 || player->health == 0) return;
        }
      }
    } else vs.food_timer[p] = 0;
  }

  // Vanilla resends these when health or food change, or saturation
  // reaches or leaves 0 (the hunger bar shakes at 0)
  if (player->health != health || player->hunger != hunger || (player->saturation == 0) != sat_zero) {
    sc_setHealth(player->client_fd, player->health, player->hunger, player->saturation);
  }
}

void vanillaMovement (PlayerData *player, double x, double z, uint8_t on_ground, uint8_t in_water) {
  int p = player - player_data;
  float mx = 0, mz = 0;
  if (vs.moved[p]) {
    mx = (float)(x - vs.last_x[p]);
    mz = (float)(z - vs.last_z[p]);
    // More than a block between packets is a teleport, not a step
    if (mx * mx + mz * mz <= 1.0f) {
      float dist = sqrtf(mx * mx + mz * mz);
      if (in_water) addExhaustion(player, (uint16_t)(dist * 10.0f + 0.5f)); // 0.01 per meter
      else if (on_ground && (player->flags & 0x08)) addExhaustion(player, (uint16_t)(dist * 100.0f + 0.5f)); // 0.1 per meter
    } else {
      // A teleport (pearl, portal, command): no speed to pass on
      mx = mz = 0;
    }
  }
  vs.last_x[p] = (float)x;
  vs.last_z[p] = (float)z;
  vs.move_x[p] = mx;
  vs.move_z[p] = mz;
  vs.move_tick[p] = (uint8_t)(get_program_time() / 50000);
  vs.moved[p] = 1;
}

uint8_t vanillaKnowsPosition (PlayerData *player) {
  return vs.moved[player - player_data];
}

// The exact horizontal position and the last packet's movement (blocks
// per client tick), if a movement packet gave them since the (re)spawn.
// Returns 0 if none did, 1 if the player stands still (no movement packet
// for a few ticks: the movement is 0), 2 if they're moving
uint8_t vanillaExactXZ (PlayerData *player, float *x, float *z, float *mx, float *mz) {
  int p = player - player_data;
  if (!vs.moved[p]) return false;
  *x = vs.last_x[p]; *z = vs.last_z[p];
  *mx = vs.move_x[p]; *mz = vs.move_z[p];
  // A moving client sends its position every tick; without one for a few
  // ticks, it stands still
  if ((uint8_t)((uint8_t)(get_program_time() / 50000) - vs.move_tick[p]) > 3) {
    *mx = *mz = 0;
    return 1;
  }
  return 2;
}

void broadcastUsingItem (PlayerData *player, uint8_t flags) {
  if (player->client_fd == -1 || (player->flags & 0x20)) return;
  uint8_t entry[3] = { 8, 0, flags }; // Living entity flags (a byte)
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    int fd = player_data[i].client_fd;
    if (fd == player->client_fd || !seesDimension(i, player_dimension[player - player_data]) || (player_data[i].flags & 0x20)) continue;
    sc_setEntityDataBytes(fd, player->client_fd, entry, 1);
  }
}

void eatingTick (PlayerData *player, uint16_t ticks) {
  // Vanilla: the eating sound every 4 ticks once 7 of the 32 are done,
  // heard by the others (the eater's client plays its own)
  int vt = ticks * VANILLA_STEPS;
  if (vt <= 7 || (vt % 4) >= VANILLA_STEPS) return;
  float volume = 0.5f + 0.5f * (fast_rand() & 1);
  // Potions (src/potions.c) sound like drinking. Either hand: only these
  // two items are drunk.
  uint8_t drink = isDrinkable(player->inventory_items[player->hotbar]) || isDrinkable(player->inventory_items[40]);
  float pitch = ((int)(fast_rand() & 0xFF) - (int)(fast_rand() & 0xFF)) / 1280.0f + 1.0f;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    PlayerData *o = &player_data[i];
    if (o == player || !seesDimension(i, player_dimension[player - player_data]) || (o->flags & 0x20)) continue;
    int dx = o->x - player->x, dz = o->z - player->z;
    if (dx * dx + dz * dz > 16 * 16) continue;
    sc_entitySoundEffect(o->client_fd, drink ? SOUND_GENERIC_DRINK : SOUND_GENERIC_EAT, SOUND_CATEGORY_PLAYER, player->client_fd, volume, pitch);
  }
}

// Full, solid blocks (vanilla: isSuffocating, which leaves, glass and
// anything smaller than a block aren't)
uint8_t isSuffocatingBlock (int block) {
  switch (block) {
    case B_snowy_grass_block: case B_mud: case B_coal_block: case B_copper_ore: case B_copper_block:
    case B_stone: case B_granite: case B_polished_granite: case B_diorite: case B_polished_diorite:
    case B_andesite: case B_polished_andesite: case B_grass_block: case B_dirt: case B_coarse_dirt:
    case B_podzol: case B_cobblestone: case B_oak_planks: case B_bedrock: case B_sand: case B_blackstone:
    case B_gravel: case B_gilded_blackstone: case B_gold_ore: case B_iron_ore: case B_coal_ore:
    case B_nether_gold_ore: case B_oak_log: case B_spruce_log: case B_oak_wood: case B_spruce_planks:
    case B_nether_wart_block: case B_warped_wart_block: case B_shroomlight: case B_bone_block:
    case B_lapis_ore: case B_lapis_block: case B_dispenser: case B_sandstone: case B_chiseled_sandstone:
    case B_cut_sandstone: case B_crying_obsidian: case B_magma_block: case B_crimson_nylium:
    case B_warped_nylium: case B_crimson_stem: case B_warped_stem: case B_white_wool: case B_orange_wool:
    case B_gold_block: case B_iron_block: case B_bricks: case B_tnt: case B_bookshelf: case B_end_stone_bricks:
    case B_mossy_cobblestone: case B_obsidian: case B_ancient_debris: case B_diamond_ore: case B_diamond_block:
    case B_crafting_table: case B_furnace: case B_acacia_planks: case B_acacia_log: case B_redstone_ore:
    case B_snow_block: case B_ice: case B_clay: case B_netherrack: case B_soul_sand: case B_soul_soil:
    case B_basalt: case B_polished_basalt: case B_glowstone: case B_carved_pumpkin: case B_jack_o_lantern:
    case B_stone_bricks: case B_mossy_stone_bricks: case B_cracked_stone_bricks: case B_chiseled_stone_bricks:
    case B_smooth_sandstone: case B_mud_bricks: case B_brown_mushroom_block: case B_red_mushroom_block:
    case B_mushroom_stem: case B_pumpkin: case B_melon: case B_hay_block: case B_nether_bricks:
    case B_end_stone: case B_emerald_ore: case B_emerald_block: case B_redstone_block:
    case B_nether_quartz_ore: case B_quartz_block: case B_chiseled_quartz_block: case B_quartz_pillar:
    case B_dropper: case B_polished_blackstone_bricks: case B_cracked_polished_blackstone_bricks:
    case B_smooth_quartz: case B_chiseled_polished_blackstone: case B_basalt_x: case B_basalt_z:
      return true;
    default: return false;
  }
}

/* ------------------------------------------------------------ furnaces */

// Vanilla fuel burn times, in game ticks
static uint16_t fuelTicks (uint16_t item) {
  switch (item) {
    case I_lava_bucket: return 20000;
    case I_coal_block: return 16000;
    case I_dried_kelp_block: return 4001;
    case I_blaze_rod: return 2400;
    case I_coal: case I_charcoal: return 1600;
    case I_oak_boat: case I_spruce_boat: case I_acacia_boat: return 1200;
    case I_oak_log: case I_spruce_log: case I_acacia_log: case I_oak_wood:
    case I_oak_planks: case I_spruce_planks: case I_acacia_planks:
    case I_crafting_table: case I_chest: case I_bookshelf: case I_ladder: case I_bow:
    case I_fishing_rod: case I_oak_fence: case I_oak_stairs: case I_spruce_stairs: case I_acacia_stairs:
    case I_oak_pressure_plate: case I_jukebox: case I_note_block: case I_composter:
      return 300;
    case I_oak_door: case I_oak_sign: case I_wooden_pickaxe: case I_wooden_axe: case I_wooden_shovel:
    case I_wooden_sword: case I_wooden_hoe:
      return 200;
    case I_oak_slab: case I_spruce_slab: case I_acacia_slab: return 150;
    case I_stick: case I_oak_sapling: case I_spruce_sapling: case I_acacia_sapling: case I_bowl:
    case I_white_wool: case I_orange_wool: case I_dead_bush: case I_oak_button:
      return 100;
    case I_bamboo: case I_scaffolding: return 50;
    default: return 0;
  }
}

static uint16_t smeltResult (uint16_t item) {
  switch (item) {
    case I_cobblestone: return I_stone;
    case I_stone: return I_smooth_stone;
    case I_sand: return I_glass;
    case I_oak_log: case I_spruce_log: case I_acacia_log: case I_oak_wood: return I_charcoal;
    case I_raw_iron: case I_iron_ore: return I_iron_ingot;
    case I_raw_gold: case I_gold_ore: case I_nether_gold_ore: return I_gold_ingot;
    case I_raw_copper: case I_copper_ore: return I_copper_ingot;
    case I_ancient_debris: return I_netherite_scrap;
    case I_beef: return I_cooked_beef;
    case I_porkchop: return I_cooked_porkchop;
    case I_chicken: return I_cooked_chicken;
    case I_mutton: return I_cooked_mutton;
    case I_cod: return I_cooked_cod;
    case I_salmon: return I_cooked_salmon;
    case I_potato: return I_baked_potato;
    case I_kelp: return I_dried_kelp;
    case I_netherrack: return I_nether_brick;
    case I_clay_ball: return I_brick;
    case I_cactus: return I_green_dye;
    case I_chorus_fruit: return I_popped_chorus_fruit;
    case I_diamond_ore: return I_diamond;
    case I_coal_ore: return I_coal;
    case I_redstone_ore: return I_redstone;
    case I_lapis_ore: return I_lapis_lazuli;
    case I_emerald_ore: return I_emerald;
    case I_nether_quartz_ore: return I_quartz;
    default: return 0;
  }
}

static void sendFurnaceProperty (int fd, int property, int value) {
  writeVarInt(fd, 1 + sizeVarInt(FURNACE_WINDOW) + 4);
  writeByte(fd, 0x13); // Set Container Property
  writeVarInt(fd, FURNACE_WINDOW);
  writeUint16(fd, (uint16_t)property);
  writeUint16(fd, (uint16_t)value);
}

static void sendFurnaceState (int fd, Furnace *f, uint8_t all) {
  sendFurnaceProperty(fd, 0, f->burn);
  sendFurnaceProperty(fd, 2, f->cook);
  if (all) {
    sendFurnaceProperty(fd, 1, f->burn_total);
    sendFurnaceProperty(fd, 3, FURNACE_COOK_TICKS);
  }
}

// The furnace's items into the craft_items of everyone who has it open,
// and their screens
static void syncFurnaceViewers (int index) {
  Furnace *f = &furnaces[index];
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    if (player_extra[p].furnace != index + 1) continue;
    PlayerData *player = &player_data[p];
    for (int i = 0; i < 3; i ++) {
      player->craft_items[i] = f->count[i] ? f->item[i] : 0;
      player->craft_count[i] = f->count[i];
      if (isInPlayState(player->client_fd)) sc_setContainerSlot(player->client_fd, FURNACE_WINDOW, i, player->craft_count[i], player->craft_items[i]);
    }
  }
}

static uint8_t furnaceHasViewers (int index) {
  for (int p = 0; p < MAX_PLAYERS; p ++) if (player_extra[p].furnace == index + 1) return true;
  return false;
}

static int findFurnace (short x, uint8_t y, short z) {
  for (int i = 0; i < FURNACE_SLOTS; i ++) {
    Furnace *f = &furnaces[i];
    if (f->used == current_dimension + 1 && f->x == x && f->y == y && f->z == z) return i;
  }
  return -1;
}

// The lit furnace look: the block's lit state (one below the unlit one,
// facing north), for everyone in its dimension
static void sendFurnaceLit (Furnace *f, uint8_t lit) {
  f->lit = lit;
  if (f->used != current_dimension + 1) return;
  // Every furnace kind lists lit=true just before lit=false, facing kept
  int state = block_palette[getBlockAt(f->x, f->y, f->z)] - (lit ? 1 : 0);
  uint64_t pos = (((uint64_t)f->x & 0x3FFFFFF) << 38) | (((uint64_t)f->z & 0x3FFFFFF) << 12) | ((uint64_t)f->y & 0xFFF);
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    int fd = player_data[i].client_fd;
    if (!playerGetsBlockUpdates(&player_data[i])) continue;
    writeVarInt(fd, 9 + sizeVarInt(state));
    writeByte(fd, 0x08); // Block Update
    writeUint64(fd, pos);
    writeVarInt(fd, state);
  }
}

uint8_t furnaceOpen (PlayerData *player, short x, uint8_t y, short z) {
  int index = findFurnace(x, y, z);
  if (index < 0) {
    for (int i = 0; i < FURNACE_SLOTS; i ++) {
      if (furnaces[i].used) continue;
      index = i;
      memset(&furnaces[i], 0, sizeof(Furnace));
      furnaces[i].x = x;
      furnaces[i].y = y;
      furnaces[i].z = z;
      furnaces[i].used = current_dimension + 1;
      break;
    }
    // A village furnace opened for the first time starts with its loot
    // (worldstruct.c); the block change entry that marks it keeps it from
    // filling again once it's emptied and its slot freed
    if (index >= 0 && getBlockChange(x, y, z) == B_NONE) {
      Furnace *f = &furnaces[index];
      uint16_t it[3]; uint8_t ct[3];
      if (structFurnaceLoot(x, y, z, getTerrainBlock(x, y, z), it, ct) && !markNaturalBlock(x, y, z)) {
        for (int k = 0; k < 3; k ++) { f->item[k] = ct[k] ? it[k] : 0; f->count[k] = ct[k]; }
      }
    }
  }
  if (index < 0) return false;
  // Whatever is still in the crafting grid goes back to the inventory
  returnCraftingItems(player);
  int p = player - player_data;
  player_extra[p].furnace = index + 1;
  sc_openScreen(player->client_fd, FURNACE_WINDOW, "Furnace", 7);
  Furnace *f = &furnaces[index];
  for (int i = 0; i < 3; i ++) {
    player->craft_items[i] = f->count[i] ? f->item[i] : 0;
    player->craft_count[i] = f->count[i];
    sc_setContainerSlot(player->client_fd, FURNACE_WINDOW, i, player->craft_count[i], player->craft_items[i]);
  }
  sendFurnaceState(player->client_fd, f, true);
  return true;
}

uint8_t furnaceAfterClick (PlayerData *player) {
  int p = player - player_data;
  int index = player_extra[p].furnace - 1;
  if (index < 0) return false;
  Furnace *f = &furnaces[index];
  for (int i = 0; i < 3; i ++) {
    f->item[i] = player->craft_count[i] ? player->craft_items[i] : 0;
    f->count[i] = player->craft_items[i] ? player->craft_count[i] : 0;
  }
  syncFurnaceViewers(index);
  return true;
}

void furnaceDetach (PlayerData *player) {
  int p = player - player_data;
  int index = player_extra[p].furnace - 1;
  if (index < 0) return;
  Furnace *f = &furnaces[index];
  for (int i = 0; i < 3; i ++) {
    f->item[i] = player->craft_count[i] ? player->craft_items[i] : 0;
    f->count[i] = player->craft_items[i] ? player->craft_count[i] : 0;
    player->craft_items[i] = 0;
    player->craft_count[i] = 0;
  }
  player_extra[p].furnace = 0;
}

void furnaceBlockChanged (short x, uint8_t y, short z, int block) {
  if (block == B_furnace) return;
  int index = findFurnace(x, y, z);
  if (index < 0) return;
  Furnace *f = &furnaces[index];
  // Its screen closes for everyone, then its items drop where it was
  for (int p = 0; p < MAX_PLAYERS; p ++) {
    if (player_extra[p].furnace != index + 1) continue;
    PlayerData *player = &player_data[p];
    for (int i = 0; i < 3; i ++) { player->craft_items[i] = 0; player->craft_count[i] = 0; }
    player_extra[p].furnace = 0;
    if (isInPlayState(player->client_fd)) sc_closeContainer(player->client_fd, FURNACE_WINDOW);
  }
  for (int i = 0; i < 3; i ++) {
    if (f->count[i] && f->item[i]) dropItemFromBlock(x, y, z, f->item[i], f->count[i]);
  }
  f->used = 0;
}

// One game tick of AbstractFurnaceBlockEntity.serverTick. Returns whether
// the items changed.
static uint8_t furnaceStep (Furnace *f) {
  uint8_t changed = false;
  uint8_t lit = f->burn > 0;
  if (lit) f->burn --;
  uint8_t has_fuel = f->count[1] != 0, has_input = f->count[0] != 0;
  if (f->burn > 0 || (has_fuel && has_input)) {
    uint16_t result = has_input ? smeltResult(f->item[0]) : 0;
    uint8_t can_burn = result != 0 && (f->count[2] == 0 || (f->item[2] == result && f->count[2] < 64));
    if (f->burn == 0 && can_burn) {
      uint16_t ticks = fuelTicks(f->item[1]);
      f->burn = f->burn_total = ticks;
      if (ticks) {
        changed = true;
        if (f->item[1] == I_lava_bucket) f->item[1] = I_bucket; // the bucket stays
        else if (-- f->count[1] == 0) f->item[1] = 0;
      }
    }
    if (f->burn > 0 && can_burn) {
      if (++ f->cook >= FURNACE_COOK_TICKS) {
        f->cook = 0;
        if (f->count[2] == 0) f->item[2] = result;
        f->count[2] ++;
        if (-- f->count[0] == 0) f->item[0] = 0;
        changed = true;
      }
    } else f->cook = 0;
  } else if (f->cook > 0) {
    f->cook = f->cook > 2 ? f->cook - 2 : 0;
  }
  return changed;
}

void furnacesTick (void) {
  for (int i = 0; i < FURNACE_SLOTS; i ++) {
    Furnace *f = &furnaces[i];
    // Each loaded dimension's tick does its own (like vanilla, furnaces in
    // an unloaded dimension wait)
    if (!f->used || f->used != current_dimension + 1) continue;
    uint16_t burn = f->burn, total = f->burn_total;
    uint8_t cook = f->cook, changed = false;
    for (int k = 0; k < VANILLA_STEPS; k ++) changed |= furnaceStep(f);
    if (changed) syncFurnaceViewers(i);
    if ((f->burn > 0) != f->lit) sendFurnaceLit(f, f->burn > 0);
    if (burn != f->burn || cook != f->cook || total != f->burn_total) {
      for (int p = 0; p < MAX_PLAYERS; p ++) {
        if (player_extra[p].furnace == i + 1 && isInPlayState(player_data[p].client_fd)) {
          sendFurnaceState(player_data[p].client_fd, f, total != f->burn_total);
        }
      }
    }
    // Nothing left in it: the slot is free again
    if (!f->count[0] && !f->count[1] && !f->count[2] && !f->burn && !f->cook && !furnaceHasViewers(i)) f->used = 0;
  }
}

/* ------------------------------------------------------- falling blocks */

#define FALLING_SLOTS 8
#define FALLING_ENTITY_ID -500
#define FALLING_BLOCK_TYPE 49

static struct __attribute__((packed)) {
  short x, z;
  uint8_t y;       // where it lands
  uint16_t block;  // 0: slot free
  uint8_t ticks;   // server ticks until it lands
  uint8_t dim;
  uint8_t serial;
} falling[FALLING_SLOTS];

uint8_t isFallingBlock (int block) {
  return block == B_sand || block == B_gravel;
}

// What a falling block falls through (vanilla FallingBlock.isFree)
static uint8_t fallsThrough (int block) {
  return block == B_air || isReplaceableBlock(block) || block == B_fire || block == B_soul_fire ||
    block == B_short_grass || block == B_fern || block == B_dead_bush || block == B_snow ||
    (block >= B_water && block < B_water + 8) || isLavaId(block);
}

// Game ticks to fall `distance` blocks (FallingBlockEntity: -0.04 a tick,
// then 2% drag)
static int fallTicks (int distance) {
  float vy = 0, y = 0;
  int t = 0;
  while (y < distance && t < 400) { vy = (vy + 0.04f) * 0.98f; y += vy; t ++; }
  return t;
}

// Puts a fallen block down at x, y, z, or the first free block above it
// (up to `top`); drops it as an item if there's none
static void landFallingBlock (short x, int y, short z, int top, int block) {
  while (y <= top && y < 256 && !fallsThrough(getBlockAt(x, y, z))) y ++;
  if (y > top || y > 255) {
    dropItemFromBlock(x, top, z, block == B_sand ? I_sand : I_gravel, 1);
    return;
  }
  makeBlockChange(x, y, z, block);
}

void checkFalling (short x, int y, short z) {
  if (y < 1 || y > 255 || !isFallingBlock(getBlockAt(x, y, z))) return;
  if (!fallsThrough(getBlockAt(x, y - 1, z))) return;
  // Where the lowest one lands
  int land = y - 1;
  while (land > 0 && fallsThrough(getBlockAt(x, land - 1, z))) land --;
  // Every sand or gravel block of the column falls, each landing on the
  // one below it
  int top = y;
  while (top < 255 && isFallingBlock(getBlockAt(x, top + 1, z))) top ++;
  for (int yy = y; yy <= top; yy ++, land ++) {
    int block = getBlockAt(x, yy, z);
    makeBlockChange(x, yy, z, B_air);
    int j = -1;
    for (int k = 0; k < FALLING_SLOTS; k ++) if (falling[k].block == 0) { j = k; break; }
    if (j < 0) { landFallingBlock(x, land, z, yy, block); continue; }
    falling[j].x = x; falling[j].z = z; falling[j].y = land;
    falling[j].block = block;
    falling[j].dim = current_dimension;
    falling[j].serial ++;
    int ticks = (fallTicks(yy - land) + VANILLA_STEPS - 1) / VANILLA_STEPS;
    falling[j].ticks = ticks < 1 ? 1 : (ticks > 255 ? 255 : ticks);
    uint8_t uuid[16] = { 'f', 'a', 'l', 'l', (uint8_t)j, falling[j].serial };
    for (int i = 0; i < MAX_PLAYERS; i ++) {
      if (!playerGetsBlockUpdates(&player_data[i])) continue;
      sc_spawnEntityMoving(player_data[i].client_fd, FALLING_ENTITY_ID - j, uuid, FALLING_BLOCK_TYPE,
        x + 0.5, yy, z + 0.5, 0, 0, block_palette[block], 0, 0, 0);
    }
  }
  // Whatever stood on the column pops off (a cactus on sand)
  int above = getBlockAt(x, top + 1, z);
  if (top < 255 && isColumnBlock(above)) {
    makeBlockChange(x, top + 1, z, B_air);
    uint16_t item = getMiningResult(0, above);
    if (item) dropItemFromBlock(x, top + 1, z, item, getMiningCount(item, above));
  }
}

void fallingTick (void) {
  for (int j = 0; j < FALLING_SLOTS; j ++) {
    // Each loaded dimension's tick does its own
    if (falling[j].block == 0 || falling[j].dim != current_dimension || -- falling[j].ticks) continue;
    int block = falling[j].block;
    falling[j].block = 0;
    for (int i = 0; i < MAX_PLAYERS; i ++) {
      if (seesHere(i)) sc_removeEntity(player_data[i].client_fd, FALLING_ENTITY_ID - j);
    }
    landFallingBlock(falling[j].x, falling[j].y, falling[j].z, 255, block);
  }
}

void resetFalling (void) {
  // current_dimension is unloaded: what was falling there is lost (it
  // would have landed within seconds)
  for (int j = 0; j < FALLING_SLOTS; j ++) {
    if (falling[j].dim == current_dimension) falling[j].block = 0;
  }
}

/* ---------------------------------------------------------------- beds */

void setBedSpawn (PlayerData *player, short x, uint8_t y, short z) {
  PlayerExtra *e = &player_extra[player - player_data];
  if (e->spawn_set && e->spawn_x == x && e->spawn_y == y && e->spawn_z == z) return;
  e->spawn_set = 1;
  e->spawn_x = x;
  e->spawn_y = y;
  e->spawn_z = z;
  sc_systemChatOverlay(player->client_fd, "Respawn point set");
}

// A bed's head (any colour, facing any way): *fdx, *fdz point to its foot
static uint8_t bedHeadAt (int block, int *fdx, int *fdz) {
  int dy; uint8_t head;
  if (!isBedBlock(block) || !pairedHalfOf(block, fdx, &dy, fdz, &head)) return false;
  return head;
}

static uint8_t standable (int x, int y, int z) {
  if (y < 1 || y > 254) return false;
  int below = getBlockAt(x, y - 1, z);
  return isPassableSpawnBlock(getBlockAt(x, y, z)) && isPassableSpawnBlock(getBlockAt(x, y + 1, z)) &&
    !isPassableBlock(below);
}

uint8_t bedRespawn (PlayerData *player) {
  PlayerExtra *e = &player_extra[player - player_data];
  if (!e->spawn_set || current_dimension != DIM_overworld) return false;
  short hx = e->spawn_x, hz = e->spawn_z;
  uint8_t hy = e->spawn_y;
  int fdx, fdz;
  if (bedHeadAt(getBlockAt(hx, hy, hz), &fdx, &fdz)) {
    // Next to the bed, around the head then the foot, like vanilla's
    // BedBlock.findStandUpPosition; else on top of the bed. The offsets
    // are for a foot south of the head (0, 1), turned to the bed's facing.
    static const int8_t around[][2] = { {-1, 0}, {1, 0}, {-1, 1}, {1, 1}, {0, -1}, {0, 2}, {-1, -1}, {1, -1}, {-1, 2}, {1, 2} };
    for (int dy = 0; dy <= 1; dy ++) {
      for (size_t k = 0; k < sizeof(around) / sizeof(around[0]); k ++) {
        int a = around[k][0], b = around[k][1];
        int x = hx + a * fdz + b * fdx, z = hz + b * fdz - a * fdx;
        for (int yy = hy - dy; yy <= hy + dy; yy += (dy ? 2 * dy : 1)) {
          if (!standable(x, yy, z)) continue;
          player->x = x; player->y = yy; player->z = z;
          player->flags &= ~0x02;
          player->grounded_y = yy;
          return true;
        }
      }
    }
    if (isPassableBlock(getBlockAt(hx, hy + 1, hz)) && isPassableBlock(getBlockAt(hx, hy + 2, hz))) {
      player->x = hx; player->y = hy + 1; player->z = hz;
      player->flags &= ~0x02;
      player->grounded_y = hy + 1;
      return true;
    }
  }
  // The bed is gone or blocked: world spawn, and vanilla's "You have no
  // home bed or charged respawn anchor, or it was obstructed" (game event 0)
  e->spawn_set = 0;
  int fd = player->client_fd;
  writeVarInt(fd, 6);
  writeByte(fd, 0x22);
  writeByte(fd, 0);
  writeFloat(fd, 0.0f);
  return false;
}

/* -------------------------------------------------------- advancements */

typedef struct {
  const char *id;    // without "minecraft:"
  const char *stem;  // translation key stem, NULL: the id with '.' for '/'
  int16_t parent;    // index, -1 for a tab's root
  uint16_t icon;     // item protocol ID
  uint8_t flags;     // 0x03 frame (0 task, 1 challenge, 2 goal), 0x04 hidden,
                     // 0x08 toast, 0x10 announce in chat, 0x20 root (background)
  int8_t bit;        // grant bit, -1 if bareiron never grants it
  uint8_t x;         // position on the advancements screen
  int16_t y2;        // (y in half steps)
} AdvDef;

#define ADV_TABLE
#include "advancement_data.h"

// Packets are written twice: once to measure them, then for real
static int adv_fd, adv_len;
static uint8_t adv_measure;

static void aByte (uint8_t b) { if (adv_measure) adv_len ++; else writeByte(adv_fd, b); }
static void aVar (uint32_t v) { if (adv_measure) adv_len += sizeVarInt(v); else writeVarInt(adv_fd, v); }
static void aRaw (const char *s, int n) { if (adv_measure) adv_len += n; else send_all(adv_fd, s, n); }
static void aU16 (uint16_t v) { aByte(v >> 8); aByte(v & 0xFF); }
static void aU32 (uint32_t v) { aU16(v >> 16); aU16(v & 0xFFFF); }
static void aU64 (uint64_t v) { aU32(v >> 32); aU32(v & 0xFFFFFFFF); }
static void aFloat (float f) { uint32_t v; memcpy(&v, &f, 4); aU32(v); }
static void aStr (const char *s) { int n = strlen(s); aVar(n); aRaw(s, n); }
static void aIdent (const char *id) { int n = strlen(id); aVar(10 + n); aRaw("minecraft:", 10); aRaw(id, n); }

// NBT: a named tag's header
static void nName (uint8_t tag, const char *name) { aByte(tag); aU16(strlen(name)); aRaw(name, strlen(name)); }
static void nString (const char *name, const char *value) { nName(8, name); aU16(strlen(value)); aRaw(value, strlen(value)); }

// "advancements.<stem>.<suffix>" as an NBT string value
static void nKey (const char *name, const AdvDef *d, const char *suffix) {
  const char *stem = d->stem ? d->stem : d->id;
  int n = strlen(stem), s = strlen(suffix);
  nName(8, name);
  aU16(13 + n + 1 + s);
  aRaw("advancements.", 13);
  for (int i = 0; i < n; i ++) aByte(stem[i] == '/' ? '.' : stem[i]);
  aByte('.');
  aRaw(suffix, s);
}

static uint8_t advDone (uint32_t mask, const AdvDef *d) {
  return d->bit >= 0 && ((mask >> d->bit) & 1);
}

// Which advancements a player sees (vanilla AdvancementVisibilityEvaluator):
// done, or with a done parent or grandparent (a hidden one stops the
// search), or with a visible descendant
static void advVisible (uint32_t mask, uint32_t vis[(ADV_COUNT + 31) / 32]) {
  memset(vis, 0, ((ADV_COUNT + 31) / 32) * 4);
  for (int i = ADV_COUNT - 1; i >= 0; i --) {
    uint8_t v = (vis[i >> 5] >> (i & 31)) & 1;
    for (int n = i, k = 0; !v && n >= 0 && k <= 2; k ++) {
      const AdvDef *d = &adv_defs[n];
      if (advDone(mask, d)) v = 1;
      else if (d->flags & 0x04) break;
      n = d->parent;
    }
    if (!v) continue;
    vis[i >> 5] |= 1u << (i & 31);
    if (adv_defs[i].parent >= 0) vis[adv_defs[i].parent >> 5] |= 1u << (adv_defs[i].parent & 31);
  }
}

static void advBody (uint8_t reset, uint32_t old_mask, uint32_t new_mask) {
  uint32_t vis_old[(ADV_COUNT + 31) / 32], vis_new[(ADV_COUNT + 31) / 32];
  advVisible(new_mask, vis_new);
  if (reset) memset(vis_old, 0, sizeof(vis_old));
  else advVisible(old_mask, vis_old);
  aByte(reset);
  int added = 0;
  for (int i = 0; i < ADV_COUNT; i ++) added += ((vis_new[i >> 5] & ~vis_old[i >> 5]) >> (i & 31)) & 1;
  aVar(added);
  int root = -1;
  for (int i = 0; i < ADV_COUNT; i ++) {
    const AdvDef *d = &adv_defs[i];
    if (d->parent < 0) root ++;
    if (!(((vis_new[i >> 5] & ~vis_old[i >> 5]) >> (i & 31)) & 1)) continue;
    aIdent(d->id);
    aByte(d->parent >= 0);
    if (d->parent >= 0) aIdent(adv_defs[d->parent].id);
    aByte(1); // display
    aByte(10); nKey("translate", d, "title"); aByte(0);
    aByte(10); nKey("translate", d, "description"); aByte(0);
    aVar(1); aVar(d->icon); aVar(0); aVar(0); // icon (an item stack)
    aVar(d->flags & 0x03);
    aU32(((d->flags & 0x20) ? 0x01 : 0) | ((d->flags & 0x08) ? 0x02 : 0) | ((d->flags & 0x04) ? 0x04 : 0));
    if (d->flags & 0x20) aStr(adv_backgrounds[root]);
    aFloat(d->x);
    aFloat(d->y2 / 2.0f);
    aVar(1); aVar(1); aStr("done"); // requirements: the one criterion
    aByte(0); // no telemetry
  }
  aVar(0); // nothing removed
  int progress = 0;
  for (int i = 0; i < ADV_COUNT; i ++) {
    const AdvDef *d = &adv_defs[i];
    if (advDone(new_mask, d) && (reset || !advDone(old_mask, d))) progress ++;
  }
  aVar(progress);
  for (int i = 0; i < ADV_COUNT; i ++) {
    const AdvDef *d = &adv_defs[i];
    if (!advDone(new_mask, d) || (!reset && advDone(old_mask, d))) continue;
    aIdent(d->id);
    aVar(1);
    aStr("done");
    aByte(1);
    aU64(1764000000000ULL + (uint64_t)(get_program_time() / 1000)); // when (ms)
  }
  // Toasts only for new ones: vanilla's first packet of a login (reset)
  // shows none
  aByte(!reset);
}

static void sendAdvancements (int fd, uint8_t reset, uint32_t old_mask, uint32_t new_mask) {
  adv_measure = true; adv_len = 0;
  advBody(reset, old_mask, new_mask);
  int len = adv_len;
  adv_measure = false; adv_fd = fd;
  writeVarInt(fd, 1 + len);
  writeByte(fd, 0x7B);
  advBody(reset, old_mask, new_mask);
}

// "<name> has made the advancement [<title>]", with the title's hover
// text, like vanilla (chat.type.advancement.task / goal / challenge)
static void announceBody (PlayerData *player, const AdvDef *d) {
  uint8_t frame = d->flags & 0x03;
  const char *color = frame == 1 ? "dark_purple" : "green";
  aByte(10);
  nString("translate", frame == 1 ? "chat.type.advancement.challenge" : frame == 2 ? "chat.type.advancement.goal" : "chat.type.advancement.task");
  nName(9, "with"); aByte(10); aU32(2);
    nString("text", player->name); aByte(0);
    nString("translate", "chat.square_brackets");
    nString("color", color);
    nName(9, "with"); aByte(10); aU32(1);
      nKey("translate", d, "title");
      nName(10, "hover_event");
        nString("action", "show_text");
        nName(10, "value");
          nKey("translate", d, "title");
          nString("color", color);
          nName(9, "extra"); aByte(10); aU32(2);
            nString("text", "\n"); aByte(0);
            nKey("translate", d, "description"); aByte(0);
        aByte(0); // value
      aByte(0); // hover_event
      aByte(0); // the title
    aByte(0); // the brackets
  aByte(0);
  aByte(0); // not an overlay
}

static void announce (PlayerData *player, const AdvDef *d) {
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    int fd = player_data[i].client_fd;
    if (!isInPlayState(fd) || (player_data[i].flags & 0x20)) continue;
    adv_measure = true; adv_len = 0;
    announceBody(player, d);
    int len = adv_len;
    adv_measure = false; adv_fd = fd;
    writeVarInt(fd, 1 + len);
    writeByte(fd, 0x72);
    announceBody(player, d);
  }
}

void advancementsJoin (PlayerData *player) {
  sendAdvancements(player->client_fd, true, 0, player_extra[player - player_data].advancements);
}

void grantAdvancement (PlayerData *player, int bit) {
  if (bit < 0 || bit >= ADV_GRANTS || player->client_fd == -1) return;
  PlayerExtra *e = &player_extra[player - player_data];
  uint32_t old = e->advancements;
  if (old & (1u << bit)) return;
  e->advancements = old | (1u << bit);
  // Saved soon, so a reboot can't make it look new again (it would be
  // announced a second time)
  requestPlayerDataSave();
  // Still logging in: they get it with the rest when they join
  if (!isInPlayState(player->client_fd) || (player->flags & 0x20)) return;
  sendAdvancements(player->client_fd, false, old, e->advancements);
  for (int i = 0; i < ADV_COUNT; i ++) {
    if (adv_defs[i].bit == bit && (adv_defs[i].flags & 0x10)) announce(player, &adv_defs[i]);
  }
}

void advancementKill (PlayerData *killer, uint8_t hostile) {
  if (killer == NULL) return;
  grantAdvancement(killer, ADV_ADVENTURE_ROOT);
  if (hostile) grantAdvancement(killer, ADV_ADVENTURE_KILL_A_MOB);
}

void advancementsScan (PlayerData *player) {
  uint8_t netherite = 0;
  for (int i = 0; i < 41; i ++) {
    if (player->inventory_count[i] == 0) continue;
    int bit = -1;
    switch (player->inventory_items[i]) {
      case I_crafting_table: bit = ADV_STORY_ROOT; break;
      case I_cobblestone: case I_blackstone: case I_cobbled_deepslate: bit = ADV_STORY_MINE_STONE; break;
      case I_stone_pickaxe: bit = ADV_STORY_UPGRADE_TOOLS; break;
      case I_iron_ingot: bit = ADV_STORY_SMELT_IRON; break;
      case I_iron_helmet: case I_iron_chestplate: case I_iron_leggings: case I_iron_boots: bit = ADV_STORY_OBTAIN_ARMOR; break;
      case I_lava_bucket: bit = ADV_STORY_LAVA_BUCKET; break;
      case I_iron_pickaxe: bit = ADV_STORY_IRON_TOOLS; break;
      case I_diamond: bit = ADV_STORY_MINE_DIAMOND; break;
      case I_obsidian: bit = ADV_STORY_FORM_OBSIDIAN; break;
      case I_diamond_helmet: case I_diamond_chestplate: case I_diamond_leggings: case I_diamond_boots: bit = ADV_STORY_SHINY_GEAR; break;
      case I_blaze_rod: bit = ADV_NETHER_OBTAIN_BLAZE_ROD; break;
      case I_crying_obsidian: bit = ADV_NETHER_OBTAIN_CRYING_OBSIDIAN; break;
      case I_ancient_debris: bit = ADV_NETHER_OBTAIN_ANCIENT_DEBRIS; break;
      case I_dragon_egg: bit = ADV_END_DRAGON_EGG; break;
      case I_netherite_helmet: netherite |= 1; break;
      case I_netherite_chestplate: netherite |= 2; break;
      case I_netherite_leggings: netherite |= 4; break;
      case I_netherite_boots: netherite |= 8; break;
      default: break;
    }
    if (bit >= 0) grantAdvancement(player, bit);
  }
  if (netherite == 15) grantAdvancement(player, ADV_NETHER_NETHERITE_ARMOR);
  // Where they are
  if (current_dimension == DIM_the_nether) {
    grantAdvancement(player, ADV_NETHER_ROOT);
    grantAdvancement(player, ADV_STORY_ENTER_THE_NETHER);
    if (isInsideNetherFortress(player->x, player->y, player->z)) grantAdvancement(player, ADV_NETHER_FIND_FORTRESS);
    if (isInsideNetherBastion(player->x, player->y, player->z)) grantAdvancement(player, ADV_NETHER_FIND_BASTION);
  } else if (current_dimension == DIM_the_end) {
    grantAdvancement(player, ADV_END_ROOT);
    grantAdvancement(player, ADV_STORY_ENTER_THE_END);
  } else if (isInsideStronghold(player->x, player->y, player->z)) {
    grantAdvancement(player, ADV_STORY_FOLLOW_ENDER_EYE);
  }
}
