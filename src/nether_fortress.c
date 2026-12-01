/*
 * Nether fortress generation, ported from the Minecraft 1.21.8 server bytecode
 * (NetherFortressStructure.generatePieces, NetherFortressPieces, StructurePiece).
 * See nether_fortress.h for the API.
 */

#include <stdint.h>
#include <string.h>

#include "jrand.h"
#include "nether_fortress.h"

const char *const nf_state_names[NF_STATE_COUNT] = {
  "minecraft:air",
  "minecraft:nether_bricks",
  "minecraft:soul_sand",
  "minecraft:nether_wart[age=0]",
  "minecraft:lava[level=0]",
  "minecraft:spawner",
  "minecraft:nether_brick_stairs[facing=north,half=bottom,shape=straight,waterlogged=false]",
  "minecraft:nether_brick_stairs[facing=east,half=bottom,shape=straight,waterlogged=false]",
  "minecraft:nether_brick_stairs[facing=south,half=bottom,shape=straight,waterlogged=false]",
  "minecraft:nether_brick_stairs[facing=west,half=bottom,shape=straight,waterlogged=false]",
  "minecraft:chest[facing=north,type=single,waterlogged=false]",
  "minecraft:chest[facing=east,type=single,waterlogged=false]",
  "minecraft:chest[facing=south,type=single,waterlogged=false]",
  "minecraft:chest[facing=west,type=single,waterlogged=false]",
  "minecraft:nether_brick_fence[east=false,north=false,south=false,waterlogged=false,west=false]",
  "minecraft:nether_brick_fence[east=false,north=true,south=false,waterlogged=false,west=false]",
  "minecraft:nether_brick_fence[east=true,north=false,south=false,waterlogged=false,west=false]",
  "minecraft:nether_brick_fence[east=true,north=true,south=false,waterlogged=false,west=false]",
  "minecraft:nether_brick_fence[east=false,north=false,south=true,waterlogged=false,west=false]",
  "minecraft:nether_brick_fence[east=false,north=true,south=true,waterlogged=false,west=false]",
  "minecraft:nether_brick_fence[east=true,north=false,south=true,waterlogged=false,west=false]",
  "minecraft:nether_brick_fence[east=true,north=true,south=true,waterlogged=false,west=false]",
  "minecraft:nether_brick_fence[east=false,north=false,south=false,waterlogged=false,west=true]",
  "minecraft:nether_brick_fence[east=false,north=true,south=false,waterlogged=false,west=true]",
  "minecraft:nether_brick_fence[east=true,north=false,south=false,waterlogged=false,west=true]",
  "minecraft:nether_brick_fence[east=true,north=true,south=false,waterlogged=false,west=true]",
  "minecraft:nether_brick_fence[east=false,north=false,south=true,waterlogged=false,west=true]",
  "minecraft:nether_brick_fence[east=false,north=true,south=true,waterlogged=false,west=true]",
  "minecraft:nether_brick_fence[east=true,north=false,south=true,waterlogged=false,west=true]",
  "minecraft:nether_brick_fence[east=true,north=true,south=true,waterlogged=false,west=true]",
};

/* ------------------------------------------------------------------------------------------ */
/* Piece geometry: the factory's BoundingBox.orientBox(x, y, z, offX, offY, 0, sx, sy, sz, dir) */

typedef struct { int8_t offX, offY; uint8_t sx, sy, sz; } NFDims;

static const NFDims nf_dims[NFT_COUNT] = {
  { -8, -3, 19, 10, 19 },  // BridgeCrossing
  { -1, -3,  5, 10,  8 },  // BridgeEndFiller
  { -1, -3,  5, 10, 19 },  // BridgeStraight
  { -1, -7,  5, 14, 10 },  // CastleCorridorStairsPiece
  { -3,  0,  9,  7,  9 },  // CastleCorridorTBalconyPiece
  { -5, -3, 13, 14, 13 },  // CastleEntrance
  { -1,  0,  5,  7,  5 },  // CastleSmallCorridorCrossingPiece
  { -1,  0,  5,  7,  5 },  // CastleSmallCorridorLeftTurnPiece
  { -1,  0,  5,  7,  5 },  // CastleSmallCorridorPiece
  { -1,  0,  5,  7,  5 },  // CastleSmallCorridorRightTurnPiece
  { -5, -3, 13, 14, 13 },  // CastleStalkRoom
  { -2,  0,  7,  8,  9 },  // MonsterThrone
  { -2,  0,  7,  9,  7 },  // RoomCrossing
  { -2,  0,  7, 11,  7 },  // StairsRoom
  {  0,  0, 19, 10, 19 },  // StartPiece: makeBoundingBox(x, 64, z, dir, 19, 10, 19)
};

#define PT(p) ((p)->tf & 15)
#define PO(p) (((p)->tf >> 4) & 3)
#define PCHEST(p) (((p)->tf >> 6) & 1)

typedef struct { int x0, y0, z0, x1, y1, z1; } NFBox;

static void pieceBoxRel (const NFPiece *p, NFBox *b) {
  const NFDims *d = &nf_dims[PT(p)];
  int ns = (PO(p) == NF_NORTH || PO(p) == NF_SOUTH);
  b->x0 = p->x; b->y0 = p->y; b->z0 = p->z;
  b->x1 = p->x + (ns ? d->sx : d->sz) - 1;
  b->y1 = p->y + d->sy - 1;
  b->z1 = p->z + (ns ? d->sz : d->sx) - 1;
}

static void pieceBoxWorld (const NFortress *f, const NFPiece *p, NFBox *b) {
  pieceBoxRel(p, b);
  b->x0 += f->ox; b->x1 += f->ox; b->z0 += f->oz; b->z1 += f->oz;
}

static inline int boxesIntersect (const NFBox *a, const NFBox *b) {
  return a->x1 >= b->x0 && a->x0 <= b->x1 && a->z1 >= b->z0 && a->z0 <= b->z1 && a->y1 >= b->y0 && a->y0 <= b->y1;
}

/* ------------------------------------------------------------------------------------------ */
/* Assembly */

typedef struct { uint8_t type, weight, max, allowInRow, count; } NFWeight;

// NetherFortressPieces.BRIDGE_PIECE_WEIGHTS / CASTLE_PIECE_WEIGHTS (PieceWeight(class, weight, max[, allowInRow]))
static const NFWeight nf_bridge_weights[6] = {
  { NFT_BRIDGE_STRAIGHT, 30, 0, 1, 0 },
  { NFT_BRIDGE_CROSSING, 10, 4, 0, 0 },
  { NFT_ROOM_CROSSING, 10, 4, 0, 0 },
  { NFT_STAIRS_ROOM, 10, 3, 0, 0 },
  { NFT_MONSTER_THRONE, 5, 2, 0, 0 },
  { NFT_CASTLE_ENTRANCE, 5, 1, 0, 0 },
};
static const NFWeight nf_castle_weights[7] = {
  { NFT_SMALL_CORRIDOR, 25, 0, 1, 0 },
  { NFT_SMALL_CORRIDOR_CROSSING, 15, 5, 0, 0 },
  { NFT_SMALL_CORRIDOR_RIGHT_TURN, 5, 10, 0, 0 },
  { NFT_SMALL_CORRIDOR_LEFT_TURN, 5, 10, 0, 0 },
  { NFT_CORRIDOR_STAIRS, 10, 3, 1, 0 },
  { NFT_CORRIDOR_T_BALCONY, 7, 2, 0, 0 },
  { NFT_CASTLE_STALK_ROOM, 5, 2, 0, 0 },
};

typedef struct {
  NFortress *f;
  JRand r;
  NFWeight w[2][7];
  uint8_t nw[2];
  int prev;                       // StartPiece.previousPiece (piece type), -1 = null
  uint16_t npend;
  uint16_t pend[NF_MAX_PIECES];   // StartPiece.pendingChildren (piece indices)
} NFAsm;

typedef struct { NFBox b; uint8_t type, dir, chest; int32_t seed; } NFCand;

static void orientBox (int x, int y, int z, const NFDims *d, int dir, NFBox *b) {
  b->y0 = y + d->offY; b->y1 = y + d->sy - 1 + d->offY;
  switch (dir) {
    case NF_NORTH: b->x0 = x + d->offX; b->z0 = z - d->sz + 1; b->x1 = x + d->sx - 1 + d->offX; b->z1 = z; break;
    case NF_WEST:  b->x0 = x - d->sz + 1; b->z0 = z + d->offX; b->x1 = x; b->z1 = z + d->sx - 1 + d->offX; break;
    case NF_EAST:  b->x0 = x; b->z0 = z + d->offX; b->x1 = x + d->sz - 1; b->z1 = z + d->sx - 1 + d->offX; break;
    default:       b->x0 = x + d->offX; b->z0 = z; b->x1 = x + d->sx - 1 + d->offX; b->z1 = z + d->sz - 1; break;
  }
}

// isOkBox(box) && findCollisionPiece(pieces, box) == null
static int boxFree (const NFAsm *a, const NFBox *b) {
  if (b->y0 <= 10) return 0;
  const NFortress *f = a->f;
  for (int i = 0; i < f->n; i++) {
    NFBox q; pieceBoxRel(&f->p[i], &q);
    if (boxesIntersect(&q, b)) return 0;
  }
  return 1;
}

// <Piece>.createPiece: box, isOkBox, collision, then the constructor (some read the random)
static int createPiece (NFAsm *a, int type, int x, int y, int z, int dir, NFCand *c) {
  orientBox(x, y, z, &nf_dims[type], dir, &c->b);
  if (!boxFree(a, &c->b)) return 0;
  c->type = (uint8_t)type; c->dir = (uint8_t)dir; c->chest = 0; c->seed = 0;
  if (type == NFT_BRIDGE_END_FILLER) c->seed = jrNextIntAny(&a->r);
  else if (type == NFT_SMALL_CORRIDOR_LEFT_TURN || type == NFT_SMALL_CORRIDOR_RIGHT_TURN)
    c->chest = jrNextInt(&a->r, 3) == 0;
  return 1;
}

// NetherBridgePiece.updatePieceWeight
static int totalWeight (const NFAsm *a, int L) {
  int any = 0, total = 0;
  for (int i = 0; i < a->nw[L]; i++) {
    const NFWeight *w = &a->w[L][i];
    if (w->max > 0 && w->count < w->max) any = 1;
    total += w->weight;
  }
  return any ? total : -1;
}

// NetherBridgePiece.generatePiece
static int generatePiece (NFAsm *a, int L, int x, int y, int z, int dir, int depth, NFCand *c) {
  int total = totalWeight(a, L);
  int ok = total > 0 && depth <= 30;
  for (int tries = 0; tries < 5 && ok; tries++) {
    int n = jrNextInt(&a->r, total);
    for (int i = 0; i < a->nw[L]; i++) {
      NFWeight *w = &a->w[L][i];
      n -= w->weight;
      if (n >= 0) continue;
      if (!(w->max == 0 || w->count < w->max) || (w->type == a->prev && !w->allowInRow)) break;
      if (createPiece(a, w->type, x, y, z, dir, c)) {
        w->count++;
        a->prev = w->type;
        if (!(w->max == 0 || w->count < w->max)) {   // list.remove(weight)
          memmove(w, w + 1, (size_t)(a->nw[L] - i - 1) * sizeof(NFWeight));
          a->nw[L]--;
        }
        return 1;
      }
    }
  }
  return createPiece(a, NFT_BRIDGE_END_FILLER, x, y, z, dir, c);
}

static int addPiece (NFAsm *a, const NFCand *c, int depth) {
  NFortress *f = a->f;
  if (f->n >= NF_MAX_PIECES || (c->type == NFT_BRIDGE_END_FILLER && f->nbef >= NF_MAX_BEF)) {
    f->truncated = 1;
    return -1;
  }
  NFPiece *p = &f->p[f->n];
  p->x = (int16_t)c->b.x0; p->y = (int16_t)c->b.y0; p->z = (int16_t)c->b.z0;
  p->tf = (uint8_t)(c->type | c->dir << 4 | c->chest << 6);
  if (c->type == NFT_BRIDGE_END_FILLER) {
    p->aux = f->nbef;
    f->befSeed[f->nbef++] = c->seed;
  } else p->aux = (uint8_t)depth;  // genDepth while assembling (end fillers have no children)
  return f->n++;
}

// NetherBridgePiece.generateAndAddPiece (depth = the parent's genDepth)
static void generateAndAdd (NFAsm *a, int x, int y, int z, int dir, int depth, int castle) {
  NFCand c;
  if (a->f->truncated) return;
  // distance from the start piece's box minX/minZ (relative origin = start position)
  if ((x < 0 ? -x : x) > 112 || (z < 0 ? -z : z) > 112) {
    createPiece(a, NFT_BRIDGE_END_FILLER, x, y, z, dir, &c);   // created, never added
    return;
  }
  if (generatePiece(a, castle ? 1 : 0, x, y, z, dir, depth + 1, &c)) {
    int i = addPiece(a, &c, depth + 1);
    if (i >= 0) a->pend[a->npend++] = (uint16_t)i;
  }
}

