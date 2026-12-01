#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
  #include "esp_system.h"
#endif

#include "globals.h"
#include "registries.h"
#include "blockstore.h"

/*
 * Paged storage of the loaded dimensions' block changes (see blockstore.h).
 * Before, block_changes was a static array of MAX_BLOCK_CHANGES (20000)
 * entries: 117 KB of RAM whether the world had 80 changes or 20000. Now a
 * page of 256 entries (1.75 KB, plus its 256-byte Bloom filter) is taken
 * from the heap only once something is stored in it, so the memory follows
 * what players actually built.
 */

BlockStore block_stores[DIMENSION_COUNT];
BlockStore *block_store = &block_stores[0];

// No gaps below this index; when below block_changes_count, it's a gap
#define first_gap_hint (block_store->gap_hint)

#define PAGE_BYTES (BLOCK_PAGE_ENTRIES * sizeof(BlockChange))

static void fillGaps (BlockChange *entries, int n) {
  for (int i = 0; i < n; i ++) entries[i] = (BlockChange){ 0, 0, 0, B_NONE };
}

// Allocates page p (all gaps) if it isn't yet. While playing (`playing`),
// not if that would leave less than BLOCK_PAGE_HEAP_RESERVE of free heap.
static int ensurePage (int p, int playing) {
  if (p < 0 || p >= BLOCK_PAGE_COUNT) return 0;
  if (block_pages[p]) return 1;
  #ifdef ESP_PLATFORM
    if (playing && esp_get_free_heap_size() < BLOCK_PAGE_ALLOC_BYTES + BLOCK_PAGE_HEAP_RESERVE) return 0;
  #else
    (void)playing;
  #endif
  BlockChange *page = newBlockPage();
  if (!page) return 0;
  fillGaps(page, BLOCK_PAGE_ENTRIES);
  block_pages[p] = page;
  block_page_sections[p] = 0;
  memset(blockPageBloom(p), 0, BLOCK_BLOOM_BITS / 8);
  return 1;
}

BlockChange *newBlockPage (void) {
  return malloc(BLOCK_PAGE_ALLOC_BYTES);
}

static void addToBloom (int p, const BlockChange *change) {
  uint32_t h = blockCoordHash(change->x, change->y, change->z);
  uint32_t a = h & (BLOCK_BLOOM_BITS - 1), b = (h >> 11) & (BLOCK_BLOOM_BITS - 1);
  uint32_t *bloom = blockPageBloom(p);
  bloom[a >> 5] |= 1u << (a & 31);
  bloom[b >> 5] |= 1u << (b & 31);
}

// Frees the pages from `keep` on
static void freePagesFrom (int keep) {
  for (int p = keep; p < BLOCK_PAGE_COUNT; p ++) {
    free(block_pages[p]);
    block_pages[p] = NULL;
    block_page_sections[p] = 0;
  }
}

// Recomputes page p's section bits and Bloom filter from its records
static void rebuildSections (int p) {
  uint64_t bits = 0;
  BlockChange *page = block_pages[p];
  memset(blockPageBloom(p), 0, BLOCK_BLOOM_BITS / 8);
  int n = blockPageLength(p);
  for (int j = 0; j < n; j += blockRecordLength(page[j].block)) {
    if (page[j].block == B_NONE) continue;
    bits |= blockSectionBit(page[j].x, page[j].y, page[j].z);
    addToBloom(p, &page[j]);
  }
  block_page_sections[p] = bits;
}

void clearBlockChanges (void) {
  freePagesFrom(0);
  block_changes_count = 0;
  first_gap_hint = 0;
  block_changes_lost = 0;
}

int blockPagesBytes (void) {
  int pages = 0;
  for (int d = 0; d < DIMENSION_COUNT; d ++) {
    for (int p = 0; p < BLOCK_PAGE_COUNT; p ++) if (block_stores[d].pages[p]) pages ++;
  }
  return pages * (int)BLOCK_PAGE_ALLOC_BYTES;
}

int blockChangesRoom (void) {
  int left = MAX_BLOCK_CHANGES - block_changes_count;
  #ifdef ESP_PLATFORM
    int allocated = 0;
    for (int p = 0; p < BLOCK_PAGE_COUNT; p ++) if (block_pages[p]) allocated ++;
    int room = allocated * BLOCK_PAGE_ENTRIES - block_changes_count;
    long heap = (long)esp_get_free_heap_size() - BLOCK_PAGE_HEAP_RESERVE;
    if (heap > 0) room += (int)(heap / (long)BLOCK_PAGE_ALLOC_BYTES) * BLOCK_PAGE_ENTRIES;
    if (room < left) left = room;
  #endif
  return left < 0 ? 0 : left;
}

