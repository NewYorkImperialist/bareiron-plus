/*
 * Bastion remnants for bareiron+, after vanilla 1.21.8's jigsaw structures
 * (see include/nether_bastion.h).
 *
 * Assembly is JigsawPlacement.addPieces and Placer.tryPlacingChildren with
 * vanilla's random calls in vanilla's order:
 *  - start: Rotation.getRandom, then a random template of bastion/starts,
 *    its box moved so its ground level delta (1) sits at y 33;
 *  - free space: the box 80 blocks around the start's center (y 0..113)
 *    minus the start piece; a piece connecting to a jigsaw whose target is
 *    inside its parent's box goes in the parent's own space instead;
 *  - each piece in turn (a FIFO queue, all priorities are 0): its jigsaws
 *    shuffled; for each, the target pool's templates shuffled (only the
 *    fallback at the last depth), then the four rotations shuffled, then
 *    the candidate's jigsaws shuffled, and the first one that can attach
 *    and fits in the free space is placed.
 * Free space is kept as the region boxes and the piece boxes placed in
 * each region, which is what vanilla's VoxelShapes add up to when every
 * box is made of whole blocks.
 *
 * Blocks: template cells in vanilla's piece order, jigsaws already
 * replaced by their final states, then the element's rule processors with
 * the per-position random vanilla uses (Mth.getSeed), then the piece's
 * rotation. Air in templates overwrites terrain and earlier pieces, like
 * vanilla's single pool elements; structure void leaves them alone.
 */

#include <stdint.h>
#include <string.h>

#include "jrand.h"
#include "bastion_data.h"
#include "nether_bastion.h"

#define MAX_DEPTH 6
#define MAX_DIST 80
#define START_Y 33

// Direction ordinals as in vanilla: down, up, north, south, west, east
static const int8_t dir_dx[6] = { 0, 0, 0, 0, -1, 1 };
static const int8_t dir_dy[6] = { -1, 1, 0, 0, 0, 0 };
static const int8_t dir_dz[6] = { 0, 0, -1, 1, 0, 0 };
static const uint8_t dir_opp[6] = { 1, 0, 3, 2, 5, 4 };
// Clockwise turn of a horizontal direction (north -> east -> south -> west)
static const uint8_t dir_cw[6] = { 0, 1, 5, 4, 2, 3 };

static inline uint8_t rotDir (uint8_t d, int rot) {
  while (rot -- > 0) d = dir_cw[d];
  return d;
}

// Rotation of a template-local position about the origin
static inline void rotPos (int rot, int x, int z, int *ox, int *oz) {
  switch (rot & 3) {
    case 0: *ox = x; *oz = z; break;
    case 1: *ox = -z; *oz = x; break;
    case 2: *ox = -x; *oz = -z; break;
    default: *ox = z; *oz = -x; break;
  }
}

typedef struct { int x0, y0, z0, x1, y1, z1; } Box;

static void tplBox (const BDTemplate *t, int rot, int px, int py, int pz, Box *b) {
  int ax, az;
  rotPos(rot, t->sx - 1, t->sz - 1, &ax, &az);
  b->x0 = px + (ax < 0 ? ax : 0); b->x1 = px + (ax > 0 ? ax : 0);
  b->z0 = pz + (az < 0 ? az : 0); b->z1 = pz + (az > 0 ? az : 0);
  b->y0 = py; b->y1 = py + t->sy - 1;
}

static inline const BDTemplate *pieceTpl (const NBPiece *p) {
  return &bd_templates[bd_elems[p->elem].tpl];
}

static void pieceBox (const NBPiece *p, Box *b) {
  tplBox(pieceTpl(p), p->rot & 3, p->x, p->y, p->z, b);
}

void nbPieceBox (const NBPiece *p, int16_t box[6]) {
  Box b; pieceBox(p, &b);
  box[0] = b.x0; box[1] = b.y0; box[2] = b.z0; box[3] = b.x1; box[4] = b.y1; box[5] = b.z1;
}

