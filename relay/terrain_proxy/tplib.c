/*
 * libbareiron_terrain: the board's own terrain and chunk-packet code, built
 * for the VM terrain proxy (proxy.py loads it with ctypes).
 *
 * Every bareiron source file except main.c and tunnel.c is compiled in
 * unchanged, with tp_shim.h force-included so socket writes land in a
 * memory buffer. A chunk is produced by calling the board's own
 * sc_chunkDataAndUpdateLight, so its bytes are exactly what the board
 * would have sent (Chunk Data, Update Light, torch Block Updates).
 *
 * The board is single-world (one dimension loaded at a time), but the
 * proxy keeps one "world" per connection: its seed, dimension and its own
 * copy of the block-change list, learned from the board's bareiron:sync
 * message and then from the Block Update packets on that connection.
 * Whichever world is used is copied into the board's globals first.
 *
 * Not thread-safe: the board's code keeps its state in globals (the block
 * change pages, chunk_section, the terrain column caches, the send buffer),
 * so one process can only build one chunk at a time. proxy.py runs its
 * generators as separate worker processes, each with its own copy.
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include "globals.h"
#include "registries.h"
#include "tools.h"
#include "worldgen.h"
#include "packets.h"
#include "dimension.h"
#include "blockstore.h"

#define TP_FD 1000003 // never a real socket; nothing else is open on it

/* ---------------------------------------------------- output capture */

static uint8_t *cap_buf = NULL;
static size_t cap_len = 0, cap_cap = 0;
static int cap_overflow = 0;

ssize_t tp_capture_send (int fd, const void *buf, size_t len, int flags) {
  (void)fd; (void)flags;
  if (cap_buf == NULL || cap_len + len > cap_cap) {
    cap_overflow = 1;
    return (ssize_t)len; // swallow it; tp_chunk reports the overflow
  }
  memcpy(cap_buf + cap_len, buf, len);
  cap_len += len;
  return (ssize_t)len;
}

ssize_t tp_capture_recv (int fd, void *buf, size_t len, int flags) {
  (void)fd; (void)buf; (void)len; (void)flags;
  errno = EAGAIN;
  return -1;
}

/* ------------------------------------------------------------ worlds */

typedef struct {
  uint32_t seed_raw;
  uint8_t dimension;
  int count;
  int dirty;
  BlockChange changes[MAX_BLOCK_CHANGES];
} TPWorld;

static TPWorld *active = NULL;
static int active_valid = 0;
static uint32_t loaded_seed_raw = 0;
static int loaded_seed_valid = 0;

int tp_max_block_changes (void) { return MAX_BLOCK_CHANGES; }
int tp_entry_size (void) { return (int)sizeof(BlockChange); }

TPWorld *tp_world_new (void) {
  TPWorld *w = calloc(1, sizeof(TPWorld));
  return w;
}

void tp_world_free (TPWorld *w) {
  if (w == active) { active = NULL; active_valid = 0; }
  free(w);
}

// Puts the world's seed, dimension and block changes into the board's globals
static void activate (TPWorld *w) {
  if (!loaded_seed_valid || loaded_seed_raw != w->seed_raw) {
    world_seed_raw = w->seed_raw;
    world_seed = (uint32_t)splitmix64(w->seed_raw); // as main.c does at boot
    loaded_seed_raw = w->seed_raw;
    loaded_seed_valid = 1;
    // prepareChunkColumn caches the last column's terrain (seed-dependent):
    // make it compute some far-away column, so the next real one is fresh
    current_dimension = DIM_overworld;
    prepareChunkColumn(16 * 1000, 16 * 1000);
    prepareChunkColumn(16 * 1001, 16 * 1000);
  }
  current_dimension = w->dimension;
  if (active == w && active_valid && !w->dirty) return;
  setBlockChanges(w->changes, w->count);
  active = w;
  active_valid = 1;
  w->dirty = 0;
}

static void appendChange (TPWorld *w, short x, uint8_t y, short z, block_t block) {
  int need = block == B_chest ? 15 : 1;
  if (w->count + need > MAX_BLOCK_CHANGES) {
    // Compact: drop gaps (keeping each chest's 14 slots behind it)
    int n = 0;
    for (int i = 0; i < w->count; i ++) {
      if (w->changes[i].block == B_NONE) continue;
      if (w->changes[i].block == B_chest) {
        for (int k = 0; k < 15 && i + k < w->count; k ++) w->changes[n ++] = w->changes[i + k];
        i += 14;
        continue;
      }
      w->changes[n ++] = w->changes[i];
    }
    w->count = n;
    if (w->count + need > MAX_BLOCK_CHANGES) return; // full, like the board
  }
  BlockChange *c = &w->changes[w->count ++];
  c->x = x; c->y = y; c->z = z; c->block = block;
  if (block == B_chest) {
    for (int k = 0; k < 14; k ++) {
      BlockChange *f = &w->changes[w->count ++];
      f->x = 0; f->y = 0; f->z = 0; f->block = B_NONE;
    }
  }
}

