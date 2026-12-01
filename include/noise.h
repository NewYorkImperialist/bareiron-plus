#ifndef H_NOISE
#define H_NOISE

#include <stdint.h>

/*
 * Integer gradient noise for the Overworld generator (src/noise.c).
 *
 * Everything is 32-bit integer math (no floats, no libm), so the ESP32 and
 * the VM terrain proxy get bit-identical results. Values are fixed point
 * with 16 fraction bits ("Q16": 65536 is 1.0).
 */

#define Q16 65536

// One octave of a noise field: a lattice frequency (in Q16 lattice units per
// block) rotated by some angle, as the two components fa = f cos a and
// fb = f sin a, plus an amplitude in Q12 (4096 is 1.0) and a seed salt
typedef struct {
  int16_t fa, fb;
  uint16_t amp;
  uint16_t salt;
} NoiseOctave;

// A 32-bit hash of three integers and a seed
uint32_t hash3i (int32_t x, int32_t y, int32_t z, uint32_t seed);

// Perlin noise at lattice coordinates X, Z (Q16), about -1 to 1 (Q16)
int32_t perlin2 (int32_t X, int32_t Z, uint32_t seed);
// Perlin noise at lattice coordinates X, Y, Z (Q16), about -1 to 1 (Q16)
int32_t perlin3 (int32_t X, int32_t Y, int32_t Z, uint32_t seed);

// Sum of n octaves of 2D noise at block x, z (Q16)
int32_t fbm2 (const NoiseOctave *oct, int n, int32_t x, int32_t z, uint32_t seed);
// One octave of 3D noise at block x, y, z; fy is the vertical frequency (Q16 per block)
int32_t noise3 (const NoiseOctave *oct, int32_t fy, int32_t x, int32_t y, int32_t z, uint32_t seed);

#endif
