// The VM terrain proxy (relay/terrain_proxy) builds the world generator
// from these sources; of this file it only needs task_yield's recoverFeed,
// and none of the threads, dlsym or exec below (no extra libraries there)
#ifdef BAREIRON_TP_SHIM_H
void recoverFeed (void) {}
#else

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>

#ifdef ESP_PLATFORM
  #include "sdkconfig.h"
  #include "freertos/FreeRTOS.h"
  #include "freertos/task.h"
  #include "esp_attr.h"
  #include "esp_heap_caps.h"
  #include "esp_rom_sys.h"
  #include "esp_system.h"
  #include "esp_task_wdt.h"
  #include "esp_timer.h"
  #include "esp_wifi.h"
#else
  #include <dlfcn.h>
  #include <pthread.h>
  #include <time.h>
  #include <unistd.h>
  #ifdef __APPLE__
    #include <mach-o/dyld.h>
  #endif
#endif

#include "globals.h"
#include "tools.h"
#include "varnum.h"
#include "procedures.h"
#include "serialize.h"
#include "recover.h"

/*
 * Automatic recovery, see include/recover.h for the overview. Times in ms
 * unless named otherwise.
 *
 * Task watchdog: the game task is subscribed and feeds it from task_yield,
 * at most once a second. task_yield also runs inside every bounded wait
 * (a stalled send, a full VM link ring, a chunk being built), so those
 * count as progress; their own timeouts end them. What trips it is the game
 * task stuck for RECOVER_WDT_MS without reaching any of those: an endless
 * loop, a deadlock, a call that blocks forever. The watchdog then panics:
 * the backtrace goes to the serial log (crash-decode.py on the Mac) and the
 * board reboots with reset reason TASK_WDT. While the world loads (boot,
 * migration, a first LittleFS format) the timeout is RECOVER_WDT_BOOT_MS,
 * since those run long without yielding.
 */
#define RECOVER_WDT_MS 10000
#define RECOVER_WDT_BOOT_MS 60000

// Low heap: refuse joins and skip optional work below these, until free
// heap is back above the "ok" levels (the gap keeps it from flapping)
#define HEAP_LOW_FREE 40960
#define HEAP_LOW_LARGEST 16384
#define HEAP_OK_FREE 49152
#define HEAP_OK_LARGEST 20480
// Critical: below these for HEAP_CRIT_TIME, save and restart. A save needs
// ~2 KB here (the save files' stdio buffers are small or off, plus
// LittleFS's 512-byte file cache), so this leaves room to save while
// lwIP and WiFi still have some to work with.
#define HEAP_CRIT_FREE 12288
#define HEAP_CRIT_LARGEST 4096
#define HEAP_CRIT_TIME 5000

// WiFi reconnects: first retry after WIFI_BACKOFF_MIN, doubling to
// WIFI_BACKOFF_MAX. The cap is short so a blip ends well inside the VM
// link's resume window (60 s, mux.c). Without any event after a try, try
// again after WIFI_GUARD (a connect that failed without saying so).
#define WIFI_BACKOFF_MIN 500
#define WIFI_BACKOFF_MAX 8000
#define WIFI_GUARD 20000
// Still down after this: restart the WiFi driver (once per outage)
#define WIFI_DRIVER_RESTART 120000
// Still down after this: save and restart the board, the last resort. It
// doubles with each restart that didn't bring WiFi back (up to an hour),
// so a router that is off for the night costs a few restarts, not 100.
#define WIFI_REBOOT_S 300
#define WIFI_REBOOT_MAX_S 3600

