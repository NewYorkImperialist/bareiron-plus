#ifndef H_BLOCKSTORE
#define H_BLOCKSTORE

#include <stdint.h>

#include "globals.h"
#include "registries.h"

/*
 * Block changes are kept in pages of BLOCK_PAGE_ENTRIES entries, allocated
 * from the heap as a loaded dimension needs them (blockstore.c), instead
 * of one static array of MAX_BLOCK_CHANGES entries. Entry i is BC(i), at
 * the same index as in the save files, which still hold all
 * MAX_BLOCK_CHANGES entries (serialize.c), so the file format is unchanged.
 * Each dimension has its own store (page index, section bits, count): the
 * names below are those of current_dimension's (setDimension switches).
 *
 * Rules the rest of the code can rely on:
 *  - pages 0 to blockPagesUsed() - 1 are allocated: BC(i) is valid for
 *    every i < block_changes_count, and every entry from
 *    block_changes_count on is a gap (block B_NONE);
 *  - a chest and its 14 item entries are always in the same page, so a
 *    chest's storage pointer covers 98 contiguous bytes, and the pages
 *    can be walked one at a time (skipping chest items with
 *    blockRecordLength);
 *  - entries never move while the server runs (open chests point into
 *    them); only loading a dimension can renumber them.
 */

#define BLOCK_PAGE_SHIFT 8
#define BLOCK_PAGE_ENTRIES (1 << BLOCK_PAGE_SHIFT)
#define BLOCK_PAGE_MASK (BLOCK_PAGE_ENTRIES - 1)
#define BLOCK_PAGE_COUNT ((MAX_BLOCK_CHANGES + BLOCK_PAGE_ENTRIES - 1) / BLOCK_PAGE_ENTRIES)
// Size of the block changes part of the save files
#define BLOCK_AREA_BYTES ((long)MAX_BLOCK_CHANGES * (long)sizeof(BlockChange))

// Page allocation stops (new block changes fail) when the free heap would
// drop below this, so a big build can't take the memory connections need
#ifndef BLOCK_PAGE_HEAP_RESERVE
  #define BLOCK_PAGE_HEAP_RESERVE (24 * 1024)
#endif

typedef struct {
  BlockChange *pages[BLOCK_PAGE_COUNT];
  // Per page: bit blockSectionBit(...) is set if the page may hold a block
  // change (or chest) in that 16x16x16 section. Lookups skip pages without it.
  uint64_t sections[BLOCK_PAGE_COUNT];
  // One past the last entry in use
  int count;
  // No gaps below this index; when below count, it's a gap
  int gap_hint;
  // Set if a page couldn't be allocated while loading: the save files then
  // hold changes that aren't in memory, so they must not be rewritten
  uint8_t lost;
  // The dimension's saved changes are in memory (see setDimension)
  uint8_t loaded;
} BlockStore;

extern BlockStore block_stores[DIMENSION_COUNT];
// current_dimension's store
extern BlockStore *block_store;
#define block_pages (block_store->pages)
#define block_page_sections (block_store->sections)
#define block_changes_count (block_store->count)
#define block_changes_lost (block_store->lost)

#define BC(i) (block_pages[(i) >> BLOCK_PAGE_SHIFT][(i) & BLOCK_PAGE_MASK])

// Pages in use: those holding entries below block_changes_count
static inline int blockPagesUsed (void) {
  return (block_changes_count + BLOCK_PAGE_MASK) >> BLOCK_PAGE_SHIFT;
}
// Entries of page p that are below block_changes_count
static inline int blockPageLength (int p) {
  int n = block_changes_count - (p << BLOCK_PAGE_SHIFT);
  return n > BLOCK_PAGE_ENTRIES ? BLOCK_PAGE_ENTRIES : n;
}
// Entries of page p that exist in the save files (the last page is partial)
static inline int blockPageCapacity (int p) {
  int n = MAX_BLOCK_CHANGES - (p << BLOCK_PAGE_SHIFT);
  return n > BLOCK_PAGE_ENTRIES ? BLOCK_PAGE_ENTRIES : n;
}
// Entries taken by the record starting with this block: a chest's 14 item
// entries follow it
static inline int blockRecordLength (block_t block) {
  #ifdef ALLOW_CHESTS
    return block == B_chest ? 15 : 1;
  #else
    (void)block;
    return 1;
  #endif
}
// Slot `slot` (0 to 26) of the chest whose 14 item entries start at
// `storage`: 3 bytes (item ID, little-endian, then count), two slots in the
// first 6 bytes of each entry, as in the 6-byte entries of old saves
static inline uint8_t *chestSlot (uint8_t *storage, int slot) {
  return storage + (slot >> 1) * sizeof(BlockChange) + (slot & 1) * 3;
}
// The entry holding a chest slot, counted from the first item entry
#define CHEST_SLOT_ENTRY(slot) ((slot) >> 1)

