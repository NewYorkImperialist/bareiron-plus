# bareiron+ faithfulness audit (2026-11-26) and release plan

Four audits compared the code with vanilla 1.21.8. They used the data in `notchian/generated` and the vanilla server jar's bytecode, and confirmed many findings with bot scenarios. The full reports, harnesses and logs were kept locally, not in this repo. Line numbers refer to the tree as of release-9.

**RAM cost:** every fix costs 0 B unless a number is given.

## Release 10: data loss, protocol, the most glaring differences

### A. Inventory, containers, data loss

**A1. Breaking a chest destroys its contents. Breaking it while someone has it open corrupts the world.**
- `storeBlockChange` frees the 14 item entries (procedures.c:780-784).
- `handlePlayerAction` (1485-1498) gives back only the chest itself.
- Anyone viewing the chest keeps a pointer in `craft_items` with flag 0x80 (procedures.c:1573-1575). Their next click writes into whatever entries are reused (packets.c:952-960), and that gets saved to flash.
- Fix:
  - give every slot to the breaker;
  - for every viewer, clear 0x80 and send Close Container (0x11).

**A2. Q (drop) re-syncs from the wrong memory** (packets.c:913-917).
- Chest slots map to 41+slot, past `inventory_items[41]`.
- The crafting result maps to 255, which reads about 510 B past the array: another player's data.
- Writes at index 255 are unguarded.
- Fix: resolve the slot the same way the main click loop does, and bounds-check every index.

**A3. Eating, then switching hotbar slots, destroys the newly held item.**
- `handlePlayerEating(false)` consumes the held item even when it isn't food (procedures.c:1246-1290).
- Fix: return early unless the held item is food.
- Also clear the eating flag 0x10, sprinting and sneaking in `reservePlayerData` (procedures.c:193-208).
- The slot-change side is C11.

**A4. The off hand loses items.**
- `givePlayerItem` (procedures.c:444-461) returns 1 if the first matching stack is in slot 36-40, so the item is lost even when there's room.
- Fix: use vanilla's order:
  1. existing stacks: selected slot, off hand, hotbar, then main inventory;
  2. then empty slots: hotbar, then main inventory.
- Never use the armor slots. Split by stack size, and return the leftover.
- Callers ignore the return value: decide what happens to the leftover.

**A5. The off hand can't be used.**
- `handlePlayerUseItem` always uses the hotbar slot (procedures.c:1530-1531), and `cs_useItem` ignores hand 1 except for shields (packets.c:842-847).
- Fix: pass the hand through, using slot 40 for hand 1. That covers placing torches and blocks and eating from the off hand.
- The eating code must remember which hand it uses: store it in a free `combat.flags` bit (0x20-0x80 are free).

**A6. Crafting-grid, furnace and cursor items are deleted.**
- Dimension change: `spawnPlayer` zeroes `craft_items` (procedures.c:566-572), and `switchDimension` calls it for everyone (dimension.c:294-297).
- Disconnect and rejoin: `reservePlayerData` zeroes the cursor (procedures.c:199).
- Fix: return the grid and cursor to the inventory first, unless 0x80 (chest open) is set:
  - in `switchDimension` before `spawnPlayer`;
  - in `handlePlayerDisconnect` (procedures.c:267-297), without sending packets.
- `handlePlayerDeath` already does this for keepinv (2203-2209).

**A7. Furnace output overflows.** `*output_count += exchange` has no cap (crafting.c:446), and the uint8 wraps at 256. Fix: cap at 64.

**A8. Placing at y≥256 in the Overworld lands at y−256.** y is a uint8 and there's no bound (procedures.c:1648-1670). Fix: reject y<0 or y>255 in the place and break handlers.

**A9. Chest item entries are drawn as phantom blocks near Y 0-5.**
- worldgen.c:534, worldgen_nether.c:1122 and packets.c:520 (`sectionHasBlockChanges`) skip the chest entry but not its 14 item entries.
- Fix: skip 14 entries after a chest.