BlockChange *blockChangeSlot (int i) {
  if (i < 0 || i >= MAX_BLOCK_CHANGES) return NULL;
  if (!ensurePage(i >> BLOCK_PAGE_SHIFT, false)) {
    block_changes_lost = 1;
    return NULL;
  }
  return &BC(i);
}

// Lowers block_changes_count past trailing gaps. While playing, one empty
// page is kept beyond the used ones, so building back and forth across a
// page boundary doesn't allocate and free a page every time.
static void trimBlockChanges (int spare) {
  while (block_changes_count > 0 && BC(block_changes_count - 1).block == B_NONE) block_changes_count --;
  if (first_gap_hint > block_changes_count) first_gap_hint = block_changes_count;
  freePagesFrom(blockPagesUsed() + spare);
}

int finishLoadingBlockChanges (void) {

  // The last entry in use. Unallocated pages hold only gaps.
  block_changes_count = 0;
  for (int i = 0; i < MAX_BLOCK_CHANGES; i ++) {
    if (!block_pages[i >> BLOCK_PAGE_SHIFT]) { i |= BLOCK_PAGE_MASK; continue; }
    block_t block = BC(i).block;
    if (block == B_NONE) continue;
    i += blockRecordLength(block) - 1;
    if (i >= block_changes_count) block_changes_count = i + 1;
  }
  if (block_changes_count > MAX_BLOCK_CHANGES) block_changes_count = MAX_BLOCK_CHANGES;
  // Every page below that has to exist (a page of gaps between two used
  // ones may never have been allocated)
  for (int p = 0; p < blockPagesUsed(); p ++) {
    if (!ensurePage(p, false)) {
      // Out of memory: keep what fits. block_changes_lost keeps the files.
      block_changes_lost = 1;
      block_changes_count = p << BLOCK_PAGE_SHIFT;
      break;
    }
  }
  first_gap_hint = 0;

  // Saves from before pages could have a chest whose items run into the
  // next page. Move those chests to a free spot within one page.
  int moved = 0;
  for (int i = 0; i < block_changes_count; i ++) {
    block_t block = BC(i).block;
    if (block == B_NONE) continue;
    int length = blockRecordLength(block);
    if (length > 1 && (i >> BLOCK_PAGE_SHIFT) != ((i + length - 1) >> BLOCK_PAGE_SHIFT)) {
      BlockChange record[15];
      int n = 0;
      for (int k = 0; k < length && i + k < block_changes_count; k ++) {
        record[n ++] = BC(i + k);
        BC(i + k).block = B_NONE;
      }
      int to = allocChestRecord();
      if (to < 0) {
        // No room: put it back (its items stay readable through the page
        // boundary only in the save files, so keep those untouched)
        for (int k = 0; k < n; k ++) BC(i + k) = record[k];
        block_changes_lost = 1;
      } else {
        for (int k = 0; k < 15; k ++) BC(to + k) = k < n ? record[k] : (BlockChange){ 0, 0, 0, 0 };
        moved = 1;
        printf("Moved the chest at %d %d %d (entry %d to %d)\n", record[0].x, record[0].y, record[0].z, i, to);
      }
      first_gap_hint = 0;
    }
    i += length - 1;
  }

  trimBlockChanges(0);

  // Gaps take memory too: if closing them up frees at least one page, do
  // it. Records keep their order; a chest that wouldn't fit in the rest of
  // a page starts the next one. The destination never passes the source:
  // a chest is moved to the next page only if it started in a later one.
  if (!block_changes_lost) {
    int d = 0;
    for (int s = 0; s < block_changes_count; ) {
      block_t block = BC(s).block;
      if (block == B_NONE) { s ++; continue; }
      int length = blockRecordLength(block);
      if ((d & BLOCK_PAGE_MASK) + length > BLOCK_PAGE_ENTRIES) d = (d | BLOCK_PAGE_MASK) + 1;
      d += length;
      s += length;
    }
    if (((d + BLOCK_PAGE_MASK) >> BLOCK_PAGE_SHIFT) < blockPagesUsed()) {
      int from = block_changes_count;
      d = 0;
      for (int s = 0; s < from; ) {
        block_t block = BC(s).block;
        if (block == B_NONE) { s ++; continue; }
        int length = blockRecordLength(block);
        if ((d & BLOCK_PAGE_MASK) + length > BLOCK_PAGE_ENTRIES) {
          for (; d & BLOCK_PAGE_MASK; d ++) BC(d) = (BlockChange){ 0, 0, 0, B_NONE };
        }
        for (int k = 0; k < length; k ++, d ++, s ++) if (d != s) BC(d) = BC(s);
      }
      for (int i = d; i < from; i ++) BC(i) = (BlockChange){ 0, 0, 0, B_NONE };
      printf("Packed %d block change entries into %d\n", from, d);
      moved = 1;
      trimBlockChanges(0);
    }
  }

  first_gap_hint = 0;
  for (int p = 0; p < blockPagesUsed(); p ++) rebuildSections(p);
  return moved;
}