static inline int boxOverlap (const Box *a, const Box *b) {
  return a->x0 <= b->x1 && b->x0 <= a->x1 && a->y0 <= b->y1 && b->y0 <= a->y1 &&
         a->z0 <= b->z1 && b->z0 <= a->z1;
}
static inline int boxInside (const Box *in, const Box *out) {
  return in->x0 >= out->x0 && in->x1 <= out->x1 && in->y0 >= out->y0 &&
         in->y1 <= out->y1 && in->z0 >= out->z0 && in->z1 <= out->z1;
}

/* ------------------------------------------------------------ assembly */

// Util.shuffle on a list of bytes
static void shuffle8 (uint8_t *a, int n, JRand *r) {
  for (int j = n; j > 1; j --) {
    int k = jrNextInt(r, j);
    uint8_t t = a[j - 1]; a[j - 1] = a[k]; a[k] = t;
  }
}

// A template's jigsaws (bd_jig indices, in vanilla's order) shuffled
static int shuffledJigsaws (const BDTemplate *t, uint8_t *out, JRand *r) {
  for (int i = 0; i < t->njig; i ++) out[i] = i;
  shuffle8(out, t->njig, r);
  return t->njig;
}

// Whether a box fits in free-space region `reg`
static int fits (const NBastion *b, const Box *c, int reg, const Box *outer) {
  Box container;
  if (reg == 0) container = *outer;
  else pieceBox(&b->p[reg - 1], &container);
  if (!boxInside(c, &container)) return 0;
  for (int i = 0; i < b->n; i ++) {
    if (b->p[i].region != reg) continue;
    Box pb; pieceBox(&b->p[i], &pb);
    if (boxOverlap(c, &pb)) return 0;
  }
  return 1;
}

// Elements of a pool (weight-expanded), shuffled, appended to out
static int shuffledElems (int pool, uint8_t *out, JRand *r) {
  const BDPool *p = &bd_pools[pool];
  for (int i = 0; i < p->n; i ++) out[i] = p->elem + i;
  shuffle8(out, p->n, r);
  return p->n;
}

static void tryPlacingChildren (NBastion *b, int pi, const Box *outer, JRand *r) {
  NBPiece *parent = &b->p[pi];
  const BDTemplate *pt = pieceTpl(parent);
  int prot = parent->rot & 3, depth = parent->rot >> 2;
  Box pbox; pieceBox(parent, &pbox);
  uint8_t jl[32];
  int nj = shuffledJigsaws(pt, jl, r);

  for (int ji = 0; ji < nj; ji ++) {
    const BDJigsaw *j = &bd_jig[pt->jig + jl[ji]];
    int jx, jz;
    rotPos(prot, j->x, j->z, &jx, &jz);
    jx += parent->x; jz += parent->z;
    int jy = parent->y + j->y;
    uint8_t front = rotDir(j->front, prot), top = rotDir(j->top, prot);
    int tx = jx + dir_dx[front], ty = jy + dir_dy[front], tz = jz + dir_dz[front];
    const BDPool *pool = &bd_pools[j->pool];
    int inside = tx >= pbox.x0 && tx <= pbox.x1 && ty >= pbox.y0 && ty <= pbox.y1 && tz >= pbox.z0 && tz <= pbox.z1;
    int reg = inside ? pi + 1 : parent->region;

    uint8_t cand[40];
    int nc = 0;
    if (depth != MAX_DEPTH) nc += shuffledElems(j->pool, cand, r);
    nc += shuffledElems(pool->fallback, cand + nc, r);

    for (int ci = 0; ci < nc; ci ++) {
      const BDTemplate *ct = &bd_templates[bd_elems[cand[ci]].tpl];
      uint8_t rots[4] = { 0, 1, 2, 3 };
      shuffle8(rots, 4, r);
      for (int ri = 0; ri < 4; ri ++) {
        int rot = rots[ri];
        uint8_t cl[32];
        int ncj = shuffledJigsaws(ct, cl, r);
        for (int k = 0; k < ncj; k ++) {
          const BDJigsaw *cj = &bd_jig[ct->jig + cl[k]];
          uint8_t cfront = rotDir(cj->front, rot), ctop = rotDir(cj->top, rot);
          if (front != dir_opp[cfront]) continue;
          if (!j->joint && top != ctop) continue;
          if (j->target != cj->name) continue;
          int cx, cz;
          rotPos(rot, cj->x, cj->z, &cx, &cz);
          // Rigid on rigid: the child's jigsaw lands on the target block
          int ox = tx - cx, oy = ty - cj->y, oz = tz - cz;
          Box cb; tplBox(ct, rot, ox, oy, oz, &cb);
          if (!fits(b, &cb, reg, outer)) continue;
          if (b->n >= NB_MAX_PIECES) return;
          NBPiece *np = &b->p[b->n ++];
          np->x = ox; np->y = oy; np->z = oz;
          np->elem = cand[ci];
          np->rot = rot | ((depth + 1) << 2);
          np->region = reg;
          goto next_jigsaw;
        }
      }
    }
  next_jigsaw:;
  }
}

