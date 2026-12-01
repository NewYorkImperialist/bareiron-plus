/*
 * Stronghold generation, ported from the Minecraft 1.21.8 server bytecode
 * (StrongholdStructure.generatePieces, StrongholdPieces, StructurePiece,
 * StructurePiecesBuilder.moveBelowSeaLevel). See ow_stronghold.h.
 */

#include <stdint.h>
#include <string.h>

#include "jrand.h"
#include "ow_stronghold.h"

const char *const sh_state_names[SH_STATE_COUNT] = {
  "minecraft:cave_air",
  "minecraft:stone_bricks",
  "minecraft:cracked_stone_bricks",
  "minecraft:mossy_stone_bricks",
  "minecraft:infested_stone_bricks",
  "minecraft:oak_door[facing=north,half=lower,hinge=left,open=false,powered=false]",
  "minecraft:oak_door[facing=north,half=lower,hinge=right,open=false,powered=false]",
  "minecraft:oak_door[facing=north,half=upper,hinge=left,open=false,powered=false]",
  "minecraft:oak_door[facing=north,half=upper,hinge=right,open=false,powered=false]",
  "minecraft:oak_door[facing=east,half=lower,hinge=left,open=false,powered=false]",
  "minecraft:oak_door[facing=east,half=lower,hinge=right,open=false,powered=false]",
  "minecraft:oak_door[facing=east,half=upper,hinge=left,open=false,powered=false]",
  "minecraft:oak_door[facing=east,half=upper,hinge=right,open=false,powered=false]",
  "minecraft:oak_door[facing=south,half=lower,hinge=left,open=false,powered=false]",
  "minecraft:oak_door[facing=south,half=lower,hinge=right,open=false,powered=false]",
  "minecraft:oak_door[facing=south,half=upper,hinge=left,open=false,powered=false]",
  "minecraft:oak_door[facing=south,half=upper,hinge=right,open=false,powered=false]",
  "minecraft:oak_door[facing=west,half=lower,hinge=left,open=false,powered=false]",
  "minecraft:oak_door[facing=west,half=lower,hinge=right,open=false,powered=false]",
  "minecraft:oak_door[facing=west,half=upper,hinge=left,open=false,powered=false]",
  "minecraft:oak_door[facing=west,half=upper,hinge=right,open=false,powered=false]",
  "minecraft:iron_door[facing=north,half=lower,hinge=left,open=false,powered=false]",
  "minecraft:iron_door[facing=north,half=lower,hinge=right,open=false,powered=false]",
  "minecraft:iron_door[facing=north,half=upper,hinge=left,open=false,powered=false]",
  "minecraft:iron_door[facing=north,half=upper,hinge=right,open=false,powered=false]",
  "minecraft:iron_door[facing=east,half=lower,hinge=left,open=false,powered=false]",
  "minecraft:iron_door[facing=east,half=lower,hinge=right,open=false,powered=false]",
  "minecraft:iron_door[facing=east,half=upper,hinge=left,open=false,powered=false]",
  "minecraft:iron_door[facing=east,half=upper,hinge=right,open=false,powered=false]",
  "minecraft:iron_door[facing=south,half=lower,hinge=left,open=false,powered=false]",
  "minecraft:iron_door[facing=south,half=lower,hinge=right,open=false,powered=false]",
  "minecraft:iron_door[facing=south,half=upper,hinge=left,open=false,powered=false]",
  "minecraft:iron_door[facing=south,half=upper,hinge=right,open=false,powered=false]",
  "minecraft:iron_door[facing=west,half=lower,hinge=left,open=false,powered=false]",
  "minecraft:iron_door[facing=west,half=lower,hinge=right,open=false,powered=false]",
  "minecraft:iron_door[facing=west,half=upper,hinge=left,open=false,powered=false]",
  "minecraft:iron_door[facing=west,half=upper,hinge=right,open=false,powered=false]",
  "minecraft:iron_bars[east=false,north=false,south=false,waterlogged=false,west=false]",
  "minecraft:iron_bars[east=false,north=true,south=false,waterlogged=false,west=false]",
  "minecraft:iron_bars[east=true,north=false,south=false,waterlogged=false,west=false]",
  "minecraft:iron_bars[east=true,north=true,south=false,waterlogged=false,west=false]",
  "minecraft:iron_bars[east=false,north=false,south=true,waterlogged=false,west=false]",
  "minecraft:iron_bars[east=false,north=true,south=true,waterlogged=false,west=false]",
  "minecraft:iron_bars[east=true,north=false,south=true,waterlogged=false,west=false]",
  "minecraft:iron_bars[east=true,north=true,south=true,waterlogged=false,west=false]",
  "minecraft:iron_bars[east=false,north=false,south=false,waterlogged=false,west=true]",
  "minecraft:iron_bars[east=false,north=true,south=false,waterlogged=false,west=true]",
  "minecraft:iron_bars[east=true,north=false,south=false,waterlogged=false,west=true]",
  "minecraft:iron_bars[east=true,north=true,south=false,waterlogged=false,west=true]",
  "minecraft:iron_bars[east=false,north=false,south=true,waterlogged=false,west=true]",
  "minecraft:iron_bars[east=false,north=true,south=true,waterlogged=false,west=true]",
  "minecraft:iron_bars[east=true,north=false,south=true,waterlogged=false,west=true]",
  "minecraft:iron_bars[east=true,north=true,south=true,waterlogged=false,west=true]",
  "minecraft:oak_fence[east=false,north=false,south=false,waterlogged=false,west=false]",
  "minecraft:oak_fence[east=false,north=true,south=false,waterlogged=false,west=false]",
  "minecraft:oak_fence[east=true,north=false,south=false,waterlogged=false,west=false]",
  "minecraft:oak_fence[east=true,north=true,south=false,waterlogged=false,west=false]",
  "minecraft:oak_fence[east=false,north=false,south=true,waterlogged=false,west=false]",
  "minecraft:oak_fence[east=false,north=true,south=true,waterlogged=false,west=false]",
  "minecraft:oak_fence[east=true,north=false,south=true,waterlogged=false,west=false]",
  "minecraft:oak_fence[east=true,north=true,south=true,waterlogged=false,west=false]",
  "minecraft:oak_fence[east=false,north=false,south=false,waterlogged=false,west=true]",
  "minecraft:oak_fence[east=false,north=true,south=false,waterlogged=false,west=true]",
  "minecraft:oak_fence[east=true,north=false,south=false,waterlogged=false,west=true]",
  "minecraft:oak_fence[east=true,north=true,south=false,waterlogged=false,west=true]",
  "minecraft:oak_fence[east=false,north=false,south=true,waterlogged=false,west=true]",
  "minecraft:oak_fence[east=false,north=true,south=true,waterlogged=false,west=true]",
  "minecraft:oak_fence[east=true,north=false,south=true,waterlogged=false,west=true]",
  "minecraft:oak_fence[east=true,north=true,south=true,waterlogged=false,west=true]",
  "minecraft:stone_button[face=wall,facing=north,powered=false]",
  "minecraft:stone_button[face=wall,facing=east,powered=false]",
  "minecraft:stone_button[face=wall,facing=south,powered=false]",
  "minecraft:stone_button[face=wall,facing=west,powered=false]",
  "minecraft:wall_torch[facing=north]",
  "minecraft:wall_torch[facing=east]",
  "minecraft:wall_torch[facing=south]",
  "minecraft:wall_torch[facing=west]",
  "minecraft:torch",
  "minecraft:smooth_stone_slab[type=bottom,waterlogged=false]",
  "minecraft:smooth_stone_slab[type=double,waterlogged=false]",
  "minecraft:stone_brick_slab[type=bottom,waterlogged=false]",
  "minecraft:cobblestone_stairs[facing=north,half=bottom,shape=straight,waterlogged=false]",
  "minecraft:cobblestone_stairs[facing=east,half=bottom,shape=straight,waterlogged=false]",
  "minecraft:cobblestone_stairs[facing=south,half=bottom,shape=straight,waterlogged=false]",
  "minecraft:cobblestone_stairs[facing=west,half=bottom,shape=straight,waterlogged=false]",
  "minecraft:stone_brick_stairs[facing=north,half=bottom,shape=straight,waterlogged=false]",
  "minecraft:stone_brick_stairs[facing=east,half=bottom,shape=straight,waterlogged=false]",
  "minecraft:stone_brick_stairs[facing=south,half=bottom,shape=straight,waterlogged=false]",
  "minecraft:stone_brick_stairs[facing=west,half=bottom,shape=straight,waterlogged=false]",
  "minecraft:cobblestone",
  "minecraft:water[level=0]",
  "minecraft:oak_planks",
  "minecraft:ladder[facing=north,waterlogged=false]",
  "minecraft:ladder[facing=east,waterlogged=false]",
  "minecraft:ladder[facing=south,waterlogged=false]",
  "minecraft:ladder[facing=west,waterlogged=false]",
  "minecraft:bookshelf",
  "minecraft:cobweb",
  "minecraft:lava[level=0]",
  "minecraft:end_portal_frame[eye=false,facing=north]",
  "minecraft:end_portal_frame[eye=true,facing=north]",
  "minecraft:end_portal_frame[eye=false,facing=east]",
  "minecraft:end_portal_frame[eye=true,facing=east]",
  "minecraft:end_portal_frame[eye=false,facing=south]",
  "minecraft:end_portal_frame[eye=true,facing=south]",
  "minecraft:end_portal_frame[eye=false,facing=west]",
  "minecraft:end_portal_frame[eye=true,facing=west]",
  "minecraft:end_portal",
  "minecraft:spawner",
  "minecraft:chest[facing=north,type=single,waterlogged=false]",
  "minecraft:chest[facing=east,type=single,waterlogged=false]",
  "minecraft:chest[facing=south,type=single,waterlogged=false]",
  "minecraft:chest[facing=west,type=single,waterlogged=false]",
};

