/*
 * Integer gradient noise (see include/noise.h).
 *
 * Classic Perlin noise with hashed lattice gradients instead of a
 * permutation table (no RAM, no seed-dependent tables), quintic fade
 * curves at 12-bit precision and all arithmetic in 32-bit integers.
 * Products are kept below 2^31, and anything that could wrap is done in
 * uint32_t, so the result is the same on every compiler and CPU.
 */
#include <stdint.h>

#include "noise.h"

// Chunk generation runs from IRAM, not through the flash cache. noise.c and
// worldgen.c are ~96% of a chunk's CPU time (PC profile), and from flash
// their speed depended on where the linker happened to put them: the same
// code ran 2.1-2.4x slower on the board after an unrelated 1-2.5 KB shift
// (release-28c-padtest). Code only; their constant tables stay in flash.
#ifdef ESP_PLATFORM
  #include "esp_attr.h"
  #define WG_HOT IRAM_ATTR
  #define WG_DRAM DRAM_ATTR // the gradient tables (72 B) too
#else
  #define WG_HOT
  #define WG_DRAM
#endif


WG_HOT uint32_t hash3i (int32_t x, int32_t y, int32_t z, uint32_t seed) {
  uint32_t h = (uint32_t)x * 0x9E3779B1u + (uint32_t)y * 0xC2B2AE3Du + (uint32_t)z * 0x85EBCA77u + seed;
  h ^= h >> 15;
  h *= 0x2C1B3C6Du;
  h ^= h >> 12;
  h *= 0x297A2D39u;
  h ^= h >> 15;
  return h;
}

WG_HOT static inline uint32_t mixCorner (uint32_t h) {
  h ^= h >> 15;
  h *= 0x2C1B3C6Du;
  h ^= h >> 12;
  h *= 0x297A2D39u;
  h ^= h >> 15;
  return h;
}

// 6t^5 - 15t^4 + 10t^3 for t in Q16, as Q12
WG_HOT static inline int32_t fade (int32_t t) {
  t >>= 4;
  int32_t t2 = (t * t) >> 12;
  int32_t t3 = (t2 * t) >> 12;
  return (t3 * (6 * t2 - 15 * t + 10 * 4096)) >> 12;
}

// a + (b - a) * f, f in Q12; |b - a| < 2^19
WG_HOT static inline int32_t lerp12 (int32_t a, int32_t b, int32_t f) {
  return a + (((b - a) * f) >> 12);
}

// Gradients: 4 diagonals and 4 axes (the axes 1.5 long, for an even look)
static const int8_t WG_DRAM grad2_x[8] = { 2, -2, 2, -2, 3, -3, 0, 0 };
static const int8_t WG_DRAM grad2_z[8] = { 2, 2, -2, -2, 0, 0, 3, -3 };

WG_HOT static inline int32_t grad2 (uint32_t h, int32_t dx, int32_t dz) {
  h >>= 29;
  return (grad2_x[h] * dx + grad2_z[h] * dz) >> 1;
}

// Ken Perlin's 12 cube edges (4 of them twice)
static const int8_t WG_DRAM grad3_x[16] = { 1, -1, 1, -1, 1, -1, 1, -1, 0, 0, 0, 0, 1, -1, 0, 0 };
static const int8_t WG_DRAM grad3_y[16] = { 1, 1, -1, -1, 0, 0, 0, 0, 1, -1, 1, -1, 1, 1, -1, 1 };
static const int8_t WG_DRAM grad3_z[16] = { 0, 0, 0, 0, 1, 1, -1, -1, 1, 1, -1, -1, 0, 0, 1, -1 };

WG_HOT static inline int32_t grad3 (uint32_t h, int32_t dx, int32_t dy, int32_t dz) {
  h >>= 28;
  return grad3_x[h] * dx + grad3_y[h] * dy + grad3_z[h] * dz;
}

WG_HOT int32_t perlin2 (int32_t X, int32_t Z, uint32_t seed) {
  int32_t ix = X >> 16, iz = Z >> 16;
  int32_t fx = X & 0xFFFF, fz = Z & 0xFFFF;
  uint32_t hx0 = (uint32_t)ix * 0x9E3779B1u, hx1 = hx0 + 0x9E3779B1u;
  uint32_t hz0 = (uint32_t)iz * 0x85EBCA77u + seed, hz1 = hz0 + 0x85EBCA77u;
  int32_t u = fade(fx), v = fade(fz);
  int32_t a = grad2(mixCorner(hx0 + hz0), fx, fz);
  int32_t b = grad2(mixCorner(hx1 + hz0), fx - Q16, fz);
  int32_t c = grad2(mixCorner(hx0 + hz1), fx, fz - Q16);
  int32_t d = grad2(mixCorner(hx1 + hz1), fx - Q16, fz - Q16);
  return lerp12(lerp12(a, b, u), lerp12(c, d, u), v);
}

