/*
 * Overworld structures from vanilla 1.21.8's templates (see
 * include/ow_struct.h): villages, ruined portals, shipwrecks.
 *
 * Villages: JigsawPlacement.addPieces and Placer.tryPlacingChildren with
 * vanilla's random calls in vanilla's order:
 *  - start: Rotation.getRandom, then a random element of the biome's
 *    town_centers pool; its box goes to the WORLD_SURFACE_WG height at its
 *    center (ground level delta 1);
 *  - free space: the box 80 blocks around the start's center minus the
 *    start piece; a piece connecting to a jigsaw whose target is inside
 *    its parent's box goes in the parent's own space instead;
 *  - each piece in turn (a FIFO queue, village jigsaws have no
 *    priorities): its jigsaws shuffled; for each, the target pool's
 *    elements shuffled (only the fallback at the last depth); an empty
 *    element ends the jigsaw; for each element the four rotations
 *    shuffled, then the element's jigsaws shuffled, and the first one that
 *    attaches and fits is placed. Rigid on rigid keeps the parent's
 *    heights; anything with a terrain_matching side goes by the
 *    WORLD_SURFACE_WG height at the parent's jigsaw. The expansion hack
 *    grows short candidates' boxes up by the tallest piece that could
 *    attach inside them.
 * Blocks: legacy elements (all of the village pools) ignore air and the
 * jigsaws' air; rule processors run on the position before the
 * terrain_matching gravity (WORLD_SURFACE_WG - 1 + template y), then the
 * piece's rotation. Feature elements (trees, hay piles, flower patches)
 * are drawn with small stand-ins for vanilla's features.
 */

#include <stdint.h>
#include <string.h>

#include "jrand.h"
#include "ow_data.h"
#include "ow_struct.h"

// Direction ordinals as in vanilla: down, up, north, south, west, east
static const int8_t dir_dx[6] = { 0, 0, 0, 0, -1, 1 };
static const int8_t dir_dy[6] = { -1, 1, 0, 0, 0, 0 };
static const int8_t dir_dz[6] = { 0, 0, -1, 1, 0, 0 };
static const uint8_t dir_opp[6] = { 1, 0, 3, 2, 5, 4 };
static const uint8_t dir_cw[6] = { 0, 1, 5, 4, 2, 3 };

static inline uint8_t rotDir (uint8_t d, int rot) {
  while (rot -- > 0) d = dir_cw[d];
  return d;
}

// Rotation of a template-local offset about the origin
static inline void rotPos (int rot, int x, int z, int *ox, int *oz) {
  switch (rot & 3) {
    case 0: *ox = x; *oz = z; break;
    case 1: *ox = -z; *oz = x; break;
    case 2: *ox = -x; *oz = -z; break;
    default: *ox = z; *oz = -x; break;
  }
}

typedef struct { int x0, y0, z0, x1, y1, z1; } Box;

static inline int boxOverlap (const Box *a, const Box *b) {
  return a->x0 <= b->x1 && b->x0 <= a->x1 && a->y0 <= b->y1 && b->y0 <= a->y1 &&
         a->z0 <= b->z1 && b->z0 <= a->z1;
}
static inline int boxInside (const Box *in, const Box *out) {
  return in->x0 >= out->x0 && in->x1 <= out->x1 && in->y0 >= out->y0 &&
         in->y1 <= out->y1 && in->z0 >= out->z0 && in->z1 <= out->z1;
}

// StructureTemplate.transform: a template-local (x, z) mirrored front-back
// (x negated) if mir, then turned by rot about the pivot (pvx, pvz)
typedef struct { int rot, mir, pvx, pvz; } Xform;
static inline void xform (const Xform *f, int lx, int lz, int *ox, int *oz) {
  int dx, dz;
  rotPos(f->rot, (f->mir ? -lx : lx) - f->pvx, lz - f->pvz, &dx, &dz);
  *ox = dx + f->pvx; *oz = dz + f->pvz;
}
static inline void xformInv (const Xform *f, int wx, int wz, int *lx, int *lz) {
  int ax, az;
  rotPos((4 - f->rot) & 3, wx - f->pvx, wz - f->pvz, &ax, &az);
  ax += f->pvx; az += f->pvz;
  *lx = f->mir ? -ax : ax; *lz = az;
}

// Box of a template placed at p with transform f
static void tplBoxX (const ODTemplate *t, const Xform *f, int px, int py, int pz, Box *b) {
  int ax, az, bx, bz;
  xform(f, 0, 0, &ax, &az);
  xform(f, t->sx - 1, t->sz - 1, &bx, &bz);
  b->x0 = px + (ax < bx ? ax : bx); b->x1 = px + (ax < bx ? bx : ax);
  b->z0 = pz + (az < bz ? az : bz); b->z1 = pz + (az < bz ? bz : az);
  b->y0 = py; b->y1 = py + t->sy - 1;
}
static void tplBoxPivot (const ODTemplate *t, int rot, int pvx, int pvz, int px, int py, int pz, Box *b) {
  Xform f = { rot & 3, 0, pvx, pvz };
  tplBoxX(t, &f, px, py, pz, b);
}

/* ------------------------------------------------- template iteration */

// Reads one run from a template's RLE stream
typedef struct { const uint8_t *p; int rb; } RunReader;
static inline void nextRun (RunReader *rr, int *idx, int *len) {
  uint8_t c = *rr->p ++;
  *idx = c >> rr->rb;
  int n = c & ((1 << rr->rb) - 1);
  if (!n) n = (1 << rr->rb) + *rr->p ++;
  *len = n;
}

// Calls fn for every non-void cell of template t (palette variant var)
// placed at (px, py, pz) with rotation rot about (pvx, pvz) whose world x,
// z is inside clip (and whose layer y is, unless ally). Cells come in
// vanilla's order for a whole template (y, then x, then z) within each
// layer... which is all that matters: later pieces overwrite earlier ones.
typedef void (*CellFn) (void *ctx, int x, int y, int z, int ly, uint16_t state);
static void templateCellsX (const ODTemplate *t, int var, const Xform *f,
                            int px, int py, int pz, const Box *clip, int ally, CellFn fn, void *ctx) {
  Box pb;
  tplBoxX(t, f, px, py, pz, &pb);
  if (pb.x0 > clip->x1 || pb.x1 < clip->x0 || pb.z0 > clip->z1 || pb.z1 < clip->z0) return;
  if (!ally && (pb.y0 > clip->y1 || pb.y1 < clip->y0)) return;
  // The clip box in template coordinates
  int ax, az, bx, bz;
  xformInv(f, (clip->x0 > pb.x0 ? clip->x0 : pb.x0) - px, (clip->z0 > pb.z0 ? clip->z0 : pb.z0) - pz, &ax, &az);
  xformInv(f, (clip->x1 < pb.x1 ? clip->x1 : pb.x1) - px, (clip->z1 < pb.z1 ? clip->z1 : pb.z1) - pz, &bx, &bz);
  int lx0 = ax < bx ? ax : bx, lx1 = ax < bx ? bx : ax;
  int lz0 = az < bz ? az : bz, lz1 = az < bz ? bz : az;
  int ly0 = 0, ly1 = t->sy - 1;
  if (!ally) {
    if (clip->y0 > py) ly0 = clip->y0 - py;
    if (clip->y1 < py + t->sy - 1) ly1 = clip->y1 - py;
  }
  const uint16_t *pal = &od_pal[t->pal + var * t->npal];
  RunReader rr = { 0, 8 - t->ib };
  for (int ly = ly0; ly <= ly1; ly ++) {
    rr.p = &od_data[t->data + od_layer[t->layer + ly]];
    // Cells are x-major, z-minor: index = lx * sz + lz
    int pos = 0, end = (lx1 + 1) * t->sz, first = lx0 * t->sz;
    while (pos < end) {
      int idx, len;
      nextRun(&rr, &idx, &len);
      uint16_t s = pal[idx];
      int a = pos, e = pos + len;
      pos = e;
      if (s == OD_VOID || e <= first) continue;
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
          xform(f, lx, lzz, &dx, &dz);
          fn(ctx, px + dx, py + ly, pz + dz, ly, s);
        }
        a = seg_end;
      }
    }
  }
}

