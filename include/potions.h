#ifndef H_POTIONS
#define H_POTIONS

#include <stdint.h>

#include "globals.h"

/*
 * Items with data components (src/potions.c): the fire resistance potion
 * and splash potion, the water bottle and the Soul Speed book that piglins
 * barter. Slots only hold an item ID and a count, so each of these is a
 * "variant" ID above the item registry, stored like any other item and
 * sent to clients as its base item (potion, splash_potion, enchanted_book)
 * plus the component that makes it what it is. They don't stack.
 */

#define VI_FIRE_RES_POTION 0xFFF0
#define VI_FIRE_RES_SPLASH 0xFFF1
#define VI_WATER_BOTTLE 0xFFF2
// Soul Speed I to III: VI_SOUL_SPEED_BOOK + level - 1
#define VI_SOUL_SPEED_BOOK 0xFFF3
#define VI_FIRST VI_FIRE_RES_POTION
#define VI_LAST (VI_SOUL_SPEED_BOOK + 2)

// Fire resistance from a potion (vanilla 3:00, the splash potion too)
#define FIRE_RES_POTION_TICKS 3600
// The splash potion's color (fire resistance, 0xFF9900): its burst
#define FIRE_RES_COLOR 0xFF9900

static inline uint8_t isVariantItem (uint16_t item) {
  return item >= VI_FIRST && item <= VI_LAST;
}
// The registry item a variant is sent as (other items: themselves)
uint16_t variantBase (uint16_t item);
// Drunk like food (the use animation is the client's): fire resistance
// potions and water bottles
uint8_t isDrinkable (uint16_t item);

// Slot data after the count: the item ID and its component patch (none
// for ordinary items)
int sizeItemWire (uint16_t item);
void writeItemWire (int client_fd, uint16_t item);

// Click Container reports items without their components (only hashes).
// The variants a click can move are the ones in the slots it changed and
// on the cursor before it: those go in a pool, and each reported base item
// takes its variant back out (the one that was in that slot first).
typedef struct {
  uint16_t item[6];
  uint8_t n;
} VariantPool;
void variantPoolAdd (VariantPool *pool, uint16_t item);
// The variant of `reported` from the pool (prefer: the slot's old item),
// or `reported` itself if the pool has none
uint16_t variantPoolTake (VariantPool *pool, uint16_t reported, uint16_t prefer);
// Whether a reported item could stand for a variant
uint8_t isVariantBase (uint16_t item);

// /give with components: potion[potion_contents={potion:"fire_resistance"}],
// splash_potion[...], potion[...water...], enchanted_book[stored_enchantments=
// {soul_speed:2}]. The variant, or 0 for the plain item.
uint16_t variantFromGive (int id, const char *text, int len);

// Entity metadata for a thrown potion (index 8: its item), so it's drawn
// with its color
void sendThrownItem (int client_fd, int entity_id, uint16_t item);

#endif