// Crash loop: this many crash restarts (panic, watchdog, or a restart for
// critical heap) within this much uptime start safe mode. The Mac's
// auto-rollback.sh acts after 2 crashes within an hour of a flash, so it
// gets the first chance; safe mode is for when it can't (players online,
// format change, no Mac) or the flash is old.
#define RECOVER_CRASH_LIMIT 3
#define RECOVER_CRASH_WINDOW_S 600
// Up this long without a crash: the count starts over
#define RECOVER_STABLE_S 600
// Safe mode lasts this long, doubling each time (up to 4 h), then a normal
// start is tried; one more crash within the window goes back to safe mode
#define RECOVER_SAFE_S 1800
#define RECOVER_SAFE_MAX_S 14400

// VM link down this long: say so (and every RECOVER_LINK_REPEAT after)
#define RECOVER_LINK_LOG 60000
#define RECOVER_LINK_REPEAT 600000

/*
 * Kept across restarts: RTC slow memory on the board (survives a panic,
 * watchdog or software reset, not a power cycle or the reset button, which
 * is how a flash or a rollback starts over); the environment on PC, where
 * a restart re-runs the binary in the same process.
 */
typedef struct {
  uint32_t magic;
  uint32_t uptime_s;      // of the current run, updated every second
  uint32_t window_s;      // uptime summed over the runs since the first counted crash
  uint8_t crashes;        // counted crash restarts in that window
  uint8_t reason;         // RECOVER_*, set just before a restart we made
  uint8_t wifi_restarts;  // restarts for one WiFi outage
  uint8_t safe_count;     // safe mode entries since things were last stable
  uint32_t check;
} RecoverState;
#define RECOVER_MAGIC 0x52435652

#ifdef ESP_PLATFORM
  RTC_NOINIT_ATTR static RecoverState rtc;
  static portMUX_TYPE rtc_lock = portMUX_INITIALIZER_UNLOCKED;
  #define RTC_LOCK() taskENTER_CRITICAL(&rtc_lock)
  #define RTC_UNLOCK() taskEXIT_CRITICAL(&rtc_lock)
  static uint32_t nowMs (void) { return (uint32_t)(esp_timer_get_time() / 1000); }
#else
  static RecoverState rtc;
  #define RTC_LOCK()
  #define RTC_UNLOCK()
  static uint32_t nowMs (void) { return (uint32_t)(get_program_time() / 1000); }
#endif

static uint32_t rtcCheck (void) {
  const uint8_t *p = (const uint8_t *)&rtc;
  uint32_t hash = 2166136261u;
  for (size_t i = 0; i < offsetof(RecoverState, check); i ++) hash = (hash ^ p[i]) * 16777619u;
  return hash;
}
// (callers hold RTC_LOCK on the board)
static void rtcSeal (void) { rtc.check = rtcCheck(); }

static uint8_t safe_mode = 0;
static uint32_t safe_length_s = 0;
static uint8_t heap_low = 0;
static volatile uint8_t game_started = 0;
static uint32_t boot_ms = 0;

// WiFi state, written by the WiFi event handler and the supervisor timer
// (core 0) and read by the game loop: 32-bit fields, so reads never tear
static volatile uint8_t wifi_up = 0, wifi_ever_up = 0;
static volatile uint32_t wifi_down_since = 0; // ms, valid while !wifi_up
static volatile uint32_t wifi_next_try = 0;   // ms, 0 = none planned
static volatile uint32_t wifi_attempts = 0;
static uint32_t wifi_backoff = WIFI_BACKOFF_MIN;

static uint32_t wifiRebootAfterS (void) {
  uint32_t s = WIFI_REBOOT_S;
  #ifndef ESP_PLATFORM
  if (getenv("BAREIRON_WIFI_REBOOT_S")) s = atoi(getenv("BAREIRON_WIFI_REBOOT_S"));
  #endif
  for (int i = 0; i < rtc.wifi_restarts && s < WIFI_REBOOT_MAX_S; i ++) s *= 2;
  return s < WIFI_REBOOT_MAX_S ? s : WIFI_REBOOT_MAX_S;
}

// ------------------------------------------------------------ platform

#ifdef ESP_PLATFORM

static uint8_t wdt_subscribed = 0;

