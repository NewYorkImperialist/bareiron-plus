# bareiron+ feel audit (lag, rubber-banding, chunks, physics)

Base: release 28 (rel28-tree). Measured on PC: the trusted PC build behind
the VM terrain proxy run locally (proxy.py, view distance 10), with a
latency shim on both links: 25 ms each way client <-> VM, 40 ms each way
VM <-> board plus a 64 KB/s board uplink (bot-feel/lat_shim.py). Chunk
numbers come from bot-feel/feel_chunks.py; physics from
bot-feel/scenario_feel.py. Ranked by how soon a speedrunner notices.

## Ranking

| # | What | Noticeability | Status |
|---|------|---------------|--------|
| 1 | Pearls and arrows start at the block center / floor(y) and ignore the thrower's movement | High: every sprint-pearl lands short or off-line | **Fixed** |
| 2 | Boats don't exist (can't be placed or ridden) | High for ice/water travel; not needed to beat the game | Not fixed (new feature) |
| 3 | Chunk loading at high speed when the VM is slow: lead ahead of the player drops to 2 chunks, holes behind | Medium, only at >40 b/s or on a slow VM | **Improved** (proxy order + prefetch) |
| 4 | Fall damage rounded to whole blocks: off by up to one point either way (a jump off a 4-block ledge cost 2, vanilla 3) | Medium (counted hearts) | **Fixed** |
| 5 | Mob knockback snapped to 8 directions from block positions | Low-medium | **Fixed** (exact direction) |
| 6 | Falling into cobwebs or lava still dealt fall damage; hay bales didn't soften falls | Low | **Fixed** |
| 7 | Dimension change: ~0.3 s for the board's verify chunk before the proxy takes over | Low | Unchanged (by design) |
| 8 | Mob movement at 10 TPS: 10 Hz absolute position syncs with server-side gliding | Low: smooth with the client's 3-tick lerp | OK, unchanged |
| 9 | The y<0 / y>255 correction teleported to the block corner (x,z truncated) | Very low (out-of-world only) | **Fixed** |
| 10 | Worst-case tick on the ESP32 | Low: p99 3 ms, max 272 ms in 12.5 h | OK |

## 1. Movement and rubber-banding

bareiron has no movement validation at all: no "moved too quickly", no
"moved wrongly", no collision check. Vanilla corrects a player only past
100 blocks^2 per tick (300 with elytra) or on a collision mismatch, so
bareiron never corrects more often than vanilla. The only server-side
position corrections (Synchronize Player Position) are:

- the world edge clamp (|x| or |z| past WORLD_EDGE), and below y 0 or above
  y 255 (the stored position is a uint8). The y clamps teleported to the
  *block corner*; now they keep the exact x/z.
- join/respawn (twice: before and after the first chunk), portals, !spawn,
  !tp, pearl landing. The pearl teleport uses relative velocity and
  rotation flags (0x1F8) like vanilla.

Measured (scenario_feel.py, 20 Hz positions with real jump arcs): 6 s of
sprint-jumping and 1.5 blocks/tick movement: 0 teleports, 0 damage. The
chunk runs (sprint, sprint-jump, boat speeds 8/40/72 b/s): 0 teleports.
Swimming, ladders, falling and knockback can't trigger a correction since
nothing checks them. Pearls: the landing spot is computed server-side from
the same spawn position and velocity the client simulates, so the visible
pearl and the teleport agree (now from the exact position, see below).

What does look like rubber-banding: the client stalls in a chunk it
doesn't have yet (chunk section below), and ghost blocks from
dig/place latency (not in scope here).

## 2. Chunk loading through the VM terrain proxy

The proxy generates every chunk on the VM (about 4.2 ms per chunk on this
Mac, 11.8 KB uncompressed each) and sends the view square around the
board's Set Center Chunk, nearest first by square rings.

Results (lead = how many chunks ahead of the player along the direction
of travel are loaded; view distance 10):

| Run | base r28 | FEEL |
|-----|----------|------|
| join: 3x3 / r5 square / full view (441 chunks), same busy Mac, back to back (6.3 ms/chunk) | 0.9 / 1.8 / 4.6 s | 0.9 / 2.1* / 4.5 s |
| Nether trip: 3x3 / full view | 0.3 / 2.3-2.6 s | 0.3 / 2.1 s |
| back to the Overworld: 3x3 / full view | 0.3 / 4.1-4.4 s | 0.3 / 4.0 s |
| (idle Mac, 4.2 ms/chunk: join full view 2.84 s, Nether 3.0 s) | | |
| sprint 5.6, sprint-jump 7.1, boat 8 b/s: lead min | 9 / 9 / 9 | 9 / 9 / 9 |
| 40 b/s (packed-ice boat): lead min | 9 | 11 |
| 72 b/s (blue-ice boat): lead min | 9 | 11 |
| VM 4.5x slower (19 ms/chunk) join r1 / r5 / full | 0.98 / 3.54 / 11.1 s | 1.03 / 4.57* / 11.2 s |
| slow VM, 40 b/s: lead min | 8 | 11 |
| slow VM, 72 b/s: lead min / time with lead <= 2 / missing 4 s after stopping | 2 / 2.65 s / 143 | 7 / 0 s / 94 |