// generateChildForward / Left / Right
static void childForward (NFAsm *a, const NFPiece *p, int offX, int offY, int castle) {
  NFBox b; pieceBoxRel(p, &b);
  int d = p->aux, o = PO(p);
  switch (o) {
    case NF_NORTH: generateAndAdd(a, b.x0 + offX, b.y0 + offY, b.z0 - 1, o, d, castle); break;
    case NF_SOUTH: generateAndAdd(a, b.x0 + offX, b.y0 + offY, b.z1 + 1, o, d, castle); break;
    case NF_WEST:  generateAndAdd(a, b.x0 - 1, b.y0 + offY, b.z0 + offX, o, d, castle); break;
    default:       generateAndAdd(a, b.x1 + 1, b.y0 + offY, b.z0 + offX, o, d, castle); break;
  }
}
static void childLeft (NFAsm *a, const NFPiece *p, int offY, int offXZ, int castle) {
  NFBox b; pieceBoxRel(p, &b);
  int d = p->aux, o = PO(p);
  if (o == NF_NORTH || o == NF_SOUTH) generateAndAdd(a, b.x0 - 1, b.y0 + offY, b.z0 + offXZ, NF_WEST, d, castle);
  else generateAndAdd(a, b.x0 + offXZ, b.y0 + offY, b.z0 - 1, NF_NORTH, d, castle);
}
static void childRight (NFAsm *a, const NFPiece *p, int offY, int offXZ, int castle) {
  NFBox b; pieceBoxRel(p, &b);
  int d = p->aux, o = PO(p);
  if (o == NF_NORTH || o == NF_SOUTH) generateAndAdd(a, b.x1 + 1, b.y0 + offY, b.z0 + offXZ, NF_EAST, d, castle);
  else generateAndAdd(a, b.x0 + offXZ, b.y0 + offY, b.z1 + 1, NF_SOUTH, d, castle);
}

// <Piece>.addChildren
static void addChildren (NFAsm *a, int i) {
  NFPiece p = a->f->p[i];   // copy: children are appended to the same array
  switch (PT(&p)) {
    case NFT_START:
    case NFT_BRIDGE_CROSSING:
      childForward(a, &p, 8, 3, 0); childLeft(a, &p, 3, 8, 0); childRight(a, &p, 3, 8, 0); break;
    case NFT_BRIDGE_STRAIGHT: childForward(a, &p, 1, 3, 0); break;
    case NFT_CORRIDOR_STAIRS: childForward(a, &p, 1, 0, 1); break;
    case NFT_CORRIDOR_T_BALCONY: {
      int k = (PO(&p) == NF_WEST || PO(&p) == NF_NORTH) ? 5 : 1;
      int c1 = jrNextInt(&a->r, 8) > 0; childLeft(a, &p, 0, k, c1);
      int c2 = jrNextInt(&a->r, 8) > 0; childRight(a, &p, 0, k, c2);
      break;
    }
    case NFT_CASTLE_ENTRANCE: childForward(a, &p, 5, 3, 1); break;
    case NFT_SMALL_CORRIDOR_CROSSING:
      childForward(a, &p, 1, 0, 1); childLeft(a, &p, 0, 1, 1); childRight(a, &p, 0, 1, 1); break;
    case NFT_SMALL_CORRIDOR_LEFT_TURN: childLeft(a, &p, 0, 1, 1); break;
    case NFT_SMALL_CORRIDOR: childForward(a, &p, 1, 0, 1); break;
    case NFT_SMALL_CORRIDOR_RIGHT_TURN: childRight(a, &p, 0, 1, 1); break;
    case NFT_CASTLE_STALK_ROOM: childForward(a, &p, 5, 3, 1); childForward(a, &p, 5, 11, 1); break;
    case NFT_ROOM_CROSSING:
      childForward(a, &p, 2, 0, 0); childLeft(a, &p, 0, 2, 0); childRight(a, &p, 0, 2, 0); break;
    case NFT_STAIRS_ROOM: childRight(a, &p, 6, 2, 0); break;
    default: break;   // BridgeEndFiller, MonsterThrone
  }
}

void nfAssemble (int64_t seed, int chunkX, int chunkZ, NFortress *f) {
  NFAsm a;
  f->ox = chunkX * 16 + 2; f->oz = chunkZ * 16 + 2;
  f->n = 0; f->nbef = 0; f->truncated = 0;
  a.f = f;
  // Structure.GenerationContext random: WorldgenRandom(LegacyRandomSource) setLargeFeatureSeed
  jrLargeFeatureSeed(&a.r, seed, chunkX, chunkZ);
  // StartPiece(random, x, z): getRandomHorizontalDirection, then the weight lists (counts reset)
  int dir = jrNextInt(&a.r, 4);
  memcpy(a.w[0], nf_bridge_weights, sizeof nf_bridge_weights); a.nw[0] = 6;
  memcpy(a.w[1], nf_castle_weights, sizeof nf_castle_weights); a.nw[1] = 7;
  a.prev = -1; a.npend = 0;
  NFPiece *s = &f->p[0];
  s->x = 0; s->y = 64; s->z = 0; s->tf = (uint8_t)(NFT_START | dir << 4); s->aux = 0;
  f->n = 1;
  addChildren(&a, 0);
  while (a.npend > 0 && !f->truncated) {
    int k = jrNextInt(&a.r, a.npend);
    int i = a.pend[k];
    memmove(&a.pend[k], &a.pend[k + 1], (size_t)(a.npend - k - 1) * sizeof(uint16_t));
    a.npend--;
    addChildren(&a, i);
  }
  // StructurePiecesBuilder.moveInsideHeights(random, 48, 70)
  NFBox bb; pieceBoxRel(&f->p[0], &bb);
  for (int i = 1; i < f->n; i++) {
    NFBox q; pieceBoxRel(&f->p[i], &q);
    if (q.x0 < bb.x0) bb.x0 = q.x0;
    if (q.y0 < bb.y0) bb.y0 = q.y0;
    if (q.z0 < bb.z0) bb.z0 = q.z0;
    if (q.x1 > bb.x1) bb.x1 = q.x1;
    if (q.y1 > bb.y1) bb.y1 = q.y1;
    if (q.z1 > bb.z1) bb.z1 = q.z1;
  }
  int range = 70 - 48 + 1 - (bb.y1 - bb.y0 + 1);
  int y = range > 1 ? 48 + jrNextInt(&a.r, range) : 48;
  int dy = y - bb.y0;
  for (int i = 0; i < f->n; i++) f->p[i].y = (int16_t)(f->p[i].y + dy);
  f->bb[0] = (int16_t)bb.x0; f->bb[1] = (int16_t)(bb.y0 + dy); f->bb[2] = (int16_t)bb.z0;
  f->bb[3] = (int16_t)bb.x1; f->bb[4] = (int16_t)(bb.y1 + dy); f->bb[5] = (int16_t)bb.z1;
  for (int i = 0; i < f->n; i++) if (PT(&f->p[i]) != NFT_BRIDGE_END_FILLER) f->p[i].aux = 0;
}

void nfPieceBox (const NFortress *f, int i, int32_t box[6]) {
  NFBox b; pieceBoxWorld(f, &f->p[i], &b);
  box[0] = b.x0; box[1] = b.y0; box[2] = b.z0; box[3] = b.x1; box[4] = b.y1; box[5] = b.z1;
}

void nfBoundingBox (const NFortress *f, int32_t box[6]) {
  box[0] = f->bb[0] + f->ox; box[1] = f->bb[1]; box[2] = f->bb[2] + f->oz;
  box[3] = f->bb[3] + f->ox; box[4] = f->bb[4]; box[5] = f->bb[5] + f->oz;
}

int nfInsidePiece (const NFortress *f, int x, int y, int z) {
  int rx = x - f->ox, rz = z - f->oz;
  if (rx < f->bb[0] || rx > f->bb[3] || rz < f->bb[2] || rz > f->bb[5] || y < f->bb[1] || y > f->bb[4]) return 0;
  for (int i = 0; i < f->n; i++) {
    NFBox b; pieceBoxRel(&f->p[i], &b);
    if (rx >= b.x0 && rx <= b.x1 && y >= b.y0 && y <= b.y1 && rz >= b.z0 && rz <= b.z1) return 1;
  }
  return 0;
}

/* ------------------------------------------------------------------------------------------ */
/* Rendering: postProcess as op tables (generated from the bytecode) */

// fortress = structure index 1 in GenerationStep.Decoration.UNDERGROUND_DECORATION (ordinal 7):
// structures of that step in registry order are ancient_city, fortress, nether_fossil (verified
// against vanilla LootTableSeed values, see struct-tools/fortress)
#define NF_FEATURE_INDEX 1
#define NF_FEATURE_STEP 7

enum { OP_END, OP_BOX, OP_FILLBOX, OP_PLACE, OP_FILLDOWN, OP_SPAWNER, OP_CHEST };
// how far the ops reach outside the piece box in y (checked by gen_tables.py; x and z stay inside)
#define NF_OPS_BELOW 1
#define NF_OPS_ABOVE 2

