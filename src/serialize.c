#include "globals.h"

#ifdef SYNC_WORLD_TO_DISK

#include <stdio.h>
#include <string.h>

#ifdef ESP_PLATFORM
  #include "esp_littlefs.h"
  #define FS_DIR "/littlefs/"
#else
  #define FS_DIR ""
#endif
#define FILE_PATH FS_DIR "world.bin"
#define LOG_PATH FS_DIR "world.log"
// The loaded dimension and where the group arrived in each (dimension.c)
#define DIM_PATH FS_DIR "dim.bin"

#include "tools.h"
#include "registries.h"
#include "serialize.h"
#include "dimension.h"

/*
 * Every dimension has its own block changes and journal. The Overworld's
 * are the first part of world.bin (player data follows) and world.log, the
 * same files as before there were dimensions. The Nether's and the End's
 * files hold only block changes, and get created the first time something
 * there is saved. Only the loaded dimension's changes are in memory.
 */
static const char *const block_paths[DIMENSION_COUNT] = { FILE_PATH, FS_DIR "nether.bin", FS_DIR "end.bin" };
static const char *const journal_paths[DIMENSION_COUNT] = { LOG_PATH, FS_DIR "nether.log", FS_DIR "end.log" };

/*
 * Block changes are appended to a small journal file (world.log) instead of
 * being written into the middle of world.bin. LittleFS handles appends
 * cheaply, but editing the middle of a large file can rewrite everything
 * after that point, which made every mined block take a long time to save
 * (and wore out the flash). On boot, and when the journal gets big, it's
 * folded back into world.bin.
 */
typedef struct {
  uint16_t index;
  BlockChange change;
} __attribute__((packed)) JournalEntry;

#define JOURNAL_COMPACT_ENTRIES 8192

// Minimum time between commits of the journal to flash, in microseconds
#define JOURNAL_SYNC_INTERVAL 1000000

static FILE *journal = NULL;
static int journal_entries = 0;
static int journal_dirty = 0;
static int64_t last_journal_sync_time = 0;

// Rewrites the loaded dimension's block changes file (for the Overworld,
// the block changes section of world.bin) and empties its journal
static int compactJournal () {
  if (journal) { fclose(journal); journal = NULL; }
  const char *path = block_paths[current_dimension];
  FILE *file = fopen(path, "r+b");
  // The Nether's and the End's files don't exist until their first save
  if (!file && current_dimension != DIM_overworld) file = fopen(path, "wb");
  if (!file) { perror("Failed to open the block changes file for compaction"); return 1; }
  size_t written = fwrite(block_changes, 1, sizeof(block_changes), file);
  fclose(file);
  if (written != sizeof(block_changes)) { perror("Failed to compact the block changes file"); return 1; }
  journal = fopen(journal_paths[current_dimension], "wb");
  journal_entries = 0;
  journal_dirty = 0;
  return journal == NULL;
}

// Applies the loaded dimension's journal entries saved since its file was
// last compacted. Returns how many entries the journal holds; *torn is set
// if it ends partway through one (power was lost while appending).
static int replayJournal (int *torn) {
  if (torn) *torn = 0;
  FILE *log = fopen(journal_paths[current_dimension], "rb");
  if (!log) return 0;
  JournalEntry entry;
  int entries = 0, replayed = 0;
  size_t got;
  while ((got = fread(&entry, 1, sizeof(entry), log)) == sizeof(entry)) {
    entries ++;
    if (entry.index >= MAX_BLOCK_CHANGES) continue;
    block_changes[entry.index] = entry.change;
    replayed ++;
  }
  fclose(log);
  if (torn) *torn = got != 0;
  printf("Replayed %d block changes from the journal\n", replayed);
  return entries;
}

int64_t last_disk_sync_time = 0;

// Finds the index of the last occupied entry to recover block_changes_count
static void recoverBlockChangesCount () {
  block_changes_count = 0;
  for (int i = 0; i < MAX_BLOCK_CHANGES; i ++) {
    if (block_changes[i].block == 0xFF) continue;
    if (block_changes[i].block == B_chest) i += 14;
    if (i >= block_changes_count) block_changes_count = i + 1;
  }
}

// Reads the loaded dimension's block changes file into block_changes, if
// the file exists yet. A short file leaves the rest of the entries as they
// were (cleared).
static void readBlockFile () {
  FILE *file = fopen(block_paths[current_dimension], "rb");
  if (!file) return;
  size_t read = fread(block_changes, 1, sizeof(block_changes), file);
  fclose(file);
  if (read != sizeof(block_changes)) {
    printf("Read only %u of %u bytes of %s\n", (unsigned)read, (unsigned)sizeof(block_changes), block_paths[current_dimension]);
  }
}

/*
 * dim.bin: which dimension the group is in and where it arrived in each.
 * A dimension switch writes it twice: first with `pending` set to the
 * target (before anyone is moved), and once everything is saved, with
 * `current` set to the target as well. If power is lost in between, the
 * next boot finishes the switch (initSerializer). Without dim.bin the
 * world starts in the Overworld, as it did before dimensions.
 */