static void templateCells (const ODTemplate *t, int var, int rot, int pvx, int pvz,
                           int px, int py, int pz, const Box *clip, int ally, CellFn fn, void *ctx) {
  Xform f = { rot & 3, 0, pvx, pvz };
  templateCellsX(t, var, &f, px, py, pz, clip, ally, fn, ctx);
}

// The cell of template t at local (lx, ly, lz): a palette state or OD_VOID
static uint16_t templateCell (const ODTemplate *t, int var, int lx, int ly, int lz) {
  if (lx < 0 || ly < 0 || lz < 0 || lx >= t->sx || ly >= t->sy || lz >= t->sz) return OD_VOID;
  RunReader rr = { &od_data[t->data + od_layer[t->layer + ly]], 8 - t->ib };
  int target = lx * t->sz + lz, pos = 0;
  for (;;) {
    int idx, len;
    nextRun(&rr, &idx, &len);
    pos += len;
    if (pos > target) return od_pal[t->pal + var * t->npal + idx];
  }
}

/* ------------------------------------------------------- village pieces */

static inline const ODElem *pieceElem (const OVPiece *p) { return &od_elems[p->elem]; }
static inline int elemKind (const ODElem *e) { return e->kind & 3; }

static void pieceBox (const OVPiece *p, Box *b) {
  const ODElem *e = pieceElem(p);
  if (elemKind(e) == OD_EK_FEATURE) {
    b->x0 = b->x1 = p->x; b->y0 = b->y1 = p->y; b->z0 = b->z1 = p->z;
  } else {
    // tplBoxPivot about the origin, unrolled (this runs for every piece
    // on every query)
    const ODTemplate *t = &od_templates[e->tpl];
    int a = t->sx - 1, c = t->sz - 1;
    switch (p->rot & 3) {
      case 0: b->x0 = p->x; b->x1 = p->x + a; b->z0 = p->z; b->z1 = p->z + c; break;
      case 1: b->x0 = p->x - c; b->x1 = p->x; b->z0 = p->z; b->z1 = p->z + a; break;
      case 2: b->x0 = p->x - a; b->x1 = p->x; b->z0 = p->z - c; b->z1 = p->z; break;
      default: b->x0 = p->x; b->x1 = p->x + c; b->z0 = p->z - a; b->z1 = p->z; break;
    }
    b->y0 = p->y; b->y1 = p->y + t->sy - 1;
  }
  b->y1 += p->ext;
}

void ovPieceBox (const OVillage *v, int i, int box[6]) {
  Box b; pieceBox(&v->p[i], &b);
  box[0] = b.x0; box[1] = b.y0; box[2] = b.z0; box[3] = b.x1; box[4] = b.y1; box[5] = b.z1;
}

int ovPieceTerrainMatching (const OVillage *v, int i) {
  return (pieceElem(&v->p[i])->kind & OD_EK_TM) != 0;
}

/* ------------------------------------------------------------ assembly */

// Util.shuffle on a list of 16-bit values
static void shuffle16 (uint16_t *a, int n, JRand *r) {
  for (int j = n; j > 1; j --) {
    int k = jrNextInt(r, j);
    uint16_t t = a[j - 1]; a[j - 1] = a[k]; a[k] = t;
  }
}
static void shuffle8 (uint8_t *a, int n, JRand *r) {
  for (int j = n; j > 1; j --) {
    int k = jrNextInt(r, j);
    uint8_t t = a[j - 1]; a[j - 1] = a[k]; a[k] = t;
  }
}

// A pool's elements, weight-expanded like vanilla's ObjectArrayList and
// shuffled (Util.shuffledCopy), appended to out
static int shuffledElems (int pool, uint16_t *out, JRand *r) {
  const ODPool *p = &od_pools[pool];
  int n = 0;
  for (int i = 0; i < p->n; i ++) {
    const ODElem *e = &od_elems[p->elem + i];
    for (int w = 0; w < e->weight; w ++) out[n ++] = (uint16_t)(p->elem + i);
  }
  shuffle16(out, n, r);
  return n;
}

// StructureTemplatePool.getMaxSize: the tallest element (empty ones aside)
static int poolMaxSize (int pool) {
  const ODPool *p = &od_pools[pool];
  int m = 0;
  for (int i = 0; i < p->n; i ++) {
    const ODElem *e = &od_elems[p->elem + i];
    int k = elemKind(e), h = k == OD_EK_FEATURE ? 1 : k == OD_EK_EMPTY ? 0 : od_templates[e->tpl].sy;
    if (h > m) m = h;
  }
  return m;
}

// Whether box c fits in free-space region reg
static int fits (const OVillage *v, const Box *c, int reg, const Box *outer) {
  Box container;
  if (reg == 0) container = *outer;
  else pieceBox(&v->p[reg - 1], &container);
  if (!boxInside(c, &container)) return 0;
  for (int i = 0; i < v->n; i ++) {
    if (v->p[i].region != reg) continue;
    Box pb; pieceBox(&v->p[i], &pb);
    if (boxOverlap(c, &pb)) return 0;
  }
  return 1;
}

// A feature element's single jigsaw: at its origin, facing down, top south,
// rollable, named minecraft:bottom
#define FEATURE_JIG_FRONT 0
#define FEATURE_JIG_TOP 3

// The most jigsaws any village template has (20) fits
#define OV_MAX_JIG 24
typedef struct {
  int16_t x, y, z;   // rotated local position
  uint8_t front, top, joint, name, target, pool;
} Jig;

// The element's jigsaws in vanilla's shuffled order for rotation rot
static int elemJigsaws (const ODElem *e, int rot, Jig *out, JRand *r) {
  if (elemKind(e) == OD_EK_FEATURE) {
    out[0].x = out[0].y = out[0].z = 0;
    out[0].front = FEATURE_JIG_FRONT; out[0].top = FEATURE_JIG_TOP; out[0].joint = 1;
    out[0].name = OD_STR_BOTTOM; out[0].target = 0; out[0].pool = 0;
    return 1;
  }
  const ODTemplate *t = &od_templates[e->tpl];
  uint8_t order[OV_MAX_JIG];
  int nj = t->njig < OV_MAX_JIG ? t->njig : OV_MAX_JIG;
  for (int i = 0; i < nj; i ++) order[i] = (uint8_t)i;
  shuffle8(order, nj, r);
  for (int i = 0; i < nj; i ++) {
    const ODJigsaw *j = &od_jig[t->jig + order[i]];
    int jx, jz;
    rotPos(rot, j->x, j->z, &jx, &jz);
    out[i].x = (int16_t)jx; out[i].z = (int16_t)jz;
    out[i].y = j->y;
    out[i].front = rotDir(j->front, rot); out[i].top = rotDir(j->top, rot);
    out[i].joint = j->joint; out[i].name = j->name; out[i].target = j->target; out[i].pool = j->pool;
  }
  return nj;
}

static void elemBox (const ODElem *e, int rot, int px, int py, int pz, Box *b) {
  if (elemKind(e) == OD_EK_FEATURE) {
    b->x0 = b->x1 = px; b->y0 = b->y1 = py; b->z0 = b->z1 = pz;
  } else {
    tplBoxPivot(&od_templates[e->tpl], rot, 0, 0, px, py, pz, b);
  }
}