/* ---- GENERATED by struct-tools/fortress/gen_tables.py from the 1.21.8 bytecode; do not edit ---- */
static const int8_t nf_ops[5728] = {
  /* BRIDGE_CROSSING (exe$a), 80 ops */
  OP_FILLBOX,7,3,0,11,4,18,NF_NETHER_BRICKS,
  OP_FILLBOX,0,3,7,18,4,11,NF_NETHER_BRICKS,
  OP_FILLBOX,8,5,0,10,7,18,NF_AIR,
  OP_FILLBOX,0,5,8,18,7,10,NF_AIR,
  OP_FILLBOX,7,5,0,7,5,7,NF_NETHER_BRICKS,
  OP_FILLBOX,7,5,11,7,5,18,NF_NETHER_BRICKS,
  OP_FILLBOX,11,5,0,11,5,7,NF_NETHER_BRICKS,
  OP_FILLBOX,11,5,11,11,5,18,NF_NETHER_BRICKS,
  OP_FILLBOX,0,5,7,7,5,7,NF_NETHER_BRICKS,
  OP_FILLBOX,11,5,7,18,5,7,NF_NETHER_BRICKS,
  OP_FILLBOX,0,5,11,7,5,11,NF_NETHER_BRICKS,
  OP_FILLBOX,11,5,11,18,5,11,NF_NETHER_BRICKS,
  OP_FILLBOX,7,2,0,11,2,5,NF_NETHER_BRICKS,
  OP_FILLBOX,7,2,13,11,2,18,NF_NETHER_BRICKS,
  OP_FILLBOX,7,0,0,11,1,3,NF_NETHER_BRICKS,
  OP_FILLBOX,7,0,15,11,1,18,NF_NETHER_BRICKS,
  OP_FILLDOWN,7,-1,0,
  OP_FILLDOWN,7,-1,18,
  OP_FILLDOWN,7,-1,1,
  OP_FILLDOWN,7,-1,17,
  OP_FILLDOWN,7,-1,2,
  OP_FILLDOWN,7,-1,16,
  OP_FILLDOWN,8,-1,0,
  OP_FILLDOWN,8,-1,18,
  OP_FILLDOWN,8,-1,1,
  OP_FILLDOWN,8,-1,17,
  OP_FILLDOWN,8,-1,2,
  OP_FILLDOWN,8,-1,16,
  OP_FILLDOWN,9,-1,0,
  OP_FILLDOWN,9,-1,18,
  OP_FILLDOWN,9,-1,1,
  OP_FILLDOWN,9,-1,17,
  OP_FILLDOWN,9,-1,2,
  OP_FILLDOWN,9,-1,16,
  OP_FILLDOWN,10,-1,0,
  OP_FILLDOWN,10,-1,18,
  OP_FILLDOWN,10,-1,1,
  OP_FILLDOWN,10,-1,17,
  OP_FILLDOWN,10,-1,2,
  OP_FILLDOWN,10,-1,16,
  OP_FILLDOWN,11,-1,0,
  OP_FILLDOWN,11,-1,18,
  OP_FILLDOWN,11,-1,1,
  OP_FILLDOWN,11,-1,17,
  OP_FILLDOWN,11,-1,2,
  OP_FILLDOWN,11,-1,16,
  OP_FILLBOX,0,2,7,5,2,11,NF_NETHER_BRICKS,
  OP_FILLBOX,13,2,7,18,2,11,NF_NETHER_BRICKS,
  OP_FILLBOX,0,0,7,3,1,11,NF_NETHER_BRICKS,
  OP_FILLBOX,15,0,7,18,1,11,NF_NETHER_BRICKS,
  OP_FILLDOWN,0,-1,7,
  OP_FILLDOWN,18,-1,7,
  OP_FILLDOWN,0,-1,8,
  OP_FILLDOWN,18,-1,8,
  OP_FILLDOWN,0,-1,9,
  OP_FILLDOWN,18,-1,9,
  OP_FILLDOWN,0,-1,10,
  OP_FILLDOWN,18,-1,10,
  OP_FILLDOWN,0,-1,11,
  OP_FILLDOWN,18,-1,11,
  OP_FILLDOWN,1,-1,7,
  OP_FILLDOWN,17,-1,7,
  OP_FILLDOWN,1,-1,8,
  OP_FILLDOWN,17,-1,8,
  OP_FILLDOWN,1,-1,9,
  OP_FILLDOWN,17,-1,9,
  OP_FILLDOWN,1,-1,10,
  OP_FILLDOWN,17,-1,10,
  OP_FILLDOWN,1,-1,11,
  OP_FILLDOWN,17,-1,11,
  OP_FILLDOWN,2,-1,7,
  OP_FILLDOWN,16,-1,7,
  OP_FILLDOWN,2,-1,8,
  OP_FILLDOWN,16,-1,8,
  OP_FILLDOWN,2,-1,9,
  OP_FILLDOWN,16,-1,9,
  OP_FILLDOWN,2,-1,10,
  OP_FILLDOWN,16,-1,10,
  OP_FILLDOWN,2,-1,11,
  OP_FILLDOWN,16,-1,11,
  OP_END,
  /* BRIDGE_STRAIGHT (exe$c), 46 ops */
  OP_FILLBOX,0,3,0,4,4,18,NF_NETHER_BRICKS,
  OP_FILLBOX,1,5,0,3,7,18,NF_AIR,
  OP_FILLBOX,0,5,0,0,5,18,NF_NETHER_BRICKS,
  OP_FILLBOX,4,5,0,4,5,18,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,0,4,2,5,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,13,4,2,18,NF_NETHER_BRICKS,
  OP_FILLBOX,0,0,0,4,1,3,NF_NETHER_BRICKS,
  OP_FILLBOX,0,0,15,4,1,18,NF_NETHER_BRICKS,
  OP_FILLDOWN,0,-1,0,
  OP_FILLDOWN,0,-1,18,
  OP_FILLDOWN,0,-1,1,
  OP_FILLDOWN,0,-1,17,
  OP_FILLDOWN,0,-1,2,
  OP_FILLDOWN,0,-1,16,
  OP_FILLDOWN,1,-1,0,
  OP_FILLDOWN,1,-1,18,
  OP_FILLDOWN,1,-1,1,
  OP_FILLDOWN,1,-1,17,
  OP_FILLDOWN,1,-1,2,
  OP_FILLDOWN,1,-1,16,
  OP_FILLDOWN,2,-1,0,
  OP_FILLDOWN,2,-1,18,
  OP_FILLDOWN,2,-1,1,
  OP_FILLDOWN,2,-1,17,
  OP_FILLDOWN,2,-1,2,
  OP_FILLDOWN,2,-1,16,
  OP_FILLDOWN,3,-1,0,
  OP_FILLDOWN,3,-1,18,
  OP_FILLDOWN,3,-1,1,
  OP_FILLDOWN,3,-1,17,
  OP_FILLDOWN,3,-1,2,
  OP_FILLDOWN,3,-1,16,
  OP_FILLDOWN,4,-1,0,
  OP_FILLDOWN,4,-1,18,
  OP_FILLDOWN,4,-1,1,
  OP_FILLDOWN,4,-1,17,
  OP_FILLDOWN,4,-1,2,
  OP_FILLDOWN,4,-1,16,
  OP_FILLBOX,0,1,1,0,4,1,(NF_FENCE+7),
  OP_FILLBOX,0,3,4,0,4,4,(NF_FENCE+7),
  OP_FILLBOX,0,3,14,0,4,14,(NF_FENCE+7),
  OP_FILLBOX,0,1,17,0,4,17,(NF_FENCE+7),
  OP_FILLBOX,4,1,1,4,4,1,(NF_FENCE+13),
  OP_FILLBOX,4,3,4,4,4,4,(NF_FENCE+13),
  OP_FILLBOX,4,3,14,4,4,14,(NF_FENCE+13),
  OP_FILLBOX,4,1,17,4,4,17,(NF_FENCE+13),
  OP_END,
  /* CORRIDOR_STAIRS (exe$d), 131 ops */
  OP_FILLBOX,0,0,0,4,7,0,NF_NETHER_BRICKS,
  OP_FILLBOX,1,8,0,3,12,0,NF_AIR,
  OP_PLACE,1,8,0,NF_STAIRS_S,
  OP_PLACE,2,8,0,NF_STAIRS_S,
  OP_PLACE,3,8,0,NF_STAIRS_S,
  OP_FILLBOX,0,13,0,4,13,0,NF_NETHER_BRICKS,
  OP_FILLBOX,0,8,0,0,12,0,NF_NETHER_BRICKS,
  OP_FILLBOX,4,8,0,4,12,0,NF_NETHER_BRICKS,
  OP_FILLBOX,0,9,0,0,10,0,(NF_FENCE+5),
  OP_FILLBOX,4,9,0,4,10,0,(NF_FENCE+5),
  OP_FILLDOWN,0,-1,0,
  OP_FILLDOWN,1,-1,0,
  OP_FILLDOWN,2,-1,0,
  OP_FILLDOWN,3,-1,0,
  OP_FILLDOWN,4,-1,0,
  OP_FILLBOX,0,0,1,4,6,1,NF_NETHER_BRICKS,
  OP_FILLBOX,1,7,1,3,12,1,NF_AIR,
  OP_PLACE,1,7,1,NF_STAIRS_S,
  OP_PLACE,2,7,1,NF_STAIRS_S,
  OP_PLACE,3,7,1,NF_STAIRS_S,
  OP_FILLBOX,0,13,1,4,13,1,NF_NETHER_BRICKS,
  OP_FILLBOX,0,7,1,0,12,1,NF_NETHER_BRICKS,
  OP_FILLBOX,4,7,1,4,12,1,NF_NETHER_BRICKS,
  OP_FILLDOWN,0,-1,1,
  OP_FILLDOWN,1,-1,1,
  OP_FILLDOWN,2,-1,1,
  OP_FILLDOWN,3,-1,1,
  OP_FILLDOWN,4,-1,1,
  OP_FILLBOX,0,0,2,4,5,2,NF_NETHER_BRICKS,
  OP_FILLBOX,1,6,2,3,11,2,NF_AIR,
  OP_PLACE,1,6,2,NF_STAIRS_S,
  OP_PLACE,2,6,2,NF_STAIRS_S,
  OP_PLACE,3,6,2,NF_STAIRS_S,
  OP_FILLBOX,0,12,2,4,12,2,NF_NETHER_BRICKS,
  OP_FILLBOX,0,6,2,0,11,2,NF_NETHER_BRICKS,
  OP_FILLBOX,4,6,2,4,11,2,NF_NETHER_BRICKS,
  OP_FILLBOX,0,7,2,0,8,2,(NF_FENCE+5),
  OP_FILLBOX,4,7,2,4,8,2,(NF_FENCE+5),
  OP_FILLDOWN,0,-1,2,
  OP_FILLDOWN,1,-1,2,
  OP_FILLDOWN,2,-1,2,
  OP_FILLDOWN,3,-1,2,
  OP_FILLDOWN,4,-1,2,
  OP_FILLBOX,0,0,3,4,4,3,NF_NETHER_BRICKS,
  OP_FILLBOX,1,5,3,3,10,3,NF_AIR,
  OP_PLACE,1,5,3,NF_STAIRS_S,
  OP_PLACE,2,5,3,NF_STAIRS_S,
  OP_PLACE,3,5,3,NF_STAIRS_S,
  OP_FILLBOX,0,11,3,4,11,3,NF_NETHER_BRICKS,
  OP_FILLBOX,0,5,3,0,10,3,NF_NETHER_BRICKS,
  OP_FILLBOX,4,5,3,4,10,3,NF_NETHER_BRICKS,
  OP_FILLDOWN,0,-1,3,
  OP_FILLDOWN,1,-1,3,
  OP_FILLDOWN,2,-1,3,
  OP_FILLDOWN,3,-1,3,
  OP_FILLDOWN,4,-1,3,
  OP_FILLBOX,0,0,4,4,3,4,NF_NETHER_BRICKS,
  OP_FILLBOX,1,4,4,3,9,4,NF_AIR,
  OP_PLACE,1,4,4,NF_STAIRS_S,
  OP_PLACE,2,4,4,NF_STAIRS_S,
  OP_PLACE,3,4,4,NF_STAIRS_S,
  OP_FILLBOX,0,10,4,4,10,4,NF_NETHER_BRICKS,
  OP_FILLBOX,0,4,4,0,9,4,NF_NETHER_BRICKS,
  OP_FILLBOX,4,4,4,4,9,4,NF_NETHER_BRICKS,
  OP_FILLBOX,0,5,4,0,6,4,(NF_FENCE+5),
  OP_FILLBOX,4,5,4,4,6,4,(NF_FENCE+5),
  OP_FILLDOWN,0,-1,4,
  OP_FILLDOWN,1,-1,4,
  OP_FILLDOWN,2,-1,4,
  OP_FILLDOWN,3,-1,4,
  OP_FILLDOWN,4,-1,4,
  OP_FILLBOX,0,0,5,4,2,5,NF_NETHER_BRICKS,
  OP_FILLBOX,1,3,5,3,8,5,NF_AIR,
  OP_PLACE,1,3,5,NF_STAIRS_S,
  OP_PLACE,2,3,5,NF_STAIRS_S,
  OP_PLACE,3,3,5,NF_STAIRS_S,
  OP_FILLBOX,0,9,5,4,9,5,NF_NETHER_BRICKS,
  OP_FILLBOX,0,3,5,0,8,5,NF_NETHER_BRICKS,
  OP_FILLBOX,4,3,5,4,8,5,NF_NETHER_BRICKS,
  OP_FILLDOWN,0,-1,5,
  OP_FILLDOWN,1,-1,5,
  OP_FILLDOWN,2,-1,5,
  OP_FILLDOWN,3,-1,5,
  OP_FILLDOWN,4,-1,5,
  OP_FILLBOX,0,0,6,4,1,6,NF_NETHER_BRICKS,
  OP_FILLBOX,1,2,6,3,7,6,NF_AIR,
  OP_PLACE,1,2,6,NF_STAIRS_S,
  OP_PLACE,2,2,6,NF_STAIRS_S,
  OP_PLACE,3,2,6,NF_STAIRS_S,
  OP_FILLBOX,0,8,6,4,8,6,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,6,0,7,6,NF_NETHER_BRICKS,
  OP_FILLBOX,4,2,6,4,7,6,NF_NETHER_BRICKS,
  OP_FILLBOX,0,3,6,0,4,6,(NF_FENCE+5),
  OP_FILLBOX,4,3,6,4,4,6,(NF_FENCE+5),
  OP_FILLDOWN,0,-1,6,
  OP_FILLDOWN,1,-1,6,
  OP_FILLDOWN,2,-1,6,
  OP_FILLDOWN,3,-1,6,
  OP_FILLDOWN,4,-1,6,
  OP_FILLBOX,0,0,7,4,1,7,NF_NETHER_BRICKS,
  OP_FILLBOX,1,2,7,3,6,7,NF_AIR,
  OP_FILLBOX,0,7,7,4,7,7,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,7,0,6,7,NF_NETHER_BRICKS,
  OP_FILLBOX,4,2,7,4,6,7,NF_NETHER_BRICKS,
  OP_FILLDOWN,0,-1,7,
  OP_FILLDOWN,1,-1,7,
  OP_FILLDOWN,2,-1,7,
  OP_FILLDOWN,3,-1,7,
  OP_FILLDOWN,4,-1,7,
  OP_FILLBOX,0,0,8,4,1,8,NF_NETHER_BRICKS,
  OP_FILLBOX,1,2,8,3,5,8,NF_AIR,
  OP_FILLBOX,0,6,8,4,6,8,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,8,0,5,8,NF_NETHER_BRICKS,
  OP_FILLBOX,4,2,8,4,5,8,NF_NETHER_BRICKS,
  OP_FILLBOX,0,3,8,0,4,8,(NF_FENCE+5),
  OP_FILLBOX,4,3,8,4,4,8,(NF_FENCE+5),
  OP_FILLDOWN,0,-1,8,
  OP_FILLDOWN,1,-1,8,
  OP_FILLDOWN,2,-1,8,
  OP_FILLDOWN,3,-1,8,
  OP_FILLDOWN,4,-1,8,
  OP_FILLBOX,0,0,9,4,1,9,NF_NETHER_BRICKS,
  OP_FILLBOX,1,2,9,3,5,9,NF_AIR,
  OP_FILLBOX,0,6,9,4,6,9,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,9,0,5,9,NF_NETHER_BRICKS,
  OP_FILLBOX,4,2,9,4,5,9,NF_NETHER_BRICKS,
  OP_FILLDOWN,0,-1,9,
  OP_FILLDOWN,1,-1,9,
  OP_FILLDOWN,2,-1,9,
  OP_FILLDOWN,3,-1,9,
  OP_FILLDOWN,4,-1,9,
  OP_END,
  /* CORRIDOR_T_BALCONY (exe$e), 75 ops */
  OP_FILLBOX,0,0,0,8,1,8,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,0,8,5,8,NF_AIR,
  OP_FILLBOX,0,6,0,8,6,5,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,0,2,5,0,NF_NETHER_BRICKS,
  OP_FILLBOX,6,2,0,8,5,0,NF_NETHER_BRICKS,
  OP_FILLBOX,1,3,0,1,4,0,(NF_FENCE+10),
  OP_FILLBOX,7,3,0,7,4,0,(NF_FENCE+10),
  OP_FILLBOX,0,2,4,8,2,8,NF_NETHER_BRICKS,
  OP_FILLBOX,1,1,4,2,2,4,NF_AIR,
  OP_FILLBOX,6,1,4,7,2,4,NF_AIR,
  OP_FILLBOX,1,3,8,7,3,8,(NF_FENCE+10),
  OP_PLACE,0,3,8,(NF_FENCE+6),
  OP_PLACE,8,3,8,(NF_FENCE+12),
  OP_FILLBOX,0,3,6,0,3,7,(NF_FENCE+5),
  OP_FILLBOX,8,3,6,8,3,7,(NF_FENCE+5),
  OP_FILLBOX,0,3,4,0,5,5,NF_NETHER_BRICKS,
  OP_FILLBOX,8,3,4,8,5,5,NF_NETHER_BRICKS,
  OP_FILLBOX,1,3,5,2,5,5,NF_NETHER_BRICKS,
  OP_FILLBOX,6,3,5,7,5,5,NF_NETHER_BRICKS,
  OP_FILLBOX,1,4,5,1,5,5,(NF_FENCE+10),
  OP_FILLBOX,7,4,5,7,5,5,(NF_FENCE+10),
  OP_FILLDOWN,0,-1,0,
  OP_FILLDOWN,1,-1,0,
  OP_FILLDOWN,2,-1,0,
  OP_FILLDOWN,3,-1,0,
  OP_FILLDOWN,4,-1,0,
  OP_FILLDOWN,5,-1,0,
  OP_FILLDOWN,6,-1,0,
  OP_FILLDOWN,7,-1,0,
  OP_FILLDOWN,8,-1,0,
  OP_FILLDOWN,0,-1,1,
  OP_FILLDOWN,1,-1,1,
  OP_FILLDOWN,2,-1,1,
  OP_FILLDOWN,3,-1,1,
  OP_FILLDOWN,4,-1,1,
  OP_FILLDOWN,5,-1,1,
  OP_FILLDOWN,6,-1,1,
  OP_FILLDOWN,7,-1,1,
  OP_FILLDOWN,8,-1,1,
  OP_FILLDOWN,0,-1,2,
  OP_FILLDOWN,1,-1,2,
  OP_FILLDOWN,2,-1,2,
  OP_FILLDOWN,3,-1,2,
  OP_FILLDOWN,4,-1,2,
  OP_FILLDOWN,5,-1,2,
  OP_FILLDOWN,6,-1,2,
  OP_FILLDOWN,7,-1,2,
  OP_FILLDOWN,8,-1,2,
  OP_FILLDOWN,0,-1,3,
  OP_FILLDOWN,1,-1,3,
  OP_FILLDOWN,2,-1,3,
  OP_FILLDOWN,3,-1,3,
  OP_FILLDOWN,4,-1,3,
  OP_FILLDOWN,5,-1,3,
  OP_FILLDOWN,6,-1,3,
  OP_FILLDOWN,7,-1,3,
  OP_FILLDOWN,8,-1,3,
  OP_FILLDOWN,0,-1,4,
  OP_FILLDOWN,1,-1,4,
  OP_FILLDOWN,2,-1,4,
  OP_FILLDOWN,3,-1,4,
  OP_FILLDOWN,4,-1,4,
  OP_FILLDOWN,5,-1,4,
  OP_FILLDOWN,6,-1,4,
  OP_FILLDOWN,7,-1,4,
  OP_FILLDOWN,8,-1,4,
  OP_FILLDOWN,0,-1,5,
  OP_FILLDOWN,1,-1,5,
  OP_FILLDOWN,2,-1,5,
  OP_FILLDOWN,3,-1,5,
  OP_FILLDOWN,4,-1,5,
  OP_FILLDOWN,5,-1,5,
  OP_FILLDOWN,6,-1,5,
  OP_FILLDOWN,7,-1,5,
  OP_FILLDOWN,8,-1,5,
  OP_END,
  /* CASTLE_ENTRANCE (exe$f), 162 ops */
  OP_FILLBOX,0,3,0,12,4,12,NF_NETHER_BRICKS,
  OP_FILLBOX,0,5,0,12,13,12,NF_AIR,
  OP_FILLBOX,0,5,0,1,12,12,NF_NETHER_BRICKS,
  OP_FILLBOX,11,5,0,12,12,12,NF_NETHER_BRICKS,
  OP_FILLBOX,2,5,11,4,12,12,NF_NETHER_BRICKS,
  OP_FILLBOX,8,5,11,10,12,12,NF_NETHER_BRICKS,
  OP_FILLBOX,5,9,11,7,12,12,NF_NETHER_BRICKS,
  OP_FILLBOX,2,5,0,4,12,1,NF_NETHER_BRICKS,
  OP_FILLBOX,8,5,0,10,12,1,NF_NETHER_BRICKS,
  OP_FILLBOX,5,9,0,7,12,1,NF_NETHER_BRICKS,
  OP_FILLBOX,2,11,2,10,12,10,NF_NETHER_BRICKS,
  OP_FILLBOX,5,8,0,7,8,0,(NF_FENCE+0),
  OP_FILLBOX,1,10,0,1,11,0,(NF_FENCE+10),
  OP_FILLBOX,1,10,12,1,11,12,(NF_FENCE+10),
  OP_FILLBOX,0,10,1,0,11,1,(NF_FENCE+5),
  OP_FILLBOX,12,10,1,12,11,1,(NF_FENCE+5),
  OP_PLACE,1,13,0,NF_NETHER_BRICKS,
  OP_PLACE,1,13,12,NF_NETHER_BRICKS,
  OP_PLACE,0,13,1,NF_NETHER_BRICKS,
  OP_PLACE,12,13,1,NF_NETHER_BRICKS,
  OP_PLACE,2,13,0,(NF_FENCE+10),
  OP_PLACE,2,13,12,(NF_FENCE+10),
  OP_PLACE,0,13,2,(NF_FENCE+5),
  OP_PLACE,12,13,2,(NF_FENCE+5),
  OP_FILLBOX,3,10,0,3,11,0,(NF_FENCE+10),
  OP_FILLBOX,3,10,12,3,11,12,(NF_FENCE+10),
  OP_FILLBOX,0,10,3,0,11,3,(NF_FENCE+5),
  OP_FILLBOX,12,10,3,12,11,3,(NF_FENCE+5),
  OP_PLACE,3,13,0,NF_NETHER_BRICKS,
  OP_PLACE,3,13,12,NF_NETHER_BRICKS,
  OP_PLACE,0,13,3,NF_NETHER_BRICKS,
  OP_PLACE,12,13,3,NF_NETHER_BRICKS,
  OP_PLACE,4,13,0,(NF_FENCE+10),
  OP_PLACE,4,13,12,(NF_FENCE+10),
  OP_PLACE,0,13,4,(NF_FENCE+5),
  OP_PLACE,12,13,4,(NF_FENCE+5),
  OP_FILLBOX,5,10,0,5,11,0,(NF_FENCE+10),
  OP_FILLBOX,5,10,12,5,11,12,(NF_FENCE+10),
  OP_FILLBOX,0,10,5,0,11,5,(NF_FENCE+5),
  OP_FILLBOX,12,10,5,12,11,5,(NF_FENCE+5),
  OP_PLACE,5,13,0,NF_NETHER_BRICKS,
  OP_PLACE,5,13,12,NF_NETHER_BRICKS,
  OP_PLACE,0,13,5,NF_NETHER_BRICKS,
  OP_PLACE,12,13,5,NF_NETHER_BRICKS,
  OP_PLACE,6,13,0,(NF_FENCE+10),
  OP_PLACE,6,13,12,(NF_FENCE+10),
  OP_PLACE,0,13,6,(NF_FENCE+5),
  OP_PLACE,12,13,6,(NF_FENCE+5),
  OP_FILLBOX,7,10,0,7,11,0,(NF_FENCE+10),
  OP_FILLBOX,7,10,12,7,11,12,(NF_FENCE+10),
  OP_FILLBOX,0,10,7,0,11,7,(NF_FENCE+5),
  OP_FILLBOX,12,10,7,12,11,7,(NF_FENCE+5),
  OP_PLACE,7,13,0,NF_NETHER_BRICKS,
  OP_PLACE,7,13,12,NF_NETHER_BRICKS,
  OP_PLACE,0,13,7,NF_NETHER_BRICKS,
  OP_PLACE,12,13,7,NF_NETHER_BRICKS,
  OP_PLACE,8,13,0,(NF_FENCE+10),
  OP_PLACE,8,13,12,(NF_FENCE+10),
  OP_PLACE,0,13,8,(NF_FENCE+5),
  OP_PLACE,12,13,8,(NF_FENCE+5),
  OP_FILLBOX,9,10,0,9,11,0,(NF_FENCE+10),
  OP_FILLBOX,9,10,12,9,11,12,(NF_FENCE+10),
  OP_FILLBOX,0,10,9,0,11,9,(NF_FENCE+5),
  OP_FILLBOX,12,10,9,12,11,9,(NF_FENCE+5),
  OP_PLACE,9,13,0,NF_NETHER_BRICKS,
  OP_PLACE,9,13,12,NF_NETHER_BRICKS,
  OP_PLACE,0,13,9,NF_NETHER_BRICKS,
  OP_PLACE,12,13,9,NF_NETHER_BRICKS,
  OP_PLACE,10,13,0,(NF_FENCE+10),
  OP_PLACE,10,13,12,(NF_FENCE+10),
  OP_PLACE,0,13,10,(NF_FENCE+5),
  OP_PLACE,12,13,10,(NF_FENCE+5),
  OP_FILLBOX,11,10,0,11,11,0,(NF_FENCE+10),
  OP_FILLBOX,11,10,12,11,11,12,(NF_FENCE+10),
  OP_FILLBOX,0,10,11,0,11,11,(NF_FENCE+5),
  OP_FILLBOX,12,10,11,12,11,11,(NF_FENCE+5),
  OP_PLACE,11,13,0,NF_NETHER_BRICKS,
  OP_PLACE,11,13,12,NF_NETHER_BRICKS,
  OP_PLACE,0,13,11,NF_NETHER_BRICKS,
  OP_PLACE,12,13,11,NF_NETHER_BRICKS,
  OP_PLACE,0,13,0,(NF_FENCE+3),
  OP_PLACE,0,13,12,(NF_FENCE+6),
  OP_PLACE,12,13,12,(NF_FENCE+12),
  OP_PLACE,12,13,0,(NF_FENCE+9),
  OP_FILLBOX,1,7,3,1,8,3,(NF_FENCE+13),
  OP_FILLBOX,11,7,3,11,8,3,(NF_FENCE+7),
  OP_FILLBOX,1,7,5,1,8,5,(NF_FENCE+13),
  OP_FILLBOX,11,7,5,11,8,5,(NF_FENCE+7),
  OP_FILLBOX,1,7,7,1,8,7,(NF_FENCE+13),
  OP_FILLBOX,11,7,7,11,8,7,(NF_FENCE+7),
  OP_FILLBOX,1,7,9,1,8,9,(NF_FENCE+13),
  OP_FILLBOX,11,7,9,11,8,9,(NF_FENCE+7),
  OP_FILLBOX,4,2,0,8,2,12,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,4,12,2,8,NF_NETHER_BRICKS,
  OP_FILLBOX,4,0,0,8,1,3,NF_NETHER_BRICKS,
  OP_FILLBOX,4,0,9,8,1,12,NF_NETHER_BRICKS,
  OP_FILLBOX,0,0,4,3,1,8,NF_NETHER_BRICKS,
  OP_FILLBOX,9,0,4,12,1,8,NF_NETHER_BRICKS,
  OP_FILLDOWN,4,-1,0,
  OP_FILLDOWN,4,-1,12,
  OP_FILLDOWN,4,-1,1,
  OP_FILLDOWN,4,-1,11,
  OP_FILLDOWN,4,-1,2,
  OP_FILLDOWN,4,-1,10,
  OP_FILLDOWN,5,-1,0,
  OP_FILLDOWN,5,-1,12,
  OP_FILLDOWN,5,-1,1,
  OP_FILLDOWN,5,-1,11,
  OP_FILLDOWN,5,-1,2,
  OP_FILLDOWN,5,-1,10,
  OP_FILLDOWN,6,-1,0,
  OP_FILLDOWN,6,-1,12,
  OP_FILLDOWN,6,-1,1,
  OP_FILLDOWN,6,-1,11,
  OP_FILLDOWN,6,-1,2,
  OP_FILLDOWN,6,-1,10,
  OP_FILLDOWN,7,-1,0,
  OP_FILLDOWN,7,-1,12,
  OP_FILLDOWN,7,-1,1,
  OP_FILLDOWN,7,-1,11,
  OP_FILLDOWN,7,-1,2,
  OP_FILLDOWN,7,-1,10,
  OP_FILLDOWN,8,-1,0,
  OP_FILLDOWN,8,-1,12,
  OP_FILLDOWN,8,-1,1,
  OP_FILLDOWN,8,-1,11,
  OP_FILLDOWN,8,-1,2,
  OP_FILLDOWN,8,-1,10,
  OP_FILLDOWN,0,-1,4,
  OP_FILLDOWN,12,-1,4,
  OP_FILLDOWN,0,-1,5,
  OP_FILLDOWN,12,-1,5,
  OP_FILLDOWN,0,-1,6,
  OP_FILLDOWN,12,-1,6,
  OP_FILLDOWN,0,-1,7,
  OP_FILLDOWN,12,-1,7,
  OP_FILLDOWN,0,-1,8,
  OP_FILLDOWN,12,-1,8,
  OP_FILLDOWN,1,-1,4,
  OP_FILLDOWN,11,-1,4,
  OP_FILLDOWN,1,-1,5,
  OP_FILLDOWN,11,-1,5,
  OP_FILLDOWN,1,-1,6,
  OP_FILLDOWN,11,-1,6,
  OP_FILLDOWN,1,-1,7,
  OP_FILLDOWN,11,-1,7,
  OP_FILLDOWN,1,-1,8,
  OP_FILLDOWN,11,-1,8,
  OP_FILLDOWN,2,-1,4,
  OP_FILLDOWN,10,-1,4,
  OP_FILLDOWN,2,-1,5,
  OP_FILLDOWN,10,-1,5,
  OP_FILLDOWN,2,-1,6,
  OP_FILLDOWN,10,-1,6,
  OP_FILLDOWN,2,-1,7,
  OP_FILLDOWN,10,-1,7,
  OP_FILLDOWN,2,-1,8,
  OP_FILLDOWN,10,-1,8,
  OP_FILLBOX,5,5,5,7,5,7,NF_NETHER_BRICKS,
  OP_FILLBOX,6,1,6,6,4,6,NF_AIR,
  OP_PLACE,6,0,6,NF_NETHER_BRICKS,
  OP_PLACE,6,5,6,NF_LAVA,
  OP_END,
  /* SMALL_CORRIDOR_CROSSING (exe$g), 32 ops */
  OP_FILLBOX,0,0,0,4,1,4,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,0,4,5,4,NF_AIR,
  OP_FILLBOX,0,2,0,0,5,0,NF_NETHER_BRICKS,
  OP_FILLBOX,4,2,0,4,5,0,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,4,0,5,4,NF_NETHER_BRICKS,
  OP_FILLBOX,4,2,4,4,5,4,NF_NETHER_BRICKS,
  OP_FILLBOX,0,6,0,4,6,4,NF_NETHER_BRICKS,
  OP_FILLDOWN,0,-1,0,
  OP_FILLDOWN,0,-1,1,
  OP_FILLDOWN,0,-1,2,
  OP_FILLDOWN,0,-1,3,
  OP_FILLDOWN,0,-1,4,
  OP_FILLDOWN,1,-1,0,
  OP_FILLDOWN,1,-1,1,
  OP_FILLDOWN,1,-1,2,
  OP_FILLDOWN,1,-1,3,
  OP_FILLDOWN,1,-1,4,
  OP_FILLDOWN,2,-1,0,
  OP_FILLDOWN,2,-1,1,
  OP_FILLDOWN,2,-1,2,
  OP_FILLDOWN,2,-1,3,
  OP_FILLDOWN,2,-1,4,
  OP_FILLDOWN,3,-1,0,
  OP_FILLDOWN,3,-1,1,
  OP_FILLDOWN,3,-1,2,
  OP_FILLDOWN,3,-1,3,
  OP_FILLDOWN,3,-1,4,
  OP_FILLDOWN,4,-1,0,
  OP_FILLDOWN,4,-1,1,
  OP_FILLDOWN,4,-1,2,
  OP_FILLDOWN,4,-1,3,
  OP_FILLDOWN,4,-1,4,
  OP_END,
  /* SMALL_CORRIDOR_LEFT_TURN (exe$h), 36 ops */
  OP_FILLBOX,0,0,0,4,1,4,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,0,4,5,4,NF_AIR,
  OP_FILLBOX,4,2,0,4,5,4,NF_NETHER_BRICKS,
  OP_FILLBOX,4,3,1,4,4,1,(NF_FENCE+5),
  OP_FILLBOX,4,3,3,4,4,3,(NF_FENCE+5),
  OP_FILLBOX,0,2,0,0,5,0,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,4,3,5,4,NF_NETHER_BRICKS,
  OP_FILLBOX,1,3,4,1,4,4,(NF_FENCE+10),
  OP_FILLBOX,3,3,4,3,4,4,(NF_FENCE+10),
  OP_CHEST,3,2,3,2,
  OP_FILLBOX,0,6,0,4,6,4,NF_NETHER_BRICKS,
  OP_FILLDOWN,0,-1,0,
  OP_FILLDOWN,0,-1,1,
  OP_FILLDOWN,0,-1,2,
  OP_FILLDOWN,0,-1,3,
  OP_FILLDOWN,0,-1,4,
  OP_FILLDOWN,1,-1,0,
  OP_FILLDOWN,1,-1,1,
  OP_FILLDOWN,1,-1,2,
  OP_FILLDOWN,1,-1,3,
  OP_FILLDOWN,1,-1,4,
  OP_FILLDOWN,2,-1,0,
  OP_FILLDOWN,2,-1,1,
  OP_FILLDOWN,2,-1,2,
  OP_FILLDOWN,2,-1,3,
  OP_FILLDOWN,2,-1,4,
  OP_FILLDOWN,3,-1,0,
  OP_FILLDOWN,3,-1,1,
  OP_FILLDOWN,3,-1,2,
  OP_FILLDOWN,3,-1,3,
  OP_FILLDOWN,3,-1,4,
  OP_FILLDOWN,4,-1,0,
  OP_FILLDOWN,4,-1,1,
  OP_FILLDOWN,4,-1,2,
  OP_FILLDOWN,4,-1,3,
  OP_FILLDOWN,4,-1,4,
  OP_END,
  /* SMALL_CORRIDOR (exe$i), 34 ops */
  OP_FILLBOX,0,0,0,4,1,4,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,0,4,5,4,NF_AIR,
  OP_FILLBOX,0,2,0,0,5,4,NF_NETHER_BRICKS,
  OP_FILLBOX,4,2,0,4,5,4,NF_NETHER_BRICKS,
  OP_FILLBOX,0,3,1,0,4,1,(NF_FENCE+5),
  OP_FILLBOX,0,3,3,0,4,3,(NF_FENCE+5),
  OP_FILLBOX,4,3,1,4,4,1,(NF_FENCE+5),
  OP_FILLBOX,4,3,3,4,4,3,(NF_FENCE+5),
  OP_FILLBOX,0,6,0,4,6,4,NF_NETHER_BRICKS,
  OP_FILLDOWN,0,-1,0,
  OP_FILLDOWN,0,-1,1,
  OP_FILLDOWN,0,-1,2,
  OP_FILLDOWN,0,-1,3,
  OP_FILLDOWN,0,-1,4,
  OP_FILLDOWN,1,-1,0,
  OP_FILLDOWN,1,-1,1,
  OP_FILLDOWN,1,-1,2,
  OP_FILLDOWN,1,-1,3,
  OP_FILLDOWN,1,-1,4,
  OP_FILLDOWN,2,-1,0,
  OP_FILLDOWN,2,-1,1,
  OP_FILLDOWN,2,-1,2,
  OP_FILLDOWN,2,-1,3,
  OP_FILLDOWN,2,-1,4,
  OP_FILLDOWN,3,-1,0,
  OP_FILLDOWN,3,-1,1,
  OP_FILLDOWN,3,-1,2,
  OP_FILLDOWN,3,-1,3,
  OP_FILLDOWN,3,-1,4,
  OP_FILLDOWN,4,-1,0,
  OP_FILLDOWN,4,-1,1,
  OP_FILLDOWN,4,-1,2,
  OP_FILLDOWN,4,-1,3,
  OP_FILLDOWN,4,-1,4,
  OP_END,
  /* SMALL_CORRIDOR_RIGHT_TURN (exe$j), 36 ops */
  OP_FILLBOX,0,0,0,4,1,4,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,0,4,5,4,NF_AIR,
  OP_FILLBOX,0,2,0,0,5,4,NF_NETHER_BRICKS,
  OP_FILLBOX,0,3,1,0,4,1,(NF_FENCE+5),
  OP_FILLBOX,0,3,3,0,4,3,(NF_FENCE+5),
  OP_FILLBOX,4,2,0,4,5,0,NF_NETHER_BRICKS,
  OP_FILLBOX,1,2,4,4,5,4,NF_NETHER_BRICKS,
  OP_FILLBOX,1,3,4,1,4,4,(NF_FENCE+10),
  OP_FILLBOX,3,3,4,3,4,4,(NF_FENCE+10),
  OP_CHEST,1,2,3,138,
  OP_FILLBOX,0,6,0,4,6,4,NF_NETHER_BRICKS,
  OP_FILLDOWN,0,-1,0,
  OP_FILLDOWN,0,-1,1,
  OP_FILLDOWN,0,-1,2,
  OP_FILLDOWN,0,-1,3,
  OP_FILLDOWN,0,-1,4,
  OP_FILLDOWN,1,-1,0,
  OP_FILLDOWN,1,-1,1,
  OP_FILLDOWN,1,-1,2,
  OP_FILLDOWN,1,-1,3,
  OP_FILLDOWN,1,-1,4,
  OP_FILLDOWN,2,-1,0,
  OP_FILLDOWN,2,-1,1,
  OP_FILLDOWN,2,-1,2,
  OP_FILLDOWN,2,-1,3,
  OP_FILLDOWN,2,-1,4,
  OP_FILLDOWN,3,-1,0,
  OP_FILLDOWN,3,-1,1,
  OP_FILLDOWN,3,-1,2,
  OP_FILLDOWN,3,-1,3,
  OP_FILLDOWN,3,-1,4,
  OP_FILLDOWN,4,-1,0,
  OP_FILLDOWN,4,-1,1,
  OP_FILLDOWN,4,-1,2,
  OP_FILLDOWN,4,-1,3,
  OP_FILLDOWN,4,-1,4,
  OP_END,
  /* CASTLE_STALK_ROOM (exe$k), 214 ops */
  OP_FILLBOX,0,3,0,12,4,12,NF_NETHER_BRICKS,
  OP_FILLBOX,0,5,0,12,13,12,NF_AIR,
  OP_FILLBOX,0,5,0,1,12,12,NF_NETHER_BRICKS,
  OP_FILLBOX,11,5,0,12,12,12,NF_NETHER_BRICKS,
  OP_FILLBOX,2,5,11,4,12,12,NF_NETHER_BRICKS,
  OP_FILLBOX,8,5,11,10,12,12,NF_NETHER_BRICKS,
  OP_FILLBOX,5,9,11,7,12,12,NF_NETHER_BRICKS,
  OP_FILLBOX,2,5,0,4,12,1,NF_NETHER_BRICKS,
  OP_FILLBOX,8,5,0,10,12,1,NF_NETHER_BRICKS,
  OP_FILLBOX,5,9,0,7,12,1,NF_NETHER_BRICKS,
  OP_FILLBOX,2,11,2,10,12,10,NF_NETHER_BRICKS,
  OP_FILLBOX,1,10,0,1,11,0,(NF_FENCE+10),
  OP_FILLBOX,1,10,12,1,11,12,(NF_FENCE+10),
  OP_FILLBOX,0,10,1,0,11,1,(NF_FENCE+5),
  OP_FILLBOX,12,10,1,12,11,1,(NF_FENCE+5),
  OP_PLACE,1,13,0,NF_NETHER_BRICKS,
  OP_PLACE,1,13,12,NF_NETHER_BRICKS,
  OP_PLACE,0,13,1,NF_NETHER_BRICKS,
  OP_PLACE,12,13,1,NF_NETHER_BRICKS,
  OP_PLACE,2,13,0,(NF_FENCE+10),
  OP_PLACE,2,13,12,(NF_FENCE+10),
  OP_PLACE,0,13,2,(NF_FENCE+5),
  OP_PLACE,12,13,2,(NF_FENCE+5),
  OP_FILLBOX,3,10,0,3,11,0,(NF_FENCE+10),
  OP_FILLBOX,3,10,12,3,11,12,(NF_FENCE+10),
  OP_FILLBOX,0,10,3,0,11,3,(NF_FENCE+5),
  OP_FILLBOX,12,10,3,12,11,3,(NF_FENCE+5),
  OP_PLACE,3,13,0,NF_NETHER_BRICKS,
  OP_PLACE,3,13,12,NF_NETHER_BRICKS,
  OP_PLACE,0,13,3,NF_NETHER_BRICKS,
  OP_PLACE,12,13,3,NF_NETHER_BRICKS,
  OP_PLACE,4,13,0,(NF_FENCE+10),
  OP_PLACE,4,13,12,(NF_FENCE+10),
  OP_PLACE,0,13,4,(NF_FENCE+5),
  OP_PLACE,12,13,4,(NF_FENCE+5),
  OP_FILLBOX,5,10,0,5,11,0,(NF_FENCE+10),
  OP_FILLBOX,5,10,12,5,11,12,(NF_FENCE+10),
  OP_FILLBOX,0,10,5,0,11,5,(NF_FENCE+5),
  OP_FILLBOX,12,10,5,12,11,5,(NF_FENCE+5),
  OP_PLACE,5,13,0,NF_NETHER_BRICKS,
  OP_PLACE,5,13,12,NF_NETHER_BRICKS,
  OP_PLACE,0,13,5,NF_NETHER_BRICKS,
  OP_PLACE,12,13,5,NF_NETHER_BRICKS,
  OP_PLACE,6,13,0,(NF_FENCE+10),
  OP_PLACE,6,13,12,(NF_FENCE+10),
  OP_PLACE,0,13,6,(NF_FENCE+5),
  OP_PLACE,12,13,6,(NF_FENCE+5),
  OP_FILLBOX,7,10,0,7,11,0,(NF_FENCE+10),
  OP_FILLBOX,7,10,12,7,11,12,(NF_FENCE+10),
  OP_FILLBOX,0,10,7,0,11,7,(NF_FENCE+5),
  OP_FILLBOX,12,10,7,12,11,7,(NF_FENCE+5),
  OP_PLACE,7,13,0,NF_NETHER_BRICKS,
  OP_PLACE,7,13,12,NF_NETHER_BRICKS,
  OP_PLACE,0,13,7,NF_NETHER_BRICKS,
  OP_PLACE,12,13,7,NF_NETHER_BRICKS,
  OP_PLACE,8,13,0,(NF_FENCE+10),
  OP_PLACE,8,13,12,(NF_FENCE+10),
  OP_PLACE,0,13,8,(NF_FENCE+5),
  OP_PLACE,12,13,8,(NF_FENCE+5),
  OP_FILLBOX,9,10,0,9,11,0,(NF_FENCE+10),
  OP_FILLBOX,9,10,12,9,11,12,(NF_FENCE+10),
  OP_FILLBOX,0,10,9,0,11,9,(NF_FENCE+5),
  OP_FILLBOX,12,10,9,12,11,9,(NF_FENCE+5),
  OP_PLACE,9,13,0,NF_NETHER_BRICKS,
  OP_PLACE,9,13,12,NF_NETHER_BRICKS,
  OP_PLACE,0,13,9,NF_NETHER_BRICKS,
  OP_PLACE,12,13,9,NF_NETHER_BRICKS,
  OP_PLACE,10,13,0,(NF_FENCE+10),
  OP_PLACE,10,13,12,(NF_FENCE+10),
  OP_PLACE,0,13,10,(NF_FENCE+5),
  OP_PLACE,12,13,10,(NF_FENCE+5),
  OP_FILLBOX,11,10,0,11,11,0,(NF_FENCE+10),
  OP_FILLBOX,11,10,12,11,11,12,(NF_FENCE+10),
  OP_FILLBOX,0,10,11,0,11,11,(NF_FENCE+5),
  OP_FILLBOX,12,10,11,12,11,11,(NF_FENCE+5),
  OP_PLACE,11,13,0,NF_NETHER_BRICKS,
  OP_PLACE,11,13,12,NF_NETHER_BRICKS,
  OP_PLACE,0,13,11,NF_NETHER_BRICKS,
  OP_PLACE,12,13,11,NF_NETHER_BRICKS,
  OP_PLACE,0,13,0,(NF_FENCE+3),
  OP_PLACE,0,13,12,(NF_FENCE+6),
  OP_PLACE,12,13,12,(NF_FENCE+12),
  OP_PLACE,12,13,0,(NF_FENCE+9),
  OP_FILLBOX,1,7,3,1,8,3,(NF_FENCE+13),
  OP_FILLBOX,11,7,3,11,8,3,(NF_FENCE+7),
  OP_FILLBOX,1,7,5,1,8,5,(NF_FENCE+13),
  OP_FILLBOX,11,7,5,11,8,5,(NF_FENCE+7),
  OP_FILLBOX,1,7,7,1,8,7,(NF_FENCE+13),
  OP_FILLBOX,11,7,7,11,8,7,(NF_FENCE+7),
  OP_FILLBOX,1,7,9,1,8,9,(NF_FENCE+13),
  OP_FILLBOX,11,7,9,11,8,9,(NF_FENCE+7),
  OP_PLACE,5,5,4,NF_STAIRS_N,
  OP_PLACE,6,5,4,NF_STAIRS_N,
  OP_PLACE,7,5,4,NF_STAIRS_N,
  OP_PLACE,5,6,5,NF_STAIRS_N,
  OP_PLACE,6,6,5,NF_STAIRS_N,
  OP_PLACE,7,6,5,NF_STAIRS_N,
  OP_FILLBOX,5,5,5,7,5,5,NF_NETHER_BRICKS,
  OP_FILLBOX,5,7,5,7,10,5,NF_AIR,
  OP_PLACE,5,7,6,NF_STAIRS_N,
  OP_PLACE,6,7,6,NF_STAIRS_N,
  OP_PLACE,7,7,6,NF_STAIRS_N,
  OP_FILLBOX,5,5,6,7,6,6,NF_NETHER_BRICKS,
  OP_FILLBOX,5,8,6,7,11,6,NF_AIR,
  OP_PLACE,5,8,7,NF_STAIRS_N,
  OP_PLACE,6,8,7,NF_STAIRS_N,
  OP_PLACE,7,8,7,NF_STAIRS_N,
  OP_FILLBOX,5,5,7,7,7,7,NF_NETHER_BRICKS,
  OP_FILLBOX,5,9,7,7,12,7,NF_AIR,
  OP_PLACE,5,9,8,NF_STAIRS_N,
  OP_PLACE,6,9,8,NF_STAIRS_N,
  OP_PLACE,7,9,8,NF_STAIRS_N,
  OP_FILLBOX,5,5,8,7,8,8,NF_NETHER_BRICKS,
  OP_FILLBOX,5,10,8,7,13,8,NF_AIR,
  OP_PLACE,5,10,9,NF_STAIRS_N,
  OP_PLACE,6,10,9,NF_STAIRS_N,
  OP_PLACE,7,10,9,NF_STAIRS_N,
  OP_FILLBOX,5,8,9,7,9,9,NF_NETHER_BRICKS,
  OP_FILLBOX,5,11,9,7,14,9,NF_AIR,
  OP_PLACE,5,11,10,NF_STAIRS_N,
  OP_PLACE,6,11,10,NF_STAIRS_N,
  OP_PLACE,7,11,10,NF_STAIRS_N,
  OP_FILLBOX,5,8,10,7,10,10,NF_NETHER_BRICKS,
  OP_FILLBOX,5,12,10,7,15,10,NF_AIR,
  OP_PLACE,5,12,11,NF_STAIRS_N,
  OP_PLACE,6,12,11,NF_STAIRS_N,
  OP_PLACE,7,12,11,NF_STAIRS_N,
  OP_FILLBOX,5,6,7,5,7,7,(NF_FENCE+7),
  OP_FILLBOX,7,6,7,7,7,7,(NF_FENCE+13),
  OP_FILLBOX,5,13,12,7,13,12,NF_AIR,
  OP_FILLBOX,2,5,2,3,5,3,NF_NETHER_BRICKS,
  OP_FILLBOX,2,5,9,3,5,10,NF_NETHER_BRICKS,
  OP_FILLBOX,2,5,4,2,5,8,NF_NETHER_BRICKS,
  OP_FILLBOX,9,5,2,10,5,3,NF_NETHER_BRICKS,
  OP_FILLBOX,9,5,9,10,5,10,NF_NETHER_BRICKS,
  OP_FILLBOX,10,5,4,10,5,8,NF_NETHER_BRICKS,
  OP_PLACE,4,5,2,NF_STAIRS_W,
  OP_PLACE,4,5,3,NF_STAIRS_W,
  OP_PLACE,4,5,9,NF_STAIRS_W,
  OP_PLACE,4,5,10,NF_STAIRS_W,
  OP_PLACE,8,5,2,NF_STAIRS_E,
  OP_PLACE,8,5,3,NF_STAIRS_E,
  OP_PLACE,8,5,9,NF_STAIRS_E,
  OP_PLACE,8,5,10,NF_STAIRS_E,
  OP_FILLBOX,3,4,4,4,4,8,NF_SOUL_SAND,
  OP_FILLBOX,8,4,4,9,4,8,NF_SOUL_SAND,
  OP_FILLBOX,3,5,4,4,5,8,NF_NETHER_WART,
  OP_FILLBOX,8,5,4,9,5,8,NF_NETHER_WART,
  OP_FILLBOX,4,2,0,8,2,12,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,4,12,2,8,NF_NETHER_BRICKS,
  OP_FILLBOX,4,0,0,8,1,3,NF_NETHER_BRICKS,
  OP_FILLBOX,4,0,9,8,1,12,NF_NETHER_BRICKS,
  OP_FILLBOX,0,0,4,3,1,8,NF_NETHER_BRICKS,
  OP_FILLBOX,9,0,4,12,1,8,NF_NETHER_BRICKS,
  OP_FILLDOWN,4,-1,0,
  OP_FILLDOWN,4,-1,12,
  OP_FILLDOWN,4,-1,1,
  OP_FILLDOWN,4,-1,11,
  OP_FILLDOWN,4,-1,2,
  OP_FILLDOWN,4,-1,10,
  OP_FILLDOWN,5,-1,0,
  OP_FILLDOWN,5,-1,12,
  OP_FILLDOWN,5,-1,1,
  OP_FILLDOWN,5,-1,11,
  OP_FILLDOWN,5,-1,2,
  OP_FILLDOWN,5,-1,10,
  OP_FILLDOWN,6,-1,0,
  OP_FILLDOWN,6,-1,12,
  OP_FILLDOWN,6,-1,1,
  OP_FILLDOWN,6,-1,11,
  OP_FILLDOWN,6,-1,2,
  OP_FILLDOWN,6,-1,10,
  OP_FILLDOWN,7,-1,0,
  OP_FILLDOWN,7,-1,12,
  OP_FILLDOWN,7,-1,1,
  OP_FILLDOWN,7,-1,11,
  OP_FILLDOWN,7,-1,2,
  OP_FILLDOWN,7,-1,10,
  OP_FILLDOWN,8,-1,0,
  OP_FILLDOWN,8,-1,12,
  OP_FILLDOWN,8,-1,1,
  OP_FILLDOWN,8,-1,11,
  OP_FILLDOWN,8,-1,2,
  OP_FILLDOWN,8,-1,10,
  OP_FILLDOWN,0,-1,4,
  OP_FILLDOWN,12,-1,4,
  OP_FILLDOWN,0,-1,5,
  OP_FILLDOWN,12,-1,5,
  OP_FILLDOWN,0,-1,6,
  OP_FILLDOWN,12,-1,6,
  OP_FILLDOWN,0,-1,7,
  OP_FILLDOWN,12,-1,7,
  OP_FILLDOWN,0,-1,8,
  OP_FILLDOWN,12,-1,8,
  OP_FILLDOWN,1,-1,4,
  OP_FILLDOWN,11,-1,4,
  OP_FILLDOWN,1,-1,5,
  OP_FILLDOWN,11,-1,5,
  OP_FILLDOWN,1,-1,6,
  OP_FILLDOWN,11,-1,6,
  OP_FILLDOWN,1,-1,7,
  OP_FILLDOWN,11,-1,7,
  OP_FILLDOWN,1,-1,8,
  OP_FILLDOWN,11,-1,8,
  OP_FILLDOWN,2,-1,4,
  OP_FILLDOWN,10,-1,4,
  OP_FILLDOWN,2,-1,5,
  OP_FILLDOWN,10,-1,5,
  OP_FILLDOWN,2,-1,6,
  OP_FILLDOWN,10,-1,6,
  OP_FILLDOWN,2,-1,7,
  OP_FILLDOWN,10,-1,7,
  OP_FILLDOWN,2,-1,8,
  OP_FILLDOWN,10,-1,8,
  OP_END,
  /* MONSTER_THRONE (exe$l), 77 ops */
  OP_FILLBOX,0,2,0,6,7,7,NF_AIR,
  OP_FILLBOX,1,0,0,5,1,7,NF_NETHER_BRICKS,
  OP_FILLBOX,1,2,1,5,2,7,NF_NETHER_BRICKS,
  OP_FILLBOX,1,3,2,5,3,7,NF_NETHER_BRICKS,
  OP_FILLBOX,1,4,3,5,4,7,NF_NETHER_BRICKS,
  OP_FILLBOX,1,2,0,1,4,2,NF_NETHER_BRICKS,
  OP_FILLBOX,5,2,0,5,4,2,NF_NETHER_BRICKS,
  OP_FILLBOX,1,5,2,1,5,3,NF_NETHER_BRICKS,
  OP_FILLBOX,5,5,2,5,5,3,NF_NETHER_BRICKS,
  OP_FILLBOX,0,5,3,0,5,8,NF_NETHER_BRICKS,
  OP_FILLBOX,6,5,3,6,5,8,NF_NETHER_BRICKS,
  OP_FILLBOX,1,5,8,5,5,8,NF_NETHER_BRICKS,
  OP_PLACE,1,6,3,(NF_FENCE+8),
  OP_PLACE,5,6,3,(NF_FENCE+2),
  OP_PLACE,0,6,3,(NF_FENCE+3),
  OP_PLACE,6,6,3,(NF_FENCE+9),
  OP_FILLBOX,0,6,4,0,6,7,(NF_FENCE+5),
  OP_FILLBOX,6,6,4,6,6,7,(NF_FENCE+5),
  OP_PLACE,0,6,8,(NF_FENCE+6),
  OP_PLACE,6,6,8,(NF_FENCE+12),
  OP_FILLBOX,1,6,8,5,6,8,(NF_FENCE+10),
  OP_PLACE,1,7,8,(NF_FENCE+2),
  OP_FILLBOX,2,7,8,4,7,8,(NF_FENCE+10),
  OP_PLACE,5,7,8,(NF_FENCE+8),
  OP_PLACE,2,8,8,(NF_FENCE+2),
  OP_PLACE,3,8,8,(NF_FENCE+10),
  OP_PLACE,4,8,8,(NF_FENCE+8),
  OP_SPAWNER,3,5,5,
  OP_FILLDOWN,0,-1,0,
  OP_FILLDOWN,0,-1,1,
  OP_FILLDOWN,0,-1,2,
  OP_FILLDOWN,0,-1,3,
  OP_FILLDOWN,0,-1,4,
  OP_FILLDOWN,0,-1,5,
  OP_FILLDOWN,0,-1,6,
  OP_FILLDOWN,1,-1,0,
  OP_FILLDOWN,1,-1,1,
  OP_FILLDOWN,1,-1,2,
  OP_FILLDOWN,1,-1,3,
  OP_FILLDOWN,1,-1,4,
  OP_FILLDOWN,1,-1,5,
  OP_FILLDOWN,1,-1,6,
  OP_FILLDOWN,2,-1,0,
  OP_FILLDOWN,2,-1,1,
  OP_FILLDOWN,2,-1,2,
  OP_FILLDOWN,2,-1,3,
  OP_FILLDOWN,2,-1,4,
  OP_FILLDOWN,2,-1,5,
  OP_FILLDOWN,2,-1,6,
  OP_FILLDOWN,3,-1,0,
  OP_FILLDOWN,3,-1,1,
  OP_FILLDOWN,3,-1,2,
  OP_FILLDOWN,3,-1,3,
  OP_FILLDOWN,3,-1,4,
  OP_FILLDOWN,3,-1,5,
  OP_FILLDOWN,3,-1,6,
  OP_FILLDOWN,4,-1,0,
  OP_FILLDOWN,4,-1,1,
  OP_FILLDOWN,4,-1,2,
  OP_FILLDOWN,4,-1,3,
  OP_FILLDOWN,4,-1,4,
  OP_FILLDOWN,4,-1,5,
  OP_FILLDOWN,4,-1,6,
  OP_FILLDOWN,5,-1,0,
  OP_FILLDOWN,5,-1,1,
  OP_FILLDOWN,5,-1,2,
  OP_FILLDOWN,5,-1,3,
  OP_FILLDOWN,5,-1,4,
  OP_FILLDOWN,5,-1,5,
  OP_FILLDOWN,5,-1,6,
  OP_FILLDOWN,6,-1,0,
  OP_FILLDOWN,6,-1,1,
  OP_FILLDOWN,6,-1,2,
  OP_FILLDOWN,6,-1,3,
  OP_FILLDOWN,6,-1,4,
  OP_FILLDOWN,6,-1,5,
  OP_FILLDOWN,6,-1,6,
  OP_END,
  /* ROOM_CROSSING (exe$o), 67 ops */
  OP_FILLBOX,0,0,0,6,1,6,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,0,6,7,6,NF_AIR,
  OP_FILLBOX,0,2,0,1,6,0,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,6,1,6,6,NF_NETHER_BRICKS,
  OP_FILLBOX,5,2,0,6,6,0,NF_NETHER_BRICKS,
  OP_FILLBOX,5,2,6,6,6,6,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,0,0,6,1,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,5,0,6,6,NF_NETHER_BRICKS,
  OP_FILLBOX,6,2,0,6,6,1,NF_NETHER_BRICKS,
  OP_FILLBOX,6,2,5,6,6,6,NF_NETHER_BRICKS,
  OP_FILLBOX,2,6,0,4,6,0,NF_NETHER_BRICKS,
  OP_FILLBOX,2,5,0,4,5,0,(NF_FENCE+10),
  OP_FILLBOX,2,6,6,4,6,6,NF_NETHER_BRICKS,
  OP_FILLBOX,2,5,6,4,5,6,(NF_FENCE+10),
  OP_FILLBOX,0,6,2,0,6,4,NF_NETHER_BRICKS,
  OP_FILLBOX,0,5,2,0,5,4,(NF_FENCE+5),
  OP_FILLBOX,6,6,2,6,6,4,NF_NETHER_BRICKS,
  OP_FILLBOX,6,5,2,6,5,4,(NF_FENCE+5),
  OP_FILLDOWN,0,-1,0,
  OP_FILLDOWN,0,-1,1,
  OP_FILLDOWN,0,-1,2,
  OP_FILLDOWN,0,-1,3,
  OP_FILLDOWN,0,-1,4,
  OP_FILLDOWN,0,-1,5,
  OP_FILLDOWN,0,-1,6,
  OP_FILLDOWN,1,-1,0,
  OP_FILLDOWN,1,-1,1,
  OP_FILLDOWN,1,-1,2,
  OP_FILLDOWN,1,-1,3,
  OP_FILLDOWN,1,-1,4,
  OP_FILLDOWN,1,-1,5,
  OP_FILLDOWN,1,-1,6,
  OP_FILLDOWN,2,-1,0,
  OP_FILLDOWN,2,-1,1,
  OP_FILLDOWN,2,-1,2,
  OP_FILLDOWN,2,-1,3,
  OP_FILLDOWN,2,-1,4,
  OP_FILLDOWN,2,-1,5,
  OP_FILLDOWN,2,-1,6,
  OP_FILLDOWN,3,-1,0,
  OP_FILLDOWN,3,-1,1,
  OP_FILLDOWN,3,-1,2,
  OP_FILLDOWN,3,-1,3,
  OP_FILLDOWN,3,-1,4,
  OP_FILLDOWN,3,-1,5,
  OP_FILLDOWN,3,-1,6,
  OP_FILLDOWN,4,-1,0,
  OP_FILLDOWN,4,-1,1,
  OP_FILLDOWN,4,-1,2,
  OP_FILLDOWN,4,-1,3,
  OP_FILLDOWN,4,-1,4,
  OP_FILLDOWN,4,-1,5,
  OP_FILLDOWN,4,-1,6,
  OP_FILLDOWN,5,-1,0,
  OP_FILLDOWN,5,-1,1,
  OP_FILLDOWN,5,-1,2,
  OP_FILLDOWN,5,-1,3,
  OP_FILLDOWN,5,-1,4,
  OP_FILLDOWN,5,-1,5,
  OP_FILLDOWN,5,-1,6,
  OP_FILLDOWN,6,-1,0,
  OP_FILLDOWN,6,-1,1,
  OP_FILLDOWN,6,-1,2,
  OP_FILLDOWN,6,-1,3,
  OP_FILLDOWN,6,-1,4,
  OP_FILLDOWN,6,-1,5,
  OP_FILLDOWN,6,-1,6,
  OP_END,
  /* STAIRS_ROOM (exe$p), 68 ops */
  OP_FILLBOX,0,0,0,6,1,6,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,0,6,10,6,NF_AIR,
  OP_FILLBOX,0,2,0,1,8,0,NF_NETHER_BRICKS,
  OP_FILLBOX,5,2,0,6,8,0,NF_NETHER_BRICKS,
  OP_FILLBOX,0,2,1,0,8,6,NF_NETHER_BRICKS,
  OP_FILLBOX,6,2,1,6,8,6,NF_NETHER_BRICKS,
  OP_FILLBOX,1,2,6,5,8,6,NF_NETHER_BRICKS,
  OP_FILLBOX,0,3,2,0,5,4,(NF_FENCE+5),
  OP_FILLBOX,6,3,2,6,5,2,(NF_FENCE+5),
  OP_FILLBOX,6,3,4,6,5,4,(NF_FENCE+5),
  OP_PLACE,5,2,5,NF_NETHER_BRICKS,
  OP_FILLBOX,4,2,5,4,3,5,NF_NETHER_BRICKS,
  OP_FILLBOX,3,2,5,3,4,5,NF_NETHER_BRICKS,
  OP_FILLBOX,2,2,5,2,5,5,NF_NETHER_BRICKS,
  OP_FILLBOX,1,2,5,1,6,5,NF_NETHER_BRICKS,
  OP_FILLBOX,1,7,1,5,7,4,NF_NETHER_BRICKS,
  OP_FILLBOX,6,8,2,6,8,4,NF_AIR,
  OP_FILLBOX,2,6,0,4,8,0,NF_NETHER_BRICKS,
  OP_FILLBOX,2,5,0,4,5,0,(NF_FENCE+10),
  OP_FILLDOWN,0,-1,0,
  OP_FILLDOWN,0,-1,1,
  OP_FILLDOWN,0,-1,2,
  OP_FILLDOWN,0,-1,3,
  OP_FILLDOWN,0,-1,4,
  OP_FILLDOWN,0,-1,5,
  OP_FILLDOWN,0,-1,6,
  OP_FILLDOWN,1,-1,0,
  OP_FILLDOWN,1,-1,1,
  OP_FILLDOWN,1,-1,2,
  OP_FILLDOWN,1,-1,3,
  OP_FILLDOWN,1,-1,4,
  OP_FILLDOWN,1,-1,5,
  OP_FILLDOWN,1,-1,6,
  OP_FILLDOWN,2,-1,0,
  OP_FILLDOWN,2,-1,1,
  OP_FILLDOWN,2,-1,2,
  OP_FILLDOWN,2,-1,3,
  OP_FILLDOWN,2,-1,4,
  OP_FILLDOWN,2,-1,5,
  OP_FILLDOWN,2,-1,6,
  OP_FILLDOWN,3,-1,0,
  OP_FILLDOWN,3,-1,1,
  OP_FILLDOWN,3,-1,2,
  OP_FILLDOWN,3,-1,3,
  OP_FILLDOWN,3,-1,4,
  OP_FILLDOWN,3,-1,5,
  OP_FILLDOWN,3,-1,6,
  OP_FILLDOWN,4,-1,0,
  OP_FILLDOWN,4,-1,1,
  OP_FILLDOWN,4,-1,2,
  OP_FILLDOWN,4,-1,3,
  OP_FILLDOWN,4,-1,4,
  OP_FILLDOWN,4,-1,5,
  OP_FILLDOWN,4,-1,6,
  OP_FILLDOWN,5,-1,0,
  OP_FILLDOWN,5,-1,1,
  OP_FILLDOWN,5,-1,2,
  OP_FILLDOWN,5,-1,3,
  OP_FILLDOWN,5,-1,4,
  OP_FILLDOWN,5,-1,5,
  OP_FILLDOWN,5,-1,6,
  OP_FILLDOWN,6,-1,0,
  OP_FILLDOWN,6,-1,1,
  OP_FILLDOWN,6,-1,2,
  OP_FILLDOWN,6,-1,3,
  OP_FILLDOWN,6,-1,4,
  OP_FILLDOWN,6,-1,5,
  OP_FILLDOWN,6,-1,6,
  OP_END,
};
static const uint16_t nf_op_start[NFT_COUNT] = {0, 0xFFFF, 401, 650, 1436, 1815, 2722, 2879, 3065, 3238, 3424, 4657, 5041, 5382, 0};
/* SMALL_CORRIDOR_LEFT_TURN chest at local (3, 2, 3) facing per orient N,E,S,W: ['south', 'north', 'north', 'north'] */
/* SMALL_CORRIDOR_RIGHT_TURN chest at local (1, 2, 3) facing per orient N,E,S,W: ['south', 'south', 'north', 'south'] */
/* ---- END GENERATED ---- */

