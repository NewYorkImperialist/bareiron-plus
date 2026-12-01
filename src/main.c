#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <errno.h>
#include <math.h>

#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME 0
#endif

#ifdef ESP_PLATFORM
  #include "freertos/FreeRTOS.h"
  #include "freertos/task.h"
  #include "nvs_flash.h"
  #include "esp_wifi.h"
  #include "esp_heap_caps.h"
  #include "esp_event.h"
  #include "esp_timer.h"
  #include "esp_system.h"
  #include "lwip/sockets.h"
  #include "lwip/netdb.h"
#else
  #include <sys/types.h>
  #ifdef _WIN32
    #include <winsock2.h>
    #include <ws2tcpip.h>
  #else
    #include <sys/socket.h>
    #include <netinet/in.h>
    #include <netinet/tcp.h>
    #include <arpa/inet.h>
  #endif
  #include <unistd.h>
  #include <time.h>
#endif

#include "globals.h"
#include "stronghold.h"
#include "drops.h"
#include "explosion.h"
#include "tools.h"
#include "varnum.h"
#include "packets.h"
#include "worldgen.h"
#include "registries.h"
#include "procedures.h"
#include "mobs.h"
#include "vanilla.h"
#include "serialize.h"
#include "tunnel.h"
#include "dimension.h"
#include "blockstore.h"
#include "throwables.h"
#include "recover.h"

/**
 * Routes an incoming packet to its packet handler or procedure.
 *
 * Full disclosure, I think this whole thing is a bit of a mess.
 * The packet handlers started out as having proper error checks and
 * handling, but that turned out to be very tedious and space/time
 * consuming, and didn't really help with resolving errors. Not to mention
 * that all those checks likely compound into a non-negligible performance
 * hit on embedded systems.
 *
 * I think the way forward would be to gut the return values of the packet
 * handlers, as most of them only ever return 0, and others aren't checked
 * here. The length discrepancy checks at the bottom already do a good job
 * at preventing this from derailing completely in case of a bad packet,
 * and I think leaning into those is fine.
 *
 * In other words, I think the sc_/cs_ handlers should be of type `void`,
 * and should simply return early when there's a failure that prevents the
 * server from handling a packet. Any data that's left unhandled/unread
 * will be caught by the length discrepancy checks. That's more or less
 * how it already works, just not explicitly.
 *
 * Why have I not done this yet? Well, I'm close to uploading the video,
 * and I don't want to risk refactoring anything this close to release.
 */
// S->C Login Disconnect: reason (a JSON text component) on the player's
// screen, then the main loop sees the closed connection and cleans up
static void loginDisconnect (int client_fd, const char *reason, int len) {
  writeVarInt(client_fd, 1 + sizeVarInt(len) + len);
  writeVarInt(client_fd, 0x00);
  writeVarInt(client_fd, len);
  send_all(client_fd, reason, len);
  flush_send();
  shutdownClient(client_fd);
  recv_count = 0;
}

