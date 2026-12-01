#ifndef H_GLOBALS
#define H_GLOBALS

#include <stdint.h>
#include <unistd.h>

// Shows the task watchdog that the game loop is making progress (recover.c)
void recoverFeed (void);

#ifdef ESP_PLATFORM
  void task_yield ();

  // WireGuard tunnel to a public relay, so players can join from the
  // internet without port forwarding. Comment out WG_ENDPOINT to disable.
#else
  #define task_yield() recoverFeed()
#endif

// WiFi, WireGuard keys and the owner password live in secrets.h (not in git).
// Copy include/secrets.example.h to include/secrets.h and fill it in.
#include "secrets.h"
// block_t, B_NONE
#include "registries.h"

#define true 1
#define false 0

// TCP port, Minecraft's default is 25565
#define PORT 25565

// How many players to keep in memory, NOT the amount of concurrent players
// Even when offline, players who have logged on before take up a slot
#define MAX_PLAYERS 16

// How many mobs to allocate memory for
#define MAX_MOBS (MAX_PLAYERS)

// Manhattan distance at which mobs despawn
#define MOB_DESPAWN_DISTANCE 256

// Server game mode: 0 - survival; 1 - creative; 2 - adventure; 3 - spectator
#define GAMEMODE 0

// Difficulty: 0 - peaceful; 1 - easy; 2 - normal; 3 - hard. Scales hostile
// mob damage like vanilla (a zombie hits for 2.5 / 3 / 4.5 health points).
// Peaceful has no hostile mobs. Owners can change it with !difficulty
// (until the next restart).
#define DIFFICULTY 1

// Zombie attack damage on normal difficulty, in health points (vanilla: 3)
#define ZOMBIE_ATTACK_DAMAGE 3

// If true, players keep their items when they die. Otherwise everything
// they carry vanishes (there are no dropped items). Owners can toggle it
// with !keepinv (until the next restart).
#define KEEP_INVENTORY true

// If true, tools and flint and steel break at random, on average after as
// many uses as their vanilla durability. Owners can toggle it with
// !toolbreak (until the next restart).
#define TOOLS_BREAK false

// VM terrain proxy (relay/terrain_proxy): on Velocity connections the board
// offers its seed, dimension and block changes (bareiron:sync), and a proxy
// that answers generates and sends the chunks instead of the board. Without
// a proxy nothing changes. Owners can toggle it with !vmterrain (for later
// joins and dimension changes; until the next restart).
#define TERRAIN_PROXY true

// Knockback from a melee hit, in blocks per vanilla tick (50 ms): sideways
// away from the attacker, and upward if on the ground (vanilla: 0.4, 0.36)
#define KNOCKBACK_HORIZONTAL 0.4f
#define KNOCKBACK_VERTICAL 0.36f

// How long a shield has to be raised before it blocks (vanilla: 0.25 s)
#define SHIELD_DELAY_SECONDS 0.25f

// Dimensions (Overworld, Nether, End), see src/dimension.c. Each player is
// in a dimension of their own; every dimension someone is in is loaded at
// once (its block changes in memory), and each keeps its block changes on
// flash. The Nether and the End are unloaded again once nobody has been in
// them for DIMENSION_UNLOAD_SECONDS.
#define DIMENSION_COUNT 3
#define DIMENSION_UNLOAD_SECONDS 30
// If true, players who die in the Nether or the End respawn there, where
// someone last arrived. If false (vanilla), they respawn in the Overworld,
// at their bed or world spawn.
#define RESPAWN_IN_CURRENT_DIMENSION 1

// Overworld distances are this many times longer than Nether ones (vanilla: 8)
#define NETHER_SCALE 8

// How far from 0,0 players can go on x and z. Positions and block changes
// are stored as shorts, so past about 32000 they would wrap around.
#define WORLD_EDGE 30000

