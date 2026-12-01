# Nether audit (GAPS, base: release 28)

How the bareiron+ Nether compares with vanilla 1.21.8, and what GAPS.patch changed.

## Method

- **Vanilla:** the 1.21.8 server jar (`notchian/server.jar`, offline, seed 12345). I force-loaded 1,024 chunks around the origin, plus 15x15 chunks around three soul sand valleys and three basalt deltas found with `/locate biome`. That came to 3,965 full chunks. I read the region files and counted blocks per chunk, using only chunks that lie entirely in one biome (wastes 977, crimson 607, warped 509, deltas 475, soul sand valley 159).
- **bareiron:** a host harness (`buildNetherChunkSection`, the same code the board runs) over 96x96 chunks for seed 12345 (wastes 2,824, soul sand 1,679, crimson 1,359, warped 1,267, deltas 1,058 single-biome chunks). Structure frequency comes from `findNearestNetherFortress/Bastion` over a 10,000-block square.
- The biome layouts are not the same as vanilla's for the same seed (only 18% of chunks agree), so the comparison is per biome, not block for block.

## Blocks per chunk

Each cell shows vanilla / bareiron. The bareiron value is "before → after GAPS" where GAPS changed it.

| | wastes | crimson | warped | soul sand valley | basalt deltas |
|---|---|---|---|---|---|
| glowstone | 3.8 / 4.4 | 5.0 / 5.3 | 4.8 / 4.6 | 0.5 / 3.0 → **0.5** | 3.7 / 4.9 |
| quartz ore | 118 / 127 | 126 / 131 | 121 / 124 | 101 / 105 | 39 / 19 → **39** |
| gold ore | 41 / 46 | 42 / 48 | 41 / 45 | 36 / 38 | 13 / 6.8 → **13.5** |
| ancient debris | 1.5 / 1.6 | 1.6 / 1.6 | 1.6 / 1.6 | 1.3 / 1.4 | 1.6 / 1.4 → 1.5 |
| magma | 180 / 186 | 257 / 201 | 197 / 213 | 107 / 155 | 40 / 5.5 → **37** |
| basalt | 24 / 0.1 | 1.3 / 3.6 | 3.2 / 1.8 | 20 / 51 → **20** | 13,486 / 15,978 |
| blackstone | 175 / 130 | 189 / 151 | 218 / 135 | 231 / 127 | 2,216 / 2,180 |
| gravel | 146 / 150 | 163 / 154 | 149 / 155 | 156 / 145 | 29 / 27 |
| soul sand | 62 / 25 | 0 / 0 | 0 / 0 | 1,776 / 1,402 | 0.7 / 0 |
| bone block (fossils) | 0 / 0 | 0 / 0 | 0 / 0 | 1.8 / 2.8 → 2.6 | 0 / 0 |
| fire | 1.8 / 2.0 | 0.1 / 0 | 0 / 0 | soul fire 1.2 / ~0.5 | 0 / 0 |
| lava above y 31 | **12 / 0** | **9 / 1.2** | **16 / 1.3** | **12 / 0.1** | 58 / 76 |