typedef struct {
  char magic[4];
  uint8_t current;
  uint8_t pending;
  uint8_t reserved[2];
  DimensionAnchor anchor[DIMENSION_COUNT];
} __attribute__((packed)) DimensionFile;

static const char dim_magic[4] = { 'D', 'I', 'M', '1' };

void writeDimensionState (uint8_t current, uint8_t pending) {
  DimensionFile state = { .current = current, .pending = pending };
  memcpy(state.magic, dim_magic, sizeof(dim_magic));
  memcpy(state.anchor, dimension_anchor, sizeof(state.anchor));
  FILE *file = fopen(DIM_PATH, "wb");
  if (!file) { perror("Failed to open dim.bin for writing"); return; }
  if (fwrite(&state, 1, sizeof(state), file) != sizeof(state)) perror("Failed to write dim.bin");
  fflush(file);
  fsync(fileno(file));
  fclose(file);
}

// Loads dim.bin into current_dimension and dimension_anchor. Returns the
// target of an unfinished switch, which is current_dimension if there's none.
static uint8_t readDimensionState () {
  DimensionFile state;
  FILE *file = fopen(DIM_PATH, "rb");
  if (!file) return current_dimension;
  size_t read = fread(&state, 1, sizeof(state), file);
  fclose(file);
  if (
    read != sizeof(state) || memcmp(state.magic, dim_magic, sizeof(dim_magic)) != 0 ||
    state.current >= DIMENSION_COUNT || state.pending >= DIMENSION_COUNT
  ) {
    printf("dim.bin is damaged, starting in the Overworld\n");
    return current_dimension;
  }
  current_dimension = state.current;
  memcpy(dimension_anchor, state.anchor, sizeof(dimension_anchor));
  return state.pending;
}

// Before the group leaves the loaded dimension: commits its journal to
// flash and closes it. Its file and journal then hold all of its changes.
void saveDimensionBlocks () {
  if (!journal) return;
  fflush(journal);
  fsync(fileno(journal));
  fclose(journal);
  journal = NULL;
  journal_entries = 0;
  journal_dirty = 0;
}

// Loads the saved block changes of current_dimension into block_changes,
// which must be cleared, and opens its journal to append to
void loadDimensionBlocks () {
  readBlockFile();
  int torn;
  int entries = replayJournal(&torn);
  recoverBlockChangesCount();
  // A journal that ends partway through an entry can't be appended to:
  // fold it into the file and start a clean one
  if (torn) {
    if (compactJournal()) perror("Failed to compact the block change journal");
    return;
  }
  journal = fopen(journal_paths[current_dimension], "ab");
  journal_entries = entries;
  journal_dirty = 0;
  if (!journal) perror("Failed to open the block change journal");
}

// Commits the journal to flash now, instead of within the next second
void syncJournal () {
  if (!journal) return;
  fflush(journal);
  fsync(fileno(journal));
  journal_dirty = 0;
}

// Restores world data from disk, or writes world file if it doesn't exist
int initSerializer () {

  last_disk_sync_time = get_program_time();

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

  // Which dimension the group is in. If power was lost during a switch,
  // the switch is finished: its target gets loaded and everyone moved there.
  uint8_t pending = readDimensionState();
  uint8_t finish_switch = pending != current_dimension;
  current_dimension = pending;

  // Attempt to open existing world file
  FILE *file = fopen(FILE_PATH, "rb");
  if (file) {

    // The Overworld's block changes are at the start of the file. In the
    // Nether or the End, they stay on flash until the group comes back.
    size_t read;
    if (current_dimension == DIM_overworld) {
      // Read block changes from the start of the file directly into memory
      read = fread(block_changes, 1, sizeof(block_changes), file);
      if (read != sizeof(block_changes)) {
        printf("Read %u bytes from \"world.bin\", expected %u (block changes). Aborting.\n", read, sizeof(block_changes));
        fclose(file);
        return 1;
      }
      // Apply changes saved to the journal since world.bin was last compacted
      replayJournal(NULL);
      recoverBlockChangesCount();
    }
    // Seek past block changes to start reading player data
    if (fseek(file, sizeof(block_changes), SEEK_SET) != 0) {
      perror("Failed to seek to player data in \"world.bin\". Aborting.");
      fclose(file);
      return 1;
    }
    // Read player data directly into memory
    read = fread(player_data, 1, sizeof(player_data), file);
    fclose(file);
    if (read != sizeof(player_data)) {
      printf("Read %u bytes from \"world.bin\", expected %u (player data). Aborting.\n", read, sizeof(player_data));
      return 1;
    }

  } else { // World file doesn't exist or failed to open
    printf("No \"world.bin\" file found, creating one...\n\n");

    // Try to create the file in binary write mode
    file = fopen(FILE_PATH, "wb");
    if (!file) {
      perror(
        "Failed to open \"world.bin\" for writing.\n"
        "Consider checking permissions or disabling SYNC_WORLD_TO_DISK in \"globals.h\"."
      );
      return 1;
    }
    // Write initial block changes array
    // This should be done after all entries have had `block` set to 0xFF
    size_t written = fwrite(block_changes, 1, sizeof(block_changes), file);
    if (written != sizeof(block_changes)) {
      perror(
        "Failed to write initial block data to \"world.bin\".\n"
        "Consider checking permissions or disabling SYNC_WORLD_TO_DISK in \"globals.h\"."
      );
      fclose(file);
      return 1;
    }
    // Seek past written block changes to start writing player data
    if (fseek(file, sizeof(block_changes), SEEK_SET) != 0) {
      perror(
        "Failed to seek past block changes in \"world.bin\"."
        "Consider checking permissions or disabling SYNC_WORLD_TO_DISK in \"globals.h\"."
      );
      fclose(file);
      return 1;
    }
    // Write initial player data to disk (should be just nulls?)
    written = fwrite(player_data, 1, sizeof(player_data), file);
    fclose(file);
    if (written != sizeof(player_data)) {
      perror(
        "Failed to write initial player data to \"world.bin\".\n"
        "Consider checking permissions or disabling SYNC_WORLD_TO_DISK in \"globals.h\"."
      );
      return 1;
    }

  }

  // The Nether's and the End's block changes have files of their own
  if (current_dimension != DIM_overworld) {
    readBlockFile();
    replayJournal(NULL);
    recoverBlockChangesCount();
  }

  if (finish_switch) {
    printf("Finishing the interrupted switch to dimension %d\n", current_dimension);
    placeAllPlayersAtArrival();
    writePlayerDataToDisk();
    writeDimensionState(current_dimension, current_dimension);
  }

  // Fold any journal into its file and start a fresh, empty one
  if (compactJournal()) {
    perror("Failed to open the block change journal. Aborting.");
    return 1;
  }

  return 0;
}

