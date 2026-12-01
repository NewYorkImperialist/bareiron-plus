#ifndef H_DRAGON
#define H_DRAGON

#include <stdint.h>

#include "globals.h"

/*
 * The Ender Dragon (src/dragon.c): one dragon in the End, with a boss bar,
 * vanilla's phases (circling, strafing with fireballs, perching on the exit
 * portal with its breath, charging), healing from end crystals, and the
 * death animation that opens the exit portal. Whether it has been killed
 * is saved in DRAGON_FILE next to the world files.
 */

// The dragon's entity ID. The client numbers its 8 parts DRAGON_ENTITY_ID
// + 1 ... + 8 (head, neck, body, 3 tail pieces, 2 wings) and players attack
// those IDs. Then its fireball and the 2 clouds of dragon's breath.
#define DRAGON_ENTITY_ID -300
#define DRAGON_PART_COUNT 8
#define DRAGON_FIREBALL_ENTITY_ID -310
#define DRAGON_CLOUD_ENTITY_ID -311 // and -312

// Holds whether the dragon was killed and its health (under FS_DIR on the
// ESP32, like serialize.c's files). /newworld should move it aside with the
// other world files, so a new world gets a new dragon.
#define DRAGON_FILE "dragon.bin"

// Once per server tick while the group is in the End
void dragonTick (void);
// A player arrived (joined, respawned, changed dimension): in the End they
// get the dragon and its boss bar, anywhere else the boss bar goes away.
// Called at the end of spawnPlayer.
void dragonPlayerEntered (int client_fd);
// A player attacked an entity: returns 1 if it was the dragon or one of
// its parts (the head takes full damage, the rest damage / 4 + 1)
uint8_t handleDragonHit (int entity_id, PlayerData *attacker);
// Damage of a player's melee attack on the dragon, 0 during the attack
// cooldown rules (procedures.c: held item, attack charge, criticals).
// Starts the cooldown over like any attack.
float dragonPlayerAttackDamage (PlayerData *player);
// A projectile moving from x, y, z by dx, dy, dz this step: returns 1 if it
// hit the dragon (remove the projectile), after dealing `damage` the way
// vanilla does (head full, other parts damage / 4 + 1; nothing while the
// dragon is perched, arrows glance off). shooter may be NULL.
uint8_t dragonProjectileHit (float x, float y, float z, float dx, float dy, float dz, float damage, PlayerData *shooter);
// An explosion of `power` at cx, cy, cz (src/explosion.c): the parts in
// reach take vanilla explosion damage (head full, other parts / 4 + 1; the
// most any part takes), also while perched: the bed strat. source: the
// player credited, or NULL.
void dragonExplosionHit (double cx, double cy, double cz, float power, PlayerData *source);
// An end crystal at x, y, z was destroyed: if it was healing the dragon,
// the dragon takes 10 damage (vanilla)
void dragonCrystalDestroyed (int x, int y, int z);
// Owner command "!dragon [<hp>|reset|land|perch|charge|strafe]"; args
// follow "!dragon"
void handleDragonCommand (PlayerData *player, const char *args);

#endif
