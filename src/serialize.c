#include "globals.h"

#ifdef SYNC_WORLD_TO_DISK

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
  #include "esp_littlefs.h"
  #define FS_DIR "/littlefs/"
#else
  #define FS_DIR ""
#endif
// Since block IDs have 16 bits the world files have new names: the files
// of the old format (world.bin, world.log...) are converted once and then
// left alone (see migrateOldSaves)
#define FILE_PATH FS_DIR "world16.bin"
#define LOG_PATH FS_DIR "world16.log"
// Where someone last arrived in each dimension, and each player's dimension
// (dimension.c)
#define DIM_PATH FS_DIR "dim.bin"

#include "tools.h"
#include "registries.h"
#include "serialize.h"
#include "dimension.h"
#include "blockstore.h"
#include "vanilla.h"

/*
 * Every dimension has its own block changes and journal. The Overworld's
 * are the first part of world16.bin (player data follows) and world16.log.
 * The Nether's and the End's
 * files hold only block changes, and get created the first time something
 * there is saved. Only loaded dimensions' changes are in memory, each with
 * its own open journal; the functions here work on current_dimension's.
 *
 * The block changes part of each file is all MAX_BLOCK_CHANGES entries, 7
 * bytes each, gaps included, at the same indexes as in memory (BC(i)),
 * as it was when block_changes was one static array. Memory now only has
 * the pages in use (blockstore.c): reading skips pages of gaps, and
 * writing fills in the pages that aren't allocated with gaps.
 */
/*
 * newlib gives every FILE a stdio buffer of the file system's block size
 * (st_blksize, 4096 on LittleFS), allocated at its first read or write.
 * The journal stays open all the time, so that was 4 KB of heap for good,
 * and each player data save (every DISK_SYNC_INTERVAL while anything
 * changes) briefly took another 4 KB on top. LittleFS already caches every
 * open file (CONFIG_LITTLEFS_CACHE_SIZE, 512 bytes), and data still reaches
 * flash only at fflush/fsync/fclose as before, so a 512-byte buffer saves
 * the same bytes, just in more, smaller calls into LittleFS.
 */
#define SAVE_FILE_BUFFER 512
FILE *openSaveFile (const char *path, const char *mode) {
  FILE *file = fopen(path, mode);
  // Before any I/O; if it can't get the memory, newlib falls back to a
  // smaller buffer or none
  if (file) setvbuf(file, NULL, _IOFBF, SAVE_FILE_BUFFER);
  return file;
}

static const char *const block_paths[DIMENSION_COUNT] ={ FILE_PATH, FS_DIR "nether16.bin", FS_DIR "end16.bin" };
static const char *const journal_paths[DIMENSION_COUNT] = { LOG_PATH, FS_DIR "nether16.log", FS_DIR "end16.log" };
// The same files from before 16-bit block IDs
static const char *const old_block_paths[DIMENSION_COUNT] = { FS_DIR "world.bin", FS_DIR "nether.bin", FS_DIR "end.bin" };
static const char *const old_journal_paths[DIMENSION_COUNT] = { FS_DIR "world.log", FS_DIR "nether.log", FS_DIR "end.log" };

/*
 * Block changes are appended to a small journal file (world16.log) instead
 * of being written into the middle of world16.bin. LittleFS handles appends
 * cheaply, but editing the middle of a large file can rewrite everything
 * after that point, which made every mined block take a long time to save
 * (and wore out the flash). On boot, and when the journal gets big, it's
 * folded back into world16.bin.
 */
typedef struct {
  uint16_t index;
  BlockChange change;
} __attribute__((packed)) JournalEntry;

#ifndef JOURNAL_COMPACT_ENTRIES
  #define JOURNAL_COMPACT_ENTRIES 8192
#endif

// Minimum time between commits of the journal to flash, in microseconds:
// power loss loses at most this much of the latest block changes. Every
// commit costs a flash erase (~45 ms) and grows the directory's metadata
// log; when that fills, LittleFS compacts it, which took 200-500 ms on
// the board. At 1 s that happened every ~20 s of building.
#ifndef JOURNAL_SYNC_INTERVAL
  #define JOURNAL_SYNC_INTERVAL 5000000
#endif

// Each loaded dimension's journal (the names are current_dimension's)
static struct {
  FILE *file;
  int entries;
  int dirty;
} journals[DIMENSION_COUNT];
#define journal (journals[current_dimension].file)
#define journal_entries (journals[current_dimension].entries)
#define journal_dirty (journals[current_dimension].dirty)

/*
 * New journal entries wait here until the journal is committed, instead of
 * in the journal's stdio buffer (which newlib sizes to the file system's
 * 4 KB block, on the heap). So a compaction can set the committed journal
 * aside without writing anything first: entries still waiting go to the
 * new journal, which is replayed after .old.
 */
#ifndef JOURNAL_PENDING_ENTRIES
  #define JOURNAL_PENDING_ENTRIES 64
#endif
static JournalEntry journal_pending[JOURNAL_PENDING_ENTRIES];
static int journal_pending_count = 0;
static uint8_t journal_pending_dim; // whose journal they're for

static FILE *openJournal (const char *path, const char *mode) {
  FILE *file = fopen(path, mode);
  if (file) setvbuf(file, NULL, _IONBF, 0);
  return file;
}

// Hands the waiting entries to the file system (not committed yet).
// Returns 0, or 1 if they couldn't be written.
static int writePendingEntries (void) {
  if (journal_pending_count == 0) return 0;
  FILE *file = journals[journal_pending_dim].file;
  if (!file) return 1;
  size_t n = (size_t)journal_pending_count;
  journal_pending_count = 0;
  if (fwrite(journal_pending, sizeof(JournalEntry), n, file) != n) {
    perror("Failed to append to the block change journal. Block updates have been dropped.");
    return 1;
  }
  return 0;
}

static void finishSaveJob (void);

// While the server runs, the journal is folded into its file a flash block
// per tick (see saveJobStep). The journal is renamed to <journal>.old when
// that starts, and new changes go to a fresh journal; .old is removed once
// the file is committed. Loading replays .old, then the journal.
static void oldJournalPath (int dimension, char *out, size_t size) {
  snprintf(out, size, "%s.old", journal_paths[dimension]);
}

// Gap entries, written for the pages that aren't in memory
static const BlockChange gap_page[BLOCK_PAGE_ENTRIES] = { [0 ... BLOCK_PAGE_ENTRIES - 1] = { 0, 0, 0, B_NONE } };

// Writes the block changes part of a save file: every entry, gaps included.
// Returns 0 on success.
static int writeBlockArea (FILE *file) {
  for (int p = 0; p < BLOCK_PAGE_COUNT; p ++) {
    int n = blockPageCapacity(p);
    const BlockChange *page = block_pages[p] ? block_pages[p] : gap_page;
    if (fwrite(page, sizeof(BlockChange), n, file) != (size_t)n) return 1;
  }
  return 0;
}

