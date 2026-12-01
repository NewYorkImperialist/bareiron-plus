#ifndef H_OW_STRUCT
#define H_OW_STRUCT

/*
 * Overworld structures built from vanilla 1.21.8's own templates
 * (src/ow_struct.c, data in src/ow_data.c from struct-tools/ow_convert.py):
 *
 *  - villages: vanilla's jigsaw assembly (JigsawPlacement, with the
 *    expansion hack, terrain_matching streets on the WORLD_SURFACE_WG
 *    heightmap, legacy elements that ignore air), from the village pools
 *    of the five biome types;
 *  - ruined portals (RuinedPortalStructure / RuinedPortalPiece);
 *  - shipwrecks (ShipwreckStructure / ShipwreckPieces).
 *
 * Assembly follows vanilla's random calls in vanilla's order from the
 * world seed and the start chunk, so the piece layout is vanilla's for the
 * same seed, chunk and terrain heights. Blocks are worked out lazily from
 * the templates in flash for any box (a section, a column, one block).
 * Everything here is a pure function of the seed and the terrain heights:
 * the board and the VM terrain proxy agree.
 */

#include <stdint.h>

// Height callback: the first free block above the column's terrain, as
// vanilla's WORLD_SURFACE_WG (floor = 0: water counts as a block) or
// OCEAN_FLOOR_WG (floor = 1: water doesn't)
typedef int (*OWHeightFn) (void *ctx, int x, int z, int floor);

/* ------------------------------------------------------------ villages */

#define OV_MAX_PIECES 234
#define OV_MAX_DEPTH 6
#define OV_MAX_DIST 80

typedef struct {
  int16_t x, z, y;   // template origin (terrain_matching: before gravity)
  uint16_t elem;     // od_elems index
  uint8_t rot;       // bits 0-1 rotation (0 none, 1 cw 90, 2 180, 3 ccw 90), bits 2-4 depth
  uint8_t region;    // free-space region: 0 the whole structure's, k inside piece k - 1
  uint8_t ext;       // the expansion hack's growth of the box top
  uint8_t pad;
} OVPiece;

typedef struct {
  int16_t cx, cz;            // start chunk
  int16_t x0, z0, x1, z1;    // bounding box of all piece boxes
  int16_t y0, y1;
  int16_t mx, my, mz;        // start piece's center, at the ground (the meeting point)
  uint8_t biome;             // 0 plains, 1 desert, 2 savanna, 3 snowy, 4 taiga
  uint8_t smith;             // has a weaponsmith, toolsmith or armorer chest
  int16_t n;
  OVPiece p[OV_MAX_PIECES];
} OVillage;

// Assembles the village of biome type `biome` whose start chunk is (cx, cz).
// Returns 0 if vanilla wouldn't place one (an empty start element).
int ovAssemble (int64_t seed, int cx, int cz, int biome, OWHeightFn height, void *hctx, OVillage *v);

// The start piece's center (where vanilla checks the biome), without the
// heights. Returns 0 if the start element is empty.
int ovStartCenter (int64_t seed, int cx, int cz, int biome, int *x, int *z);

// Bounding box of piece i (x0, y0, z0, x1, y1, z1). Terrain_matching
// pieces follow the terrain: their blocks can be anywhere in y.
void ovPieceBox (const OVillage *v, int i, int box[6]);
int ovPieceTerrainMatching (const OVillage *v, int i);

/* --------------------------------------------- rendering (all kinds) */

// Special states for OWTarget.put
#define OW_FILL 0xFFFE     // beard fill: the ground's own block (dirt, sand...)

typedef struct OWTarget OWTarget;
struct OWTarget {
  // A block write; state indexes od_state_names (or OW_FILL). if_air: only
  // where the block so far is air (features, which vanilla places on air)
  void (*put) (OWTarget *t, int x, int y, int z, uint16_t state, int if_air);
  OWHeightFn height;   // WORLD_SURFACE_WG
  // The terrain at a block for location predicates: OD_LOC_WATER,
  // OD_LOC_ICE or 0
  int (*loc) (OWTarget *t, int x, int y, int z);
  void *ctx;
};

