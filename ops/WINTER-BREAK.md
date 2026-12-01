# bareiron+: pick-up notes (paused 2026-12-01)

Read this first when you come back, and hand it to Claude at the start of the session.

## Where things stand

- **Board firmware:** release 30d, which is exactly commit `222ac8f` on GitHub main.
  - It covers everything finished: vanilla structures, loot (3x rolls, no repeats, 2x stacks), mobs, the WiFi/mux fixes, fast crafting, furnace loot, the join fix and the lag fix.
- **THE BOARD IS OFFLINE since 2026-11-30 16:08 EST.** It lost power when the Mac left home, because it was powered from the Mac's USB.
  - Plug it into any USB charger and it comes back on its own, with no reflash needed.
  - Flashing needs the Mac plugged in by USB.
- **The VM:** Oracle Cloud, `129.159.94.215`, the address `mc.jaydenlin.net` points to. It runs:
  - Velocity
  - the relay `/opt/bareiron-relay/tunnel.py` (8 s link timeout)
  - the terrain proxy `/opt/bareiron-terrain-proxy`, which matches 30d
- **Logging in to the VM:** SSH key `~/.ssh/oci_relay`, user `ubuntu`. **Keep that key**; it's the only way in besides Oracle's web console.
- **Saved locally:** the old project folder was deleted on 2026-12-01. Only `~/archive/bareiron/secrets.h` was kept.
  - Old release builds weren't kept: their firmware had the WiFi password compiled in, and the code can rebuild them.
  - World backups weren't kept either: you didn't want them.

## Getting set up again

1. `git clone --recursive https://github.com/NewYorkImperialist/bareiron-plus ~/dev/etc/bareiron`. The `--recursive` flag pulls in the WireGuard component.
2. `cp ~/archive/bareiron/secrets.h include/`.
   - If it's lost: copy `include/secrets.example.h` to `include/secrets.h` and fill in your WiFi details.
   - The tunnel secret is on the VM in `/etc/bareiron-tunnel/secret`. Claude can copy it over without showing it.
   - The owner password can be anything new.
3. **Registries:** run `./extract_registries.sh`, which downloads the vanilla 1.21.8 server jar into `notchian/` (ask first), then `node build_registries.js`.
4. **PlatformIO:** restore it from `~/archive/platformio-backup.zip` (see `~/.claude/CLAUDE.md`). Then build with `~/.platformio/penv/bin/pio run -e esp32dev`. The first build may download ESP-IDF packages; ask first.
5. **Package a release for `ops/deploy.sh`.** It expects `ops/releases/<name>/` containing:
   - `bootloader.bin`, `partitions.bin`, `firmware.bin` (from `.pio/build/esp32dev/`) plus `firmware.elf` for crash decoding
   - `FORMAT` (contents `b2`)
   - `tp.tgz`, made with `relay/terrain_proxy/make_bundle.sh ops/releases/<name>/tp.tgz .`

   The proxy was built from the same code, so its fingerprint matches.
6. **Deploy:** `cd ops && ./deploy.sh <name>`.
   - It refuses if players are online unless `--force`.
   - It only redeploys the proxy if its sha differs from `ops/releases/LIVE_PROXY_SHA`. That file is gone with the old folder, so the first deploy pushes the proxy too, which is harmless.
7. **Alerts (optional):** copy `ops/launchd/net.jaydenlin.bareiron-alert.plist` to `~/Library/LaunchAgents/`, replace `REPO` with the repo path, then `launchctl load` it. Run the serial logger with `~/.platformio/penv/bin/python -I ops/logger.py` (it writes `ops/serial.log`).

## Rules that made this go smoothly

- Ship each finished change right away when 0 players are online, always via `ops/deploy.sh`. Always say BUILT vs LIVE.
- No test suites or soaks: compile, flash, glance at the boot log (`[MUX] Link up`), then have **one real person join**.
  - The PC test bot never caught the client-side registry bug; a real client would have, in 10 seconds.
- `build_registries.js` refuses to build if an enchantment needs a tag that isn't sent. This guard came from the 29x join failure.
- One code tree, 2 agents at a time.
- Loot stays buffed, with variety over stack size.
- Never: XP, weather, tool durability.

## To do, in order

1. **Confirm the lag fix** (needs you playing near a village with the board on USB).
   - `[SLOW]` tick lines in `ops/serial.log` should be a few ms in the mobs bucket. Before 30c they were ~470 ms.
   - If ~100 ms ticks remain, the next suspect is the structure cache (`NS_CACHE 1`) rebuilding over and over.
2. **Make the repo public, if you haven't already:**
   - `gh repo edit NewYorkImperialist/bareiron-plus --visibility public --accept-visibility-change-consequences`
   - `src/ow_data.c` and `src/bastion_data.c` are converted from vanilla structure templates (Mojang data). Similar data is published elsewhere, but it's your call.
3. **CI:** the GitHub build fails because cosmo.zip (the compiler download) was unreachable from GitHub on 2026-12-01. That's upstream's workflow. Re-run it, or point it at a mirror.
4. **Decisions only you can make:**
   - Hide `/spawn`, `/reload` and the custom `/help` from your friend? Suggested: hide them.
   - Turn on auto-rollback (`ops/auto-rollback.sh`, written but off)?
   - Two dimensions at once? Level 1 villagers? The proposals are in `ops/overnight-log.md`.

## Known limits

- **Outposts don't fit:** flash is at 89.8%, and they need ~12 KB more.
- **The board's WiFi drops out for ~4 s at times:** hardware or RF, not code. Options: move it closer to the router, change channel, or use an external antenna.
- **Velocity answers status pings even with no board behind it.** So `ops/server-alert.sh` checks the board's link on the VM every 10 min ("BOARD OFFLINE").