void handlePacket (int client_fd, int length, int packet_id, int state) {

  // Count the amount of bytes received to catch length discrepancies
  uint64_t bytes_received_start = total_bytes_received;

  switch (packet_id) {

    case 0x00:
      if (state == STATE_NONE) {
        if (cs_handshake(client_fd)) break;
      } else if (state == STATE_STATUS) {
        if (sc_statusResponse(client_fd)) break;
      } if (state == STATE_LOGIN) {
        uint8_t uuid[16];
        char name[16];
        if (cs_loginStart(client_fd, uuid, name)) break;
        // Low on memory (recover.c): turned away like at a full vanilla
        // server ("The server is full!") until free heap is back
        if (recoverShedding()) {
          printf("[RECOVER] heap low: turned %s away (server full)\n", name);
          const char reason[] = "{\"translate\":\"multiplayer.disconnect.server_full\"}";
          loginDisconnect(client_fd, reason, sizeof(reason) - 1);
          return;
        }
        #ifdef WHITELIST
        if (!nameInList(WHITELIST, name)) {
          printf("Rejected %s: not on whitelist\n", name);
          // S->C Login Disconnect, reason as a JSON text component
          const char reason[] = "{\"text\":\"You are not whitelisted on this server.\"}";
          writeVarInt(client_fd, 1 + sizeVarInt(sizeof(reason) - 1) + sizeof(reason) - 1);
          writeVarInt(client_fd, 0x00);
          writeVarInt(client_fd, sizeof(reason) - 1);
          send_all(client_fd, reason, sizeof(reason) - 1);
          flush_send();
          // The main loop sees the closed connection and cleans up
          shutdownClient(client_fd);
          recv_count = 0;
          return;
        }
        #endif
        kickDuplicateLogin(client_fd, uuid);
        if (reservePlayerData(client_fd, uuid, name)) {
          recv_count = 0;
          return;
        }
        if (isTrustedProxy(client_fd)) {
          // S->C Set Compression. Only Velocity gets this: it lets us send
          // light data compressed. The threshold is above every packet the
          // proxy sends us, so incoming packets are never actually compressed.
          writeVarInt(client_fd, 1 + sizeVarInt(32768));
          writeVarInt(client_fd, 0x03);
          writeVarInt(client_fd, 32768);
          setFramed(client_fd, true);
        }
        if (sc_loginSuccess(client_fd, uuid, name)) break;
      } else if (state == STATE_CONFIGURATION) {
        if (cs_clientInformation(client_fd)) break;
        if (sc_knownPacks(client_fd)) break;
        if (sc_registries(client_fd)) break;

        #ifdef SEND_BRAND
        if (sc_sendPluginMessage(client_fd, "minecraft:brand", (uint8_t *)brand, brand_len)) break;
        #endif
      }
      break;

    case 0x01:
      // Handle status ping
      if (state == STATE_STATUS) {
        // No need for a packet handler, just echo back the long verbatim
        writeByte(client_fd, 9);
        writeByte(client_fd, 0x01);
        writeUint64(client_fd, readUint64(client_fd));
        // Send it now: closing the connection discards anything still buffered
        flush_send();
        // Close connection after this
        recv_count = 0;
        return;
      }
      break;

    case 0x02:
      if (state == STATE_CONFIGURATION) cs_pluginMessage(client_fd);
      break;

    case 0x03:
      if (state == STATE_LOGIN) {
        printf("Client Acknowledged Login\n\n");
        setClientState(client_fd, STATE_CONFIGURATION);
      } else if (state == STATE_CONFIGURATION) {
        printf("Client Acknowledged Configuration\n\n");

        // Enter client into "play" state
        setClientState(client_fd, STATE_PLAY);
        sc_loginPlay(client_fd);

        PlayerData *player;
        if (getPlayerData(client_fd, &player)) break;

        // VM terrain proxy: offer the world; until it answers, chunks as usual
        sc_terrainSync(client_fd);

        // The /commands this player can use, for the client's autocomplete
        sc_declareCommands(client_fd);

        // Send full client spawn sequence
        spawnPlayer(player);

        // Register all existing players (the Tab list is global, like
        // vanilla). Their entities, the mobs, drops and primed TNT of the
        // player's dimension follow.
        for (int i = 0; i < MAX_PLAYERS; i ++) {
          if (player_data[i].client_fd == -1) continue;
          // Note that this will also filter out the joining player
          if (player_data[i].flags & 0x20) continue;
          sc_playerInfoUpdateAddPlayer(client_fd, player_data[i]);
        }
        sendDimensionEntitiesTo(player);

      }
      break;

    case 0x07:
      if (state == STATE_CONFIGURATION) {
        printf("Received Client's Known Packs\n");
        printf("  Finishing configuration\n\n");
        sc_finishConfiguration(client_fd);
      }
      break;

    case 0x06:
      // A /command (the client autocompletes from Declare Commands)
      if (state == STATE_PLAY) cs_chatCommand(client_fd);
      break;

    case 0x08:
      if (state == STATE_PLAY) cs_chat(client_fd);
      break;

    case 0x0B:
      if (state == STATE_PLAY) cs_clientStatus(client_fd);
      break;

    case 0x0C: // Client tick (ignored)
      break;

    case 0x11:
      if (state == STATE_PLAY) cs_clickContainer(client_fd);
      break;

    case 0x12:
      if (state == STATE_PLAY) cs_closeContainer(client_fd);
      break;

    case 0x1B:
      if (state == STATE_PLAY) {
        // Serverbound keep-alive (ignored)
        discard_all(client_fd, length, false);
      }
      break;

    case 0x19:
      if (state == STATE_PLAY) cs_interact(client_fd);
      break;

    case 0x32:
      if (state == STATE_PLAY) cs_selectTrade(client_fd);
      break;

    case 0x1D:
    case 0x1E:
    case 0x1F:
    case 0x20:
      if (state == STATE_PLAY) {

        double x, y, z;
        float yaw, pitch;
        uint8_t on_ground;

        // Read player position (and rotation)
        if (packet_id == 0x1D) cs_setPlayerPosition(client_fd, &x, &y, &z, &on_ground);
        else if (packet_id == 0x1F) cs_setPlayerRotation (client_fd, &yaw, &pitch, &on_ground);
        else if (packet_id == 0x20) cs_setPlayerMovementFlags (client_fd, &on_ground);
        else cs_setPlayerPositionAndRotation(client_fd, &x, &y, &z, &yaw, &pitch, &on_ground);

        PlayerData *player;
        if (getPlayerData(client_fd, &player)) break;

        // Positions the server can't hold: NaN, infinities and beyond the
        // world's edge (vanilla kicks for these). Rotations are clamped.
        // (NaN fails every comparison.)
        if (packet_id == 0x1D || packet_id == 0x1E) {
          if (!(x > -3.0e7 && x < 3.0e7 && y > -1.0e5 && y < 1.0e5 && z > -3.0e7 && z < 3.0e7)) break;
          // Positions are kept as shorts: past WORLD_EDGE, x and z would
          // wrap around (other chunks, digs landing 65536 blocks away).
          // Keep the player inside, like the build height below.
          if (x < -WORLD_EDGE || x > WORLD_EDGE || z < -WORLD_EDGE || z > WORLD_EDGE) {
            x = x < -WORLD_EDGE ? -WORLD_EDGE : (x > WORLD_EDGE ? WORLD_EDGE : x);
            z = z < -WORLD_EDGE ? -WORLD_EDGE : (z > WORLD_EDGE ? WORLD_EDGE : z);
            sc_synchronizePlayerPosition(client_fd, x, y, z, player->yaw * 180 / 127, player->pitch * 90 / 127);
          }
        }
        if (packet_id == 0x1E || packet_id == 0x1F) {
          // The client's yaw keeps growing as the player turns around
          if (!(yaw > -1.0e9f && yaw < 1.0e9f)) yaw = 0;
          else if (yaw > 360.0f || yaw < -360.0f) yaw = fmodf(yaw, 360.0f);
          if (!(pitch >= -90.0f && pitch <= 90.0f)) pitch = pitch > 0 ? 90.0f : (pitch < 0 ? -90.0f : 0);
        }

        // Where this packet puts the player's feet: a fast fall can reach
        // shallow water and the ground under it in a single packet, so the
        // previous position isn't enough. Rotation and flag packets don't
        // move the player.
        int feet_x = player->x, feet_y = player->y, feet_z = player->z;
        if (packet_id == 0x1D || packet_id == 0x1E) {
          feet_x = (int)x; if (feet_x > x) feet_x --;
          feet_y = (int)y; if (feet_y > y) feet_y --;
          feet_z = (int)z; if (feet_z > z) feet_z --;
          // The exact spot, for eyes of ender (stronghold.c)
          notePlayerExactPos(player, x, z);
          // Kept within 0 to 255, like the stored position below
          if (feet_y < 0) feet_y = 0;
          if (feet_y > 255) feet_y = 255;
        }
        block_t block_feet = getBlockAt(feet_x, feet_y, feet_z);
        uint8_t swimming = block_feet >= B_water && block_feet < B_water + 8;
        // Ladders and vines (the climbable tag) reset a fall, like water,
        // and so do cobwebs (stuck in a block) and lava (vanilla halves the
        // fall every tick in it)
        if (block_feet == B_ladder || block_feet == B_vine ||
            block_feet == B_weeping_vines || block_feet == B_weeping_vines_plant ||
            block_feet == B_twisting_vines || block_feet == B_twisting_vines_plant ||
            block_feet == B_cobweb || isLavaId(block_feet)) swimming = true;

        // Exact feet height: from this packet, else the last one that had it
        float fall_y;
        if (packet_id == 0x1D || packet_id == 0x1E) fall_y = y < 0 ? 0 : (y > 255 ? 255 : (float)y);
        else {
          float ex, ez, emx, emy, emz;
          getPlayerExactMotion(player, &ex, &fall_y, &ez, &emx, &emy, &emz);
        }
        // The highest point of the fall: grounded_y holds its block, and
        // fall_peak the exact height while it's in that block (code that
        // moves grounded_y elsewhere, e.g. a teleport, sets only the block)
        int pslot = player - player_data;
        float peak = player->grounded_y;
        if ((int)floorf(fall_peak[pslot]) == player->grounded_y) peak = fall_peak[pslot];

        // Handle fall damage. Like vanilla, a player who's allowed to fly
        // (!fly) never takes any, and water breaks a fall. An ender pearl's
        // teleport resets the fall too (throwables.c).
        if (swimming || playerMayFly(player) || pearlTeleportPending(player, feet_y)) {
          player->grounded_y = feet_y;
          fall_peak[pslot] = fall_y;
        } else if (on_ground) {
          // Vanilla: ceil((fall distance - 3) * multiplier), from the exact
          // heights; landing on a hay bale takes a fifth
          float fall = peak - fall_y - 3.0f;
          if (getBlockAt(feet_x, (int)floorf(fall_y - 0.2f), feet_z) == B_hay_block) fall *= 0.2f;
          int16_t damage = fall > 0.001f ? (int16_t)ceilf(fall - 0.001f) : 0;
          if (damage > 0 && (GAMEMODE == 0 || GAMEMODE == 2)) {
            hurtEntity(client_fd, -1, D_fall, damage > 255 ? 255 : damage);
          }
          player->grounded_y = feet_y;
          fall_peak[pslot] = fall_y;
        } else if (fall_y > peak) {
          // In the air above where the fall is measured from (jumped,
          // climbed or knocked up): a fall counts from the highest point
          player->grounded_y = feet_y;
          fall_peak[pslot] = fall_y;
        }

        // Don't continue if all we got were flags
        if (packet_id == 0x20) break;

        // Update rotation in player data (if applicable)
        if (packet_id != 0x1D) {
          player->yaw = ((short)(yaw + 540) % 360 - 180) * 127 / 180;
          player->pitch = pitch / 90.0f * 127.0f;
        }

        // Whether to broadcast player position to other players
        uint8_t should_broadcast = true;

        #ifndef BROADCAST_ALL_MOVEMENT
          // If applicable, tie movement updates to the tickrate by using
          // a flag that gets reset on every tick. It might sound better
          // to just make the tick handler broadcast position updates, but
          // then we lose precision. While position is stored using integers,
          // here the client gives us doubles and floats directly.
          should_broadcast = !(player->flags & 0x40);
          if (should_broadcast) player->flags |= 0x40;
        #endif

        #ifdef SCALE_MOVEMENT_UPDATES_TO_PLAYER_COUNT
          // If applicable, broadcast only every client_count-th movement update
          if (++player->packets_since_update < client_count) {
            should_broadcast = false;
          } else {
            // Note that this does not explicitly set should_broadcast to true
            // This allows the above BROADCAST_ALL_MOVEMENT check to compound
            // Whether that's ever favorable is up for debate
            player->packets_since_update = 0;
          }
        #endif

        // Movement is optional while the VM link is backed up: the next move
        // goes from what the others hold, and the client repeats its
        // position at least every second. Players still loading in haven't
        // been shown to anyone yet (handlePlayerJoin).
        if (should_broadcast && !muxCongested() && !(player->flags & 0x20)) {
          // If the packet had no rotation data, calculate it from player data
          if (packet_id == 0x1D) {
            yaw = player->yaw * 180 / 127;
            pitch = player->pitch * 90 / 127;
          }
          // Send current position data to all connected players, as one
          // broadcast (sent once on the VM link, see bcastStart)
          bcastStart();
          for (int i = 0; i < MAX_PLAYERS; i ++) {
            if (player_data[i].client_fd == -1) continue;
            if (player_data[i].flags & 0x20) continue;
            if (player_data[i].client_fd == client_fd) continue;
            // Only those in the same dimension see this player
            if (player_dimension[i] != player_dimension[player - player_data]) continue;
            bcastAdd(player_data[i].client_fd);
          }
          // Relative moves, full syncs now and then (procedures.c)
          broadcastPlayerMovement(player, packet_id != 0x1F, packet_id != 0x1D, x, y, z, yaw, pitch);
          bcastEnd();
        }

        // Don't continue if all we got was rotation data
        if (packet_id == 0x1F) break;

        // Sprinting and swimming cost food (src/vanilla.c), and so do
        // jumps (updatePlayerMotion)
        vanillaMovement(player, x, z, on_ground, block_feet >= B_water && block_feet < B_water + 8);

        // Cast the values to short to get integer position
        short cx = x, cy = y < -1000 ? -1000 : (y > 1000 ? 1000 : y), cz = z;
        // (rounded down: -3.0 is block -3, -2.5 block -3)
        if (cx > x) cx -= 1;
        if (cz > z) cz -= 1;
        // Determine the player's chunk coordinates
        short _x = div_floor(cx, 16), _z = div_floor(cz, 16);
        // Calculate distance between previous and current chunk coordinates
        short dx = _x - div_floor(player->x, 16);
        short dz = _z - div_floor(player->z, 16);

        // Prevent players from leaving the world
        if (cy < 0 && current_dimension == DIM_the_end) {
          // The End has no floor: falling well below the island is deadly
          if (cy < -32 && player->health != 0) hurtEntity(client_fd, -1, D_out_of_world, 255);
          cy = 0;
        } else if (cy < 0) {
          cy = 0;
          player->grounded_y = 0;
          sc_synchronizePlayerPosition(client_fd, x, 0, z, player->yaw * 180 / 127, player->pitch * 90 / 127);
        } else if (cy > 255) {
          cy = 255;
          sc_synchronizePlayerPosition(client_fd, x, 255, z, player->yaw * 180 / 127, player->pitch * 90 / 127);
        }

        #ifdef ENABLE_CACTUS_DAMAGE
        // Which neighboring blocks the hitbox (0.6 wide, 1.8 tall) reaches
        // into, for cactus damage (handleServerTick)
        {
          double fx = x - cx, fy = y - cy, fz = z - cz;
          hitbox_reach[player - player_data] =
            (fx > 0.7 + 1e-7) | (fx < 0.3 - 1e-7) << 1 | (fz > 0.7 + 1e-7) << 2 |
            (fz < 0.3 - 1e-7) << 3 | (fy > 0.2 + 1e-7) << 4;
        }
        #endif

        // Update position in player data
        player->x = cx;
        player->y = cy;
        player->z = cz;

        // Exit early if no chunk borders were crossed
        if (dx == 0 && dz == 0) break;

        // The last chunk we centered this player's view on. The client drops
        // chunks outside the view square around that center, so we always
        // re-center and send every chunk that wasn't in the old square.
        // (The old code skipped "recently visited" chunks without re-centering,
        // which left holes when walking back and forth.)
        int old_x = player->visited_x[VISITED_HISTORY - 1];
        int old_z = player->visited_z[VISITED_HISTORY - 1];
        if (old_x == _x && old_z == _z) break;
        // Missing chunks are then sent one at a time by the main loop
        recenterChunks(player, _x, _z);

        // Maybe spawn a mob in the newly loaded chunks: passive mobs, zombies,
        // skeletons and endermen in the Overworld, endermen in the Nether's
        // warped forests (src/mobs.c)
        // (not while low on memory, see recover.c)
        if (!recoverShedding()) spawnMobsInNewChunk(_x, _z, dx, dz, cy);



      }
      break;

    case 0x29:
      if (state == STATE_PLAY) cs_playerCommand(client_fd);
      break;

    case 0x15:
      if (state == STATE_PLAY) cs_playPluginMessage(client_fd, length);
      else discard_all(client_fd, length, false);
      break;

    case 0x2A:
      if (state == STATE_PLAY) cs_playerInput(client_fd);
      break;

    case 0x2B:
      if (state == STATE_PLAY) cs_playerLoaded(client_fd);
      break;

    case 0x34:
      if (state == STATE_PLAY) cs_setHeldItem(client_fd);
      break;
	
    case 0x3C:
      if (state == STATE_PLAY) cs_swingArm(client_fd);
      break;

    case 0x27:
      if (state == STATE_PLAY) cs_playerAbilities(client_fd);
      break;

    case 0x28:
      if (state == STATE_PLAY) cs_playerAction(client_fd);
      break;

    case 0x3F:
      if (state == STATE_PLAY) cs_useItemOn(client_fd);
      break;

    case 0x40:
      if (state == STATE_PLAY) cs_useItem(client_fd);
      break;

    default:
      #ifdef DEV_LOG_UNKNOWN_PACKETS
        printf("Unknown packet: 0x");
        if (packet_id < 16) printf("0");
        printf("%X, length: %d, state: %d\n\n", packet_id, length, state);
      #endif
      discard_all(client_fd, length, false);
      break;

  }

  // Detect and fix incorrectly parsed packets
  int processed_length = total_bytes_received - bytes_received_start;
  if (processed_length == length) return;

  if (length > processed_length) {
    discard_all(client_fd, length - processed_length, false);
  }

  #ifdef DEV_LOG_LENGTH_DISCREPANCY
  if (processed_length != 0) {
    printf("WARNING: Packet 0x");
    if (packet_id < 16) printf("0");
    printf("%X parsed incorrectly!\n  Expected: %d, parsed: %d\n\n", packet_id, length, processed_length);
  }
  #endif
  #ifdef DEV_LOG_UNKNOWN_PACKETS
  if (processed_length == 0) {
    printf("Unknown packet: 0x");
    if (packet_id < 16) printf("0");
    printf("%X, length: %d, state: %d\n\n", packet_id, length, state);
  }
  #endif

}