static void wdtConfigure (uint32_t ms) {
  esp_task_wdt_config_t config = {
    .timeout_ms = ms,
    // The idle tasks watched as in sdkconfig
    .idle_core_mask = 0
    #ifdef CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0
      | 1
    #endif
    #ifdef CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1
      | 2
    #endif
    ,
    .trigger_panic = true
  };
  if (esp_task_wdt_reconfigure(&config) != ESP_OK) esp_task_wdt_init(&config);
}

// Called by the task watchdog's interrupt just before it panics, so the
// serial log has a [RECOVER] line for it too
void IRAM_ATTR esp_task_wdt_isr_user_handler (void) {
  esp_rom_printf(DRAM_STR("[RECOVER] watchdog: a watched task made no progress, panicking to reboot\n"));
}

static void heapNow (size_t *free_bytes, size_t *largest) {
  *free_bytes = heap_caps_get_free_size(MALLOC_CAP_DEFAULT);
  *largest = heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT);
}

static void platformRestart (void) {
  fflush(stdout);
  esp_restart();
}

typedef enum { BOOT_FRESH, BOOT_SOFTWARE, BOOT_CRASH, BOOT_OTHER } BootKind;
static BootKind bootKind (void) {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: case ESP_RST_EXT: return BOOT_FRESH;
    case ESP_RST_SW: return BOOT_SOFTWARE;
    case ESP_RST_PANIC: case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return BOOT_CRASH;
    // Brownouts are the power supply: safe mode wouldn't help
    default: return BOOT_OTHER;
  }
}
static const char *bootName (void) { return resetReasonName(); }

// Every second from boot, on the esp_timer task: uptime for the crash
// window, and the WiFi reconnect schedule (which mustn't depend on the game
// loop: it can be busy in a long wait while WiFi is down)
static void supervisorTick (void *arg) {
  (void)arg;
  uint32_t now = nowMs();
  RTC_LOCK();
  rtc.uptime_s = (now - boot_ms) / 1000;
  rtcSeal();
  RTC_UNLOCK();
  if (!wifi_up && wifi_next_try && (int32_t)(now - wifi_next_try) >= 0) {
    wifi_attempts ++;
    // If no event follows (the driver refused, or lost the attempt), the
    // guard tries again; a DISCONNECTED event reschedules with backoff
    wifi_next_try = now + WIFI_GUARD;
    esp_wifi_connect();
  }
  // Before the game task exists nothing is loaded, so nothing to save
  if (!game_started && !wifi_up && now - wifi_down_since > wifiRebootAfterS() * 1000) {
    printf("[RECOVER] wifi: no connection for %u s since boot, restarting\n", (unsigned)((now - wifi_down_since) / 1000));
    RTC_LOCK();
    rtc.reason = RECOVER_WIFI;
    if (rtc.wifi_restarts < 255) rtc.wifi_restarts ++;
    rtcSeal();
    RTC_UNLOCK();
    platformRestart();
  }
}

void recoverWifiLost (int reason) {
  uint32_t now = nowMs();
  // (At boot, before the first connection, wifi_down_since is the boot time)
  if (wifi_up) {
    wifi_down_since = now;
    wifi_attempts = 0;
    wifi_backoff = WIFI_BACKOFF_MIN;
    printf("[RECOVER] wifi: disconnected (reason %d), reconnecting\n", reason);
  }
  wifi_up = 0;
  wifi_next_try = now + wifi_backoff;
  wifi_backoff *= 2;
  if (wifi_backoff > WIFI_BACKOFF_MAX) wifi_backoff = WIFI_BACKOFF_MAX;
}

void recoverWifiUp (void) {
  uint32_t now = nowMs();
  if (wifi_ever_up && !wifi_up) {
    printf("[RECOVER] wifi: back after %u s (%u attempts)\n",
      (unsigned)((now - wifi_down_since) / 1000), (unsigned)wifi_attempts);
  }
  wifi_ever_up = 1;
  wifi_up = 1;
  wifi_next_try = 0;
  wifi_backoff = WIFI_BACKOFF_MIN;
  RTC_LOCK();
  rtc.wifi_restarts = 0;
  rtcSeal();
  RTC_UNLOCK();
}