// Reads the block changes part of a save file into memory, which must be
// cleared, allocating only pages that hold something. Returns how many
// bytes were read: a short file leaves the rest as gaps.
static long readBlockArea (FILE *file) {
  long total = 0;
  BlockChange *buffer = NULL;
  for (int p = 0; p < BLOCK_PAGE_COUNT; p ++) {
    if (!buffer && !(buffer = newBlockPage())) {
      // No memory for a page: skip it, and keep the file as it is
      block_changes_lost = 1;
      if (fseek(file, (long)blockPageCapacity(p) * sizeof(BlockChange), SEEK_CUR) != 0) break;
      total += (long)blockPageCapacity(p) * sizeof(BlockChange);
      continue;
    }
    int n = blockPageCapacity(p);
    size_t got = fread(buffer, sizeof(BlockChange), n, file);
    total += (long)got * sizeof(BlockChange);
    for (int j = (int)got; j < BLOCK_PAGE_ENTRIES; j ++) buffer[j] = (BlockChange){ 0, 0, 0, B_NONE };
    int used = 0;
    for (size_t j = 0; j < got && !used; j ++) used = buffer[j].block != B_NONE;
    if (used) {
      block_pages[p] = buffer;
      buffer = NULL;
    }
    if (got != (size_t)n) break;
  }
  free(buffer);
  return total;
}

// Rewrites the loaded dimension's block changes file (for the Overworld,
// the block changes section of world16.bin) and empties its journal
static int compactJournal () {
  // Some of the saved changes didn't fit in memory: rewriting the file
  // would lose them, so keep appending to the journal instead
  if (block_changes_lost) {
    printf("Block changes didn't all fit in memory: not compacting the journal\n");
    if (!journal) journal = openJournal(journal_paths[current_dimension], "ab");
    writePendingEntries();
    return journal == NULL;
  }
  // (whatever happens, the journal then holds every change)
  writePendingEntries();
  if (journal) { fclose(journal); journal = NULL; }
  const char *path = block_paths[current_dimension];
  FILE *file = openSaveFile(path, "r+b");
  // The Nether's and the End's files don't exist until their first save
  if (!file && current_dimension != DIM_overworld) file = openSaveFile(path, "wb");
  // On failure, keep appending to the journal (it still holds everything):
  // with it closed, every later block change would be dropped
  if (!file) {
    perror("Failed to open the block changes file for compaction");
    journal = openJournal(journal_paths[current_dimension], "ab");
    return 1;
  }
  int failed = writeBlockArea(file);
  if (fclose(file) != 0) failed = 1;
  if (failed) {
    perror("Failed to compact the block changes file");
    journal = openJournal(journal_paths[current_dimension], "ab");
    return 1;
  }
  // The file now holds everything in .old (if a compaction was cut off)
  char old[48];
  oldJournalPath(current_dimension, old, sizeof(old));
  remove(old);
  journal = openJournal(journal_paths[current_dimension], "wb");
  journal_entries = 0;
  journal_dirty = 0;
  return journal == NULL;
}

// Applies the loaded dimension's journal entries saved since its file was
// last compacted: those of a compaction that was cut off (.old) first.
// Returns how many entries the journal holds; *torn is set if it ends
// partway through one (power was lost while appending), and *had_old if
// there was a .old.
static int replayJournal (int *torn, int *had_old) {
  if (torn) *torn = 0;
  if (had_old) *had_old = 0;
  char old[48];
  oldJournalPath(current_dimension, old, sizeof(old));
  int entries = 0, replayed = 0;
  for (int pass = 0; pass < 2; pass ++) {
    FILE *log = openSaveFile(pass == 0 ? old : journal_paths[current_dimension], "rb");
    if (!log) continue;
    if (pass == 0) {
      printf("Found %s: a compaction was cut off, replaying it first\n", old);
      if (had_old) *had_old = 1;
    }
    JournalEntry entry;
    size_t got;
    entries = 0;
    while ((got = fread(&entry, 1, sizeof(entry), log)) == sizeof(entry)) {
      entries ++;
      BlockChange *slot = blockChangeSlot(entry.index);
      if (!slot) continue;
      *slot = entry.change;
      replayed ++;
    }
    fclose(log);
    if (pass == 1 && torn) *torn = got != 0;
  }
  printf("Replayed %d block changes from the journal\n", replayed);
  return entries;
}


/*
 * Saves from before 16-bit block IDs. A block change took 6 bytes then
 * ({ short x, z; uint8_t y, block }, block 0xFF for a gap) and a journal
 * entry 8, in world.bin / world.log, nether.bin / nether.log and end.bin /
 * end.log. On boot, a dimension that has old files but no new ones is
 * converted (migrateDimension): its old file and journal are read into
 * memory as raw 6-byte entries and converted in place (a chest's item
 * entries keep their bytes), and the new file is written as <name>.new,
 * then renamed. The old files are never written, so power loss at any
 * point only means converting again, and firmware from before 16-bit IDs
 * still finds the world as it was when it was converted (nothing since).
 * /newworld and /restoreworld move the old files along with the new ones.
 */
typedef struct {
  short x;
  short z;
  uint8_t y;
  uint8_t block;
} __attribute__((packed)) OldBlockChange;
typedef struct {
  uint16_t index;
  OldBlockChange change;
} __attribute__((packed)) OldJournalEntry;
_Static_assert(sizeof(OldBlockChange) == 6 && sizeof(OldJournalEntry) == 8, "old save entries");
_Static_assert(sizeof(BlockChange) == 7 && sizeof(JournalEntry) == 9, "save entries");
_Static_assert(BLOCK_PAGE_ENTRIES * sizeof(OldBlockChange) <= BLOCK_PAGE_ENTRIES * sizeof(BlockChange), "old entries are converted in place");

#define OLD_AREA_BYTES ((long)MAX_BLOCK_CHANGES * (long)sizeof(OldBlockChange))
#define OLD_GAP 0xFF
// Chests (whose 14 item entries are raw bytes) kept their 8-bit ID
_Static_assert(B_chest == 136, "B_chest moved");

// File size in bytes, or -1 if it doesn't exist
static long fileSize (const char *path) {
  FILE *file = openSaveFile(path, "rb");
  if (!file) return -1;
  long size = -1;
  if (fseek(file, 0, SEEK_END) == 0) size = ftell(file);
  fclose(file);
  return size;
}

// Old entry j of page p, while the page still holds raw old entries
static inline OldBlockChange *oldEntry (int p, int j) {
  return (OldBlockChange *)((uint8_t *)block_pages[p] + j * sizeof(OldBlockChange));
}

// Allocates page p for old entries (all old gaps). 0 if out of memory.
static int oldPage (int p) {
  if (block_pages[p]) return 1;
  BlockChange *page = newBlockPage();
  if (!page) return 0;
  block_pages[p] = page;
  for (int j = 0; j < BLOCK_PAGE_ENTRIES; j ++) *oldEntry(p, j) = (OldBlockChange){ 0, 0, 0, OLD_GAP };
  return 1;
}