Ancient debris by height:
- **Vanilla:** a triangle on y 8..24 peaking at 16, plus about a fifth of the debris spread over 25..119, with a bump just under the roof.
- **bareiron before GAPS:** only y 8..24, flat, and every block was a lone single.
- **bareiron after GAPS:** a triangle peaking at 16, 21% above y 24 with the same bump under the roof, and a two-block vein one time in four (vanilla's veins have size 3 and 2).

## Structures

| | vanilla 1.21.8 | bareiron |
|---|---|---|
| fortress / bastion placement | `nether_complexes`: random_spread 27/4, salt 30084232, fortress 2 : bastion 3, a bastion in basalt deltas gives way to a fortress | the same algorithm: 0.51 fortresses + 0.50 bastions per 27x27-chunk region (1.01 starts per region, as expected) |
| fortress and bastion layouts | jigsaw / piece generators | vanilla's own algorithms and templates (nether_fortress.c, nether_bastion.c) |
| Nether ruined portals | `ruined_portals` set (spacing 40, separation 15), `ruined_portal_nether` in every Nether biome: about one per 640x640 blocks, with a chest | **missing** |
| nether fossils | `nether_fossils` set (spacing 2, separation 1), soul sand valleys only, 14 bone-block templates | present: smaller procedural ribs, but similar bone per chunk (2.6 vs 1.8) |
| lava lakes | none in the Nether (the lava sea at y <= 31 is terrain) | the same |

## Basalt deltas

Vanilla's features are delta (lava pools with magma rims), small and large basalt columns, basalt and blackstone blobs, spring_delta (lava falls), ore_magma, doubled quartz and gold, and debris.

bareiron has:
- lava pools with magma rims;
- column fields (on floors and in the lava sea) and hanging columns;
- the basalt/blackstone surface selector and blobs.

Basalt, blackstone, gravel and lava above y 31 all match vanilla within about 20%. Magma, quartz and gold were 2x to 7x low. bareiron skipped ore_magma in the deltas, and the doubled ore tries landed on very little netherrack. GAPS fixes all three.

## Mismatches a speedrunner would see

1. **Lava falls are missing** (spring_open, spring_delta, spring_lava). Vanilla has 9 to 16 blocks of lava above the sea per chunk outside the deltas. bareiron has about 1. This is the most visible remaining difference: vanilla walls drip lava columns. **Not fixed.** Generated lava never flows here, so a fall would have to be generated as a finished flowing column (source in the wall, falling column, a floor spread up to 7 blocks). That spread crosses columns, so it would need a new cell feature. It would also have to stay consistent with the fluid simulation when a player disturbs it (which costs block changes, and so RAM). Option: about 2-3 KB of flash, 0 static RAM, plus a stability review of fluid ticks on generated falls.
2. **Closed springs** (spring_closed: 16 tries a chunk, a lava source sealed in netherrack) are missing. Vanilla miners break into hidden lava. **Not fixed.** A sealed source needs the solidity of its four horizontal neighbours, which the column-local generator doesn't have. Placing one blind would put still lava faces in cave walls.
3. **Nether ruined portals** are missing (about one per 640x640 blocks). **Not fixed.** Option: port worldstruct.c's procedural Overworld ruined portal (blackstone in place of stone bricks, the vanilla Nether placement at y 32-100 on a floor) with its natural chest. About 1-1.5 KB of flash, 0 static RAM.
4. **Ancient debris: fixed.** It was always a lone block, only at y 8-24, flat. It now follows vanilla's two veins: a triangle peaking at y 16, small veins up to y 119, and two-block clusters. That matters for bed and TNT strip mining.
5. **Basalt deltas: fixed.** Magma was 5.5 a chunk (vanilla 40), quartz 19 (39), gold 6.8 (13).
6. **Soul sand valleys: fixed.** They had 6x vanilla's glowstone (3.0 vs 0.5) and 2.5x its basalt pillars (51 vs 20).
7. **Soul sand along the wastes' lava shores** is about 40% of vanilla's (25 vs 62). **Not changed:** it's noise-driven and one sample area isn't enough to retune it.
8. **Fossils** have the right amount of bone but simpler shapes than vanilla's 14 templates. **Not changed.**

## What GAPS.patch changes (src/worldgen_nether.c only)

- **Ancient debris.** Two veins a chunk are worked out in `setupColumn` from a per-chunk hash:
  - large: y 8 + U(0..8) + U(0..8), a block plus a neighbour one time in 4;
  - small: y U(8..119), a block, three chunks in four.
  - Never next to air (vanilla's discard_chance_on_air_exposure 1.0). Vein centers stay a block inside the chunk, so the generator stays column-local.
- **Deltas:** ore_magma in a fifth of the rock cells at y 27-36. Quartz tries 110 → 230 and gold 40 → 77 out of 1024.
- **Soul sand valley cells:** basalt pillars at 100/1024 (was 250), fossils unchanged at 60/1024, glowstone at 2/1024 (was 10).
- **Cost:** +280 B of flash, 0 B of static RAM. NColumn, which lives on the stack, grows by 3 bytes.

**Existing worlds:** these are terrain changes. In a live world's Nether, natural debris, magma, ores and soul sand valley pillars move or disappear in already-generated areas. Player block changes stay where they are. New areas are unaffected.
