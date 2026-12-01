#ifndef H_VANILLA
#define H_VANILLA

#include <stdint.h>
#include <stddef.h>
#include "globals.h"
#include "advancement_data.h"

/*
 * Small vanilla behaviors (src/vanilla.c): hunger and food effects,
 * furnaces that take time, the bed respawn point, falling sand and gravel,
 * and advancements.
 */

// Saved per player after player_data in world.bin (see serialize.c), so
// PlayerData's layout doesn't change
typedef struct __attribute__((packed)) {
  uint32_t advancements; // granted advancements, by grant bit (advancement_data.h)
  short spawn_x, spawn_z; // the bed respawn point: the bed's head
  uint8_t spawn_y;
  uint8_t spawn_set;     // 1 while a bed respawn point is set (Overworld)
  uint8_t furnace;       // furnace slot + 1 open in craft_items[0..2], 0 none
} PlayerExtra;
extern PlayerExtra player_extra[MAX_PLAYERS];

// The saved block after player_data in world.bin (see serialize.c):
// writes it (returns nonzero on failure), reads it (an older save without
// it leaves everything cleared), and hashes it into `hash` (FNV-1a)
#include <stdio.h>
int vanillaWrite (FILE *file);
void vanillaRead (FILE *file);
uint32_t vanillaHash (uint32_t hash);
// The same block as bytes: its size, and a copy of it (what vanillaWrite
// writes), for saves written a piece per tick (serialize.c)
size_t vanillaSaveSize (void);
void vanillaSnapshot (uint8_t *out);
// A new player_data slot
void vanillaNewPlayer (int p);

// Per-player state that starts over on login, respawn and death
void vanillaResetPlayer (int p);

/* ---------- hunger and effects ---------- */
// Exhaustion, in thousandths (vanilla: 4.0 takes a saturation or food point)
void addExhaustion (PlayerData *player, uint16_t milli);
// Exhaustion a hit of this damage type causes (damage_type "exhaustion")
uint16_t damageExhaustion (uint8_t damage_type);
// Each server tick: food, regeneration, starvation, effects
void vanillaFoodTick (PlayerData *player);
// A movement packet with a position (sprinting and swimming cost food)
void vanillaMovement (PlayerData *player, double x, double z, uint8_t on_ground, uint8_t in_water);
// Whether a movement packet gave the position since the last (re)spawn
uint8_t vanillaKnowsPosition (PlayerData *player);
// Exact x/z and the last movement packet's step (vanilla's known movement)
uint8_t vanillaExactXZ (PlayerData *player, float *x, float *z, float *mx, float *mz);
// Absorption takes its share of a hit first; returns what's left
float absorbDamage (PlayerData *player, float amount);
// Fire Resistance (potions): for this many vanilla ticks (or longer if it
// has more left), whether the player has it, and the damage it stops (the
// is_fire damage type tag)
void giveFireResistance (PlayerData *player, uint16_t ticks);
uint8_t hasFireResistance (PlayerData *player);
uint8_t isFireDamage (uint8_t damage_type);
// Foods eaten even at full hunger (golden apples, chorus fruit)
uint8_t canAlwaysEat (uint16_t item);
// Wither I for this many seconds (a wither skeleton's hit, up to 12)
void applyWither (PlayerData *player, uint8_t seconds);
// A spectral arrow hit the player: the Glowing effect for `ticks` (20 a second)
void applyGlowingEffect (PlayerData *player, int ticks);
// Effects of a food that was just eaten (golden apples, poison...)
void applyFoodEffects (PlayerData *player, uint16_t item);
// The "using an item" flags others see (eating, a raised shield): bit 0
// using, bit 1 off hand
void broadcastUsingItem (PlayerData *player, uint8_t flags);
// Each server tick while eating (ticks: server ticks since it started)
void eatingTick (PlayerData *player, uint16_t ticks);
// Blocks whose inside suffocates (vanilla isSuffocating)
uint8_t isSuffocatingBlock (int block);

/* ---------- furnaces ---------- */
// Opens the furnace at x, y, z for the player; 0 if there's no room for it
// (it then works the old way, instantly)
uint8_t furnaceOpen (PlayerData *player, short x, uint8_t y, short z);
// After a click in the furnace window; 0 if the player has no furnace open
uint8_t furnaceAfterClick (PlayerData *player);
// Puts the open furnace's items back in it (not in the inventory)
void furnaceDetach (PlayerData *player);
// A block change at x, y, z: a furnace that's gone drops its items
void furnaceBlockChanged (short x, uint8_t y, short z, int block);
void furnacesTick (void);

/* ---------- falling blocks ---------- */
uint8_t isFallingBlock (int block);
// Sand or gravel at x, y, z (and above) falls if nothing holds it up
void checkFalling (short x, int y, short z);
void fallingTick (void);
// current_dimension is unloaded: its falling blocks are gone
void resetFalling (void);

/* ---------- beds ---------- */
// Right-clicking a bed whose head is at x, y, z sets the respawn point
void setBedSpawn (PlayerData *player, short x, uint8_t y, short z);
// After respawnPlayer, in the Overworld: next to the bed if it's still
// there (returns 1), otherwise world spawn and vanilla's message
uint8_t bedRespawn (PlayerData *player);

/* ---------- advancements ---------- */
// The player's advancements, when they join
void advancementsJoin (PlayerData *player);
// Grants an advancement (grant bit, see advancement_data.h)
void grantAdvancement (PlayerData *player, int bit);
// Once a second: what the player carries and where they are
void advancementsScan (PlayerData *player);
// A player killed a mob (hostile or not)
void advancementKill (PlayerData *killer, uint8_t hostile);

#endif
