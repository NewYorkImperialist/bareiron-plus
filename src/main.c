#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <errno.h>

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
#include "tools.h"
#include "varnum.h"
#include "packets.h"
#include "worldgen.h"
#include "registries.h"
#include "procedures.h"
#include "serialize.h"
#include "tunnel.h"
#include "dimension.h"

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
          shutdown(client_fd, SHUT_RDWR);
          recv_count = 0;
          return;
        }
        #endif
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

        // Send full client spawn sequence
        spawnPlayer(player);

        // Register all existing players and spawn their entities
        for (int i = 0; i < MAX_PLAYERS; i ++) {
          if (player_data[i].client_fd == -1) continue;
          // Note that this will also filter out the joining player
          if (player_data[i].flags & 0x20) continue;
          sc_playerInfoUpdateAddPlayer(client_fd, player_data[i]);
          sc_spawnEntityPlayer(client_fd, player_data[i]);
        }

        // Send information about all other entities (mobs):
        // Use a random number for the first half of the UUID
        uint8_t uuid[16] = { 0 };
        uint32_t r = fast_rand();
        memcpy(uuid, &r, 4);
        // Send allocated living mobs, use ID for second half of UUID
        for (int i = 0; i < MAX_MOBS; i ++) {
          if (mob_data[i].type == 0) continue;
          if ((mob_data[i].data & 31) == 0) continue;
          memcpy(uuid + 4, &i, 4);
          // For more info on the arguments here, see the spawnMob function
          sc_spawnEntity(
            client_fd, -2 - i, uuid,
            mob_data[i].type, (double)mob_data[i].x + 0.5, mob_data[i].y, (double)mob_data[i].z + 0.5,
            0, 0
          );
          broadcastMobMetadata(client_fd, -2 - i);
        }

      }
      break;

    case 0x07:
      if (state == STATE_CONFIGURATION) {
        printf("Received Client's Known Packs\n");
        printf("  Finishing configuration\n\n");
        sc_finishConfiguration(client_fd);
      }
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

        uint8_t block_feet = getBlockAt(player->x, player->y, player->z);
        uint8_t swimming = block_feet >= B_water && block_feet < B_water + 8;

        // Handle fall damage
        if (on_ground) {
          int16_t damage = player->grounded_y - player->y - 3;
          if (damage > 0 && (GAMEMODE == 0 || GAMEMODE == 2) && !swimming) {
            hurtEntity(client_fd, -1, D_fall, damage);
          }
          player->grounded_y = player->y;
        } else if (swimming) {
          player->grounded_y = player->y;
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

        if (should_broadcast) {
          // If the packet had no rotation data, calculate it from player data
          if (packet_id == 0x1D) {
            yaw = player->yaw * 180 / 127;
            pitch = player->pitch * 90 / 127;
          }
          // Send current position data to all connected players
          for (int i = 0; i < MAX_PLAYERS; i ++) {
            if (player_data[i].client_fd == -1) continue;
            if (player_data[i].flags & 0x20) continue;
            if (player_data[i].client_fd == client_fd) continue;
            if (packet_id == 0x1F) {
              sc_updateEntityRotation(player_data[i].client_fd, client_fd, player->yaw, player->pitch);
            } else {
              sc_teleportEntity(player_data[i].client_fd, client_fd, x, y, z, yaw, pitch);
            }
            sc_setHeadRotation(player_data[i].client_fd, client_fd, player->yaw);
          }
        }

        // Don't continue if all we got was rotation data
        if (packet_id == 0x1F) break;

        // Players send movement packets roughly 20 times per second when
        // moving, and much less frequently when standing still. We can
        // use this correlation between actions and packet count to cheaply
        // simulate hunger with a timer-based system, where the timer ticks
        // down with each position packet. The timer value itself then
        // naturally works as a substitute for saturation.
        if (player->saturation == 0) {
          if (player->hunger > 0) player->hunger--;
          player->saturation = 200;
          sc_setHealth(client_fd, player->health, player->hunger, player->saturation);
        } else if (player->flags & 0x08) {
          player->saturation -= 1;
        }

        // Cast the values to short to get integer position
        short cx = x, cy = y, cz = z;
        if (x < 0) cx -= 1;
        if (z < 0) cz -= 1;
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
          sc_synchronizePlayerPosition(client_fd, cx, 0, cz, player->yaw * 180 / 127, player->pitch * 90 / 127);
        } else if (cy > 255) {
          cy = 255;
          sc_synchronizePlayerPosition(client_fd, cx, 255, cz, player->yaw * 180 / 127, player->pitch * 90 / 127);
        }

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

        uint32_t r = fast_rand();
        // One in every 4 new chunks spawns a mob (Overworld mobs only, so
        // none in the Nether or the End for now)
        if ((r & 3) == 0 && current_dimension == DIM_overworld) {
          // The mob is placed in the middle of the new chunk row,
          // at a random position within the chunk
          short mob_x = (_x + dx * VIEW_DISTANCE) * 16 + ((r >> 4) & 15);
          short mob_z = (_z + dz * VIEW_DISTANCE) * 16 + ((r >> 8) & 15);
          // Start at the Y coordinate of the spawning player and move upward
          // until a valid space is found
          uint8_t mob_y = cy - 8;
          uint8_t b_low = getBlockAt(mob_x, mob_y - 1, mob_z);
          uint8_t b_mid = getBlockAt(mob_x, mob_y, mob_z);
          uint8_t b_top = getBlockAt(mob_x, mob_y + 1, mob_z);
          while (mob_y < 255) {
            if ( // Solid block below, non-solid(spawnable) at feet and above
              !isPassableBlock(b_low) &&
              isPassableSpawnBlock(b_mid) &&
              isPassableSpawnBlock(b_top)
            ) break;
            b_low = b_mid;
            b_mid = b_top;
            b_top = getBlockAt(mob_x, mob_y + 2, mob_z);
            mob_y ++;
          }
          if (mob_y != 255) {
            // Spawn passive mobs above ground during the day,
            // or hostiles underground and during the night
            if ((world_time < 13000 || world_time > 23460) && mob_y > 48) {
              uint32_t mob_choice = (r >> 12) & 3;
              if (mob_choice == 0) spawnMob(25, mob_x, mob_y, mob_z, 4); // Chicken
              else if (mob_choice == 1) spawnMob(28, mob_x, mob_y, mob_z, 10); // Cow
              else if (mob_choice == 2) spawnMob(95, mob_x, mob_y, mob_z, 10); // Pig
              else if (mob_choice == 3) spawnMob(106, mob_x, mob_y, mob_z, 8); // Sheep
            } else {
              spawnMob(145, mob_x, mob_y, mob_z, 20); // Zombie
            }
          }
        }



      }
      break;

    case 0x29:
      if (state == STATE_PLAY) cs_playerCommand(client_fd);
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