/* ------------------------------------------------------------------------------------------ */
/* Piece geometry: the factories' BoundingBox.orientBox(x, y, z, offX, offY, 0, sx, sy, sz, dir) */

typedef struct { int8_t offX, offY; uint8_t sx, sy, sz; } SHDims;

static const SHDims sh_dims[SHT_COUNT] = {
  { -1, -1,  5,  5,  7 },  // Straight
  { -1, -1,  9,  5, 11 },  // PrisonHall
  { -1, -1,  5,  5,  5 },  // LeftTurn
  { -1, -1,  5,  5,  5 },  // RightTurn
  { -4, -1, 11,  7, 11 },  // RoomCrossing
  { -1, -7,  5, 11,  8 },  // StraightStairsDown
  { -1, -7,  5, 11,  5 },  // StairsDown
  { -4, -3, 10,  9, 11 },  // FiveCrossing
  { -1, -1,  5,  5,  7 },  // ChestCorridor
  { -4, -1, 14, 11, 15 },  // Library (tall; short: sy 6)
  { -4, -1, 11,  8, 16 },  // PortalRoom
  { -1, -1,  5,  5,  0 },  // FillerCorridor (sz: its length)
  {  0,  0,  5, 11,  5 },  // StartPiece: makeBoundingBox(x, 64, z, dir, 5, 11, 5)
};

#define PT(p) ((p)->tf & 15)
#define PO(p) (((p)->tf >> 4) & 3)
#define PDOOR(p) (((p)->tf >> 6) & 3)

typedef struct { int x0, y0, z0, x1, y1, z1; } SHBox;

static void pieceBox (const SHPiece *p, SHBox *b) {
  const SHDims *d = &sh_dims[PT(p)];
  int sy = d->sy, sz = d->sz;
  if (PT(p) == SHT_LIBRARY && !p->aux) sy = 6;
  if (PT(p) == SHT_FILLER_CORRIDOR) sz = p->aux;
  int ns = (PO(p) == SH_NORTH || PO(p) == SH_SOUTH);
  b->x0 = p->x; b->y0 = p->y; b->z0 = p->z;
  b->x1 = p->x + (ns ? d->sx : sz) - 1;
  b->y1 = p->y + sy - 1;
  b->z1 = p->z + (ns ? sz : d->sx) - 1;
}

static inline int boxesIntersect (const SHBox *a, const SHBox *b) {
  return a->x1 >= b->x0 && a->x0 <= b->x1 && a->z1 >= b->z0 && a->z0 <= b->z1 && a->y1 >= b->y0 && a->y0 <= b->y1;
}

static void orientBox (int x, int y, int z, int offX, int offY, int sx, int sy, int sz, int dir, SHBox *b) {
  b->y0 = y + offY; b->y1 = y + sy - 1 + offY;
  switch (dir) {
    case SH_NORTH: b->x0 = x + offX; b->z0 = z - sz + 1; b->x1 = x + sx - 1 + offX; b->z1 = z; break;
    case SH_WEST:  b->x0 = x - sz + 1; b->z0 = z + offX; b->x1 = x; b->z1 = z + sx - 1 + offX; break;
    case SH_EAST:  b->x0 = x; b->z0 = z + offX; b->x1 = x + sz - 1; b->z1 = z + sx - 1 + offX; break;
    default:       b->x0 = x + offX; b->z0 = z; b->x1 = x + sx - 1 + offX; b->z1 = z + sz - 1; break;
  }
}

/* ------------------------------------------------------------------------------------------ */
/* Assembly */

// Pending children at once: at most 64 over 200,000 random starts. If it's
// ever full, assembly stops adding pieces (deterministically, truncated).
#define SH_MAX_PENDING 96

typedef struct { uint8_t type, weight, max, count; } SHWeight;

// StrongholdPieces.STRONGHOLD_PIECE_WEIGHTS: PieceWeight(class, weight, maxPlaceCount);
// Library only below depth 4, PortalRoom only below depth 5
static const SHWeight sh_weights[11] = {
  { SHT_STRAIGHT, 40, 0, 0 },
  { SHT_PRISON_HALL, 5, 5, 0 },
  { SHT_LEFT_TURN, 20, 0, 0 },
  { SHT_RIGHT_TURN, 20, 0, 0 },
  { SHT_ROOM_CROSSING, 10, 6, 0 },
  { SHT_STRAIGHT_STAIRS_DOWN, 5, 5, 0 },
  { SHT_STAIRS_DOWN, 5, 5, 0 },
  { SHT_FIVE_CROSSING, 5, 4, 0 },
  { SHT_CHEST_CORRIDOR, 5, 4, 0 },
  { SHT_LIBRARY, 10, 2, 0 },
  { SHT_PORTAL_ROOM, 20, 1, 0 },
};

typedef struct {
  SHStronghold *s;
  JRand r;
  SHWeight w[11];
  uint8_t nw;
  int prev;              // StartPiece.previousPiece (weight type), -1 = null
  int imposed;           // StrongholdPieces.imposedPiece, -1 = null
  int total;             // StrongholdPieces.totalWeight
  int sx0, sz0;          // the start piece's box minX / minZ
  uint16_t npend;
  uint16_t pend[SH_MAX_PENDING];  // StartPiece.pendingChildren (index | genDepth << 9)
} SHAsm;

typedef struct { SHBox b; uint8_t type, dir, door, aux; } SHCand;

// StructurePieceAccessor.findCollisionPiece: the first piece whose box intersects b
static int findCollision (const SHAsm *a, const SHBox *b) {
  const SHStronghold *s = a->s;
  for (int i = 0; i < s->n; i++) {
    SHBox q; pieceBox(&s->p[i], &q);
    if (boxesIntersect(&q, b)) return i;
  }
  return -1;
}

// StrongholdPiece.isOkBox(box) && findCollisionPiece(box) == null
static int boxFree (const SHAsm *a, const SHBox *b) {
  return b->y0 > 10 && findCollision(a, b) < 0;
}

// StrongholdPiece.randomSmallDoor
static int randomDoor (SHAsm *a) {
  switch (jrNextInt(&a->r, 5)) {
    case 2: return 1;   // WOOD_DOOR
    case 3: return 2;   // GRATES
    case 4: return 3;   // IRON_DOOR
    default: return 0;  // OPENING
  }
}

// <Piece>.createPiece: box, isOkBox, collision, then the constructor's random draws
static int createPiece (SHAsm *a, int type, int x, int y, int z, int dir, SHCand *c) {
  const SHDims *d = &sh_dims[type];
  if (a->s->n >= SH_MAX_PIECES) { a->s->truncated = 1; return 0; }
  c->type = (uint8_t)type; c->dir = (uint8_t)dir; c->door = 0; c->aux = 0;
  orientBox(x, y, z, d->offX, d->offY, d->sx, d->sy, d->sz, dir, &c->b);
  if (type == SHT_LIBRARY) {
    c->aux = 1;
    if (!boxFree(a, &c->b)) {
      orientBox(x, y, z, d->offX, d->offY, d->sx, 6, d->sz, dir, &c->b);
      c->aux = 0;
      if (!boxFree(a, &c->b)) return 0;
    }
  } else if (!boxFree(a, &c->b)) return 0;
  if (type == SHT_PORTAL_ROOM) return 1;   // no random, entry door left as OPENING
  c->door = (uint8_t)randomDoor(a);
  switch (type) {
    case SHT_STRAIGHT:
      c->aux = (uint8_t)(jrNextInt(&a->r, 2) == 0);
      c->aux |= (uint8_t)((jrNextInt(&a->r, 2) == 0) << 1);
      break;
    case SHT_ROOM_CROSSING: c->aux = (uint8_t)jrNextInt(&a->r, 5); break;
    case SHT_FIVE_CROSSING:
      c->aux = (uint8_t)jrNextBool(&a->r);
      c->aux |= (uint8_t)(jrNextBool(&a->r) << 1);
      c->aux |= (uint8_t)(jrNextBool(&a->r) << 2);
      c->aux |= (uint8_t)((jrNextInt(&a->r, 3) > 0) << 3);
      break;
    default: break;
  }
  return 1;
}

// StrongholdPieces.updatePieceWeight
static int updateWeights (SHAsm *a) {
  int any = 0;
  a->total = 0;
  for (int i = 0; i < a->nw; i++) {
    const SHWeight *w = &a->w[i];
    if (w->max > 0 && w->count < w->max) any = 1;
    a->total += w->weight;
  }
  return any;
}

// PieceWeight.doPlace(depth)
static int doPlace (const SHWeight *w, int depth) {
  if (!(w->max == 0 || w->count < w->max)) return 0;
  if (w->type == SHT_LIBRARY) return depth > 4;
  if (w->type == SHT_PORTAL_ROOM) return depth > 5;
  return 1;
}