#else // PC

/*
 * PC stand-ins, for tests. The watchdog is a thread; a "reboot" runs the
 * binary again in the same process (the state above goes along in the
 * environment), so the test harness keeps its process and log. Faults come
 * from a file named recover_fault in the working directory, read and
 * deleted every 250 ms, one "key=value" per line:
 *   stall=S          the game loop hangs for S seconds (no feeding)
 *   heap=FREE,LARGEST  fake free heap readings (bytes); heap=off ends it
 *   wifi=down|up     WiFi lost / back (the test cuts the link itself)
 * and from a file named boot_stall (seconds) that hangs every start while
 * the world loads, until it is deleted. With the heap shim loaded
 * (DYLD_INSERT_LIBRARIES, a malloc limit), free heap is the shim's.
 * Timeouts can be shortened: $BAREIRON_WDT_MS, $BAREIRON_WDT_BOOT_MS,
 * $BAREIRON_SAFE_S, $BAREIRON_WIFI_REBOOT_S.
 */
static volatile int64_t pc_last_feed = 0;
static volatile uint32_t pc_wdt_ms = RECOVER_WDT_BOOT_MS;
static long fake_free = -1, fake_largest = -1;

static uint32_t envMs (const char *name, uint32_t fallback) {
  const char *s = getenv(name);
  return s && atoi(s) > 0 ? (uint32_t)atoi(s) : fallback;
}

static void pcReboot (const char *reset_name) {
  char hex[2 * sizeof(rtc) + 1];
  const uint8_t *p = (const uint8_t *)&rtc;
  for (size_t i = 0; i < sizeof(rtc); i ++) snprintf(hex + 2 * i, 3, "%02x", p[i]);
  setenv("BAREIRON_PC_RTC", hex, 1);
  setenv("BAREIRON_PC_RESET", reset_name, 1);
  unsetenv("BAREIRON_SHIM_WATCHDOG"); // the harness watcher thread starts again
  fflush(stdout);
  fflush(stderr);
  // Sockets and files go, as on a real reboot (the new run binds the port again)
  for (int fd = 3; fd < 1024; fd ++) close(fd);
  char path[1024];
  #ifdef __APPLE__
  uint32_t size = sizeof(path);
  if (_NSGetExecutablePath(path, &size) != 0) _exit(70);
  #else
  ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 1);
  if (n <= 0) _exit(70);
  path[n] = 0;
  #endif
  char *argv[] = { path, NULL };
  execv(path, argv);
  _exit(70);
}

static void *pcWatchdog (void *arg) {
  (void)arg;
  int64_t prev = get_program_time();
  for (;;) {
    usleep(200000);
    int64_t t = get_program_time();
    // Suspended (SIGSTOP, a debugger, a sleeping laptop): not a stall
    if (t - prev > 2000000) pc_last_feed = t;
    prev = t;
    int64_t idle = t - pc_last_feed;
    if (idle > (int64_t)pc_wdt_ms * 1000) {
      printf("[RECOVER] watchdog: game loop made no progress for %lld ms, panicking to reboot\n", (long long)(idle / 1000));
      if (getenv("BAREIRON_WDT_ABORT")) abort();
      pcReboot("TASK_WDT");
    }
  }
  return NULL;
}

static void heapNow (size_t *free_bytes, size_t *largest) {
  static size_t (*shim_free)(void) = NULL;
  static int looked = 0;
  if (!looked) { looked = 1; shim_free = (size_t (*)(void))dlsym(RTLD_DEFAULT, "heapshim_free"); }
  *free_bytes = *largest = (size_t)-1;
  if (shim_free) *free_bytes = *largest = shim_free();
  if (fake_free >= 0) { *free_bytes = (size_t)fake_free; *largest = (size_t)fake_largest; }
}

