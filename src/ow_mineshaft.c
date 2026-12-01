/*
 * Mineshafts, ported from the Minecraft 1.21.8 server bytecode (MineshaftStructure,
 * MineshaftPieces and its MineShaftRoom / MineShaftCorridor / MineShaftCrossing /
 * MineShaftStairs, StructurePiecesBuilder.moveBelowSeaLevel). See ow_mineshaft.h.
 */

#include <stdint.h>
#include <string.h>

#include "jrand.h"
#include "ow_mineshaft.h"

#define DN 0
#define DE 1
#define DS 2
#define DW 3

#define T(p) ((p)->tf & 3)
#define D(p) (((p)->tf >> 2) & 3)
#define F_RAILS 0x10
#define F_SPIDER 0x20
#define F_ROOMCHILD 0x40

typedef struct { int x0, y0, z0, x1, y1, z1; } Box;

static inline void pbox (const OMPiece *p, Box *b) {
  b->x0 = p->x0; b->y0 = p->y0; b->z0 = p->z0; b->x1 = p->x1; b->y1 = p->y1; b->z1 = p->z1;
}
static inline int overlap (const Box *a, const Box *b) {
  return a->x1 >= b->x0 && a->x0 <= b->x1 && a->z1 >= b->z0 && a->z0 <= b->z1 && a->y1 >= b->y0 && a->y0 <= b->y1;
}

// java.util.Random.nextDouble
static inline double jrNextDouble (JRand *r) {
  int64_t a = jrNext(r, 26), b = jrNext(r, 27);
  return (double)((a << 27) + b) * (1.0 / 9007199254740992.0);
}

int omIsStart (int64_t seed, int cx, int cz) {
  JRand r;
  jrLargeFeatureSeed(&r, seed, cx, cz);
  return jrNextDouble(&r) < OM_FREQUENCY;
}

/* ----------------------------------------------------------------- assembly */

// StructurePieceAccessor.findCollisionPiece
static int collides (const OMineshaft *m, const Box *b) {
  for (int i = 0; i < m->n; i ++) {
    Box q; pbox(&m->p[i], &q);
    if (overlap(&q, b)) return 1;
  }
  return 0;
}

static int addPiece (OMineshaft *m, const Box *b, int type, int dir, int depth, int flags) {
  if (m->n >= OM_MAX_PIECES) { m->truncated = 1; return -1; }
  OMPiece *p = &m->p[m->n];
  p->x0 = (int8_t)b->x0; p->y0 = (int8_t)b->y0; p->z0 = (int8_t)b->z0;
  p->x1 = (int8_t)b->x1; p->y1 = (int8_t)b->y1; p->z1 = (int8_t)b->z1;
  p->tf = (uint8_t)(type | dir << 2 | flags);
  p->depth = (uint8_t)depth;
  return m->n ++;
}

static void setBox (Box *b, int x0, int y0, int z0, int x1, int y1, int z1, int x, int y, int z) {
  b->x0 = x0 + x; b->y0 = y0 + y; b->z0 = z0 + z; b->x1 = x1 + x; b->y1 = y1 + y; b->z1 = z1 + z;
}

// MineshaftPieces.createRandomShaftPiece: the new piece's index, or -1
static int createRandom (OMineshaft *m, JRand *r, int x, int y, int z, int dir, int depth, int flags) {
  int i = jrNextInt(r, 100);
  Box b;
  if (i >= 80) {
    // MineShaftCrossing.findCrossing
    int h = jrNextInt(r, 4) == 0 ? 6 : 2;
    switch (dir) {
      case DS: setBox(&b, -1, 0, 0, 3, h, 4, x, y, z); break;
      case DW: setBox(&b, -4, 0, -1, 0, h, 3, x, y, z); break;
      case DE: setBox(&b, 0, 0, -1, 4, h, 3, x, y, z); break;
      default: setBox(&b, -1, 0, -4, 3, h, 0, x, y, z); break;
    }
    if (collides(m, &b)) return -1;
    return addPiece(m, &b, OMT_CROSSING, dir, depth, flags);
  }
  if (i >= 70) {
    // MineShaftStairs.findStairs
    switch (dir) {
      case DS: setBox(&b, 0, -5, 0, 2, 2, 8, x, y, z); break;
      case DW: setBox(&b, -8, -5, 0, 0, 2, 2, x, y, z); break;
      case DE: setBox(&b, 0, -5, 0, 8, 2, 2, x, y, z); break;
      default: setBox(&b, 0, -5, -8, 2, 2, 0, x, y, z); break;
    }
    if (collides(m, &b)) return -1;
    return addPiece(m, &b, OMT_STAIRS, dir, depth, flags);
  }
  // MineShaftCorridor.findCorridorSize: 4, 3 or 2 sections, the longest that fits
  for (int s = jrNextInt(r, 3) + 2; s > 0; s --) {
    int len = s * 5;
    switch (dir) {
      case DS: setBox(&b, 0, 0, 0, 2, 2, len - 1, x, y, z); break;
      case DW: setBox(&b, -(len - 1), 0, 0, 0, 2, 2, x, y, z); break;
      case DE: setBox(&b, 0, 0, 0, len - 1, 2, 2, x, y, z); break;
      default: setBox(&b, 0, 0, -(len - 1), 2, 2, 0, x, y, z); break;
    }
    if (collides(m, &b)) continue;
    // The corridor's constructor: hasRails = nextInt(3) == 0, spiderCorridor =
    // !hasRails && nextInt(23) == 0
    int rails = jrNextInt(r, 3) == 0;
    int spider = !rails && jrNextInt(r, 23) == 0;
    return addPiece(m, &b, OMT_CORRIDOR, dir, depth, flags | (rails ? F_RAILS : 0) | (spider ? F_SPIDER : 0));
  }
  return -1;
}