// Reads one dimension's old file (if any) and journal (if any) into memory
// as raw old entries. Returns 0, or 1 if memory ran out.
static int readOldBlocks (const char *bin, const char *log) {
  FILE *file = bin ? openSaveFile(bin, "rb") : NULL;
  if (file) {
    OldBlockChange buffer[64];
    for (int i = 0; i < MAX_BLOCK_CHANGES; ) {
      int n = MAX_BLOCK_CHANGES - i < 64 ? MAX_BLOCK_CHANGES - i : 64;
      size_t got = fread(buffer, sizeof(OldBlockChange), n, file);
      for (size_t k = 0; k < got; k ++, i ++) {
        if (buffer[k].block == OLD_GAP && !block_pages[i >> BLOCK_PAGE_SHIFT]) continue;
        if (!oldPage(i >> BLOCK_PAGE_SHIFT)) { fclose(file); return 1; }
        *oldEntry(i >> BLOCK_PAGE_SHIFT, i & BLOCK_PAGE_MASK) = buffer[k];
      }
      if (got != (size_t)n) break;
    }
    fclose(file);
  }
  file = log ? openSaveFile(log, "rb") : NULL;
  if (file) {
    OldJournalEntry entry;
    int replayed = 0;
    while (fread(&entry, 1, sizeof(entry), file) == sizeof(entry)) {
      if (entry.index >= MAX_BLOCK_CHANGES) continue;
      if (!oldPage(entry.index >> BLOCK_PAGE_SHIFT)) { fclose(file); return 1; }
      *oldEntry(entry.index >> BLOCK_PAGE_SHIFT, entry.index & BLOCK_PAGE_MASK) = entry.change;
      replayed ++;
    }
    fclose(file);
    printf("Replayed %d entries of %s\n", replayed, log);
  }
  return 0;
}

// Converts every page from old entries to new ones, in place. A chest's 14
// item entries keep their bytes (two slots each, see chestSlot).
static void convertOldBlocks (void) {
  int items_left = 0; // item entries of the last chest still to come
  for (int p = 0; p < BLOCK_PAGE_COUNT; p ++) {
    if (!block_pages[p]) { items_left = 0; continue; }
    uint8_t raw[BLOCK_PAGE_ENTRIES / 8] = { 0 };
    for (int j = 0; j < BLOCK_PAGE_ENTRIES; j ++) {
      if (items_left > 0) { raw[j >> 3] |= 1 << (j & 7); items_left --; continue; }
      if (oldEntry(p, j)->block == B_chest) items_left = 14;
    }
    // New entries are longer: going backwards, each one only overwrites
    // old entries that have already been converted
    for (int j = BLOCK_PAGE_ENTRIES - 1; j >= 0; j --) {
      OldBlockChange old = *oldEntry(p, j);
      BlockChange entry;
      if (raw[j >> 3] & (1 << (j & 7))) {
        memset(&entry, 0, sizeof(entry));
        memcpy(&entry, &old, sizeof(old));
      } else {
        entry = (BlockChange){ .x = old.x, .z = old.z, .y = old.y, .block = old.block == OLD_GAP ? B_NONE : old.block };
      }
      memcpy(&block_pages[p][j], &entry, sizeof(entry));
    }
  }
}

// Converts one dimension's old files, if it has some and no new ones yet.
// Returns 0, or 1 on failure (no new file is in place then).
static int migrateDimension (int dimension) {
  const char *bin = block_paths[dimension];
  const char *old_bin = old_block_paths[dimension], *old_log = old_journal_paths[dimension];
  if (fileSize(bin) >= 0) return 0; // converted already, or a new world
  long extra = dimension == DIM_overworld ? (long)sizeof(player_data) : 0;
  long size = fileSize(old_bin);
  if (size < 0) old_bin = NULL;
  if (fileSize(old_log) < 0) old_log = NULL;
  if (!old_bin && !old_log) return 0;
  // An Overworld journal without its file (and player data): a new world
  if (dimension == DIM_overworld && !old_bin) return 0;
  if (dimension == DIM_overworld && size != OLD_AREA_BYTES + extra) {
    printf("%s has %ld bytes, expected %ld: not converting it\n", old_bin, size, OLD_AREA_BYTES + extra);
    return 1;
  }

  printf("Converting %s to 16-bit block IDs (as %s)\n", old_bin ? old_bin : old_log, bin);
  clearBlockChanges();
  int failed = readOldBlocks(old_bin, old_log);
  if (!failed) {
    convertOldBlocks();
    finishLoadingBlockChanges();
    failed = block_changes_lost;
  }
  if (failed) {
    printf("Out of memory converting %s\n", bin);
    clearBlockChanges();
    return 1;
  }

  // The Overworld's player data follows its block changes
  if (dimension == DIM_overworld) {
    FILE *file = openSaveFile(old_bin, "rb");
    size_t got = 0;
    if (file) {
      if (fseek(file, OLD_AREA_BYTES, SEEK_SET) == 0) got = fread(player_data, 1, sizeof(player_data), file);
      fclose(file);
    }
    if (got != sizeof(player_data)) {
      printf("Failed to read the player data of %s\n", old_bin);
      clearBlockChanges();
      return 1;
    }
  }

  char bin_new[48];
  snprintf(bin_new, sizeof(bin_new), "%s.new", bin);
  FILE *file = openSaveFile(bin_new, "wb");
  if (!file) { perror("Failed to create the converted block changes file"); clearBlockChanges(); return 1; }
  failed = writeBlockArea(file);
  if (!failed && dimension == DIM_overworld) failed = fwrite(player_data, 1, sizeof(player_data), file) != sizeof(player_data);
  if (!failed) failed = fflush(file) != 0;
  fsync(fileno(file));
  fclose(file);
  int records = 0;
  for (int i = 0; i < block_changes_count; i += blockRecordLength(BC(i).block)) records += BC(i).block != B_NONE;
  clearBlockChanges();
  if (failed || fileSize(bin_new) != BLOCK_AREA_BYTES + extra || rename(bin_new, bin) != 0) {
    perror("Failed to write the converted block changes file");
    remove(bin_new);
    return 1;
  }
  // A journal of the new format can't be older than the new file
  remove(journal_paths[dimension]);
  printf("Converted %s: %d block changes and chests\n", bin, records);
  return 0;
}

// Converts a world saved before 16-bit block IDs (see above). Returns 0, or
// 1 if the world can't be loaded.
static int migrateOldSaves (void) {
  for (int d = 0; d < DIMENSION_COUNT; d ++) {
    if (migrateDimension(d)) return 1;
  }
  return 0;
}

int64_t last_disk_sync_time = 0;

// Reads the loaded dimension's block changes file into memory, if the
// file exists yet. A short file leaves the rest of the entries as they
// were (cleared).
static void readBlockFile () {
  FILE *file = openSaveFile(block_paths[current_dimension], "rb");
  if (!file) return;
  long read = readBlockArea(file);
  fclose(file);
  if (read != BLOCK_AREA_BYTES) {
    printf("Read only %ld of %ld bytes of %s\n", read, BLOCK_AREA_BYTES, block_paths[current_dimension]);
  }
}