**A10. Stack sizes.**
- `getItemStackSize` (procedures.c:1108-1161) is missing ender pearls (16) and armor (1).
- `givePlayerItem` lets a slot go past its maximum.

**A11. Blocks placed on a snow layer or short grass float one block up** (procedures.c:1648-1656). Fix: place into the clicked block when it's replaceable (snow layer, short grass, dead bush, fire).

**A12. The snowball recipe gives 3 snow blocks** (crafting.c:191; vanilla gives 1).
- Also, stone or snow block over two sticks shows a result with no item set (crafting.c:118-170, packets.c:933).

### B. Combat

**B1. Axes, pickaxes and shovels hit for 1.**
- Only swords are scaled (procedures.c:2243-2249), and `cs_interact` passes 1 (packets.c:1739).
- Fix: a `switch` returning `{damage, attack_speed}` for every tool, using the values in items.json `attribute_modifiers`.

**B2. Attack cooldown.**
- The cooldown is a flat 0.6-0.7 s for every item, and clicks before it ends are dropped (procedures.c:2240, 2477).
- Vanilla:
  - the cooldown comes from the item's attack_speed (fist 0.25 s, sword 0.625 s, pickaxe 0.83 s, axe 1.0-1.25 s);
  - an early hit still lands, scaled by 0.2 + 0.8·charge², and restarts the timer.
- Fix:
  - compute the charge from `flagval_8` / the item's cooldown;
  - send attack_speed with `sc_updateAttribute` (attribute registry id; check registries.json) whenever the held item changes, so the client's indicator matches.

**B3. Armor.**
- The old formula (`damage*(256-10*def)/256`, rounded down) applies to every damage type (procedures.c:2287-2293).
- Vanilla: damage × (1 − clamp(armor − damage/(2 + toughness/4), armor/5, 20)/25).
- Fall, on_fire, out_of_world, drown, starve and in_wall bypass armor (`tags/damage_type/bypasses_armor.json`).
- Fix:
  - use vanilla's formula with toughness;
  - round randomly (floor, plus 1 if rand < fraction), or carry fractions like COMBAT_HALF_HP;
  - send the armor (and armor_toughness) attribute so the armor bar shows.

**B4. No player invulnerability frames.**
- Several mobs hit in the same tick (procedures.c:2266-2352, 2662-2688), and a blaze volley lands all 3 fireballs.
- Vanilla: 10 ticks; inside that window only a hit larger than the previous one does the difference.
- Cost: about 32 B (per-player timer and last damage).

**B5. Missing mob drops** (procedures.c:2389-2392, 1910).
- Cows: leather 0-2. Chickens: feather 0-2. Killed sheep: 1 wool.
- Shearing gives 1-3 wool (currently 1-2).

**B6. Death messages and death presentation.**
- "was slain by a mob" should name the mob. "shot by a Skeleton" and "fireballed by a Blaze" shouldn't have "a" (procedures.c:2318-2328).
- "fell from a high place" should apply when damage ≥ 3; it currently requires > 8 (2305).
- Send player_combat_kill (0x3D) so the death screen shows the cause.
- Send health 0 in entity data (index 9) so other players see the dead player fall over (procedures.c:2429).

### C. Survival, how players see each other, mining

**C1. Fast landings in shallow water take full fall damage** (main.c:254-266).
- The water check and the damage use the previous packet's y.
- Fix: check the new feet block and compute from the new y.

**C2. Lava and fire never set players on fire.**
- Fix: in the lava tick call `setPlayerOnFire(p, 15)` (procedures.c:2504-2508). In the fire tick call `(p, 8)` (portal.c:759-763).
- Skip the burn tick while still standing in lava.
- `player_fire[]` already exists.

**C3. The Tab list is empty.**
- `sc_playerInfoUpdateAddPlayer` sends action 0x01 only (packets.c:1194-1211).
- Fix: send 0x01|0x04|0x08 (gamemode 0, listed=true).
- Removing players on leave belongs to whoever owns `handlePlayerDisconnect` (A6): add `sc_playerInfoRemove` (0x3E) there.

