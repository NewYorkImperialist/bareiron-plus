# bareiron+ mob audit (base: release 28, vanilla 1.21.8)

Scope: what a speedrunner meets in a normal run, Overworld and Nether. Spiders/cobwebs,
villagers, pillagers/outposts and piglin bartering are covered by other patches. So are blaze/enderman drop odds,
End endermen and blaze spawners (RNG.patch, VILLAGERS.patch). RAM costs are static (.data/.bss) unless noted.
The heap is not touched: mobs live in the fixed `mob_data[16]` and `ext` arrays.

## 1. Roster in r28

| Mob | Where it spawns | Behaviour | Vanilla match |
|---|---|---|---|
| Zombie | Overworld, dark or night, new chunks (1/4 of hostile picks) | chases a player it sees within 35, hits for 3 (normal) once a second, burns by day | good; no babies, husks or zombie villagers; drops 1-2 rotten flesh (vanilla 0-2, owner's "design") |
| Skeleton | same, and soul sand valley | keeps 4-12 blocks away, bow every 2 s, burns by day | good |
| Creeper | same | 1.5 s fuse, hiss at pitch 0.5, power 3, deflates past 7 blocks | good |
| Spider | same | climbs walls, neutral in light, leaps | other agent |
| Enderman | 1/16 of Overworld night picks, warped forest | stare/hit anger, teleports, 7 dmg | good |
| Cow / pig / sheep / chicken | Overworld by day, open sky | wander, panic when hit, vanilla drops | no breeding, eggs or wool colours (all sheep white) |
| Iron golem | one per village | neutral, hunts zombies | other agent's area |
| Piglin | bastions, crimson forest, wastes | gold, bartering | other agent |
| Blaze | fortress spawners | volleys of 3 fireballs | good (RNG.patch reworks spawners) |
| Ender dragon | End | | separate work |

Missing completely in r28: **zombified piglin, ghast, magma cube, hoglin, wither skeleton** (Nether), baby zombie,
zombie villager, husk, stray, drowned, witch, slime, chicken jockey, squid/fish, bat, silverfish (the portal-room
spawner spawns nothing), strider.

## 2. Behaviour checks (r28)

| Check | r28 | Vanilla 1.21.8 |
|---|---|---|
| Spawn caps | none: 16 shared slots, first come first served. Daytime animals could fill all 16 and block every hostile at night | monster 70, creature 10 per player, separate |
| Light rules | hostiles need no placed light within reach and no open sky by day; passives need open sky by day | block light 0 and sky brightness <= rand(0..7): close enough |
| Despawn | 256 blocks Manhattan, and zombies/animals vanished on the server without telling clients (a frozen ghost could stay) | instant past 128 blocks, 1/800 per tick past 32 |
| Burning in daylight | any zombie/skeleton above Y 48 by day, 2 HP/s, no flames shown, burned in water, under trees and in caves above Y 48, stopped the moment it left the sun | sky light 15 at the eyes (leaves block, glass doesn't), flames shown, water puts it out, 8 s afterburn at 1 HP/s, 2 HP/s while exposed |
| Gravity | **none**: a mob walking off a ledge stepped down 1 block and floated; digging out the block under a mob left it hanging in the air; knockback dropped 1 block | falls, fall damage past 3 blocks |
| Cliffs | mobs walked off any height (1 block per step, mid-air) | path avoids drops > 3 (more while chasing at good health) |
| Lava | mobs wandered into lava and took 8 | pathfinding never enters lava |
| Knockback / tilt / death | 1-block push, damage_event tilt, entity event 3 death, removal and smoke 1 s later; client plays hurt/death sounds | ok (push is shorter and snapped) |
| Health / damage (normal) | all present mobs match (zombie 20/3, skeleton 20, creeper 20, spider 16/2, enderman 40/7, blaze 20/6, golem 100) | ok |
| Pathing round obstacles | greedy: primary axis, then the other; climbs 1 block. Gets stuck behind 2-high walls | A* round obstacles |

## 3. Mismatches ranked by how noticeable they are to a speedrunner

Costs: flash in bytes of firmware, RAM as static bytes. "Fixed" items are in MOBS.patch.

| # | Mismatch | Noticeable because | Status | Flash | RAM |
|---|---|---|---|---|---|
| 1 | No zombified piglins | they are the first mob seen through almost every portal (nether wastes weight 100/168), and the group anger is a known run killer | **fixed**: neutral, golden sword, group anger 35 sideways/10 vertical for 20-39 s, 8 dmg, fire immune, vanilla drops; wastes 1/2 of new chunks (cap 5), fortress override | ~1.6 KB | 0 |
| 2 | Mobs float in the air (no gravity) | every knock-off-a-ledge, every pillar, every dug-out mob | **fixed**: mobGravity every other tick, fall damage past 3, afloat in water, lava burns, End void kills; falls glide down at 1.5 blocks a tick | ~0.6 KB | 0 |
| 3 | No wither skeletons | every fortress run meets them; wither hearts are iconic | **fixed**: fortress spawn override (wither 8, zp 5, skeleton 2 of 28; blazes stay with the spawners), 3 tall, stone sword, 8 dmg + Wither I 10 s, fire immune, coal/bones/2.5% skull/8.5% sword | ~1.0 KB | 16 (wither timer per player) |
| 4 | Burning: no flames, burns under trees/in water/in caves above Y 48 | "the zombie hid under a tree" is a vanilla habit; a zombie losing health with no fire looks broken | **fixed**: full-sun test (leaves block, glass doesn't; getHeightAt shortcut), fire flag shown (and to late joiners), water puts it out, 8 s afterburn | ~0.4 KB | 0 |
| 5 | Ghosts and no hostiles at night | animals could hold all 16 slots; despawned zombies stayed frozen on clients | **fixed**: animals capped at 6 slots; monsters despawn like vanilla (128 instant, 1/40 a second past 32), and the client is told | ~0.3 KB | 0 |
| 6 | Mobs walk off cliffs / into lava | zombies diving off mountains and wading into lava seas | **fixed**: drop limit 3 blocks (3 + health bonus while chasing, vanilla formula), lava never entered | ~0.2 KB | 0 |
| 7 | No baby zombies | 5% of zombies; fast and dangerous early | **fixed**: 5% of zombie spawns, metadata, 1.5x speed, higher voice (no chicken jockeys) | ~0.2 KB | 1 |
| 8 | No ghasts | wastes and soul sand valley; deflecting a fireball is a common speedrun moment | not done. Needs: a 4x4x4 flier (sparse fit check), fireball as an attackable entity (hurtEntity hook on projectile IDs, reverse velocity, owner switch), impact explosion power 1 + fire, "Return to Sender". Projectile slots and explode() already exist | ~3-4 KB | ~0 (projectile slots shared) |
| 9 | No hoglins | crimson forest is a common food stop; hoglins knock players up | not done; a 40 HP melee mob like tickMeleeMob plus upward knockback and avoidance of warped fungus | ~1 KB | 0 |
| 10 | No drowned | rivers/oceans at night; trident drop matters little | not done: needs swimming movement (water is treated as walkable floor now) | ~1.5 KB | 0 |
| 11 | Pathing round walls | zombies stuck behind a 2-high wall | not done: a 9x9 BFS per step is ~240 block lookups a step per chasing mob, too slow on the ESP32 without a column cache; a cheaper wall-follow fallback is possible | ~0.5-1 KB | 0 (stack) |
| 12 | All sheep white | 18% of vanilla sheep are not white; the bed from 3 sheep is not always free | not done on purpose: coloured wool would need 14 more bed blocks (only white and red beds exist) or bed crafting would break | | |
| 13 | No silverfish from the portal-room spawner | some runners see them | not done; a small spawner hook in stronghold.c, needs a silverfish mob (tiny melee) | ~0.6 KB | 0 |
| 14 | No husks in deserts / strays in snow | desert spawns are common | not done: type swap at spawn + name/sound/drops; husks need the Hunger effect on hit (exists in vanilla.c) | ~0.4 KB | 0 |
| 15 | No magma cubes | basalt deltas (often avoided), fortresses (weight 3 of 28) | not done: jumping + splitting needs extra slots | ~1.5 KB | 0 |
| 16 | Witches, slimes, zombie villagers, squid/fish, bats, chicken jockeys | rare or harmless in a run | not done | | |
| 17 | Zombie/skeleton drops 1-2 instead of 0-2 | hardly noticed | left as the owner's "design" choice | | |
| 18 | No breeding, no chicken eggs | runners don't breed | not done | | |
| 19 | Arrows hit the air above baby zombies (adult hit box) | rare | not done (mobSize by type only) | | |

## 4. Totals for MOBS.patch

ESP32 build (offline, same toolchain): static RAM 65,052 B (r28: 65,036, +16 B), flash 1,224,103 B = 77.8%
(r28: 1,219,451 = 77.5%, +4,652 B). No heap allocations added. Per-mob state reuses `ext` (timer, state,
bonus_hp), so the 16 shared slots and the mob arrays are unchanged.

CPU on the board: gravity costs 1-2 block lookups per mob every other tick. Burning costs 2 lookups per zombie or
skeleton a second, plus a height lookup and up to 17 block lookups for those above the terrain by day.

## 5. Merge notes

- RNG.patch rewrites the Nether branch of `spawnMobsInNewChunk` (fortress override with a `pick` of 28, End
  endermen). MOBS.patch adds the same fortress `pick` with wither skeletons (17-24) and zombified piglins (12-16).
  When merging, keep RNG's blazes (pick < 10) and take MOBS's 12-24 entries and the nether-wastes zombified piglins.
- VILLAGERS.patch adds MOB_VILLAGER. `mobDespawns` returns 0xFF (old 256-block rule) for any type it doesn't list,
  so villagers keep their behaviour. `isPassiveMob` doesn't include villagers, so they don't count toward the animal cap.