int nbStartCenter (int64_t seed, int cx, int cz, int *x, int *y, int *z) {
  JRand r;
  jrLargeFeatureSeed(&r, seed, cx, cz);
  int rot = jrNextInt(&r, 4);
  const BDPool *sp = &bd_pools[BD_POOL_START];
  int e = sp->elem + jrNextInt(&r, sp->n);
  Box bx; tplBox(&bd_templates[bd_elems[e].tpl], rot, cx * 16, START_Y, cz * 16, &bx);
  *x = (bx.x0 + bx.x1) / 2; *z = (bx.z0 + bx.z1) / 2; *y = START_Y;
  return e - sp->elem;
}

void nbAssemble (int64_t seed, int cx, int cz, NBastion *b) {
  JRand r;
  jrLargeFeatureSeed(&r, seed, cx, cz);
  b->seed = seed; b->cx = cx; b->cz = cz;
  int rot = jrNextInt(&r, 4);
  const BDPool *sp = &bd_pools[BD_POOL_START];
  int e = sp->elem + jrNextInt(&r, sp->n);
  b->kind = e - sp->elem;
  const BDTemplate *t = &bd_templates[bd_elems[e].tpl];
  // The ground level delta (1) of the start goes to y 33: its box starts
  // at y 32
  NBPiece *p = &b->p[0];
  p->x = cx * 16; p->z = cz * 16; p->y = START_Y - 1;
  p->elem = e; p->rot = rot; p->region = 0;
  b->n = 1;
  Box sb; pieceBox(p, &sb);
  int mx = (sb.x0 + sb.x1) / 2, mz = (sb.z0 + sb.z1) / 2;
  Box outer = { mx - MAX_DIST, START_Y - MAX_DIST < 0 ? 0 : START_Y - MAX_DIST, mz - MAX_DIST,
                mx + MAX_DIST, START_Y + MAX_DIST, mz + MAX_DIST };
  (void)t;
  // FIFO queue: pieces are queued in the order they're added
  for (int i = 0; i < b->n; i ++) {
    if ((b->p[i].rot >> 2) <= MAX_DEPTH) tryPlacingChildren(b, i, &outer, &r);
  }

  Box all = sb;
  for (int i = 1; i < b->n; i ++) {
    Box pb; pieceBox(&b->p[i], &pb);
    if (pb.x0 < all.x0) all.x0 = pb.x0;
    if (pb.y0 < all.y0) all.y0 = pb.y0;
    if (pb.z0 < all.z0) all.z0 = pb.z0;
    if (pb.x1 > all.x1) all.x1 = pb.x1;
    if (pb.y1 > all.y1) all.y1 = pb.y1;
    if (pb.z1 > all.z1) all.z1 = pb.z1;
  }
  b->x0 = all.x0; b->z0 = all.z0; b->x1 = all.x1; b->z1 = all.z1;
  b->y0 = all.y0; b->y1 = all.y1;
}

/* -------------------------------------------------------------- blocks */