// Direction under the piece's mirror + rotation (setOrientation): NORTH none/none,
// SOUTH LEFT_RIGHT/none, WEST LEFT_RIGHT/CLOCKWISE_90, EAST none/CLOCKWISE_90.
static const uint8_t nf_dir_xform[4][4] = {
  { 0, 1, 2, 3 },   // NORTH
  { 1, 2, 3, 0 },   // EAST
  { 2, 1, 0, 3 },   // SOUTH
  { 3, 2, 1, 0 },   // WEST
};

static uint8_t xformState (int s, int o) {
  if (s >= NF_STAIRS_N && s <= NF_STAIRS_W) return (uint8_t)(NF_STAIRS_N + nf_dir_xform[o][s - NF_STAIRS_N]);
  if (s >= NF_FENCE) {
    int b = s - NF_FENCE, r = 0;
    for (int d = 0; d < 4; d++) if (b >> d & 1) r |= 1 << nf_dir_xform[o][d];
    return (uint8_t)(NF_FENCE + r);
  }
  return (uint8_t)s;
}

typedef struct {
  NFBox pb;     // piece box (world)
  int o;
  NFBox clip;
  NFPutFn put; NFFillFn fill; void *ctx;
} NFRen;

static inline int worldX (const NFRen *R, int x, int z) {
  switch (R->o) {
    case NF_WEST: return R->pb.x1 - z;
    case NF_EAST: return R->pb.x0 + z;
    default: return R->pb.x0 + x;
  }
}
static inline int worldZ (const NFRen *R, int x, int z) {
  switch (R->o) {
    case NF_NORTH: return R->pb.z1 - z;
    case NF_SOUTH: return R->pb.z0 + z;
    default: return R->pb.z0 + x;
  }
}
static inline int inClip (const NFRen *R, int x, int y, int z) {
  return x >= R->clip.x0 && x <= R->clip.x1 && y >= R->clip.y0 && y <= R->clip.y1 && z >= R->clip.z0 && z <= R->clip.z1;
}