int main () {
  #ifdef _WIN32 //initialize windows socket
    WSADATA wsa;
      if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        fprintf(stderr, "WSAStartup failed\n");
        exit(EXIT_FAILURE);
      }
  #endif

  // Hash the seeds to ensure they're random enough
  world_seed = splitmix64(world_seed);
  printf("World seed (hashed): ");
  for (int i = 3; i >= 0; i --) printf("%X", (unsigned int)((world_seed >> (8 * i)) & 255));

  rng_seed = splitmix64(rng_seed);
  printf("\nRNG seed (hashed): ");
  for (int i = 3; i >= 0; i --) printf("%X", (unsigned int)((rng_seed >> (8 * i)) & 255));
  printf("\n\n");

  // Initialize block changes entries as unallocated
  for (int i = 0; i < MAX_BLOCK_CHANGES; i ++) {
    block_changes[i].block = 0xFF;
  }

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

    // Attempt to accept a new connection
    for (int i = 0; i < MAX_PLAYERS; i ++) {
      if (clients[i] != -1) continue;
      clients[i] = accept(server_fd, (struct sockaddr *)&client_addr, &addr_len);
      // If the accept was successful, make the client non-blocking too
      if (clients[i] != -1) {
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

    #ifdef TUNNEL_ENABLED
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
        printf("[STATS] players=%d heap=%u minheap=%u low5s=%u largest=%u tick_max_ms=%lld blocks=%d/%d rssi=%d stack=%u",
          client_count, (unsigned)esp_get_free_heap_size(), (unsigned)heap_min_all, (unsigned)heap_low,
          (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
          tick_max / 1000, block_changes_count, MAX_BLOCK_CHANGES, rssi,
          (unsigned)uxTaskGetStackHighWaterMark(NULL));
        #ifdef TUNNEL_ENABLED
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

    // Queued chunk loading (see sendNextChunk): send a chunk whenever this
    // client has no input waiting, and at least every 250 ms regardless,
    // so terrain keeps arriving while digs and movement stay responsive.
    static int64_t last_chunk_time = 0;
    PlayerData *queue_player = NULL;
    if (client_fd != -1 && getClientState(client_fd) == STATE_PLAY) {
      if (getPlayerData(client_fd, &queue_player)) queue_player = NULL;
    }
    if (queue_player && get_program_time() - last_chunk_time > 250000) {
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
      } else if (queue_player && sendNextChunk(queue_player)) {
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
      send_all(client_fd, block_changes, sizeof(block_changes));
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
      // Write full buffers straight into memory
      recv_all(client_fd, block_changes, sizeof(block_changes), false);
      recv_all(client_fd, player_data, sizeof(player_data), false);
      // Recover block_changes_count
      for (int i = 0; i < MAX_BLOCK_CHANGES; i ++) {
        if (block_changes[i].block == 0xFF) continue;
        if (block_changes[i].block == B_chest) i += 14;
        if (i >= block_changes_count) block_changes_count = i + 1;
      }
      // Update data on disk
      writeBlockChangesToDisk(0, block_changes_count);
      writePlayerDataToDisk();
      // Kick the client
      disconnectClient(&clients[client_index], 7);
      continue;
    }
    #endif

    // Read packet length
    int length = readVarInt(client_fd);
    if (length == VARNUM_ERROR) {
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
    if (packet_id == VARNUM_ERROR) {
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
    // Handle packet data
    handlePacket(client_fd, length - sizeVarInt(packet_id), packet_id, state);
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
    esp_wifi_connect();
  } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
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
      .threshold.authmode = WIFI_AUTH_WPA2_PSK
    }
  };

  esp_wifi_set_mode(WIFI_MODE_STA);
  esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
  esp_wifi_set_ps(WIFI_PS_NONE);
  esp_wifi_start();
}

void app_main () {
  esp_timer_early_init();
  wifi_init();
}

#endif