// FillerCorridor.findPieceBox: the length that fits before the piece it runs into (0: none)
static int fillerLength (SHAsm *a, int x, int y, int z, int dir) {
  SHBox b, q;
  orientBox(x, y, z, -1, -1, 5, 5, 4, dir, &b);
  int k = findCollision(a, &b);
  if (k < 0) return 0;
  pieceBox(&a->s->p[k], &q);
  if (q.y0 != b.y0) return 0;
  for (int i = 2; i >= 1; i--) {
    orientBox(x, y, z, -1, -1, 5, 5, i, dir, &b);
    if (!boxesIntersect(&q, &b)) return i + 1;
  }
  return 0;
}

// StrongholdPieces.generatePieceFromSmallDoor
static int generatePiece (SHAsm *a, int x, int y, int z, int dir, int depth, SHCand *c) {
  if (!updateWeights(a)) return 0;
  if (a->imposed >= 0) {
    int t = a->imposed;
    a->imposed = -1;
    if (createPiece(a, t, x, y, z, dir, c)) return 1;
  }
  for (int tries = 0; tries < 5; tries++) {
    int k = jrNextInt(&a->r, a->total);
    for (int i = 0; i < a->nw; i++) {
      SHWeight *w = &a->w[i];
      k -= w->weight;
      if (k >= 0) continue;
      if (!doPlace(w, depth) || w->type == a->prev) break;
      if (createPiece(a, w->type, x, y, z, dir, c)) {
        w->count++;
        a->prev = w->type;
        if (!(w->max == 0 || w->count < w->max)) {   // list.remove(weight)
          memmove(w, w + 1, (size_t)(a->nw - i - 1) * sizeof(SHWeight));
          a->nw--;
        }
        return 1;
      }
    }
  }
  if (a->s->n >= SH_MAX_PIECES) { a->s->truncated = 1; return 0; }
  int len = fillerLength(a, x, y, z, dir);
  if (!len) return 0;
  orientBox(x, y, z, -1, -1, 5, 5, len, dir, &c->b);
  if (c->b.y0 <= 1) return 0;
  c->type = SHT_FILLER_CORRIDOR; c->dir = (uint8_t)dir; c->door = 0; c->aux = (uint8_t)len;
  return 1;
}

static int addPiece (SHAsm *a, const SHCand *c, int depth) {
  SHStronghold *s = a->s;
  if (s->n >= SH_MAX_PIECES) { s->truncated = 1; return -1; }
  SHPiece *p = &s->p[s->n];
  p->x = (int16_t)c->b.x0; p->y = (int16_t)c->b.y0; p->z = (int16_t)c->b.z0;
  p->tf = (uint8_t)(c->type | c->dir << 4 | c->door << 6);
  p->aux = c->aux;
  (void)depth;
  return s->n++;
}

// Pending children carry their genDepth: piece index | depth << 9
typedef struct { SHAsm a; int depth; } SHAsmD;

// StrongholdPieces.generateAndAddPiece (depth = the parent's genDepth)
static void generateAndAdd (SHAsmD *A, int x, int y, int z, int dir, int depth) {
  SHAsm *a = &A->a;
  SHCand c;
  if (depth > 50) return;
  if (a->npend >= SH_MAX_PENDING) { a->s->truncated = 1; return; }
  if ((x - a->sx0 < 0 ? a->sx0 - x : x - a->sx0) > 112 || (z - a->sz0 < 0 ? a->sz0 - z : z - a->sz0) > 112) return;
  if (generatePiece(a, x, y, z, dir, depth + 1, &c)) {
    int i = addPiece(a, &c, depth + 1);
    if (i >= 0) {
      if (c.type == SHT_PORTAL_ROOM && a->s->portal == 0xFFFF) a->s->portal = (uint16_t)i;
      a->pend[a->npend++] = (uint16_t)(i | (depth + 1) << 9);
    }
  }
}

// generateSmallDoorChildForward / Left / Right
static void childForward (SHAsmD *A, int i, int offX, int offY) {
  const SHPiece *p = &A->a.s->p[i];
  SHBox b; pieceBox(p, &b);
  int d = A->depth, o = PO(p);
  switch (o) {
    case SH_NORTH: generateAndAdd(A, b.x0 + offX, b.y0 + offY, b.z0 - 1, o, d); break;
    case SH_SOUTH: generateAndAdd(A, b.x0 + offX, b.y0 + offY, b.z1 + 1, o, d); break;
    case SH_WEST:  generateAndAdd(A, b.x0 - 1, b.y0 + offY, b.z0 + offX, o, d); break;
    default:       generateAndAdd(A, b.x1 + 1, b.y0 + offY, b.z0 + offX, o, d); break;
  }
}
static void childLeft (SHAsmD *A, int i, int offY, int offXZ) {
  const SHPiece *p = &A->a.s->p[i];
  SHBox b; pieceBox(p, &b);
  int d = A->depth, o = PO(p);
  if (o == SH_NORTH || o == SH_SOUTH) generateAndAdd(A, b.x0 - 1, b.y0 + offY, b.z0 + offXZ, SH_WEST, d);
  else generateAndAdd(A, b.x0 + offXZ, b.y0 + offY, b.z0 - 1, SH_NORTH, d);
}
static void childRight (SHAsmD *A, int i, int offY, int offXZ) {
  const SHPiece *p = &A->a.s->p[i];
  SHBox b; pieceBox(p, &b);
  int d = A->depth, o = PO(p);
  if (o == SH_NORTH || o == SH_SOUTH) generateAndAdd(A, b.x1 + 1, b.y0 + offY, b.z0 + offXZ, SH_EAST, d);
  else generateAndAdd(A, b.x0 + offXZ, b.y0 + offY, b.z1 + 1, SH_SOUTH, d);
}

// <Piece>.addChildren
static void addChildren (SHAsmD *A, int i) {
  const SHPiece *p = &A->a.s->p[i];
  int o = PO(p), aux = p->aux;
  switch (PT(p)) {
    case SHT_START:
      A->a.imposed = SHT_FIVE_CROSSING;
      childForward(A, i, 1, 1);
      break;
    case SHT_STRAIGHT:
      childForward(A, i, 1, 1);
      if (aux & 1) childLeft(A, i, 1, 2);
      if (aux & 2) childRight(A, i, 1, 2);
      break;
    case SHT_PRISON_HALL:
    case SHT_STRAIGHT_STAIRS_DOWN:
    case SHT_STAIRS_DOWN:
    case SHT_CHEST_CORRIDOR:
      childForward(A, i, 1, 1);
      break;
    case SHT_LEFT_TURN:
      if (o == SH_NORTH || o == SH_EAST) childLeft(A, i, 1, 1); else childRight(A, i, 1, 1);
      break;
    case SHT_RIGHT_TURN:
      if (o == SH_NORTH || o == SH_EAST) childRight(A, i, 1, 1); else childLeft(A, i, 1, 1);
      break;
    case SHT_ROOM_CROSSING:
      childForward(A, i, 4, 1);
      childLeft(A, i, 1, 4);
      childRight(A, i, 1, 4);
      break;
    case SHT_FIVE_CROSSING: {
      int lo = 3, hi = 5;
      if (o == SH_WEST || o == SH_NORTH) { lo = 8 - lo; hi = 8 - hi; }
      childForward(A, i, 5, 1);
      if (aux & 1) childLeft(A, i, lo, 1);
      if (aux & 2) childLeft(A, i, hi, 7);
      if (aux & 4) childRight(A, i, lo, 1);
      if (aux & 8) childRight(A, i, hi, 7);
      break;
    }
    default: break;   // Library, PortalRoom (sets portalRoomPiece), FillerCorridor
  }
}

// One generatePieces attempt; returns 1 if it placed a portal room
static int attempt (SHAsmD *A, int64_t seed, int chunkX, int chunkZ, int minY) {
  SHAsm *a = &A->a;
  SHStronghold *s = a->s;
  jrLargeFeatureSeed(&a->r, seed, chunkX, chunkZ);
  // StrongholdPieces.resetPieces
  memcpy(a->w, sh_weights, sizeof sh_weights); a->nw = 11;
  a->imposed = -1; a->prev = -1; a->npend = 0;
  s->n = 0; s->truncated = 0; s->portal = 0xFFFF;
  // StartPiece(random, x, z): getRandomHorizontalDirection, then the StairsDown box at y 64
  int dir = jrNextInt(&a->r, 4);
  SHPiece *st = &s->p[0];
  st->x = (int16_t)(chunkX * 16 + 2); st->y = 64; st->z = (int16_t)(chunkZ * 16 + 2);
  st->tf = (uint8_t)(SHT_START | dir << 4); st->aux = 0;
  s->n = 1; A->depth = 0;
  a->sx0 = st->x; a->sz0 = st->z;
  addChildren(A, 0);
  while (a->npend > 0) {
    int k = jrNextInt(&a->r, a->npend);
    int i = a->pend[k] & 511;
    A->depth = a->pend[k] >> 9;
    memmove(&a->pend[k], &a->pend[k + 1], (size_t)(a->npend - k - 1) * sizeof(uint16_t));
    a->npend--;
    addChildren(A, i);
  }
  // StructurePiecesBuilder.moveBelowSeaLevel(seaLevel 63, minY, random, 10)
  SHBox bb; pieceBox(&s->p[0], &bb);
  for (int i = 1; i < s->n; i++) {
    SHBox q; pieceBox(&s->p[i], &q);
    if (q.x0 < bb.x0) bb.x0 = q.x0;
    if (q.y0 < bb.y0) bb.y0 = q.y0;
    if (q.z0 < bb.z0) bb.z0 = q.z0;
    if (q.x1 > bb.x1) bb.x1 = q.x1;
    if (q.y1 > bb.y1) bb.y1 = q.y1;
    if (q.z1 > bb.z1) bb.z1 = q.z1;
  }
  int top = 63 - 10;
  int j = (bb.y1 - bb.y0 + 1) + minY + 1;
  if (j < top) j += jrNextInt(&a->r, top - j);
  int dy = j - bb.y1;
  for (int i = 0; i < s->n; i++) s->p[i].y = (int16_t)(s->p[i].y + dy);
  s->bb[0] = (int16_t)bb.x0; s->bb[1] = (int16_t)(bb.y0 + dy); s->bb[2] = (int16_t)bb.z0;
  s->bb[3] = (int16_t)bb.x1; s->bb[4] = (int16_t)(bb.y1 + dy); s->bb[5] = (int16_t)bb.z1;
  return s->portal != 0xFFFF;
}

