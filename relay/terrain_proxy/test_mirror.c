/*
 * Checks that the proxy's copy of the block changes (tp_world_block_update,
 * tp_world_sync) gives the same chunks and blocks as the board's own
 * storeBlockChange, in all three dimensions, with chests, torches and
 * changes back to terrain. Run with test_mirror.sh (builds it and runs it in
 * a temporary directory, since the board code writes its world files).
 * Also checks what proxy.py's workers and chunk cache rely on: a chunk built
 * from only its column's block changes (tp_world_column_changes) is the
 * same, byte for byte, as one built with the whole list, and tp_chunk's
 * section cache gives the board's bytes (tp_capture_globals_chunk is the
 * board's path, uncached).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "globals.h"
#include "registries.h"
#include "tools.h"
#include "worldgen.h"
#include "procedures.h"
#include "dimension.h"
#include "blockstore.h"

typedef struct TPWorld TPWorld;
TPWorld *tp_world_new (void);
int tp_world_sync (TPWorld *w, uint32_t seed_raw, int dimension, const uint8_t *entries, int n);
int tp_world_block_update (TPWorld *w, int x, int y, int z, int state);
int tp_world_block_at (TPWorld *w, int x, int y, int z);
int tp_chunk (TPWorld *w, int cx, int cz, uint8_t *out, int cap);
void tp_invalidate (void);
int tp_capture_globals_chunk (int cx, int cz, uint8_t *out, int cap);
int tp_world_column_changes (TPWorld *w, int cx, int cz, uint8_t *out, int cap);
int structChests (int32_t x0, int32_t z0, int32_t *xs, int16_t *ys, int32_t *zs, int max);

static BlockChange board[MAX_BLOCK_CHANGES];
static int board_count = 0;
static uint8_t board_dim;

// Puts the board's state into the globals (the library shares them)
static void boardIn (void) {
  setBlockChanges(board, board_count);
  current_dimension = board_dim;
  tp_invalidate();
}
static void boardOut (void) {
  board_count = block_changes_count;
  copyBlockChanges(board);
  for (int i = board_count; i < MAX_BLOCK_CHANGES; i ++) board[i] = (BlockChange){ 0, 0, 0, B_NONE };
  tp_invalidate();
}

// The entries sc_terrainSync streams
static int syncEntries (uint8_t *out) {
  int n = 0;
  for (int i = 0; i < board_count; i ++) {
    if (board[i].block == B_NONE) continue;
    memcpy(out + n * sizeof(BlockChange), &board[i], sizeof(BlockChange));
    n ++;
    if (board[i].block == B_chest) i += 14;
  }
  return n;
}

static uint8_t a[1 << 20], b[1 << 20], c3[1 << 20], entries[MAX_BLOCK_CHANGES * sizeof(BlockChange)];
static uint8_t colent[MAX_BLOCK_CHANGES * sizeof(BlockChange)];
static uint32_t cur_seed;
static int cur_dim, column_checks = 0;

/*
 * Same packets? Chunk Data and Update Light must match byte for byte; the
 * torch Block Updates after them may come in another order (the board
 * reuses free slots of its list, the proxy appends), which is the same for
 * the client: compared as a sorted list.
 */
typedef struct { const uint8_t *p; int n; } Pkt;
static int splitPackets (const uint8_t *d, int len, Pkt *out, int max) {
  int pos = 0, k = 0;
  while (pos < len && k < max) {
    uint32_t v = 0; int shift = 0;
    while (d[pos] & 0x80) { v |= (d[pos ++] & 0x7F) << shift; shift += 7; }
    v |= d[pos ++] << shift;
    out[k].p = d + pos; out[k].n = v; k ++;
    pos += v;
  }
  return k;
}
static int pktCmp (const void *x, const void *y) {
  const Pkt *a = x, *b = y;
  if (a->n != b->n) return a->n - b->n;
  return memcmp(a->p, b->p, a->n);
}
static int samePackets (const uint8_t *a, int na, const uint8_t *b, int nb) {
  static Pkt pa[4096], pb[4096];
  if (na != nb) return 0;
  int ka = splitPackets(a, na, pa, 4096), kb = splitPackets(b, nb, pb, 4096);
  if (ka != kb) return 0;
  int first = 0; // Chunk Data (+ Update Light): in order
  while (first < ka && pa[first].p[0] != 0x08) {
    if (pktCmp(&pa[first], &pb[first])) return 0;
    first ++;
  }
  qsort(pa + first, ka - first, sizeof(Pkt), pktCmp);
  qsort(pb + first, kb - first, sizeof(Pkt), pktCmp);
  for (int i = first; i < ka; i ++) if (pktCmp(&pa[i], &pb[i])) return 0;
  return 1;
}