/*
 * addChildren as resumable frames: each step does what vanilla does up to (and including the
 * argument evaluation of) its next generateAndAddPiece call and returns that request, or
 * returns 0 when the piece has no more children.
 */
typedef struct {
  int16_t piece;
  uint8_t pc;      // where the piece's addChildren is
  uint8_t j;       // a random value drawn before the calls
  int16_t k;       // loop variable
} Frame;
typedef struct { int x, y, z, dir, depth, flags; } Req;

#define REQ(X, Y, Z, DIR, DEPTH) do { q->x = (X); q->y = (Y); q->z = (Z); q->dir = (DIR); q->depth = (DEPTH); q->flags = 0; return 1; } while (0)

static int stepRoom (const OMineshaft *m, Frame *f, JRand *r, Req *q) {
  const OMPiece *p = &m->p[f->piece];
  int d = p->depth;
  int xs = p->x1 - p->x0 + 1, zs = p->z1 - p->z0 + 1;
  int jy = (p->y1 - p->y0 + 1) - 3 - 1;
  if (jy <= 0) jy = 1;
  // pc 0..3: the four walls (north, south, west, east); k: the loop variable, kept between
  // calls (vanilla: for (k = 0; k < span; k += 4) { k += nextInt(span); ... })
  for (;;) {
    int span = f->pc < 2 ? xs : zs;
    if (f->pc >= 4) return 0;
    if (f->k >= span) { f->pc ++; f->k = 0; continue; }
    int k = f->k + jrNextInt(r, span);
    if (k + 3 > span) { f->pc ++; f->k = 0; continue; }
    f->k = (int16_t)(k + 4);
    int y = p->y0 + jrNextInt(r, jy) + 1;
    q->flags = F_ROOMCHILD;
    switch (f->pc) {
      case 0: q->x = p->x0 + k; q->y = y; q->z = p->z0 - 1; q->dir = DN; break;
      case 1: q->x = p->x0 + k; q->y = y; q->z = p->z1 + 1; q->dir = DS; break;
      case 2: q->x = p->x0 - 1; q->y = y; q->z = p->z0 + k; q->dir = DW; break;
      default: q->x = p->x1 + 1; q->y = y; q->z = p->z0 + k; q->dir = DE; break;
    }
    q->depth = d;
    return 1;
  }
}

static int stepCorridor (const OMineshaft *m, Frame *f, JRand *r, Req *q) {
  const OMPiece *p = &m->p[f->piece];
  int i = p->depth, dir = D(p);
  if (f->pc == 0) {
    f->pc = 1;
    int j = jrNextInt(r, 4);
    int y = p->y0 - 1 + jrNextInt(r, 3);
    switch (dir) {
      case DN:
        if (j <= 1) REQ(p->x0, y, p->z0 - 1, DN, i);
        if (j == 2) REQ(p->x0 - 1, y, p->z0, DW, i);
        REQ(p->x1 + 1, y, p->z0, DE, i);
      case DS:
        if (j <= 1) REQ(p->x0, y, p->z1 + 1, DS, i);
        if (j == 2) REQ(p->x0 - 1, y, p->z1 - 3, DW, i);
        REQ(p->x1 + 1, y, p->z1 - 3, DE, i);
      case DW:
        if (j <= 1) REQ(p->x0 - 1, y, p->z0, DW, i);
        if (j == 2) REQ(p->x0, y, p->z0 - 1, DN, i);
        REQ(p->x0, y, p->z1 + 1, DS, i);
      default:
        if (j <= 1) REQ(p->x1 + 1, y, p->z0, DE, i);
        if (j == 2) REQ(p->x1 - 3, y, p->z0 - 1, DN, i);
        REQ(p->x1 - 3, y, p->z1 + 1, DS, i);
    }
  }
  if (f->pc == 1) {
    if (i >= 8) return 0;
    f->pc = 2;
    f->k = (int16_t)((dir == DN || dir == DS ? p->z0 : p->x0) + 3);
  }
  // Side openings every 5 blocks: nextInt(5) == 0 one way, == 1 the other
  for (;;) {
    int k = f->k;
    if (dir == DN || dir == DS) {
      if (k + 3 > p->z1) return 0;
      f->k = (int16_t)(k + 5);
      int l = jrNextInt(r, 5);
      if (l == 0) REQ(p->x0 - 1, p->y0, k, DW, i + 1);
      if (l == 1) REQ(p->x1 + 1, p->y0, k, DE, i + 1);
    } else {
      if (k + 3 > p->x1) return 0;
      f->k = (int16_t)(k + 5);
      int l = jrNextInt(r, 5);
      if (l == 0) REQ(k, p->y0, p->z0 - 1, DN, i + 1);
      if (l == 1) REQ(k, p->y0, p->z1 + 1, DS, i + 1);
    }
  }
}