/*
 * Replaces the world's state with the board's: raw seed, dimension and its
 * block changes as 7-byte BlockChange entries (chest item entries already
 * left out by the board). Returns 0, or -1 if the list doesn't fit.
 */
int tp_world_sync (TPWorld *w, uint32_t seed_raw, int dimension, const uint8_t *entries, int n) {
  w->seed_raw = seed_raw;
  w->dimension = (uint8_t)dimension;
  w->count = 0;
  w->dirty = 1;
  int ok = 0;
  for (int i = 0; i < n; i ++) {
    BlockChange c;
    memcpy(&c, entries + i * sizeof(BlockChange), sizeof(BlockChange));
    if (c.block == B_NONE || c.block >= B_COUNT) continue;
    if (w->count + (c.block == B_chest ? 15 : 1) > MAX_BLOCK_CHANGES) { ok = -1; break; }
    appendChange(w, c.x, c.y, c.z, c.block);
  }
  if (active == w) active_valid = 0;
  return ok;
}

// Internal block id for a protocol block state, or -1
static int16_t state_to_block[65536];
static int state_map_ready = 0;
static void buildStateMap (void) {
  for (int i = 0; i < 65536; i ++) state_to_block[i] = -1;
  // Lowest internal id wins for duplicate states (none expected)
  for (int b = B_COUNT - 1; b >= 0; b --) state_to_block[block_palette[b]] = b;
  // The board only sends double chest halves (chestLook): they're chests
  state_to_block[block_palette[B_chest_left]] = B_chest;
  state_to_block[block_palette[B_chest_right]] = B_chest;
  state_map_ready = 1;
}

// Number of protocol states shared by two internal blocks (for diagnostics)
int tp_palette_duplicates (void) {
  int dup = 0;
  for (int a = 0; a < B_COUNT; a ++)
    for (int b = a + 1; b < B_COUNT; b ++)
      if (block_palette[a] == block_palette[b]) dup ++;
  return dup;
}

int tp_state_to_block (int state) {
  if (!state_map_ready) buildStateMap();
  if (state < 0 || state > 65535) return -1;
  return state_to_block[state];
}

/*
 * A Block Update the board sent: records it the way storeBlockChange does
 * (one entry per position; a block equal to the terrain removes the entry).
 * Returns 1 if recorded, 0 if ignored (outside the stored range), -1 if the
 * state is unknown.
 */
int tp_world_block_update (TPWorld *w, int x, int y, int z, int state) {
  int block = tp_state_to_block(state);
  if (block < 0) return -1;
  if (y < 0 || y > 255 || x < -32768 || x > 32767 || z < -32768 || z > 32767) return 0;
  activate(w);
  uint8_t is_base = (block_t)block == getTerrainBlock(x, y, z);
  int found = -1;
  for (int i = 0; i < w->count; i ++) {
    BlockChange *c = &w->changes[i];
    if (c->block == B_NONE) continue;
    if (c->x == x && c->y == y && c->z == z) { found = i; break; }
    if (c->block == B_chest) i += 14;
  }
  if (found >= 0) {
    BlockChange *c = &w->changes[found];
    if (is_base) c->block = B_NONE;
    else if (block == B_chest) { c->block = B_NONE; appendChange(w, x, y, z, block); }
    else c->block = (block_t)block;
  } else if (!is_base) {
    appendChange(w, x, y, z, (block_t)block);
  }
  w->dirty = 1;
  return 1;
}

// The world's current block at x, y, z (block changes included), as the board's getBlockAt
int tp_world_block_at (TPWorld *w, int x, int y, int z) {
  activate(w);
  return getBlockAt(x, y, z);
}

// The board's terrain fingerprint (terrainFingerprint, packets.c) for the
// world's seed and dimension: equal to the one in its bareiron:sync v3 when
// this library generates the same terrain as the firmware
uint32_t tp_world_fingerprint (TPWorld *w) {
  activate(w);
  return terrainFingerprint();
}

int tp_world_change_count (TPWorld *w) {
  int n = 0;
  for (int i = 0; i < w->count; i ++) {
    if (w->changes[i].block == B_NONE) continue;
    n ++;
    if (w->changes[i].block == B_chest) i += 14;
  }
  return n;
}