#ifdef ESP_PLATFORM
#ifndef TUNNEL_ENABLED
// WireGuard send counters for [STATS]. Real values come from
// patches/esp_wireguard-stats-counters.patch; these zeros are the fallback.
__attribute__((weak)) volatile uint32_t wg_tx_ok = 0, wg_tx_fail = 0, wg_tx_nomem = 0;
#endif

// Starts a new window for the lowest-free-heap reading in [STATS].
// IDF 5.5 simply restarts the window when monitoring is already active,
// even though the header says that call fails, so stop and start again
// if a later version ever does. The first call allocates a small array.
static void restartHeapWindow () {
  if (heap_caps_monitor_local_minimum_free_size_start() != ESP_OK) {
    heap_caps_monitor_local_minimum_free_size_stop();
    heap_caps_monitor_local_minimum_free_size_start();
  }
}
#endif

// When each client slot's unfinished packet started arriving (ms, wrapping
// every 65 s, 0 = none)
static uint16_t partial_since[MAX_PLAYERS];

// Peeks at the client's queued bytes: 1 if they hold the start of a packet
// of up to MAX_RECV_BUF_LEN bytes (length prefix included) that hasn't
// fully arrived yet, otherwise 0 (whole, too big to wait for, or malformed:
// the normal read handles those).
static int packetIncomplete (int client_fd) {
  ssize_t have = peek_recv(client_fd, recv_buffer, MAX_RECV_BUF_LEN);
  if (have <= 0) return 0;
  uint32_t length = 0;
  for (int i = 0; i < 5; i ++) {
    if (i >= have) return 1; // the length prefix itself is incomplete
    length |= (uint32_t)(recv_buffer[i] & 0x7F) << (7 * i);
    if (!(recv_buffer[i] & 0x80)) {
      uint32_t total = (uint32_t)i + 1 + length;
      return total <= MAX_RECV_BUF_LEN && (uint32_t)have < total;
    }
  }
  return 0;
}