/*
 * dim.bin: where someone last arrived in each dimension, then (since
 * players have dimensions of their own) each player's dimension.
 *
 * The first part is what it was when the whole group shared a dimension:
 * `current` and `pending` (a group switch wrote `pending` first, then
 * `current` once everything was saved, and a boot in between finished the
 * switch). Firmware from then reads only that part. It's still written so
 * that such firmware loads this world safely: with everyone saved in one
 * dimension, both are that dimension; with players in different ones,
 * `pending` is the Overworld and `current` isn't, so it "finishes a
 * switch" and gathers everyone where the group last left the Overworld.
 *
 * The tail (PlayerDimension per player_data slot) is new. A portal trip
 * writes dim.bin with the traveler's entry marked `traveling` (holding the
 * new dimension and position), then the player data (world16.bin), then
 * dim.bin again without the mark. A boot that finds the mark lost power in
 * between: the entry's dimension and position win. Without a tail (a world
 * saved before), everyone is in `pending`, and the old rule applies.
 */
typedef struct {
  char magic[4];
  uint8_t current;
  uint8_t pending;
  uint8_t reserved[2];
  DimensionAnchor anchor[DIMENSION_COUNT];
} __attribute__((packed)) DimensionFile;

typedef struct {
  uint8_t dim;
  uint8_t traveling;
  int16_t x, z;
  uint8_t y;
} __attribute__((packed)) PlayerDimension;

static const char dim_magic[4] = { 'D', 'I', 'M', '1' };
static const char player_dim_magic[4] = { 'P', 'D', 'M', '1' };

static uint8_t isSavedSlot (int i) {
  for (int k = 0; k < 16; k ++) if (player_data[i].uuid[k]) return true;
  return false;
}

void saveDimensionState (int traveling) {
  // The first part, for firmware from before (see above)
  uint8_t shared = 0xFF, mixed = false;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    if (!isSavedSlot(i)) continue;
    if (shared == 0xFF) shared = player_dimension[i];
    else if (shared != player_dimension[i]) mixed = true;
  }
  if (shared >= DIMENSION_COUNT) shared = DIM_overworld;
  DimensionFile state = { .current = shared, .pending = shared };
  if (mixed) {
    state.pending = DIM_overworld;
    state.current = DIM_the_nether;
  }
  memcpy(state.magic, dim_magic, sizeof(dim_magic));
  memcpy(state.anchor, dimension_anchor, sizeof(state.anchor));
  FILE *file = openSaveFile(DIM_PATH, "wb");
  if (!file) { perror("Failed to open dim.bin for writing"); return; }
  int failed = fwrite(&state, 1, sizeof(state), file) != sizeof(state);
  failed |= fwrite(player_dim_magic, 1, sizeof(player_dim_magic), file) != sizeof(player_dim_magic);
  for (int i = 0; i < MAX_PLAYERS && !failed; i ++) {
    PlayerDimension entry = {
      .dim = player_dimension[i], .traveling = i == traveling,
      .x = player_data[i].x, .z = player_data[i].z, .y = player_data[i].y
    };
    failed = fwrite(&entry, 1, sizeof(entry), file) != sizeof(entry);
  }
  if (failed) perror("Failed to write dim.bin");
  fflush(file);
  fsync(fileno(file));
  fclose(file);
}

// Loads dim.bin's anchors and players' dimensions (call after the player
// data is read). Returns the target of an unfinished group switch of a
// world saved before players had their own dimensions (its players are
// then all in that target), or 0xFF if there's none.
static uint8_t readDimensionState () {
  DimensionFile state;
  FILE *file = openSaveFile(DIM_PATH, "rb");
  if (!file) return 0xFF;
  size_t read = fread(&state, 1, sizeof(state), file);
  if (
    read != sizeof(state) || memcmp(state.magic, dim_magic, sizeof(dim_magic)) != 0 ||
    state.current >= DIMENSION_COUNT || state.pending >= DIMENSION_COUNT
  ) {
    fclose(file);
    printf("dim.bin is damaged, starting in the Overworld\n");
    return 0xFF;
  }
  memcpy(dimension_anchor, state.anchor, sizeof(dimension_anchor));
  // The tail, if this firmware wrote it
  char magic[4];
  uint8_t tail = fread(magic, 1, sizeof(magic), file) == sizeof(magic) && memcmp(magic, player_dim_magic, sizeof(magic)) == 0;
  PlayerDimension entries[MAX_PLAYERS];
  if (tail) tail = fread(entries, 1, sizeof(entries), file) == sizeof(entries);
  fclose(file);
  if (!tail) {
    for (int i = 0; i < MAX_PLAYERS; i ++) player_dimension[i] = state.pending;
    return state.pending != state.current ? state.pending : 0xFF;
  }
  uint8_t finished = false;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    player_dimension[i] = entries[i].dim < DIMENSION_COUNT ? entries[i].dim : DIM_overworld;
    if (!entries[i].traveling || !isSavedSlot(i)) continue;
    // Power was lost during this player's trip: finish it
    printf("Finishing %.16s's trip to dimension %d\n", player_data[i].name, player_dimension[i]);
    player_data[i].x = entries[i].x;
    player_data[i].y = entries[i].y;
    player_data[i].z = entries[i].z;
    player_data[i].grounded_y = entries[i].y;
    finished = true;
  }
  if (finished) {
    writePlayerDataToDisk();
    saveDimensionState(-1);
  }
  return 0xFF;
}

// Before a dimension is unloaded (or the world closed): commits its journal
// to flash and closes it. Its file and journal then hold all of its changes.
void saveDimensionBlocks () {
  finishSaveJob();
  if (!journal) return;
  writePendingEntries();
  fflush(journal);
  fsync(fileno(journal));
  fclose(journal);
  journal = NULL;
  journal_entries = 0;
  journal_dirty = 0;
}

// Loads the saved block changes of current_dimension into memory, which
// must be cleared, and opens its journal to append to (setDimension)
void loadDimensionBlocks () {
  readBlockFile();
  int torn, had_old;
  int entries = replayJournal(&torn, &had_old);
  // Entries that had to move (see finishLoadingBlockChanges) are saved by
  // rewriting the file, which empties the journal
  int moved = finishLoadingBlockChanges();
  // A journal that ends partway through an entry can't be appended to:
  // fold it into the file and start a clean one
  // So does a compaction that was cut off (.old is never appended to)
  if (torn || moved || had_old) {
    if (compactJournal()) perror("Failed to compact the block change journal");
    return;
  }
  journal = openJournal(journal_paths[current_dimension], "ab");
  journal_entries = entries;
  journal_dirty = 0;
  if (!journal) perror("Failed to open the block change journal");
}

// Commits the journal to flash now, instead of within the next second
void syncJournal () {
  if (!journal) return;
  writePendingEntries();
  fflush(journal);
  fsync(fileno(journal));
  journal_dirty = 0;
}

static void finishWorldSwitch ();

// Mounts the flash file system. Separate from initSerializer so the world
// seed can be read (readWorldSeed) before anything generates terrain.
int mountStorage () {
  #ifdef ESP_PLATFORM
    esp_vfs_littlefs_conf_t conf = {
      .base_path = "/littlefs",
      .partition_label = "littlefs",
      .format_if_mount_failed = true,
      .dont_mount = false
    };

    esp_err_t ret = esp_vfs_littlefs_register(&conf);
    if (ret != ESP_OK) {
      printf("LittleFS error %d\n", ret);
      perror("Failed to mount LittleFS. Aborting.");
      return 1;
    }
  #endif
  // Before anything reads the world (or its seed)
  finishWorldSwitch();
  return 0;
}