static void platformRestart (void) {
  pcReboot("software");
}

typedef enum { BOOT_FRESH, BOOT_SOFTWARE, BOOT_CRASH, BOOT_OTHER } BootKind;
static const char *bootName (void) {
  const char *s = getenv("BAREIRON_PC_RESET");
  return s ? s : "poweron";
}
static BootKind bootKind (void) {
  const char *s = bootName();
  if (!strcmp(s, "software")) return BOOT_SOFTWARE;
  if (!strcmp(s, "TASK_WDT") || !strcmp(s, "PANIC")) return BOOT_CRASH;
  return BOOT_FRESH;
}

static void pcWifi (int up) {
  uint32_t now = nowMs();
  if (up && !wifi_up) {
    printf("[RECOVER] wifi: back after %u s (%u attempts)\n", (unsigned)((now - wifi_down_since) / 1000), (unsigned)wifi_attempts);
    rtc.wifi_restarts = 0;
  } else if (!up && wifi_up) {
    wifi_down_since = now;
    wifi_attempts = 0;
    printf("[RECOVER] wifi: disconnected (reason 0), reconnecting\n");
  }
  wifi_up = up;
}

static void pcFaults (void) {
  FILE *file = fopen("recover_fault", "r");
  if (!file) return;
  char line[64];
  int stall = 0;
  while (fgets(line, sizeof(line), file)) {
    long a, b;
    if (sscanf(line, "stall=%d", &stall) == 1) continue;
    if (sscanf(line, "heap=%ld,%ld", &a, &b) == 2) { fake_free = a; fake_largest = b; continue; }
    if (!strncmp(line, "heap=off", 8)) { fake_free = fake_largest = -1; continue; }
    if (!strncmp(line, "wifi=down", 9)) pcWifi(0);
    if (!strncmp(line, "wifi=up", 7)) pcWifi(1);
  }
  fclose(file);
  remove("recover_fault");
  if (stall > 0) {
    printf("[RECOVER] test: stalling the game loop for %d s\n", stall);
    int64_t until = get_program_time() + (int64_t)stall * 1000000;
    while (get_program_time() < until) { }
  }
}

#endif

// ------------------------------------------------------------ boot