// Vanilla's rule processors for one block at world position (x, y, z);
// sy is the start piece's lowest y (the axis_aligned_linear_pos origin)
static uint8_t process (uint8_t s, int plist, int x, int y, int z, int sy) {
  if (!plist) return s;
  const BDPList *pl = &bd_plists[plist];
  uint8_t blk = bd_state_block[s];
  JRand r;
  int seeded = 0;
  for (int i = 0; i < pl->n; i ++) {
    const BDRule *ru = &bd_rules[pl->rule + i];
    if (ru->in_block != BD_ANY_BLOCK) {
      if (ru->in_block != blk) continue;
      if (!seeded) { jrSetSeed(&r, jrPosSeed(x, y, z)); seeded = 1; }
      if (jrNextFloat24(&r) >= ru->thr) continue;
    }
    if (ru->axis) {
      if (!seeded) { jrSetSeed(&r, jrPosSeed(x, y, z)); seeded = 1; }
      int d = y - sy; if (d < 0) d = -d;
      float t = ((float)d - ru->min_dist) / (ru->max_dist - ru->min_dist);
      float chance = t < 0.0f ? ru->min_chance : t > 1.0f ? ru->max_chance : ru->min_chance + t * (ru->max_chance - ru->min_chance);
      if (!(jrNextFloat(&r) <= chance)) continue;
    }
    return ru->out;
  }
  return s;
}

// Reads one run from a template's RLE stream
typedef struct { const uint8_t *p; int ib, rb; } RunReader;
static inline void nextRun (RunReader *rr, int *idx, int *len) {
  uint8_t c = *rr->p ++;
  *idx = c >> rr->rb;
  int n = c & ((1 << rr->rb) - 1);
  if (!n) n = (1 << rr->rb) + *rr->p ++;
  *len = n;
}

// Renders piece i, clipped to box c
static void renderPiece (const NBastion *b, int i, const Box *c, NBPutFn put, void *ctx) {
  const NBPiece *p = &b->p[i];
  const BDTemplate *t = pieceTpl(p);
  int rot = p->rot & 3, plist = bd_elems[p->elem].plist;
  Box pb; pieceBox(p, &pb);
  if (!boxOverlap(&pb, c)) return;
  // The clip box in template coordinates (inverse rotation)
  int lx0 = 0, lx1 = t->sx - 1, lz0 = 0, lz1 = t->sz - 1;
  {
    int cx0 = (c->x0 > pb.x0 ? c->x0 : pb.x0) - p->x, cx1 = (c->x1 < pb.x1 ? c->x1 : pb.x1) - p->x;
    int cz0 = (c->z0 > pb.z0 ? c->z0 : pb.z0) - p->z, cz1 = (c->z1 < pb.z1 ? c->z1 : pb.z1) - p->z;
    int ax, az, bx, bz;
    // world offset (dx, dz) = rotPos(rot, lx, lz): invert with rotPos(4 - rot)
    rotPos((4 - rot) & 3, cx0, cz0, &ax, &az);
    rotPos((4 - rot) & 3, cx1, cz1, &bx, &bz);
    lx0 = ax < bx ? ax : bx; lx1 = ax < bx ? bx : ax;
    lz0 = az < bz ? az : bz; lz1 = az < bz ? bz : az;
  }
  int ly0 = (c->y0 > pb.y0 ? c->y0 : pb.y0) - p->y, ly1 = (c->y1 < pb.y1 ? c->y1 : pb.y1) - p->y;
  int sy = b->p[0].y;
  const uint8_t *pal = &bd_pal[t->pal];
  RunReader rr = { 0, t->ib, 8 - t->ib };
  for (int ly = ly0; ly <= ly1; ly ++) {
    rr.p = &bd_data[t->data + bd_layer[t->layer + ly]];
    int y = p->y + ly;
    // Cells are x-major, z-minor: index = lx * sz + lz
    int pos = 0, end = (lx1 + 1) * t->sz;
    int first = lx0 * t->sz;
    while (pos < end) {
      int idx, len;
      nextRun(&rr, &idx, &len);
      int s = pal[idx];
      int a = pos, e = pos + len;
      pos = e;
      if (s == BD_VOID || e <= first) continue;
      if (a < first) a = first;
      if (e > end) e = end;
      while (a < e) {
        int lx = a / t->sz, lz = a - lx * t->sz;
        int row_end = (lx + 1) * t->sz;
        int seg_end = e < row_end ? e : row_end;
        int z0 = lz < lz0 ? lz0 : lz, z1 = seg_end - 1 - lx * t->sz;
        if (z1 > lz1) z1 = lz1;
        for (int lzz = z0; lzz <= z1; lzz ++) {
          int dx, dz;
          rotPos(rot, lx, lzz, &dx, &dz);
          int x = p->x + dx, z = p->z + dz;
          uint8_t st = process(s, plist, x, y, z, sy);
          put(ctx, x, y, z, bd_state_rot[st][rot]);
        }
        a = seg_end;
      }
    }
  }
}