/*
 * /newworld and /restoreworld (packets.c). A world is these files; one
 * previous world is kept beside them with ".prev" appended, so switching
 * is just renaming. seed.bin holds the seed /newworld picked (raw, 4
 * bytes); without it the world uses INITIAL_WORLD_SEED. Both functions
 * leave the files closed, so the caller must restart right away.
 */
#define SEED_PATH FS_DIR "seed.bin"
static const char *const world_files[] = {
  FILE_PATH, LOG_PATH, FS_DIR "nether16.bin", FS_DIR "nether16.log",
  FS_DIR "end16.bin", FS_DIR "end16.log", DIM_PATH, SEED_PATH, FS_DIR "dragon.bin",
  // Journals of a compaction that was cut off (see oldJournalPath)
  LOG_PATH ".old", FS_DIR "nether16.log.old", FS_DIR "end16.log.old",
  // A converted world's files from before 16-bit block IDs (see above)
  FS_DIR "world.bin", FS_DIR "world.log", FS_DIR "nether.bin", FS_DIR "nether.log",
  FS_DIR "end.bin", FS_DIR "end.log"
};
#define WORLD_FILE_COUNT (sizeof(world_files) / sizeof(world_files[0]))

uint32_t readWorldSeed (uint32_t fallback) {
  uint32_t seed = fallback;
  FILE *file = openSaveFile(SEED_PATH, "rb");
  if (!file) return fallback;
  if (fread(&seed, 1, sizeof(seed), file) != sizeof(seed)) seed = fallback;
  fclose(file);
  return seed;
}

// Saves everything and closes the journals, so the files can be renamed
static void closeWorldFiles () {
  writePlayerDataToDisk();
  saveDimensionState(-1);
  uint8_t was = current_dimension;
  for (int d = 0; d < DIMENSION_COUNT; d ++) {
    if (!block_stores[d].loaded) continue;
    setDimension(d);
    saveDimensionBlocks();
  }
  setDimension(was);
}

/*
 * Both switches rename up to 30 files, and power can be lost halfway: the
 * old journal could then end up beside the new world's file (or the two
 * worlds mixed). So a switch is done in idempotent phases recorded in a
 * marker file, worldswitch.bin, and the next boot (finishWorldSwitch,
 * from mountStorage) redoes the phase it stopped in, then the rest:
 *   /newworld:     1 remove every .prev  2 rename f -> f.prev  3 seed.bin
 *   /restoreworld: 1 f -> f.swap  2 f.prev -> f  3 f.swap -> f.prev
 * Within a phase, each step only moves files the phase hasn't moved yet.
 * The marker is replaced atomically (written as .tmp, then renamed).
 */
#define SWITCH_PATH FS_DIR "worldswitch.bin"
typedef struct {
  char magic[4];
  uint8_t op;     // 'N' new world, 'R' restore
  uint8_t phase;  // 1-3, see above
  uint8_t reserved[2];
  uint32_t seed;  // /newworld's seed
} __attribute__((packed)) SwitchMarker;
static const char switch_magic[4] = { 'W', 'S', 'W', '1' };

// PC tests simulate power loss at a step (see bot/shim/pc_shim.h)
#ifndef WORLD_SWITCH_CRASH_POINT
  #define WORLD_SWITCH_CRASH_POINT(n) do { } while (0)
#endif

static int writeSwitchMarker (uint8_t op, uint8_t phase, uint32_t seed) {
  SwitchMarker m = { .op = op, .phase = phase, .seed = seed };
  memcpy(m.magic, switch_magic, sizeof(switch_magic));
  FILE *file = openSaveFile(SWITCH_PATH ".tmp", "wb");
  if (!file) return 1;
  int failed = fwrite(&m, 1, sizeof(m), file) != sizeof(m);
  if (fflush(file) != 0) failed = 1;
  fsync(fileno(file));
  fclose(file);
  if (failed || rename(SWITCH_PATH ".tmp", SWITCH_PATH) != 0) return 1;
  return 0;
}

static int fileExists (const char *path) {
  FILE *file = openSaveFile(path, "rb");
  if (file) fclose(file);
  return file != NULL;
}

// Does a switch from the given phase on, then removes the marker
static int runWorldSwitch (uint8_t op, uint8_t phase, uint32_t seed) {
  char path[48], prev[48];
  for (; phase <= 3; phase ++) {
    if (writeSwitchMarker(op, phase, seed)) return 1;
    WORLD_SWITCH_CRASH_POINT(op == 'N' ? 10 + phase : 20 + phase);
    for (size_t i = 0; i < WORLD_FILE_COUNT; i ++) {
      const char *f = world_files[i];
      snprintf(prev, sizeof(prev), "%s.prev", f);
      if (op == 'N') {
        if (phase == 1) remove(prev);
        else if (phase == 2 && fileExists(f)) rename(f, prev);
      } else {
        snprintf(path, sizeof(path), "%s.swap", f);
        if (phase == 1 && fileExists(f)) rename(f, path);
        else if (phase == 2 && fileExists(prev)) rename(prev, f);
        else if (phase == 3 && fileExists(path)) rename(path, prev);
      }
      if (i == 2) WORLD_SWITCH_CRASH_POINT(op == 'N' ? 15 + phase : 25 + phase); // partway through
    }
    if (op == 'N' && phase == 3) {
      FILE *file = openSaveFile(SEED_PATH, "wb");
      if (!file) return 1;
      int failed = fwrite(&seed, 1, sizeof(seed), file) != sizeof(seed);
      if (fflush(file) != 0) failed = 1;
      fsync(fileno(file));
      fclose(file);
      if (failed) return 1;
    }
  }
  WORLD_SWITCH_CRASH_POINT(op == 'N' ? 19 : 29);
  remove(SWITCH_PATH);
  return 0;
}

// On boot: finishes a switch that power loss interrupted
static void finishWorldSwitch () {
  remove(SWITCH_PATH ".tmp"); // a marker that was never put in place
  SwitchMarker m;
  FILE *file = openSaveFile(SWITCH_PATH, "rb");
  if (!file) return;
  size_t got = fread(&m, 1, sizeof(m), file);
  fclose(file);
  if (got != sizeof(m) || memcmp(m.magic, switch_magic, sizeof(switch_magic)) != 0 ||
      (m.op != 'N' && m.op != 'R') || m.phase < 1 || m.phase > 3) {
    printf("worldswitch.bin is damaged, ignoring it\n");
    remove(SWITCH_PATH);
    return;
  }
  printf("Finishing an interrupted %s (phase %d)\n", m.op == 'N' ? "/newworld" : "/restoreworld", m.phase);
  if (runWorldSwitch(m.op, m.phase, m.seed)) printf("Failed to finish the world switch\n");
}

int startNewWorld (uint32_t seed) {
  closeWorldFiles();
  // The current world replaces the previous backup
  return runWorldSwitch('N', 1, seed);
}