void recoverBoot (void) {
  #ifdef ESP_PLATFORM
  boot_ms = nowMs();
  int valid = rtc.magic == RECOVER_MAGIC && rtc.check == rtcCheck();
  #else
  boot_ms = nowMs();
  int valid = 0;
  const char *hex = getenv("BAREIRON_PC_RTC");
  if (hex && strlen(hex) == 2 * sizeof(rtc)) {
    uint8_t *p = (uint8_t *)&rtc;
    for (size_t i = 0; i < sizeof(rtc); i ++) { unsigned v; sscanf(hex + 2 * i, "%2x", &v); p[i] = v; }
    valid = rtc.magic == RECOVER_MAGIC && rtc.check == rtcCheck();
  }
  unsetenv("BAREIRON_PC_RTC");
  if (strcmp(bootName(), "poweron")) printf("[BOOT] reset reason: %s\n", bootName());
  #endif
  BootKind kind = bootKind();
  if (!valid || kind == BOOT_FRESH) {
    // Power-on, reset button or a flash (or nothing kept): start over
    memset(&rtc, 0, sizeof(rtc));
    rtc.magic = RECOVER_MAGIC;
  } else {
    uint8_t reason = rtc.reason;
    rtc.reason = RECOVER_NONE;
    if (rtc.crashes) rtc.window_s += rtc.uptime_s;
    if (rtc.window_s > RECOVER_CRASH_WINDOW_S) { rtc.crashes = 0; rtc.window_s = 0; }
    if (reason == RECOVER_SAFE_RETRY) {
      // Back from safe mode: one more crash within the window returns there
      rtc.crashes = RECOVER_CRASH_LIMIT - 1;
      rtc.window_s = 0;
      printf("[RECOVER] boot: normal start after safe mode; one more crash within %d min returns to safe mode\n", RECOVER_CRASH_WINDOW_S / 60);
    } else if (kind == BOOT_CRASH || (kind == BOOT_SOFTWARE && reason == RECOVER_HEAP)) {
      if (rtc.crashes == 0) rtc.window_s = 0;
      if (rtc.crashes < 255) rtc.crashes ++;
      printf("[RECOVER] boot: restart %u of %d within %d min before safe mode (%s)\n", (unsigned)rtc.crashes,
        RECOVER_CRASH_LIMIT, RECOVER_CRASH_WINDOW_S / 60, kind == BOOT_CRASH ? bootName() : "low heap");
    } else if (reason == RECOVER_WIFI) {
      printf("[RECOVER] boot: restarted for a WiFi outage (%u in a row)\n", (unsigned)rtc.wifi_restarts);
    }
    if (rtc.crashes >= RECOVER_CRASH_LIMIT) {
      safe_mode = 1;
      safe_length_s = RECOVER_SAFE_S;
      #ifndef ESP_PLATFORM
      if (getenv("BAREIRON_SAFE_S")) safe_length_s = atoi(getenv("BAREIRON_SAFE_S"));
      #endif
      for (int i = 0; i < rtc.safe_count && safe_length_s < RECOVER_SAFE_MAX_S; i ++) safe_length_s *= 2;
      if (safe_length_s > RECOVER_SAFE_MAX_S) safe_length_s = RECOVER_SAFE_MAX_S;
      if (rtc.safe_count < 255) rtc.safe_count ++;
      printf("[RECOVER] SAFE MODE: %u crash restarts within %d min. Networking only, world not loaded; "
        "normal start in %u min. Roll back or reflash to leave it sooner.\n",
        (unsigned)rtc.crashes, RECOVER_CRASH_WINDOW_S / 60, (unsigned)(safe_length_s / 60));
    }
  }
  rtc.uptime_s = 0;
  rtcSeal();

  wifi_up = 0;
  wifi_down_since = nowMs();
  #ifdef ESP_PLATFORM
  // Long timeout until the game loop runs (see RECOVER_WDT_BOOT_MS), and
  // the reboot is a panic so it can be decoded
  wdtConfigure(RECOVER_WDT_BOOT_MS);
  esp_timer_handle_t timer;
  const esp_timer_create_args_t args = { .callback = supervisorTick, .name = "recover" };
  if (esp_timer_create(&args, &timer) == ESP_OK) esp_timer_start_periodic(timer, 1000000);
  #else
  wifi_up = 1;
  wifi_ever_up = 1;
  #endif
}

int recoverSafeMode (void) {
  return safe_mode;
}

void recoverGameStart (void) {
  game_started = 1;
  #ifdef ESP_PLATFORM
  if (esp_task_wdt_add(NULL) == ESP_OK) wdt_subscribed = 1;
  esp_task_wdt_reset();
  #else
  pc_wdt_ms = envMs("BAREIRON_WDT_BOOT_MS", RECOVER_WDT_BOOT_MS);
  pc_last_feed = get_program_time();
  pthread_t thread;
  if (pthread_create(&thread, NULL, pcWatchdog, NULL) == 0) pthread_detach(thread);
  // Test fault: a start that hangs while the world loads
  FILE *file = safe_mode ? NULL : fopen("boot_stall", "r");
  if (file) {
    int s = 0;
    if (fscanf(file, "%d", &s) != 1) s = 0;
    fclose(file);
    printf("[RECOVER] test: hanging the start for %d s\n", s);
    int64_t until = get_program_time() + (int64_t)s * 1000000;
    while (get_program_time() < until) { }
  }
  #endif
}