void shAssemble (int64_t seed, int chunkX, int chunkZ, int minY, SHStronghold *s) {
  SHAsmD A;
  A.a.s = s;
  s->salt = (int32_t)(uint32_t)((uint64_t)seed ^ ((uint64_t)seed >> 32) ^ ((uint32_t)chunkX * 73856093u) ^ ((uint32_t)chunkZ * 19349663u));
  for (int i = 0; i < 64; i++) {
    s->attempts = (uint8_t)(i + 1);
    if (attempt(&A, (int64_t)((uint64_t)seed + (uint64_t)i), chunkX, chunkZ, minY)) return;
  }
}

void shPieceBox (const SHStronghold *s, int i, int32_t box[6]) {
  SHBox b; pieceBox(&s->p[i], &b);
  box[0] = b.x0; box[1] = b.y0; box[2] = b.z0; box[3] = b.x1; box[4] = b.y1; box[5] = b.z1;
}

void shBoundingBox (const SHStronghold *s, int32_t box[6]) {
  for (int i = 0; i < 6; i++) box[i] = s->bb[i];
}

int shInsidePiece (const SHStronghold *s, int x, int y, int z) {
  if (x < s->bb[0] || x > s->bb[3] || z < s->bb[2] || z > s->bb[5] || y < s->bb[1] || y > s->bb[4]) return 0;
  for (int i = 0; i < s->n; i++) {
    SHBox b; pieceBox(&s->p[i], &b);
    if (x >= b.x0 && x <= b.x1 && y >= b.y0 && y <= b.y1 && z >= b.z0 && z <= b.z1) return 1;
  }
  return 0;
}
_Static_assert(SH_MAX_PIECES < 512, "pending entries pack the index in 9 bits");

/* ------------------------------------------------------------------------------------------ */
/* Rendering: each piece's postProcess */

// Direction under the piece's mirror + rotation (setOrientation): NORTH none/none,
// SOUTH LEFT_RIGHT/none, WEST LEFT_RIGHT/CLOCKWISE_90, EAST none/CLOCKWISE_90.
static const uint8_t sh_dir_xform[4][4] = {
  { 0, 1, 2, 3 },   // NORTH
  { 1, 2, 3, 0 },   // EAST
  { 2, 1, 0, 3 },   // SOUTH
  { 3, 2, 1, 0 },   // WEST
};

// BlockState.mirror(mirror).rotate(rotation) for the states the pieces place
static uint8_t xformState (int s, int o) {
  const uint8_t *x = sh_dir_xform[o];
  if (s >= SH_OAK_DOOR && s < SH_IRON_BARS) {
    // DoorBlock.mirror also flips the hinge (LEFT_RIGHT for SOUTH and WEST)
    int base = s < SH_IRON_DOOR ? SH_OAK_DOOR : SH_IRON_DOOR, k = s - base;
    int hinge = (k & 1) ^ (o == SH_SOUTH || o == SH_WEST);
    return (uint8_t)(base + x[k >> 2] * 4 + (k & 2) + hinge);
  }
  if (s >= SH_IRON_BARS && s < SH_STONE_BUTTON) {
    int base = s < SH_OAK_FENCE ? SH_IRON_BARS : SH_OAK_FENCE, m = s - base, r = 0;
    for (int d = 0; d < 4; d++) if (m >> d & 1) r |= 1 << x[d];
    return (uint8_t)(base + r);
  }
  if (s >= SH_STONE_BUTTON && s < SH_TORCH) {   // buttons, wall torches
    int k = s - SH_STONE_BUTTON;
    return (uint8_t)(SH_STONE_BUTTON + (k & ~3) + x[k & 3]);
  }
  if (s >= SH_COBBLESTONE_STAIRS && s < SH_COBBLESTONE) {
    int k = s - SH_COBBLESTONE_STAIRS;
    return (uint8_t)(SH_COBBLESTONE_STAIRS + (k & ~3) + x[k & 3]);
  }
  if (s >= SH_LADDER && s < SH_BOOKSHELF) return (uint8_t)(SH_LADDER + x[s - SH_LADDER]);
  if (s >= SH_END_PORTAL_FRAME && s < SH_END_PORTAL) {
    int k = s - SH_END_PORTAL_FRAME;
    return (uint8_t)(SH_END_PORTAL_FRAME + x[k >> 1] * 2 + (k & 1));
  }
  return (uint8_t)s;
}

typedef struct {
  const SHStronghold *s;
  SHBox pb;     // piece box (world)
  int o;
  SHBox clip;
  SHPutFn put; void *ctx;
  uint8_t raw;  // shBlockAt: no post-processing of bars / fences, no chest facing
} SHRen;

static inline int worldX (const SHRen *R, int x, int z) {
  switch (R->o) {
    case SH_WEST: return R->pb.x1 - z;
    case SH_EAST: return R->pb.x0 + z;
    default: return R->pb.x0 + x;
  }
}
static inline int worldZ (const SHRen *R, int x, int z) {
  switch (R->o) {
    case SH_NORTH: return R->pb.z1 - z;
    case SH_SOUTH: return R->pb.z0 + z;
    default: return R->pb.z0 + x;
  }
}
// Vanilla runs a piece's postProcess only for the chunks its box touches, and clips the writes to
// that chunk: a write just outside the box (iron door buttons) only lands if its chunk column also
// holds part of the box
static inline int inClip (const SHRen *R, int x, int y, int z) {
  return x >= R->clip.x0 && x <= R->clip.x1 && y >= R->clip.y0 && y <= R->clip.y1 && z >= R->clip.z0 && z <= R->clip.z1 &&
         (x | 15) >= R->pb.x0 && (x & ~15) <= R->pb.x1 && (z | 15) >= R->pb.z0 && (z & ~15) <= R->pb.z1;
}

// A random number in [0, 2^24) for a postProcess random draw at a world position (stands in for
// the per-chunk decoration random: see ow_stronghold.h)
static uint32_t rnd24 (const SHStronghold *s, int x, int y, int z, uint32_t tag) {
  uint32_t h = (uint32_t)x * 0x9E3779B1u ^ (uint32_t)y * 0x85EBCA77u ^ (uint32_t)z * 0xC2B2AE3Du ^ (uint32_t)s->salt ^ tag * 0x27D4EB2Fu;
  h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
  return h >> 8;
}
// Thresholds for nextFloat() < p: ceil(p_f32 * 2^24)
#define P24_007 1174406u     // 0.07f
#define P24_01  1677722u     // 0.1f
#define P24_02  3355444u     // 0.2f
#define P24_05  8388608u     // 0.5f
#define P24_055 9227469u     // 0.55f
#define P24_09  15099494u    // 0.9f

static void postConnections (const SHRen *R, int x, int y, int z, uint8_t *st);
static uint8_t chestFacing (const SHStronghold *s, int x, int y, int z);

static void putWorld (const SHRen *R, int x, int y, int z, uint8_t st, uint8_t ifSolid) {
  if (!inClip(R, x, y, z)) return;
  if (!R->raw && st >= SH_IRON_BARS && st < SH_STONE_BUTTON) postConnections(R, x, y, z, &st);
  R->put(R->ctx, x, y, z, st, ifSolid);
}

// StructurePiece.placeBlock
static void place (const SHRen *R, int x, int y, int z, int st) {
  putWorld(R, worldX(R, x, z), R->pb.y0 + y, worldZ(R, x, z), xformState(st, R->o), 0);
}

// generateBox(level, box, x0, y0, z0, x1, y1, z1, edge, inner, false)
static void box (const SHRen *R, int x0, int y0, int z0, int x1, int y1, int z1, int edge, int inner) {
  uint8_t e = xformState(edge, R->o), in = xformState(inner, R->o);
  for (int y = y0; y <= y1; y++)
    for (int x = x0; x <= x1; x++)
      for (int z = z0; z <= z1; z++) {
        int ed = y == y0 || y == y1 || x == x0 || x == x1 || z == z0 || z == z1;
        putWorld(R, worldX(R, x, z), R->pb.y0 + y, worldZ(R, x, z), ed ? e : in, 0);
      }
}