int restorePreviousWorld () {
  char prev[48], swap[48];
  // Every saved world has a world16.bin, or a world.bin from before
  // 16-bit block IDs (converted on the next boot)
  snprintf(prev, sizeof(prev), "%s.prev", FILE_PATH);
  if (!fileExists(prev)) {
    snprintf(prev, sizeof(prev), "%s.prev", old_block_paths[DIM_overworld]);
    if (!fileExists(prev)) return 1;
  }
  closeWorldFiles();
  // Leftovers of an old swap (before the marker existed) would be taken
  // for this one's files
  for (size_t i = 0; i < WORLD_FILE_COUNT; i ++) {
    snprintf(swap, sizeof(swap), "%s.swap", world_files[i]);
    remove(swap);
  }
  return runWorldSwitch('R', 1, 0);
}

// Restores world data from disk, or writes world file if it doesn't exist
// (call mountStorage first)
int initSerializer () {

  last_disk_sync_time = get_program_time();

  // A world saved before 16-bit block IDs is converted first
  if (migrateOldSaves()) {
    printf("Couldn't convert the saved world to 16-bit block IDs. Aborting.\n");
    return 1;
  }

  // The Overworld is always loaded (new players and deaths end up there).
  // The Nether and the End are loaded when someone is in them
  // (setDimension), their block changes staying on flash until then.
  current_dimension = DIM_overworld;
  block_store = &block_stores[DIM_overworld];
  clearBlockChanges();
  block_store->loaded = true;

  // Attempt to open existing world file
  FILE *file = openSaveFile(FILE_PATH, "rb");
  if (file) {

    // The Overworld's block changes are at the start of the file
    size_t read;
    {
      // Read block changes from the start of the file into memory
      long area = readBlockArea(file);
      if (area != BLOCK_AREA_BYTES) {
        printf("Read %ld bytes from \"world16.bin\", expected %ld (block changes). Aborting.\n", area, BLOCK_AREA_BYTES);
        fclose(file);
        return 1;
      }
      // Apply changes saved to the journal since world16.bin was last compacted
      replayJournal(NULL, NULL);
      // (the journal is folded into the file below, entries that moved too)
      finishLoadingBlockChanges();
    }
    // Seek past block changes to start reading player data
    if (fseek(file, BLOCK_AREA_BYTES, SEEK_SET) != 0) {
      perror("Failed to seek to player data in \"world16.bin\". Aborting.");
      fclose(file);
      return 1;
    }
    // Read player data directly into memory
    read = fread(player_data, 1, sizeof(player_data), file);
    // Then advancements, bed spawns and furnaces (src/vanilla.c), which
    // older saves don't have
    if (read == sizeof(player_data)) vanillaRead(file);
    fclose(file);
    if (read != sizeof(player_data)) {
      printf("Read %u bytes from \"world16.bin\", expected %u (player data). Aborting.\n", read, sizeof(player_data));
      return 1;
    }

  } else { // World file doesn't exist or failed to open
    printf("No \"world16.bin\" file found, creating one...\n\n");

    // Try to create the file in binary write mode
    file = openSaveFile(FILE_PATH, "wb");
    if (!file) {
      perror(
        "Failed to open \"world16.bin\" for writing.\n"
        "Consider checking permissions or disabling SYNC_WORLD_TO_DISK in \"globals.h\"."
      );
      return 1;
    }
    // Write initial block changes array (no changes yet: all gaps)
    if (writeBlockArea(file)) {
      perror(
        "Failed to write initial block data to \"world16.bin\".\n"
        "Consider checking permissions or disabling SYNC_WORLD_TO_DISK in \"globals.h\"."
      );
      fclose(file);
      return 1;
    }
    // Seek past written block changes to start writing player data
    if (fseek(file, BLOCK_AREA_BYTES, SEEK_SET) != 0) {
      perror(
        "Failed to seek past block changes in \"world16.bin\"."
        "Consider checking permissions or disabling SYNC_WORLD_TO_DISK in \"globals.h\"."
      );
      fclose(file);
      return 1;
    }
    // Write initial player data to disk (should be just nulls?)
    size_t written = fwrite(player_data, 1, sizeof(player_data), file);
    if (written == sizeof(player_data) && vanillaWrite(file)) written = 0;
    fclose(file);
    if (written != sizeof(player_data)) {
      perror(
        "Failed to write initial player data to \"world16.bin\".\n"
        "Consider checking permissions or disabling SYNC_WORLD_TO_DISK in \"globals.h\"."
      );
      return 1;
    }

  }

  // Fold any journal into its file and start a fresh, empty one
  if (compactJournal()) {
    perror("Failed to open the block change journal. Aborting.");
    return 1;
  }

  // Where each player is. A world saved before players had dimensions of
  // their own has them all in one; if power was lost during a group
  // switch, the switch is finished: everyone goes to its arrival point.
  uint8_t pending = readDimensionState();
  if (pending != 0xFF) {
    printf("Finishing the interrupted switch to dimension %d\n", pending);
    setDimension(pending);
    placeAllPlayersAtArrival();
    writePlayerDataToDisk();
    setDimension(DIM_overworld);
    saveDimensionState(-1);
  }
  // (dim.bin is written again when someone changes dimension: until then
  // it stays as it is, readable by firmware from before)

  return 0;
}

// Writes a range of block change entries to disk
void writeBlockChangesToDisk (int from, int to) {

  if (!journal) {
    perror("Block change journal isn't open. Block updates have been dropped.");
    return;
  }

  for (int i = from; i <= to && i < MAX_BLOCK_CHANGES; i ++) {
    // Entries past the allocated pages are gaps
    BlockChange change = block_pages[i >> BLOCK_PAGE_SHIFT] ? BC(i) : (BlockChange){ 0, 0, 0, B_NONE };
    // A full buffer, or one holding another dimension's entries, goes to
    // the file system now (still committed later)
    if (journal_pending_count && journal_pending_dim != current_dimension && writePendingEntries()) return;
    if (journal_pending_count == JOURNAL_PENDING_ENTRIES && writePendingEntries()) return;
    journal_pending_dim = current_dimension;
    journal_pending[journal_pending_count ++] = (JournalEntry){ .index = (uint16_t)i, .change = change };
    journal_entries ++;
  }
  // Committed to flash by writeDataToDiskOnInterval, at most every
  // JOURNAL_SYNC_INTERVAL
  journal_dirty = 1;
}

// Writes all player data to disk
void writePlayerDataToDisk () {

  // A save in progress writes the same file: finish it first
  finishSaveJob();

  // Try to open the file in rw (without overwriting)
  FILE *file = openSaveFile(FILE_PATH, "r+b");
  if (!file) {
    perror("Failed to open \"world16.bin\". Player updates have been dropped.");
    return;
  }
  // Seek past block changes in file
  if (fseek(file, BLOCK_AREA_BYTES, SEEK_SET) != 0) {
    fclose(file);
    perror("Failed to seek in \"world16.bin\". Player updates have been dropped.");
    return;
  }
  // Write full player data array to file
  // Since this is a bigger write, it should ideally be done infrequently
  // Advancements, bed spawns and furnaces follow (src/vanilla.c); older
  // versions read only player_data and ignore them
  if (fwrite(&player_data, 1, sizeof(player_data), file) != sizeof(player_data) || vanillaWrite(file)) {
    fclose(file);
    perror("Failed to write to \"world16.bin\". Player updates have been dropped.");
    return;
  }

  fclose(file);
}

