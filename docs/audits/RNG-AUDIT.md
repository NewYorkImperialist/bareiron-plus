# Speedrun RNG audit (bareiron+ vs vanilla 1.21.8)

Base: `ow-tree` (vanilla stronghold pieces, 3 strongholds). Checked against
the 1.21.8 data in `notchian/generated` (loot tables, biomes, structures,
damage tags) and vanilla's code (EnderEyeItem, EyeOfEnder,
ChunkGeneratorStructureState.generateRingPositions, BaseSpawner, EnderMan,
EnderDragon phases). Rates were measured in the PC build with
`bot-rng/rngstat` (the server's own functions, 20,000 to 1,000,000 trials
each) and `bot-rng/scenario_rng.py` (live server).

Visibility: how likely a speedrunner who knows the odds would notice.
Cost: what the fix costs on the ESP32. In total (ESP32 build, offline):
static RAM 66,948 -> 67,604 B (+656), flash 1,352,123 -> 1,355,911 B
(+3,788, 86.2%).

## Fixed

| # | Mechanic | Was | Vanilla / now | Visibility | Cost |
|---|---|---|---|---|---|
| 1 | Blaze rod drop | always 1 ("design") | 0-1, 50% (player kill, no looting). Measured 10,001 / 20,000 | Very high (rods per blaze is the first number a runner checks) | none |
| 2 | Ender pearl drop | always 1 ("design") | 0-1, 50%. Measured 10,052 / 20,000 | Very high | none |
| 3 | Gravel flint | always flint ("design") | 10% flint, else gravel. Measured 9.89% of 1,000,000 | High | none |
| 4 | Strongholds | 3 (first ring only) | vanilla concentric_rings: 128 in 8 rings (3, 6, 10, 15, 21, 28, 36, 9), ring m at (128 + 192m) +- 40 chunks, Java Random and the same arithmetic as generateRingPositions (single-precision cos/sin, angle reduced in double first: positions 4-128 match a Python Java-Random port of vanilla, at most an occasional one-chunk rounding difference). Ring 1 keeps the old positions so the live world keeps its strongholds (same distribution, biome shift +-3 chunks instead of +-7) | High (eyes past the first ring point at nothing; second-ring and later strongholds missing) | +512 B BSS (start chunks), +128 B rodata; computed once per seed (128 cosf/sinf) |
| 5 | Eye target | the portal room's middle | vanilla findNearestMapStructure: the corner of the nearest stronghold's start chunk at Y 0 (start staircase at +2, +2), nearest by chunk middle | Very high (eyes led straight to the portal room) | none |
| 6 | Eye angle | from the player's block centre, target rounded to whole blocks (up to ~2.4 deg off) | from the exact X/Z of the player's last movement packet, exact target: worst hover-angle error 0.0005 deg over 2,000 flights, path within 0.009 blocks of vanilla's EyeOfEnder in doubles | Very high for triangulation | +128 B BSS (exact X/Z per player), +12 B (float targets) |
| 7 | Eye end | 80% went back into the thrower's inventory | 80% drops as an item entity where it hovers (no pickup delay), 20% shatters (level event 2003). Measured 80.07% of 20,000; lifetime 81 vanilla ticks (4.05 s) | High | small (dropItemAt in drops.c) |
| 8 | Chest loot | hand tables: ruined portal 6-10 rolls, obsidian 2-4, extra flint and steel / golden apple / gold block weight ("owner's choice"); village weaponsmith/toolsmith/armorer richer; bastion tables without their enchanted entries (raises every other entry: hoglin-stable gold blocks 21.9% instead of 16%); buried treasure with the sword/chestplate and fish pools merged into one; shipwreck supply missing entries; no lodestone, trims | every chest table generated from the vanilla JSON (`src/ow_loot.inc`, struct-tools/ow_loot.py): ruined portal, buried treasure, shipwreck supply/treasure/map, desert and jungle temples, all village chests, strongholds, nether_bridge, all four bastion tables. Mean counts of every item match vanilla within 4 SE over 40,000 chests per table | High for ruined portals (obsidian 2.3 -> 0.9 per chest, flint and steel 63% -> 46% of chests) and bastions | flash only (tables), about neutral |
| 9 | Blaze spawners | 1 blaze every 4 s up to 3 around, ±3 blocks | vanilla BaseSpawner: per spawner, first wave after 1 s, then a wave of 4 tries within ±4 (triangular), next wave 10-40 s later, none while 6 blazes are in the 9x9x9 box; player within 16 blocks of the spawner's middle | High (rod rate) | +14 B BSS (2 spawner slots) |
| 10 | Natural fortress spawns | none | inside a fortress piece (vanilla bounding_box: piece) a new chunk tries vanilla's fortress list: blaze 10/28, skeleton 2/28 (wither skeleton, zombified piglin and magma cube don't exist here) | Medium-high (blazes in corridors and bridges) | none |
| 11 | Endermen in the End | none | vanilla's only End monster: half of the chunk crossings spawn one 24-47 blocks from the player | High (the End is full of endermen; matters for looking around during the fight) | none |
| 12 | Endermen in soul sand valleys | none | skeleton 20 : enderman 1 (ghasts not here) | Low | none |
| 13 | Dragon perch | flamed once, then took off; waited up to 3 s to face the player before roaring; "sit damage" reset on every perch, kept as a float; 1 in 4 holding-pattern attacks were charges | up to 4 flame cycles per perch (scan 25 ticks, roar 40, flame 200), roars after 25 ticks wherever it faces; 50-damage takeoff counter is vanilla's int (fractions dropped) and carries over between perches until it triggers; holding pattern only strafes (charges only come from the perch when no player is within 20 blocks) | High for perch length and one-cycle setups | +1 B |