// generateBox(level, box, x0, y0, z0, x1, y1, z1, alwaysReplace, random, SMOOTH_STONE_SELECTOR):
// edges are stone bricks (20% cracked, 30% mossy, 5% infested), the inside cave air
static void selBox (const SHRen *R, int x0, int y0, int z0, int x1, int y1, int z1, int ifSolid) {
  for (int y = y0; y <= y1; y++)
    for (int x = x0; x <= x1; x++)
      for (int z = z0; z <= z1; z++) {
        int wx = worldX(R, x, z), wy = R->pb.y0 + y, wz = worldZ(R, x, z);
        if (!inClip(R, wx, wy, wz)) continue;
        uint8_t st = SH_CAVE_AIR;
        if (y == y0 || y == y1 || x == x0 || x == x1 || z == z0 || z == z1) {
          uint32_t f = rnd24(R->s, wx, wy, wz, 1);
          st = f < P24_02 ? SH_CRACKED_STONE_BRICKS : f < P24_05 ? SH_MOSSY_STONE_BRICKS
             : f < P24_055 ? SH_INFESTED_STONE_BRICKS : SH_STONE_BRICKS;
        }
        R->put(R->ctx, wx, wy, wz, st, (uint8_t)ifSolid);
      }
}

// generateMaybeBox(level, box, random, chance, ..., block, block, false, false)
static void maybeBox (const SHRen *R, uint32_t p24, int x0, int y0, int z0, int x1, int y1, int z1, int st) {
  for (int y = y0; y <= y1; y++)
    for (int x = x0; x <= x1; x++)
      for (int z = z0; z <= z1; z++) {
        int wx = worldX(R, x, z), wy = R->pb.y0 + y, wz = worldZ(R, x, z);
        if (rnd24(R->s, wx, wy, wz, 2) < p24) putWorld(R, wx, wy, wz, (uint8_t)st, 0);
      }
}

// maybeGenerateBlock(level, box, random, chance, x, y, z, state)
static void maybePlace (const SHRen *R, uint32_t p24, int x, int y, int z, int st) {
  int wx = worldX(R, x, z), wy = R->pb.y0 + y, wz = worldZ(R, x, z);
  if (rnd24(R->s, wx, wy, wz, 3) < p24) putWorld(R, wx, wy, wz, xformState(st, R->o), 0);
}

// StructurePiece.createChest (reorient picks the facing)
static void chest (const SHRen *R, int x, int y, int z) {
  int wx = worldX(R, x, z), wy = R->pb.y0 + y, wz = worldZ(R, x, z);
  if (!inClip(R, wx, wy, wz)) return;
  R->put(R->ctx, wx, wy, wz, (uint8_t)(SH_CHEST + (R->raw ? 0 : chestFacing(R->s, wx, wy, wz))), 0);
}

#define DOOR(f, upper) (SH_OAK_DOOR + (f) * 4 + (upper) * 2)
#define IDOOR(f, upper) (SH_IRON_DOOR + (f) * 4 + (upper) * 2)
#define BARS(m) (SH_IRON_BARS + (m))
#define FENCE(m) (SH_OAK_FENCE + (m))
#define N_ SH_CONN_N
#define E_ SH_CONN_E
#define S_ SH_CONN_S
#define W_ SH_CONN_W

// StrongholdPiece.generateSmallDoor
static void smallDoor (const SHRen *R, int type, int x, int y, int z) {
  switch (type) {
    case 0:   // OPENING
      box(R, x, y, z, x + 2, y + 2, z, SH_CAVE_AIR, SH_CAVE_AIR);
      break;
    case 1:   // WOOD_DOOR
    case 3:   // IRON_DOOR
      place(R, x, y, z, SH_STONE_BRICKS);
      place(R, x, y + 1, z, SH_STONE_BRICKS);
      place(R, x, y + 2, z, SH_STONE_BRICKS);
      place(R, x + 1, y + 2, z, SH_STONE_BRICKS);
      place(R, x + 2, y + 2, z, SH_STONE_BRICKS);
      place(R, x + 2, y + 1, z, SH_STONE_BRICKS);
      place(R, x + 2, y, z, SH_STONE_BRICKS);
      if (type == 1) {
        place(R, x + 1, y, z, DOOR(SH_NORTH, 0));
        place(R, x + 1, y + 1, z, DOOR(SH_NORTH, 1));
      } else {
        place(R, x + 1, y, z, IDOOR(SH_NORTH, 0));
        place(R, x + 1, y + 1, z, IDOOR(SH_NORTH, 1));
        place(R, x + 2, y + 1, z + 1, SH_STONE_BUTTON + SH_NORTH);
        place(R, x + 2, y + 1, z - 1, SH_STONE_BUTTON + SH_SOUTH);
      }
      break;
    default:  // GRATES
      place(R, x + 1, y, z, SH_CAVE_AIR);
      place(R, x + 1, y + 1, z, SH_CAVE_AIR);
      place(R, x, y, z, BARS(W_));
      place(R, x, y + 1, z, BARS(W_));
      place(R, x, y + 2, z, BARS(E_ | W_));
      place(R, x + 1, y + 2, z, BARS(E_ | W_));
      place(R, x + 2, y + 2, z, BARS(E_ | W_));
      place(R, x + 2, y + 1, z, BARS(E_));
      place(R, x + 2, y, z, BARS(E_));
      break;
  }
}

static void renderStraight (const SHRen *R, const SHPiece *p) {
  selBox(R, 0, 0, 0, 4, 4, 6, 1);
  smallDoor(R, PDOOR(p), 1, 1, 0);
  smallDoor(R, 0, 1, 1, 6);
  maybePlace(R, P24_01, 1, 2, 1, SH_WALL_TORCH + SH_EAST);
  maybePlace(R, P24_01, 3, 2, 1, SH_WALL_TORCH + SH_WEST);
  maybePlace(R, P24_01, 1, 2, 5, SH_WALL_TORCH + SH_EAST);
  maybePlace(R, P24_01, 3, 2, 5, SH_WALL_TORCH + SH_WEST);
  if (p->aux & 1) box(R, 0, 1, 2, 0, 3, 4, SH_CAVE_AIR, SH_CAVE_AIR);
  if (p->aux & 2) box(R, 4, 1, 2, 4, 3, 4, SH_CAVE_AIR, SH_CAVE_AIR);
}

static void renderPrisonHall (const SHRen *R, const SHPiece *p) {
  selBox(R, 0, 0, 0, 8, 4, 10, 1);
  smallDoor(R, PDOOR(p), 1, 1, 0);
  box(R, 1, 1, 10, 3, 3, 10, SH_CAVE_AIR, SH_CAVE_AIR);
  selBox(R, 4, 1, 1, 4, 3, 1, 0);
  selBox(R, 4, 1, 3, 4, 3, 3, 0);
  selBox(R, 4, 1, 7, 4, 3, 7, 0);
  selBox(R, 4, 1, 9, 4, 3, 9, 0);
  for (int y = 1; y <= 3; y++) {
    place(R, 4, y, 4, BARS(N_ | S_));
    place(R, 4, y, 5, BARS(N_ | S_ | E_));
    place(R, 4, y, 6, BARS(N_ | S_));
    place(R, 5, y, 5, BARS(E_ | W_));
    place(R, 6, y, 5, BARS(E_ | W_));
    place(R, 7, y, 5, BARS(E_ | W_));
  }
  place(R, 4, 3, 2, BARS(N_ | S_));
  place(R, 4, 3, 8, BARS(N_ | S_));
  place(R, 4, 1, 2, IDOOR(SH_WEST, 0));
  place(R, 4, 2, 2, IDOOR(SH_WEST, 1));
  place(R, 4, 1, 8, IDOOR(SH_WEST, 0));
  place(R, 4, 2, 8, IDOOR(SH_WEST, 1));
}

static void renderTurn (const SHRen *R, const SHPiece *p, int left) {
  selBox(R, 0, 0, 0, 4, 4, 4, 1);
  smallDoor(R, PDOOR(p), 1, 1, 0);
  int ne = R->o == SH_NORTH || R->o == SH_EAST;
  if (ne == left) box(R, 0, 1, 1, 0, 3, 3, SH_CAVE_AIR, SH_CAVE_AIR);
  else box(R, 4, 1, 1, 4, 3, 3, SH_CAVE_AIR, SH_CAVE_AIR);
}