void recoverLoopStart (void) {
  #ifdef ESP_PLATFORM
  wdtConfigure(RECOVER_WDT_MS);
  esp_task_wdt_reset();
  #else
  pc_wdt_ms = envMs("BAREIRON_WDT_MS", RECOVER_WDT_MS);
  pc_last_feed = get_program_time();
  #endif
  #ifdef ESP_PLATFORM
  printf("[RECOVER] watchdog: game loop watched, reboot after %d s without progress\n", RECOVER_WDT_MS / 1000);
  #else
  printf("[RECOVER] watchdog: game loop watched, reboot after %u ms without progress\n", (unsigned)pc_wdt_ms);
  #endif
}

void recoverFeed (void) {
  #ifdef ESP_PLATFORM
  if (wdt_subscribed) esp_task_wdt_reset();
  #else
  pc_last_feed = get_program_time();
  #endif
}

uint8_t recoverShedding (void) {
  return heap_low;
}

// ------------------------------------------------------------ restart

// S->C Disconnect (play), as sc_disconnectPlay in packets.c
static void sendOff (int client_fd, const char *reason) {
  uint16_t len = strlen(reason);
  writeVarInt(client_fd, 1 + 3 + len);
  writeByte(client_fd, 0x1C);
  writeByte(client_fd, 8); // String NBT tag
  writeUint16(client_fd, len);
  send_all(client_fd, reason, len);
}

void recoverRestart (uint8_t reason, const char *why) {
  printf("[RECOVER] restart: %s\n", why);
  if (!safe_mode) {
    // Everything to flash first: the journal's pending block changes, then
    // player data (which finishes a save in progress first)
    syncJournal();
    writePlayerDataToDisk();
    printf("[RECOVER] restart: world saved\n");
    // Vanilla's message when a server stops
    for (int i = 0; i < MAX_PLAYERS; i ++) {
      if (!isInPlayState(player_data[i].client_fd)) continue;
      sendOff(player_data[i].client_fd, "Server closed");
    }
    flush_all_out();
  }
  RTC_LOCK();
  rtc.reason = reason;
  if (reason == RECOVER_WIFI && rtc.wifi_restarts < 255) rtc.wifi_restarts ++;
  rtcSeal();
  RTC_UNLOCK();
  platformRestart();
}

// ------------------------------------------------------------ checks

static void checkHeap (uint32_t now) {
  static uint32_t crit_since = 0;
  static uint8_t crit = 0;
  size_t free_bytes, largest;
  heapNow(&free_bytes, &largest);
  if (!heap_low && (free_bytes < HEAP_LOW_FREE || largest < HEAP_LOW_LARGEST)) {
    heap_low = 1;
    printf("[RECOVER] heap low: free=%u largest=%u, refusing joins and pausing optional work\n",
      (unsigned)free_bytes, (unsigned)largest);
  } else if (heap_low && free_bytes >= HEAP_OK_FREE && largest >= HEAP_OK_LARGEST) {
    heap_low = 0;
    printf("[RECOVER] heap ok: free=%u largest=%u, joins open again\n", (unsigned)free_bytes, (unsigned)largest);
  }
  if (free_bytes < HEAP_CRIT_FREE || largest < HEAP_CRIT_LARGEST) {
    if (!crit) {
      crit = 1;
      crit_since = now;
      printf("[RECOVER] heap critical: free=%u largest=%u, restarting in %d s unless it recovers\n",
        (unsigned)free_bytes, (unsigned)largest, HEAP_CRIT_TIME / 1000);
    } else if (now - crit_since >= HEAP_CRIT_TIME) {
      char why[80];
      snprintf(why, sizeof(why), "heap critical for %u s (free=%u largest=%u)",
        (unsigned)((now - crit_since) / 1000), (unsigned)free_bytes, (unsigned)largest);
      recoverRestart(RECOVER_HEAP, why);
    }
  } else if (crit) {
    crit = 0;
    printf("[RECOVER] heap critical over: free=%u largest=%u\n", (unsigned)free_bytes, (unsigned)largest);
  }
}