/*
 * The world's block changes in chunk column cx, cz (chunk coordinates), as
 * bareiron:sync entries (7-byte BlockChange, in list order, without the
 * chest item slots). A chunk's packets only depend on the seed, the
 * dimension and these entries (test_mirror.c checks it), so proxy.py sends
 * them to its worker processes and keys its chunk cache with them.
 * Returns the number of entries, or -1 if more than cap.
 */
int tp_world_column_changes (TPWorld *w, int cx, int cz, uint8_t *out, int cap) {
  int n = 0;
  for (int i = 0; i < w->count; i ++) {
    const BlockChange *c = &w->changes[i];
    if (c->block == B_NONE) continue;
    if (((int)c->x >> 4) == cx && ((int)c->z >> 4) == cz) {
      if (n >= cap) return -1;
      memcpy(out + n * sizeof(BlockChange), c, sizeof(BlockChange));
      n ++;
    }
    if (c->block == B_chest) i += 14;
  }
  return n;
}

/* ------------------------------------------ section cache (one chunk) */

/*
 * sc_chunkDataAndUpdateLight builds every section twice: once to measure
 * the packet, once to send it. packets.c is compiled with -DTP_IN_PACKETS_C
 * (build.sh), which sends its buildChunkSection / buildDimensionSection
 * calls here: during tp_chunk, the second build of a section is a copy of
 * the first. Cuts the generation time about in half; the bytes are the
 * same (test_mirror.c compares with the board's uncached path).
 */
#define TP_SECTIONS 24
static block_t sec_blocks[TP_SECTIONS][4096];
static uint8_t sec_biome[TP_SECTIONS];
static uint32_t sec_valid = 0;
static int sec_on = 0, sec_x = 0, sec_z = 0;
static int sec_enabled = 1;

void tp_set_section_cache (int on) { sec_enabled = on ? 1 : 0; }

static uint8_t cachedSection (uint8_t (*build)(int, int, int), int cx, int cy, int cz) {
  int i = cy >> 4;
  if (!sec_on || cx != sec_x || cz != sec_z || (cy & 15) || i < 0 || i >= TP_SECTIONS)
    return build(cx, cy, cz);
  if (sec_valid & (1u << i)) {
    memcpy(chunk_section, sec_blocks[i], sizeof(sec_blocks[i]));
    return sec_biome[i];
  }
  uint8_t biome = build(cx, cy, cz);
  memcpy(sec_blocks[i], chunk_section, sizeof(sec_blocks[i]));
  sec_biome[i] = biome;
  sec_valid |= 1u << i;
  return biome;
}

uint8_t tp_buildChunkSection (int cx, int cy, int cz) {
  return cachedSection(buildChunkSection, cx, cy, cz);
}

uint8_t tp_buildDimensionSection (int cx, int cy, int cz) {
  return cachedSection(buildDimensionSection, cx, cy, cz);
}

/*
 * The packets the board sends for chunk cx, cz of this world, uncompressed
 * and unframed apart from each packet's VarInt length prefix: Chunk Data,
 * then (Overworld) Update Light, then a Block Update per torch. Returns the
 * number of bytes written to out, or -1 if cap was too small.
 */
int tp_chunk (TPWorld *w, int cx, int cz, uint8_t *out, int cap) {
  activate(w);
  cap_buf = out; cap_len = 0; cap_cap = (size_t)cap; cap_overflow = 0;
  sec_on = sec_enabled; sec_valid = 0; sec_x = cx * 16; sec_z = cz * 16;
  sc_chunkDataAndUpdateLight(TP_FD, cx, cz);
  sec_on = 0; sec_valid = 0;
  flush_send();
  cap_buf = NULL;
  if (cap_overflow) return -1;
  return (int)cap_len;
}

int tp_view_distance_board (void) { return VIEW_DISTANCE; }

/* ------------------------------------------------- for test_mirror.c */

// Forget which world is in the globals (a test changed them directly)
void tp_invalidate (void) { active_valid = 0; active = NULL; }

// Chunk packets from whatever is in the board's globals right now
int tp_capture_globals_chunk (int cx, int cz, uint8_t *out, int cap) {
  cap_buf = out; cap_len = 0; cap_cap = (size_t)cap; cap_overflow = 0;
  sc_chunkDataAndUpdateLight(TP_FD, cx, cz);
  flush_send();
  cap_buf = NULL;
  return cap_overflow ? -1 : (int)cap_len;
}