static int stepCrossing (const OMineshaft *m, Frame *f, JRand *r, Req *q) {
  const OMPiece *p = &m->p[f->piece];
  int i = p->depth, dir = D(p);
  // The three exits other than the way in, in vanilla's order per direction
  while (f->pc < 3) {
    int s = f->pc ++;
    switch (dir) {
      case DN:
        if (s == 0) REQ(p->x0 + 1, p->y0, p->z0 - 1, DN, i);
        if (s == 1) REQ(p->x0 - 1, p->y0, p->z0 + 1, DW, i);
        REQ(p->x1 + 1, p->y0, p->z0 + 1, DE, i);
      case DS:
        if (s == 0) REQ(p->x0 + 1, p->y0, p->z1 + 1, DS, i);
        if (s == 1) REQ(p->x0 - 1, p->y0, p->z0 + 1, DW, i);
        REQ(p->x1 + 1, p->y0, p->z0 + 1, DE, i);
      case DW:
        if (s == 0) REQ(p->x0 + 1, p->y0, p->z0 - 1, DN, i);
        if (s == 1) REQ(p->x0 + 1, p->y0, p->z1 + 1, DS, i);
        REQ(p->x0 - 1, p->y0, p->z0 + 1, DW, i);
      default:
        if (s == 0) REQ(p->x0 + 1, p->y0, p->z0 - 1, DN, i);
        if (s == 1) REQ(p->x0 + 1, p->y0, p->z1 + 1, DS, i);
        REQ(p->x1 + 1, p->y0, p->z0 + 1, DE, i);
    }
  }
  // Two floors: each upper exit with nextBoolean
  if (p->y1 - p->y0 + 1 <= 3) return 0;
  while (f->pc < 7) {
    int s = f->pc ++;
    if (!jrNextBool(r)) continue;
    int y = p->y0 + 3 + 1;
    if (s == 3) REQ(p->x0 + 1, y, p->z0 - 1, DN, i);
    if (s == 4) REQ(p->x0 - 1, y, p->z0 + 1, DW, i);
    if (s == 5) REQ(p->x1 + 1, y, p->z0 + 1, DE, i);
    REQ(p->x0 + 1, y, p->z1 + 1, DS, i);
  }
  return 0;
}

static int stepStairs (const OMineshaft *m, Frame *f, JRand *r, Req *q) {
  (void)r;
  const OMPiece *p = &m->p[f->piece];
  if (f->pc) return 0;
  f->pc = 1;
  int i = p->depth;
  switch (D(p)) {
    case DN: REQ(p->x0, p->y0, p->z0 - 1, DN, i);
    case DS: REQ(p->x0, p->y0, p->z1 + 1, DS, i);
    case DW: REQ(p->x0 - 1, p->y0, p->z0, DW, i);
    default: REQ(p->x1 + 1, p->y0, p->z0, DE, i);
  }
}

#define MAX_FRAMES 16

void omAssemble (int64_t seed, int cx, int cz, OMineshaft *m) {
  memset(m, 0, sizeof(*m) - sizeof(m->p));
  m->ox = cx * 16; m->oz = cz * 16;
  JRand r;
  jrLargeFeatureSeed(&r, seed, cx, cz);
  (void)jrNextDouble(&r);   // findGenerationPoint's nextDouble (the frequency check's draw)
  // MineShaftRoom(0, random, chunk min + 2, chunk min + 2)
  {
    Box b;
    int x = 2, z = 2;
    int a = jrNextInt(&r, 6), c = jrNextInt(&r, 6), e = jrNextInt(&r, 6);
    b.x0 = x; b.y0 = 0; b.z0 = z; b.x1 = x + 7 + a; b.y1 = 4 + c; b.z1 = z + 7 + e;
    addPiece(m, &b, OMT_ROOM, 0, 0, 0);
  }
  int sx0 = m->p[0].x0, sz0 = m->p[0].z0;
  // Depth-first: generateAndAddPiece adds a piece and runs its addChildren at once
  Frame st[MAX_FRAMES];
  int sp = 0;
  st[0].piece = 0; st[0].pc = 0; st[0].j = 0; st[0].k = 0;
  sp = 1;
  while (sp > 0) {
    Frame *f = &st[sp - 1];
    Req q;
    int more;
    switch (T(&m->p[f->piece])) {
      case OMT_ROOM: more = stepRoom(m, f, &r, &q); break;
      case OMT_CORRIDOR: more = stepCorridor(m, f, &r, &q); break;
      case OMT_CROSSING: more = stepCrossing(m, f, &r, &q); break;
      default: more = stepStairs(m, f, &r, &q); break;
    }
    if (!more) { sp --; continue; }
    // generateAndAddPiece(start, pieces, random, x, y, z, dir, depth)
    if (q.depth > 8) continue;
    if (q.x - sx0 > 80 || sx0 - q.x > 80 || q.z - sz0 > 80 || sz0 - q.z > 80) continue;
    int c = createRandom(m, &r, q.x, q.y, q.z, q.dir, q.depth + 1, q.flags);
    if (c < 0) continue;
    if (sp >= MAX_FRAMES) { m->truncated = 1; continue; }   // cannot happen: depth <= 9
    st[sp].piece = (int16_t)c; st[sp].pc = 0; st[sp].j = 0; st[sp].k = 0;
    sp ++;
  }
  // moveBelowSeaLevel(63, -64, random, 10)
  int y0 = 1 << 20, y1 = -(1 << 20);
  for (int i = 0; i < m->n; i ++) {
    if (m->p[i].y0 < y0) y0 = m->p[i].y0;
    if (m->p[i].y1 > y1) y1 = m->p[i].y1;
  }
  int lim = 63 - 10;
  int j = (y1 - y0 + 1) + -64 + 1;
  if (j < lim) j += jrNextInt(&r, lim - j);
  m->dy = (int16_t)(j - (50 + y1));
}