// Calls put for every block the village places in the box (inclusive), in
// vanilla's order: the terrain adaptation (beard_thin, approximated: the
// ground inside each rigid piece's footprint is carved down to its floor
// and filled up to its foundation), then the pieces and their features.
void ovRender (const OVillage *v, int x0, int y0, int z0, int x1, int y1, int z1, OWTarget *t);
// The same for only the pieces in list (indices, ascending), which must
// hold every piece that reaches the box (see ovPiecesNear)
void ovRenderList (const OVillage *v, const uint8_t *list, int n, int x0, int y0, int z0, int x1, int y1, int z1, OWTarget *t);
// The pieces (and features, 7 blocks around) that reach the column box:
// up to max indices, -1 if there are more
int ovPiecesNear (const OVillage *v, int x0, int z0, int x1, int z1, uint8_t *list, int max);

// Natural chests in the column box: up to max, returns how many
int ovChests (const OVillage *v, int x0, int z0, int x1, int z1, int *xs, int *ys, int *zs, uint8_t *loot, int max);

// Whether x, z is within `margin` blocks of any piece (trees and lakes
// stay away from those)
int ovNearPiece (const OVillage *v, int x, int z, int margin);

/* ------------------------------------------------------ ruined portals */

// Ruined portal kinds (vanilla's ruined_portal* structures, by biome)
enum { OP_STANDARD, OP_DESERT, OP_JUNGLE, OP_SWAMP, OP_MOUNTAIN, OP_OCEAN };
// Vertical placements (RuinedPortalPiece.VerticalPlacement)
enum { OP_ON_LAND, OP_PARTLY_BURIED, OP_ON_OCEAN_FLOOR, OP_IN_MOUNTAIN, OP_UNDERGROUND };

typedef struct {
  int32_t x, z;              // template position
  int16_t y;
  uint16_t tpl;              // od_templates index
  uint8_t rot, mirror;       // rotation, mirror (1: front_back)
  uint8_t placement;         // OP_ON_LAND...
  uint8_t flags;             // OP_F_*
  uint8_t kind;              // OP_STANDARD...
  uint32_t moss;             // mossiness as a nextFloat24 threshold
  int16_t x0, z0, x1, z1, y0, y1;  // bounding box
} OPortal;
#define OP_F_AIR_POCKET 1
#define OP_F_COLD 2
#define OP_F_OVERGROWN 4
#define OP_F_VINES 8

// Plans the ruined portal of kind `kind` whose start chunk is (cx, cz).
// cold: whether the biome at the start is cold enough to snow.
void opPlan (int64_t seed, int cx, int cz, int kind, int cold, OWHeightFn height, void *hctx, OPortal *p);
// The template blocks and their processors, the netherrack spreading
// around and dripping below, vines and leaves (the last three from a
// position hash with vanilla's odds: vanilla uses the decoration random)
void opRender (const OPortal *p, int x0, int y0, int z0, int x1, int y1, int z1, OWTarget *t);
// Bounding box including the netherrack spread around it
void opReach (const OPortal *p, int box[6]);
int opChests (const OPortal *p, int *xs, int *ys, int *zs, int max);

/* ---------------------------------------------------------- shipwrecks */

typedef struct {
  int32_t x, z;              // template position
  int16_t y;
  uint16_t tpl;
  uint8_t rot, var, beached;
  int16_t x0, z0, x1, z1, y0, y1;  // bounding box
} OShip;

void osPlan (int64_t seed, int cx, int cz, int beached, OWHeightFn height, void *hctx, OShip *s);
void osRender (const OShip *s, int x0, int y0, int z0, int x1, int y1, int z1, OWTarget *t);
// Chests: positions and loot (OD_LOOT_SHIPWRECK_*)
int osChests (const OShip *s, int *xs, int *ys, int *zs, uint8_t *loot, int max);

#endif