// generateBox(level, box, x0, y0, z0, x1, y1, z1, edge, inner, false) in local coordinates
static void renderBox (const NFRen *R, int x0, int y0, int z0, int x1, int y1, int z1, int se, int si) {
  if (x1 < x0 || y1 < y0 || z1 < z0) return;
  int ax = worldX(R, x0, z0), bx = worldX(R, x1, z1);
  int az = worldZ(R, x0, z0), bz = worldZ(R, x1, z1);
  int wx0 = ax < bx ? ax : bx, wx1 = ax < bx ? bx : ax;
  int wz0 = az < bz ? az : bz, wz1 = az < bz ? bz : az;
  int wy0 = R->pb.y0 + y0, wy1 = R->pb.y0 + y1;
  int cx0 = wx0 > R->clip.x0 ? wx0 : R->clip.x0, cx1 = wx1 < R->clip.x1 ? wx1 : R->clip.x1;
  int cy0 = wy0 > R->clip.y0 ? wy0 : R->clip.y0, cy1 = wy1 < R->clip.y1 ? wy1 : R->clip.y1;
  int cz0 = wz0 > R->clip.z0 ? wz0 : R->clip.z0, cz1 = wz1 < R->clip.z1 ? wz1 : R->clip.z1;
  if (cx0 > cx1 || cy0 > cy1 || cz0 > cz1) return;
  uint8_t e = xformState(se, R->o), in = xformState(si, R->o);
  for (int y = cy0; y <= cy1; y++) {
    int ey = (y == wy0 || y == wy1);
    for (int x = cx0; x <= cx1; x++) {
      int exy = ey || x == wx0 || x == wx1;
      for (int z = cz0; z <= cz1; z++)
        R->put(R->ctx, x, y, z, (exy || z == wz0 || z == wz1) ? e : in);
    }
  }
}