void omStubPos (const OMineshaft *m, int *x, int *y, int *z) {
  *x = m->ox + 8; *y = 50 + m->dy; *z = m->oz;
}

void omPieceBox (const OMineshaft *m, int i, int32_t box[6]) {
  const OMPiece *p = &m->p[i];
  box[0] = m->ox + p->x0; box[1] = 50 + m->dy + p->y0; box[2] = m->oz + p->z0;
  box[3] = m->ox + p->x1; box[4] = 50 + m->dy + p->y1; box[5] = m->oz + p->z1;
}

void omBoundingBox (const OMineshaft *m, int32_t box[6]) {
  omPieceBox(m, 0, box);
  for (int i = 1; i < m->n; i ++) {
    int32_t b[6];
    omPieceBox(m, i, b);
    for (int k = 0; k < 3; k ++) {
      if (b[k] < box[k]) box[k] = b[k];
      if (b[k + 3] > box[k + 3]) box[k + 3] = b[k + 3];
    }
  }
}

/* ------------------------------------------------------------------- blocks */

enum {
  MS_AIR, MS_PLANKS, MS_FENCE, MS_FENCE_W, MS_FENCE_E, MS_FENCE_N, MS_FENCE_S, MS_LOG, MS_CHAIN,
  MS_COBWEB, MS_RAIL_NS, MS_RAIL_EW, MS_TORCH_S, MS_TORCH_N, MS_TORCH_E, MS_TORCH_W, MS_SPAWNER, MS_NSTATES
};
const char *const ow_mineshaft_state_names[MS_NSTATES] = {
  "minecraft:air",   // vanilla: cave_air (looks and behaves the same)
  "minecraft:oak_planks",
  "minecraft:oak_fence[east=false,north=false,south=false,waterlogged=false,west=false]",
  "minecraft:oak_fence[east=false,north=false,south=false,waterlogged=false,west=true]",
  "minecraft:oak_fence[east=true,north=false,south=false,waterlogged=false,west=false]",
  "minecraft:oak_fence[east=false,north=true,south=false,waterlogged=false,west=false]",
  "minecraft:oak_fence[east=false,north=false,south=true,waterlogged=false,west=false]",
  "minecraft:oak_log[axis=y]",
  "minecraft:chain[axis=y,waterlogged=false]",
  "minecraft:cobweb",
  "minecraft:rail[shape=north_south,waterlogged=false]",
  "minecraft:rail[shape=east_west,waterlogged=false]",
  "minecraft:wall_torch[facing=south]",
  "minecraft:wall_torch[facing=north]",
  "minecraft:wall_torch[facing=east]",
  "minecraft:wall_torch[facing=west]",
  "minecraft:spawner",
};
// Corridor states placed through StructurePiece.placeBlock: mirror + rotation of the piece's
// orientation (north, east, south, west)
static const uint8_t ms_orient[MS_NSTATES][4] = {
  { MS_AIR, MS_AIR, MS_AIR, MS_AIR }, { MS_PLANKS, MS_PLANKS, MS_PLANKS, MS_PLANKS },
  { MS_FENCE, MS_FENCE, MS_FENCE, MS_FENCE },
  { MS_FENCE_W, MS_FENCE_N, MS_FENCE_W, MS_FENCE_N }, { MS_FENCE_E, MS_FENCE_S, MS_FENCE_E, MS_FENCE_S },
  { MS_FENCE_N, MS_FENCE_E, MS_FENCE_S, MS_FENCE_W }, { MS_FENCE_S, MS_FENCE_W, MS_FENCE_N, MS_FENCE_E },
  { MS_LOG, MS_LOG, MS_LOG, MS_LOG }, { MS_CHAIN, MS_CHAIN, MS_CHAIN, MS_CHAIN },
  { MS_COBWEB, MS_COBWEB, MS_COBWEB, MS_COBWEB },
  { MS_RAIL_NS, MS_RAIL_EW, MS_RAIL_NS, MS_RAIL_EW }, { MS_RAIL_EW, MS_RAIL_NS, MS_RAIL_EW, MS_RAIL_NS },
  { MS_TORCH_S, MS_TORCH_W, MS_TORCH_N, MS_TORCH_E }, { MS_TORCH_N, MS_TORCH_E, MS_TORCH_S, MS_TORCH_W },
  { MS_TORCH_E, MS_TORCH_S, MS_TORCH_E, MS_TORCH_S }, { MS_TORCH_W, MS_TORCH_N, MS_TORCH_W, MS_TORCH_N },
  { MS_SPAWNER, MS_SPAWNER, MS_SPAWNER, MS_SPAWNER },
};