// Where players arrive in the End: on a 5x5 obsidian platform whose top is
// at END_SPAWN_Y - 1 (vanilla: 100, 49, 0)
#define END_SPAWN_X 100
#define END_SPAWN_Y 49
#define END_SPAWN_Z 0

// Max render distance, determines how many chunks to send
// Minecraft usernames allowed to use owner commands (!help in chat), comma-separated
// Only these Minecraft usernames may join, comma-separated. Comment out to allow anyone.
#define WHITELIST "NewYorkImperial,63GB,thirstygamer1,66GB"

#define OWNER_NAMES "NewYorkImperial,63GB"
// bareiron has no account verification, so anyone can join with any name.
// Owners must also type "!op <password>" once per session.

// Connections from this address come through Velocity, which verifies
// accounts (online mode), so owners from here are trusted without !op.
// Direct LAN connections still need the password.
#define TRUSTED_PROXY_IP "10.8.0.1"

#define VIEW_DISTANCE 2

// Time between server ticks in microseconds. 100 ms = 10 ticks per second,
// often enough for mobs to move smoothly. Tick counters are scaled by
// TICKS_PER_SECOND and world time follows the clock, so regen, damage,
// eating, attack cooldown and day length don't depend on this.
#define TIME_BETWEEN_TICKS 100000

// Calculated from TIME_BETWEEN_TICKS
#define TICKS_PER_SECOND ((float)1000000 / TIME_BETWEEN_TICKS)

// Initial world generation seed, will be hashed on startup
// Used in generating terrain and biomes
#define INITIAL_WORLD_SEED 0xA103DE6C

// /newworld without a seed only takes a seed whose Nether has warped forest
// (endermen, the reliable pearl source) near the spawn portal: at least
// WARPED_CHECK_MIN points of a WARPED_CHECK_STEP-block grid within
// WARPED_CHECK_RADIUS blocks of Nether 0, 0 (about 1,000 square blocks of
// it, the nearest edge at most ~30 s away). About 1 seed in 3 passes; after
// WARPED_CHECK_TRIES failures the first seed is used anyway. The world
// generator is unchanged; this only picks among its seeds.
#define WARPED_CHECK_RADIUS 128
#define WARPED_CHECK_STEP 16
#define WARPED_CHECK_MIN 4
#define WARPED_CHECK_TRIES 32

// Initial general RNG seed, will be hashed on startup
// Used in random game events like item drops and mob behavior
#define INITIAL_RNG_SEED 0xE2B9419

// Size of each bilinearly interpolated area ("minichunk")
// For best performance, CHUNK_SIZE should be a power of 2
#define CHUNK_SIZE 8

// Terrain low point - should start a bit below sea level for rivers/lakes
#define TERRAIN_BASE_HEIGHT 60

// Cave generation Y level
#define CAVE_BASE_DEPTH 24
// Caves whose floor is at or below this Y have lava in their bottom two
// layers (src/worldgen.c)
#define CAVE_LAVA_LEVEL 18

// Size of every major biome in multiples of CHUNK_SIZE
// For best performance, should also be a power of 2
#define BIOME_SIZE (CHUNK_SIZE * 8)

// Calculated from BIOME_SIZE
#define BIOME_RADIUS (BIOME_SIZE / 2)

// How many visited chunk coordinates to "remember"
// The server will not re-send chunks that the player has recently been in
// Must be at least 1, otherwise chunks will be sent on each position update
#define VISITED_HISTORY 4

// How many player-made block changes to allow (per dimension)
// Memory is taken in pages of 256 as they get used (blockstore.h), so this
// only sets the limit and the size of the save files (7 bytes per entry).
// Changing it changes the save format.
#define MAX_BLOCK_CHANGES 20000

// If defined, writes and reads world data to/from disk (or flash).
// This is a synchronous operation, and can cause performance issues if
// frequent random disk access is slow. Data is still stored in and
// accessed from memory - reading from disk is only done on startup.
// When targeting ESP-IDF, LittleFS is used to manage flash reads and
// writes. Flash is typically *very* slow and unreliable, which is why
// this option is disabled by default when targeting ESP-IDF.
// Enabled on ESP32 too: world data is saved to a LittleFS partition in flash
// (see partitions.csv), so it survives power loss.
#define SYNC_WORLD_TO_DISK

