#ifndef H_NETHER_FORTRESS
#define H_NETHER_FORTRESS

/*
 * Nether fortress (NetherFortressStructure + NetherFortressPieces, Minecraft 1.21.8),
 * ported from the server bytecode. Integer only, no malloc, no recursion.
 *
 *  - nfAssemble: the piece list vanilla's generatePieces builds for a fortress start chunk
 *    (the caller decides whether the chunk holds a fortress: nether_complexes placement,
 *    nextInt(5) < 2 or the bastion-in-basalt-deltas fallback).
 *  - nfRender: every block the pieces' postProcess writes inside a clip box, in vanilla order.
 *  - queries: blaze spawners, loot chests, piece-box membership, overall bounding box.
 */

#include <stdint.h>

// Piece types (NetherFortressPieces inner classes)
enum {
  NFT_BRIDGE_CROSSING,           // NeBCr
  NFT_BRIDGE_END_FILLER,         // NeBEF
  NFT_BRIDGE_STRAIGHT,           // NeBS
  NFT_CORRIDOR_STAIRS,           // NeCCS
  NFT_CORRIDOR_T_BALCONY,        // NeCTB
  NFT_CASTLE_ENTRANCE,           // NeCE
  NFT_SMALL_CORRIDOR_CROSSING,   // NeSCSC
  NFT_SMALL_CORRIDOR_LEFT_TURN,  // NeSCLT
  NFT_SMALL_CORRIDOR,            // NeSC
  NFT_SMALL_CORRIDOR_RIGHT_TURN, // NeSCRT
  NFT_CASTLE_STALK_ROOM,         // NeCSR
  NFT_MONSTER_THRONE,            // NeMT
  NFT_ROOM_CROSSING,             // NeRC
  NFT_STAIRS_ROOM,               // NeSR
  NFT_START,                     // NeStart (renders as a bridge crossing)
  NFT_COUNT
};

// Piece orientation (Direction): same order as Direction.Plane.HORIZONTAL
enum { NF_NORTH = 0, NF_EAST = 1, NF_SOUTH = 2, NF_WEST = 3 };

/*
 * Final block states, already mirrored/rotated the way StructurePiece.placeBlock does.
 * Fence states: NF_FENCE + (north | east<<1 | south<<2 | west<<3).
 */
enum {
  NF_AIR,
  NF_NETHER_BRICKS,
  NF_SOUL_SAND,
  NF_NETHER_WART,     // age=0
  NF_LAVA,            // source, level=0
  NF_SPAWNER,         // blaze spawner block entity
  NF_STAIRS_N, NF_STAIRS_E, NF_STAIRS_S, NF_STAIRS_W,   // half=bottom, shape=straight
  NF_CHEST_N, NF_CHEST_E, NF_CHEST_S, NF_CHEST_W,       // type=single, loot table chests/nether_bridge
  NF_FENCE,           // 16 entries
  NF_STATE_COUNT = NF_FENCE + 16
};
#define NF_FENCE_N 1
#define NF_FENCE_E 2
#define NF_FENCE_S 4
#define NF_FENCE_W 8

extern const char *const nf_state_names[NF_STATE_COUNT];

/*
 * Capacity (pieces and BridgeEndFiller seeds). Measured over 2,000,000 random (seed, chunk) pairs
 * on the PC (struct-tools/fortress/nftest stats): pieces mean 119.7, p99 180, p99.9 198, max 249;
 * end fillers max 28. sizeof(NFortress) = 2840 bytes. If either limit is reached, assembly stops adding pieces
 * (deterministically, same result on every platform) and sets NFortress.truncated.
 */
#ifndef NF_MAX_PIECES
#define NF_MAX_PIECES 320
#endif
#ifndef NF_MAX_BEF
#define NF_MAX_BEF 64
#endif

// One piece: box minimum corner relative to (ox, 0, oz); size follows from type + orientation.
typedef struct {
  int16_t x, y, z;
  uint8_t tf;        // bits 0-3: NFT_*; bits 4-5: NF_NORTH..NF_WEST; bit 6: needs chest (turns)
  uint8_t aux;       // bridge end filler: index into NFortress.befSeed
} NFPiece;