// BridgeEndFiller.postProcess: geometry from RandomSource.create(selfSeed)
static void renderEndFiller (const NFRen *R, int32_t selfSeed) {
  JRand r;
  jrSetSeed(&r, (int64_t)selfSeed);
  for (int x = 0; x <= 4; x++)
    for (int y = 3; y <= 4; y++) {
      int z = jrNextInt(&r, 8);
      renderBox(R, x, y, 0, x, y, z, NF_NETHER_BRICKS, NF_NETHER_BRICKS);
    }
  int z = jrNextInt(&r, 8);
  renderBox(R, 0, 5, 0, 0, 5, z, NF_NETHER_BRICKS, NF_NETHER_BRICKS);
  z = jrNextInt(&r, 8);
  renderBox(R, 4, 5, 0, 4, 5, z, NF_NETHER_BRICKS, NF_NETHER_BRICKS);
  for (int x = 0; x <= 4; x++) {
    z = jrNextInt(&r, 5);
    renderBox(R, x, 2, 0, x, 2, z, NF_NETHER_BRICKS, NF_NETHER_BRICKS);
  }
  for (int x = 0; x <= 4; x++)
    for (int y = 0; y <= 1; y++) {
      z = jrNextInt(&r, 3);
      renderBox(R, x, y, 0, x, y, z, NF_NETHER_BRICKS, NF_NETHER_BRICKS);
    }
}