// The minimum interval (in microseconds) at which certain data is written
// to disk/flash. Bounded on the low end by TIME_BETWEEN_TICKS. By default,
// applies only to player data. Block changes are written as soon as they
// are made, but in much smaller portions. Set DISK_SYNC_BLOCKS_ON_INTERVAL
// to make this apply to block changes as well.
// 60 s: each save stalls the board ~100 ms (a flash sector erase), and
// vanilla autosaves only every 5 minutes. Dimension switches and portals
// save immediately anyway.
#define DISK_SYNC_INTERVAL 60000000

// Whether to sync block changes to disk on an interval, instead of syncing
// on each change. On systems with fast random disk access, this shouldn't
// be necessary.
// #define DISK_SYNC_BLOCKS_ON_INTERVAL

// Time in microseconds to spend waiting for data transmission before
// timing out. Default is 15s, which leaves 5s to prevent starving other
// clients from Keep Alive packets.
#define NETWORK_TIMEOUT_TIME 15000000

// Size of the receive buffer for incoming string data
#define MAX_RECV_BUF_LEN 256

// If defined, sends the server brand to clients. Doesn't do much, but will
// show up in the top-left of the F3/debug menu, in the Minecraft client.
// You can change the brand string in the "brand" variable in src/globals.c
#define SEND_BRAND

// If defined, rebroadcasts ALL incoming movement updates, disconnecting
// movement from the server's tickrate. This makes movement much smoother
// on very low tickrates, at the cost of potential network instability when
// hosting more than just a couple of players. When disabling this on low
// tickrates, consider disabling SCALE_MOVEMENT_UPDATES_TO_PLAYER_COUNT too.
#define BROADCAST_ALL_MOVEMENT

// If defined, scales the frequency at which player movement updates are
// broadcast based on the amount of players, reducing overhead for higher
// player counts. For very many players, makes movement look jittery.
// It is not recommended to use this if BROADCAST_ALL_MOVEMENT is disabled
// on low tickrates, as that might drastically decrease the update rate.
#define SCALE_MOVEMENT_UPDATES_TO_PLAYER_COUNT

// If defined, calculates fluid flow when blocks are updated near fluids
// Somewhat computationally expensive and potentially unstable
#define DO_FLUID_FLOW

// If defined, allows players to craft and use chests.
// Chests take up 15 block change slots each, require additional checks,
// and use some terrible memory hacks to function. On some platforms, this
// could cause bad performance or even crashes during gameplay.
#define ALLOW_CHESTS

// If defined, enables flight for all players. As a side-effect, allows
// players to sprint when starving.
// #define ENABLE_PLAYER_FLIGHT

// If defined, enables the item pickup animation when mining a block/
// Does not affect how item pickups work! Items from broken blocks still
// get placed directly in the inventory, this is just an animation.
// Relatively inexpensive, though requires sending a few more packets
// every time a block is broken.
#define ENABLE_PICKUP_ANIMATION

// If defined, players are able to receive damage from nearby cacti.
#define ENABLE_CACTUS_DAMAGE

// If defined, logs unrecognized packet IDs
// #define DEV_LOG_UNKNOWN_PACKETS

// If defined, logs cases when packet length doesn't match parsed byte count
#define DEV_LOG_LENGTH_DISCREPANCY

// If defined, log chunk generation events
// #define DEV_LOG_CHUNK_GENERATION

// If defined, allows dumping world data by sending 0xBEEF (big-endian),
// and uploading world data by sending 0xFEED, followed by the data buffer.
// Doesn't implement authentication, hence disabled by default.
// #define DEV_ENABLE_BEEF_DUMPS