static void renderRoomCrossing (const SHRen *R, const SHPiece *p) {
  selBox(R, 0, 0, 0, 10, 6, 10, 1);
  smallDoor(R, PDOOR(p), 4, 1, 0);
  box(R, 4, 1, 10, 6, 3, 10, SH_CAVE_AIR, SH_CAVE_AIR);
  box(R, 0, 1, 4, 0, 3, 6, SH_CAVE_AIR, SH_CAVE_AIR);
  box(R, 10, 1, 4, 10, 3, 6, SH_CAVE_AIR, SH_CAVE_AIR);
  switch (p->aux) {
    case 0:
      place(R, 5, 1, 5, SH_STONE_BRICKS);
      place(R, 5, 2, 5, SH_STONE_BRICKS);
      place(R, 5, 3, 5, SH_STONE_BRICKS);
      place(R, 4, 3, 5, SH_WALL_TORCH + SH_WEST);
      place(R, 6, 3, 5, SH_WALL_TORCH + SH_EAST);
      place(R, 5, 3, 4, SH_WALL_TORCH + SH_SOUTH);
      place(R, 5, 3, 6, SH_WALL_TORCH + SH_NORTH);
      place(R, 4, 1, 4, SH_SMOOTH_STONE_SLAB);
      place(R, 4, 1, 5, SH_SMOOTH_STONE_SLAB);
      place(R, 4, 1, 6, SH_SMOOTH_STONE_SLAB);
      place(R, 6, 1, 4, SH_SMOOTH_STONE_SLAB);
      place(R, 6, 1, 5, SH_SMOOTH_STONE_SLAB);
      place(R, 6, 1, 6, SH_SMOOTH_STONE_SLAB);
      place(R, 5, 1, 4, SH_SMOOTH_STONE_SLAB);
      place(R, 5, 1, 6, SH_SMOOTH_STONE_SLAB);
      break;
    case 1:
      for (int i = 0; i < 5; i++) {
        place(R, 3, 1, 3 + i, SH_STONE_BRICKS);
        place(R, 7, 1, 3 + i, SH_STONE_BRICKS);
        place(R, 3 + i, 1, 3, SH_STONE_BRICKS);
        place(R, 3 + i, 1, 7, SH_STONE_BRICKS);
      }
      place(R, 5, 1, 5, SH_STONE_BRICKS);
      place(R, 5, 2, 5, SH_STONE_BRICKS);
      place(R, 5, 3, 5, SH_STONE_BRICKS);
      place(R, 5, 4, 5, SH_WATER);
      break;
    case 2:
      for (int z = 1; z <= 9; z++) {
        place(R, 1, 3, z, SH_COBBLESTONE);
        place(R, 9, 3, z, SH_COBBLESTONE);
      }
      for (int x = 1; x <= 9; x++) {
        place(R, x, 3, 1, SH_COBBLESTONE);
        place(R, x, 3, 9, SH_COBBLESTONE);
      }
      place(R, 5, 1, 4, SH_COBBLESTONE);
      place(R, 5, 1, 6, SH_COBBLESTONE);
      place(R, 5, 3, 4, SH_COBBLESTONE);
      place(R, 5, 3, 6, SH_COBBLESTONE);
      place(R, 4, 1, 5, SH_COBBLESTONE);
      place(R, 6, 1, 5, SH_COBBLESTONE);
      place(R, 4, 3, 5, SH_COBBLESTONE);
      place(R, 6, 3, 5, SH_COBBLESTONE);
      for (int y = 1; y <= 3; y++) {
        place(R, 4, y, 4, SH_COBBLESTONE);
        place(R, 6, y, 4, SH_COBBLESTONE);
        place(R, 4, y, 6, SH_COBBLESTONE);
        place(R, 6, y, 6, SH_COBBLESTONE);
      }
      place(R, 5, 3, 5, SH_WALL_TORCH + SH_NORTH);
      for (int z = 2; z <= 8; z++) {
        place(R, 2, 3, z, SH_OAK_PLANKS);
        place(R, 3, 3, z, SH_OAK_PLANKS);
        if (z <= 3 || z >= 7) {
          place(R, 4, 3, z, SH_OAK_PLANKS);
          place(R, 5, 3, z, SH_OAK_PLANKS);
          place(R, 6, 3, z, SH_OAK_PLANKS);
        }
        place(R, 7, 3, z, SH_OAK_PLANKS);
        place(R, 8, 3, z, SH_OAK_PLANKS);
      }
      place(R, 9, 1, 3, SH_LADDER + SH_WEST);
      place(R, 9, 2, 3, SH_LADDER + SH_WEST);
      place(R, 9, 3, 3, SH_LADDER + SH_WEST);
      chest(R, 3, 4, 8);
      break;
    default: break;
  }
}

static void renderStraightStairsDown (const SHRen *R, const SHPiece *p) {
  selBox(R, 0, 0, 0, 4, 10, 7, 1);
  smallDoor(R, PDOOR(p), 1, 7, 0);
  smallDoor(R, 0, 1, 1, 7);
  for (int i = 0; i < 6; i++) {
    place(R, 1, 6 - i, 1 + i, SH_COBBLESTONE_STAIRS + SH_SOUTH);
    place(R, 2, 6 - i, 1 + i, SH_COBBLESTONE_STAIRS + SH_SOUTH);
    place(R, 3, 6 - i, 1 + i, SH_COBBLESTONE_STAIRS + SH_SOUTH);
    if (i < 5) {
      place(R, 1, 5 - i, 1 + i, SH_STONE_BRICKS);
      place(R, 2, 5 - i, 1 + i, SH_STONE_BRICKS);
      place(R, 3, 5 - i, 1 + i, SH_STONE_BRICKS);
    }
  }
}

static void renderStairsDown (const SHRen *R, const SHPiece *p) {
  static const int8_t steps[18][4] = {
    { 2, 6, 1, 0 }, { 1, 5, 1, 0 }, { 1, 6, 1, 1 }, { 1, 5, 2, 0 }, { 1, 4, 3, 0 }, { 1, 5, 3, 1 },
    { 2, 4, 3, 0 }, { 3, 3, 3, 0 }, { 3, 4, 3, 1 }, { 3, 3, 2, 0 }, { 3, 2, 1, 0 }, { 3, 3, 1, 1 },
    { 2, 2, 1, 0 }, { 1, 1, 1, 0 }, { 1, 2, 1, 1 }, { 1, 1, 2, 0 }, { 1, 1, 3, 1 }, { 0, 0, 0, 2 },
  };
  selBox(R, 0, 0, 0, 4, 10, 4, 1);
  smallDoor(R, PDOOR(p), 1, 7, 0);
  smallDoor(R, 0, 1, 1, 4);
  for (int i = 0; steps[i][3] != 2; i++)
    place(R, steps[i][0], steps[i][1], steps[i][2], steps[i][3] ? SH_SMOOTH_STONE_SLAB : SH_STONE_BRICKS);
}

static void renderFiveCrossing (const SHRen *R, const SHPiece *p) {
  selBox(R, 0, 0, 0, 9, 8, 10, 1);
  smallDoor(R, PDOOR(p), 4, 3, 0);
  if (p->aux & 1) box(R, 0, 3, 1, 0, 5, 3, SH_CAVE_AIR, SH_CAVE_AIR);
  if (p->aux & 4) box(R, 9, 3, 1, 9, 5, 3, SH_CAVE_AIR, SH_CAVE_AIR);
  if (p->aux & 2) box(R, 0, 5, 7, 0, 7, 9, SH_CAVE_AIR, SH_CAVE_AIR);
  if (p->aux & 8) box(R, 9, 5, 7, 9, 7, 9, SH_CAVE_AIR, SH_CAVE_AIR);
  box(R, 5, 1, 10, 7, 3, 10, SH_CAVE_AIR, SH_CAVE_AIR);
  selBox(R, 1, 2, 1, 8, 2, 6, 0);
  selBox(R, 4, 1, 5, 4, 4, 9, 0);
  selBox(R, 8, 1, 5, 8, 4, 9, 0);
  selBox(R, 1, 4, 7, 3, 4, 9, 0);
  selBox(R, 1, 3, 5, 3, 3, 6, 0);
  box(R, 1, 3, 4, 3, 3, 4, SH_SMOOTH_STONE_SLAB, SH_SMOOTH_STONE_SLAB);
  box(R, 1, 4, 6, 3, 4, 6, SH_SMOOTH_STONE_SLAB, SH_SMOOTH_STONE_SLAB);
  selBox(R, 5, 1, 7, 7, 1, 8, 0);
  box(R, 5, 1, 9, 7, 1, 9, SH_SMOOTH_STONE_SLAB, SH_SMOOTH_STONE_SLAB);
  box(R, 5, 2, 7, 7, 2, 7, SH_SMOOTH_STONE_SLAB, SH_SMOOTH_STONE_SLAB);
  box(R, 4, 5, 7, 4, 5, 9, SH_SMOOTH_STONE_SLAB, SH_SMOOTH_STONE_SLAB);
  box(R, 8, 5, 7, 8, 5, 9, SH_SMOOTH_STONE_SLAB, SH_SMOOTH_STONE_SLAB);
  box(R, 5, 5, 7, 7, 5, 9, SH_SMOOTH_STONE_SLAB_DOUBLE, SH_SMOOTH_STONE_SLAB_DOUBLE);
  place(R, 6, 5, 6, SH_WALL_TORCH + SH_SOUTH);
}

static void renderChestCorridor (const SHRen *R, const SHPiece *p) {
  selBox(R, 0, 0, 0, 4, 4, 6, 1);
  smallDoor(R, PDOOR(p), 1, 1, 0);
  smallDoor(R, 0, 1, 1, 6);
  box(R, 3, 1, 2, 3, 1, 4, SH_STONE_BRICKS, SH_STONE_BRICKS);
  place(R, 3, 1, 1, SH_STONE_BRICK_SLAB);
  place(R, 3, 1, 5, SH_STONE_BRICK_SLAB);
  place(R, 3, 2, 2, SH_STONE_BRICK_SLAB);
  place(R, 3, 2, 4, SH_STONE_BRICK_SLAB);
  for (int z = 2; z <= 4; z++) place(R, 2, 1, z, SH_STONE_BRICK_SLAB);
  chest(R, 3, 2, 3);
}