typedef struct {
  int32_t ox, oz;              // start piece position (chunk min block + 2)
  int16_t bb[6];               // overall bounding box, relative: minX minY minZ maxX maxY maxZ
  uint16_t n;                  // pieces in vanilla order (render order)
  uint8_t nbef;
  uint8_t truncated;
  NFPiece p[NF_MAX_PIECES];
  int32_t befSeed[NF_MAX_BEF]; // BridgeEndFiller selfSeed (random.nextInt() at creation)
} NFortress;

// Vanilla generatePieces for a fortress whose start is chunk (chunkX, chunkZ).
void nfAssemble (int64_t seed, int chunkX, int chunkZ, NFortress *out);

// Piece box in world coordinates (minX minY minZ maxX maxY maxZ).
void nfPieceBox (const NFortress *f, int i, int32_t box[6]);
// Overall bounding box in world coordinates (StructureStart box; terrain_adaptation none).
void nfBoundingBox (const NFortress *f, int32_t box[6]);

/*
 * Renders every block the pieces write inside the inclusive clip box, in vanilla order
 * (pieces in list order, each piece's operations in postProcess order): later calls win.
 *
 * put(ctx, x, y, z, state): a block write.
 * fill(ctx, x, ytop, z): StructurePiece.fillColumnDown with nether bricks. Vanilla writes
 *   nether bricks from ytop downwards while the world block is air, a liquid, glow lichen,
 *   seagrass or tall seagrass and y > minY + 1 (minY = 0 in the Nether); the caller resolves
 *   where it stops and clips it in y. Reported whenever (x, z) is inside the clip box's x/z range
 *   and ytop >= y0 (the column can reach into the clip from above; vanilla tests only the top
 *   block against the chunk box, which spans the full height). May be NULL.
 *
 * Chests: put with NF_CHEST_* (facing as vanilla's reorient gives from the piece's own walls).
 * Fences: the state vanilla places. Vanilla also marks them for post-processing, so the final
 *   world state is recomputed from the neighbours when the chunk becomes full; see
 *   nfFencePostProcess.
 */
typedef void (*NFPutFn) (void *ctx, int x, int y, int z, uint8_t state);
typedef void (*NFFillFn) (void *ctx, int x, int ytop, int z);
void nfRender (const NFortress *f, int x0, int y0, int z0, int x1, int y1, int z1,
               NFPutFn put, NFFillFn fill, void *ctx);

// The state vanilla's post-processing gives a fence from its four neighbours' connectivity
// (connects to: nether brick fences, fence gates, and sturdy faces of solid blocks).
static inline uint8_t nfFencePostProcess (int n, int e, int s, int w) {
  return (uint8_t)(NF_FENCE + (n ? NF_FENCE_N : 0) + (e ? NF_FENCE_E : 0) + (s ? NF_FENCE_S : 0) + (w ? NF_FENCE_W : 0));
}

// Blaze spawner positions (MonsterThrone, one per throne), in piece order. Returns the count.
int nfSpawners (const NFortress *f, int32_t (*out)[3], int max);

// Loot chests (loot table minecraft:chests/nether_bridge) inside the 16x16 column of chunk
// (cx, cz) that survive in the final structure, in piece order: out[i] = {x, y, z, NF_CHEST_*}.
// Returns the count (at most min(max, 8); a chunk column holds at most a few).
int nfChests (const NFortress *f, int cx, int cz, int32_t (*out)[4], int max);

// Same, plus the LootTableSeed vanilla stores: the decoration random of that chunk (WorldgenRandom
// over Xoroshiro128++, setDecorationSeed(worldSeed, cx*16, cz*16), setFeatureSeed(index 1,
// step 7)), one nextLong per chest the fortress places in the chunk, in piece order.
typedef struct { int32_t x, y, z; uint8_t state; int64_t lootSeed; } NFChest;
int nfChestsLoot (const NFortress *f, int64_t worldSeed, int cx, int cz, NFChest *out, int max);

// 1 if (x, y, z) is inside any piece's bounding box (spawn_overrides bounding_box: piece).
int nfInsidePiece (const NFortress *f, int x, int y, int z);

#endif