int main () {
  #ifdef _WIN32 //initialize windows socket
    WSADATA wsa;
      if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        fprintf(stderr, "WSAStartup failed\n");
        exit(EXIT_FAILURE);
      }
  #endif

  // Automatic recovery (recover.c): the board runs recoverBoot in app_main
  #ifndef ESP_PLATFORM
  recoverBoot();
  #endif
  recoverGameStart();
  // After a crash loop: networking only, the world isn't touched
  if (recoverSafeMode()) recoverSafeLoop();

  // Flash storage first: a world made with /newworld has its own seed
  if (mountStorage()) exit(EXIT_FAILURE);
  world_seed_raw = readWorldSeed(world_seed);
  printf("World seed: %lu\n", (unsigned long)world_seed_raw);

  // Hash the seeds to ensure they're random enough
  world_seed = splitmix64(world_seed_raw);
  printf("World seed (hashed): ");
  for (int i = 3; i >= 0; i --) printf("%X", (unsigned int)((world_seed >> (8 * i)) & 255));

  rng_seed = splitmix64(rng_seed);
  printf("\nRNG seed (hashed): ");
  for (int i = 3; i >= 0; i --) printf("%X", (unsigned int)((rng_seed >> (8 * i)) & 255));
  printf("\n\n");

  // Block changes start out empty: no pages (blockstore.c)

  // Start the disk/flash serializer (if applicable)
  if (initSerializer()) exit(EXIT_FAILURE);

  // Initialize all file descriptor references to -1 (unallocated)
  int clients[MAX_PLAYERS], client_index = 0;
  for (int i = 0; i < MAX_PLAYERS; i ++) {
    clients[i] = -1;
    client_states[i * 2] = -1;
    player_data[i].client_fd = -1;
  }
  // Lets disconnectClient free a slot even when it only has a copy of the fd
  registerClientSlots(clients);

  // Create server TCP socket
  int server_fd, opt = 1;
  struct sockaddr_in server_addr, client_addr;
  socklen_t addr_len = sizeof(client_addr);

  server_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (server_fd == -1) {
    perror("socket failed");
    exit(EXIT_FAILURE);
  }