static inline uint32_t mix32 (uint32_t h) {
  h ^= h >> 16; h *= 0x7FEB352Du; h ^= h >> 15; h *= 0x846CA68Bu; h ^= h >> 16;
  return h;
}

// The state of one render: the piece, its frame, the chunk being generated, the clip
typedef struct {
  const OMineshaft *m;
  const OMPiece *p;
  int bx0, by0, bz0, bx1, by1, bz1;   // piece box (world)
  int wx, wz;                         // box extents in X, Z
  int orient;                         // 0..3, or -1: none (room, crossing)
  int cx0, cz0;                       // the chunk (vanilla's box for postProcess: whole height)
  Box clip;
  uint32_t salt;
  OMWorldFn world; OMHeightFn height; OMPutFn put; void *ctx;
  // blocks this piece placed that later checks of the same piece look at
  int plank_n;
  int16_t plank[48][3];
} R;

// A random float in [0, 1) per position and purpose: vanilla's nextFloat < chance
static inline int chance (const R *r, int x, int y, int z, uint32_t what, uint32_t c1000) {
  uint32_t h = mix32(r->salt ^ what * 0x9E3779B1u ^ mix32((uint32_t)x * 0x85EBCA77u ^ mix32((uint32_t)y * 0xC2B2AE3Du ^ (uint32_t)z)));
  return h % 1000u < c1000;
}

static inline void toW (const R *r, int x, int z, int *ox, int *oz) {
  switch (r->orient) {
    case 0: *ox = r->bx0 + x; *oz = r->bz0 + r->wz - 1 - z; break;
    case 2: *ox = r->bx0 + x; *oz = r->bz0 + z; break;
    case 3: *ox = r->bx0 + r->wx - 1 - z; *oz = r->bz0 + x; break;
    case 1: *ox = r->bx0 + z; *oz = r->bz0 + x; break;
    default: *ox = x; *oz = z; break;   // no orientation: local = world
  }
}
static inline int wY (const R *r, int y) { return r->orient < 0 ? y : r->by0 + y; }

static inline int inChunk (const R *r, int x, int z) {
  return x >= r->cx0 && x <= r->cx0 + 15 && z >= r->cz0 && z <= r->cz0 + 15;
}
static inline int world (const R *r, int x, int y, int z) {
  return r->world ? r->world(r->ctx, x, y, z) : OM_SOLID;
}
// The block at world (x, y, z) as this piece sees it: what it placed itself, else the world
static int seen (const R *r, int x, int y, int z) {
  for (int i = 0; i < r->plank_n; i ++)
    if (r->plank[i][0] == x && r->plank[i][1] == y && r->plank[i][2] == z) return OM_SOLID;
  return world(r, x, y, z);
}

// placeBlock with a local position and a local state
static void place (R *r, int s, int x, int y, int z) {
  int X, Z, Y = wY(r, y);
  toW(r, x, z, &X, &Z);
  if (!inChunk(r, X, Z)) return;
  if (X < r->clip.x0 || X > r->clip.x1 || Z < r->clip.z0 || Z > r->clip.z1 || Y < r->clip.y0 || Y > r->clip.y1) return;
  r->put(r->ctx, X, Y, Z, r->orient < 0 ? (uint8_t)s : ms_orient[s][r->orient]);
}
static void fillBox (R *r, int x0, int y0, int z0, int x1, int y1, int z1, int s) {
  for (int y = y0; y <= y1; y ++) for (int x = x0; x <= x1; x ++) for (int z = z0; z <= z1; z ++) place(r, s, x, y, z);
}

// StructurePiece.isInterior: (x, y + 1, z) in the chunk and below the OCEAN_FLOOR_WG height
static int interior (const R *r, int x, int y, int z) {
  int X, Z, Y = wY(r, y) + 1;
  toW(r, x, z, &X, &Z);
  if (!inChunk(r, X, Z)) return 0;
  return !r->height || Y < r->height(r->ctx, X, Z);
}