static void renderPiece (const NFortress *f, const NFPiece *p, NFRen *R) {
  int t = PT(p);
  if (t == NFT_BRIDGE_END_FILLER) { renderEndFiller(R, f->befSeed[p->aux]); return; }
  const int8_t *op = &nf_ops[nf_op_start[t]];
  for (;;) {
    switch (op[0]) {
      case OP_END: return;
      case OP_BOX: renderBox(R, op[1], op[2], op[3], op[4], op[5], op[6], op[7], op[8]); op += 9; break;
      case OP_FILLBOX: renderBox(R, op[1], op[2], op[3], op[4], op[5], op[6], op[7], op[7]); op += 8; break;
      case OP_PLACE: {
        int x = worldX(R, op[1], op[3]), y = R->pb.y0 + op[2], z = worldZ(R, op[1], op[3]);
        if (inClip(R, x, y, z)) R->put(R->ctx, x, y, z, xformState(op[4], R->o));
        op += 5; break;
      }
      case OP_FILLDOWN: {
        int x = worldX(R, op[1], op[3]), y = R->pb.y0 + op[2], z = worldZ(R, op[1], op[3]);
        if (R->fill && x >= R->clip.x0 && x <= R->clip.x1 && z >= R->clip.z0 && z <= R->clip.z1 && y >= R->clip.y0)
          R->fill(R->ctx, x, y, z);
        op += 4; break;
      }
      case OP_SPAWNER: {   // MonsterThrone: level.setBlock(spawner) + BLAZE (no mirror/rotation)
        int x = worldX(R, op[1], op[3]), y = R->pb.y0 + op[2], z = worldZ(R, op[1], op[3]);
        if (inClip(R, x, y, z)) R->put(R->ctx, x, y, z, NF_SPAWNER);
        op += 4; break;
      }
      case OP_CHEST: {     // createChest (only if isNeedingChest); facing from reorient
        int x = worldX(R, op[1], op[3]), y = R->pb.y0 + op[2], z = worldZ(R, op[1], op[3]);
        if (PCHEST(p) && inClip(R, x, y, z))
          R->put(R->ctx, x, y, z, (uint8_t)(NF_CHEST_N + (((uint8_t)op[4] >> (2 * R->o)) & 3)));
        op += 5; break;
      }
      default: return;
    }
  }
}