#ifdef _WIN32
  if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR,
      (const char*)&opt, sizeof(opt)) < 0) {
#else
  if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
#endif    
    perror("socket options failed");
    exit(EXIT_FAILURE);
  }

  // Bind socket to IP/port
  server_addr.sin_family = AF_INET;
  server_addr.sin_addr.s_addr = INADDR_ANY;
  server_addr.sin_port = htons(PORT);

  if (bind(server_fd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
    perror("bind failed");
    close(server_fd);
    exit(EXIT_FAILURE);
  }

  // Listen for incoming connections
  if (listen(server_fd, 5) < 0) {
    perror("listen failed");
    close(server_fd);
    exit(EXIT_FAILURE);
  }
  printf("Server listening on port %d...\n", PORT);

  // Make the socket non-blocking
  // This is necessary to not starve the idle task during slow connections
  #ifdef _WIN32
    u_long mode = 1;  // 1 = non-blocking
    if (ioctlsocket(server_fd, FIONBIO, &mode) != 0) {
      fprintf(stderr, "Failed to set non-blocking mode\n");
      exit(EXIT_FAILURE);
    }
  #else
  int flags = fcntl(server_fd, F_GETFL, 0);
  fcntl(server_fd, F_SETFL, flags | O_NONBLOCK);
  #endif

  // Track time of last server tick (in microseconds)
  int64_t last_tick_time = get_program_time();

  #ifdef ESP_PLATFORM
  // [STATS] shows the lowest free heap since its previous line. While that
  // window is active, esp_get_minimum_free_heap_size() only covers the
  // window too, so the all-time low is tracked here, starting from boot.
  size_t heap_min_all = esp_get_minimum_free_heap_size();
  restartHeapWindow();
  #endif
  recoverLoopStart();

  /**
   * Cycles through all connected clients, handling one packet at a time
   * from each player. With every iteration, attempts to accept a new
   * client connection.
   */
  while (true) {
    // Send whatever the previous iteration queued up
    flush_send();
    // Check if it's time to yield to the idle task
    task_yield();
    // Low heap, WiFi outage, link checks (recover.c)
    recoverPoll();

    // Attempt to accept a new connection
    for (int i = 0; i < MAX_PLAYERS; i ++) {
      if (clients[i] != -1) continue;
      clients[i] = accept(server_fd, (struct sockaddr *)&client_addr, &addr_len);
      // If the accept was successful, make the client non-blocking too
      if (clients[i] != -1) {
        partial_since[i] = 0;
        printf("New client, fd: %d\n", clients[i]);
      #ifdef _WIN32
        u_long mode = 1;
        ioctlsocket(clients[i], FIONBIO, &mode);
      #else
        int flags = fcntl(clients[i], F_GETFL, 0);
        fcntl(clients[i], F_SETFL, flags | O_NONBLOCK);
      #endif
        // Send small packets (item pickups, block updates) immediately.
        // Outgoing data is already batched in send_all, so Nagle only adds delay.
        int nodelay = 1;
        setsockopt(clients[i], IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof(nodelay));
        // Direct connections are never the proxy, even if this fd number
        // last belonged to a relay connection
        setTrusted(clients[i], false);
        client_count ++;
      }
      break;
    }

    #ifdef TUNNEL_MUX
    // Players arriving on the multiplexed VM link (see mux.c). They have a
    // virtual fd instead of a socket. They come from Velocity, which
    // verified their accounts, so they're trusted.
    int link_fd = muxPoll();
    if (link_fd != -1) {
      int i = 0;
      while (i < MAX_PLAYERS && clients[i] != -1) i ++;
      if (i == MAX_PLAYERS) {
        printf("[MUX] No free client slot, closing %d\n", link_fd);
        muxClose(link_fd);
      } else {
        clients[i] = link_fd;
        partial_since[i] = 0;
        printf("New client via VM link, fd: %d\n", link_fd);
        setTrusted(link_fd, true);
        client_count ++;
      }
    }
    #elif defined(TUNNEL_ENABLED)
    // Players arriving through the relay tunnel (see tunnel.c). They come
    // from Velocity, which verified their accounts, so they're trusted.
    int relay_fd = tunnelPoll();
    if (relay_fd != -1) {
      int i = 0;
      while (i < MAX_PLAYERS && clients[i] != -1) i ++;
      if (i == MAX_PLAYERS) {
        printf("[TUNNEL] No free client slot, closing fd %d\n", relay_fd);
        close(relay_fd);
      } else {
        // Already non-blocking (set up in tunnel.c)
        clients[i] = relay_fd;
        partial_since[i] = 0;
        printf("New client via relay, fd: %d\n", relay_fd);
        int nodelay = 1;
        setsockopt(relay_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        setTrusted(relay_fd, true);
        client_count ++;
      }
    }
    #endif

    // Look for valid connected clients
    client_index ++;
    if (client_index == MAX_PLAYERS) client_index = 0;
    if (clients[client_index] == -1) continue;

    // Handle periodic events (server ticks)
    int64_t time_since_last_tick = get_program_time() - last_tick_time;
    if (time_since_last_tick > TIME_BETWEEN_TICKS) {
      int64_t tick_start = get_program_time();
      handleServerTick(time_since_last_tick);
      // Ticks run on a fixed schedule, so the time spent inside a tick doesn't
      // stretch the interval. Ticks that came late (e.g. while a chunk was
      // being sent) are made up back to back, so tick-counted timers keep
      // real time, but never more than one second's worth.
      last_tick_time += TIME_BETWEEN_TICKS;
      if (tick_start - last_tick_time > 1000000) last_tick_time = tick_start;
      #ifdef ESP_PLATFORM
      static int64_t stat_time = 0, tick_max = 0;
      int64_t tick_end = get_program_time();
      if (tick_end - tick_start > tick_max) tick_max = tick_end - tick_start;
      if (tick_end - stat_time > 5000000) {
        stat_time = tick_end;
        wifi_ap_record_t ap; int rssi = 0;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) rssi = ap.rssi;
        // low5s: lowest free heap since the previous line; stack: bytes of
        // this task's stack that have never been used
        size_t heap_low = heap_caps_get_minimum_free_size(MALLOC_CAP_DEFAULT);
        if (heap_low < heap_min_all) heap_min_all = heap_low;
        printf("[STATS] players=%d heap=%u minheap=%u low5s=%u largest=%u tick_max_ms=%lld blocks=%d/%d rssi=%d stack=%u rst=%s",
          client_count, (unsigned)esp_get_free_heap_size(), (unsigned)heap_min_all, (unsigned)heap_low,
          (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
          tick_max / 1000, block_changes_count, MAX_BLOCK_CHANGES, rssi,
          (unsigned)uxTaskGetStackHighWaterMark(NULL), resetReasonName());
        #if defined(TUNNEL_MUX)
        // link: VM link up; ring/peak: bytes queued for it now / at most
        // since the previous line; stalls: writes that had to wait for room
        uint32_t ring, peak, stalls; uint64_t link_bytes, fanout_bytes;
        muxStats(&ring, &peak, &link_bytes, &fanout_bytes, &stalls);
        printf(" link=%d ring=%u peak=%u stalls=%u up_kb=%u fanout_kb=%u\n", muxLinkUp(),
          (unsigned)ring, (unsigned)peak, (unsigned)stalls,
          (unsigned)(link_bytes / 1024), (unsigned)(fanout_bytes / 1024));
        #elif defined(TUNNEL_ENABLED)
        printf(" spares=%d\n", tunnelSpareCount());
        #else
        printf(" wg_ok=%lu wg_fail=%lu wg_nomem=%lu\n",
          (unsigned long)wg_tx_ok, (unsigned long)wg_tx_fail, (unsigned long)wg_tx_nomem);
        #endif
        restartHeapWindow();
        tick_max = 0;
      }
      #endif
    }

    // Handle this individual client
    int client_fd = clients[client_index];
    // Work in their dimension (the Overworld for clients without a player)
    PlayerData *context_player;
    if (!getPlayerData(client_fd, &context_player)) enterPlayerDimension(context_player);
    else setDimension(DIM_overworld);

    // Queued chunk loading (see sendNextChunk): send a chunk whenever this
    // client has no input waiting, and at least every 250 ms regardless,
    // so terrain keeps arriving while digs and movement stay responsive.
    static int64_t last_chunk_time = 0;
    PlayerData *queue_player = NULL;
    if (client_fd != -1 && getClientState(client_fd) == STATE_PLAY) {
      if (getPlayerData(client_fd, &queue_player)) queue_player = NULL;
    }
    // While the VM link is backed up, no new chunk is started (see mux.c)
    if (muxCongested()) queue_player = NULL;
    // Low on memory (recover.c): a chunk a second at most
    uint8_t shed = recoverShedding();
    if (queue_player && get_program_time() - last_chunk_time > (shed ? 1000000 : 250000)) {
      if (sendNextChunk(queue_player)) last_chunk_time = get_program_time();
    }

    // Check if at least 2 bytes are available for reading
    #ifdef _WIN32
    recv_count = peek_recv(client_fd, recv_buffer, 2);
    if (recv_count == 0) {
      disconnectClient(&clients[client_index], 1);
      continue;
    }
    if (recv_count == SOCKET_ERROR) {
      int err = WSAGetLastError();
      if (err == WSAEWOULDBLOCK) {
        continue; // no data yet, keep client alive
      } else {
        disconnectClient(&clients[client_index], 1);
        continue;
      }
    }
    #else
    recv_count = peek_recv(client_fd, recv_buffer, 2);
    if (recv_count < 2) {
      if (recv_count == 0 || (recv_count < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
        disconnectClient(&clients[client_index], 1);
      } else if (queue_player && !shed && sendNextChunk(queue_player)) {
        last_chunk_time = get_program_time();
      }
      continue;
    }
    #endif
    // Handle 0xBEEF and 0xFEED packets for dumping/uploading world data
    #ifdef DEV_ENABLE_BEEF_DUMPS
    // Received BEEF packet, dump world data and disconnect
    if (recv_buffer[0] == 0xBE && recv_buffer[1] == 0xEF && getClientState(client_fd) == STATE_NONE) {
      // Send block changes and player data back to back
      // The client is expected to know (or calculate) the size of these buffers
      // (all MAX_BLOCK_CHANGES entries, as in the save file)
      for (int p = 0; p < BLOCK_PAGE_COUNT; p ++) {
        for (int j = 0; j < blockPageCapacity(p); j ++) {
          int i = (p << BLOCK_PAGE_SHIFT) + j;
          BlockChange gap = { 0, 0, 0, B_NONE };
          send_all(client_fd, i < block_changes_count ? &BC(i) : &gap, sizeof(BlockChange));
        }
      }
      send_all(client_fd, player_data, sizeof(player_data));
      // Flush the socket and receive everything left on the wire
      shutdown(client_fd, SHUT_WR);
      recv_all(client_fd, recv_buffer, sizeof(recv_buffer), false);
      // Kick the client
      disconnectClient(&clients[client_index], 6);
      continue;
    }
    // Received FEED packet, load world data from socket and disconnect
    if (recv_buffer[0] == 0xFE && recv_buffer[1] == 0xED && getClientState(client_fd) == STATE_NONE) {
      // Consume 0xFEED bytes (previous read was just a peek)
      recv_all(client_fd, recv_buffer, 2, false);
      // Write full buffers straight into memory (open chests point
      // into the block changes being replaced)
      for (int i = 0; i < MAX_PLAYERS; i ++) {
        if (!(player_data[i].flags & 0x80)) continue;
        memset(player_data[i].craft_items, 0, sizeof(player_data[i].craft_items));
        player_data[i].flags &= ~0x80;
      }
      clearBlockChanges();
      for (int i = 0; i < MAX_BLOCK_CHANGES; i ++) {
        BlockChange entry;
        recv_all(client_fd, &entry, sizeof(entry), false);
        if (entry.block == B_NONE) continue;
        BlockChange *slot = blockChangeSlot(i);
        if (slot) *slot = entry;
      }
      recv_all(client_fd, player_data, sizeof(player_data), false);
      finishLoadingBlockChanges();
      // Update data on disk
      writeBlockChangesToDisk(0, block_changes_count);
      writePlayerDataToDisk();
      // Kick the client
      disconnectClient(&clients[client_index], 7);
      continue;
    }
    #endif

    // Small packets are handled only once all of their bytes are here.
    // Reading one that's still arriving would wait inside recv_all for the
    // rest, stalling everyone (a client trickling bytes held the server up
    // to 15 s per read). Bigger packets still stream in with recv_all's
    // bounded wait. A packet that stays incomplete for NETWORK_TIMEOUT_TIME
    // drops its client, as recv_all would have. (Link players: mux.c
    // already holds packets back until they're whole.)
    if (!(recv_buffer[0] == 0xFE && getClientState(client_fd) == STATE_NONE)) { // legacy ping
      int incomplete = packetIncomplete(client_fd);
      if (incomplete) {
        uint16_t now_ms = (uint16_t)(get_program_time() / 1000) | 1;
        if (partial_since[client_index] == 0) partial_since[client_index] = now_ms;
        else if ((uint16_t)(now_ms - partial_since[client_index]) > NETWORK_TIMEOUT_TIME / 1000) {
          partial_since[client_index] = 0;
          disconnectClient(&clients[client_index], -1);
          continue;
        }
        if (queue_player && sendNextChunk(queue_player)) last_chunk_time = get_program_time();
        continue;
      }
      partial_since[client_index] = 0;
    }

    // Read packet length
    int length = readVarInt(client_fd);
    // A packet is at least its ID, and at most 2 MiB (vanilla's limit). A
    // bad length would otherwise wait on, or skip, the whole connection.
    if (length == VARNUM_ERROR || length < 1 || length > 2097151) {
      disconnectClient(&clients[client_index], 2);
      continue;
    }
    // On compressed connections, skip the "uncompressed length" field,
    // which is always 0 here (see Set Compression above)
    if (isFramed(client_fd)) {
      int data_length = readVarInt(client_fd);
      if (data_length != 0) {
        disconnectClient(&clients[client_index], 8);
        continue;
      }
      length -= 1;
    }
    // Read packet ID
    int packet_id = readVarInt(client_fd);
    if (packet_id == VARNUM_ERROR || length < sizeVarInt(packet_id)) {
      disconnectClient(&clients[client_index], 3);
      continue;
    }
    // Get client connection state
    int state = getClientState(client_fd);
    // Disconnect on legacy server list ping
    if (state == STATE_NONE && length == 254 && packet_id == 122) {
      disconnectClient(&clients[client_index], 5);
      continue;
    }
    // Handle packet data, reading no further than its end (see recv_limit).
    // A login may have just given the client a player (and its dimension).
    if (!getPlayerData(client_fd, &context_player)) enterPlayerDimension(context_player);
    recv_overread = false;
    recv_limit = total_bytes_received + (length - sizeVarInt(packet_id));
    #ifdef ESP_PLATFORM
    int64_t pk_start = get_program_time();
    #endif
    handlePacket(client_fd, length - sizeVarInt(packet_id), packet_id, state);
    #ifdef ESP_PLATFORM
    { int64_t pk_ms = (get_program_time() - pk_start) / 1000;
      if (pk_ms >= 100) printf("[SLOW] packet 0x%02x state %d took %lld ms\n", packet_id, state, (long long)pk_ms); }
    #endif
    recv_limit = UINT64_MAX;
    #ifdef DEV_LOG_LENGTH_DISCREPANCY
    if (recv_overread) printf("WARNING: Packet 0x%02X parsed incorrectly! (read past its end)\n\n", packet_id);
    #endif
    if (recv_count == 0 || (recv_count == -1 && errno != EAGAIN && errno != EWOULDBLOCK)) {
      disconnectClient(&clients[client_index], 4);
      continue;
    }

  }

  close(server_fd);
 
  #ifdef _WIN32 //cleanup windows socket
    WSACleanup();
  #endif

  printf("Server closed.\n");

}

#ifdef ESP_PLATFORM

void bareiron_main (void *pvParameters) {
  main();
  vTaskDelete(NULL);
}

// WireGuard is the fallback for when TUNNEL_HOST isn't set. The relay
// tunnel (tunnel.c) replaces it, and needs neither WireGuard nor SNTP.
#if defined(WG_ENDPOINT) && !defined(TUNNEL_ENABLED)
#include "esp_wireguard.h"
#include "esp_netif_sntp.h"

// Opens an outbound WireGuard tunnel to a public relay, which forwards
// players to us. WireGuard handshakes carry timestamps that must increase
// across reboots, so the clock is synced over SNTP first.
static wireguard_config_t wg_config = ESP_WIREGUARD_CONFIG_DEFAULT();
static wireguard_ctx_t wg_ctx = { 0 };

static void wireguard_start () {
  esp_sntp_config_t sntp_config = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(3,
    ESP_SNTP_SERVER_LIST("time.cloudflare.com", "time.google.com", "pool.ntp.org"));
  esp_netif_sntp_init(&sntp_config);
  // Wait up to a minute. If it still hasn't synced, start anyway: SNTP keeps
  // retrying in the background, and handshakes succeed once the clock is set.
  int synced = false;
  for (int attempt = 0; attempt < 4 && !synced; attempt ++) {
    synced = esp_netif_sntp_sync_wait(pdMS_TO_TICKS(15000)) == ESP_OK;
    if (!synced) printf("WireGuard: waiting for time sync (%d/4)...\n", attempt + 1);
  }
  if (!synced) printf("WireGuard: no time sync yet, tunnel will connect once it syncs\n");

  wg_config.private_key = WG_PRIVATE_KEY;
  wg_config.public_key = WG_PEER_PUBLIC_KEY;
  wg_config.allowed_ip = WG_ADDRESS;
  wg_config.allowed_ip_mask = WG_NETMASK;
  wg_config.endpoint = WG_ENDPOINT;
  wg_config.port = WG_PORT;
  wg_config.persistent_keepalive = 25;

  esp_err_t err = esp_wireguard_init(&wg_config, &wg_ctx);
  if (err == ESP_OK) err = esp_wireguard_connect(&wg_ctx);
  if (err != ESP_OK) printf("WireGuard: failed to start (%s)\n", esp_err_to_name(err));
  else printf("WireGuard: tunnel to %s started, local address %s\n", WG_ENDPOINT, WG_ADDRESS);
}
#endif

static void wifi_event_handler (void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data) {
  if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
    esp_wifi_connect();
  } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
    // Reconnects with backoff (recover.c), not in a tight loop; the game
    // keeps running and the VM link resumes once WiFi is back
    wifi_event_sta_disconnected_t *info = event_data;
    recoverWifiLost(info ? info->reason : 0);
  } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
    recoverWifiUp();
    printf("Got IP, starting server...\n\n");
    #if defined(WG_ENDPOINT) && !defined(TUNNEL_ENABLED)
      static int wg_started = false;
      if (!wg_started) { wg_started = true; wireguard_start(); }
    #endif
    // Run the game on core 1; WiFi, lwIP and WireGuard encryption use core 0.
    // The 6 KB stack leaves headroom for deep packet handlers and the
    // tunnel's HMAC; [STATS] stack= shows how much was never touched.
    // GOT_IP fires again after every WiFi reconnect. Starting a second game
    // task would fail to bind the port and exit(), rebooting the board, so
    // the game is started once; its sockets recover on their own.
    static int game_started = false;
    if (!game_started) {
      game_started = true;
      xTaskCreatePinnedToCore(bareiron_main, "bareiron", 6144, NULL, 5, NULL, 1);
    }
  }
}