void setBlockChanges (const BlockChange *entries, int n) {
  if (n > MAX_BLOCK_CHANGES) n = MAX_BLOCK_CHANGES;
  if (n < 0) n = 0;
  int pages = (n + BLOCK_PAGE_MASK) >> BLOCK_PAGE_SHIFT;
  freePagesFrom(pages);
  block_changes_count = 0;
  for (int p = 0; p < pages; p ++) {
    if (!ensurePage(p, false)) { n = p << BLOCK_PAGE_SHIFT; break; }
    int count = n - (p << BLOCK_PAGE_SHIFT);
    if (count > BLOCK_PAGE_ENTRIES) count = BLOCK_PAGE_ENTRIES;
    memcpy(block_pages[p], entries + (p << BLOCK_PAGE_SHIFT), count * sizeof(BlockChange));
    fillGaps(block_pages[p] + count, BLOCK_PAGE_ENTRIES - count);
  }
  block_changes_count = n;
  first_gap_hint = 0;
  trimBlockChanges(0);
  for (int p = 0; p < blockPagesUsed(); p ++) rebuildSections(p);
}

void copyBlockChanges (BlockChange *out) {
  for (int p = 0; p < blockPagesUsed(); p ++) {
    memcpy(out + (p << BLOCK_PAGE_SHIFT), block_pages[p], blockPageLength(p) * sizeof(BlockChange));
  }
}

int blockChangeIndexOf (const void *ptr) {
  const uint8_t *byte = ptr;
  for (int p = 0; p < BLOCK_PAGE_COUNT; p ++) {
    const uint8_t *page = (const uint8_t *)block_pages[p];
    if (!page || byte < page || byte >= page + PAGE_BYTES) continue;
    return (p << BLOCK_PAGE_SHIFT) + (int)((byte - page) / sizeof(BlockChange));
  }
  return -1;
}

// Raises block_changes_count to cover entries up to `last`
static void extendTo (int last) {
  if (last >= block_changes_count) block_changes_count = last + 1;
}

int allocBlockChange (void) {
  // The first gap below block_changes_count, if any. The hint is always a
  // record boundary (a gap, or block_changes_count).
  for (int i = first_gap_hint; i < block_changes_count; i ++) {
    block_t block = BC(i).block;
    if (block == B_NONE) { first_gap_hint = i; return i; }
    i += blockRecordLength(block) - 1;
  }
  first_gap_hint = block_changes_count;
  // Otherwise a new entry at the end
  int i = block_changes_count;
  if (i >= MAX_BLOCK_CHANGES || !ensurePage(i >> BLOCK_PAGE_SHIFT, true)) return -1;
  extendTo(i);
  return i;
}

int allocChestRecord (void) {
  int run = 0;
  for (int i = first_gap_hint; i < MAX_BLOCK_CHANGES; i ++) {
    if ((i & BLOCK_PAGE_MASK) == 0) run = 0;
    if (i >= block_changes_count) {
      // Only gaps from here on: start where the current run of gaps does,
      // or at the next page if the record wouldn't fit in this one
      int start = i - run;
      if ((start >> BLOCK_PAGE_SHIFT) != ((start + 14) >> BLOCK_PAGE_SHIFT)) {
        start = (start | BLOCK_PAGE_MASK) + 1;
      }
      if (start + 15 > MAX_BLOCK_CHANGES) return -1;
      // Pages can't be skipped: every page below the count must exist
      for (int p = blockPagesUsed(); p <= (start + 14) >> BLOCK_PAGE_SHIFT; p ++) {
        if (!ensurePage(p, true)) return -1;
      }
      extendTo(start + 14);
      return start;
    }
    block_t block = BC(i).block;
    if (block == B_NONE) {
      if (++ run == 15) return i - 14;
      continue;
    }
    run = 0;
    i += blockRecordLength(block) - 1;
  }
  return -1;
}

void releasedBlockChanges (int from, int to) {
  if (from < first_gap_hint) first_gap_hint = from;
  if (to >= block_changes_count - 1) trimBlockChanges(1);
  for (int p = from >> BLOCK_PAGE_SHIFT; p <= (to >> BLOCK_PAGE_SHIFT) && p < blockPagesUsed(); p ++) {
    rebuildSections(p);
  }
}

void noteBlockChange (int i) {
  block_page_sections[i >> BLOCK_PAGE_SHIFT] |= blockSectionBit(BC(i).x, BC(i).y, BC(i).z);
  addToBloom(i >> BLOCK_PAGE_SHIFT, &BC(i));
}
