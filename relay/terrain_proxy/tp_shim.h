/*
 * Force-included (cc -include) into every bareiron source file when they
 * are built into libbareiron_terrain.so for the VM terrain proxy.
 * Socket I/O is redirected to tplib.c: output goes into a memory buffer,
 * so the board's own packet writers (sc_chunkDataAndUpdateLight) produce
 * exactly the bytes the board would send, which the proxy then injects.
 */
#ifndef BAREIRON_TP_SHIM_H
#define BAREIRON_TP_SHIM_H
#include <stddef.h>
#include <sys/types.h>
#include <sys/socket.h>
ssize_t tp_capture_send (int fd, const void *buf, size_t len, int flags);
ssize_t tp_capture_recv (int fd, void *buf, size_t len, int flags);
#define send tp_capture_send
#define recv tp_capture_recv
/* packets.c only (build.sh): its section builds go through tplib.c's
 * per-chunk section cache */
#ifdef TP_IN_PACKETS_C
#include <stdint.h>
uint8_t tp_buildChunkSection (int cx, int cy, int cz);
uint8_t tp_buildDimensionSection (int cx, int cy, int cz);
#define buildChunkSection tp_buildChunkSection
#define buildDimensionSection tp_buildDimensionSection
#endif
#endif
