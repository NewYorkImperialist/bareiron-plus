#include "globals.h"

#ifdef SYNC_WORLD_TO_DISK

#ifdef ESP_PLATFORM
  #include "esp_littlefs.h"
  #define FILE_PATH "/littlefs/world.bin"
  #define LOG_PATH "/littlefs/world.log"
#else
  #include <stdio.h>
  #define FILE_PATH "world.bin"
  #define LOG_PATH "world.log"
#endif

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

// Rewrites the block changes section of world.bin and empties the journal
static int compactJournal () {
  if (journal) { fclose(journal); journal = NULL; }
  FILE *file = fopen(FILE_PATH, "r+b");
  if (!file) { perror("Failed to open world.bin for compaction"); return 1; }
  size_t written = fwrite(block_changes, 1, sizeof(block_changes), file);
  fclose(file);
  if (written != sizeof(block_changes)) { perror("Failed to compact world.bin"); return 1; }
  journal = fopen(LOG_PATH, "wb");
  journal_entries = 0;
  journal_dirty = 0;
  return journal == NULL;
}

// Applies journal entries left over from the previous run
static void replayJournal () {
  FILE *log = fopen(LOG_PATH, "rb");
  if (!log) return;
  JournalEntry entry;
  int replayed = 0;
  while (fread(&entry, sizeof(entry), 1, log) == 1) {
    if (entry.index >= MAX_BLOCK_CHANGES) continue;
    block_changes[entry.index] = entry.change;
    replayed ++;
  }
  fclose(log);
  printf("Replayed %d block changes from the journal\n", replayed);
}

#include "tools.h"
#include "registries.h"
#include "serialize.h"

int64_t last_disk_sync_time = 0;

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

  // Attempt to open existing world file
  FILE *file = fopen(FILE_PATH, "rb");
  if (file) {

    // Read block changes from the start of the file directly into memory
    size_t read = fread(block_changes, 1, sizeof(block_changes), file);
    if (read != sizeof(block_changes)) {
      printf("Read %u bytes from \"world.bin\", expected %u (block changes). Aborting.\n", read, sizeof(block_changes));
      fclose(file);
      return 1;
    }
    // Apply changes saved to the journal since world.bin was last compacted
    replayJournal();
    // Find the index of the last occupied entry to recover block_changes_count
    for (int i = 0; i < MAX_BLOCK_CHANGES; i ++) {
      if (block_changes[i].block == 0xFF) continue;
      if (block_changes[i].block == B_chest) i += 14;
      if (i >= block_changes_count) block_changes_count = i + 1;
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

  // Fold any journal into world.bin and start a fresh, empty one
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