void nfRender (const NFortress *f, int x0, int y0, int z0, int x1, int y1, int z1,
               NFPutFn put, NFFillFn fill, void *ctx) {
  NFRen R;
  R.clip.x0 = x0; R.clip.y0 = y0; R.clip.z0 = z0; R.clip.x1 = x1; R.clip.y1 = y1; R.clip.z1 = z1;
  R.put = put; R.fill = fill; R.ctx = ctx;
  int32_t bb[6]; nfBoundingBox(f, bb);
  // no y test against the bottom: fill columns reach down from the pieces into lower clips
  if (x1 < bb[0] || x0 > bb[3] || z1 < bb[2] || z0 > bb[5] || y0 > bb[4] + NF_OPS_ABOVE) return;
  for (int i = 0; i < f->n; i++) {
    const NFPiece *p = &f->p[i];
    pieceBoxWorld(f, p, &R.pb);
    // vanilla only clips writes to the chunk box: the stalk room / monster throne write up to two
    // blocks above their box, and fillColumnDown columns start one below it and run downwards
    // (so pieces above the clip are still visited for their fills)
    if (R.pb.x1 < x0 || R.pb.x0 > x1 || R.pb.z1 < z0 || R.pb.z0 > z1 || R.pb.y1 + NF_OPS_ABOVE < y0) continue;
    R.o = PO(p);
    renderPiece(f, p, &R);
  }
}

/* ------------------------------------------------------------------------------------------ */
/* Queries */

typedef struct { int got; uint8_t s; } NFProbe;
static void probePut (void *ctx, int x, int y, int z, uint8_t s) {
  (void)x; (void)y; (void)z;
  NFProbe *q = (NFProbe *)ctx; q->got = 1; q->s = s;
}
static int finalState (const NFortress *f, int x, int y, int z) {
  NFProbe q = { 0, 0 };
  nfRender(f, x, y, z, x, y, z, probePut, 0, &q);
  return q.got ? q.s : -1;
}

// local position of the first op of the given kind in a piece type's table
static int findOp (int type, int kind, int8_t *lx, int8_t *ly, int8_t *lz) {
  const int8_t *op = &nf_ops[nf_op_start[type]];
  static const uint8_t len[] = { 1, 9, 8, 5, 4, 4, 5 };
  while (op[0] != OP_END) {
    if (op[0] == kind) { *lx = op[1]; *ly = op[2]; *lz = op[3]; return 1; }
    op += len[(uint8_t)op[0]];
  }
  return 0;
}

static void localToWorld (const NFortress *f, const NFPiece *p, int lx, int ly, int lz, int32_t *w) {
  NFRen R; pieceBoxWorld(f, p, &R.pb); R.o = PO(p);
  w[0] = worldX(&R, lx, lz); w[1] = R.pb.y0 + ly; w[2] = worldZ(&R, lx, lz);
}

int nfSpawners (const NFortress *f, int32_t (*out)[3], int max) {
  int k = 0;
  int8_t lx, ly, lz;
  if (!findOp(NFT_MONSTER_THRONE, OP_SPAWNER, &lx, &ly, &lz)) return 0;
  for (int i = 0; i < f->n && k < max; i++) {
    const NFPiece *p = &f->p[i];
    if (PT(p) != NFT_MONSTER_THRONE) continue;
    int32_t w[3]; localToWorld(f, p, lx, ly, lz, w);
    if (finalState(f, w[0], w[1], w[2]) != NF_SPAWNER) continue;
    out[k][0] = w[0]; out[k][1] = w[1]; out[k][2] = w[2]; k++;
  }
  return k;
}

/* Decoration random (ChunkGenerator.applyBiomeDecoration): WorldgenRandom over XoroshiroRandomSource,
   setDecorationSeed(levelSeed, chunk min x, chunk min z), then setFeatureSeed(decorationSeed, index, step)
   per structure; createChest draws random.nextLong() for the loot table seed. */
typedef struct { uint64_t lo, hi; } NFXoro;
static uint64_t nfMix13 (uint64_t z) {
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
  return z ^ (z >> 31);
}
static void nfXoroSeed (NFXoro *x, int64_t seed) {   // RandomSupport.upgradeSeedTo128bit
  uint64_t l = (uint64_t)seed ^ 0x6A09E667F3BCC909ULL;
  x->lo = nfMix13(l); x->hi = nfMix13(l + 0x9E3779B97F4A7C15ULL);
  if ((x->lo | x->hi) == 0) { x->lo = 0x9E3779B97F4A7C15ULL; x->hi = 0x6A09E667F3BCC909ULL; }
}
static uint64_t nfRotl (uint64_t v, int k) { return (v << k) | (v >> (64 - k)); }
static uint64_t nfXoroLong (NFXoro *x) {
  uint64_t lo = x->lo, hi = x->hi, r = nfRotl(lo + hi, 17) + lo;
  hi ^= lo; x->lo = nfRotl(lo, 49) ^ hi ^ (hi << 21); x->hi = nfRotl(hi, 28);
  return r;
}
// WorldgenRandom.nextLong over a non-legacy source: two next(32) = top 32 bits of two longs
static int64_t nfWgLong (NFXoro *x) {
  uint64_t a = nfXoroLong(x) >> 32, b = nfXoroLong(x) >> 32;
  return (int64_t)((a << 32) + (uint64_t)(int64_t)(int32_t)(uint32_t)b);
}

int nfChestsLoot (const NFortress *f, int64_t worldSeed, int cx, int cz, NFChest *out, int max) {
  int k = 0;
  NFXoro x;
  nfXoroSeed(&x, worldSeed);
  int64_t a = nfWgLong(&x) | 1, b = nfWgLong(&x) | 1;
  int64_t deco = (int64_t)((uint64_t)(int64_t)(cx * 16) * (uint64_t)a + (uint64_t)(int64_t)(cz * 16) * (uint64_t)b) ^ worldSeed;
  nfXoroSeed(&x, (int64_t)((uint64_t)deco + NF_FEATURE_INDEX + 10000u * NF_FEATURE_STEP));
  for (int i = 0; i < f->n && k < max; i++) {
    const NFPiece *p = &f->p[i];
    int t = PT(p);
    if ((t != NFT_SMALL_CORRIDOR_LEFT_TURN && t != NFT_SMALL_CORRIDOR_RIGHT_TURN) || !PCHEST(p)) continue;
    int8_t lx, ly, lz;
    if (!findOp(t, OP_CHEST, &lx, &ly, &lz)) continue;
    int32_t w[3]; localToWorld(f, p, lx, ly, lz, w);
    if ((w[0] >> 4) != cx || (w[2] >> 4) != cz) continue;
    int64_t loot = nfWgLong(&x);   // drawn when the chest is placed, even if a later piece overwrites it
    int s = finalState(f, w[0], w[1], w[2]);
    if (s < NF_CHEST_N || s > NF_CHEST_W) continue;
    out[k].x = w[0]; out[k].y = w[1]; out[k].z = w[2]; out[k].state = (uint8_t)s; out[k].lootSeed = loot; k++;
  }
  return k;
}

int nfChests (const NFortress *f, int cx, int cz, int32_t (*out)[4], int max) {
  NFChest c[8];
  int n = nfChestsLoot(f, 0, cx, cz, c, max < 8 ? max : 8);
  for (int i = 0; i < n; i++) { out[i][0] = c[i].x; out[i][1] = c[i].y; out[i][2] = c[i].z; out[i][3] = c[i].state; }
  return n;
}