**C4. Equipment is invisible.** Set Equipment (packets.c:1925) is only sent for skeleton bows.
- Broadcast main hand, off hand and 4 armor slots:
  - on join, and to anyone who spawns this player;
  - on slot change, F-swap, armor equip and inventory close.
- C11 covers the slot-change part.

**C5. `!tp` deals fall damage.** packets.c:1617-1624 doesn't reset `grounded_y`. Fix: set it to the target's y.

**C6. `!day` and `!night` kick friends who are logging in** (packets.c:1584-1590). Fix: send only to `isInPlayState` clients.

**C7. Other players appear 1 block off at x≤0 or z≤0** (packets.c:1274-1276 uses −0.5). Fix: always add +0.5.

**C8. Tool tiers aren't enforced.**
- Server: `getMiningResult` (procedures.c:879-949) only checks 3 groups. Add per-block tool and tier rules:
  - tiers: hand 0, wood/gold 1, stone 2, iron 3, diamond/netherite 4;
  - required tool from tags/block/mineable/* and tier from needs_{stone,iron,diamond}_tool;
  - this covers obsidian, crying obsidian, ancient debris, iron/gold/diamond blocks, the netherrack family and nether bricks.
- Client: build_registries.js (509-595) must send the `incorrect_for_{wooden,stone,iron,gold,diamond,netherite}_tool` block tags. Without them, every pickaxe counts as correct on the client.

**C9. Nether plants can't be broken.**
- `isInstantlyMined` (procedures.c:979-1008) lacks fungi, roots, nether sprouts, weeping/twisting vines and their `_plant` variants, nether wart, and red/brown mushrooms.

**C10. Wrong drops** (build_registries.js `blockToItemOverrides` and `getMiningResult`; compare with loot_table/blocks):
- short grass: nothing, or 12.5% wheat seeds;
- glass: nothing;
- ice: nothing, and it turns to water;
- glowstone: 2-4 dust;
- snow block: needs a shovel, drops 4 snowballs;
- nether sprouts: shears only;
- copper, redstone and nether gold ore counts;
- leaves sapling chance: 5%.

**C11. `cs_setHeldItem`** (packets.c:1137-1150) should clear the eating flag 0x10 and broadcast Set Equipment (C4). The attack_speed attribute from B2 also lives here. C owns this function. B adds the attribute call through a function C calls, `onHeldItemChanged(player)`, which C defines with a stub hook that B fills in.

### E. Protocol
- **E1.** Packets of 32768 bytes or more must go out compressed: wrap them in a zlib stored block inside the framing layer (tools.c `send_all`). Velocity rejects anything uncompressed above the threshold. The VM currently runs with `-Dvelocity.skip-uncompressed-packet-size-validation=true` as a workaround.
- **E2.** 4-bit per-section palettes when a section has 16 or fewer distinct blocks: chunks about half the size. Nether chunks are currently about 38 KB.
- **E3.** A longer send timeout than 15 s, so a slow link loads slowly instead of disconnecting.

### Done by the main session (finished and tested 2026-11-26 15:30)
Tests: scenario_commands.py (32 checks, including the restart into a new seed and the restore), the same flow through the local Velocity harness, waterfall/lava layouts identical to before, 0 floating Nether lava over 875 chunks, all 5 C harnesses, smoke, the flight and tool-breaking scenarios.
- Slash commands with client-side autocomplete, generated by `build_commands.js` into src/command_data.c (Declare Commands for owners and for everyone; 4-byte FNV-1a fingerprints of the 1,416 item names, 5.7 KB of flash). Vanilla `/give <targets> <item> [count]` (`@s @p @a @e @r` or a name; `!give obsidian 10` still gives to yourself). `/locate structure fortress|bastion_remnant`. Every `!` command also works as `/`.
- `/newworld [seed]` and `/restoreworld` (confirm by repeating within 10 s; one backup world kept as *.prev, made by renaming files; restarts via a play Disconnect with a reason, then esp_restart). `/seed`. The seed is read from seed.bin at boot (mountStorage now runs before seeding).
- Fluid updates use a breadth-first queue (128 entries on the stack, 1 KB, with stale-entry skipping and de-duplication) instead of recursion. One water bucket went 35 levels deep (3.4 KB of stack, more than the ~3 KB spare). Falls loop. A fluid can't wrap below y 0.
- Basalt delta pools only on solid ground (floating lava went from 89 to 0 over 875 chunks).
- `!tp` resets fall height; `!day`/`!night` only reach players in play state.
- Integration, all tests (including the local Velocity harness), flashing.

## Release 11: mob behavior and polish
- **Mob spawning:** separate caps (animals about 6); a hostile can evict a far animal; despawn beyond 128 blocks; no hostile spawns near light (torches in `block_changes`) or without sky by day.
- **Mob behavior:**
  - gravity: mobs fall instead of floating;
  - zombies and skeletons burn only with sky access and not in water, 8 s at 1 HP/s with the fire flag shown;
  - blaze rhythm 8.9 s / range 48; skeleton 3 s;
  - endermen don't teleport on melee hits, but do on a close stare;
  - follow range 35 with line of sight;
  - turn toward their target;
  - avoid water and lava.
- **Sounds:** mob ambient sounds, footsteps, player attack sounds, and block break particles/sounds for others (level_event 2001; block_destruction).
- **Chests:** lid animation and open/close sounds (block_event plus sounds 306/304).
- **Hunger:** vanilla exhaustion (sprint, jump, attack, damage, mining) and saturation capped at the food level. Regen at 0.5 s with full food, otherwise 4 s. Starvation on Easy down to 10 HP. Food values (porkchop saturation 1.8, rotten flesh 0.8).
- **Hazards:**
  - cactus only on contact, 1 HP per 0.5 s;
  - magma 1 HP unless sneaking;
  - drowning and air bubbles (16 B).
- **Fall damage:** count the jump apex; reset on climbable vines; add the `minecraft:climbable` tag.
- **Blocks and inventory:**
  - wall torches (4 palette entries via paletteSubstitutions);
  - pick block (0x23);
  - shift-click crafting repeats the craft.
- **Furnaces:** real cook times (option A: per-window progress, 64 B; option B: furnaces stored in the world like chests). Fuel and input tags (logs_that_burn, saplings, Update Recipes `furnace_input`).
- **Recipes:** gold nuggets → ingot, blaze rod → powder, planks from oak wood and stems, blackstone tools and furnace.
- **Terrain:**
  - ores as clusters on more Y levels, hashed from world x,z;
  - stone, not cobblestone, as the fallback;
  - lava pools and cave lava below about y 14 (iron and lava are currently 3-5× scarcer than vanilla).
- **Lighting:** sky light from the top opaque block of each column; light-emitting block changes re-sent like torches. Lighting currently resets whenever a chunk is resent.
- **Smaller fixes:**
  - per-cell biomes;
  - a day counter and saved time (2 B);
  - world spawn respects builds;
  - player count in the status JSON;
  - sword sweep;
  - sprint knockback;
  - shield push-back and arrow deflection;
  - mob invulnerability frames (16 B);
  - endermen in the End.
- **Skins** (later): Velocity forwarding plus textures saved to flash per player (0 B RAM if streamed from flash).

## Accepted (intended)
- Spawning only on chunk crossings.
- Arrows vanish after 2 s.
- No breeding or wool regrowth.
- Sand and gravel above a dug block go straight to the inventory.
- The furnace is per player and returns its contents when closed.
- The recipe book is empty.
- Items vanish when the inventory is full.
- Respawn at the group's Nether/End arrival point.
- No XP.
- Default skins.
- Portal travel, Nether layout, the End island and chunk completeness were verified correct.
