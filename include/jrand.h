#ifndef H_JRAND
#define H_JRAND

/*
 * java.util.Random / Minecraft's LegacyRandomSource and WorldgenRandom,
 * bit for bit, for structure generation that follows vanilla's algorithms
 * (structure placement, fortress pieces, jigsaw assembly, processors).
 */

#include <stdint.h>

typedef struct { uint64_t s; } JRand;

#define JRAND_MULT 0x5DEECE66DULL
#define JRAND_MASK ((1ULL << 48) - 1)

static inline void jrSetSeed (JRand *r, int64_t seed) {
  r->s = ((uint64_t)seed ^ JRAND_MULT) & JRAND_MASK;
}

static inline int32_t jrNext (JRand *r, int bits) {
  r->s = (r->s * JRAND_MULT + 0xBULL) & JRAND_MASK;
  return (int32_t)(int64_t)(r->s >> (48 - bits));
}

static inline int32_t jrNextIntAny (JRand *r) { return jrNext(r, 32); }

// nextInt(bound), bound > 0
static inline int32_t jrNextInt (JRand *r, int32_t bound) {
  if ((bound & -bound) == bound) return (int32_t)(((int64_t)bound * (int64_t)jrNext(r, 31)) >> 31);
  int32_t bits, val;
  do {
    bits = jrNext(r, 31);
    val = bits % bound;
  } while ((int32_t)((uint32_t)bits - (uint32_t)val + (uint32_t)(bound - 1)) < 0);  // Java int overflow, no C UB
  return val;
}

static inline int64_t jrNextLong (JRand *r) {
  int64_t hi = (int64_t)jrNext(r, 32);
  int64_t lo = (int64_t)jrNext(r, 32);
  return (int64_t)(((uint64_t)hi << 32) + (uint64_t)lo);  // wraps like Java (no signed overflow)
}

static inline int jrNextBool (JRand *r) { return jrNext(r, 1) != 0; }

// nextFloat as 24-bit fixed point: value = jrNextFloat24() / 2^24
static inline uint32_t jrNextFloat24 (JRand *r) { return (uint32_t)jrNext(r, 24); }
static inline float jrNextFloat (JRand *r) { return (float)jrNext(r, 24) * (1.0f / 16777216.0f); }

// WorldgenRandom.setLargeFeatureSeed
static inline void jrLargeFeatureSeed (JRand *r, int64_t seed, int32_t cx, int32_t cz) {
  jrSetSeed(r, seed);
  int64_t a = jrNextLong(r), b = jrNextLong(r);
  int64_t l = (int64_t)((uint64_t)(int64_t)cx * (uint64_t)a) ^ (int64_t)((uint64_t)(int64_t)cz * (uint64_t)b) ^ seed;
  jrSetSeed(r, l);
}

// WorldgenRandom.setLargeFeatureWithSalt
static inline void jrLargeFeatureWithSalt (JRand *r, int64_t seed, int32_t rx, int32_t rz, int32_t salt) {
  int64_t l = (int64_t)((uint64_t)(int64_t)rx * 341873128712ULL + (uint64_t)(int64_t)rz * 132897987541ULL + (uint64_t)seed + (uint64_t)(int64_t)salt);
  jrSetSeed(r, l);
}

// Mth.getSeed(x, y, z), the seed of RandomSource.create(...) that vanilla's
// rule processors use per block
static inline int64_t jrPosSeed (int32_t x, int32_t y, int32_t z) {
  int64_t l = (int64_t)(int32_t)((uint32_t)x * 3129871u) ^ (int64_t)((uint64_t)(int64_t)z * 116129781ULL) ^ (int64_t)y;
  l = (int64_t)((uint64_t)l * (uint64_t)l * 42317861ULL + (uint64_t)l * 11ULL);
  return l >> 16;
}

#endif