// Writes a range of block change entries to disk
void writeBlockChangesToDisk (int from, int to) {

  if (!journal) {
    perror("Block change journal isn't open. Block updates have been dropped.");
    return;
  }

  for (int i = from; i <= to && i < MAX_BLOCK_CHANGES; i ++) {
    JournalEntry entry = { .index = (uint16_t)i, .change = block_changes[i] };
    if (fwrite(&entry, sizeof(entry), 1, journal) != 1) {
      perror("Failed to append to the block change journal. Block updates have been dropped.");
      return;
    }
    journal_entries ++;
  }
  // Flushed to flash by writeDataToDiskOnInterval, at most once per second
  journal_dirty = 1;
}

// Writes all player data to disk
void writePlayerDataToDisk () {

  // Try to open the file in rw (without overwriting)
  FILE *file = fopen(FILE_PATH, "r+b");
  if (!file) {
    perror("Failed to open \"world.bin\". Player updates have been dropped.");
    return;
  }
  // Seek past block changes in file
  if (fseek(file, sizeof(block_changes), SEEK_SET) != 0) {
    fclose(file);
    perror("Failed to seek in \"world.bin\". Player updates have been dropped.");
    return;
  }
  // Write full player data array to file
  // Since this is a bigger write, it should ideally be done infrequently
  if (fwrite(&player_data, 1, sizeof(player_data), file) != sizeof(player_data)) {
    fclose(file);
    perror("Failed to write to \"world.bin\". Player updates have been dropped.");
    return;
  }

  fclose(file);
}

// Writes data queued for interval writes, but only if enough time has passed
void writeDataToDiskOnInterval () {

  // Push journaled block changes to flash (cheap: it's an append). This is
  // called every server tick, so limit it to once per second: more ticks
  // per second shouldn't mean more flash writes.
  int64_t now = get_program_time();
  if (journal_dirty && journal && now - last_journal_sync_time >= JOURNAL_SYNC_INTERVAL) {
    fflush(journal);
    fsync(fileno(journal)); // commit to flash, not just the file cache
    journal_dirty = 0;
    last_journal_sync_time = now;
  }
  // Fold a large journal back into world.bin
  if (journal_entries >= JOURNAL_COMPACT_ENTRIES) compactJournal();

  // Skip this write if enough time hasn't passed since the last one
  if (get_program_time() - last_disk_sync_time < DISK_SYNC_INTERVAL) return;
  last_disk_sync_time = get_program_time();

  // Write full player data and block changes buffers
  writePlayerDataToDisk();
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
   * Since chests are implemented in the block_changes array, any
   * changes to the contents of a chest have to be synced to the block
   * changes part of the world file. The index of the "blocks" is
   * determined as such:
   *
   * The storage pointer points to the block entry directly following
   * the chest itself. To get the index of this entry, we can subtract
   * the pointer to the block changes array (cast to uint8_t*) from the
   * storage pointer. This gets us the amount of bytes between the start
   * of the block changes array and the chest's item data, as a pointer.
   * To get the actual block index, we cast this weird pointer to an
   * integer, and divide it by the byte size of the BlockChange struct.
   * Finally, the chest slot divided by 2 is added to this index to get
   * the block entry pertaining to the relevant chest slot, as each
   * entry encodes exactly 2 slots.
   */
  int index = (int)(storage_ptr - (uint8_t *)block_changes) / sizeof(BlockChange) + slot / 2;
  writeBlockChangesToDisk(index, index);
}
#endif

#endif