// MineShaftPiece.isInInvalidLocation: liquid on the faces around the piece box clipped to
// the chunk (sampled at the corners and face centres of that region, 14 points)
static int invalid (const R *r) {
  if (!r->world) return 0;
  int x0 = r->bx0 - 1 > r->cx0 ? r->bx0 - 1 : r->cx0, x1 = r->bx1 + 1 < r->cx0 + 15 ? r->bx1 + 1 : r->cx0 + 15;
  int z0 = r->bz0 - 1 > r->cz0 ? r->bz0 - 1 : r->cz0, z1 = r->bz1 + 1 < r->cz0 + 15 ? r->bz1 + 1 : r->cz0 + 15;
  int y0 = r->by0 - 1, y1 = r->by1 + 1;
  if (x0 > x1 || z0 > z1) return 0;
  int xm = (x0 + x1) / 2, ym = (y0 + y1) / 2, zm = (z0 + z1) / 2;
  const int pts[14][3] = {
    { x0, y0, z0 }, { x1, y0, z0 }, { x0, y0, z1 }, { x1, y0, z1 },
    { x0, y1, z0 }, { x1, y1, z0 }, { x0, y1, z1 }, { x1, y1, z1 },
    { xm, y0, zm }, { xm, y1, zm }, { x0, ym, zm }, { x1, ym, zm }, { xm, ym, z0 }, { xm, ym, z1 },
  };
  for (int i = 0; i < 14; i ++) if (r->world(r->ctx, pts[i][0], pts[i][1], pts[i][2]) == OM_LIQUID) return 1;
  return 0;
}

// setPlanksBlock: planks where the floor isn't sturdy (bridges over caves)
static void setPlanks (R *r, int x, int y, int z) {
  if (!interior(r, x, y, z)) return;
  int X, Z, Y = wY(r, y);
  toW(r, x, z, &X, &Z);
  if (world(r, X, Y, Z) == OM_SOLID) return;
  if (r->plank_n < 48) { r->plank[r->plank_n][0] = (int16_t)X; r->plank[r->plank_n][1] = (int16_t)Y; r->plank[r->plank_n][2] = (int16_t)Z; r->plank_n ++; }
  place(r, MS_PLANKS, x, y, z);
}

// fillPillarDownOrChainUp: a log column down to the first solid block (up to 20 below), or a
// fence and a chain up to the first solid block above (up to 50)
static void pillar (R *r, int x, int y, int z) {
  int X, Z, Y = wY(r, y);
  toW(r, x, z, &X, &Z);
  if (!inChunk(r, X, Z)) return;
  int down = 1, up = 1;
  for (int j = 1; down || up; j ++) {
    if (down) {
      int w = seen(r, X, Y - j, Z);
      if (w == OM_SOLID) {
        for (int yy = Y - j + 1; yy <= Y; yy ++) if (yy >= r->clip.y0 && yy <= r->clip.y1 && X >= r->clip.x0 && X <= r->clip.x1 && Z >= r->clip.z0 && Z <= r->clip.z1) r->put(r->ctx, X, yy, Z, MS_LOG);
        return;
      }
      down = j <= 20 && w == OM_AIR && Y - j > -64 + 1;
    }
    if (up) {
      int w = seen(r, X, Y + j, Z);
      if (w == OM_SOLID) {
        if (X >= r->clip.x0 && X <= r->clip.x1 && Z >= r->clip.z0 && Z <= r->clip.z1) {
          if (Y + 1 >= r->clip.y0 && Y + 1 <= r->clip.y1) r->put(r->ctx, X, Y + 1, Z, MS_FENCE);
          for (int yy = Y + 2; yy <= Y + j; yy ++) if (yy >= r->clip.y0 && yy <= r->clip.y1) r->put(r->ctx, X, yy, Z, MS_CHAIN);
        }
        return;
      }
      up = j <= 50 && w != OM_SOLID && Y + j < 320;
    }
  }
}

