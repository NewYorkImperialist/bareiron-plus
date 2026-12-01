#ifndef H_RECOVER
#define H_RECOVER

#include <stdint.h>

/*
 * Automatic recovery (src/recover.c): the board heals itself without
 * anyone touching it, and without losing world data. Every action prints
 * one line starting with "[RECOVER]".
 *
 *  - WiFi loss: reconnect with backoff, keep everyone (the VM link resumes
 *    its session if WiFi is back in time); after a long outage, save and
 *    restart as a last resort.
 *  - VM link down: the link reconnects forever (mux.c); never a restart.
 *  - Low heap: refuse new joins ("The server is full!") and skip optional
 *    work; critically low for a while: save and restart.
 *  - Stalled game loop: the task watchdog panics (backtrace on the serial
 *    log for crash-decode.py) and the board reboots.
 *  - Crash loop: after RECOVER_CRASH_LIMIT crash restarts within
 *    RECOVER_CRASH_WINDOW, come up in safe mode (networking only, world not
 *    loaded) and retry a normal start later.
 */

// Why the board restarted itself, kept across the restart
enum { RECOVER_NONE, RECOVER_WIFI, RECOVER_HEAP, RECOVER_SAFE_RETRY };

// Once at boot, before WiFi: crash-loop accounting, safe mode decision
void recoverBoot (void);
// Start of the game task: watch it with the task watchdog (long timeout
// while the world loads)
void recoverGameStart (void);
// The main loop is about to start: the watchdog's normal timeout
void recoverLoopStart (void);
// Every main loop iteration (cheap; does its checks every 250 ms)
void recoverPoll (void);
// The watchdog sees progress (called from task_yield)
void recoverFeed (void);
// Came up in safe mode (see recoverBoot)
int recoverSafeMode (void);
// Safe mode's main loop: keeps the network up, turns players away, and
// tries a normal start again later. Never returns.
void recoverSafeLoop (void);
// Free heap is low: refuse new joins, skip optional work
uint8_t recoverShedding (void);
// Saves everything (unless the world isn't loaded), sends players off
// and restarts, remembering why
void recoverRestart (uint8_t reason, const char *why);

#ifdef ESP_PLATFORM
  // WiFi events (main.c): reconnects with backoff instead of at once
  void recoverWifiLost (int reason);
  void recoverWifiUp (void);
#endif

#endif