static void renderLibrary (const SHRen *R, const SHPiece *p) {
  int tall = p->aux, h = tall ? 11 : 6;
  selBox(R, 0, 0, 0, 13, h - 1, 14, 1);
  smallDoor(R, PDOOR(p), 4, 1, 0);
  maybeBox(R, P24_007, 2, 1, 1, 11, 4, 13, SH_COBWEB);
  for (int z = 1; z <= 13; z++) {
    if ((z - 1) % 4 == 0) {
      box(R, 1, 1, z, 1, 4, z, SH_OAK_PLANKS, SH_OAK_PLANKS);
      box(R, 12, 1, z, 12, 4, z, SH_OAK_PLANKS, SH_OAK_PLANKS);
      place(R, 2, 3, z, SH_WALL_TORCH + SH_EAST);
      place(R, 11, 3, z, SH_WALL_TORCH + SH_WEST);
      if (tall) {
        box(R, 1, 6, z, 1, 9, z, SH_OAK_PLANKS, SH_OAK_PLANKS);
        box(R, 12, 6, z, 12, 9, z, SH_OAK_PLANKS, SH_OAK_PLANKS);
      }
    } else {
      box(R, 1, 1, z, 1, 4, z, SH_BOOKSHELF, SH_BOOKSHELF);
      box(R, 12, 1, z, 12, 4, z, SH_BOOKSHELF, SH_BOOKSHELF);
      if (tall) {
        box(R, 1, 6, z, 1, 9, z, SH_BOOKSHELF, SH_BOOKSHELF);
        box(R, 12, 6, z, 12, 9, z, SH_BOOKSHELF, SH_BOOKSHELF);
      }
    }
  }
  for (int z = 3; z < 12; z += 2) {
    box(R, 3, 1, z, 4, 3, z, SH_BOOKSHELF, SH_BOOKSHELF);
    box(R, 6, 1, z, 7, 3, z, SH_BOOKSHELF, SH_BOOKSHELF);
    box(R, 9, 1, z, 10, 3, z, SH_BOOKSHELF, SH_BOOKSHELF);
  }
  if (tall) {
    box(R, 1, 5, 1, 3, 5, 13, SH_OAK_PLANKS, SH_OAK_PLANKS);
    box(R, 10, 5, 1, 12, 5, 13, SH_OAK_PLANKS, SH_OAK_PLANKS);
    box(R, 4, 5, 1, 9, 5, 2, SH_OAK_PLANKS, SH_OAK_PLANKS);
    box(R, 4, 5, 12, 9, 5, 13, SH_OAK_PLANKS, SH_OAK_PLANKS);
    place(R, 9, 5, 11, SH_OAK_PLANKS);
    place(R, 8, 5, 11, SH_OAK_PLANKS);
    place(R, 9, 5, 10, SH_OAK_PLANKS);
    box(R, 3, 6, 3, 3, 6, 11, FENCE(N_ | S_), FENCE(N_ | S_));
    box(R, 10, 6, 3, 10, 6, 9, FENCE(N_ | S_), FENCE(N_ | S_));
    box(R, 4, 6, 2, 9, 6, 2, FENCE(W_ | E_), FENCE(W_ | E_));
    box(R, 4, 6, 12, 7, 6, 12, FENCE(W_ | E_), FENCE(W_ | E_));
    place(R, 3, 6, 2, FENCE(N_ | E_));
    place(R, 3, 6, 12, FENCE(S_ | E_));
    place(R, 10, 6, 2, FENCE(N_ | W_));
    for (int i = 0; i <= 2; i++) {
      place(R, 8 + i, 6, 12 - i, FENCE(S_ | W_));
      if (i != 2) place(R, 8 + i, 6, 11 - i, FENCE(N_ | E_));
    }
    for (int y = 1; y <= 7; y++) place(R, 10, y, 13, SH_LADDER + SH_SOUTH);
    place(R, 6, 9, 7, FENCE(E_));
    place(R, 7, 9, 7, FENCE(W_));
    place(R, 6, 8, 7, FENCE(E_));
    place(R, 7, 8, 7, FENCE(W_));
    place(R, 6, 7, 7, FENCE(N_ | E_ | S_ | W_));
    place(R, 7, 7, 7, FENCE(N_ | E_ | S_ | W_));
    place(R, 5, 7, 7, FENCE(E_));
    place(R, 8, 7, 7, FENCE(W_));
    place(R, 6, 7, 6, FENCE(E_ | N_));
    place(R, 6, 7, 8, FENCE(E_ | S_));
    place(R, 7, 7, 6, FENCE(W_ | N_));
    place(R, 7, 7, 8, FENCE(W_ | S_));
    place(R, 5, 8, 7, SH_TORCH);
    place(R, 8, 8, 7, SH_TORCH);
    place(R, 6, 8, 6, SH_TORCH);
    place(R, 6, 8, 8, SH_TORCH);
    place(R, 7, 8, 6, SH_TORCH);
    place(R, 7, 8, 8, SH_TORCH);
  }
  chest(R, 3, 3, 5);
  if (tall) {
    place(R, 12, 9, 1, SH_CAVE_AIR);
    chest(R, 12, 8, 1);
  }
}

// Frame k of the portal room (vanilla's order): local position and facing
static const int8_t sh_frames[12][4] = {
  { 4, 3, 8, SH_NORTH }, { 5, 3, 8, SH_NORTH }, { 6, 3, 8, SH_NORTH },
  { 4, 3, 12, SH_SOUTH }, { 5, 3, 12, SH_SOUTH }, { 6, 3, 12, SH_SOUTH },
  { 3, 3, 9, SH_EAST }, { 3, 3, 10, SH_EAST }, { 3, 3, 11, SH_EAST },
  { 7, 3, 9, SH_WEST }, { 7, 3, 10, SH_WEST }, { 7, 3, 11, SH_WEST },
};

// Whether a frame starts with an eye: random.nextFloat() > 0.9F
static int frameEye (const SHStronghold *s, int wx, int wy, int wz) {
  return rnd24(s, wx, wy, wz, 4) > P24_09;
}

static void renderPortalRoom (const SHRen *R) {
  selBox(R, 0, 0, 0, 10, 7, 15, 0);
  smallDoor(R, 2, 4, 1, 0);
  selBox(R, 1, 6, 1, 1, 6, 14, 0);
  selBox(R, 9, 6, 1, 9, 6, 14, 0);
  selBox(R, 2, 6, 1, 8, 6, 2, 0);
  selBox(R, 2, 6, 14, 8, 6, 14, 0);
  selBox(R, 1, 1, 1, 2, 1, 4, 0);
  selBox(R, 8, 1, 1, 9, 1, 4, 0);
  box(R, 1, 1, 1, 1, 1, 3, SH_LAVA, SH_LAVA);
  box(R, 9, 1, 1, 9, 1, 3, SH_LAVA, SH_LAVA);
  selBox(R, 3, 1, 8, 7, 1, 12, 0);
  box(R, 4, 1, 9, 6, 1, 11, SH_LAVA, SH_LAVA);
  for (int z = 3; z < 14; z += 2) {
    box(R, 0, 3, z, 0, 4, z, BARS(N_ | S_), BARS(N_ | S_));
    box(R, 10, 3, z, 10, 4, z, BARS(N_ | S_), BARS(N_ | S_));
  }
  for (int x = 2; x < 9; x += 2) box(R, x, 3, 15, x, 4, 15, BARS(W_ | E_), BARS(W_ | E_));
  selBox(R, 4, 1, 5, 6, 1, 7, 0);
  selBox(R, 4, 2, 6, 6, 2, 7, 0);
  selBox(R, 4, 3, 7, 6, 3, 7, 0);
  for (int x = 4; x <= 6; x++) {
    place(R, x, 1, 4, SH_STONE_BRICK_STAIRS + SH_NORTH);
    place(R, x, 2, 5, SH_STONE_BRICK_STAIRS + SH_NORTH);
    place(R, x, 3, 6, SH_STONE_BRICK_STAIRS + SH_NORTH);
  }
  int all = 1;
  for (int k = 0; k < 12; k++) {
    int x = sh_frames[k][0], y = sh_frames[k][1], z = sh_frames[k][2];
    int e = frameEye(R->s, worldX(R, x, z), R->pb.y0 + y, worldZ(R, x, z));
    all &= e;
    place(R, x, y, z, SH_END_PORTAL_FRAME + sh_frames[k][3] * 2 + e);
  }
  if (all) {
    for (int z = 9; z <= 11; z++)
      for (int x = 4; x <= 6; x++) place(R, x, 3, z, SH_END_PORTAL);
  }
  // level.setBlock(spawner): no mirror / rotation
  putWorld(R, worldX(R, 5, 6), R->pb.y0 + 3, worldZ(R, 5, 6), SH_SPAWNER, 0);
}

