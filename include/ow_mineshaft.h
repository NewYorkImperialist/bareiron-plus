#ifndef H_OW_MINESHAFT
#define H_OW_MINESHAFT

/*
 * Mineshafts (MineshaftStructure, normal type, + MineshaftPieces, Minecraft 1.21.8), ported
 * from the server bytecode (src/ow_mineshaft.c). Integer only, no malloc, no recursion
 * (vanilla's depth-first generateAndAddPiece / addChildren recursion runs on a small explicit
 * stack), about 200 bytes of stack.
 *
 *  - omIsStart: vanilla's placement (structure set mineshafts: every chunk is a candidate,
 *    legacy_type_3 frequency reduction: setLargeFeatureSeed(seed, cx, cz).nextDouble() < 0.004).
 *  - omAssemble: the piece list vanilla's generatePieces builds (exact, terrain independent),
 *    including moveBelowSeaLevel.
 *  - omRender: the blocks of the pieces' postProcess inside a clip box (see below for what is
 *    approximated), with a world callback for vanilla's checks against existing blocks.
 */

#include <stdint.h>

#define OM_FREQUENCY 0.004
#define OM_REACH 96          // blocks from the start chunk's corner any piece can reach (x/z)

// Piece types
enum { OMT_ROOM, OMT_CORRIDOR, OMT_CROSSING, OMT_STAIRS };

// Capacity: pieces kept per mineshaft (sizeof(OMineshaft) = 8 * OM_MAX_PIECES + 16).
// Measured over random seeds and chunks on the PC (struct-tools/temples/omtest stats).
#ifndef OM_MAX_PIECES
#define OM_MAX_PIECES 340
#endif

// One piece: its box relative to the start chunk's min block (x, z) and to Y 50 (y)
typedef struct {
  int8_t x0, y0, z0, x1, y1, z1;
  uint8_t tf;      // bits 0-1: OMT_*, bits 2-3: direction (0 north, 1 east, 2 south, 3 west),
                   // bit 4: corridor has rails, bit 5: spider corridor, bit 6: direct child of
                   // the room (its entrance is cut into the room)
  uint8_t depth;   // genDepth
} OMPiece;

typedef struct {
  int32_t ox, oz;          // start chunk's min block
  int16_t dy;              // moveBelowSeaLevel offset: world Y = 50 + y + dy
  uint16_t n;
  uint8_t truncated;       // capacity reached (assembly stopped adding pieces)
  uint8_t pad[3];
  OMPiece p[OM_MAX_PIECES];
} OMineshaft;

extern const char *const ow_mineshaft_state_names[];  // canonical "minecraft:name[k=v,...]"
#define OW_MINESHAFT_NSTATES 17

int omIsStart (int64_t seed, int cx, int cz);
void omAssemble (int64_t seed, int cx, int cz, OMineshaft *m);
// Where vanilla checks the biome (GenerationStub position): (chunk middle X, 50 + dy, min Z)
void omStubPos (const OMineshaft *m, int *x, int *y, int *z);
// World bounding box of piece i / of all pieces: minX minY minZ maxX maxY maxZ
void omPieceBox (const OMineshaft *m, int i, int32_t box[6]);
void omBoundingBox (const OMineshaft *m, int32_t box[6]);

/*
 * World callback: what's at (x, y, z) before the mineshaft writes there (the terrain and
 * earlier structures): OM_AIR, OM_LIQUID or OM_SOLID. Vanilla looks at the live world for:
 * skipping a piece in a chunk whose (chunk-clipped) box edges touch liquid, placing
 * supports only under a solid roof, floor planks and rails only over something, chains and
 * fences only in air, cobwebs only next to 2 sturdy blocks (approximated: under a solid
 * block, as the walls are solid), and the liquid test, which samples 14 points of the faces
 * (corners and face centres) instead of every face block. NULL: everything is solid stone
 * (no bridges, pillars or chains; every support).
 */
#define OM_AIR 0
#define OM_LIQUID 1
#define OM_SOLID 2
typedef int (*OMWorldFn) (void *ctx, int x, int y, int z);
typedef void (*OMPutFn) (void *ctx, int x, int y, int z, uint8_t state);
// Heightmap callback: vanilla OCEAN_FLOOR_WG, the Y just above the top solid block (water
// doesn't count). Used by StructurePiece.isInterior (cobwebs, floor planks, the spider
// spawner, how often rails are missing). NULL: everything counts as underground.
typedef int (*OMHeightFn) (void *ctx, int x, int z);

/*
 * Renders the pieces inside the clip box (inclusive) in vanilla order. The clip box must lie
 * within one chunk in X and Z (a section or a column): vanilla's per-chunk checks use it. Vanilla draws the
 * random choices (cobwebs, missing ceiling blocks, rails, torches, the spider spawner's
 * spot) from the per-chunk decoration random: here they are per-position hashes at
 * vanilla's probabilities, so the board and the proxy agree. Chests in minecarts are
 * entities and are not placed.
 */
void omRender (const OMineshaft *m, int x0, int y0, int z0, int x1, int y1, int z1,
               OMWorldFn world, OMHeightFn height, OMPutFn put, void *ctx);

#endif
