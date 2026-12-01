#include <string.h>

#include "globals.h"
#include "tools.h"
#include "varnum.h"
#include "registries.h"
#include "potions.h"

/*
 * Items with data components (see include/potions.h). No RAM: everything
 * here is code and constants.
 */

// data_component_type registry IDs (notchian/generated/reports/registries.json)
#define COMPONENT_STORED_ENCHANTMENTS 34
#define COMPONENT_POTION_CONTENTS 42
// potion registry IDs
#define POTION_WATER 0
#define POTION_FIRE_RESISTANCE 11
// Index in the enchantment registry bareiron sends (build_registries.js:
// only "soul_speed")
#define ENCHANT_SOUL_SPEED 0

uint16_t variantBase (uint16_t item) {
  switch (item) {
    case VI_FIRE_RES_POTION: case VI_WATER_BOTTLE: return I_potion;
    case VI_FIRE_RES_SPLASH: return I_splash_potion;
    case VI_SOUL_SPEED_BOOK: case VI_SOUL_SPEED_BOOK + 1: case VI_SOUL_SPEED_BOOK + 2: return I_enchanted_book;
    default: return item;
  }
}

uint8_t isDrinkable (uint16_t item) {
  return item == VI_FIRE_RES_POTION || item == VI_WATER_BOTTLE;
}

uint8_t isVariantBase (uint16_t item) {
  return item == I_potion || item == I_splash_potion || item == I_enchanted_book;
}

// The component data of a variant (after its type ID), and its length
static int variantComponent (uint16_t item, uint8_t *type, uint8_t data[5]) {
  if (item == VI_FIRE_RES_POTION || item == VI_FIRE_RES_SPLASH || item == VI_WATER_BOTTLE) {
    // PotionContents: Optional<potion> (VarInt registry ID), Optional<int>
    // custom color, List<effect> custom effects, Optional<String> name
    *type = COMPONENT_POTION_CONTENTS;
    data[0] = 1;
    data[1] = item == VI_WATER_BOTTLE ? POTION_WATER : POTION_FIRE_RESISTANCE;
    data[2] = 0; data[3] = 0; data[4] = 0;
    return 5;
  }
  // ItemEnchantments: a map of (VarInt enchantment ID, VarInt level)
  *type = COMPONENT_STORED_ENCHANTMENTS;
  data[0] = 1;
  data[1] = ENCHANT_SOUL_SPEED;
  data[2] = (uint8_t)(item - VI_SOUL_SPEED_BOOK + 1);
  return 3;
}

int sizeItemWire (uint16_t item) {
  if (!isVariantItem(item)) return sizeVarInt(item) + 2;
  uint8_t type, data[5];
  int len = variantComponent(item, &type, data);
  return sizeVarInt(variantBase(item)) + 2 + 1 + len;
}

void writeItemWire (int client_fd, uint16_t item) {
  if (!isVariantItem(item)) {
    writeVarInt(client_fd, item);
    writeByte(client_fd, 0); // no components added
    writeByte(client_fd, 0); // or removed
    return;
  }
  uint8_t type, data[5];
  int len = variantComponent(item, &type, data);
  writeVarInt(client_fd, variantBase(item));
  writeByte(client_fd, 1);
  writeByte(client_fd, 0);
  writeByte(client_fd, type);
  send_all(client_fd, data, len);
}

void variantPoolAdd (VariantPool *pool, uint16_t item) {
  if (isVariantItem(item) && pool->n < sizeof(pool->item) / sizeof(pool->item[0])) pool->item[pool->n ++] = item;
}

uint16_t variantPoolTake (VariantPool *pool, uint16_t reported, uint16_t prefer) {
  if (!isVariantBase(reported)) return reported;
  int found = -1;
  for (int k = 0; k < pool->n; k ++) {
    if (variantBase(pool->item[k]) != reported) continue;
    if (found < 0 || pool->item[k] == prefer) found = k;
    if (pool->item[k] == prefer) break;
  }
  if (found < 0) return reported;
  uint16_t item = pool->item[found];
  pool->item[found] = pool->item[-- pool->n];
  return item;
}

// Whether `word` appears in text[0..len)
static uint8_t mentions (const char *text, int len, const char *word, int *at) {
  int wl = strlen(word);
  for (int i = 0; i + wl <= len; i ++) {
    if (!memcmp(text + i, word, wl)) { *at = i + wl; return true; }
  }
  return false;
}

uint16_t variantFromGive (int id, const char *text, int len) {
  int at;
  if (id == I_potion || id == I_splash_potion) {
    if (mentions(text, len, "fire_resistance", &at)) return id == I_potion ? VI_FIRE_RES_POTION : VI_FIRE_RES_SPLASH;
    if (id == I_potion && mentions(text, len, "water", &at)) return VI_WATER_BOTTLE;
  } else if (id == I_enchanted_book && mentions(text, len, "soul_speed", &at)) {
    for (; at < len; at ++) {
      if (text[at] >= '1' && text[at] <= '3') return VI_SOUL_SPEED_BOOK + text[at] - '1';
      if (text[at] >= '0' && text[at] <= '9') break;
    }
    return VI_SOUL_SPEED_BOOK;
  }
  return 0;
}

void sendThrownItem (int client_fd, int entity_id, uint16_t item) {
  // Set Entity Metadata: index 8, type 7 (slot), count 1, the item
  writeVarInt(client_fd, 1 + sizeVarInt(entity_id) + 2 + 1 + sizeItemWire(item) + 1);
  writeByte(client_fd, 0x5C);
  writeVarInt(client_fd, entity_id);
  writeByte(client_fd, 8);
  writeByte(client_fd, 7);
  writeByte(client_fd, 1);
  writeItemWire(client_fd, item);
  writeByte(client_fd, 0xFF);
}