static void renderCorridor (R *r) {
  const OMPiece *p = r->p;
  int len = (D(p) == DN || D(p) == DS) ? p->z1 - p->z0 + 1 : p->x1 - p->x0 + 1;
  int sections = len / 5, m = sections * 5 - 1;
  r->salt ^= 0xC0221D0Fu;
  fillBox(r, 0, 0, 0, 2, 1, m, MS_AIR);
  // generateMaybeBox 0.8: the ceiling row, with holes left
  for (int x = 0; x <= 2; x ++) for (int z = 0; z <= m; z ++) if (chance(r, x, 2, z, 1, 800)) place(r, MS_AIR, x, 2, z);
  if (p->tf & F_SPIDER) {
    // generateMaybeBox 0.6 of cobwebs (edges) and air (inside), only where interior
    for (int y = 0; y <= 1; y ++) for (int x = 0; x <= 2; x ++) for (int z = 0; z <= m; z ++) {
      if (!chance(r, x, y, z, 2, 600) || !interior(r, x, y, z)) continue;
      int edge = y == 0 || y == 1 || x == 0 || x == 2 || z == 0 || z == m;
      place(r, edge ? MS_COBWEB : MS_AIR, x, y, z);
    }
  }
  int spider_done = 0;
  for (int n = 0; n < sections; n ++) {
    int o = 2 + n * 5;
    // placeSupport(0, 0, o, 2, 2): only under a solid roof
    int sup = 1;
    for (int x = 0; x <= 2; x ++) {
      int X, Z; toW(r, x, o, &X, &Z);
      if (seen(r, X, wY(r, 3), Z) == OM_AIR) sup = 0;   // vanilla: isAir() (liquid counts as not air)
    }
    if (sup) {
      fillBox(r, 0, 0, o, 0, 1, o, MS_FENCE_W);
      fillBox(r, 2, 0, o, 2, 1, o, MS_FENCE_E);
      if (chance(r, 0, 2, o, 3, 250)) { place(r, MS_PLANKS, 0, 2, o); place(r, MS_PLANKS, 2, 2, o); }
      else {
        fillBox(r, 0, 2, o, 2, 2, o, MS_PLANKS);
        if (chance(r, 1, 2, o - 1, 4, 50)) place(r, MS_TORCH_S, 1, 2, o - 1);
        if (chance(r, 1, 2, o + 1, 5, 50)) place(r, MS_TORCH_N, 1, 2, o + 1);
      }
    }
    // maybePlaceCobWeb: interior, the chance, and 2+ sturdy neighbours (approximated: the
    // block above is solid, since the walls always are)
    static const int8_t web[8][3] = { { 0, 2, -1 }, { 2, 2, -1 }, { 0, 2, 1 }, { 2, 2, 1 }, { 0, 2, -2 }, { 2, 2, -2 }, { 0, 2, 2 }, { 2, 2, 2 } };
    for (int k = 0; k < 8; k ++) {
      int x = web[k][0], y = web[k][1], z = o + web[k][2];
      if (!interior(r, x, y, z) || !chance(r, x, y, z, 6, k < 4 ? 100 : 50)) continue;
      int X, Z; toW(r, x, z, &X, &Z);
      if (seen(r, X, wY(r, y + 1), Z) != OM_SOLID) continue;
      place(r, MS_COBWEB, x, y, z);
    }
    // nextInt(100) == 0 twice: chest minecarts (entities): not placed
    if ((p->tf & F_SPIDER) && !spider_done) {
      int q = o - 1 + (int)(mix32(r->salt ^ (uint32_t)n * 0x51ED27u) % 3u);
      if (interior(r, 1, 0, q)) { spider_done = 1; place(r, MS_SPAWNER, 1, 0, q); }
    }
  }
  for (int x = 0; x <= 2; x ++) for (int z = 0; z <= m; z ++) setPlanks(r, x, -1, z);
  // placeDoubleLowerOrUpperSupport at (0, -1, 2) and (0, -1, m - 2): where the floor is planks
  for (int k = 0; k < (sections > 1 ? 2 : 1); k ++) {
    int z = k ? m - 2 : 2;
    for (int x = 0; x <= 2; x += 2) {
      int X, Z; toW(r, x, z, &X, &Z);
      int isPlank = 0;
      for (int i = 0; i < r->plank_n; i ++) if (r->plank[i][0] == X && r->plank[i][1] == wY(r, -1) && r->plank[i][2] == Z) isPlank = 1;
      if (isPlank) pillar(r, x, -1, z);
    }
  }
  if (p->tf & F_RAILS) {
    for (int z = 0; z <= m; z ++) {
      int X, Z; toW(r, 1, z, &X, &Z);
      if (seen(r, X, wY(r, -1), Z) != OM_SOLID) continue;
      int c = interior(r, 1, 0, z) ? 700 : 900;
      if (chance(r, 1, 0, z, 7, (uint32_t)c)) place(r, MS_RAIL_NS, 1, 0, z);
    }
  }
}

static void renderCrossing (R *r) {
  const Box b = { r->bx0, r->by0, r->bz0, r->bx1, r->by1, r->bz1 };
  if (b.y1 - b.y0 + 1 > 3) {
    fillBox(r, b.x0 + 1, b.y0, b.z0, b.x1 - 1, b.y0 + 2, b.z1, MS_AIR);
    fillBox(r, b.x0, b.y0, b.z0 + 1, b.x1, b.y0 + 2, b.z1 - 1, MS_AIR);
    fillBox(r, b.x0 + 1, b.y1 - 2, b.z0, b.x1 - 1, b.y1, b.z1, MS_AIR);
    fillBox(r, b.x0, b.y1 - 2, b.z0 + 1, b.x1, b.y1, b.z1 - 1, MS_AIR);
    fillBox(r, b.x0 + 1, b.y0 + 3, b.z0 + 1, b.x1 - 1, b.y0 + 3, b.z1 - 1, MS_AIR);
  } else {
    fillBox(r, b.x0 + 1, b.y0, b.z0, b.x1 - 1, b.y1, b.z1, MS_AIR);
    fillBox(r, b.x0, b.y0, b.z0 + 1, b.x1, b.y1, b.z1 - 1, MS_AIR);
  }
  // placeSupportPillar: a planks column where the block above the piece isn't air
  const int px[4] = { b.x0 + 1, b.x0 + 1, b.x1 - 1, b.x1 - 1 }, pz[4] = { b.z0 + 1, b.z1 - 1, b.z0 + 1, b.z1 - 1 };
  for (int k = 0; k < 4; k ++) {
    if (seen(r, px[k], b.y1 + 1, pz[k]) == OM_AIR) continue;
    fillBox(r, px[k], b.y0, pz[k], px[k], b.y1, pz[k], MS_PLANKS);
  }
  for (int x = b.x0; x <= b.x1; x ++) for (int z = b.z0; z <= b.z1; z ++) setPlanks(r, x, b.y0 - 1, z);
}