static int compareChunks (TPWorld *w, int r, const char *what) {
  int bad = 0;
  for (int cx = -r; cx <= r; cx ++) for (int cz = -r; cz <= r; cz ++) {
    boardIn();
    int na = tp_capture_globals_chunk(cx, cz, a, sizeof(a));
    int nb = tp_chunk(w, cx, cz, b, sizeof(b));
    if (!samePackets(a, na, b, nb)) {
      if (bad < 3) printf("  %s: chunk %d,%d differs (%d vs %d bytes)\n", what, cx, cz, na, nb);
      bad ++;
    }
    // The same chunk from only its column's block changes (a worker's job)
    int ne = tp_world_column_changes(w, cx, cz, colent, MAX_BLOCK_CHANGES);
    TPWorld *wc = tp_world_new();
    tp_world_sync(wc, cur_seed, cur_dim, colent, ne);
    int nc = tp_chunk(wc, cx, cz, c3, sizeof(c3));
    free(wc);
    column_checks ++;
    if (ne < 0 || nc != nb || memcmp(b, c3, nb)) {
      if (bad < 3) printf("  %s: chunk %d,%d from its %d column changes differs (%d vs %d bytes)\n", what, cx, cz, ne, nc, nb);
      bad ++;
    }
  }
  return bad;
}

int main (int argc, char **argv) {
  uint32_t seeds[2] = { INITIAL_WORLD_SEED, 12345 };
  int ops = argc > 1 ? atoi(argv[1]) : 4000;
  const block_t palette[] = { B_air, B_stone, B_dirt, B_torch, B_chest, B_oak_planks, B_cobblestone, B_water, B_obsidian,
                              B_end_portal };
  int failures = 0;
  srand(1);
  for (int si = 0; si < 2; si ++) for (int dim = 0; dim < 3; dim ++) {
    world_seed_raw = seeds[si];
    world_seed = (uint32_t)splitmix64(world_seed_raw);
    board_dim = dim;
    board_count = 0;
    for (int i = 0; i < MAX_BLOCK_CHANGES; i ++) board[i].block = B_NONE;
    TPWorld *w = tp_world_new();
    tp_world_sync(w, seeds[si], dim, NULL, 0);
    cur_seed = seeds[si];
    cur_dim = dim;
    int ylo = dim == DIM_the_end ? 40 : (dim == DIM_the_nether ? 20 : 50);
    int checks = 0, bad = 0, chests = 0;
    for (int op = 1; op <= ops; op ++) {
      int x = rand() % 64 - 32, z = rand() % 64 - 32, y = ylo + rand() % 40;
      block_t block;
      boardIn();
      // Now and then a natural chest of the area instead (opened or broken)
      if (rand() % 16 == 0) {
        int32_t xs[8], zs[8]; int16_t ys[8];
        int n = structChests((rand() % 8 - 4) * 16, (rand() % 8 - 4) * 16, xs, ys, zs, 8);
        if (n > 0 && ys[0] >= 0 && ys[0] < 256 && xs[0] >= -32768 && xs[0] < 32768 && zs[0] >= -32768 && zs[0] < 32768) {
          x = xs[0]; y = ys[0]; z = zs[0];
        }
      }
      if (rand() % 4 == 0) block = getTerrainBlock(x, y, z); // back to terrain: the entry goes away
      else block = palette[rand() % (sizeof(palette) / sizeof(palette[0]))];
      if (block == B_chest) chests ++;
      // The board: makeBlockChange = Block Update to everyone + storeBlockChange
      storeBlockChange(x, y, z, block);
      boardOut();
      // The proxy hears the Block Update
      tp_world_block_update(w, x, y, z, block_palette[block]);
      if (op % (ops / 4) == 0) {
        checks ++;
        bad += compareChunks(w, 3, "block updates");
        // Every block of the edited area, both ways
        for (int bx = -33; bx <= 33; bx ++) for (int bz = -33; bz <= 33; bz ++) for (int by = ylo - 1; by <= ylo + 41; by ++) {
          boardIn();
          int want = getBlockAt(bx, by, bz);
          int got = tp_world_block_at(w, bx, by, bz);
          if (want != got) { if (bad < 3) printf("  block %d %d %d: board %d proxy %d\n", bx, by, bz, want, got); bad ++; }
        }
        // A fresh sync of the board's list
        int n = syncEntries(entries);
        TPWorld *w2 = tp_world_new();
        tp_world_sync(w2, seeds[si], dim, entries, n);
        bad += compareChunks(w2, 3, "sync");
        free(w2);
      }
    }
    printf("seed %u dim %d: %d ops (%d chests), %d checks, %d board entries, %s\n", seeds[si], dim, ops, chests,
           checks, board_count, bad ? "MISMATCH" : "ok");
    failures += bad;
    free(w);
  }
  printf("%d chunks also checked from their column's changes only\n", column_checks);
  printf(failures ? "FAIL\n" : "PASS\n");
  return failures ? 1 : 0;
}