/*
 * Saving while people play. A flash erase (4 KB, ~40 ms on the board)
 * stops both cores, so a save that rewrites several blocks at once
 * freezes the game: writing player data (the end of world16.bin, two
 * blocks) took a 100-130 ms tick every minute, and folding the journal into
 * world16.bin (36 blocks) took over 2 s. Instead, the server tick does at
 * most one flash step: committing the journal, or writing the next flash
 * block of a save job, or committing that job's file.
 *
 * A job keeps its file open between ticks. LittleFS writes changes to new
 * blocks and only switches the file over when it's closed, so power loss
 * before that leaves the old file whole. A job writes what was in memory
 * when it reached each part: player data is copied when the job starts
 * (a consistent snapshot); block changes are written as they are at each
 * step, which is fine because the journal was renamed to .old when the
 * job started and every change since is in the new journal, which is
 * replayed after the file (see oldJournalPath).
 */
enum { SAVE_IDLE, SAVE_PLAYERS, SAVE_COMPACT };
static struct {
  uint8_t kind;
  uint8_t dimension;
  FILE *file;
  uint8_t *tail;   // player data and the vanilla block, copied at the start
  long pos, end;   // next file offset to write; where the data ends
  int step, steps;
  uint32_t hash;   // of the copied player data
} job;
static uint32_t saved_hash = 0;   // of the player data last saved
static uint8_t players_due = 0;    // the interval passed while a job ran
static uint8_t compact_disabled = 0;
// What the last call of writeDataToDiskOnInterval wrote, for the slow-tick
// profiler (procedures.c)
static char save_label[48] = "save";

const char *saveStepLabel (void) {
  return save_label;
}

#define SAVE_FLASH_BLOCK 4096

// LittleFS (v2) stores a file in 4 KB flash blocks; block n > 0 starts with
// ctz(n) + 1 four-byte pointers, so it holds 4096 - 4 * (ctz(n) + 1) bytes
// of the file. Returns the file offset where the block after the one that
// holds `pos` starts. Only picks the step sizes: a wrong guess just costs a
// second erase in a step.
static long nextFlashBlock (long pos) {
  long start = 0;
  for (long n = 0; ; n ++) {
    long size = SAVE_FLASH_BLOCK - (n ? 4 * (__builtin_ctzl(n) + 1) : 0);
    if (pos < start + size) return start + size;
    start += size;
  }
}

static long tailBytes (void) {
  return (long)sizeof(player_data) + (long)vanillaSaveSize();
}

static uint32_t playerDataHash (void) {
  uint32_t hash = 2166136261u;
  const uint8_t *bytes = (const uint8_t *)player_data;
  for (size_t i = 0; i < sizeof(player_data); i ++) hash = (hash ^ bytes[i]) * 16777619u;
  return vanillaHash(hash);
}

// Copies player data and the vanilla block (what writePlayerDataToDisk
// writes after the block changes) into a new buffer, or returns NULL
static uint8_t *copyTail (void) {
  uint8_t *tail = malloc(tailBytes());
  if (!tail) return NULL;
  memcpy(tail, player_data, sizeof(player_data));
  vanillaSnapshot(tail + sizeof(player_data));
  return tail;
}

// Writes bytes `from` to `to` of the loaded dimension's save file: block
// changes from memory (gaps for pages that aren't allocated), then `tail`
static int writeFileRange (FILE *file, long from, long to, const uint8_t *tail) {
  while (from < to) {
    const uint8_t *src;
    long n;
    if (from < BLOCK_AREA_BYTES) {
      int p = (int)((from / (long)sizeof(BlockChange)) >> BLOCK_PAGE_SHIFT);
      long page_start = ((long)p << BLOCK_PAGE_SHIFT) * (long)sizeof(BlockChange);
      long page_end = page_start + (long)blockPageCapacity(p) * (long)sizeof(BlockChange);
      const BlockChange *page = block_pages[p] ? block_pages[p] : gap_page;
      src = (const uint8_t *)page + (from - page_start);
      n = (page_end < to ? page_end : to) - from;
    } else {
      src = tail + (from - BLOCK_AREA_BYTES);
      n = to - from;
    }
    if (fwrite(src, 1, n, file) != (size_t)n) return 1;
    from += n;
  }
  return 0;
}

// (`file` is NULL for a compaction: its first step opens it)
static void startJob (uint8_t kind, FILE *file, uint8_t *tail, long pos, long end) {
  job.kind = kind;
  job.dimension = current_dimension;
  job.file = file;
  job.tail = tail;
  job.pos = pos;
  job.end = end;
  job.step = 0;
  job.steps = file ? 1 : 2; // the commit (and the open)
  for (long p = pos; p < end; p = nextFlashBlock(p)) job.steps ++;
}

// Starts writing player data (block changes stay as they are)
static void startPlayerSave (void) {
  uint8_t *tail = copyTail();
  // No memory for the copy: save the old way, all at once
  if (!tail) { saved_hash = playerDataHash(); writePlayerDataToDisk(); return; }
  FILE *file = fopen(FILE_PATH, "r+b");
  if (!file) {
    free(tail);
    perror("Failed to open \"world16.bin\". Player updates have been dropped.");
    return;
  }
  setvbuf(file, NULL, _IONBF, 0);
  if (fseek(file, BLOCK_AREA_BYTES, SEEK_SET) != 0) {
    fclose(file);
    free(tail);
    perror("Failed to seek in \"world16.bin\". Player updates have been dropped.");
    return;
  }
  job.hash = playerDataHash();
  saved_hash = job.hash;
  startJob(SAVE_PLAYERS, file, tail, BLOCK_AREA_BYTES, BLOCK_AREA_BYTES + tailBytes());
}

// Starts folding the loaded dimension's journal into its file. Returns 0,
// or 1 if it couldn't start (try again later).
static int startCompaction (void) {
  int d = current_dimension;
  uint8_t *tail = NULL;
  long end = BLOCK_AREA_BYTES;
  // The Overworld's file ends with the player data: written too
  if (d == DIM_overworld) {
    if (!(tail = copyTail())) return 1;
    end += tailBytes();
  }
  // Everything in the journal file goes to .old; new changes, and those
  // still waiting in journal_pending, to a new journal. (The file was just
  // committed, so closing it writes nothing.)
  char old[48];
  oldJournalPath(d, old, sizeof(old));
  // Another dimension's waiting entries go to its own journal first
  if (journal_pending_count && journal_pending_dim != d) writePendingEntries();
  if (journal) { fclose(journal); journal = NULL; }
  journal_dirty = journal_pending_count > 0;
  if (rename(journal_paths[d], old) != 0) {
    perror("Failed to set the block change journal aside for compaction");
    free(tail);
    journal = openJournal(journal_paths[d], "ab");
    return 1;
  }
  journal = openJournal(journal_paths[d], "wb");
  if (!journal) perror("Failed to open the block change journal");
  journal_entries = journal_pending_count;
  if (tail) {
    job.hash = playerDataHash();
    saved_hash = job.hash;
  }
  startJob(SAVE_COMPACT, NULL, tail, 0, end);
  return 0;
}