static void renderStairs (R *r) {
  fillBox(r, 0, 5, 0, 2, 7, 1, MS_AIR);
  fillBox(r, 0, 0, 7, 2, 2, 8, MS_AIR);
  for (int i = 0; i < 5; i ++) fillBox(r, 0, 5 - i - (i < 4 ? 1 : 0), 2 + i, 2, 7 - i, 2 + i, MS_AIR);
}

static void renderRoom (R *r, int index) {
  const Box b = { r->bx0, r->by0, r->bz0, r->bx1, r->by1, r->bz1 };
  fillBox(r, b.x0, b.y0 + 1, b.z0, b.x1, b.y0 + 3 < b.y1 ? b.y0 + 3 : b.y1, b.z1, MS_AIR);
  // childEntranceBoxes: the openings of the pieces attached to the room's walls
  for (int i = index + 1; i < r->m->n; i ++) {
    const OMPiece *c = &r->m->p[i];
    if (!(c->tf & F_ROOMCHILD)) continue;
    int32_t cb[6];
    omPieceBox(r->m, i, cb);
    int ex0 = cb[0], ex1 = cb[3], ez0 = cb[2], ez1 = cb[5];
    switch (D(c)) {
      case DN: ez0 = b.z0; ez1 = b.z0 + 1; break;
      case DS: ez0 = b.z1 - 1; ez1 = b.z1; break;
      case DW: ex0 = b.x0; ex1 = b.x0 + 1; break;
      default: ex0 = b.x1 - 1; ex1 = b.x1; break;
    }
    fillBox(r, ex0, cb[4] - 2, ez0, ex1, cb[4], ez1, MS_AIR);
  }
  // generateUpperHalfSphere(minX, minY + 4, minZ, maxX, maxY, maxZ), float math as vanilla
  int x0 = b.x0, y0 = b.y0 + 4, z0 = b.z0, x1 = b.x1, y1 = b.y1, z1 = b.z1;
  float f = (float)(x1 - x0 + 1), g = (float)(y1 - y0 + 1), h = (float)(z1 - z0 + 1);
  float ci = (float)x0 + f / 2.0f, cj = (float)z0 + h / 2.0f;
  for (int k = y0; k <= y1; k ++) {
    float l = (float)(k - y0) / g;
    for (int mm = x0; mm <= x1; mm ++) {
      float n = ((float)mm - ci) / (f * 0.5f);
      for (int o = z0; o <= z1; o ++) {
        float pp = ((float)o - cj) / (h * 0.5f);
        float q = n * n + l * l + pp * pp;
        if (q <= 1.05f) place(r, MS_AIR, mm, k, o);
      }
    }
  }
}

void omRender (const OMineshaft *m, int x0, int y0, int z0, int x1, int y1, int z1,
               OMWorldFn worldfn, OMHeightFn height, OMPutFn put, void *ctx) {
  int32_t bb[6];
  omBoundingBox(m, bb);
  if (x1 < bb[0] || x0 > bb[3] || z1 < bb[2] || z0 > bb[5] || y1 < bb[1] - 21 || y0 > bb[4] + 51) return;
  R r;
  r.m = m; r.world = worldfn; r.height = height; r.put = put; r.ctx = ctx;
  r.cx0 = x0 & ~15; r.cz0 = z0 & ~15;
  r.clip.x0 = x0; r.clip.y0 = y0; r.clip.z0 = z0; r.clip.x1 = x1; r.clip.y1 = y1; r.clip.z1 = z1;
  for (int i = 0; i < m->n; i ++) {
    const OMPiece *p = &m->p[i];
    int32_t pb[6];
    omPieceBox(m, i, pb);
    // Vanilla calls postProcess for the pieces whose box meets the chunk; pillars and chains
    // can reach 20 below / 50 above the box
    if (pb[3] < r.cx0 || pb[0] > r.cx0 + 15 || pb[5] < r.cz0 || pb[2] > r.cz0 + 15) continue;
    // (a room's entrance openings reach one block past its box)
    if (pb[3] + 1 < x0 || pb[0] - 1 > x1 || pb[5] + 1 < z0 || pb[2] - 1 > z1) continue;
    if (y1 < pb[1] - 21 || y0 > pb[4] + 51) continue;
    r.p = p;
    r.bx0 = pb[0]; r.by0 = pb[1]; r.bz0 = pb[2]; r.bx1 = pb[3]; r.by1 = pb[4]; r.bz1 = pb[5];
    r.wx = pb[3] - pb[0] + 1; r.wz = pb[5] - pb[2] + 1;
    int t = T(p);
    r.orient = (t == OMT_CORRIDOR || t == OMT_STAIRS) ? D(p) : -1;
    r.salt = mix32((uint32_t)m->ox * 0x2545F491u ^ (uint32_t)m->oz * 0x9E3779B9u ^ (uint32_t)i * 0x85EBCA6Bu);
    r.plank_n = 0;
    if (invalid(&r)) continue;
    switch (t) {
      case OMT_ROOM: renderRoom(&r, i); break;
      case OMT_CORRIDOR: renderCorridor(&r); break;
      case OMT_CROSSING: renderCrossing(&r); break;
      default: renderStairs(&r); break;
    }
  }
}