static void renderFiller (const SHRen *R, const SHPiece *p) {
  for (int i = 0; i < p->aux; i++) {
    for (int x = 0; x <= 4; x++) place(R, x, 0, i, SH_STONE_BRICKS);
    for (int y = 1; y <= 3; y++) {
      place(R, 0, y, i, SH_STONE_BRICKS);
      place(R, 1, y, i, SH_CAVE_AIR);
      place(R, 2, y, i, SH_CAVE_AIR);
      place(R, 3, y, i, SH_CAVE_AIR);
      place(R, 4, y, i, SH_STONE_BRICKS);
    }
    for (int x = 0; x <= 4; x++) place(R, x, 4, i, SH_STONE_BRICKS);
  }
}

static void renderPiece (const SHRen *R, const SHPiece *p) {
  switch (PT(p)) {
    case SHT_STRAIGHT: renderStraight(R, p); break;
    case SHT_PRISON_HALL: renderPrisonHall(R, p); break;
    case SHT_LEFT_TURN: renderTurn(R, p, 1); break;
    case SHT_RIGHT_TURN: renderTurn(R, p, 0); break;
    case SHT_ROOM_CROSSING: renderRoomCrossing(R, p); break;
    case SHT_STRAIGHT_STAIRS_DOWN: renderStraightStairsDown(R, p); break;
    case SHT_STAIRS_DOWN:
    case SHT_START: renderStairsDown(R, p); break;
    case SHT_FIVE_CROSSING: renderFiveCrossing(R, p); break;
    case SHT_CHEST_CORRIDOR: renderChestCorridor(R, p); break;
    case SHT_LIBRARY: renderLibrary(R, p); break;
    case SHT_PORTAL_ROOM: renderPortalRoom(R); break;
    case SHT_FILLER_CORRIDOR: renderFiller(R, p); break;
    default: break;
  }
}

static void renderAll (const SHStronghold *s, int x0, int y0, int z0, int x1, int y1, int z1,
                       SHPutFn put, void *ctx, uint8_t raw) {
  SHRen R;
  R.s = s;
  R.clip.x0 = x0; R.clip.y0 = y0; R.clip.z0 = z0; R.clip.x1 = x1; R.clip.y1 = y1; R.clip.z1 = z1;
  R.put = put; R.ctx = ctx; R.raw = raw;
  // iron door buttons sit one block outside the piece box
  if (x1 < s->bb[0] - 1 || x0 > s->bb[3] + 1 || z1 < s->bb[2] - 1 || z0 > s->bb[5] + 1 || y1 < s->bb[1] || y0 > s->bb[4]) return;
  for (int i = 0; i < s->n; i++) {
    const SHPiece *p = &s->p[i];
    pieceBox(p, &R.pb);
    if (R.pb.x1 + 1 < x0 || R.pb.x0 - 1 > x1 || R.pb.z1 + 1 < z0 || R.pb.z0 - 1 > z1 || R.pb.y1 < y0 || R.pb.y0 > y1) continue;
    R.o = PO(p);
    renderPiece(&R, p);
  }
}

void shRender (const SHStronghold *s, int x0, int y0, int z0, int x1, int y1, int z1, SHPutFn put, void *ctx) {
  renderAll(s, x0, y0, z0, x1, y1, z1, put, ctx, 0);
}

/* ------------------------------------------------------------------------------------------ */
/* Queries */

typedef struct { int st; } SHProbe;
static void probePut (void *ctx, int x, int y, int z, uint8_t st, uint8_t ifSolid) {
  (void)x; (void)y; (void)z; (void)ifSolid;
  ((SHProbe *)ctx)->st = st;
}

static int rawBlockAt (const SHStronghold *s, int x, int y, int z) {
  SHProbe pr = { -1 };
  renderAll(s, x, y, z, x, y, z, probePut, &pr, 1);
  return pr.st;
}

int shBlockAt (const SHStronghold *s, int x, int y, int z) {
  SHProbe pr = { -1 };
  renderAll(s, x, y, z, x, y, z, probePut, &pr, 0);
  return pr.st;
}

// Full, opaque blocks (isSolidRender / a sturdy side). Blocks the structure doesn't write (-1)
// count as solid ground.
static int solidState (int st) {
  return st < 0 || (st >= SH_STONE_BRICKS && st <= SH_INFESTED_STONE_BRICKS) || st == SH_COBBLESTONE ||
         st == SH_OAK_PLANKS || st == SH_BOOKSHELF || st == SH_SMOOTH_STONE_SLAB_DOUBLE;
}

static const int8_t sh_ddx[4] = { 0, 1, 0, -1 }, sh_ddz[4] = { -1, 0, 1, 0 };

// The chunk post-processing of iron bars and fences (updateShape from each side): bars join
// bars and sturdy faces, fences join fences and sturdy faces
static void postConnections (const SHRen *R, int x, int y, int z, uint8_t *st) {
  int fence = *st >= SH_OAK_FENCE, m = 0;
  for (int d = 0; d < 4; d++) {
    int n = rawBlockAt(R->s, x + sh_ddx[d], y, z + sh_ddz[d]);
    int join = fence ? (n >= SH_OAK_FENCE && n < SH_OAK_FENCE + 16) : (n >= SH_IRON_BARS && n < SH_IRON_BARS + 16);
    if (join || solidState(n)) m |= 1 << d;
  }
  *st = (uint8_t)((fence ? SH_OAK_FENCE : SH_IRON_BARS) + m);
}

// StructurePiece.reorient for a chest at (x, y, z) (world facing, from the default NORTH)
static uint8_t chestFacing (const SHStronghold *s, int x, int y, int z) {
  int dir = -1;
  for (int d = 0; d < 4; d++) {
    int n = rawBlockAt(s, x + sh_ddx[d], y, z + sh_ddz[d]);
    if (n >= SH_CHEST) return SH_NORTH;
    if (solidState(n)) {
      if (dir >= 0) { dir = -1; break; }
      dir = d;
    }
  }
  if (dir >= 0) return (uint8_t)((dir + 2) & 3);
  int f = SH_NORTH;
  if (solidState(rawBlockAt(s, x + sh_ddx[f], y, z + sh_ddz[f]))) f = (f + 2) & 3;
  if (solidState(rawBlockAt(s, x + sh_ddx[f], y, z + sh_ddz[f]))) f = (f + 1) & 3;
  if (solidState(rawBlockAt(s, x + sh_ddx[f], y, z + sh_ddz[f]))) f = (f + 2) & 3;
  return (uint8_t)f;
}

static void localToWorld (const SHStronghold *s, int i, int lx, int ly, int lz, int32_t *w) {
  SHRen R;
  R.s = s; R.o = PO(&s->p[i]);
  pieceBox(&s->p[i], &R.pb);
  w[0] = worldX(&R, lx, lz); w[1] = R.pb.y0 + ly; w[2] = worldZ(&R, lx, lz);
}

int shChests (const SHStronghold *s, int x0, int z0, int x1, int z1, int32_t (*out)[3], uint8_t *loot, int max) {
  int n = 0;
  for (int i = 0; i < s->n && n < max; i++) {
    const SHPiece *p = &s->p[i];
    int32_t w[2][3];
    uint8_t l[2];
    int k = 0;
    switch (PT(p)) {
      case SHT_CHEST_CORRIDOR: localToWorld(s, i, 3, 2, 3, w[k]); l[k++] = SH_LOOT_CORRIDOR; break;
      case SHT_ROOM_CROSSING: if (p->aux == 2) { localToWorld(s, i, 3, 4, 8, w[k]); l[k++] = SH_LOOT_CROSSING; } break;
      case SHT_LIBRARY:
        localToWorld(s, i, 3, 3, 5, w[k]); l[k++] = SH_LOOT_LIBRARY;
        if (p->aux) { localToWorld(s, i, 12, 8, 1, w[k]); l[k++] = SH_LOOT_LIBRARY; }
        break;
      default: break;
    }
    for (int j = 0; j < k && n < max; j++) {
      if (w[j][0] < x0 || w[j][0] > x1 || w[j][2] < z0 || w[j][2] > z1) continue;
      // a later piece may overwrite it
      int st = shBlockAt(s, w[j][0], w[j][1], w[j][2]);
      if (st < SH_CHEST) continue;
      out[n][0] = w[j][0]; out[n][1] = w[j][1]; out[n][2] = w[j][2]; loot[n] = l[j];
      n++;
    }
  }
  return n;
}

int shPortalRoom (const SHStronghold *s, SHPortalRoom *o) {
  if (s->portal == 0xFFFF) return 0;
  int i = s->portal;
  for (int k = 0; k < 12; k++) {
    localToWorld(s, i, sh_frames[k][0], sh_frames[k][1], sh_frames[k][2], o->frame[k]);
    o->facing[k] = sh_dir_xform[PO(&s->p[i])][sh_frames[k][3]];
    o->eye[k] = (uint8_t)frameEye(s, o->frame[k][0], o->frame[k][1], o->frame[k][2]);
  }
  localToWorld(s, i, 5, 3, 10, o->middle);
  localToWorld(s, i, 5, 3, 6, o->spawner);
  int32_t a[3], b[3];
  localToWorld(s, i, 4, 1, 9, a);
  localToWorld(s, i, 6, 1, 11, b);
  for (int k = 0; k < 3; k++) { o->lava[0][k] = a[k] < b[k] ? a[k] : b[k]; o->lava[1][k] = a[k] < b[k] ? b[k] : a[k]; }
  localToWorld(s, i, 5, 1, 0, o->door);
  return 1;
}
