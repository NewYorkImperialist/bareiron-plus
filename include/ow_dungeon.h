#ifndef H_OW_DUNGEON
#define H_OW_DUNGEON

#include <stdint.h>
#include "globals.h"

/*
 * Dungeons (src/ow_dungeon.c): vanilla 1.21.8's monster_room feature
 * (MonsterRoomFeature) with its placement (10 tries per chunk, anywhere in
 * the chunk, Y 0 to 319) on the decoration random of each chunk, over this
 * server's terrain. A room needs solid ground under it and a solid roof,
 * and 1 to 5 openings into air around its walls: in practice, where it cuts
 * into a cave. Its spawner makes skeletons, zombies or spiders (1 : 2 : 1)
 * with vanilla's spawner rules. Nothing is stored: rooms are a function of
 * the seed and the terrain (the board and the VM proxy agree).
 */

#define DG_SKELETON 0
#define DG_ZOMBIE 1
#define DG_SPIDER 2

typedef struct {
  int32_t x, z;          // the spawner (the room's middle, on its floor)
  int16_t y;
  uint8_t rx, rz;        // half sizes of the inside (2 or 3): the walls are rx + 1 away
  uint8_t mob;           // DG_*
  uint8_t nchest;
  int8_t chest[2][2];    // chests: dx, dz from the spawner (at y)
} ODungeon;

// The dungeons whose spawner is in chunk (cx, cz) (cached), into out:
// returns how many (up to DG_MAX_PER_CHUNK)
#define DG_MAX_PER_CHUNK 2
int dungeonsInChunk (int cx, int cz, ODungeon *out);

// Lays the dungeons that reach the box (inside one chunk column) over the
// blocks so far: put(ctx, x, y, z, block)
typedef void (*DGPutFn) (void *ctx, int x, int y, int z, block_t b);
void dungeonRender (int x0, int y0, int z0, int x1, int y1, int z1, DGPutFn put, void *ctx);

// Chests of dungeons in the column box: fills up to max, returns how many
int dungeonChests (int x0, int z0, int x1, int z1, int32_t *xs, int16_t *ys, int32_t *zs, int max);
// Spawners in the 16x16 column at x0, z0 (their mob in *mob, DG_*)
int dungeonSpawners (int x0, int z0, int32_t *xs, int16_t *ys, int32_t *zs, uint8_t *mobs, int max);

// The spawners' mobs (vanilla's BaseSpawner rules), once per server tick
void tickDungeonSpawners (void);
// Forgets the spawners' timers (dimension change)
void resetDungeonSpawners (void);

#endif