\* the radius-5 *square* fills a little later because chunks now go out in circles
(Euclidean distance, like vanilla's PlayerChunkSender); the visible disk
fills at the same rate.

- The player's own chunk was never missing in any run; no holes remained
  once the queue drained; no chunk was sent outside the client's storage
  range (view + 3), which a vanilla client would ignore.
- With the real VM's CPU unknown, the fast-VM numbers are an upper bound.
  Throughput is the limit at boat-on-ice speeds (21 new chunks per chunk
  crossed: 52 chunks/s at 40 b/s, 95/s at 72 b/s); since boats don't
  exist, the fastest real travel is sprint-jumping (~10 chunks/s) and pearls
  (a 2-3 chunk jump: ~60 chunks at once, 0.25 s here).
- Dimension change: the board builds one verify chunk itself (117-197 ms on
  the ESP32 per serial.log) before the proxy takes over; then the 3x3 is
  there in ~0.3-0.5 s.

Proxy changes (FEEL):
- reads the player's position from their movement packets (no round trip
  to the board) and estimates their velocity over the last 0.5 s;
- order: the 3x3 around the player first, then by distance from a point up
  to 1 s (max 4 chunks) of movement ahead of the player;
- prefetch: up to 2 chunks past the view square toward where the player is
  heading (the client keeps view + 3; set_center forgets past view + 2, so
  the bookkeeping stays in step), so chunks are there before the board's
  next Set Center Chunk arrives.
- The board is unchanged here and stays the authority for the view center;
  test_mirror.sh passes.

## 3. Physics the server owns

- **Projectiles** (fixed): vanilla gravity/drag order was already right
  (thrown: gravity 0.03 then drag 0.99, water 0.8; arrows: drag 0.99 then
  gravity 0.05, water 0.6), stepped twice per 10 Hz tick. But the launch
  point was the block center at floor(y) + eye, and the thrower's movement
  was ignored. Vanilla (1.21.2+) launches from the exact eye position and
  adds the shooter's known movement (vertical only in the air). Now:
  exact x/z (from the movement packets) and y (1/64 block), plus the last
  movement packet's step (zeroed after 3 ticks without a movement packet,
  i.e. standing still, and on teleports). A sprint-thrown pearl: vx 1.47
  -> 1.76 blocks/tick, like vanilla.
- **Fall damage** (fixed): was (floor(peak) - floor(land) - 3). Now
  ceil(peak - land - 3) from exact heights (vanilla calculateFallDamage),
  x0.2 on hay bales, reset in cobwebs and lava (vanilla halves the fall each
  tick in lava). Teleports invalidate the exact peak (block value only).
  Tested: 2.9 and 3.0 blocks -> 0, 4.0 -> 1, 5.25 -> 3 (was 2), 7.6 -> 5 (was 4).
- **Knockback** (fixed direction): values already matched vanilla (0.4
  horizontal, 0.36 vertical = 0.4 + (-0.0784/2) on the ground, vertical
  speed kept in the air, +0.4 for iron golems). The direction from a mob
  was one of 8 steps from block positions; now from the mob's rendered
  position to the player's exact position (vanilla: attacker - victim).
- **Item drops**: vanilla ItemEntity motion (gravity 0.04, drag 0.98,
  ground friction 0.6) run twice per tick, resting spot re-sent: OK.
  Pickup range is a bit generous (whole-block player position).
- **Mob movement**: 10 Hz Entity Position Sync (absolute, ~61 B each +
  5 B head rotation) with server-side gliding at each mob's speed, jumps
  past 4 blocks; the client lerps each sync over 3 ticks (150 ms), longer
  than the 100 ms interval, so motion is continuous. Worst case 16 mobs:
  ~10.6 KB/s on the board's uplink. Relative move packets (~9 B) would cut
  that by ~85% but need per-mob "last sent" bookkeeping across joins and
  congestion skips: not worth the risk now.

## 4. The tick on the ESP32

serial.log (current firmware segment, 9026 [STATS] lines with a player
on, ~12.5 h): tick_max per 5 s window p50 2 ms, p90 2 ms, p99 3 ms, max
272 ms (8 windows over 100 ms: flash writes of block changes / player
data, a sector erase is ~100 ms). The board-built verify chunk after a
dimension change takes 117-197 ms outside the tick. Older firmware in the
same log (low heap) had 1-50 s stalls; none since. The FEEL changes add
a few float operations per movement packet and per throw: no measurable
tick cost.

## 5. Not fixed (bigger than this pass)

- Boats (placing, riding, vehicle movement packets): a new feature.
- Mob motion is block-stepped (mobs walk block to block, glide between).
- PvP knockback still goes by the attacker's yaw in 8 steps.
- Elytra flight isn't relevant (no elytra source).

## Cost

ESP32: static RAM 65,308 B (r28: 65,036, +272: exact x/z and step per
player, fall peak), flash 77.6% (r28 77.5%).

## Tests

- New: bot-feel/scenario_feel.py (18 checks: no rubber-band while
  sprint-jumping or at 1.5 blocks/tick, exact fall damage, pearl origin and
  momentum). Base r28 fails 4 of them (fall rounding x2, pearl origin,
  momentum); FEEL passes all.
- New tools: bot-feel/feel_chunks.py (chunk feel through the proxy and
  latency shims), lat_shim.py, proxy_slow.py (slow-VM emulation).
- Full suite (SANITIZE=1 builds, run_suite_b2.sh): all pass except the known
  ones (r10_chest, chest_bmoved, r10_lifecycle, slow_client, scenario_C,
  combat_b, mem_persist old binary) plus stale pre-B2 tests that also fail on
  r28 (scenario_commands expects world.bin.prev, scenario_endfight expects
  floor torches; their b2_ versions pass), bows (the zombie fight leaves the
  shooter below a cliff and the PvP arrows hit it; passes with
  --skip-zombie, the flaky-bows known case) and one portal water-drying
  timing flake (passes when rerun alone).
- relay/terrain_proxy/test_mirror.sh: PASS.
