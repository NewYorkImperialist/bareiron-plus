#ifndef SERIALIZE_H
#define SERIALIZE_H

#include "globals.h"

#ifdef SYNC_WORLD_TO_DISK
  int initSerializer ();
  void writeBlockChangesToDisk (int from, int to);
  void writeChestChangesToDisk (uint8_t *storage_ptr, uint8_t slot);
  void writePlayerDataToDisk ();
  void writeDataToDiskOnInterval ();
  // Dimension switches (see dimension.c)
  void saveDimensionBlocks ();
  void loadDimensionBlocks ();
  void syncJournal ();
  void writeDimensionState (uint8_t current, uint8_t pending);
#else
  // Define no-op placeholders for when disk syncing isn't enabled
  #define writeBlockChangesToDisk(a, b)
  #define writeChestChangesToDisk(a, b)
  #define writePlayerDataToDisk()
  #define writeDataToDiskOnInterval()
  #define initSerializer() 0
  // Without disk syncing, a dimension's block changes are lost when the
  // group leaves it
  #define saveDimensionBlocks()
  #define loadDimensionBlocks()
  #define syncJournal()
  #define writeDimensionState(a, b)
#endif

#endif