WG_HOT int32_t perlin3 (int32_t X, int32_t Y, int32_t Z, uint32_t seed) {
  int32_t ix = X >> 16, iy = Y >> 16, iz = Z >> 16;
  int32_t fx = X & 0xFFFF, fy = Y & 0xFFFF, fz = Z & 0xFFFF;
  uint32_t hx0 = (uint32_t)ix * 0x9E3779B1u, hx1 = hx0 + 0x9E3779B1u;
  uint32_t hy0 = (uint32_t)iy * 0xC2B2AE3Du + seed, hy1 = hy0 + 0xC2B2AE3Du;
  uint32_t hz0 = (uint32_t)iz * 0x85EBCA77u, hz1 = hz0 + 0x85EBCA77u;
  int32_t u = fade(fx), v = fade(fy), w = fade(fz);
  int32_t gx = fx - Q16, gy = fy - Q16, gz = fz - Q16;
  int32_t a0 = lerp12(grad3(mixCorner(hx0 + hy0 + hz0), fx, fy, fz), grad3(mixCorner(hx1 + hy0 + hz0), gx, fy, fz), u);
  int32_t a1 = lerp12(grad3(mixCorner(hx0 + hy1 + hz0), fx, gy, fz), grad3(mixCorner(hx1 + hy1 + hz0), gx, gy, fz), u);
  int32_t b0 = lerp12(grad3(mixCorner(hx0 + hy0 + hz1), fx, fy, gz), grad3(mixCorner(hx1 + hy0 + hz1), gx, fy, gz), u);
  int32_t b1 = lerp12(grad3(mixCorner(hx0 + hy1 + hz1), fx, gy, gz), grad3(mixCorner(hx1 + hy1 + hz1), gx, gy, gz), u);
  return lerp12(lerp12(a0, a1, v), lerp12(b0, b1, v), w);
}

WG_HOT int32_t fbm2 (const NoiseOctave *oct, int n, int32_t x, int32_t z, uint32_t seed) {
  int32_t sum = 0;
  for (int i = 0; i < n; i ++) {
    // Rotated, scaled lattice coordinates (wrapping is fine: it only makes
    // the noise repeat millions of blocks away)
    int32_t X = (int32_t)((uint32_t)x * (uint32_t)(int32_t)oct[i].fa - (uint32_t)z * (uint32_t)(int32_t)oct[i].fb);
    int32_t Z = (int32_t)((uint32_t)x * (uint32_t)(int32_t)oct[i].fb + (uint32_t)z * (uint32_t)(int32_t)oct[i].fa);
    // A seed-dependent offset, so that the origin (where every octave would
    // be at a lattice point, and zero) looks like anywhere else
    uint32_t s = seed + oct[i].salt * 0x632BE5ABu;
    int32_t v = perlin2(X + (int32_t)(s & 0xFFFFFF), Z + (int32_t)((s >> 8) & 0xFFFFFF), s);
    sum += (v * (int32_t)oct[i].amp) >> 12;
  }
  return sum;
}

WG_HOT int32_t noise3 (const NoiseOctave *oct, int32_t fy, int32_t x, int32_t y, int32_t z, uint32_t seed) {
  int32_t X = (int32_t)((uint32_t)x * (uint32_t)(int32_t)oct->fa - (uint32_t)z * (uint32_t)(int32_t)oct->fb);
  int32_t Z = (int32_t)((uint32_t)x * (uint32_t)(int32_t)oct->fb + (uint32_t)z * (uint32_t)(int32_t)oct->fa);
  int32_t Y = (int32_t)((uint32_t)y * (uint32_t)fy);
  uint32_t s = seed + oct->salt * 0x632BE5ABu;
  int32_t v = perlin3(X + (int32_t)(s & 0xFFFFFF), Y + (int32_t)((s >> 4) & 0xFFFFFF), Z + (int32_t)((s >> 8) & 0xFFFFFF), s);
  return (v * (int32_t)oct->amp) >> 12;
}