static void checkWifi (uint32_t now) {
  static uint8_t driver_restarted = 0;
  if (wifi_up || !wifi_ever_up) { driver_restarted = 0; return; }
  uint32_t down = now - wifi_down_since;
  #ifdef ESP_PLATFORM
  if (down > WIFI_DRIVER_RESTART && !driver_restarted) {
    driver_restarted = 1;
    printf("[RECOVER] wifi: down %u s, restarting the WiFi driver\n", (unsigned)(down / 1000));
    // STA_START then connects again (main.c)
    esp_wifi_disconnect();
    esp_wifi_stop();
    esp_wifi_start();
  }
  #endif
  if (down > wifiRebootAfterS() * 1000) {
    char why[80];
    snprintf(why, sizeof(why), "wifi down %u s, restarting as a last resort", (unsigned)(down / 1000));
    recoverRestart(RECOVER_WIFI, why);
  }
}

static void checkLink (uint32_t now) {
  #ifdef TUNNEL_MUX
  // The link reconnects by itself, forever (mux.c); this only reports it
  static uint32_t down_since = 0, next_log = 0;
  static uint8_t down = 0, logged = 0;
  if (muxLinkUp() != 1) {
    if (!down) { down = 1; logged = 0; down_since = now; next_log = now + RECOVER_LINK_LOG; }
    else if ((int32_t)(now - next_log) >= 0) {
      printf("[RECOVER] link: down %u s, still reconnecting (%d online; no restart for this)\n",
        (unsigned)((now - down_since) / 1000), client_count);
      logged = 1;
      next_log = now + RECOVER_LINK_REPEAT;
    }
  } else if (down) {
    down = 0;
    if (logged) printf("[RECOVER] link: back after %u s\n", (unsigned)((now - down_since) / 1000));
  }
  #else
  (void)now;
  #endif
}

void recoverPoll (void) {
  static uint32_t next = 0;
  uint32_t now = nowMs();
  if ((int32_t)(now - next) < 0) return;
  next = now + 250;
  #ifndef ESP_PLATFORM
  rtc.uptime_s = (now - boot_ms) / 1000;
  rtcSeal();
  pcFaults();
  #endif
  // Up long enough without a crash: the crash count starts over
  if (!safe_mode && rtc.crashes && now - boot_ms > RECOVER_STABLE_S * 1000) {
    RTC_LOCK();
    rtc.crashes = 0;
    rtc.window_s = 0;
    rtc.safe_count = 0;
    rtcSeal();
    RTC_UNLOCK();
    printf("[RECOVER] boot: up %d min, crash count cleared\n", RECOVER_STABLE_S / 60);
  }
  checkHeap(now);
  checkWifi(now);
  checkLink(now);
}

void recoverSafeLoop (void) {
  recoverLoopStart();
  uint32_t start = nowMs(), next_log = start;
  while (true) {
    task_yield();
    recoverPoll();
    #ifdef TUNNEL_MUX
    int fd = muxPoll();
    if (fd != -1) {
      printf("[RECOVER] safe mode: turned a player away\n");
      muxClose(fd);
    }
    #endif
    uint32_t now = nowMs();
    if ((int32_t)(now - next_log) >= 0) {
      printf("[RECOVER] safe mode: up %u min, normal start in %u min\n",
        (unsigned)((now - start) / 60000), (unsigned)((safe_length_s * 1000 - (now - start)) / 60000));
      next_log = now + 60000;
    }
    if (now - start >= safe_length_s * 1000) recoverRestart(RECOVER_SAFE_RETRY, "safe mode over, trying a normal start");
    recoverFeed();
    #ifdef ESP_PLATFORM
    vTaskDelay(pdMS_TO_TICKS(50));
    #else
    usleep(50000);
    #endif
  }
}

#endif