void wifi_init () {
  nvs_flash_init();
  esp_netif_init();
  esp_event_loop_create_default();
  esp_netif_create_default_wifi_sta();

  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  esp_wifi_init(&cfg);

  esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL);
  esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL);

  wifi_config_t wifi_config = {
    .sta = {
      .ssid = WIFI_SSID,
      .password = WIFI_PASS,
      .threshold.authmode = WIFI_AUTH_WPA2_PSK,
      // Scan every channel and join the strongest access point. The default
      // (fast scan) joins the first one found: on a network with several
      // access points under one name, some boots landed on a far one at
      // -70 dBm instead of -45 dBm, and chunk streaming stalled.
      .scan_method = WIFI_ALL_CHANNEL_SCAN,
      .sort_method = WIFI_CONNECT_AP_BY_SIGNAL
    }
  };

  esp_wifi_set_mode(WIFI_MODE_STA);
  esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
  esp_wifi_set_ps(WIFI_PS_NONE);
  esp_wifi_start();
}

// Why the board last restarted, for [BOOT], [STATS] and /stats: tells a
// crash (panic, watchdog, brownout) from a flash or a power-on
const char *resetReasonName (void) {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "poweron";
    case ESP_RST_EXT: return "external";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "PANIC";
    case ESP_RST_INT_WDT: return "INT_WDT";
    case ESP_RST_TASK_WDT: return "TASK_WDT";
    case ESP_RST_WDT: return "WDT";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_BROWNOUT: return "BROWNOUT";
    case ESP_RST_SDIO: return "sdio";
    default: return "unknown";
  }
}

void app_main () {
  printf("[BOOT] reset reason: %s\n", resetReasonName());
  esp_timer_early_init();
  // Crash-loop count, watchdog, WiFi reconnect timer (recover.c)
  recoverBoot();
  wifi_init();
}

#endif