// The bit of the 16x16x16 section holding x, y, z in block_page_sections
static inline uint64_t blockSectionBit (int x, int y, int z) {
  uint32_t h = (uint32_t)(x >> 4) * 0x9E3779B1u ^ (uint32_t)(y >> 4) * 0x85EBCA77u ^ (uint32_t)(z >> 4) * 0xC2B2AE3Du;
  return (uint64_t)1 << (h >> 26);
}

/*
 * Each page also carries, right after its entries, a 2048-bit Bloom filter
 * of the exact coordinates of its records (two bits per record), so a
 * lookup of one position reads only the pages that may hold it (about 5%
 * of the others when a page is full). It costs 256 bytes per page, which
 * makes a page exactly 2 KB (256 entries of 7 bytes, then the filter).
 */
#define BLOCK_BLOOM_BITS 2048
#define BLOCK_PAGE_ALLOC_BYTES (BLOCK_PAGE_ENTRIES * sizeof(BlockChange) + BLOCK_BLOOM_BITS / 8)

static inline uint32_t blockCoordHash (int x, int y, int z) {
  uint32_t h = (uint32_t)x * 0x9E3779B1u ^ (uint32_t)z * 0x85EBCA77u ^ (uint32_t)y * 0xC2B2AE3Du;
  h ^= h >> 15;
  h *= 0x2C1B3C6Du;
  h ^= h >> 12;
  return h;
}
static inline uint32_t *blockPageBloom (int p) {
  return (uint32_t *)(block_pages[p] + BLOCK_PAGE_ENTRIES);
}
// Whether page p may hold a record at the position with this blockCoordHash
static inline int blockPageMayHold (int p, uint32_t h) {
  const uint32_t *bloom = blockPageBloom(p);
  uint32_t a = h & (BLOCK_BLOOM_BITS - 1), b = (h >> 11) & (BLOCK_BLOOM_BITS - 1);
  return (bloom[a >> 5] >> (a & 31)) & (bloom[b >> 5] >> (b & 31)) & 1;
}

// Frees every page of current_dimension's store: no block changes
void clearBlockChanges (void);
// Entry i for loading it from a save, allocating its page (as all gaps)
// if needed. NULL if out of range or out of memory (block_changes_lost).
BlockChange *blockChangeSlot (int i);
// Memory for one page (BLOCK_PAGE_ALLOC_BYTES), for reading a save into
// before it goes in block_pages, or NULL. Free it with free().
BlockChange *newBlockPage (void);
// After loading entries with blockChangeSlot or into block_pages: sets
// block_changes_count, makes sure the rules above hold and frees unused
// pages. Returns 1 if entries had to be renumbered (a chest crossed a
// page boundary), in which case the save files must be rewritten.
int finishLoadingBlockChanges (void);
// Replaces all block changes with n entries (indexes kept). For the VM
// terrain proxy and tests.
void setBlockChanges (const BlockChange *entries, int n);
// Copies the entries below block_changes_count to out
void copyBlockChanges (BlockChange *out);
// Index of the entry holding this pointer (a chest's storage), or -1
int blockChangeIndexOf (const void *ptr);
// A free entry for a new block change (the first gap, or a new one at the
// end), or -1 if there's no room or memory. Raises block_changes_count to
// include it, so it must be written right away.
int allocBlockChange (void);
// The same for a chest: 15 consecutive free entries in one page
int allocChestRecord (void);
// Entries from..to just became gaps: updates the free-entry hint, the
// page's section bits, and lowers block_changes_count (freeing pages) if
// they were the last ones. Call after saving them.
void releasedBlockChanges (int from, int to);
// Marks a record written at i in its page's section bits
void noteBlockChange (int i);
// Heap held by block change pages (of every dimension), in bytes
int blockPagesBytes (void);
// About how many new block changes can still be stored (pages already
// allocated plus what the free heap above BLOCK_PAGE_HEAP_RESERVE allows;
// gaps aren't counted), for explosions
int blockChangesRoom (void);

#endif