## Checked, matches vanilla

* Portal frames: each frame starts with an eye with nextFloat() > 0.9F:
  measured 9.98% of 144,000 frames; rooms with no eye 28.3% (0.9^12 =
  28.2%). Filling: an eye in an empty frame, the portal opens when all 12
  face in or all face out (BlockPattern finds both). End portal travel works.
* Stronghold generated where the eye points: the start piece sits at the
  start chunk's corner + 2 for 12,000 random assemblies and for the real
  strongholds of a test world.
* Eye throw does nothing in the Nether and End; used on a frame it doesn't
  throw.
* Iron golem: 3-5 iron (uniform, measured), 0-2 poppies.
* Beds in the Nether and End: removed, then explosion power 5 with fire at
  the head's centre, damage type bad_respawn_point (tag
  always_hurts_ender_dragons, so it hurts a perched dragon: head full,
  other parts damage / 4 + 1, max part counts; scenario_boom covers it).
* Fortress chest (nether_bridge), stronghold chests, village house chests
  (were already generated).
* Endermen don't take projectile damage (they dodge), teleport 9 times in
  10 from non-entity damage, no teleport from melee, anger on stare with
  the vanilla cone (widened for whole-block positions) within 64 blocks,
  carved pumpkin protects.
* Bartering (piglin-tree, other agent): counts match, but 5 entries are
  missing (soul-speed book 5, fire-resistance potions 8 + 8 splash, water
  bottle 10, dried ghast 10), so the rest are renormalised over 418
  instead of 459: pearls 2.39% instead of 2.18% (+10%), obsidian 9.57%
  instead of 8.71%, and no fire-resistance potions at all. Reported, not
  changed here.

## Not fixed

| Mechanic | Difference | Visibility | Cost / option |
|---|---|---|---|
| Shipwreck treasure map | gives a blank map (the map item exists, no map data or red X). Runners use the map to find buried treasure | High for buried-treasure routes | Medium: a map id, a Map Data packet with one red-X decoration and a blank canvas (no terrain colours) is ~1-2 KB flash; colours would need terrain sampling. Buried treasure is still at chunk offset 9, 9 |
| Respawn anchors | not in the game (item id only) | Low for any% (beds are the strat) | Medium (block, charging, explosion) |
| Mob density | MAX_MOBS 16 for everything, spawns only on chunk crossings, groups of 1 (vanilla 4 endermen, 2-3 blazes) | Medium: fewer endermen in warped forests, fewer natural blazes | RAM per mob slot; VM offload possible |
| Overworld enderman share | 1 in 16 hostile spawns (vanilla about 1 in 50 packs), compensating for the low mob cap | Medium | none; left as is so overworld pearls aren't rarer than vanilla overall |
| Enderman close stare | vanilla teleports an angry enderman that is stared at within 4 blocks; not here (fights are a bit easier) | Medium | small, but needs the exact player position in mobs.c |
| Enderman teleport toward target | after 2 s more than 16 blocks away (vanilla 30 ticks, and not while being looked at) | Low | 1-s tick granularity |
| Eye throw height | from the player's block Y + 0.9 (exact Y not kept) | Low (the angle is exact) | +64 B |
| Eyes in flight | at most 2 at once (a third ends the oldest early, with its roll) | Low | 38 B per extra eye |
| /locate stronghold | points at the portal room (debug command); vanilla gives the start chunk corner | Low (not used in runs) | none |
| Ruined-portal/village "owner's choice" tables | reverted to vanilla (see 8). Put the old tables back if the owner prefers them | - | - |