// One step of the job: the rest of a flash block, or the commit
static void saveJobStepHere (void);
static void saveJobStep (void) {
  // A compaction writes its dimension's block changes
  uint8_t was = current_dimension;
  if (job.dimension != was) setDimension(job.dimension);
  saveJobStepHere();
  if (current_dimension != was) setDimension(was);
}
static void saveJobStepHere (void) {
  const char *name = (job.kind == SAVE_COMPACT ? block_paths[job.dimension] : FILE_PATH) + strlen(FS_DIR);
  job.step ++;
  snprintf(save_label, sizeof(save_label), "save:%s %s %d/%d",
    job.kind == SAVE_COMPACT ? "compact" : "players", name, job.step, job.steps);
  int failed = 0;
  // A compaction's file is opened in a step of its own
  if (!job.file) {
    job.file = fopen(block_paths[job.dimension], "r+b");
    // The Nether's and the End's files don't exist until their first save
    if (!job.file && job.dimension != DIM_overworld) job.file = fopen(block_paths[job.dimension], "wb");
    if (job.file) { setvbuf(job.file, NULL, _IONBF, 0); return; }
    // .old and the journal hold everything; boot folds them in
    perror("Failed to open the block changes file for compaction");
    compact_disabled = 1;
    free(job.tail);
    job.tail = NULL;
    job.kind = SAVE_IDLE;
    return;
  }
  if (job.pos < job.end) {
    long to = nextFlashBlock(job.pos);
    if (to > job.end) to = job.end;
    failed = writeFileRange(job.file, job.pos, to, job.tail);
    job.pos = to;
    if (!failed) return;
  }
  // Commit: the file switches over to what was written. (After a failed
  // write it holds the new data up to there and the old after it, which
  // the journals still cover for block changes.)
  if (fclose(job.file) != 0) failed = 1;
  if (job.kind == SAVE_COMPACT) {
    char old[48];
    oldJournalPath(job.dimension, old, sizeof(old));
    if (!failed) remove(old);
    else {
      // .old and the journal still hold everything; boot folds them in
      perror("Failed to compact the block changes file");
      compact_disabled = 1;
      saved_hash = 0;
    }
  } else if (failed) {
    perror("Failed to write to \"world16.bin\". Player updates have been dropped.");
    saved_hash = 0;
  }
  free(job.tail);
  job.tail = NULL;
  job.file = NULL;
  job.kind = SAVE_IDLE;
}

// Runs the job to the end now (before a dimension switch, a sync write of
// player data or closing the world)
static void finishSaveJob (void) {
  while (job.kind != SAVE_IDLE) saveJobStep();
}

void requestPlayerDataSave () {
  // The next interval write comes in ~2 s (several grants share it)
  int64_t soon = get_program_time() - DISK_SYNC_INTERVAL + 2000000;
  if (last_disk_sync_time > soon) last_disk_sync_time = soon;
}

// Called every server tick: does at most one flash step
void writeDataToDiskOnInterval () {

  int64_t now = get_program_time();
  snprintf(save_label, sizeof(save_label), "save");

  // Every loaded dimension has a journal of its own. At most one flash
  // step per tick in all: the first journal commit that's due, else the
  // save job's next step, else starting a player save or a compaction.
  uint8_t was = current_dimension;
  static uint8_t compact_ready[DIMENSION_COUNT];
  static int64_t journal_sync_time[DIMENSION_COUNT];
  static int64_t compact_retry_time[DIMENSION_COUNT];
  int compact_dim = -1;       // a dimension whose compaction can start
  uint8_t compact_held = false; // a compaction waits for its journal commit
  uint8_t stepped = false;
  for (int d = 0; d < DIMENSION_COUNT && !stepped; d ++) {
    if (!block_stores[d].loaded) continue;
    if (d != current_dimension) setDimension(d);
    // A compaction is due: commit the journal first, so the next tick can
    // set it aside without much left to write
    uint8_t compact_due = journal_entries >= JOURNAL_COMPACT_ENTRIES && job.kind == SAVE_IDLE &&
      !compact_disabled && !block_changes_lost &&
      (compact_retry_time[d] == 0 || now - compact_retry_time[d] > 60000000);
    if (compact_ready[d] && compact_due) compact_held = true;
    if (compact_due && compact_dim < 0 && (compact_ready[d] || !journal_dirty)) compact_dim = d;
    // Push journaled block changes to flash, at most every
    // JOURNAL_SYNC_INTERVAL: more ticks per second shouldn't mean more
    // flash writes. Each commit costs an erase (LittleFS continues the
    // file in a new block), ~45 ms.
    if (journal_dirty && journal && !(compact_ready[d] && compact_due) &&
        (now - journal_sync_time[d] >= JOURNAL_SYNC_INTERVAL || compact_due)) {
      if (journal_pending_dim == d) writePendingEntries();
      fflush(journal);
      fsync(fileno(journal)); // commit to flash, not just the file cache
      journal_dirty = 0;
      journal_sync_time[d] = now;
      compact_ready[d] = compact_due;
      snprintf(save_label, sizeof(save_label), "save:journal %s", journal_paths[d] + strlen(FS_DIR));
      stepped = true;
    }
  }
  if (current_dimension != was) setDimension(was);
  if (stepped) {
  } else if (job.kind != SAVE_IDLE) {
    saveJobStep();
  } else if (players_due && !compact_held) {
    players_due = 0;
    startPlayerSave();
  } else if (compact_dim >= 0) {
    // Fold a large journal back into its file. After a failure to start,
    // retry once a minute, not every tick.
    if (compact_dim != current_dimension) setDimension(compact_dim);
    compact_ready[compact_dim] = 0;
    compact_retry_time[compact_dim] = startCompaction() ? (now ? now : 1) : 0;
    if (job.kind != SAVE_IDLE) snprintf(save_label, sizeof(save_label), "save:compact set journal aside");
    if (current_dimension != was) setDimension(was);
  }

  // Player data every DISK_SYNC_INTERVAL, when it changed since the last
  // save (FNV-1a hash of it)
  if (now - last_disk_sync_time < DISK_SYNC_INTERVAL) return;
  last_disk_sync_time = now;
  if (playerDataHash() != saved_hash) players_due = 1;
  #ifdef DISK_SYNC_BLOCKS_ON_INTERVAL
  writeBlockChangesToDisk(0, block_changes_count);
  #endif

}

#ifdef ALLOW_CHESTS
// Writes a chest slot change to disk
void writeChestChangesToDisk (uint8_t *storage_ptr, uint8_t slot) {
  /**
   * More chest-related memory hacks!!
   *
   * Since chests are implemented in the block changes, any changes to
   * the contents of a chest have to be synced to the block changes part
   * of the world file. The storage pointer points to the block entry
   * directly following the chest itself, in the same page:
   * blockChangeIndexOf finds which entry that is. Each entry holds 2
   * slots (chestSlot), so CHEST_SLOT_ENTRY gives the one to save.
   */
  int index = blockChangeIndexOf(storage_ptr);
  if (index < 0) return;
  index += CHEST_SLOT_ENTRY(slot);
  writeBlockChangesToDisk(index, index);
}
#endif

#endif
