#ifndef SERIALIZE_H
#define SERIALIZE_H

#include "globals.h"

#ifdef SYNC_WORLD_TO_DISK
  #include <stdio.h>
  // fopen with a small stdio buffer (see serialize.c), for every save file
  FILE *openSaveFile (const char *path, const char *mode);
  int mountStorage ();
  int initSerializer ();
  // The seed /newworld saved, or fallback when the world has none
  uint32_t readWorldSeed (uint32_t fallback);
  // /newworld: keep this world as the backup, save the new seed. 0 = done.
  int startNewWorld (uint32_t seed);
  // /restoreworld: swap this world and the backup. 1 = no backup.
  int restorePreviousWorld ();
  void writeBlockChangesToDisk (int from, int to);
  void writeChestChangesToDisk (uint8_t *storage_ptr, uint8_t slot);
  void writePlayerDataToDisk ();
  void writeDataToDiskOnInterval ();
  // What the last writeDataToDiskOnInterval wrote ("save" if nothing),
  // e.g. "save:players world16.bin 2/3", for the slow-tick profiler
  const char *saveStepLabel (void);
  // Player data (and advancements) go to flash within a couple of seconds
  // instead of up to DISK_SYNC_INTERVAL later
  void requestPlayerDataSave ();
  // Loading and unloading current_dimension (see dimension.c)
  void saveDimensionBlocks ();
  void loadDimensionBlocks ();
  void syncJournal ();
  // Writes dim.bin: arrival points and every player's dimension. During a
  // trip, `traveling` is the player_data slot whose new dimension and
  // position win if power is lost before the player data is saved; else -1.
  void saveDimensionState (int traveling);
#else
  // Define no-op placeholders for when disk syncing isn't enabled
  #define writeBlockChangesToDisk(a, b)
  #define writeChestChangesToDisk(a, b)
  #define writePlayerDataToDisk()
  #define writeDataToDiskOnInterval()
  #define saveStepLabel() "save"
  #define requestPlayerDataSave()
  #define initSerializer() 0
  #define mountStorage() 0
  #define readWorldSeed(fallback) (fallback)
  #define startNewWorld(seed) 1
  #define restorePreviousWorld() 1
  // Without disk syncing, a dimension's block changes are lost when it's
  // unloaded
  #define saveDimensionBlocks()
  #define loadDimensionBlocks()
  #define syncJournal()
  #define saveDimensionState(a)
#endif

#endif
