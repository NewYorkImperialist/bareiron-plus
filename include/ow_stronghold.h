#ifndef H_OW_STRONGHOLD
#define H_OW_STRONGHOLD

/*
 * Strongholds (StrongholdStructure + StrongholdPieces, Minecraft 1.21.8),
 * ported from the server bytecode like nether_fortress.c. Integer only, no
 * malloc, no recursion.
 *
 *  - shAssemble: the piece list vanilla's generatePieces builds for a start
 *    chunk, with its retry loop (seed + i) until a portal room is placed,
 *    then StructurePiecesBuilder.moveBelowSeaLevel.
 *  - shRender: every block the pieces' postProcess writes inside a clip box,
 *    in vanilla order (pieces in list order, operations in postProcess
 *    order; later writes win).
 *  - queries: chests, the portal room, boxes.
 *
 * The piece layout is vanilla-exact for a given (seed, chunk). Random block
 * choices made in postProcess (vanilla draws them from the per-chunk
 * decoration random, which depends on chunk order) use a hash of the
 * position with vanilla's probabilities: cracked / mossy / infested stone
 * bricks (SmoothStoneSelector), library cobwebs, corridor torches, and the
 * eye in each portal frame (10%).
 */

#include <stdint.h>

// Piece types (StrongholdPieces inner classes)
enum {
  SHT_STRAIGHT,              // SHS
  SHT_PRISON_HALL,           // SHPH
  SHT_LEFT_TURN,             // SHLT
  SHT_RIGHT_TURN,            // SHRT
  SHT_ROOM_CROSSING,         // SHRC
  SHT_STRAIGHT_STAIRS_DOWN,  // SHSSD
  SHT_STAIRS_DOWN,           // SHSD
  SHT_FIVE_CROSSING,         // SH5C
  SHT_CHEST_CORRIDOR,        // SHCC
  SHT_LIBRARY,               // SHLi
  SHT_PORTAL_ROOM,           // SHPR
  SHT_FILLER_CORRIDOR,       // SHFC
  SHT_START,                 // SHStart (a StairsDown that is the source)
  SHT_COUNT
};

// Orientation (Direction.Plane.HORIZONTAL order)
enum { SH_NORTH = 0, SH_EAST = 1, SH_SOUTH = 2, SH_WEST = 3 };

/*
 * Block states written by shRender (indices into sh_state_names). Facings
 * are world facings (N, E, S, W order), already mirrored and rotated the
 * way StructurePiece.placeBlock does.
 */
enum {
  SH_CAVE_AIR,
  SH_STONE_BRICKS,
  SH_CRACKED_STONE_BRICKS,
  SH_MOSSY_STONE_BRICKS,
  SH_INFESTED_STONE_BRICKS,
  SH_OAK_DOOR,          // + facing * 4 + upper * 2 + hinge_right (16)
  SH_IRON_DOOR = SH_OAK_DOOR + 16,    // same layout (16)
  SH_IRON_BARS = SH_IRON_DOOR + 16,   // + N | E << 1 | S << 2 | W << 3 (16)
  SH_OAK_FENCE = SH_IRON_BARS + 16,   // same (16)
  SH_STONE_BUTTON = SH_OAK_FENCE + 16, // + facing (4), face=wall
  SH_WALL_TORCH = SH_STONE_BUTTON + 4, // + facing (4)
  SH_TORCH = SH_WALL_TORCH + 4,
  SH_SMOOTH_STONE_SLAB,
  SH_SMOOTH_STONE_SLAB_DOUBLE,
  SH_STONE_BRICK_SLAB,
  SH_COBBLESTONE_STAIRS,              // + facing (4)
  SH_STONE_BRICK_STAIRS = SH_COBBLESTONE_STAIRS + 4,  // + facing (4)
  SH_COBBLESTONE = SH_STONE_BRICK_STAIRS + 4,
  SH_WATER,
  SH_OAK_PLANKS,
  SH_LADDER,                          // + facing (4)
  SH_BOOKSHELF = SH_LADDER + 4,
  SH_COBWEB,
  SH_LAVA,
  SH_END_PORTAL_FRAME,                // + facing * 2 + eye (8)
  SH_END_PORTAL = SH_END_PORTAL_FRAME + 8,
  SH_SPAWNER,                         // silverfish spawner
  SH_CHEST,                           // + facing (4)
  SH_STATE_COUNT = SH_CHEST + 4
};
#define SH_CONN_N 1
#define SH_CONN_E 2
#define SH_CONN_S 4
#define SH_CONN_W 8

extern const char *const sh_state_names[SH_STATE_COUNT];