typedef struct {
  OVillage *v;
  Box outer;
  JRand r;
  OWHeightFn height;
  void *hctx;
} Asm;

static void tryPlacingChildren (Asm *A, int pi) {
  OVillage *v = A->v;
  OVPiece *parent = &v->p[pi];
  const ODElem *pe = pieceElem(parent);
  if (elemKind(pe) != OD_EK_LEGACY) return;  // features have no jigsaws to fill
  int prot = parent->rot & 3, depth = parent->rot >> 2;
  int prigid = !(pe->kind & OD_EK_TM);
  Box pbox; pieceBox(parent, &pbox);
  int minY = pbox.y0;
  Jig pj[OV_MAX_JIG];
  int npj = elemJigsaws(pe, prot, pj, &A->r);

  for (int ji = 0; ji < npj; ji ++) {
    const Jig *j = &pj[ji];
    int jx = parent->x + j->x, jy = parent->y + j->y, jz = parent->z + j->z;
    int tx = jx + dir_dx[j->front], ty = jy + dir_dy[j->front], tz = jz + dir_dz[j->front];
    int jrel = jy - minY;
    int hcache = -0x7FFFFFFF;
    const ODPool *pool = &od_pools[j->pool];
    // Pools that exist but are empty (other than minecraft:empty) are skipped
    if (pool->n == 0 && j->pool != 0) continue;
    if (od_pools[pool->fallback].n == 0 && pool->fallback != 0) continue;
    int inside = tx >= pbox.x0 && tx <= pbox.x1 && ty >= pbox.y0 && ty <= pbox.y1 && tz >= pbox.z0 && tz <= pbox.z1;
    int reg = inside ? pi + 1 : parent->region;

    uint16_t cand[OD_MAX_CANDIDATES + 8];
    int nc = 0;
    if (depth != OV_MAX_DEPTH) nc += shuffledElems(j->pool, cand, &A->r);
    nc += shuffledElems(pool->fallback, cand + nc, &A->r);

    for (int ci = 0; ci < nc; ci ++) {
      const ODElem *ce = &od_elems[cand[ci]];
      if (elemKind(ce) == OD_EK_EMPTY) break;
      int crigid = !(ce->kind & OD_EK_TM);
      uint8_t rots[4] = { 0, 1, 2, 3 };
      shuffle8(rots, 4, &A->r);
      for (int ri = 0; ri < 4; ri ++) {
        int rot = rots[ri];
        Jig cj[OV_MAX_JIG];
        int ncj = elemJigsaws(ce, rot, cj, &A->r);
        Box cb0; elemBox(ce, rot, 0, 0, 0, &cb0);
        // The expansion hack: short candidates grow up by the tallest
        // piece that could attach inside them
        int grow = 0;
#ifdef OV_TEST
        extern int ov_test_nohack;
        if (!ov_test_nohack && cb0.y1 - cb0.y0 + 1 <= 16) {
#else
        if (cb0.y1 - cb0.y0 + 1 <= 16) {
#endif
          for (int k = 0; k < ncj; k ++) {
            int qx = cj[k].x + dir_dx[cj[k].front], qy = cj[k].y + dir_dy[cj[k].front], qz = cj[k].z + dir_dz[cj[k].front];
            if (qx < cb0.x0 || qx > cb0.x1 || qy < cb0.y0 || qy > cb0.y1 || qz < cb0.z0 || qz > cb0.z1) continue;
            int a = poolMaxSize(cj[k].pool), b = poolMaxSize(od_pools[cj[k].pool].fallback);
            int m = a > b ? a : b;
            if (m > grow) grow = m;
          }
        }
        for (int k = 0; k < ncj; k ++) {
          const Jig *c = &cj[k];
          if (j->front != dir_opp[c->front]) continue;
          if (!j->joint && j->top != c->top) continue;
          if (j->target != c->name) continue;
          int ox = tx - c->x, oy = ty - c->y, oz = tz - c->z;
          Box cb; elemBox(ce, rot, ox, oy, oz, &cb);
          int o49 = jrel - c->y + dir_dy[j->front];
          int p50;
          if (prigid && crigid) p50 = minY + o49;
          else {
            if (hcache == -0x7FFFFFFF) hcache = A->height(A->hctx, jx, jz, 0);
            p50 = hcache - c->y;
          }
          int q = p50 - cb.y0;
          cb.y0 += q; cb.y1 += q; oy += q;
          int ext = 0;
          if (grow > 0) {
            int r2 = grow + 1 > cb.y1 - cb.y0 ? grow + 1 : cb.y1 - cb.y0;
            if (cb.y0 + r2 > cb.y1) { ext = cb.y0 + r2 - cb.y1; cb.y1 += ext; }
          }
          if (!fits(v, &cb, reg, &A->outer)) continue;
          if (v->n >= OV_MAX_PIECES) return;
          OVPiece *np = &v->p[v->n ++];
          np->x = (int16_t)ox; np->y = (int16_t)oy; np->z = (int16_t)oz;
          np->elem = cand[ci];
          np->rot = (uint8_t)(rot | ((depth + 1) << 2));
          np->region = (uint8_t)reg;
          np->ext = (uint8_t)ext;
          np->pad = 0;
          goto next_jigsaw;
        }
      }
    }
  next_jigsaw:;
  }
}

// The weaponsmith, toolsmith and armorer's chests (the server's iron)
static int isSmithLoot (int loot) {
  return loot == OD_LOOT_VILLAGE_WEAPONSMITH || loot == OD_LOOT_VILLAGE_TOOLSMITH || loot == OD_LOOT_VILLAGE_ARMORER;
}

int ovStartCenter (int64_t seed, int cx, int cz, int biome, int *x, int *z) {
  JRand r;
  jrLargeFeatureSeed(&r, seed, cx, cz);
  int rot = jrNextInt(&r, 4);
  const ODPool *sp = &od_pools[od_start_pools[biome]];
  int pick = jrNextInt(&r, sp->total), e = sp->elem;
  while (pick >= od_elems[e].weight) { pick -= od_elems[e].weight; e ++; }
  if (elemKind(&od_elems[e]) != OD_EK_LEGACY) return 0;
  Box b; tplBoxPivot(&od_templates[od_elems[e].tpl], rot, 0, 0, cx * 16, 0, cz * 16, &b);
  *x = (b.x0 + b.x1) / 2; *z = (b.z0 + b.z1) / 2;
  return 1;
}

int ovAssemble (int64_t seed, int cx, int cz, int biome, OWHeightFn height, void *hctx, OVillage *v) {
  Asm A;
  A.v = v; A.height = height; A.hctx = hctx;
  jrLargeFeatureSeed(&A.r, seed, cx, cz);
  v->cx = (int16_t)cx; v->cz = (int16_t)cz; v->biome = (uint8_t)biome; v->n = 0; v->smith = 0;
  int rot = jrNextInt(&A.r, 4);
  const ODPool *sp = &od_pools[od_start_pools[biome]];
  int pick = jrNextInt(&A.r, sp->total), e = sp->elem;
  while (pick >= od_elems[e].weight) { pick -= od_elems[e].weight; e ++; }
  if (elemKind(&od_elems[e]) != OD_EK_LEGACY) return 0;
  OVPiece *p = &v->p[0];
  p->x = (int16_t)(cx * 16); p->z = (int16_t)(cz * 16); p->y = 0;
  p->elem = (uint16_t)e; p->rot = (uint8_t)rot; p->region = 0; p->ext = 0; p->pad = 0;
  v->n = 1;
  Box sb; pieceBox(p, &sb);
  int mx = (sb.x0 + sb.x1) / 2, mz = (sb.z0 + sb.z1) / 2;
  int y = height(hctx, mx, mz, 0);
  // The ground level delta (1) goes to the heightmap's y
  p->y = (int16_t)(y - 1);
  v->mx = (int16_t)mx; v->mz = (int16_t)mz; v->my = (int16_t)y;
  Box outer = { mx - OV_MAX_DIST, y - OV_MAX_DIST < -64 ? -64 : y - OV_MAX_DIST, mz - OV_MAX_DIST,
                mx + OV_MAX_DIST, y + OV_MAX_DIST > 319 ? 319 : y + OV_MAX_DIST, mz + OV_MAX_DIST };
  A.outer = outer;
  for (int i = 0; i < v->n; i ++) {
    if ((v->p[i].rot >> 2) <= OV_MAX_DEPTH) tryPlacingChildren(&A, i);
  }
  Box all; pieceBox(&v->p[0], &all);
  for (int i = 0; i < v->n; i ++) {
    Box pb; pieceBox(&v->p[i], &pb);
    if (pb.x0 < all.x0) all.x0 = pb.x0;
    if (pb.y0 < all.y0) all.y0 = pb.y0;
    if (pb.z0 < all.z0) all.z0 = pb.z0;
    if (pb.x1 > all.x1) all.x1 = pb.x1;
    if (pb.y1 > all.y1) all.y1 = pb.y1;
    if (pb.z1 > all.z1) all.z1 = pb.z1;
    const ODElem *el = pieceElem(&v->p[i]);
    if (elemKind(el) == OD_EK_LEGACY) {
      const ODTemplate *t = &od_templates[el->tpl];
      for (int k = 0; k < t->nchest; k ++) if (isSmithLoot(od_chest[t->chest + k].loot)) v->smith = 1;
    }
  }
  v->x0 = (int16_t)all.x0; v->z0 = (int16_t)all.z0; v->x1 = (int16_t)all.x1; v->z1 = (int16_t)all.z1;
  v->y0 = (int16_t)all.y0; v->y1 = (int16_t)all.y1;
  return 1;
}

/* -------------------------------------------------------------- blocks */

// Vanilla's rule processors for one block (world position x, y, z before
// gravity); jrPosSeed as RuleProcessor's RandomSource.create(getSeed(pos))
static uint16_t process (uint16_t s, int plist, int x, int y, int z, OWTarget *t) {
  if (!plist) return s;
  const ODPList *pl = &od_plists[plist];
  uint8_t blk = 0;
  for (int a = 0, z = OD_NPRED - 1; a <= z; ) {
    int m = (a + z) >> 1;
    if (od_pred[m][0] == s) { blk = (uint8_t)od_pred[m][1]; break; }
    if (od_pred[m][0] < s) a = m + 1; else z = m - 1;
  }
  JRand r;
  int seeded = 0, loc = -1;
  for (int i = 0; i < pl->n; i ++) {
    const ODRule *ru = &od_rules[pl->rule + i];
    if (ru->in_block) {
      if (ru->in_block != blk) continue;
      if (ru->thr < (1u << 24)) {
        if (!seeded) { jrSetSeed(&r, jrPosSeed(x, y, z)); seeded = 1; }
        if (jrNextFloat24(&r) >= ru->thr) continue;
      }
    }
    if (ru->loc) {
      if (loc < 0) loc = t->loc(t, x, y, z);
      if (loc != ru->loc) continue;
    }
    return ru->out;
  }
  return s;
}

typedef struct {
  OWTarget *t;
  const Box *clip;
  int plist, rot, tm, py;
} PieceCtx;

static void pieceCell (void *vctx, int x, int y, int z, int ly, uint16_t s) {
  PieceCtx *c = (PieceCtx *)vctx;
  // Processors see the position before GravityProcessor moves the block
  int fy = c->tm ? c->t->height(c->t->ctx, x, z, 0) - 1 + ly : y;
  if (fy < c->clip->y0 || fy > c->clip->y1) return;
  uint16_t st = process(s, c->plist, x, y, z, c->t);
  c->t->put(c->t, x, fy, z, odRotate(st, c->rot), 0);
}

/* Features: small stand-ins for vanilla's placed features, from a hash of
 * the position (they only go where the block is still air, like vanilla) */
static inline uint32_t fhash (int x, int y, int z, uint32_t salt) {
  uint32_t h = (uint32_t)x * 0x9E3779B1u ^ (uint32_t)y * 0x85EBCA77u ^ (uint32_t)z * 0xC2B2AE3Du ^ salt;
  h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
  return h;
}

static inline void fput (OWTarget *t, const Box *c, int x, int y, int z, uint16_t s) {
  if (x < c->x0 || x > c->x1 || y < c->y0 || y > c->y1 || z < c->z0 || z > c->z1) return;
  t->put(t, x, y, z, s, 1);
}

static void drawFeature (int f, int x, int y, int z, const Box *c, OWTarget *t) {
  uint32_t h = fhash(x, y, z, 0xFEA7u + (uint32_t)f);
  switch (f) {
    case OD_F_PILE_HAY: case OD_F_PILE_MELON: case OD_F_PILE_SNOW: case OD_F_PILE_ICE: case OD_F_PILE_PUMPKIN: {
      // BlockPileFeature: a mound up to 2 high, about 5 wide
      for (int dx = -2; dx <= 2; dx ++) for (int dz = -2; dz <= 2; dz ++) {
        int d = (dx < 0 ? -dx : dx) + (dz < 0 ? -dz : dz);
        uint32_t q = fhash(x + dx, y, z + dz, h);
        int top = d <= 1 ? 2 : d <= 2 ? ((q & 3) != 0) : (q & 7) == 0;
        int gy = t->height(t->ctx, x + dx, z + dz, 0);
        for (int k = 0; k < top; k ++) {
          uint16_t s;
          uint32_t w = fhash(x + dx, gy + k, z + dz, h + 7);
          switch (f) {
            case OD_F_PILE_HAY: s = (w % 3) == 0 ? OD_S_HAY_X : (w % 3) == 1 ? OD_S_HAY_Y : OD_S_HAY_Z; break;
            case OD_F_PILE_MELON: s = OD_S_MELON; break;
            case OD_F_PILE_SNOW: s = OD_S_SNOW_BLOCK; break;
            case OD_F_PILE_ICE: s = (w % 6) == 0 ? OD_S_BLUE_ICE : OD_S_PACKED_ICE; break;
            default: s = (w % 20) == 0 ? OD_S_JACK_O_LANTERN : OD_S_PUMPKIN; break;
          }
          fput(t, c, x + dx, gy + k, z + dz, s);
        }
      }
      break;
    }
    case OD_F_OAK: case OD_F_SPRUCE: case OD_F_PINE: case OD_F_ACACIA: {
      uint16_t log = f == OD_F_OAK ? OD_S_OAK_LOG : f == OD_F_ACACIA ? OD_S_ACACIA_LOG : OD_S_SPRUCE_LOG;
      uint16_t leaves = f == OD_F_OAK ? OD_S_OAK_LEAVES : f == OD_F_ACACIA ? OD_S_ACACIA_LEAVES : OD_S_SPRUCE_LEAVES;
      int hgt = (f == OD_F_SPRUCE || f == OD_F_PINE ? 6 : 4) + (int)(h % 3);
      for (int k = 0; k < hgt; k ++) fput(t, c, x, y + k, z, log);
      if (f == OD_F_OAK || f == OD_F_ACACIA) {
        int top = y + hgt;
        for (int dy = -2; dy <= 1; dy ++) {
          int r = dy < 0 ? 2 : 1;
          for (int dx = -r; dx <= r; dx ++) for (int dz = -r; dz <= r; dz ++) {
            if ((dx == r || dx == -r) && (dz == r || dz == -r) && (fhash(x + dx, top + dy, z + dz, h) & 1)) continue;
            fput(t, c, x + dx, top + dy, z + dz, leaves);
          }
        }
      } else {
        // A cone of rings
        int top = y + hgt;
        fput(t, c, x, top, z, leaves);
        for (int dy = 0; dy < hgt - 2; dy ++) {
          int r = (dy & 1) ? 1 + dy / 3 : dy / 3;
          if (r > 3) r = 3;
          for (int dx = -r; dx <= r; dx ++) for (int dz = -r; dz <= r; dz ++) {
            if (r && (dx == r || dx == -r) && (dz == r || dz == -r)) continue;
            fput(t, c, x + dx, top - 1 - dy, z + dz, leaves);
          }
        }
      }
      break;
    }
    case OD_F_FLOWER_PLAIN: case OD_F_PATCH_CACTUS: case OD_F_PATCH_BERRY_BUSH: case OD_F_PATCH_TAIGA_GRASS: {
      // RandomPatchFeature: a few plants scattered on the ground around
      int tries = f == OD_F_PATCH_CACTUS ? 6 : 16;
      for (int k = 0; k < tries; k ++) {
        uint32_t q = fhash(x, y + k, z, h);
        int dx = (int)(q & 7) - (int)((q >> 3) & 7), dz = (int)((q >> 6) & 7) - (int)((q >> 9) & 7);
        if (f == OD_F_PATCH_CACTUS) { dx /= 2; dz /= 2; }
        int gy = t->height(t->ctx, x + dx, z + dz, 0);
        if (gy < y - 2 || gy > y + 2) continue;
        uint16_t s;
        switch (f) {
          case OD_F_FLOWER_PLAIN: {
            static const uint16_t fl[5] = { OD_S_DANDELION, OD_S_POPPY, OD_S_OXEYE_DAISY, OD_S_AZURE_BLUET, OD_S_CORNFLOWER };
            s = fl[(q >> 12) % 5];
            break;
          }
          case OD_F_PATCH_CACTUS: s = OD_S_CACTUS; break;
          case OD_F_PATCH_BERRY_BUSH: s = OD_S_BERRY_BUSH; break;
          default: s = (q >> 12) & 1 ? OD_S_FERN : OD_S_SHORT_GRASS; break;
        }
        fput(t, c, x + dx, gy, z + dz, s);
        if (f == OD_F_PATCH_CACTUS && ((q >> 16) & 1)) fput(t, c, x + dx, gy + 1, z + dz, s);
      }
      break;
    }
    default: break;
  }
}

static void beardPiece (const OVPiece *p, const Box *c, OWTarget *t) {
  Box pb; pieceBox(p, &pb);
  int x0 = pb.x0 > c->x0 ? pb.x0 : c->x0, x1 = pb.x1 < c->x1 ? pb.x1 : c->x1;
  int z0 = pb.z0 > c->z0 ? pb.z0 : c->z0, z1 = pb.z1 < c->z1 ? pb.z1 : c->z1;
  if (x0 > x1 || z0 > z1) return;
  // The floor: the box bottom + the ground level delta (1)
  int floor = pb.y0 + 1;
  for (int x = x0; x <= x1; x ++) {
    for (int z = z0; z <= z1; z ++) {
      int g = t->height(t->ctx, x, z, 0) - 1;  // the column's top block
      // Fill up to the foundation, carve down to the floor
      for (int y = g + 1; y < pb.y0; y ++) if (y >= c->y0 && y <= c->y1) t->put(t, x, y, z, OW_FILL, 0);
      int top = pb.y1 < g ? pb.y1 : g;
      for (int y = floor; y <= top; y ++) if (y >= c->y0 && y <= c->y1) t->put(t, x, y, z, 0, 0);
    }
  }
}

void ovRenderList (const OVillage *v, const uint8_t *list, int n, int x0, int y0, int z0, int x1, int y1, int z1, OWTarget *t) {
  // (features reach 7 blocks past the pieces' boxes)
  if (x1 < v->x0 - 8 || x0 > v->x1 + 8 || z1 < v->z0 - 8 || z0 > v->z1 + 8) return;
  Box c = { x0, y0, z0, x1, y1, z1 };
  int cnt = list ? n : v->n;
  // Terrain adaptation first: it changes the ground, not other pieces
  for (int k = 0; k < cnt; k ++) {
    const OVPiece *p = &v->p[list ? list[k] : k];
    const ODElem *e = pieceElem(p);
    if (elemKind(e) == OD_EK_LEGACY && !(e->kind & OD_EK_TM)) beardPiece(p, &c, t);
  }
  for (int k = 0; k < cnt; k ++) {
    const OVPiece *p = &v->p[list ? list[k] : k];
    const ODElem *e = pieceElem(p);
    if (elemKind(e) == OD_EK_FEATURE) {
      // Features reach up to 7 blocks around their origin
      if (p->x + 8 < x0 || p->x - 8 > x1 || p->z + 8 < z0 || p->z - 8 > z1) continue;
      drawFeature(e->tpl, p->x, p->y, p->z, &c, t);
      continue;
    }
    if (elemKind(e) != OD_EK_LEGACY) continue;
    Box pb; pieceBox(p, &pb);
    if (pb.x0 > x1 || pb.x1 < x0 || pb.z0 > z1 || pb.z1 < z0) continue;
    PieceCtx pc = { t, &c, e->plist, p->rot & 3, (e->kind & OD_EK_TM) != 0, p->y };
    templateCells(&od_templates[e->tpl], 0, p->rot & 3, 0, 0, p->x, p->y, p->z, &c, pc.tm, pieceCell, &pc);
  }
}

void ovRender (const OVillage *v, int x0, int y0, int z0, int x1, int y1, int z1, OWTarget *t) {
  ovRenderList(v, 0, 0, x0, y0, z0, x1, y1, z1, t);
}

int ovPiecesNear (const OVillage *v, int x0, int z0, int x1, int z1, uint8_t *list, int max) {
  int n = 0;
  for (int i = 0; i < v->n; i ++) {
    Box pb; pieceBox(&v->p[i], &pb);
    int m = elemKind(pieceElem(&v->p[i])) == OD_EK_FEATURE ? 8 : 0;
    if (pb.x0 - m > x1 || pb.x1 + m < x0 || pb.z0 - m > z1 || pb.z1 + m < z0) continue;
    if (n == max) return -1;
    list[n ++] = (uint8_t)i;
  }
  return n;
}

int ovChests (const OVillage *v, int x0, int z0, int x1, int z1, int *xs, int *ys, int *zs, uint8_t *loot, int max) {
  int n = 0;
  if (x1 < v->x0 || x0 > v->x1 || z1 < v->z0 || z0 > v->z1) return 0;
  for (int i = 0; i < v->n && n < max; i ++) {
    const OVPiece *p = &v->p[i];
    const ODElem *e = pieceElem(p);
    if (elemKind(e) != OD_EK_LEGACY || (e->kind & OD_EK_TM)) continue;
    const ODTemplate *t = &od_templates[e->tpl];
    for (int k = 0; k < t->nchest && n < max; k ++) {
      const ODChest *ch = &od_chest[t->chest + k];
      int dx, dz;
      rotPos(p->rot & 3, ch->x, ch->z, &dx, &dz);
      int x = p->x + dx, z = p->z + dz;
      if (x < x0 || x > x1 || z < z0 || z > z1) continue;
      xs[n] = x; ys[n] = p->y + ch->y; zs[n] = z; loot[n] = ch->loot;
      n ++;
    }
  }
  return n;
}

int ovNearPiece (const OVillage *v, int x, int z, int margin) {
  if (x < v->x0 - margin || x > v->x1 + margin || z < v->z0 - margin || z > v->z1 + margin) return 0;
  for (int i = 0; i < v->n; i ++) {
    Box pb; pieceBox(&v->p[i], &pb);
    if (x >= pb.x0 - margin && x <= pb.x1 + margin && z >= pb.z0 - margin && z <= pb.z1 + margin) return 1;
  }
  return 0;
}

/* ------------------------------------------------------- ruined portals */

/*
 * RuinedPortalStructure.findGenerationPoint and RuinedPortalPiece:
 * the setup (weighted, for the kinds with two), the air pocket, a giant
 * portal 5% of the time, rotation, mirror, then the height: the surface
 * at the box's center (minus a random depth for buried ones) and down
 * from there to where 3 of the box's 4 corners are in the ground.
 * Processors: gold blocks 30% gone, lava turned to magma or netherrack,
 * netherrack 7% magma (unless cold), and BlockAgeProcessor's cracked and
 * mossy stone (per position random, like vanilla).
 */

static uint32_t thr24f (float p) {
  // nextFloat() < p  <=>  next(24) < ceil(p * 2^24) (p is a float)
  double v = (double)p * 16777216.0;
  uint32_t t = (uint32_t)v;
  return (double)t < v ? t + 1 : t;
}

typedef struct { uint8_t placement; float air, moss; uint8_t cold, overgrown, vines; } PSetup;
static const PSetup psetups[] = {
  { OP_UNDERGROUND, 1.0f, 0.2f, 1, 0, 0 }, { OP_ON_LAND, 0.5f, 0.2f, 1, 0, 0 },          // standard
  { OP_PARTLY_BURIED, 0.0f, 0.0f, 0, 0, 0 },                                               // desert
  { OP_ON_LAND, 0.5f, 0.8f, 0, 1, 1 },                                                     // jungle
  { OP_ON_OCEAN_FLOOR, 0.0f, 0.5f, 0, 0, 1 },                                              // swamp
  { OP_IN_MOUNTAIN, 1.0f, 0.2f, 1, 0, 0 }, { OP_ON_LAND, 0.5f, 0.2f, 1, 0, 0 },            // mountain
  { OP_ON_OCEAN_FLOOR, 0.0f, 0.8f, 1, 0, 0 },                                              // ocean
};
static const uint8_t psetup_first[6] = { 0, 2, 3, 4, 5, 7 }, psetup_count[6] = { 2, 1, 1, 1, 2, 1 };

// Mth.randomBetweenInclusive
static inline int randBetween (JRand *r, int a, int b) { return jrNextInt(r, b - a + 1) + a; }

void opPlan (int64_t seed, int cx, int cz, int kind, int cold, OWHeightFn height, void *hctx, OPortal *p) {
  JRand r;
  jrLargeFeatureSeed(&r, seed, cx, cz);
  const PSetup *su = &psetups[psetup_first[kind]];
  if (psetup_count[kind] > 1) {
    // Weights 0.5 and 0.5: f -= 0.5 until below 0
    float f = jrNextFloat(&r);
    f -= 0.5f;
    if (!(f < 0.0f)) su ++;
  }
  int air = su->air == 0.0f ? 0 : su->air == 1.0f ? 1 : jrNextFloat24(&r) < thr24f(su->air);
  int tpl;
  if (jrNextFloat24(&r) < thr24f(0.05f)) tpl = 10 + jrNextInt(&r, 3);
  else tpl = jrNextInt(&r, 10);
  int rot = jrNextInt(&r, 4);
  int mir = jrNextFloat24(&r) < thr24f(0.5f) ? 0 : 1;
  const ODTemplate *t = &od_templates[OD_PORTAL0 + tpl];
  Xform f = { rot, mir, t->sx / 2, t->sz / 2 };
  Box b; tplBoxX(t, &f, cx * 16, 0, cz * 16, &b);
  int mx = b.x0 + (b.x1 - b.x0 + 1) / 2, mz = b.z0 + (b.z1 - b.z0 + 1) / 2;
  int floor = su->placement == OP_ON_OCEAN_FLOOR;
  int surface = height(hctx, mx, mz, floor) - 1;
  int yspan = b.y1 - b.y0 + 1, minY = -64 + 15, i;
  switch (su->placement) {
    case OP_IN_MOUNTAIN: i = 70 < surface - yspan ? randBetween(&r, 70, surface - yspan) : surface - yspan; break;
    case OP_UNDERGROUND: i = minY < surface - yspan ? randBetween(&r, minY, surface - yspan) : surface - yspan; break;
    case OP_PARTLY_BURIED: i = surface - yspan + randBetween(&r, 2, 8); break;
    default: i = surface; break;
  }
  // Down to where 3 of the 4 corners are in the ground (the heightmap's
  // opaque blocks: anything but air, or for the ocean floor only solids)
  int hc[4] = { height(hctx, b.x0, b.z0, floor), height(hctx, b.x1, b.z0, floor),
                height(hctx, b.x0, b.z1, floor), height(hctx, b.x1, b.z1, floor) };
  int y = i;
  for (; y > minY; y --) {
    int m = 0;
    for (int k = 0; k < 4; k ++) if (y < hc[k]) m ++;
    if (m >= 3) break;
  }
  p->x = cx * 16; p->z = cz * 16; p->y = (int16_t)y;
  p->tpl = (uint16_t)(OD_PORTAL0 + tpl); p->rot = (uint8_t)rot; p->mirror = (uint8_t)mir;
  p->placement = su->placement; p->kind = (uint8_t)kind;
  p->flags = (uint8_t)((air ? OP_F_AIR_POCKET : 0) | (su->cold && cold ? OP_F_COLD : 0) |
                       (su->overgrown ? OP_F_OVERGROWN : 0) | (su->vines ? OP_F_VINES : 0));
  p->moss = thr24f(su->moss);
  p->x0 = (int16_t)b.x0; p->x1 = (int16_t)b.x1; p->z0 = (int16_t)b.z0; p->z1 = (int16_t)b.z1;
  p->y0 = (int16_t)y; p->y1 = (int16_t)(y + yspan - 1);
}

static uint16_t odMirror (uint16_t s) {
  int a = 0, z = OD_NMIRROR - 1;
  while (a <= z) {
    int m = (a + z) >> 1;
    if (od_mirror[m][0] == s) return od_mirror[m][1];
    if (od_mirror[m][0] < s) a = m + 1; else z = m - 1;
  }
  return s;
}

// The portal's processors for one template state at world (x, y, z):
// rule processor, then BlockAgeProcessor (each with its own random seeded
// from the position)
static uint16_t portalProcess (const OPortal *p, uint16_t s, int x, int y, int z) {
  int64_t ps = jrPosSeed(x, y, z);
  JRand r;
  jrSetSeed(&r, ps);
  int cold = (p->flags & OP_F_COLD) != 0;
  uint8_t k = odPortalKind(s);
  if (k == OD_PK_GOLD && jrNextFloat24(&r) < thr24f(0.3f)) s = OD_S_AIR;
  else if (k == OD_PK_LAVA) {
    if (p->placement == OP_ON_OCEAN_FLOOR) s = OD_S_MAGMA_BLOCK;
    else if (cold) s = OD_S_NETHERRACK;
    else if (jrNextFloat24(&r) < thr24f(0.2f)) s = OD_S_MAGMA_BLOCK;
  } else if (k == OD_PK_NETHERRACK && !cold && jrNextFloat24(&r) < thr24f(0.07f)) s = OD_S_MAGMA_BLOCK;
  // BlockAgeProcessor
  jrSetSeed(&r, ps);
  k = odPortalKind(s);
  switch (k) {
    case OD_PK_FULL_STONE: {
      if (jrNextFloat24(&r) >= (1u << 23)) break;
      int f1 = jrNextInt(&r, 4), h1 = jrNextInt(&r, 2);   // cracked / stone brick stairs
      int f2 = jrNextInt(&r, 4), h2 = jrNextInt(&r, 2);   // mossy / mossy stairs
      int mossy = jrNextFloat24(&r) < p->moss;
      int pick = jrNextInt(&r, 2);
      if (mossy) s = pick ? od_age_stairs[8 + f2 * 2 + h2] : OD_S_MOSSY_STONE_BRICKS;
      else s = pick ? od_age_stairs[f1 * 2 + h1] : OD_S_CRACKED_STONE_BRICKS;
      break;
    }
    case OD_PK_STAIRS: {
      uint8_t fh = odStairsFH(s);
      if (jrNextFloat24(&r) >= (1u << 23)) break;
      int mossy = jrNextFloat24(&r) < p->moss;
      int pick = jrNextInt(&r, 2);
      if (mossy) s = pick ? OD_S_MOSSY_STONE_BRICK_SLAB : od_age_stairs[8 + fh];
      else s = pick ? OD_S_STONE_BRICK_SLAB : OD_S_STONE_SLAB;
      break;
    }
    case OD_PK_SLAB: if (jrNextFloat24(&r) < p->moss) s = OD_S_MOSSY_STONE_BRICK_SLAB; break;
    case OD_PK_WALL: if (jrNextFloat24(&r) < p->moss) s = OD_S_MOSSY_STONE_BRICK_WALL; break;
    case OD_PK_OBSIDIAN: if (jrNextFloat24(&r) < thr24f(0.15f)) s = OD_S_CRYING_OBSIDIAN; break;
    default: break;
  }
  return s;
}

static inline void portalXform (const OPortal *p, Xform *f) {
  const ODTemplate *t = &od_templates[p->tpl];
  f->rot = p->rot; f->mir = p->mirror; f->pvx = t->sx / 2; f->pvz = t->sz / 2;
}

// The final state the portal template places at a world block, or OD_VOID
static uint16_t portalBlockAt (const OPortal *p, int x, int y, int z) {
  if (x < p->x0 || x > p->x1 || z < p->z0 || z > p->z1 || y < p->y0 || y > p->y1) return OD_VOID;
  const ODTemplate *t = &od_templates[p->tpl];
  Xform f; portalXform(p, &f);
  int lx, lz;
  xformInv(&f, x - p->x, z - p->z, &lx, &lz);
  uint16_t s = templateCell(t, 0, lx, y - p->y, lz);
  if (s == OD_VOID || (s == OD_S_AIR && !(p->flags & OP_F_AIR_POCKET))) return OD_VOID;
  s = portalProcess(p, s, x, y, z);
  if (p->mirror) s = odMirror(s);
  return odRotate(s, p->rot);
}

typedef struct { const OPortal *p; OWTarget *t; const Box *clip; } PortalCtx;

static void portalCell (void *vctx, int x, int y, int z, int ly, uint16_t s) {
  PortalCtx *c = (PortalCtx *)vctx;
  (void)ly;
  if (s == OD_S_AIR && !(c->p->flags & OP_F_AIR_POCKET)) return;
  s = portalProcess(c->p, s, x, y, z);
  if (c->p->mirror) s = odMirror(s);
  c->t->put(c->t, x, y, z, odRotate(s, c->p->rot), 0);
}

static inline uint32_t phash (const OPortal *p, int x, int y, int z, uint32_t salt) {
  return fhash(x, y, z, (uint32_t)p->x * 31u + (uint32_t)p->z * 17u + salt);
}

static inline void pput (OWTarget *t, const Box *c, int x, int y, int z, uint16_t s) {
  if (x < c->x0 || x > c->x1 || y < c->y0 || y > c->y1 || z < c->z0 || z > c->z1) return;
  t->put(t, x, y, z, s, 0);
}

// placeNetherrackOrMagma, then up to 8 more below, each 50% (a drip column)
static void portalDrip (const OPortal *p, int x, int y, int z, const Box *c, OWTarget *t, int first) {
  int cold = (p->flags & OP_F_COLD) != 0;
  for (int k = 0; k <= 8; k ++) {
    uint32_t h = phash(p, x, y - k, z, 0xD819u);
    if (k > 0 && (h & 1)) break;
    if (k > 0 || first) pput(t, c, x, y - k, z, !cold && ((h >> 8) % 100) < 7 ? OD_S_MAGMA_BLOCK : OD_S_NETHERRACK);
  }
}

static const float spread_chance[14] = { 1, 1, 1, 1, 1, 1, 1, 0.9f, 0.9f, 0.8f, 0.7f, 0.6f, 0.4f, 0.2f };

void opReach (const OPortal *p, int box[6]) {
  int mx = p->x0 + (p->x1 - p->x0 + 1) / 2, mz = p->z0 + (p->z1 - p->z0 + 1) / 2;
  box[0] = (p->x0 < mx - 14 ? p->x0 : mx - 14) - 1; box[3] = (p->x1 > mx + 14 ? p->x1 : mx + 14) + 1;
  box[2] = (p->z0 < mz - 14 ? p->z0 : mz - 14) - 1; box[5] = (p->z1 > mz + 14 ? p->z1 : mz + 14) + 1;
  box[1] = p->y0 - 13; box[4] = p->y1 + 2;
}

void opRender (const OPortal *p, int x0, int y0, int z0, int x1, int y1, int z1, OWTarget *t) {
  int reach[6]; opReach(p, reach);
  if (x1 < reach[0] || x0 > reach[3] || z1 < reach[2] || z0 > reach[5] || y1 < reach[1] || y0 > reach[4]) return;
  Box c = { x0, y0, z0, x1, y1, z1 };
  const ODTemplate *tp = &od_templates[p->tpl];
  Xform f; portalXform(p, &f);
  PortalCtx pc = { p, t, &c };
  templateCellsX(tp, 0, &f, p->x, p->y, p->z, &c, 0, portalCell, &pc);
  int cold = (p->flags & OP_F_COLD) != 0;
  // Netherrack spreading around (spreadNetherrack)
  int surface_only = p->placement == OP_ON_LAND || p->placement == OP_ON_OCEAN_FLOOR;
  int floor = p->placement == OP_ON_OCEAN_FLOOR;
  int mx = p->x0 + (p->x1 - p->x0 + 1) / 2, mz = p->z0 + (p->z1 - p->z0 + 1) / 2;
  int m = ((p->x1 - p->x0 + 1) + (p->z1 - p->z0 + 1)) / 2;
  int lim = 8 - m / 2; if (lim < 1) lim = 1;
  int roff = (int)(phash(p, mx, 0, mz, 0x5EEDu) % (uint32_t)lim);
  for (int x = mx - 14 > x0 ? mx - 14 : x0; x <= mx + 14 && x <= x1; x ++) {
    for (int z = mz - 14 > z0 ? mz - 14 : z0; z <= mz + 14 && z <= z1; z ++) {
      int d = (x < mx ? mx - x : x - mx) + (z < mz ? mz - z : z - mz) + roff;
      if (d < 0) d = 0;
      if (d >= 14) continue;
      uint32_t h = phash(p, x, 0, z, 0x5EAFu);
      if ((float)(h >> 8) * (1.0f / 16777216.0f) >= spread_chance[d]) continue;
      int sy = t->height(t->ctx, x, z, floor) - 1;
      int y = surface_only ? sy : (p->y0 < sy ? p->y0 : sy);
      int dy = y - p->y0;
      if (dy < -3 || dy > 3) continue;
      // Only over the ground (not air, obsidian or lava): the surface
      // block or below it
      if (y > sy) continue;
      uint16_t own = portalBlockAt(p, x, y, z);
      if (own == OD_S_OBSIDIAN || own == OD_S_AIR) continue;
      pput(t, &c, x, y, z, !cold && ((h >> 3) % 100) < 7 ? OD_S_MAGMA_BLOCK : OD_S_NETHERRACK);
      if ((p->flags & OP_F_OVERGROWN) && (phash(p, x, y, z, 0x1EAFu) & 1) && portalBlockAt(p, x, y + 1, z) == OD_VOID)
        pput(t, &c, x, y + 1, z, OD_S_JUNGLE_LEAVES);
      portalDrip(p, x, y - 1, z, &c, t, 1);
    }
  }
  // Drip columns below the portal's netherrack floor
  for (int x = p->x0 + 1; x < p->x1; x ++) {
    if (x < x0 || x > x1) continue;
    for (int z = p->z0 + 1; z < p->z1; z ++) {
      if (z < z0 || z > z1) continue;
      if (portalBlockAt(p, x, p->y0, z) == OD_S_NETHERRACK) portalDrip(p, x, p->y0 - 1, z, &c, t, 1);
    }
  }
  // Vines on the portal's sides and leaves on its netherrack
  if (p->flags & (OP_F_VINES | OP_F_OVERGROWN)) {
    static const int8_t vdx[4] = { 0, 1, 0, -1 }, vdz[4] = { -1, 0, 1, 0 };
    static const uint16_t vine_back[4] = { OD_S_VINE_S, OD_S_VINE_W, OD_S_VINE_N, OD_S_VINE_E };
    for (int x = p->x0; x <= p->x1; x ++) for (int z = p->z0; z <= p->z1; z ++) for (int y = p->y0; y <= p->y1; y ++) {
      if (x < x0 - 1 || x > x1 + 1 || z < z0 - 1 || z > z1 + 1 || y < y0 - 1 || y > y1 + 1) continue;
      uint16_t s = portalBlockAt(p, x, y, z);
      if (s == OD_VOID || s == OD_S_AIR) continue;
      if (p->flags & OP_F_VINES) {
        uint32_t h = phash(p, x, y, z, 0x7135u);
        int d = (int)(h & 3);
        int nx = x + vdx[d], nz = z + vdz[d];
        uint16_t ns = portalBlockAt(p, nx, y, nz);
        if ((ns == OD_VOID || ns == OD_S_AIR) && y >= t->height(t->ctx, nx, nz, 0) && odPortalKind(s) != OD_PK_SLAB &&
            odPortalKind(s) != OD_PK_STAIRS && odPortalKind(s) != OD_PK_WALL)
          pput(t, &c, nx, y, nz, vine_back[d]);
      }
      if ((p->flags & OP_F_OVERGROWN) && s == OD_S_NETHERRACK && (phash(p, x, y, z, 0x1EAFu) & 1) &&
          portalBlockAt(p, x, y + 1, z) == OD_VOID && y + 1 >= t->height(t->ctx, x, z, 0))
        pput(t, &c, x, y + 1, z, OD_S_JUNGLE_LEAVES);
    }
  }
}

int opChests (const OPortal *p, int *xs, int *ys, int *zs, int max) {
  const ODTemplate *t = &od_templates[p->tpl];
  Xform f; portalXform(p, &f);
  int n = 0;
  for (int k = 0; k < t->nchest && n < max; k ++) {
    const ODChest *ch = &od_chest[t->chest + k];
    int dx, dz;
    xform(&f, ch->x, ch->z, &dx, &dz);
    xs[n] = p->x + dx; ys[n] = p->y + ch->y; zs[n] = p->z + dz;
    n ++;
  }
  return n;
}

/* ------------------------------------------------------------ shipwrecks */

/*
 * ShipwreckStructure + ShipwreckPieces: rotation, a template (beached
 * ones never have their upside-down or sideways ocean-only variants),
 * rotation pivot (4, 0, 15), then the height from the template's footprint
 * (unrotated, from the template position, as vanilla does): the lowest
 * WORLD_SURFACE_WG height minus half the template's height and 0-2 more
 * for beached ones (vanilla's random there is the decoration random: a
 * position hash here), the mean OCEAN_FLOOR_WG height otherwise. The
 * palette (wood type) comes from the template position like vanilla's
 * StructurePlaceSettings.getRandomPalette.
 */
static const uint8_t ship_beached[11] = { 0, 4, 5, 6, 7, 8, 9, 10, 17, 18, 19 };

void osPlan (int64_t seed, int cx, int cz, int beached, OWHeightFn height, void *hctx, OShip *s) {
  JRand r;
  jrLargeFeatureSeed(&r, seed, cx, cz);
  int rot = jrNextInt(&r, 4);
  int tpl = beached ? ship_beached[jrNextInt(&r, 11)] : jrNextInt(&r, 20);
  const ODTemplate *t = &od_templates[OD_SHIP0 + tpl];
  int px = cx * 16, pz = cz * 16;
  int sum = 0, mn = 0x7FFF, area = t->sx * t->sz;
  for (int x = 0; x < t->sx; x ++) for (int z = 0; z < t->sz; z ++) {
    int h = height(hctx, px + x, pz + z, !beached);
    sum += h; if (h < mn) mn = h;
  }
  int y = beached ? mn - t->sy / 2 - (int)(fhash(px, 0, pz, 0x5419u) % 3) : sum / area;
  s->x = px; s->z = pz; s->y = (int16_t)y;
  s->tpl = (uint16_t)(OD_SHIP0 + tpl); s->rot = (uint8_t)rot; s->beached = (uint8_t)beached;
  JRand pr;
  jrSetSeed(&pr, jrPosSeed(px, y, pz));
  s->var = (uint8_t)(t->nvar > 1 ? jrNextInt(&pr, t->nvar) : 0);
  Box b; tplBoxPivot(t, rot, 4, 15, px, y, pz, &b);
  s->x0 = (int16_t)b.x0; s->x1 = (int16_t)b.x1; s->z0 = (int16_t)b.z0; s->z1 = (int16_t)b.z1;
  s->y0 = (int16_t)b.y0; s->y1 = (int16_t)b.y1;
}

typedef struct { OWTarget *t; int rot; } ShipCtx;
static uint16_t odWet (uint16_t s) {
  int a = 0, z = OD_NWET - 1;
  while (a <= z) {
    int m = (a + z) >> 1;
    if (od_wet[m][0] == s) return od_wet[m][1];
    if (od_wet[m][0] < s) a = m + 1; else z = m - 1;
  }
  return s;
}

static void shipCell (void *vctx, int x, int y, int z, int ly, uint16_t s) {
  ShipCtx *c = (ShipCtx *)vctx;
  (void)ly;
  // Placed into water, it's waterlogged (vanilla's template placement)
  if (c->t->loc(c->t, x, y, z) == OD_LOC_WATER) s = odWet(s);
  c->t->put(c->t, x, y, z, odRotate(s, c->rot), 0);
}

void osRender (const OShip *s, int x0, int y0, int z0, int x1, int y1, int z1, OWTarget *t) {
  if (x1 < s->x0 || x0 > s->x1 || z1 < s->z0 || z0 > s->z1 || y1 < s->y0 || y0 > s->y1) return;
  Box c = { x0, y0, z0, x1, y1, z1 };
  Xform f = { s->rot, 0, 4, 15 };
  ShipCtx sc = { t, s->rot };
  templateCellsX(&od_templates[s->tpl], s->var, &f, s->x, s->y, s->z, &c, 0, shipCell, &sc);
}

int osChests (const OShip *s, int *xs, int *ys, int *zs, uint8_t *loot, int max) {
  const ODTemplate *t = &od_templates[s->tpl];
  Xform f = { s->rot, 0, 4, 15 };
  int n = 0;
  for (int k = 0; k < t->nchest && n < max; k ++) {
    const ODChest *ch = &od_chest[t->chest + k];
    int dx, dz;
    xform(&f, ch->x, ch->z, &dx, &dz);
    xs[n] = s->x + dx; ys[n] = s->y + ch->y; zs[n] = s->z + dz; loot[n] = ch->loot;
    n ++;
  }
  return n;
}