#define STATE_NONE 0
#define STATE_STATUS 1
#define STATE_LOGIN 2
#define STATE_TRANSFER 3
#define STATE_CONFIGURATION 4
#define STATE_PLAY 5

extern ssize_t recv_count;
extern uint8_t recv_buffer[MAX_RECV_BUF_LEN];

extern uint32_t world_seed;
extern uint32_t world_seed_raw;
extern uint32_t rng_seed;

extern uint16_t world_time;
extern uint32_t server_ticks;

extern char motd[];
extern uint8_t motd_len;

#ifdef SEND_BRAND
  extern char brand[];
  extern uint8_t brand_len;
#endif

extern uint16_t client_count;

#pragma pack(push, 1)

// A player-made block change (blockstore.h). Packed to 7 bytes: the ESP32
// can't load a 16-bit value from an odd address, but GCC reads the fields
// of a packed struct a byte at a time, so access them only through the
// struct (never through a pointer to a field). block is B_NONE in an empty
// entry. A chest's 14 item entries hold two slots each in their first 6
// bytes instead (chestSlot in blockstore.h).
typedef struct {
  short x;
  short z;
  uint8_t y;
  block_t block;
} BlockChange;

typedef struct {
  uint8_t uuid[16];
  char name[16];
  int client_fd;
  short x;
  uint8_t y;
  short z;
  short visited_x[VISITED_HISTORY];
  short visited_z[VISITED_HISTORY];
  #ifdef SCALE_MOVEMENT_UPDATES_TO_PLAYER_COUNT
    uint16_t packets_since_update;
  #endif
  int8_t yaw;
  int8_t pitch;
  uint8_t grounded_y;
  uint8_t health;
  uint8_t hunger;
  uint16_t saturation;
  uint8_t hotbar;
  uint16_t inventory_items[41];
  uint16_t craft_items[9];
  uint8_t inventory_count[41];
  uint8_t craft_count[9];
  // Usage depends on player's flags, see below
  // When no flags are set, acts as cursor item ID
  uint16_t flagval_16;
  // Usage depends on player's flags, see below
  // When no flags are set, acts as cursor item count
  uint8_t flagval_8;
  // 0x01 - attack cooldown, uses flagval_8 as the timer
  // 0x02 - has not spawned yet
  // 0x04 - sneaking
  // 0x08 - sprinting
  // 0x10 - eating, makes flagval_16 act as eating timer
  // 0x20 - client loading, uses flagval_16 as fallback timer
  // 0x40 - movement update cooldown
  // 0x80 - craft_items lock (for storing pointers)
  uint8_t flags;
} PlayerData;

typedef struct {
  uint8_t type;
  short x;
  // When the mob is dead (health is 0), the Y coordinate acts
  // as a timer for deleting and deallocating the mob
  uint8_t y;
  short z;
  // Lower 5 bits: health
  // Middle 1 bit: sheep sheared, unused for other mobs
  // Upper 2 bits: panic timer
  uint8_t data;
} MobData;

#pragma pack(pop)

union EntityDataValue {
  uint8_t byte;
  int pose;
};

typedef struct {
  uint8_t index;
  // 0 - Byte
  // 21 - Pose
  int type;
  union EntityDataValue value;
} EntityData;

// Block changes are BC(i), kept in heap pages per dimension (blockstore.h);
// block_changes_count is one past the last entry in use in current_dimension.

extern PlayerData player_data[MAX_PLAYERS];
extern int player_data_count;

extern MobData mob_data[MAX_MOBS];

// The dimension being worked on (src/dimension.c): the one whose block
// changes getBlockAt and makeBlockChange see, whose terrain is generated,
// and whose players get block, entity and sound packets. Set with
// setDimension before acting for a player, a mob or a dimension.
extern uint8_t current_dimension;
// The dimension each player (by player_data slot) is in
extern uint8_t player_dimension[MAX_PLAYERS];
// The dimension each mob (by mob_data slot) is in
extern uint8_t mob_dimension[MAX_MOBS];

#endif