/*
 * Capacity, measured over 200,000 random (seed, chunk) pairs on the PC
 * (struct-tools/stronghold/shtest stats): pieces p50 149, p99 304, p99.9
 * 391, max over 500. With 340, 0.37% of strongholds are cut short: assembly
 * stops adding pieces (deterministically, the same on every platform) and
 * sets SHStronghold.truncated. An attempt cut short before its portal room
 * counts as having none, so the next attempt (seed + 1) runs, like vanilla's
 * retry. sizeof(SHStronghold) = 2744 bytes.
 */
#ifndef SH_MAX_PIECES
#define SH_MAX_PIECES 340
#endif

// One piece: its box's minimum corner (world X/Z, Y), type and flags. The
// box size follows from the type, the orientation and the flags.
typedef struct {
  int16_t x, y, z;
  uint8_t tf;    // bits 0-3: SHT_*; bits 4-5: orientation; bits 6-7: entry door
                 // (0 opening, 1 wood door, 2 grates, 3 iron door)
  uint8_t aux;   // Straight: bit 0 left, bit 1 right. FiveCrossing: bit 0
                 // leftLow, 1 leftHigh, 2 rightLow, 3 rightHigh.
                 // RoomCrossing: type 0-4. Library: 1 = tall.
                 // FillerCorridor: length (steps).
} SHPiece;

typedef struct {
  int32_t salt;          // hash salt for the random block choices
  int16_t bb[6];         // overall box: minX minY minZ maxX maxY maxZ
  uint16_t n;            // pieces, in vanilla's order (render order)
  uint16_t portal;       // index of the portal room piece
  uint8_t attempts;      // generatePieces attempts used (1 = first)
  uint8_t truncated;
  SHPiece p[SH_MAX_PIECES];
} SHStronghold;

// Vanilla generatePieces for a stronghold starting in chunk (chunkX,
// chunkZ), with the world's minimum Y for moveBelowSeaLevel (vanilla: -64,
// sea level 63). Always ends with a portal room (gives up after 64
// attempts, which never happens in practice; then `portal` is 0xFFFF).
void shAssemble (int64_t seed, int chunkX, int chunkZ, int minY, SHStronghold *out);

// Piece box in world coordinates (minX minY minZ maxX maxY maxZ)
void shPieceBox (const SHStronghold *s, int i, int32_t box[6]);
// Overall bounding box (the StructureStart box)
void shBoundingBox (const SHStronghold *s, int32_t box[6]);
// 1 if (x, y, z) is inside any piece's box
int shInsidePiece (const SHStronghold *s, int x, int y, int z);

/*
 * Renders every block the pieces write inside the inclusive clip box, in
 * vanilla order: put(ctx, x, y, z, state, ifSolid). ifSolid = 1 marks
 * generateBox(..., alwaysReplace = true, ...) writes, which vanilla only
 * makes where the block already there (terrain, or an earlier write) isn't
 * air: the caller decides. Chests come with the facing vanilla's reorient
 * gives them from the structure's own blocks (anything the structure
 * doesn't write counts as solid ground).
 *
 * Iron bars and oak fences: the connections vanilla's chunk post-processing
 * gives them (from their neighbours, see shConnections), not the state the
 * piece code places.
 */
typedef void (*SHPutFn) (void *ctx, int x, int y, int z, uint8_t state, uint8_t ifSolid);
void shRender (const SHStronghold *s, int x0, int y0, int z0, int x1, int y1, int z1, SHPutFn put, void *ctx);

// The state the structure leaves at one block (its last write, counting
// ifSolid writes as made), or -1 if it writes nothing there
int shBlockAt (const SHStronghold *s, int x, int y, int z);

// Loot chests in a column range: up to max, returns how many. loot:
// SH_LOOT_*.
#define SH_LOOT_CORRIDOR 1   // chests/stronghold_corridor
#define SH_LOOT_CROSSING 2   // chests/stronghold_crossing
#define SH_LOOT_LIBRARY 3    // chests/stronghold_library
int shChests (const SHStronghold *s, int x0, int z0, int x1, int z1, int32_t (*out)[3], uint8_t *loot, int max);

// The portal room
typedef struct {
  int32_t frame[12][3];    // frame positions, in vanilla's order
  uint8_t facing[12];      // world facing of each frame (SH_NORTH..)
  uint8_t eye[12];         // 1 if it starts with an eye
  int32_t middle[3];       // the middle of the 3x3 portal (frame level)
  int32_t spawner[3];      // silverfish spawner
  int32_t lava[2][3];      // the lava pool under the portal (min, max)
  int32_t door[3];         // the room's entrance (grates opening, floor)
} SHPortalRoom;
int shPortalRoom (const SHStronghold *s, SHPortalRoom *out);

#endif