void nbRender (const NBastion *b, int x0, int y0, int z0, int x1, int y1, int z1, NBPutFn put, void *ctx) {
  Box c = { x0, y0, z0, x1, y1, z1 };
  if (x1 < b->x0 || x0 > b->x1 || z1 < b->z0 || z0 > b->z1 || y1 < b->y0 || y0 > b->y1) return;
  for (int i = 0; i < b->n; i ++) renderPiece(b, i, &c, put, ctx);
}

// Template cell (palette state, or BD_VOID) at template-local coordinates
static int tplCell (const BDTemplate *t, int lx, int ly, int lz) {
  RunReader rr = { &bd_data[t->data + bd_layer[t->layer + ly]], t->ib, 8 - t->ib };
  int target = lx * t->sz + lz, pos = 0;
  for (;;) {
    int idx, len;
    nextRun(&rr, &idx, &len);
    pos += len;
    if (pos > target) return bd_pal[t->pal + idx];
  }
}

int nbBlockAt (const NBastion *b, int x, int y, int z) {
  if (x < b->x0 || x > b->x1 || z < b->z0 || z > b->z1 || y < b->y0 || y > b->y1) return -1;
  for (int i = b->n - 1; i >= 0; i --) {
    const NBPiece *p = &b->p[i];
    Box pb; pieceBox(p, &pb);
    if (x < pb.x0 || x > pb.x1 || y < pb.y0 || y > pb.y1 || z < pb.z0 || z > pb.z1) continue;
    const BDTemplate *t = pieceTpl(p);
    int rot = p->rot & 3, lx, lz;
    rotPos((4 - rot) & 3, x - p->x, z - p->z, &lx, &lz);
    int s = tplCell(t, lx, y - p->y, lz);
    if (s == BD_VOID) continue;
    uint8_t st = process(s, bd_elems[p->elem].plist, x, y, z, b->p[0].y);
    return bd_state_rot[st][rot];
  }
  return -1;
}

int nbChests (const NBastion *b, int x0, int z0, int x1, int z1, int *xs, int *ys, int *zs, uint8_t *loot, int max) {
  int n = 0;
  if (x1 < b->x0 || x0 > b->x1 || z1 < b->z0 || z0 > b->z1) return 0;
  for (int i = 0; i < b->n && n < max; i ++) {
    const NBPiece *p = &b->p[i];
    const BDTemplate *t = pieceTpl(p);
    for (int k = 0; k < t->nchest && n < max; k ++) {
      const BDChest *c = &bd_chest[t->chest + k];
      int dx, dz;
      rotPos(p->rot & 3, c->x, c->z, &dx, &dz);
      int x = p->x + dx, z = p->z + dz, y = p->y + c->y;
      if (x < x0 || x > x1 || z < z0 || z > z1) continue;
      xs[n] = x; ys[n] = y; zs[n] = z; loot[n] = c->loot;
      n ++;
    }
  }
  return n;
}

int nbInsidePiece (const NBastion *b, int x, int y, int z) {
  if (x < b->x0 || x > b->x1 || z < b->z0 || z > b->z1 || y < b->y0 || y > b->y1) return 0;
  for (int i = 0; i < b->n; i ++) {
    Box pb; pieceBox(&b->p[i], &pb);
    if (x >= pb.x0 && x <= pb.x1 && y >= pb.y0 && y <= pb.y1 && z >= pb.z0 && z <= pb.z1) return 1;
  }
  return 0;
}
