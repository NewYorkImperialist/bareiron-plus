const fs = require("fs/promises");
const path = require("path");

// Overrides for block-to-item conversion (what mining a block gives, B_to_I)
// Blocks not listed here give their own item, if they have one.
// A value of null means the block gives nothing.
// These follow loot_table/blocks without silk touch; counts, chances and
// tool conditions are in getMiningResult and getMiningCount (procedures.c).
const blockToItemOverrides = {
  "grass_block": "dirt",
  "snowy_grass_block": "dirt",
  "podzol": "dirt",
  "mycelium": "dirt",
  "farmland": "dirt",
  "stone": "cobblestone",
  "diamond_ore": "diamond",
  "gold_ore": "raw_gold",
  "redstone_ore": "redstone",
  "iron_ore": "raw_iron",
  "coal_ore": "coal",
  "copper_ore": "raw_copper",
  "lapis_ore": "lapis_lazuli",
  "emerald_ore": "emerald",
  "snow": "snowball",
  "snow_block": "snowball",
  "clay": "clay_ball",
  "glowstone": "glowstone_dust",
  "melon": "melon_slice",
  "bookshelf": "book",
  "ender_chest": "obsidian",
  "dead_bush": "stick",
  "nether_gold_ore": "gold_nugget",
  "nether_quartz_ore": "quartz",
  "crimson_nylium": "netherrack",
  "warped_nylium": "netherrack",
  "weeping_vines_plant": "weeping_vines",
  "twisting_vines_plant": "twisting_vines",
  "brown_mushroom_block": "brown_mushroom",
  "red_mushroom_block": "red_mushroom",
  "mushroom_stem": null,
  "glass": null,
  "glass_pane": null,
  "glass_pane_ew": null,
  "glass_pane_ns": null,
  ...Object.fromEntries([0, 1, 2, 3, 4, 6, 7, 8, 9, 11, 12, 13, 14, 15].map(m => ["glass_pane_m" + m, null])),
  "dirt_path": "dirt",
  "potted_poppy": "flower_pot",
  "ice": null,
  "cake": null,
  "spawner": null,
  // Unbreakable in survival, and without a loot table
  "bedrock": null,
  "end_portal_frame": null,
  "end_portal_frame_eye": null,
  // Overworld structures (ow_blocks.py additions)
  "carrots": "carrot",
  "potatoes": "potato",
  "beetroots": "beetroot_seeds",
  "melon_stem": "melon_seeds",
  "pumpkin_stem": "pumpkin_seeds",
  "tall_grass": null,
  "large_fern": null,
  "wall_torch": "torch",
  "spruce_wall_sign": "spruce_sign",
  "brown_wall_banner": "brown_banner",
  "water_cauldron": "cauldron",
  "potted_cactus": "flower_pot",
  "potted_dead_bush": "flower_pot",
  "potted_dandelion": "flower_pot",
  "potted_spruce_sapling": "flower_pot",
  "campfire": "charcoal",
  "packed_ice": null,
  "blue_ice": null,
  "white_stained_glass_pane": null,
  "yellow_stained_glass_pane": null,
  "orange_stained_glass_pane": null,
  "command_block": null,
  "barrier": null,
  "light": null
};

/**
 * The block palette. A block's index in this list is its B_ ID (block_t,
 * 16 bits), and the world is saved to flash as raw B_ IDs. This list is therefore
 * frozen: never reorder, insert or remove entries, or saved blocks will
 * turn into other blocks.
 *
 * It is the palette that the old whitelist + registry order algorithm
 * built from the 1.21.8 data, when IDs were 8 bits. New blocks get IDs
 * from 256 on in `appendedPalette`, or take over unused filler entries
 * through `paletteSubstitutions`; this list itself stays as it is.
 *
 * Names refer to a block's default state, unless listed in `blockVariants`.
 */
const frozenPalette = [
  /*   0 */ "air", "water", "water_1", "water_2", "water_3", "water_4",
  /*   6 */ "water_5", "water_6", "water_7", "lava", "lava_2", "lava_4",
  /*  12 */ "lava_6", "snowy_grass_block", "mud", "moss_carpet", "oak_slab", "stone_slab",
  /*  18 */ "cobblestone_slab", "composter", "coal_block", "copper_ore", "copper_block", "stone",
  /*  24 */ "granite", "polished_granite", "diorite", "polished_diorite", "andesite", "polished_andesite",
  /*  30 */ "grass_block", "dirt", "coarse_dirt", "podzol", "cobblestone", "oak_planks",
  /*  36 */ "oak_sapling", "bedrock", "sand", "suspicious_sand", "red_sand", "gravel",
  /*  42 */ "suspicious_gravel", "gold_ore", "iron_ore", "coal_ore", "nether_gold_ore", "oak_log",
  /*  48 */ "stripped_oak_log", "oak_wood", "stripped_oak_wood", "oak_leaves", "azalea_leaves", "flowering_azalea_leaves",
  /*  54 */ "sponge", "wet_sponge", "glass", "lapis_ore", "lapis_block", "dispenser",
  /*  60 */ "sandstone", "chiseled_sandstone", "cut_sandstone", "note_block", "white_bed", "orange_bed",
  /*  66 */ "magenta_bed", "light_blue_bed", "yellow_bed", "lime_bed", "pink_bed", "gray_bed",
  /*  72 */ "light_gray_bed", "cyan_bed", "purple_bed", "blue_bed", "brown_bed", "green_bed",
  /*  78 */ "red_bed", "black_bed", "powered_rail", "detector_rail", "sticky_piston", "cobweb",
  /*  84 */ "short_grass", "fern", "dead_bush", "bush", "short_dry_grass", "tall_dry_grass",
  /*  90 */ "seagrass", "piston", "white_wool", "orange_wool", "magenta_wool", "light_blue_wool",
  /*  96 */ "yellow_wool", "lime_wool", "pink_wool", "gray_wool", "light_gray_wool", "cyan_wool",
  /* 102 */ "purple_wool", "blue_wool", "brown_wool", "green_wool", "red_wool", "black_wool",
  /* 108 */ "dandelion", "torchflower", "poppy", "blue_orchid", "allium", "azure_bluet",
  /* 114 */ "red_tulip", "orange_tulip", "white_tulip", "pink_tulip", "oxeye_daisy", "cornflower",
  /* 120 */ "wither_rose", "lily_of_the_valley", "brown_mushroom", "red_mushroom", "gold_block", "iron_block",
  /* 126 */ "bricks", "tnt", "bookshelf", "chiseled_bookshelf", "mossy_cobblestone", "obsidian",
  /* 132 */ "torch", "spawner", "creaking_heart", "oak_stairs", "chest", "diamond_ore",
  /* 138 */ "diamond_block", "crafting_table", "wheat", "farmland", "furnace", "oak_sign",
  /* 144 */ "oak_door", "ladder", "rail", "cobblestone_stairs", "oak_hanging_sign", "lever",
  /* 150 */ "stone_pressure_plate", "iron_door", "oak_pressure_plate", "redstone_ore", "redstone_torch", "stone_button",
  /* 156 */ "snow", "ice", "snow_block", "cactus", "cactus_flower", "clay",
  /* 162 */ "sugar_cane", "jukebox", "oak_fence", "netherrack", "soul_sand", "soul_soil",
  /* 168 */ "basalt", "polished_basalt", "soul_torch", "glowstone", "carved_pumpkin", "jack_o_lantern",
  /* 174 */ "cake", "repeater", "oak_trapdoor", "stone_bricks", "mossy_stone_bricks", "cracked_stone_bricks",
  /* 180 */ "chiseled_stone_bricks", "packed_mud", "mud_bricks", "brown_mushroom_block", "red_mushroom_block", "mushroom_stem",
  /* 186 */ "iron_bars", "chain", "glass_pane", "pumpkin", "melon", "vine",
  /* 192 */ "glow_lichen", "resin_clump", "oak_fence_gate", "brick_stairs", "stone_brick_stairs", "mud_brick_stairs",
  /* 198 */ "mycelium", "lily_pad", "resin_block", "resin_bricks", "resin_brick_stairs", "resin_brick_slab",
  /* 204 */ "resin_brick_wall", "chiseled_resin_bricks", "nether_bricks", "nether_brick_fence", "nether_brick_stairs", "nether_wart",
  /* 210 */ "enchanting_table", "brewing_stand", "cauldron", "end_portal_frame", "end_stone", "dragon_egg",
  /* 216 */ "redstone_lamp", "sandstone_stairs", "emerald_ore", "ender_chest", "tripwire_hook", "emerald_block",
  /* 222 */ "command_block", "beacon", "cobblestone_wall", "mossy_cobblestone_wall", "flower_pot", "oak_button",
  /* 228 */ "skeleton_skull", "wither_skeleton_skull", "anvil", "chipped_anvil", "damaged_anvil", "trapped_chest",
  /* 234 */ "light_weighted_pressure_plate", "heavy_weighted_pressure_plate", "comparator", "daylight_detector", "redstone_block", "nether_quartz_ore",
  /* 240 */ "hopper", "quartz_block", "chiseled_quartz_block", "quartz_pillar", "quartz_stairs", "activator_rail",
  /* 246 */ "dropper", "slime_block", "barrier", "light", "iron_trapdoor", "prismarine",
  /* 252 */ "prismarine_bricks", "dark_prismarine", "prismarine_stairs", "prismarine_brick_stairs"
];

/**
 * Filler entries reused for new blocks, as { old name: new name }.
 * The new block takes over the old block's B_ ID.
 *
 * Only reuse an entry if the old block can't be in a saved world:
 * bareiron never generates it (worldgen.c, structures.c), its item can't
 * be obtained (mining drops, crafting.c, smelting, mob drops), and no code
 * uses its B_ name. The owner-only "!give" command can hand out any item,
 * so prefer blocks that nobody would ask for.
 *
 * (Entry 255 used to be off limits, when 0xFF marked an empty block
 * change. Empty entries are now B_NONE, 0xFFFF.)
 */
const paletteSubstitutions = {
  // Archaeology (39, 42)
  "suspicious_sand": "blackstone",
  "suspicious_gravel": "gilded_blackstone",
  // Lush caves (52, 53) and ocean monuments (54, 55)
  "azalea_leaves": "nether_wart_block",
  "flowering_azalea_leaves": "warped_wart_block",
  "sponge": "shroomlight",
  "wet_sponge": "bone_block",
  // Dyed beds other than white and red (65 to 77, 79).
  // Each bed head comes right after its foot, e.g. B_white_bed_head == B_white_bed + 1
  "orange_bed": "white_bed_head",
  "magenta_bed": "nether_portal",
  "light_blue_bed": "nether_portal_z",
  "yellow_bed": "end_portal",
  "lime_bed": "end_portal_frame_eye",
  "pink_bed": "fire",
  "gray_bed": "soul_fire",
  "light_gray_bed": "crying_obsidian",
  "cyan_bed": "magma_block",
  "purple_bed": "crimson_nylium",
  "blue_bed": "warped_nylium",
  "brown_bed": "crimson_stem",
  "green_bed": "warped_stem",
  "black_bed": "red_bed_head",
  // Chiseled bookshelf (129) and the pale garden (134, 193, 200 to 205)
  "chiseled_bookshelf": "end_stone_bricks",
  "creaking_heart": "ancient_debris",
  "resin_clump": "nether_sprouts",
  "resin_block": "crimson_fungus",
  "resin_bricks": "warped_fungus",
  "resin_brick_stairs": "crimson_roots",
  "resin_brick_slab": "warped_roots",
  "resin_brick_wall": "weeping_vines",
  "chiseled_resin_bricks": "weeping_vines_plant",
  // Ocean monuments (251 to 254)
  "prismarine": "polished_blackstone_bricks",
  "prismarine_bricks": "cracked_polished_blackstone_bricks",
  "dark_prismarine": "twisting_vines",
  "prismarine_stairs": "twisting_vines_plant",
  // Dyed wool other than white (99 to 104): End portal frames facing the
  // other three ways, with and without an eye (stronghold portal rooms)
  "gray_wool": "end_portal_frame_south",
  "light_gray_wool": "end_portal_frame_west",
  "cyan_wool": "end_portal_frame_east",
  "purple_wool": "end_portal_frame_eye_south",
  "blue_wool": "end_portal_frame_eye_west",
  "brown_wool": "end_portal_frame_eye_east",
  // Villages (worldstruct.c): the other dyed wools (94 to 98, 105 to 107),
  // red sand (badlands), stripped oak (no axe stripping), note blocks,
  // pistons, hanging signs, iron doors, jukeboxes, trapdoors, packed mud,
  // fence gates, mycelium (mushroom fields) and skeleton skulls. None of
  // these were generated, craftable, dropped or named in the code. The
  // glass pane (188) keeps its block but gets a state that joins east-west.
  "magenta_wool": "oak_door_upper",
  "light_blue_wool": "oak_door_east",
  "yellow_wool": "oak_door_east_upper",
  "lime_wool": "oak_door_open",
  "pink_wool": "oak_door_open_upper",
  "green_wool": "oak_door_east_open",
  "red_wool": "oak_door_east_open_upper",
  "black_wool": "oak_stairs_south",
  "red_sand": "dirt_path",
  "stripped_oak_log": "spruce_log",
  "stripped_oak_wood": "spruce_planks",
  "note_block": "bell",
  "sticky_piston": "spruce_stairs",
  "piston": "spruce_stairs_south",
  "oak_hanging_sign": "acacia_planks",
  "iron_door": "acacia_log",
  "jukebox": "acacia_stairs",
  "oak_trapdoor": "acacia_stairs_south",
  "packed_mud": "smooth_sandstone",
  "glass_pane": "glass_pane_ew",
  "oak_fence_gate": "glass_pane_ns",
  "mycelium": "hay_block",
  "skeleton_skull": "potted_poppy",
  // Blocks nothing generates, crafts or drops: the odd lava levels, for lava
  // flowing in the Nether (one level per block there, two elsewhere)
  "command_block": "lava_1",
  "beacon": "lava_3",
  "trapped_chest": "lava_5",
  "redstone_lamp": "lava_7"
};

/**
 * Palette names that stand for a block state other than the default one.
 * The properties are applied on top of the base block's default state,
 * and must select exactly one state from the block report.
 */
const blockVariants = {
  "snowy_grass_block": { base: "grass_block", properties: { snowy: "true" } },
  "nether_portal_z": { base: "nether_portal", properties: { axis: "z" } },
  "end_portal_frame_eye": { base: "end_portal_frame", properties: { eye: "true" } },
  "end_portal_frame_south": { base: "end_portal_frame", properties: { facing: "south" } },
  "end_portal_frame_west": { base: "end_portal_frame", properties: { facing: "west" } },
  "end_portal_frame_east": { base: "end_portal_frame", properties: { facing: "east" } },
  "end_portal_frame_eye_south": { base: "end_portal_frame", properties: { eye: "true", facing: "south" } },
  "end_portal_frame_eye_west": { base: "end_portal_frame", properties: { eye: "true", facing: "west" } },
  "end_portal_frame_eye_east": { base: "end_portal_frame", properties: { eye: "true", facing: "east" } },
  "white_bed_head": { base: "white_bed", properties: { part: "head" } },
  "red_bed_head": { base: "red_bed", properties: { part: "head" } },
  // Village doors: both halves, facing north (B_oak_door is the closed
  // lower half) or east, closed or open
  "oak_door_upper": { base: "oak_door", properties: { half: "upper" } },
  "oak_door_east": { base: "oak_door", properties: { facing: "east" } },
  "oak_door_east_upper": { base: "oak_door", properties: { facing: "east", half: "upper" } },
  "oak_door_open": { base: "oak_door", properties: { open: "true" } },
  "oak_door_open_upper": { base: "oak_door", properties: { open: "true", half: "upper" } },
  "oak_door_east_open": { base: "oak_door", properties: { facing: "east", open: "true" } },
  "oak_door_east_open_upper": { base: "oak_door", properties: { facing: "east", open: "true", half: "upper" } },
  // Roofs: stairs facing north (the default) and south
  "oak_stairs_south": { base: "oak_stairs", properties: { facing: "south" } },
  "spruce_stairs_south": { base: "spruce_stairs", properties: { facing: "south" } },
  "acacia_stairs_south": { base: "acacia_stairs", properties: { facing: "south" } },
  // Window panes joined along the wall they're in
  "glass_pane_ew": { base: "glass_pane", properties: { east: "true", west: "true" } },
  "glass_pane_ns": { base: "glass_pane", properties: { north: "true", south: "true" } }
};
/**
 * New blocks, with IDs from 256 on in this order. Only append: like the
 * frozen palette, these IDs are saved to flash.
 */
const appendedPalette = [
  // Nether structures (src/nether_bastion.c, src/nether_fortress.c):
  // the states vanilla's bastion templates and fortress pieces place
  "smooth_quartz", "chiseled_polished_blackstone", "lantern_hanging",
  "polished_blackstone_brick_stairs_s_outer_left",
  "polished_blackstone_brick_stairs_e",
  "polished_blackstone_brick_stairs_n_outer_right",
  "polished_blackstone_brick_stairs_s", "polished_blackstone_brick_stairs",
  "polished_blackstone_brick_stairs_w_outer_left",
  "polished_blackstone_brick_stairs_w",
  "polished_blackstone_brick_stairs_n_outer_left", "smooth_quartz_slab_top",
  "smooth_quartz_slab", "blackstone_stairs", "blackstone_slab_top",
  "blackstone_slab", "polished_blackstone_brick_stairs_w_top",
  "blackstone_wall_nt", "blackstone_wall_sl", "blackstone_wall_nlsl_noup",
  "lantern", "blackstone_wall", "blackstone_wall_nl", "blackstone_wall_st",
  "blackstone_wall_nlsl", "blackstone_wall_ntsl", "blackstone_stairs_s",
  "polished_blackstone_brick_stairs_s_inner_left",
  "polished_blackstone_brick_stairs_n_inner_left",
  "blackstone_wall_nlelslwl_noup", "blackstone_wall_elslwl",
  "blackstone_wall_nlelwl", "polished_blackstone_brick_stairs_e_top",
  "basalt_x", "polished_blackstone_brick_stairs_s_top",
  "blackstone_stairs_w", "polished_blackstone_brick_stairs_n_top",
  "blackstone_wall_wl", "nether_wart_3",
  "polished_blackstone_brick_stairs_e_outer_right",
  "polished_blackstone_brick_stairs_e_outer_left", "blackstone_stairs_e",
  "blackstone_wall_et", "blackstone_wall_elwl_noup", "blackstone_wall_el",
  "blackstone_wall_wt", "blackstone_wall_elwl", "blackstone_wall_etwl",
  "polished_blackstone_brick_stairs_w_inner_left",
  "polished_blackstone_brick_stairs_e_inner_left", "blackstone_wall_nlslwl",
  "blackstone_wall_nlelsl", "basalt_z",
  "polished_blackstone_brick_stairs_s_outer_right", "blackstone_wall_nlst",
  "polished_blackstone_brick_stairs_w_outer_right", "blackstone_wall_elwt",
  "nether_brick_stairs_e", "nether_brick_stairs_s", "nether_brick_stairs_w",
  "nether_brick_fence_m1", "nether_brick_fence_m2", "nether_brick_fence_m3",
  "nether_brick_fence_m4", "nether_brick_fence_m5", "nether_brick_fence_m6",
  "nether_brick_fence_m7", "nether_brick_fence_m8", "nether_brick_fence_m9",
  "nether_brick_fence_m10", "nether_brick_fence_m11",
  "nether_brick_fence_m12", "nether_brick_fence_m13",
  "nether_brick_fence_m14", "nether_brick_fence_m15",
  // Torches on a wall, pointing away from it (vanilla's wall_torch)
  "wall_torch", "wall_torch_south", "wall_torch_west", "wall_torch_east",
  // Glass panes and iron bars joined to their neighbors: _mN, where N has
  // bit 1 for north, 2 east, 4 south, 8 west. glass_pane_ns (5) and
  // glass_pane_ew (10) are in the frozen palette, and so is iron_bars (0).
  ...[0, 1, 2, 3, 4, 6, 7, 8, 9, 11, 12, 13, 14, 15].map(m => "glass_pane_m" + m),
  ...[1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15].map(m => "iron_bars_m" + m),
  // The halves of a double chest (facing north like every chest here).
  // Only ever sent to clients (sc_blockUpdate): saved chests are B_chest.
  "chest_left", "chest_right"
];
blockVariants["chest_left"] = { base: "chest", properties: { type: "left" } };
blockVariants["chest_right"] = { base: "chest", properties: { type: "right" } };
for (const [suffix, facing] of [["", "north"], ["_south", "south"], ["_west", "west"], ["_east", "east"]]) {
  if (suffix) blockVariants["wall_torch" + suffix] = { base: "wall_torch", properties: { facing } };
}
for (let m = 1; m < 16; m ++) {
  const sides = { north: `${!!(m & 1)}`, east: `${!!(m & 2)}`, south: `${!!(m & 4)}`, west: `${!!(m & 8)}` };
  if (m !== 5 && m !== 10) blockVariants["glass_pane_m" + m] = { base: "glass_pane", properties: sides };
  blockVariants["iron_bars_m" + m] = { base: "iron_bars", properties: sides };
}
blockVariants["glass_pane_m0"] = { base: "glass_pane", properties: {} };
blockVariants["lantern_hanging"] = { base: "lantern", properties: { hanging: "true" } };
blockVariants["polished_blackstone_brick_stairs_s_outer_left"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "south", half: "bottom", shape: "outer_left" } };
blockVariants["polished_blackstone_brick_stairs_e"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "east", half: "bottom", shape: "straight" } };
blockVariants["polished_blackstone_brick_stairs_n_outer_right"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "north", half: "bottom", shape: "outer_right" } };
blockVariants["polished_blackstone_brick_stairs_s"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "south", half: "bottom", shape: "straight" } };
blockVariants["polished_blackstone_brick_stairs_w_outer_left"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "west", half: "bottom", shape: "outer_left" } };
blockVariants["polished_blackstone_brick_stairs_w"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "west", half: "bottom", shape: "straight" } };
blockVariants["polished_blackstone_brick_stairs_n_outer_left"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "north", half: "bottom", shape: "outer_left" } };
blockVariants["smooth_quartz_slab_top"] = { base: "smooth_quartz_slab", properties: { type: "top" } };
blockVariants["blackstone_slab_top"] = { base: "blackstone_slab", properties: { type: "top" } };
blockVariants["polished_blackstone_brick_stairs_w_top"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "west", half: "top", shape: "straight" } };
blockVariants["blackstone_wall_nt"] = { base: "blackstone_wall", properties: { north: "tall", east: "none", south: "none", west: "none", up: "true" } };
blockVariants["blackstone_wall_sl"] = { base: "blackstone_wall", properties: { north: "none", east: "none", south: "low", west: "none", up: "true" } };
blockVariants["blackstone_wall_nlsl_noup"] = { base: "blackstone_wall", properties: { north: "low", east: "none", south: "low", west: "none", up: "false" } };
blockVariants["blackstone_wall_nl"] = { base: "blackstone_wall", properties: { north: "low", east: "none", south: "none", west: "none", up: "true" } };
blockVariants["blackstone_wall_st"] = { base: "blackstone_wall", properties: { north: "none", east: "none", south: "tall", west: "none", up: "true" } };
blockVariants["blackstone_wall_nlsl"] = { base: "blackstone_wall", properties: { north: "low", east: "none", south: "low", west: "none", up: "true" } };
blockVariants["blackstone_wall_ntsl"] = { base: "blackstone_wall", properties: { north: "tall", east: "none", south: "low", west: "none", up: "true" } };
blockVariants["blackstone_stairs_s"] = { base: "blackstone_stairs", properties: { facing: "south", half: "bottom", shape: "straight" } };
blockVariants["polished_blackstone_brick_stairs_s_inner_left"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "south", half: "bottom", shape: "inner_left" } };
blockVariants["polished_blackstone_brick_stairs_n_inner_left"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "north", half: "bottom", shape: "inner_left" } };
blockVariants["blackstone_wall_nlelslwl_noup"] = { base: "blackstone_wall", properties: { north: "low", east: "low", south: "low", west: "low", up: "false" } };
blockVariants["blackstone_wall_elslwl"] = { base: "blackstone_wall", properties: { north: "none", east: "low", south: "low", west: "low", up: "true" } };
blockVariants["blackstone_wall_nlelwl"] = { base: "blackstone_wall", properties: { north: "low", east: "low", south: "none", west: "low", up: "true" } };
blockVariants["polished_blackstone_brick_stairs_e_top"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "east", half: "top", shape: "straight" } };
blockVariants["basalt_x"] = { base: "basalt", properties: { axis: "x" } };
blockVariants["polished_blackstone_brick_stairs_s_top"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "south", half: "top", shape: "straight" } };
blockVariants["blackstone_stairs_w"] = { base: "blackstone_stairs", properties: { facing: "west", half: "bottom", shape: "straight" } };
blockVariants["polished_blackstone_brick_stairs_n_top"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "north", half: "top", shape: "straight" } };
blockVariants["blackstone_wall_wl"] = { base: "blackstone_wall", properties: { north: "none", east: "none", south: "none", west: "low", up: "true" } };
blockVariants["nether_wart_3"] = { base: "nether_wart", properties: { age: "3" } };
blockVariants["polished_blackstone_brick_stairs_e_outer_right"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "east", half: "bottom", shape: "outer_right" } };
blockVariants["polished_blackstone_brick_stairs_e_outer_left"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "east", half: "bottom", shape: "outer_left" } };
blockVariants["blackstone_stairs_e"] = { base: "blackstone_stairs", properties: { facing: "east", half: "bottom", shape: "straight" } };
blockVariants["blackstone_wall_et"] = { base: "blackstone_wall", properties: { north: "none", east: "tall", south: "none", west: "none", up: "true" } };
blockVariants["blackstone_wall_elwl_noup"] = { base: "blackstone_wall", properties: { north: "none", east: "low", south: "none", west: "low", up: "false" } };
blockVariants["blackstone_wall_el"] = { base: "blackstone_wall", properties: { north: "none", east: "low", south: "none", west: "none", up: "true" } };
blockVariants["blackstone_wall_wt"] = { base: "blackstone_wall", properties: { north: "none", east: "none", south: "none", west: "tall", up: "true" } };
blockVariants["blackstone_wall_elwl"] = { base: "blackstone_wall", properties: { north: "none", east: "low", south: "none", west: "low", up: "true" } };
blockVariants["blackstone_wall_etwl"] = { base: "blackstone_wall", properties: { north: "none", east: "tall", south: "none", west: "low", up: "true" } };
blockVariants["polished_blackstone_brick_stairs_w_inner_left"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "west", half: "bottom", shape: "inner_left" } };
blockVariants["polished_blackstone_brick_stairs_e_inner_left"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "east", half: "bottom", shape: "inner_left" } };
blockVariants["blackstone_wall_nlslwl"] = { base: "blackstone_wall", properties: { north: "low", east: "none", south: "low", west: "low", up: "true" } };
blockVariants["blackstone_wall_nlelsl"] = { base: "blackstone_wall", properties: { north: "low", east: "low", south: "low", west: "none", up: "true" } };
blockVariants["basalt_z"] = { base: "basalt", properties: { axis: "z" } };
blockVariants["polished_blackstone_brick_stairs_s_outer_right"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "south", half: "bottom", shape: "outer_right" } };
blockVariants["blackstone_wall_nlst"] = { base: "blackstone_wall", properties: { north: "low", east: "none", south: "tall", west: "none", up: "true" } };
blockVariants["polished_blackstone_brick_stairs_w_outer_right"] = { base: "polished_blackstone_brick_stairs", properties: { facing: "west", half: "bottom", shape: "outer_right" } };
blockVariants["blackstone_wall_elwt"] = { base: "blackstone_wall", properties: { north: "none", east: "low", south: "none", west: "tall", up: "true" } };
blockVariants["nether_brick_stairs_e"] = { base: "nether_brick_stairs", properties: { facing: "east", half: "bottom", shape: "straight" } };
blockVariants["nether_brick_stairs_s"] = { base: "nether_brick_stairs", properties: { facing: "south", half: "bottom", shape: "straight" } };
blockVariants["nether_brick_stairs_w"] = { base: "nether_brick_stairs", properties: { facing: "west", half: "bottom", shape: "straight" } };
blockVariants["nether_brick_fence_m1"] = { base: "nether_brick_fence", properties: { north: "true", east: "false", south: "false", west: "false" } };
blockVariants["nether_brick_fence_m2"] = { base: "nether_brick_fence", properties: { north: "false", east: "true", south: "false", west: "false" } };
blockVariants["nether_brick_fence_m3"] = { base: "nether_brick_fence", properties: { north: "true", east: "true", south: "false", west: "false" } };
blockVariants["nether_brick_fence_m4"] = { base: "nether_brick_fence", properties: { north: "false", east: "false", south: "true", west: "false" } };
blockVariants["nether_brick_fence_m5"] = { base: "nether_brick_fence", properties: { north: "true", east: "false", south: "true", west: "false" } };
blockVariants["nether_brick_fence_m6"] = { base: "nether_brick_fence", properties: { north: "false", east: "true", south: "true", west: "false" } };
blockVariants["nether_brick_fence_m7"] = { base: "nether_brick_fence", properties: { north: "true", east: "true", south: "true", west: "false" } };
blockVariants["nether_brick_fence_m8"] = { base: "nether_brick_fence", properties: { north: "false", east: "false", south: "false", west: "true" } };
blockVariants["nether_brick_fence_m9"] = { base: "nether_brick_fence", properties: { north: "true", east: "false", south: "false", west: "true" } };
blockVariants["nether_brick_fence_m10"] = { base: "nether_brick_fence", properties: { north: "false", east: "true", south: "false", west: "true" } };
blockVariants["nether_brick_fence_m11"] = { base: "nether_brick_fence", properties: { north: "true", east: "true", south: "false", west: "true" } };
blockVariants["nether_brick_fence_m12"] = { base: "nether_brick_fence", properties: { north: "false", east: "false", south: "true", west: "true" } };
blockVariants["nether_brick_fence_m13"] = { base: "nether_brick_fence", properties: { north: "true", east: "false", south: "true", west: "true" } };
blockVariants["nether_brick_fence_m14"] = { base: "nether_brick_fence", properties: { north: "false", east: "true", south: "true", west: "true" } };
blockVariants["nether_brick_fence_m15"] = { base: "nether_brick_fence", properties: { north: "true", east: "true", south: "true", west: "true" } };

// >>> ow_blocks.py (Overworld structures)
// Overworld structures (src/ow_struct.c): the states vanilla's village,
// ruined portal and shipwreck templates place. Generated by
// struct-tools/ow_blocks.py; append only, like appendedPalette.
appendedPalette.push("sea_pickle", "water_cauldron", "acacia_sapling", "diorite_slab", "sweet_berry_bush", "jungle_leaves");
appendedPalette.push("jungle_fence_gate", "yellow_stained_glass_pane", "white_stained_glass_pane", "orange_stained_glass_pane", "dark_oak_door", "tripwire");
appendedPalette.push("redstone_wire", "yellow_wool", "terracotta", "potted_cactus", "smooth_sandstone_slab_double", "smooth_sandstone_slab");
appendedPalette.push("sandstone_wall", "potted_dead_bush", "sandstone_slab", "acacia_fence", "tall_grass", "tall_grass_upper");
appendedPalette.push("acacia_slab", "yellow_terracotta", "orange_terracotta", "acacia_wood", "acacia_slab_double", "stripped_spruce_wood");
appendedPalette.push("packed_ice", "spruce_fence", "sandstone_slab_double", "sandstone_slab_top", "green_carpet", "smooth_sandstone_slab_top");
appendedPalette.push("sea_pickle_p2_dry", "smooth_stone_slab_double", "smithing_table", "fletching_table", "granite_wall", "barrel_u");
appendedPalette.push("water_cauldron_l3", "cartography_table", "white_carpet", "lime_carpet", "lime_terracotta", "farmland_m7");
appendedPalette.push("wheat_a5", "wheat_a1", "wheat_a3", "wheat_a2", "wheat_a6", "wheat_a4");
appendedPalette.push("wheat_a7", "melon_stem", "melon_stem_a1", "melon_stem_a2", "spruce_fence_e1_n1_s1_w1", "large_fern");
appendedPalette.push("large_fern_upper", "spruce_slab_top", "spruce_pressure_plate", "smooth_stone_slab_top", "cobblestone_wall_et_nt_st_up_no_wt", "purple_carpet");
appendedPalette.push("red_carpet", "potted_spruce_sapling", "spruce_wood", "pumpkin_stem_a7", "stripped_oak_wood", "stripped_oak_log");
appendedPalette.push("white_terracotta", "oak_slab_double", "oak_slab_top", "potted_dandelion", "yellow_carpet", "smooth_stone");
appendedPalette.push("smooth_stone_slab", "acacia_pressure_plate", "red_terracotta", "acacia_slab_top", "cobblestone_wall_el_nl_sl_wl", "acacia_fence_wet");
appendedPalette.push("acacia_sapling_s1", "orange_carpet", "stripped_acacia_log", "stripped_spruce_log", "snow_l5", "snow_l3");
appendedPalette.push("snow_l2", "snow_l6", "spruce_slab", "snow_l4", "snow_l8", "snow_l7");
appendedPalette.push("blue_ice", "light_gray_wool", "spruce_slab_double", "blue_carpet", "diorite_wall", "barrel_d");
appendedPalette.push("diorite_slab_double", "farmland_m6", "stone_slab_double", "stone_brick_slab_top", "stone_brick_slab", "stone_brick_wall");
appendedPalette.push("stone_brick_slab_double", "jungle_planks", "dark_oak_planks", "birch_planks", "jungle_log", "dark_oak_log");
appendedPalette.push("jungle_slab", "dark_oak_slab", "jungle_fence", "dark_oak_fence", "birch_fence", "birch_slab");
appendedPalette.push("oak_slab_wet", "jungle_slab_wet", "dark_oak_slab_wet", "spruce_slab_wet", "birch_slab_wet", "spruce_fence_wet");
appendedPalette.push("jungle_fence_wet", "oak_fence_wet", "dark_oak_fence_wet", "birch_fence_wet", "spruce_leaves", "acacia_leaves");
appendedPalette.push("sweet_berry_bush_a3", "mossy_stone_brick_wall", "mossy_stone_brick_slab", "beetroots", "pumpkin_stem", "potatoes");
appendedPalette.push("carrots", "bell_s", "oak_fence_s1", "oak_fence_n1", "oak_fence_e1", "oak_fence_w1");
appendedPalette.push("bell_e", "cobblestone_stairs_s_outer_left", "cobblestone_stairs_e", "cobblestone_stairs_outer_right", "cobblestone_stairs_s", "cobblestone_stairs_s_outer_right");
appendedPalette.push("cobblestone_stairs_w", "cobblestone_stairs_w_outer_right", "bell_ceiling_s", "bell_ceiling", "white_glazed_terracotta", "white_glazed_terracotta_w");
appendedPalette.push("white_glazed_terracotta_e", "white_glazed_terracotta_s", "hay_block_x", "sandstone_wall_el", "sandstone_wall_wl", "smooth_sandstone_stairs_e");
appendedPalette.push("smooth_sandstone_stairs_w", "acacia_stairs_e", "acacia_stairs_w", "brown_wall_banner", "brown_wall_banner_s", "brown_wall_banner_e");
appendedPalette.push("bell_w", "brown_wall_banner_w", "acacia_wood_x", "bell_ceiling_e", "acacia_wood_z", "acacia_stairs_e_outer_right");
appendedPalette.push("acacia_stairs_e_outer_left", "acacia_stairs_s_outer_right", "acacia_stairs_w_outer_right", "stripped_spruce_wood_x", "stripped_spruce_wood_z", "spruce_stairs_s_outer_left");
appendedPalette.push("spruce_stairs_e", "spruce_stairs_outer_right", "spruce_stairs_e_inner_right", "spruce_stairs_e_inner_left", "spruce_stairs_e_outer_left", "spruce_stairs_w_outer_left");
appendedPalette.push("spruce_stairs_w_inner_left", "spruce_stairs_inner_left", "spruce_stairs_w_outer_right", "spruce_stairs_s_outer_right", "spruce_stairs_w", "spruce_fence_e1");
appendedPalette.push("spruce_fence_s1", "spruce_fence_n1", "spruce_fence_w1", "spruce_trapdoor_w_open", "spruce_trapdoor_open", "spruce_trapdoor_s_open");
appendedPalette.push("spruce_trapdoor_e_open", "spruce_log_z", "spruce_fence_e1_w1", "jungle_door_w", "jungle_door_w_upper", "cyan_bed_e");
appendedPalette.push("cyan_bed_e_head", "jungle_door_w_right", "jungle_door_w_upper_right", "green_bed_s", "green_bed_s_head", "smooth_sandstone_stairs");
appendedPalette.push("smooth_sandstone_stairs_s", "jungle_door_s", "jungle_door_s_upper", "jungle_button_s", "green_bed_head", "green_bed");
appendedPalette.push("cyan_bed_w_head", "cyan_bed_w", "jungle_door", "jungle_door_upper", "jungle_button", "lime_bed_s");
appendedPalette.push("lime_bed_s_head", "sandstone_wall_el_sl", "sandstone_wall_nl_sl_up_no", "sandstone_wall_nl_sl", "sandstone_wall_el_nl", "sandstone_wall_el_up_no_wl");
appendedPalette.push("sandstone_wall_el_wl", "sandstone_stairs_s", "jungle_door_right", "jungle_door_upper_right", "lime_bed_head", "lime_bed");
appendedPalette.push("lime_bed_e", "lime_bed_e_head", "ladder_w", "jungle_button_w", "jungle_button_e", "lime_bed_w_head");
appendedPalette.push("lime_bed_w", "jungle_door_e_right", "sandstone_wall_sl_wl", "sandstone_wall_nl_wl", "jungle_door_e_upper_right", "smoker_s");
appendedPalette.push("light_blue_glazed_terracotta_s", "light_blue_glazed_terracotta_e", "light_blue_glazed_terracotta_w", "light_blue_glazed_terracotta", "smooth_sandstone_stairs_s_outer_left", "smooth_sandstone_stairs_outer_right");
appendedPalette.push("smooth_sandstone_stairs_e_outer_right", "smooth_sandstone_stairs_e_outer_left", "jungle_door_s_right", "jungle_door_s_upper_right", "loom_e", "jungle_fence_e1_w1");
appendedPalette.push("stone_button_w", "granite_stairs_s", "granite_stairs", "blast_furnace_w", "hay_block_z", "barrel_s");
appendedPalette.push("barrel_e", "barrel_w", "barrel", "jungle_door_w_open", "jungle_door_w_upper_open", "lectern_e");
appendedPalette.push("stonecutter", "grindstone_floor_s", "smooth_sandstone_stairs_top", "smooth_sandstone_stairs_s_top", "lime_glazed_terracotta", "lime_glazed_terracotta_w");
appendedPalette.push("lime_glazed_terracotta_e", "lime_glazed_terracotta_s", "smooth_sandstone_stairs_s_inner_left", "smooth_sandstone_stairs_e_inner_left", "smooth_sandstone_stairs_s_inner_right", "smooth_sandstone_stairs_w_inner_right");
appendedPalette.push("smooth_sandstone_stairs_w_outer_left", "smooth_sandstone_stairs_outer_left", "smooth_sandstone_stairs_inner_right", "smooth_sandstone_stairs_inner_left", "smooth_sandstone_stairs_w_outer_right", "smooth_sandstone_stairs_s_outer_right");
appendedPalette.push("jungle_trapdoor_w_open", "jungle_trapdoor_open", "jungle_trapdoor_s_open", "jungle_trapdoor_e_open", "jungle_fence_gate_s_in_wall", "smooth_sandstone_stairs_inner_left_wet");
appendedPalette.push("smooth_sandstone_stairs_w_inner_left_wet", "smooth_sandstone_stairs_e_inner_left_wet", "smooth_sandstone_stairs_s_inner_left_wet", "smooth_sandstone_stairs_w_inner_right_wet", "smooth_sandstone_stairs_s_inner_right_wet", "smooth_sandstone_stairs_wet");
appendedPalette.push("smooth_sandstone_stairs_s_wet", "spruce_log_x", "cobblestone_wall_sl_wl", "cobblestone_wall_el_sl", "spruce_door_s_right", "spruce_trapdoor_w_top_open");
appendedPalette.push("spruce_trapdoor_s_top_open", "spruce_door_s_upper_right", "spruce_trapdoor_e_top_open", "purple_bed_s", "purple_bed_s_head", "spruce_wall_sign");
appendedPalette.push("spruce_wall_sign_s", "cobblestone_wall_sl", "spruce_door_s", "spruce_door_s_upper", "cobblestone_wall_st", "blue_bed_s");
appendedPalette.push("blue_bed_s_head", "spruce_door_right", "spruce_trapdoor_top_open", "spruce_door_upper_right", "blue_bed_head", "blue_bed");
appendedPalette.push("spruce_door_e", "spruce_door_e_upper", "purple_bed_e", "purple_bed_e_head", "spruce_door", "spruce_door_upper");
appendedPalette.push("spruce_stairs_e_top_outer_right", "spruce_stairs_e_top", "spruce_stairs_top_outer_right", "spruce_stairs_s_top", "spruce_stairs_top", "spruce_stairs_s_top_outer_right");
appendedPalette.push("spruce_stairs_w_top", "spruce_stairs_w_top_outer_right", "purple_bed_head", "purple_bed", "spruce_door_w_right", "spruce_door_w_upper_right");
appendedPalette.push("blue_bed_e", "blue_bed_e_head", "purple_bed_w_head", "purple_bed_w", "spruce_door_e_right", "spruce_door_e_upper_right");
appendedPalette.push("spruce_trapdoor_s", "spruce_trapdoor_w", "cobblestone_stairs_s_top_outer_left", "cobblestone_stairs_e_top", "cobblestone_stairs_top_outer_right", "cobblestone_stairs_s_top");
appendedPalette.push("cobblestone_stairs_top", "cobblestone_stairs_w_top_outer_left", "cobblestone_stairs_w_top", "cobblestone_stairs_w_top_outer_right", "cobblestone_stairs_e_outer_right", "cobblestone_stairs_outer_left");
appendedPalette.push("furnace_s", "campfire", "spruce_fence_s1_w1", "spruce_fence_e1_n1", "spruce_fence_n1_s1", "spruce_fence_n1_w1");
appendedPalette.push("cobblestone_wall_nt", "spruce_fence_e1_s1", "loom_s", "spruce_fence_e1_s1_w1", "cobblestone_wall_nl", "blast_furnace");
appendedPalette.push("cobblestone_stairs_e_outer_left", "cobblestone_stairs_w_outer_left", "cobblestone_wall_wl", "spruce_door_e_open", "spruce_trapdoor_e", "spruce_door_e_upper_open");
appendedPalette.push("spruce_trapdoor_top", "cobblestone_wall_el", "lectern_w", "spruce_fence_e1_n1_w1", "cobblestone_wall_nl_sl_up_no", "spruce_wood_z");
appendedPalette.push("spruce_wood_x", "ladder_s", "spruce_fence_gate", "campfire_e_signal_fire", "oak_door_e_right", "oak_stairs_e");
appendedPalette.push("oak_door_e_upper_right", "oak_stairs_s_outer_left", "oak_stairs_e_outer_left", "oak_stairs_w_outer_left", "oak_stairs_w", "oak_stairs_outer_left");
appendedPalette.push("oak_stairs_e_outer_right", "oak_stairs_s_outer_right", "oak_stairs_w_outer_right", "white_bed_e", "white_bed_e_head", "yellow_bed_e");
appendedPalette.push("yellow_bed_e_head", "oak_log_x", "oak_log_z", "oak_stairs_top", "oak_stairs_s_top", "oak_fence_n1_s1");
appendedPalette.push("oak_door_s_right_open", "oak_door_s_upper_right_open", "oak_trapdoor_w_top_open", "oak_trapdoor_top_open", "oak_trapdoor_s_top_open", "white_bed_s");
appendedPalette.push("white_bed_s_head", "yellow_bed_w_head", "yellow_bed_w", "stripped_oak_log_z", "stripped_oak_log_x", "oak_fence_e1_n1");
appendedPalette.push("oak_fence_e1_s1", "oak_stairs_w_inner_right", "oak_stairs_inner_left", "yellow_bed_head", "yellow_bed", "yellow_bed_s");
appendedPalette.push("yellow_bed_s_head", "oak_fence_e1_w1", "oak_fence_n1_w1", "cobblestone_wall_el_sl_wl", "smoker_w", "oak_door_w_right");
appendedPalette.push("oak_fence_s1_w1", "oak_door_w_upper_right", "oak_stairs_e_top", "smoker_e", "oak_stairs_s_inner_left", "oak_stairs_w_top");
appendedPalette.push("oak_stairs_e_inner_left", "oak_stairs_e_inner_right", "oak_stairs_inner_right", "oak_stairs_w_inner_left", "oak_stairs_s_inner_right", "oak_door_w");
appendedPalette.push("oak_door_w_upper", "oak_stairs_outer_right", "oak_fence_e1_wet_w1", "oak_fence_wet_w1", "oak_trapdoor_s_open", "oak_trapdoor_w_open");
appendedPalette.push("oak_trapdoor_open", "lectern_s", "lectern", "grindstone_floor_e", "oak_door_s_right", "oak_door_s_upper_right");
appendedPalette.push("furnace_w", "yellow_stained_glass_pane_e1_w1", "yellow_stained_glass_pane_n1_s1", "white_stained_glass_pane_e1_w1", "white_stained_glass_pane_n1_s1", "oak_fence_gate");
appendedPalette.push("oak_fence_gate_s", "oak_fence_gate_e", "oak_trapdoor_e_open", "acacia_fence_n1_w1", "acacia_door_s_right", "acacia_door_s_upper_right");
appendedPalette.push("acacia_stairs_outer_left", "acacia_stairs_s_outer_left", "acacia_stairs_w_outer_left", "orange_bed_head", "orange_bed", "acacia_log_x");
appendedPalette.push("acacia_log_z", "acacia_door_w", "acacia_door_s", "acacia_door_w_upper", "acacia_door_s_upper", "acacia_fence_n1_s1");
appendedPalette.push("acacia_fence_e1_w1", "acacia_door_e", "acacia_door_e_upper", "acacia_stairs_outer_right", "orange_bed_s", "orange_bed_s_head");
appendedPalette.push("acacia_door_w_right", "acacia_door_w_upper_right", "orange_bed_e", "orange_bed_e_head", "acacia_door", "acacia_door_upper");
appendedPalette.push("acacia_fence_s1_w1", "acacia_door_s_open", "acacia_door_s_upper_open", "acacia_stairs_inner_right", "acacia_stairs_s_inner_right", "acacia_door_s_right_open");
appendedPalette.push("cobblestone_wall_nt_wt", "acacia_door_s_upper_right_open", "acacia_stairs_e_inner_right", "acacia_stairs_e_inner_left", "acacia_stairs_s_inner_left", "acacia_fence_e1_s1");
appendedPalette.push("acacia_fence_e1_n1", "acacia_door_e_right", "acacia_door_e_upper_right", "acacia_fence_w1", "acacia_fence_e1", "orange_glazed_terracotta_w");
appendedPalette.push("acacia_fence_n1", "acacia_fence_e1_n1_w1", "acacia_door_right", "acacia_door_upper_right", "yellow_glazed_terracotta_s", "yellow_glazed_terracotta_e");
appendedPalette.push("stripped_acacia_log_x", "acacia_fence_s1", "grindstone_e", "orange_stained_glass_pane_e1_w1", "orange_stained_glass_pane_n1_s1", "acacia_fence_gate_s");
appendedPalette.push("acacia_fence_gate", "blue_bed_w_head", "blue_bed_w", "cobblestone_wall_et_st", "red_bed_e", "red_bed_e_head");
appendedPalette.push("stripped_spruce_log_x", "stripped_spruce_log_z", "cobblestone_wall_nl_wl", "white_bed_w_head", "white_bed_w", "red_bed_s");
appendedPalette.push("red_bed_s_head", "furnace_e", "smoker", "loom", "diorite_stairs_s", "diorite_stairs");
appendedPalette.push("spruce_fence_e1_n1_s1", "spruce_stairs_e_outer_right", "spruce_door_s_open", "spruce_door_s_upper_open", "diorite_wall_nl_sl", "spruce_door_e_right_open");
appendedPalette.push("spruce_door_e_upper_right_open", "diorite_wall_el", "diorite_wall_et", "diorite_stairs_e", "diorite_wall_el_up_no_wl", "spruce_fence_n1_s1_w1");
appendedPalette.push("spruce_fence_gate_e", "spruce_stairs_w_inner_right_wet", "spruce_stairs_s_inner_right_wet", "spruce_stairs_inner_right_wet", "spruce_stairs_e_inner_right_wet", "spruce_fence_gate_s");
appendedPalette.push("stone_brick_stairs_s_outer_left", "stone_brick_stairs_e", "stone_brick_stairs_outer_right", "stone_brick_stairs_s", "stone_brick_wall_sl", "stone_brick_wall_nt");
appendedPalette.push("stone_brick_stairs_w", "stone_brick_stairs_w_outer_right", "stone_brick_stairs_w_outer_left", "stone_brick_stairs_w_inner_left", "stone_brick_stairs_s_outer_right", "stone_brick_stairs_outer_left");
appendedPalette.push("stone_brick_stairs_e_top", "jungle_log_x", "dark_oak_log_x", "jungle_stairs_s_top_outer_right", "oak_stairs_s_top_outer_right", "dark_oak_stairs_s_top_outer_right");
appendedPalette.push("birch_stairs_s_top_outer_right", "jungle_stairs_top_outer_right", "oak_stairs_top_outer_right", "dark_oak_stairs_top_outer_right", "birch_stairs_top_outer_right", "oak_stairs_e_top_outer_right");
appendedPalette.push("jungle_stairs_e_top_outer_right", "dark_oak_stairs_e_top_outer_right", "oak_stairs_w_top_outer_right", "jungle_stairs_w_top_outer_right", "dark_oak_stairs_w_top_outer_right", "jungle_stairs_w_outer_right");
appendedPalette.push("dark_oak_stairs_w_outer_right", "dark_oak_door_s_right", "jungle_stairs_e_outer_right", "dark_oak_stairs_e_outer_right", "dark_oak_door_e_upper_right", "oak_trapdoor_e");
appendedPalette.push("jungle_trapdoor_e", "dark_oak_trapdoor_e", "oak_trapdoor_s", "jungle_trapdoor_s", "dark_oak_trapdoor_s", "oak_trapdoor");
appendedPalette.push("jungle_trapdoor", "dark_oak_trapdoor", "spruce_trapdoor", "oak_trapdoor_w", "jungle_trapdoor_w", "dark_oak_trapdoor_w");
appendedPalette.push("jungle_stairs_s_outer_right", "dark_oak_stairs_s_outer_right", "birch_stairs_s_outer_right", "jungle_stairs_outer_right", "dark_oak_stairs_outer_right", "birch_stairs_outer_right");
appendedPalette.push("birch_stairs_w_top_outer_right", "birch_stairs_e_top_outer_right", "birch_stairs_w_outer_right", "birch_stairs_e_outer_right", "dark_oak_trapdoor_e_open", "oak_trapdoor_e_top_open");
appendedPalette.push("jungle_trapdoor_e_top_open", "dark_oak_trapdoor_e_top_open", "jungle_door_e_upper", "dark_oak_door_e_upper", "oak_trapdoor_s_top", "jungle_trapdoor_s_top");
appendedPalette.push("dark_oak_trapdoor_s_top", "spruce_trapdoor_s_top", "oak_trapdoor_top", "jungle_trapdoor_top", "dark_oak_trapdoor_top", "oak_trapdoor_e_top");
appendedPalette.push("jungle_trapdoor_e_top", "dark_oak_trapdoor_e_top", "spruce_trapdoor_e_top", "oak_trapdoor_w_top", "jungle_trapdoor_w_top", "dark_oak_trapdoor_w_top");
appendedPalette.push("spruce_trapdoor_w_top", "oak_stairs_top_outer_left", "jungle_stairs_e_top", "jungle_stairs_w_top", "jungle_stairs_w", "jungle_stairs_s_top");
appendedPalette.push("jungle_stairs_top", "jungle_stairs_e", "jungle_stairs_top_outer_left", "jungle_stairs_s", "jungle_stairs", "jungle_fence_n1_w1");
appendedPalette.push("jungle_fence_s1_w1", "jungle_fence_w1", "jungle_fence_e1", "jungle_fence_e1_n1", "jungle_fence_e1_s1", "dark_oak_stairs_e_top");
appendedPalette.push("dark_oak_stairs_w_top", "dark_oak_stairs_w", "dark_oak_stairs_s_top", "dark_oak_stairs_top", "jungle_fence_n1_s1", "dark_oak_stairs_e");
appendedPalette.push("dark_oak_stairs_top_outer_left", "jungle_fence_n1", "jungle_fence_s1", "dark_oak_stairs_s", "dark_oak_stairs", "dark_oak_fence_n1_w1");
appendedPalette.push("dark_oak_fence_s1_w1", "dark_oak_fence_w1", "dark_oak_fence_e1", "dark_oak_fence_e1_n1", "dark_oak_fence_e1_s1", "spruce_stairs_top_outer_left");
appendedPalette.push("dark_oak_fence_n1_s1", "dark_oak_fence_n1", "dark_oak_fence_s1", "dark_oak_fence_e1_w1", "birch_stairs_s_top", "birch_stairs_top");
appendedPalette.push("birch_fence_n1_s1", "birch_fence_n1", "birch_fence_s1", "birch_stairs_s", "birch_stairs", "birch_stairs_w_top");
appendedPalette.push("birch_fence_e1", "birch_fence_e1_s1", "birch_fence_w1", "birch_fence_s1_w1", "birch_stairs_e_top", "birch_fence_e1_n1");
appendedPalette.push("birch_fence_e1_w1", "birch_fence_n1_w1", "jungle_stairs_outer_left", "dark_oak_stairs_outer_left", "spruce_stairs_outer_left", "birch_stairs_w");
appendedPalette.push("birch_stairs_e", "oak_fence_e1_n1_w1", "oak_fence_e1_s1_w1", "jungle_fence_e1_n1_w1", "jungle_fence_e1_s1_w1", "jungle_fence_e1_n1_s1");
appendedPalette.push("dark_oak_fence_e1_n1_w1", "dark_oak_fence_e1_s1_w1", "oak_fence_e1_n1_s1", "dark_oak_fence_e1_n1_s1", "birch_fence_e1_n1_s1", "oak_stairs_e_top_outer_left");
appendedPalette.push("jungle_stairs_e_top_outer_left", "dark_oak_stairs_e_top_outer_left", "spruce_stairs_e_top_outer_left", "spruce_stairs_s_top_wet", "jungle_stairs_s_top_wet", "oak_stairs_s_top_wet");
appendedPalette.push("dark_oak_stairs_s_top_wet", "birch_stairs_s_top_wet", "spruce_stairs_top_wet", "jungle_stairs_top_wet", "oak_stairs_top_wet", "dark_oak_stairs_top_wet");
appendedPalette.push("birch_stairs_top_wet", "oak_stairs_e_top_wet", "jungle_stairs_e_top_wet", "dark_oak_stairs_e_top_wet", "spruce_stairs_e_top_wet", "oak_stairs_w_top_wet");
appendedPalette.push("jungle_stairs_w_top_wet", "dark_oak_stairs_w_top_wet", "spruce_stairs_w_top_wet", "oak_stairs_w_wet", "jungle_stairs_w_wet", "dark_oak_stairs_w_wet");
appendedPalette.push("spruce_stairs_w_wet", "oak_stairs_top_outer_right_wet", "jungle_stairs_top_outer_right_wet", "dark_oak_stairs_top_outer_right_wet", "spruce_stairs_top_outer_right_wet", "spruce_fence_n1_s1_wet");
appendedPalette.push("jungle_fence_n1_s1_wet", "oak_fence_n1_s1_wet", "dark_oak_fence_n1_s1_wet", "birch_fence_n1_s1_wet", "oak_stairs_e_wet", "jungle_stairs_e_wet");
appendedPalette.push("dark_oak_stairs_e_wet", "spruce_stairs_e_wet", "oak_stairs_top_outer_left_wet", "jungle_stairs_top_outer_left_wet", "dark_oak_stairs_top_outer_left_wet", "spruce_stairs_top_outer_left_wet");
appendedPalette.push("spruce_fence_n1_wet", "jungle_fence_n1_wet", "oak_fence_n1_wet", "dark_oak_fence_n1_wet", "birch_fence_n1_wet", "oak_trapdoor_e_wet");
appendedPalette.push("jungle_trapdoor_e_wet", "dark_oak_trapdoor_e_wet", "spruce_trapdoor_e_wet", "oak_trapdoor_s_wet", "jungle_trapdoor_s_wet", "dark_oak_trapdoor_s_wet");
appendedPalette.push("spruce_trapdoor_s_wet", "oak_trapdoor_wet", "jungle_trapdoor_wet", "dark_oak_trapdoor_wet", "spruce_trapdoor_wet", "oak_trapdoor_w_wet");
appendedPalette.push("jungle_trapdoor_w_wet", "dark_oak_trapdoor_w_wet", "spruce_trapdoor_w_wet", "spruce_fence_s1_wet", "jungle_fence_s1_wet", "oak_fence_s1_wet");
appendedPalette.push("dark_oak_fence_s1_wet", "birch_fence_s1_wet", "spruce_stairs_s_wet", "jungle_stairs_s_wet", "oak_stairs_s_wet", "dark_oak_stairs_s_wet");
appendedPalette.push("birch_stairs_s_wet", "spruce_stairs_wet", "jungle_stairs_wet", "oak_stairs_wet", "dark_oak_stairs_wet", "birch_stairs_wet");
appendedPalette.push("oak_fence_n1_wet_w1", "jungle_fence_n1_wet_w1", "dark_oak_fence_n1_wet_w1", "spruce_fence_n1_wet_w1", "oak_fence_s1_wet_w1", "jungle_fence_s1_wet_w1");
appendedPalette.push("dark_oak_fence_s1_wet_w1", "spruce_fence_s1_wet_w1", "jungle_fence_wet_w1", "dark_oak_fence_wet_w1", "spruce_fence_wet_w1", "oak_fence_e1_wet");
appendedPalette.push("jungle_fence_e1_wet", "dark_oak_fence_e1_wet", "spruce_fence_e1_wet", "oak_fence_e1_n1_wet", "jungle_fence_e1_n1_wet", "dark_oak_fence_e1_n1_wet");
appendedPalette.push("spruce_fence_e1_n1_wet", "oak_fence_e1_s1_wet", "jungle_fence_e1_s1_wet", "dark_oak_fence_e1_s1_wet", "spruce_fence_e1_s1_wet", "birch_stairs_w_top_wet");
appendedPalette.push("birch_fence_e1_wet", "birch_fence_e1_s1_wet", "birch_fence_wet_w1", "birch_fence_s1_wet_w1", "birch_stairs_e_top_wet", "birch_fence_e1_n1_wet");
appendedPalette.push("spruce_fence_e1_wet_w1", "jungle_fence_e1_wet_w1", "dark_oak_fence_e1_wet_w1", "birch_fence_e1_wet_w1", "birch_fence_n1_wet_w1", "oak_stairs_outer_right_wet");
appendedPalette.push("jungle_stairs_outer_right_wet", "dark_oak_stairs_outer_right_wet", "spruce_stairs_outer_right_wet", "oak_stairs_outer_left_wet", "jungle_stairs_outer_left_wet", "dark_oak_stairs_outer_left_wet");
appendedPalette.push("spruce_stairs_outer_left_wet", "birch_stairs_w_wet", "birch_stairs_e_wet", "spruce_fence_e1_n1_s1_wet", "jungle_fence_e1_n1_s1_wet", "oak_fence_e1_n1_s1_wet");
appendedPalette.push("dark_oak_fence_e1_n1_s1_wet", "birch_fence_e1_n1_s1_wet", "oak_fence_e1_n1_wet_w1", "jungle_fence_e1_n1_wet_w1", "dark_oak_fence_e1_n1_wet_w1", "spruce_fence_e1_n1_wet_w1");
appendedPalette.push("oak_fence_e1_s1_wet_w1", "jungle_fence_e1_s1_wet_w1", "dark_oak_fence_e1_s1_wet_w1", "spruce_fence_e1_s1_wet_w1", "oak_trapdoor_e_open_wet", "jungle_trapdoor_e_open_wet");
appendedPalette.push("dark_oak_trapdoor_e_open_wet", "spruce_trapdoor_e_open_wet", "oak_trapdoor_e_top_open_wet", "jungle_trapdoor_e_top_open_wet", "dark_oak_trapdoor_e_top_open_wet", "spruce_trapdoor_e_top_open_wet");
appendedPalette.push("oak_stairs_w_top_outer_right_wet", "jungle_stairs_w_top_outer_right_wet", "dark_oak_stairs_w_top_outer_right_wet", "spruce_stairs_w_top_outer_right_wet", "oak_trapdoor_s_top_wet", "jungle_trapdoor_s_top_wet");
appendedPalette.push("dark_oak_trapdoor_s_top_wet", "spruce_trapdoor_s_top_wet", "oak_trapdoor_top_wet", "jungle_trapdoor_top_wet", "dark_oak_trapdoor_top_wet", "spruce_trapdoor_top_wet");
appendedPalette.push("oak_trapdoor_e_top_wet", "jungle_trapdoor_e_top_wet", "dark_oak_trapdoor_e_top_wet", "spruce_trapdoor_e_top_wet", "oak_trapdoor_w_top_wet", "jungle_trapdoor_w_top_wet");
appendedPalette.push("dark_oak_trapdoor_w_top_wet", "spruce_trapdoor_w_top_wet", "oak_stairs_e_top_outer_left_wet", "jungle_stairs_e_top_outer_left_wet", "dark_oak_stairs_e_top_outer_left_wet", "spruce_stairs_e_top_outer_left_wet");
appendedPalette.push("vine_n1", "vine_e1", "vine_s1", "vine_w1", "mossy_stone_brick_stairs_top", "mossy_stone_brick_stairs_w");
appendedPalette.push("mossy_stone_brick_stairs_s_top", "mossy_stone_brick_stairs_s", "mossy_stone_brick_stairs_e_top", "stone_brick_stairs_top", "mossy_stone_brick_stairs_e", "mossy_stone_brick_stairs");
appendedPalette.push("mossy_stone_brick_stairs_w_top", "stone_brick_stairs_s_top", "stone_brick_stairs_w_top", "stone_brick_stairs_e_outer_right", "stone_brick_wall_et", "stone_brick_wall_wt");
appendedPalette.push("stone_brick_wall_st", "stone_brick_stairs_e_inner_left", "stone_brick_stairs_inner_left", "stone_brick_stairs_inner_right", "stone_brick_stairs_e_inner_right", "stone_brick_stairs_w_inner_right");
appendedPalette.push("stone_brick_stairs_s_inner_right", "stone_brick_stairs_s_inner_left", "stone_brick_wall_wl", "stone_brick_wall_el", "stone_brick_wall_nl", "stone_brick_stairs_e_outer_left");
appendedPalette.push("bell_ceiling_w", "sandstone_wall_sl", "sandstone_wall_nl", "spruce_stairs_s_inner_right", "spruce_stairs_s_inner_left", "cyan_bed_s");
appendedPalette.push("cyan_bed_s_head", "green_bed_w", "green_bed_w_head", "green_bed_e_head", "green_bed_e", "cyan_bed_head");
appendedPalette.push("cyan_bed", "jungle_door_e", "sandstone_stairs_e", "sandstone_stairs_w", "ladder_e", "granite_stairs_w");
appendedPalette.push("granite_stairs_e", "jungle_door_open", "jungle_door_upper_open", "stonecutter_e", "grindstone_floor_w", "smooth_sandstone_stairs_e_top");
appendedPalette.push("smooth_sandstone_stairs_w_top", "smooth_sandstone_stairs_w_inner_left", "smooth_sandstone_stairs_e_inner_right", "jungle_fence_gate_w_in_wall", "smooth_sandstone_stairs_inner_right_wet", "smooth_sandstone_stairs_e_wet");
appendedPalette.push("smooth_sandstone_stairs_w_wet", "spruce_wall_sign_e", "spruce_wall_sign_w", "spruce_door_w", "spruce_door_w_upper", "cobblestone_wall_wt");
appendedPalette.push("cobblestone_stairs_e_top_outer_right", "cobblestone_stairs_top_outer_left", "campfire_e", "cobblestone_wall_et", "loom_w", "blast_furnace_e");
appendedPalette.push("cobblestone_wall_el_up_no_wl", "campfire_s_signal_fire", "oak_door_s", "oak_door_s_upper", "oak_door_w_right_open", "oak_door_w_upper_right_open");
appendedPalette.push("cobblestone_wall_nl_sl_wl", "oak_door_right", "oak_door_upper_right", "oak_fence_gate_w", "orange_bed_w", "orange_bed_w_head");
appendedPalette.push("acacia_door_w_open", "acacia_door_w_upper_open", "acacia_stairs_w_inner_right", "acacia_door_w_right_open", "cobblestone_wall_et_nt", "acacia_door_w_upper_right_open");
appendedPalette.push("acacia_stairs_w_inner_left", "orange_glazed_terracotta", "acacia_fence_e1_n1_s1", "yellow_glazed_terracotta_w", "stripped_acacia_log_z", "grindstone_s");
appendedPalette.push("acacia_fence_gate_w", "acacia_fence_gate_e", "cobblestone_wall_st_wt", "cobblestone_wall_el_nl", "red_bed_w", "red_bed_w_head");
appendedPalette.push("diorite_stairs_w", "spruce_door_w_open", "spruce_door_w_upper_open", "diorite_wall_el_wl", "spruce_door_s_right_open", "spruce_door_s_upper_right_open");
appendedPalette.push("diorite_wall_sl", "diorite_wall_st", "diorite_wall_nl_sl_up_no", "spruce_fence_gate_w", "jungle_log_z", "dark_oak_log_z");
appendedPalette.push("dark_oak_door_w_right", "dark_oak_door_s_upper_right", "dark_oak_trapdoor_s_open", "jungle_trapdoor_s_top_open", "dark_oak_trapdoor_s_top_open", "dark_oak_door_s_upper");
appendedPalette.push("jungle_stairs_e_outer_left", "dark_oak_stairs_e_outer_left", "oak_fence_n1_s1_w1", "jungle_fence_n1_s1_w1", "dark_oak_fence_n1_s1_w1", "birch_fence_e1_s1_w1");
appendedPalette.push("oak_stairs_s_top_outer_left", "jungle_stairs_s_top_outer_left", "dark_oak_stairs_s_top_outer_left", "spruce_stairs_s_top_outer_left", "oak_stairs_e_top_outer_right_wet", "jungle_stairs_e_top_outer_right_wet");
appendedPalette.push("dark_oak_stairs_e_top_outer_right_wet", "spruce_stairs_e_top_outer_right_wet", "oak_stairs_e_outer_right_wet", "jungle_stairs_e_outer_right_wet", "dark_oak_stairs_e_outer_right_wet", "spruce_stairs_e_outer_right_wet");
appendedPalette.push("oak_stairs_e_outer_left_wet", "jungle_stairs_e_outer_left_wet", "dark_oak_stairs_e_outer_left_wet", "spruce_stairs_e_outer_left_wet", "birch_fence_e1_s1_wet_w1", "oak_fence_n1_s1_wet_w1");
appendedPalette.push("jungle_fence_n1_s1_wet_w1", "dark_oak_fence_n1_s1_wet_w1", "spruce_fence_n1_s1_wet_w1", "oak_trapdoor_s_open_wet", "jungle_trapdoor_s_open_wet", "dark_oak_trapdoor_s_open_wet");
appendedPalette.push("spruce_trapdoor_s_open_wet", "oak_trapdoor_s_top_open_wet", "jungle_trapdoor_s_top_open_wet", "dark_oak_trapdoor_s_top_open_wet", "spruce_trapdoor_s_top_open_wet", "oak_stairs_s_top_outer_left_wet");
appendedPalette.push("jungle_stairs_s_top_outer_left_wet", "dark_oak_stairs_s_top_outer_left_wet", "spruce_stairs_s_top_outer_left_wet", "jack_o_lantern_e", "spruce_stairs_w_inner_right", "stone_button_e");
appendedPalette.push("jungle_door_e_open", "jungle_door_e_upper_open", "stonecutter_s", "grindstone_floor", "jungle_fence_gate_in_wall", "smooth_sandstone_stairs_e_inner_right_wet");
appendedPalette.push("cobblestone_stairs_s_top_outer_right", "cobblestone_stairs_e_top_outer_left", "campfire_s", "blast_furnace_s", "campfire_w_signal_fire", "oak_door_right_open");
appendedPalette.push("oak_door_upper_right_open", "cobblestone_wall_el_nl_wl", "acacia_door_open", "acacia_door_upper_open", "acacia_door_right_open", "acacia_door_upper_right_open");
appendedPalette.push("acacia_stairs_inner_left", "orange_glazed_terracotta_e", "acacia_fence_e1_s1_w1", "yellow_glazed_terracotta", "grindstone_w", "spruce_door_open");
appendedPalette.push("spruce_door_upper_open", "spruce_door_w_right_open", "spruce_door_w_upper_right_open", "diorite_wall_wl", "diorite_wall_wt", "dark_oak_door_right");
appendedPalette.push("dark_oak_door_w_upper_right", "dark_oak_trapdoor_w_open", "jungle_trapdoor_w_top_open", "dark_oak_trapdoor_w_top_open", "dark_oak_door_w_upper", "jungle_stairs_s_outer_left");
appendedPalette.push("dark_oak_stairs_s_outer_left", "birch_fence_n1_s1_w1", "oak_stairs_w_top_outer_left", "jungle_stairs_w_top_outer_left", "dark_oak_stairs_w_top_outer_left", "spruce_stairs_w_top_outer_left");
appendedPalette.push("oak_stairs_s_top_outer_right_wet", "jungle_stairs_s_top_outer_right_wet", "dark_oak_stairs_s_top_outer_right_wet", "spruce_stairs_s_top_outer_right_wet", "oak_stairs_s_outer_right_wet", "jungle_stairs_s_outer_right_wet");
appendedPalette.push("dark_oak_stairs_s_outer_right_wet", "spruce_stairs_s_outer_right_wet", "oak_stairs_s_outer_left_wet", "jungle_stairs_s_outer_left_wet", "dark_oak_stairs_s_outer_left_wet", "spruce_stairs_s_outer_left_wet");
appendedPalette.push("birch_fence_n1_s1_wet_w1", "oak_trapdoor_w_open_wet", "jungle_trapdoor_w_open_wet", "dark_oak_trapdoor_w_open_wet", "spruce_trapdoor_w_open_wet", "oak_trapdoor_w_top_open_wet");
appendedPalette.push("jungle_trapdoor_w_top_open_wet", "dark_oak_trapdoor_w_top_open_wet", "spruce_trapdoor_w_top_open_wet", "oak_stairs_w_top_outer_left_wet", "jungle_stairs_w_top_outer_left_wet", "dark_oak_stairs_w_top_outer_left_wet");
appendedPalette.push("spruce_stairs_w_top_outer_left_wet", "jack_o_lantern_s", "spruce_stairs_inner_right", "stone_button_s", "jungle_door_s_open", "jungle_door_s_upper_open");
appendedPalette.push("stonecutter_w", "jungle_fence_gate_e_in_wall", "campfire_w", "campfire_signal_fire", "oak_door_e_right_open", "oak_door_e_upper_right_open");
appendedPalette.push("cobblestone_wall_el_nl_sl", "acacia_door_e_open", "acacia_door_e_upper_open", "acacia_door_e_right_open", "acacia_door_e_upper_right_open", "orange_glazed_terracotta_s");
appendedPalette.push("acacia_fence_n1_s1_w1", "grindstone", "spruce_door_right_open", "spruce_door_upper_right_open", "diorite_wall_nl", "diorite_wall_nt");
appendedPalette.push("dark_oak_door_e_right", "dark_oak_door_upper_right", "dark_oak_trapdoor_open", "jungle_trapdoor_top_open", "dark_oak_trapdoor_top_open", "dark_oak_door_upper");
appendedPalette.push("jungle_stairs_w_outer_left", "dark_oak_stairs_w_outer_left", "birch_fence_e1_n1_w1", "oak_stairs_w_outer_right_wet", "jungle_stairs_w_outer_right_wet", "dark_oak_stairs_w_outer_right_wet");
appendedPalette.push("spruce_stairs_w_outer_right_wet", "oak_stairs_w_outer_left_wet", "jungle_stairs_w_outer_left_wet", "dark_oak_stairs_w_outer_left_wet", "spruce_stairs_w_outer_left_wet", "birch_fence_e1_n1_wet_w1");
appendedPalette.push("oak_trapdoor_open_wet", "jungle_trapdoor_open_wet", "dark_oak_trapdoor_open_wet", "spruce_trapdoor_open_wet", "oak_trapdoor_top_open_wet", "jungle_trapdoor_top_open_wet");
appendedPalette.push("dark_oak_trapdoor_top_open_wet", "spruce_trapdoor_top_open_wet", "jack_o_lantern_w", "rail_east_west", "infested_stone_bricks", "iron_door");
appendedPalette.push("iron_door_right", "iron_door_upper", "iron_door_upper_right", "iron_door_e", "iron_door_e_right", "iron_door_e_upper");
appendedPalette.push("iron_door_e_upper_right", "iron_door_s", "iron_door_s_right", "iron_door_s_upper", "iron_door_s_upper_right", "iron_door_w");
appendedPalette.push("iron_door_w_right", "iron_door_w_upper", "iron_door_w_upper_right", "oak_fence_e1_n1_s1_w1", "blue_terracotta", "tripwire_hook_attached_e");
appendedPalette.push("tripwire_hook_attached_s", "tripwire_hook_attached_w", "tripwire_hook_attached", "tripwire_attached_e1_w1", "tripwire_attached_n1_s1", "redstone_wire_n0_s0");
appendedPalette.push("redstone_wire_e0_w0", "redstone_wire_n0_w0", "redstone_wire_e0_n0", "redstone_wire_s0_w0", "dispenser_e", "dispenser_s");
appendedPalette.push("dispenser_w", "redstone_wire_n0_s0_2", "redstone_wire_e0_w0_2", "redstone_wire_n0_s0_3", "redstone_wire_e0_w0_3", "lever_e");
appendedPalette.push("lever_s", "lever_w", "redstone_wire_e0_n0_s0_w0", "sticky_piston_u", "sticky_piston_w", "sticky_piston");
appendedPalette.push("repeater_e", "repeater_s", "repeater_w");
// Fully grown village crops (VILLAGE_CROPS_GROWN in worldstruct.c)
appendedPalette.push("carrots_a7", "potatoes_a7", "beetroots_a3");
blockVariants["smooth_sandstone_slab_double"] = { base: "smooth_sandstone_slab", properties: { type: "double" } };
blockVariants["tall_grass_upper"] = { base: "tall_grass", properties: { half: "upper" } };
blockVariants["acacia_slab_double"] = { base: "acacia_slab", properties: { type: "double" } };
blockVariants["sandstone_slab_double"] = { base: "sandstone_slab", properties: { type: "double" } };
blockVariants["sandstone_slab_top"] = { base: "sandstone_slab", properties: { type: "top" } };
blockVariants["smooth_sandstone_slab_top"] = { base: "smooth_sandstone_slab", properties: { type: "top" } };
blockVariants["sea_pickle_p2_dry"] = { base: "sea_pickle", properties: { pickles: "2", waterlogged: "false" } };
blockVariants["smooth_stone_slab_double"] = { base: "smooth_stone_slab", properties: { type: "double" } };
blockVariants["barrel_u"] = { base: "barrel", properties: { facing: "up", open: "false" } };
blockVariants["water_cauldron_l3"] = { base: "water_cauldron", properties: { level: "3" } };
blockVariants["farmland_m7"] = { base: "farmland", properties: { moisture: "7" } };
blockVariants["wheat_a5"] = { base: "wheat", properties: { age: "5" } };
blockVariants["wheat_a1"] = { base: "wheat", properties: { age: "1" } };
blockVariants["wheat_a3"] = { base: "wheat", properties: { age: "3" } };
blockVariants["wheat_a2"] = { base: "wheat", properties: { age: "2" } };
blockVariants["wheat_a6"] = { base: "wheat", properties: { age: "6" } };
blockVariants["wheat_a4"] = { base: "wheat", properties: { age: "4" } };
blockVariants["wheat_a7"] = { base: "wheat", properties: { age: "7" } };
blockVariants["melon_stem_a1"] = { base: "melon_stem", properties: { age: "1" } };
blockVariants["melon_stem_a2"] = { base: "melon_stem", properties: { age: "2" } };
blockVariants["spruce_fence_e1_n1_s1_w1"] = { base: "spruce_fence", properties: { east: "true", north: "true", south: "true", west: "true" } };
blockVariants["large_fern_upper"] = { base: "large_fern", properties: { half: "upper" } };
blockVariants["spruce_slab_top"] = { base: "spruce_slab", properties: { type: "top" } };
blockVariants["smooth_stone_slab_top"] = { base: "smooth_stone_slab", properties: { type: "top" } };
blockVariants["cobblestone_wall_et_nt_st_up_no_wt"] = { base: "cobblestone_wall", properties: { east: "tall", north: "tall", south: "tall", up: "false", west: "tall" } };
blockVariants["pumpkin_stem_a7"] = { base: "pumpkin_stem", properties: { age: "7" } };
blockVariants["oak_slab_double"] = { base: "oak_slab", properties: { type: "double" } };
blockVariants["oak_slab_top"] = { base: "oak_slab", properties: { type: "top" } };
blockVariants["acacia_slab_top"] = { base: "acacia_slab", properties: { type: "top" } };
blockVariants["cobblestone_wall_el_nl_sl_wl"] = { base: "cobblestone_wall", properties: { east: "low", north: "low", south: "low", up: "true", west: "low" } };
blockVariants["acacia_fence_wet"] = { base: "acacia_fence", properties: { east: "false", north: "false", south: "false", waterlogged: "true", west: "false" } };
blockVariants["acacia_sapling_s1"] = { base: "acacia_sapling", properties: { stage: "1" } };
blockVariants["snow_l5"] = { base: "snow", properties: { layers: "5" } };
blockVariants["snow_l3"] = { base: "snow", properties: { layers: "3" } };
blockVariants["snow_l2"] = { base: "snow", properties: { layers: "2" } };
blockVariants["snow_l6"] = { base: "snow", properties: { layers: "6" } };
blockVariants["snow_l4"] = { base: "snow", properties: { layers: "4" } };
blockVariants["snow_l8"] = { base: "snow", properties: { layers: "8" } };
blockVariants["snow_l7"] = { base: "snow", properties: { layers: "7" } };
blockVariants["spruce_slab_double"] = { base: "spruce_slab", properties: { type: "double" } };
blockVariants["barrel_d"] = { base: "barrel", properties: { facing: "down", open: "false" } };
blockVariants["diorite_slab_double"] = { base: "diorite_slab", properties: { type: "double" } };
blockVariants["farmland_m6"] = { base: "farmland", properties: { moisture: "6" } };
blockVariants["stone_slab_double"] = { base: "stone_slab", properties: { type: "double" } };
blockVariants["stone_brick_slab_top"] = { base: "stone_brick_slab", properties: { type: "top" } };
blockVariants["stone_brick_slab_double"] = { base: "stone_brick_slab", properties: { type: "double" } };
blockVariants["oak_slab_wet"] = { base: "oak_slab", properties: { type: "bottom", waterlogged: "true" } };
blockVariants["jungle_slab_wet"] = { base: "jungle_slab", properties: { type: "bottom", waterlogged: "true" } };
blockVariants["dark_oak_slab_wet"] = { base: "dark_oak_slab", properties: { type: "bottom", waterlogged: "true" } };
blockVariants["spruce_slab_wet"] = { base: "spruce_slab", properties: { type: "bottom", waterlogged: "true" } };
blockVariants["birch_slab_wet"] = { base: "birch_slab", properties: { type: "bottom", waterlogged: "true" } };
blockVariants["spruce_fence_wet"] = { base: "spruce_fence", properties: { east: "false", north: "false", south: "false", waterlogged: "true", west: "false" } };
blockVariants["jungle_fence_wet"] = { base: "jungle_fence", properties: { east: "false", north: "false", south: "false", waterlogged: "true", west: "false" } };
blockVariants["oak_fence_wet"] = { base: "oak_fence", properties: { east: "false", north: "false", south: "false", waterlogged: "true", west: "false" } };
blockVariants["dark_oak_fence_wet"] = { base: "dark_oak_fence", properties: { east: "false", north: "false", south: "false", waterlogged: "true", west: "false" } };
blockVariants["birch_fence_wet"] = { base: "birch_fence", properties: { east: "false", north: "false", south: "false", waterlogged: "true", west: "false" } };
blockVariants["sweet_berry_bush_a3"] = { base: "sweet_berry_bush", properties: { age: "3" } };
blockVariants["bell_s"] = { base: "bell", properties: { attachment: "floor", facing: "south", powered: "false" } };
blockVariants["oak_fence_s1"] = { base: "oak_fence", properties: { east: "false", north: "false", south: "true", west: "false" } };
blockVariants["oak_fence_n1"] = { base: "oak_fence", properties: { east: "false", north: "true", south: "false", west: "false" } };
blockVariants["oak_fence_e1"] = { base: "oak_fence", properties: { east: "true", north: "false", south: "false", west: "false" } };
blockVariants["oak_fence_w1"] = { base: "oak_fence", properties: { east: "false", north: "false", south: "false", west: "true" } };
blockVariants["bell_e"] = { base: "bell", properties: { attachment: "floor", facing: "east", powered: "false" } };
blockVariants["cobblestone_stairs_s_outer_left"] = { base: "cobblestone_stairs", properties: { facing: "south", half: "bottom", shape: "outer_left" } };
blockVariants["cobblestone_stairs_e"] = { base: "cobblestone_stairs", properties: { facing: "east", half: "bottom", shape: "straight" } };
blockVariants["cobblestone_stairs_outer_right"] = { base: "cobblestone_stairs", properties: { facing: "north", half: "bottom", shape: "outer_right" } };
blockVariants["cobblestone_stairs_s"] = { base: "cobblestone_stairs", properties: { facing: "south", half: "bottom", shape: "straight" } };
blockVariants["cobblestone_stairs_s_outer_right"] = { base: "cobblestone_stairs", properties: { facing: "south", half: "bottom", shape: "outer_right" } };
blockVariants["cobblestone_stairs_w"] = { base: "cobblestone_stairs", properties: { facing: "west", half: "bottom", shape: "straight" } };
blockVariants["cobblestone_stairs_w_outer_right"] = { base: "cobblestone_stairs", properties: { facing: "west", half: "bottom", shape: "outer_right" } };
blockVariants["bell_ceiling_s"] = { base: "bell", properties: { attachment: "ceiling", facing: "south", powered: "false" } };
blockVariants["bell_ceiling"] = { base: "bell", properties: { attachment: "ceiling", facing: "north", powered: "false" } };
blockVariants["white_glazed_terracotta_w"] = { base: "white_glazed_terracotta", properties: { facing: "west" } };
blockVariants["white_glazed_terracotta_e"] = { base: "white_glazed_terracotta", properties: { facing: "east" } };
blockVariants["white_glazed_terracotta_s"] = { base: "white_glazed_terracotta", properties: { facing: "south" } };
blockVariants["hay_block_x"] = { base: "hay_block", properties: { axis: "x" } };
blockVariants["sandstone_wall_el"] = { base: "sandstone_wall", properties: { east: "low", north: "none", south: "none", up: "true", west: "none" } };
blockVariants["sandstone_wall_wl"] = { base: "sandstone_wall", properties: { east: "none", north: "none", south: "none", up: "true", west: "low" } };
blockVariants["smooth_sandstone_stairs_e"] = { base: "smooth_sandstone_stairs", properties: { facing: "east", half: "bottom", shape: "straight" } };
blockVariants["smooth_sandstone_stairs_w"] = { base: "smooth_sandstone_stairs", properties: { facing: "west", half: "bottom", shape: "straight" } };
blockVariants["acacia_stairs_e"] = { base: "acacia_stairs", properties: { facing: "east", half: "bottom", shape: "straight" } };
blockVariants["acacia_stairs_w"] = { base: "acacia_stairs", properties: { facing: "west", half: "bottom", shape: "straight" } };
blockVariants["brown_wall_banner_s"] = { base: "brown_wall_banner", properties: { facing: "south" } };
blockVariants["brown_wall_banner_e"] = { base: "brown_wall_banner", properties: { facing: "east" } };
blockVariants["bell_w"] = { base: "bell", properties: { attachment: "floor", facing: "west", powered: "false" } };
blockVariants["brown_wall_banner_w"] = { base: "brown_wall_banner", properties: { facing: "west" } };
blockVariants["acacia_wood_x"] = { base: "acacia_wood", properties: { axis: "x" } };
blockVariants["bell_ceiling_e"] = { base: "bell", properties: { attachment: "ceiling", facing: "east", powered: "false" } };
blockVariants["acacia_wood_z"] = { base: "acacia_wood", properties: { axis: "z" } };
blockVariants["acacia_stairs_e_outer_right"] = { base: "acacia_stairs", properties: { facing: "east", half: "bottom", shape: "outer_right" } };
blockVariants["acacia_stairs_e_outer_left"] = { base: "acacia_stairs", properties: { facing: "east", half: "bottom", shape: "outer_left" } };
blockVariants["acacia_stairs_s_outer_right"] = { base: "acacia_stairs", properties: { facing: "south", half: "bottom", shape: "outer_right" } };
blockVariants["acacia_stairs_w_outer_right"] = { base: "acacia_stairs", properties: { facing: "west", half: "bottom", shape: "outer_right" } };
blockVariants["stripped_spruce_wood_x"] = { base: "stripped_spruce_wood", properties: { axis: "x" } };
blockVariants["stripped_spruce_wood_z"] = { base: "stripped_spruce_wood", properties: { axis: "z" } };
blockVariants["spruce_stairs_s_outer_left"] = { base: "spruce_stairs", properties: { facing: "south", half: "bottom", shape: "outer_left" } };
blockVariants["spruce_stairs_e"] = { base: "spruce_stairs", properties: { facing: "east", half: "bottom", shape: "straight" } };
blockVariants["spruce_stairs_outer_right"] = { base: "spruce_stairs", properties: { facing: "north", half: "bottom", shape: "outer_right" } };
blockVariants["spruce_stairs_e_inner_right"] = { base: "spruce_stairs", properties: { facing: "east", half: "bottom", shape: "inner_right" } };
blockVariants["spruce_stairs_e_inner_left"] = { base: "spruce_stairs", properties: { facing: "east", half: "bottom", shape: "inner_left" } };
blockVariants["spruce_stairs_e_outer_left"] = { base: "spruce_stairs", properties: { facing: "east", half: "bottom", shape: "outer_left" } };
blockVariants["spruce_stairs_w_outer_left"] = { base: "spruce_stairs", properties: { facing: "west", half: "bottom", shape: "outer_left" } };
blockVariants["spruce_stairs_w_inner_left"] = { base: "spruce_stairs", properties: { facing: "west", half: "bottom", shape: "inner_left" } };
blockVariants["spruce_stairs_inner_left"] = { base: "spruce_stairs", properties: { facing: "north", half: "bottom", shape: "inner_left" } };
blockVariants["spruce_stairs_w_outer_right"] = { base: "spruce_stairs", properties: { facing: "west", half: "bottom", shape: "outer_right" } };
blockVariants["spruce_stairs_s_outer_right"] = { base: "spruce_stairs", properties: { facing: "south", half: "bottom", shape: "outer_right" } };
blockVariants["spruce_stairs_w"] = { base: "spruce_stairs", properties: { facing: "west", half: "bottom", shape: "straight" } };
blockVariants["spruce_fence_e1"] = { base: "spruce_fence", properties: { east: "true", north: "false", south: "false", west: "false" } };
blockVariants["spruce_fence_s1"] = { base: "spruce_fence", properties: { east: "false", north: "false", south: "true", west: "false" } };
blockVariants["spruce_fence_n1"] = { base: "spruce_fence", properties: { east: "false", north: "true", south: "false", west: "false" } };
blockVariants["spruce_fence_w1"] = { base: "spruce_fence", properties: { east: "false", north: "false", south: "false", west: "true" } };
blockVariants["spruce_trapdoor_w_open"] = { base: "spruce_trapdoor", properties: { facing: "west", half: "bottom", open: "true", powered: "false" } };
blockVariants["spruce_trapdoor_open"] = { base: "spruce_trapdoor", properties: { facing: "north", half: "bottom", open: "true", powered: "false" } };
blockVariants["spruce_trapdoor_s_open"] = { base: "spruce_trapdoor", properties: { facing: "south", half: "bottom", open: "true", powered: "false" } };
blockVariants["spruce_trapdoor_e_open"] = { base: "spruce_trapdoor", properties: { facing: "east", half: "bottom", open: "true", powered: "false" } };
blockVariants["spruce_log_z"] = { base: "spruce_log", properties: { axis: "z" } };
blockVariants["spruce_fence_e1_w1"] = { base: "spruce_fence", properties: { east: "true", north: "false", south: "false", west: "true" } };
blockVariants["jungle_door_w"] = { base: "jungle_door", properties: { facing: "west", half: "lower", hinge: "left", open: "false", powered: "false" } };
blockVariants["jungle_door_w_upper"] = { base: "jungle_door", properties: { facing: "west", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["cyan_bed_e"] = { base: "cyan_bed", properties: { facing: "east", occupied: "false", part: "foot" } };
blockVariants["cyan_bed_e_head"] = { base: "cyan_bed", properties: { facing: "east", occupied: "false", part: "head" } };
blockVariants["jungle_door_w_right"] = { base: "jungle_door", properties: { facing: "west", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["jungle_door_w_upper_right"] = { base: "jungle_door", properties: { facing: "west", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["green_bed_s"] = { base: "green_bed", properties: { facing: "south", occupied: "false", part: "foot" } };
blockVariants["green_bed_s_head"] = { base: "green_bed", properties: { facing: "south", occupied: "false", part: "head" } };
blockVariants["smooth_sandstone_stairs_s"] = { base: "smooth_sandstone_stairs", properties: { facing: "south", half: "bottom", shape: "straight" } };
blockVariants["jungle_door_s"] = { base: "jungle_door", properties: { facing: "south", half: "lower", hinge: "left", open: "false", powered: "false" } };
blockVariants["jungle_door_s_upper"] = { base: "jungle_door", properties: { facing: "south", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["jungle_button_s"] = { base: "jungle_button", properties: { face: "wall", facing: "south", powered: "false" } };
blockVariants["green_bed_head"] = { base: "green_bed", properties: { facing: "north", occupied: "false", part: "head" } };
blockVariants["cyan_bed_w_head"] = { base: "cyan_bed", properties: { facing: "west", occupied: "false", part: "head" } };
blockVariants["cyan_bed_w"] = { base: "cyan_bed", properties: { facing: "west", occupied: "false", part: "foot" } };
blockVariants["jungle_door_upper"] = { base: "jungle_door", properties: { facing: "north", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["lime_bed_s"] = { base: "lime_bed", properties: { facing: "south", occupied: "false", part: "foot" } };
blockVariants["lime_bed_s_head"] = { base: "lime_bed", properties: { facing: "south", occupied: "false", part: "head" } };
blockVariants["sandstone_wall_el_sl"] = { base: "sandstone_wall", properties: { east: "low", north: "none", south: "low", up: "true", west: "none" } };
blockVariants["sandstone_wall_nl_sl_up_no"] = { base: "sandstone_wall", properties: { east: "none", north: "low", south: "low", up: "false", west: "none" } };
blockVariants["sandstone_wall_nl_sl"] = { base: "sandstone_wall", properties: { east: "none", north: "low", south: "low", up: "true", west: "none" } };
blockVariants["sandstone_wall_el_nl"] = { base: "sandstone_wall", properties: { east: "low", north: "low", south: "none", up: "true", west: "none" } };
blockVariants["sandstone_wall_el_up_no_wl"] = { base: "sandstone_wall", properties: { east: "low", north: "none", south: "none", up: "false", west: "low" } };
blockVariants["sandstone_wall_el_wl"] = { base: "sandstone_wall", properties: { east: "low", north: "none", south: "none", up: "true", west: "low" } };
blockVariants["sandstone_stairs_s"] = { base: "sandstone_stairs", properties: { facing: "south", half: "bottom", shape: "straight" } };
blockVariants["jungle_door_right"] = { base: "jungle_door", properties: { facing: "north", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["jungle_door_upper_right"] = { base: "jungle_door", properties: { facing: "north", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["lime_bed_head"] = { base: "lime_bed", properties: { facing: "north", occupied: "false", part: "head" } };
blockVariants["lime_bed_e"] = { base: "lime_bed", properties: { facing: "east", occupied: "false", part: "foot" } };
blockVariants["lime_bed_e_head"] = { base: "lime_bed", properties: { facing: "east", occupied: "false", part: "head" } };
blockVariants["ladder_w"] = { base: "ladder", properties: { facing: "west" } };
blockVariants["jungle_button_w"] = { base: "jungle_button", properties: { face: "wall", facing: "west", powered: "false" } };
blockVariants["jungle_button_e"] = { base: "jungle_button", properties: { face: "wall", facing: "east", powered: "false" } };
blockVariants["lime_bed_w_head"] = { base: "lime_bed", properties: { facing: "west", occupied: "false", part: "head" } };
blockVariants["lime_bed_w"] = { base: "lime_bed", properties: { facing: "west", occupied: "false", part: "foot" } };
blockVariants["jungle_door_e_right"] = { base: "jungle_door", properties: { facing: "east", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["sandstone_wall_sl_wl"] = { base: "sandstone_wall", properties: { east: "none", north: "none", south: "low", up: "true", west: "low" } };
blockVariants["sandstone_wall_nl_wl"] = { base: "sandstone_wall", properties: { east: "none", north: "low", south: "none", up: "true", west: "low" } };
blockVariants["jungle_door_e_upper_right"] = { base: "jungle_door", properties: { facing: "east", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["smoker_s"] = { base: "smoker", properties: { facing: "south", lit: "false" } };
blockVariants["light_blue_glazed_terracotta_s"] = { base: "light_blue_glazed_terracotta", properties: { facing: "south" } };
blockVariants["light_blue_glazed_terracotta_e"] = { base: "light_blue_glazed_terracotta", properties: { facing: "east" } };
blockVariants["light_blue_glazed_terracotta_w"] = { base: "light_blue_glazed_terracotta", properties: { facing: "west" } };
blockVariants["smooth_sandstone_stairs_s_outer_left"] = { base: "smooth_sandstone_stairs", properties: { facing: "south", half: "bottom", shape: "outer_left" } };
blockVariants["smooth_sandstone_stairs_outer_right"] = { base: "smooth_sandstone_stairs", properties: { facing: "north", half: "bottom", shape: "outer_right" } };
blockVariants["smooth_sandstone_stairs_e_outer_right"] = { base: "smooth_sandstone_stairs", properties: { facing: "east", half: "bottom", shape: "outer_right" } };
blockVariants["smooth_sandstone_stairs_e_outer_left"] = { base: "smooth_sandstone_stairs", properties: { facing: "east", half: "bottom", shape: "outer_left" } };
blockVariants["jungle_door_s_right"] = { base: "jungle_door", properties: { facing: "south", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["jungle_door_s_upper_right"] = { base: "jungle_door", properties: { facing: "south", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["loom_e"] = { base: "loom", properties: { facing: "east" } };
blockVariants["jungle_fence_e1_w1"] = { base: "jungle_fence", properties: { east: "true", north: "false", south: "false", west: "true" } };
blockVariants["stone_button_w"] = { base: "stone_button", properties: { face: "wall", facing: "west", powered: "false" } };
blockVariants["granite_stairs_s"] = { base: "granite_stairs", properties: { facing: "south", half: "bottom", shape: "straight" } };
blockVariants["blast_furnace_w"] = { base: "blast_furnace", properties: { facing: "west", lit: "false" } };
blockVariants["hay_block_z"] = { base: "hay_block", properties: { axis: "z" } };
blockVariants["barrel_s"] = { base: "barrel", properties: { facing: "south", open: "false" } };
blockVariants["barrel_e"] = { base: "barrel", properties: { facing: "east", open: "false" } };
blockVariants["barrel_w"] = { base: "barrel", properties: { facing: "west", open: "false" } };
blockVariants["jungle_door_w_open"] = { base: "jungle_door", properties: { facing: "west", half: "lower", hinge: "left", open: "true", powered: "false" } };
blockVariants["jungle_door_w_upper_open"] = { base: "jungle_door", properties: { facing: "west", half: "upper", hinge: "left", open: "true", powered: "false" } };
blockVariants["lectern_e"] = { base: "lectern", properties: { facing: "east", has_book: "false", powered: "false" } };
blockVariants["grindstone_floor_s"] = { base: "grindstone", properties: { face: "floor", facing: "south" } };
blockVariants["smooth_sandstone_stairs_top"] = { base: "smooth_sandstone_stairs", properties: { facing: "north", half: "top", shape: "straight" } };
blockVariants["smooth_sandstone_stairs_s_top"] = { base: "smooth_sandstone_stairs", properties: { facing: "south", half: "top", shape: "straight" } };
blockVariants["lime_glazed_terracotta_w"] = { base: "lime_glazed_terracotta", properties: { facing: "west" } };
blockVariants["lime_glazed_terracotta_e"] = { base: "lime_glazed_terracotta", properties: { facing: "east" } };
blockVariants["lime_glazed_terracotta_s"] = { base: "lime_glazed_terracotta", properties: { facing: "south" } };
blockVariants["smooth_sandstone_stairs_s_inner_left"] = { base: "smooth_sandstone_stairs", properties: { facing: "south", half: "bottom", shape: "inner_left" } };
blockVariants["smooth_sandstone_stairs_e_inner_left"] = { base: "smooth_sandstone_stairs", properties: { facing: "east", half: "bottom", shape: "inner_left" } };
blockVariants["smooth_sandstone_stairs_s_inner_right"] = { base: "smooth_sandstone_stairs", properties: { facing: "south", half: "bottom", shape: "inner_right" } };
blockVariants["smooth_sandstone_stairs_w_inner_right"] = { base: "smooth_sandstone_stairs", properties: { facing: "west", half: "bottom", shape: "inner_right" } };
blockVariants["smooth_sandstone_stairs_w_outer_left"] = { base: "smooth_sandstone_stairs", properties: { facing: "west", half: "bottom", shape: "outer_left" } };
blockVariants["smooth_sandstone_stairs_outer_left"] = { base: "smooth_sandstone_stairs", properties: { facing: "north", half: "bottom", shape: "outer_left" } };
blockVariants["smooth_sandstone_stairs_inner_right"] = { base: "smooth_sandstone_stairs", properties: { facing: "north", half: "bottom", shape: "inner_right" } };
blockVariants["smooth_sandstone_stairs_inner_left"] = { base: "smooth_sandstone_stairs", properties: { facing: "north", half: "bottom", shape: "inner_left" } };
blockVariants["smooth_sandstone_stairs_w_outer_right"] = { base: "smooth_sandstone_stairs", properties: { facing: "west", half: "bottom", shape: "outer_right" } };
blockVariants["smooth_sandstone_stairs_s_outer_right"] = { base: "smooth_sandstone_stairs", properties: { facing: "south", half: "bottom", shape: "outer_right" } };
blockVariants["jungle_trapdoor_w_open"] = { base: "jungle_trapdoor", properties: { facing: "west", half: "bottom", open: "true", powered: "false" } };
blockVariants["jungle_trapdoor_open"] = { base: "jungle_trapdoor", properties: { facing: "north", half: "bottom", open: "true", powered: "false" } };
blockVariants["jungle_trapdoor_s_open"] = { base: "jungle_trapdoor", properties: { facing: "south", half: "bottom", open: "true", powered: "false" } };
blockVariants["jungle_trapdoor_e_open"] = { base: "jungle_trapdoor", properties: { facing: "east", half: "bottom", open: "true", powered: "false" } };
blockVariants["jungle_fence_gate_s_in_wall"] = { base: "jungle_fence_gate", properties: { facing: "south", in_wall: "true", open: "false", powered: "false" } };
blockVariants["smooth_sandstone_stairs_inner_left_wet"] = { base: "smooth_sandstone_stairs", properties: { facing: "north", half: "bottom", shape: "inner_left", waterlogged: "true" } };
blockVariants["smooth_sandstone_stairs_w_inner_left_wet"] = { base: "smooth_sandstone_stairs", properties: { facing: "west", half: "bottom", shape: "inner_left", waterlogged: "true" } };
blockVariants["smooth_sandstone_stairs_e_inner_left_wet"] = { base: "smooth_sandstone_stairs", properties: { facing: "east", half: "bottom", shape: "inner_left", waterlogged: "true" } };
blockVariants["smooth_sandstone_stairs_s_inner_left_wet"] = { base: "smooth_sandstone_stairs", properties: { facing: "south", half: "bottom", shape: "inner_left", waterlogged: "true" } };
blockVariants["smooth_sandstone_stairs_w_inner_right_wet"] = { base: "smooth_sandstone_stairs", properties: { facing: "west", half: "bottom", shape: "inner_right", waterlogged: "true" } };
blockVariants["smooth_sandstone_stairs_s_inner_right_wet"] = { base: "smooth_sandstone_stairs", properties: { facing: "south", half: "bottom", shape: "inner_right", waterlogged: "true" } };
blockVariants["smooth_sandstone_stairs_wet"] = { base: "smooth_sandstone_stairs", properties: { facing: "north", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["smooth_sandstone_stairs_s_wet"] = { base: "smooth_sandstone_stairs", properties: { facing: "south", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["spruce_log_x"] = { base: "spruce_log", properties: { axis: "x" } };
blockVariants["cobblestone_wall_sl_wl"] = { base: "cobblestone_wall", properties: { east: "none", north: "none", south: "low", up: "true", west: "low" } };
blockVariants["cobblestone_wall_el_sl"] = { base: "cobblestone_wall", properties: { east: "low", north: "none", south: "low", up: "true", west: "none" } };
blockVariants["spruce_door_s_right"] = { base: "spruce_door", properties: { facing: "south", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["spruce_trapdoor_w_top_open"] = { base: "spruce_trapdoor", properties: { facing: "west", half: "top", open: "true", powered: "false" } };
blockVariants["spruce_trapdoor_s_top_open"] = { base: "spruce_trapdoor", properties: { facing: "south", half: "top", open: "true", powered: "false" } };
blockVariants["spruce_door_s_upper_right"] = { base: "spruce_door", properties: { facing: "south", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["spruce_trapdoor_e_top_open"] = { base: "spruce_trapdoor", properties: { facing: "east", half: "top", open: "true", powered: "false" } };
blockVariants["purple_bed_s"] = { base: "purple_bed", properties: { facing: "south", occupied: "false", part: "foot" } };
blockVariants["purple_bed_s_head"] = { base: "purple_bed", properties: { facing: "south", occupied: "false", part: "head" } };
blockVariants["spruce_wall_sign_s"] = { base: "spruce_wall_sign", properties: { facing: "south" } };
blockVariants["cobblestone_wall_sl"] = { base: "cobblestone_wall", properties: { east: "none", north: "none", south: "low", up: "true", west: "none" } };
blockVariants["spruce_door_s"] = { base: "spruce_door", properties: { facing: "south", half: "lower", hinge: "left", open: "false", powered: "false" } };
blockVariants["spruce_door_s_upper"] = { base: "spruce_door", properties: { facing: "south", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["cobblestone_wall_st"] = { base: "cobblestone_wall", properties: { east: "none", north: "none", south: "tall", up: "true", west: "none" } };
blockVariants["blue_bed_s"] = { base: "blue_bed", properties: { facing: "south", occupied: "false", part: "foot" } };
blockVariants["blue_bed_s_head"] = { base: "blue_bed", properties: { facing: "south", occupied: "false", part: "head" } };
blockVariants["spruce_door_right"] = { base: "spruce_door", properties: { facing: "north", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["spruce_trapdoor_top_open"] = { base: "spruce_trapdoor", properties: { facing: "north", half: "top", open: "true", powered: "false" } };
blockVariants["spruce_door_upper_right"] = { base: "spruce_door", properties: { facing: "north", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["blue_bed_head"] = { base: "blue_bed", properties: { facing: "north", occupied: "false", part: "head" } };
blockVariants["spruce_door_e"] = { base: "spruce_door", properties: { facing: "east", half: "lower", hinge: "left", open: "false", powered: "false" } };
blockVariants["spruce_door_e_upper"] = { base: "spruce_door", properties: { facing: "east", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["purple_bed_e"] = { base: "purple_bed", properties: { facing: "east", occupied: "false", part: "foot" } };
blockVariants["purple_bed_e_head"] = { base: "purple_bed", properties: { facing: "east", occupied: "false", part: "head" } };
blockVariants["spruce_door_upper"] = { base: "spruce_door", properties: { facing: "north", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["spruce_stairs_e_top_outer_right"] = { base: "spruce_stairs", properties: { facing: "east", half: "top", shape: "outer_right" } };
blockVariants["spruce_stairs_e_top"] = { base: "spruce_stairs", properties: { facing: "east", half: "top", shape: "straight" } };
blockVariants["spruce_stairs_top_outer_right"] = { base: "spruce_stairs", properties: { facing: "north", half: "top", shape: "outer_right" } };
blockVariants["spruce_stairs_s_top"] = { base: "spruce_stairs", properties: { facing: "south", half: "top", shape: "straight" } };
blockVariants["spruce_stairs_top"] = { base: "spruce_stairs", properties: { facing: "north", half: "top", shape: "straight" } };
blockVariants["spruce_stairs_s_top_outer_right"] = { base: "spruce_stairs", properties: { facing: "south", half: "top", shape: "outer_right" } };
blockVariants["spruce_stairs_w_top"] = { base: "spruce_stairs", properties: { facing: "west", half: "top", shape: "straight" } };
blockVariants["spruce_stairs_w_top_outer_right"] = { base: "spruce_stairs", properties: { facing: "west", half: "top", shape: "outer_right" } };
blockVariants["purple_bed_head"] = { base: "purple_bed", properties: { facing: "north", occupied: "false", part: "head" } };
blockVariants["spruce_door_w_right"] = { base: "spruce_door", properties: { facing: "west", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["spruce_door_w_upper_right"] = { base: "spruce_door", properties: { facing: "west", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["blue_bed_e"] = { base: "blue_bed", properties: { facing: "east", occupied: "false", part: "foot" } };
blockVariants["blue_bed_e_head"] = { base: "blue_bed", properties: { facing: "east", occupied: "false", part: "head" } };
blockVariants["purple_bed_w_head"] = { base: "purple_bed", properties: { facing: "west", occupied: "false", part: "head" } };
blockVariants["purple_bed_w"] = { base: "purple_bed", properties: { facing: "west", occupied: "false", part: "foot" } };
blockVariants["spruce_door_e_right"] = { base: "spruce_door", properties: { facing: "east", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["spruce_door_e_upper_right"] = { base: "spruce_door", properties: { facing: "east", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["spruce_trapdoor_s"] = { base: "spruce_trapdoor", properties: { facing: "south", half: "bottom", open: "false", powered: "false" } };
blockVariants["spruce_trapdoor_w"] = { base: "spruce_trapdoor", properties: { facing: "west", half: "bottom", open: "false", powered: "false" } };
blockVariants["cobblestone_stairs_s_top_outer_left"] = { base: "cobblestone_stairs", properties: { facing: "south", half: "top", shape: "outer_left" } };
blockVariants["cobblestone_stairs_e_top"] = { base: "cobblestone_stairs", properties: { facing: "east", half: "top", shape: "straight" } };
blockVariants["cobblestone_stairs_top_outer_right"] = { base: "cobblestone_stairs", properties: { facing: "north", half: "top", shape: "outer_right" } };
blockVariants["cobblestone_stairs_s_top"] = { base: "cobblestone_stairs", properties: { facing: "south", half: "top", shape: "straight" } };
blockVariants["cobblestone_stairs_top"] = { base: "cobblestone_stairs", properties: { facing: "north", half: "top", shape: "straight" } };
blockVariants["cobblestone_stairs_w_top_outer_left"] = { base: "cobblestone_stairs", properties: { facing: "west", half: "top", shape: "outer_left" } };
blockVariants["cobblestone_stairs_w_top"] = { base: "cobblestone_stairs", properties: { facing: "west", half: "top", shape: "straight" } };
blockVariants["cobblestone_stairs_w_top_outer_right"] = { base: "cobblestone_stairs", properties: { facing: "west", half: "top", shape: "outer_right" } };
blockVariants["cobblestone_stairs_e_outer_right"] = { base: "cobblestone_stairs", properties: { facing: "east", half: "bottom", shape: "outer_right" } };
blockVariants["cobblestone_stairs_outer_left"] = { base: "cobblestone_stairs", properties: { facing: "north", half: "bottom", shape: "outer_left" } };
blockVariants["furnace_s"] = { base: "furnace", properties: { facing: "south", lit: "false" } };
blockVariants["spruce_fence_s1_w1"] = { base: "spruce_fence", properties: { east: "false", north: "false", south: "true", west: "true" } };
blockVariants["spruce_fence_e1_n1"] = { base: "spruce_fence", properties: { east: "true", north: "true", south: "false", west: "false" } };
blockVariants["spruce_fence_n1_s1"] = { base: "spruce_fence", properties: { east: "false", north: "true", south: "true", west: "false" } };
blockVariants["spruce_fence_n1_w1"] = { base: "spruce_fence", properties: { east: "false", north: "true", south: "false", west: "true" } };
blockVariants["cobblestone_wall_nt"] = { base: "cobblestone_wall", properties: { east: "none", north: "tall", south: "none", up: "true", west: "none" } };
blockVariants["spruce_fence_e1_s1"] = { base: "spruce_fence", properties: { east: "true", north: "false", south: "true", west: "false" } };
blockVariants["loom_s"] = { base: "loom", properties: { facing: "south" } };
blockVariants["spruce_fence_e1_s1_w1"] = { base: "spruce_fence", properties: { east: "true", north: "false", south: "true", west: "true" } };
blockVariants["cobblestone_wall_nl"] = { base: "cobblestone_wall", properties: { east: "none", north: "low", south: "none", up: "true", west: "none" } };
blockVariants["cobblestone_stairs_e_outer_left"] = { base: "cobblestone_stairs", properties: { facing: "east", half: "bottom", shape: "outer_left" } };
blockVariants["cobblestone_stairs_w_outer_left"] = { base: "cobblestone_stairs", properties: { facing: "west", half: "bottom", shape: "outer_left" } };
blockVariants["cobblestone_wall_wl"] = { base: "cobblestone_wall", properties: { east: "none", north: "none", south: "none", up: "true", west: "low" } };
blockVariants["spruce_door_e_open"] = { base: "spruce_door", properties: { facing: "east", half: "lower", hinge: "left", open: "true", powered: "false" } };
blockVariants["spruce_trapdoor_e"] = { base: "spruce_trapdoor", properties: { facing: "east", half: "bottom", open: "false", powered: "false" } };
blockVariants["spruce_door_e_upper_open"] = { base: "spruce_door", properties: { facing: "east", half: "upper", hinge: "left", open: "true", powered: "false" } };
blockVariants["spruce_trapdoor_top"] = { base: "spruce_trapdoor", properties: { facing: "north", half: "top", open: "false", powered: "false" } };
blockVariants["cobblestone_wall_el"] = { base: "cobblestone_wall", properties: { east: "low", north: "none", south: "none", up: "true", west: "none" } };
blockVariants["lectern_w"] = { base: "lectern", properties: { facing: "west", has_book: "false", powered: "false" } };
blockVariants["spruce_fence_e1_n1_w1"] = { base: "spruce_fence", properties: { east: "true", north: "true", south: "false", west: "true" } };
blockVariants["cobblestone_wall_nl_sl_up_no"] = { base: "cobblestone_wall", properties: { east: "none", north: "low", south: "low", up: "false", west: "none" } };
blockVariants["spruce_wood_z"] = { base: "spruce_wood", properties: { axis: "z" } };
blockVariants["spruce_wood_x"] = { base: "spruce_wood", properties: { axis: "x" } };
blockVariants["ladder_s"] = { base: "ladder", properties: { facing: "south" } };
blockVariants["campfire_e_signal_fire"] = { base: "campfire", properties: { facing: "east", lit: "true", signal_fire: "true" } };
blockVariants["oak_door_e_right"] = { base: "oak_door", properties: { facing: "east", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["oak_stairs_e"] = { base: "oak_stairs", properties: { facing: "east", half: "bottom", shape: "straight" } };
blockVariants["oak_door_e_upper_right"] = { base: "oak_door", properties: { facing: "east", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["oak_stairs_s_outer_left"] = { base: "oak_stairs", properties: { facing: "south", half: "bottom", shape: "outer_left" } };
blockVariants["oak_stairs_e_outer_left"] = { base: "oak_stairs", properties: { facing: "east", half: "bottom", shape: "outer_left" } };
blockVariants["oak_stairs_w_outer_left"] = { base: "oak_stairs", properties: { facing: "west", half: "bottom", shape: "outer_left" } };
blockVariants["oak_stairs_w"] = { base: "oak_stairs", properties: { facing: "west", half: "bottom", shape: "straight" } };
blockVariants["oak_stairs_outer_left"] = { base: "oak_stairs", properties: { facing: "north", half: "bottom", shape: "outer_left" } };
blockVariants["oak_stairs_e_outer_right"] = { base: "oak_stairs", properties: { facing: "east", half: "bottom", shape: "outer_right" } };
blockVariants["oak_stairs_s_outer_right"] = { base: "oak_stairs", properties: { facing: "south", half: "bottom", shape: "outer_right" } };
blockVariants["oak_stairs_w_outer_right"] = { base: "oak_stairs", properties: { facing: "west", half: "bottom", shape: "outer_right" } };
blockVariants["white_bed_e"] = { base: "white_bed", properties: { facing: "east", occupied: "false", part: "foot" } };
blockVariants["white_bed_e_head"] = { base: "white_bed", properties: { facing: "east", occupied: "false", part: "head" } };
blockVariants["yellow_bed_e"] = { base: "yellow_bed", properties: { facing: "east", occupied: "false", part: "foot" } };
blockVariants["yellow_bed_e_head"] = { base: "yellow_bed", properties: { facing: "east", occupied: "false", part: "head" } };
blockVariants["oak_log_x"] = { base: "oak_log", properties: { axis: "x" } };
blockVariants["oak_log_z"] = { base: "oak_log", properties: { axis: "z" } };
blockVariants["oak_stairs_top"] = { base: "oak_stairs", properties: { facing: "north", half: "top", shape: "straight" } };
blockVariants["oak_stairs_s_top"] = { base: "oak_stairs", properties: { facing: "south", half: "top", shape: "straight" } };
blockVariants["oak_fence_n1_s1"] = { base: "oak_fence", properties: { east: "false", north: "true", south: "true", west: "false" } };
blockVariants["oak_door_s_right_open"] = { base: "oak_door", properties: { facing: "south", half: "lower", hinge: "right", open: "true", powered: "false" } };
blockVariants["oak_door_s_upper_right_open"] = { base: "oak_door", properties: { facing: "south", half: "upper", hinge: "right", open: "true", powered: "false" } };
blockVariants["oak_trapdoor_w_top_open"] = { base: "oak_trapdoor", properties: { facing: "west", half: "top", open: "true", powered: "false" } };
blockVariants["oak_trapdoor_top_open"] = { base: "oak_trapdoor", properties: { facing: "north", half: "top", open: "true", powered: "false" } };
blockVariants["oak_trapdoor_s_top_open"] = { base: "oak_trapdoor", properties: { facing: "south", half: "top", open: "true", powered: "false" } };
blockVariants["white_bed_s"] = { base: "white_bed", properties: { facing: "south", occupied: "false", part: "foot" } };
blockVariants["white_bed_s_head"] = { base: "white_bed", properties: { facing: "south", occupied: "false", part: "head" } };
blockVariants["yellow_bed_w_head"] = { base: "yellow_bed", properties: { facing: "west", occupied: "false", part: "head" } };
blockVariants["yellow_bed_w"] = { base: "yellow_bed", properties: { facing: "west", occupied: "false", part: "foot" } };
blockVariants["stripped_oak_log_z"] = { base: "stripped_oak_log", properties: { axis: "z" } };
blockVariants["stripped_oak_log_x"] = { base: "stripped_oak_log", properties: { axis: "x" } };
blockVariants["oak_fence_e1_n1"] = { base: "oak_fence", properties: { east: "true", north: "true", south: "false", west: "false" } };
blockVariants["oak_fence_e1_s1"] = { base: "oak_fence", properties: { east: "true", north: "false", south: "true", west: "false" } };
blockVariants["oak_stairs_w_inner_right"] = { base: "oak_stairs", properties: { facing: "west", half: "bottom", shape: "inner_right" } };
blockVariants["oak_stairs_inner_left"] = { base: "oak_stairs", properties: { facing: "north", half: "bottom", shape: "inner_left" } };
blockVariants["yellow_bed_head"] = { base: "yellow_bed", properties: { facing: "north", occupied: "false", part: "head" } };
blockVariants["yellow_bed_s"] = { base: "yellow_bed", properties: { facing: "south", occupied: "false", part: "foot" } };
blockVariants["yellow_bed_s_head"] = { base: "yellow_bed", properties: { facing: "south", occupied: "false", part: "head" } };
blockVariants["oak_fence_e1_w1"] = { base: "oak_fence", properties: { east: "true", north: "false", south: "false", west: "true" } };
blockVariants["oak_fence_n1_w1"] = { base: "oak_fence", properties: { east: "false", north: "true", south: "false", west: "true" } };
blockVariants["cobblestone_wall_el_sl_wl"] = { base: "cobblestone_wall", properties: { east: "low", north: "none", south: "low", up: "true", west: "low" } };
blockVariants["smoker_w"] = { base: "smoker", properties: { facing: "west", lit: "false" } };
blockVariants["oak_door_w_right"] = { base: "oak_door", properties: { facing: "west", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["oak_fence_s1_w1"] = { base: "oak_fence", properties: { east: "false", north: "false", south: "true", west: "true" } };
blockVariants["oak_door_w_upper_right"] = { base: "oak_door", properties: { facing: "west", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["oak_stairs_e_top"] = { base: "oak_stairs", properties: { facing: "east", half: "top", shape: "straight" } };
blockVariants["smoker_e"] = { base: "smoker", properties: { facing: "east", lit: "false" } };
blockVariants["oak_stairs_s_inner_left"] = { base: "oak_stairs", properties: { facing: "south", half: "bottom", shape: "inner_left" } };
blockVariants["oak_stairs_w_top"] = { base: "oak_stairs", properties: { facing: "west", half: "top", shape: "straight" } };
blockVariants["oak_stairs_e_inner_left"] = { base: "oak_stairs", properties: { facing: "east", half: "bottom", shape: "inner_left" } };
blockVariants["oak_stairs_e_inner_right"] = { base: "oak_stairs", properties: { facing: "east", half: "bottom", shape: "inner_right" } };
blockVariants["oak_stairs_inner_right"] = { base: "oak_stairs", properties: { facing: "north", half: "bottom", shape: "inner_right" } };
blockVariants["oak_stairs_w_inner_left"] = { base: "oak_stairs", properties: { facing: "west", half: "bottom", shape: "inner_left" } };
blockVariants["oak_stairs_s_inner_right"] = { base: "oak_stairs", properties: { facing: "south", half: "bottom", shape: "inner_right" } };
blockVariants["oak_door_w"] = { base: "oak_door", properties: { facing: "west", half: "lower", hinge: "left", open: "false", powered: "false" } };
blockVariants["oak_door_w_upper"] = { base: "oak_door", properties: { facing: "west", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["oak_stairs_outer_right"] = { base: "oak_stairs", properties: { facing: "north", half: "bottom", shape: "outer_right" } };
blockVariants["oak_fence_e1_wet_w1"] = { base: "oak_fence", properties: { east: "true", north: "false", south: "false", waterlogged: "true", west: "true" } };
blockVariants["oak_fence_wet_w1"] = { base: "oak_fence", properties: { east: "false", north: "false", south: "false", waterlogged: "true", west: "true" } };
blockVariants["oak_trapdoor_s_open"] = { base: "oak_trapdoor", properties: { facing: "south", half: "bottom", open: "true", powered: "false" } };
blockVariants["oak_trapdoor_w_open"] = { base: "oak_trapdoor", properties: { facing: "west", half: "bottom", open: "true", powered: "false" } };
blockVariants["oak_trapdoor_open"] = { base: "oak_trapdoor", properties: { facing: "north", half: "bottom", open: "true", powered: "false" } };
blockVariants["lectern_s"] = { base: "lectern", properties: { facing: "south", has_book: "false", powered: "false" } };
blockVariants["grindstone_floor_e"] = { base: "grindstone", properties: { face: "floor", facing: "east" } };
blockVariants["oak_door_s_right"] = { base: "oak_door", properties: { facing: "south", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["oak_door_s_upper_right"] = { base: "oak_door", properties: { facing: "south", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["furnace_w"] = { base: "furnace", properties: { facing: "west", lit: "false" } };
blockVariants["yellow_stained_glass_pane_e1_w1"] = { base: "yellow_stained_glass_pane", properties: { east: "true", north: "false", south: "false", west: "true" } };
blockVariants["yellow_stained_glass_pane_n1_s1"] = { base: "yellow_stained_glass_pane", properties: { east: "false", north: "true", south: "true", west: "false" } };
blockVariants["white_stained_glass_pane_e1_w1"] = { base: "white_stained_glass_pane", properties: { east: "true", north: "false", south: "false", west: "true" } };
blockVariants["white_stained_glass_pane_n1_s1"] = { base: "white_stained_glass_pane", properties: { east: "false", north: "true", south: "true", west: "false" } };
blockVariants["oak_fence_gate_s"] = { base: "oak_fence_gate", properties: { facing: "south", in_wall: "false", open: "false", powered: "false" } };
blockVariants["oak_fence_gate_e"] = { base: "oak_fence_gate", properties: { facing: "east", in_wall: "false", open: "false", powered: "false" } };
blockVariants["oak_trapdoor_e_open"] = { base: "oak_trapdoor", properties: { facing: "east", half: "bottom", open: "true", powered: "false" } };
blockVariants["acacia_fence_n1_w1"] = { base: "acacia_fence", properties: { east: "false", north: "true", south: "false", west: "true" } };
blockVariants["acacia_door_s_right"] = { base: "acacia_door", properties: { facing: "south", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["acacia_door_s_upper_right"] = { base: "acacia_door", properties: { facing: "south", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["acacia_stairs_outer_left"] = { base: "acacia_stairs", properties: { facing: "north", half: "bottom", shape: "outer_left" } };
blockVariants["acacia_stairs_s_outer_left"] = { base: "acacia_stairs", properties: { facing: "south", half: "bottom", shape: "outer_left" } };
blockVariants["acacia_stairs_w_outer_left"] = { base: "acacia_stairs", properties: { facing: "west", half: "bottom", shape: "outer_left" } };
blockVariants["orange_bed_head"] = { base: "orange_bed", properties: { facing: "north", occupied: "false", part: "head" } };
blockVariants["acacia_log_x"] = { base: "acacia_log", properties: { axis: "x" } };
blockVariants["acacia_log_z"] = { base: "acacia_log", properties: { axis: "z" } };
blockVariants["acacia_door_w"] = { base: "acacia_door", properties: { facing: "west", half: "lower", hinge: "left", open: "false", powered: "false" } };
blockVariants["acacia_door_s"] = { base: "acacia_door", properties: { facing: "south", half: "lower", hinge: "left", open: "false", powered: "false" } };
blockVariants["acacia_door_w_upper"] = { base: "acacia_door", properties: { facing: "west", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["acacia_door_s_upper"] = { base: "acacia_door", properties: { facing: "south", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["acacia_fence_n1_s1"] = { base: "acacia_fence", properties: { east: "false", north: "true", south: "true", west: "false" } };
blockVariants["acacia_fence_e1_w1"] = { base: "acacia_fence", properties: { east: "true", north: "false", south: "false", west: "true" } };
blockVariants["acacia_door_e"] = { base: "acacia_door", properties: { facing: "east", half: "lower", hinge: "left", open: "false", powered: "false" } };
blockVariants["acacia_door_e_upper"] = { base: "acacia_door", properties: { facing: "east", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["acacia_stairs_outer_right"] = { base: "acacia_stairs", properties: { facing: "north", half: "bottom", shape: "outer_right" } };
blockVariants["orange_bed_s"] = { base: "orange_bed", properties: { facing: "south", occupied: "false", part: "foot" } };
blockVariants["orange_bed_s_head"] = { base: "orange_bed", properties: { facing: "south", occupied: "false", part: "head" } };
blockVariants["acacia_door_w_right"] = { base: "acacia_door", properties: { facing: "west", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["acacia_door_w_upper_right"] = { base: "acacia_door", properties: { facing: "west", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["orange_bed_e"] = { base: "orange_bed", properties: { facing: "east", occupied: "false", part: "foot" } };
blockVariants["orange_bed_e_head"] = { base: "orange_bed", properties: { facing: "east", occupied: "false", part: "head" } };
blockVariants["acacia_door_upper"] = { base: "acacia_door", properties: { facing: "north", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["acacia_fence_s1_w1"] = { base: "acacia_fence", properties: { east: "false", north: "false", south: "true", west: "true" } };
blockVariants["acacia_door_s_open"] = { base: "acacia_door", properties: { facing: "south", half: "lower", hinge: "left", open: "true", powered: "false" } };
blockVariants["acacia_door_s_upper_open"] = { base: "acacia_door", properties: { facing: "south", half: "upper", hinge: "left", open: "true", powered: "false" } };
blockVariants["acacia_stairs_inner_right"] = { base: "acacia_stairs", properties: { facing: "north", half: "bottom", shape: "inner_right" } };
blockVariants["acacia_stairs_s_inner_right"] = { base: "acacia_stairs", properties: { facing: "south", half: "bottom", shape: "inner_right" } };
blockVariants["acacia_door_s_right_open"] = { base: "acacia_door", properties: { facing: "south", half: "lower", hinge: "right", open: "true", powered: "false" } };
blockVariants["cobblestone_wall_nt_wt"] = { base: "cobblestone_wall", properties: { east: "none", north: "tall", south: "none", up: "true", west: "tall" } };
blockVariants["acacia_door_s_upper_right_open"] = { base: "acacia_door", properties: { facing: "south", half: "upper", hinge: "right", open: "true", powered: "false" } };
blockVariants["acacia_stairs_e_inner_right"] = { base: "acacia_stairs", properties: { facing: "east", half: "bottom", shape: "inner_right" } };
blockVariants["acacia_stairs_e_inner_left"] = { base: "acacia_stairs", properties: { facing: "east", half: "bottom", shape: "inner_left" } };
blockVariants["acacia_stairs_s_inner_left"] = { base: "acacia_stairs", properties: { facing: "south", half: "bottom", shape: "inner_left" } };
blockVariants["acacia_fence_e1_s1"] = { base: "acacia_fence", properties: { east: "true", north: "false", south: "true", west: "false" } };
blockVariants["acacia_fence_e1_n1"] = { base: "acacia_fence", properties: { east: "true", north: "true", south: "false", west: "false" } };
blockVariants["acacia_door_e_right"] = { base: "acacia_door", properties: { facing: "east", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["acacia_door_e_upper_right"] = { base: "acacia_door", properties: { facing: "east", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["acacia_fence_w1"] = { base: "acacia_fence", properties: { east: "false", north: "false", south: "false", west: "true" } };
blockVariants["acacia_fence_e1"] = { base: "acacia_fence", properties: { east: "true", north: "false", south: "false", west: "false" } };
blockVariants["orange_glazed_terracotta_w"] = { base: "orange_glazed_terracotta", properties: { facing: "west" } };
blockVariants["acacia_fence_n1"] = { base: "acacia_fence", properties: { east: "false", north: "true", south: "false", west: "false" } };
blockVariants["acacia_fence_e1_n1_w1"] = { base: "acacia_fence", properties: { east: "true", north: "true", south: "false", west: "true" } };
blockVariants["acacia_door_right"] = { base: "acacia_door", properties: { facing: "north", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["acacia_door_upper_right"] = { base: "acacia_door", properties: { facing: "north", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["yellow_glazed_terracotta_s"] = { base: "yellow_glazed_terracotta", properties: { facing: "south" } };
blockVariants["yellow_glazed_terracotta_e"] = { base: "yellow_glazed_terracotta", properties: { facing: "east" } };
blockVariants["stripped_acacia_log_x"] = { base: "stripped_acacia_log", properties: { axis: "x" } };
blockVariants["acacia_fence_s1"] = { base: "acacia_fence", properties: { east: "false", north: "false", south: "true", west: "false" } };
blockVariants["grindstone_e"] = { base: "grindstone", properties: { face: "wall", facing: "east" } };
blockVariants["orange_stained_glass_pane_e1_w1"] = { base: "orange_stained_glass_pane", properties: { east: "true", north: "false", south: "false", west: "true" } };
blockVariants["orange_stained_glass_pane_n1_s1"] = { base: "orange_stained_glass_pane", properties: { east: "false", north: "true", south: "true", west: "false" } };
blockVariants["acacia_fence_gate_s"] = { base: "acacia_fence_gate", properties: { facing: "south", in_wall: "false", open: "false", powered: "false" } };
blockVariants["blue_bed_w_head"] = { base: "blue_bed", properties: { facing: "west", occupied: "false", part: "head" } };
blockVariants["blue_bed_w"] = { base: "blue_bed", properties: { facing: "west", occupied: "false", part: "foot" } };
blockVariants["cobblestone_wall_et_st"] = { base: "cobblestone_wall", properties: { east: "tall", north: "none", south: "tall", up: "true", west: "none" } };
blockVariants["red_bed_e"] = { base: "red_bed", properties: { facing: "east", occupied: "false", part: "foot" } };
blockVariants["red_bed_e_head"] = { base: "red_bed", properties: { facing: "east", occupied: "false", part: "head" } };
blockVariants["stripped_spruce_log_x"] = { base: "stripped_spruce_log", properties: { axis: "x" } };
blockVariants["stripped_spruce_log_z"] = { base: "stripped_spruce_log", properties: { axis: "z" } };
blockVariants["cobblestone_wall_nl_wl"] = { base: "cobblestone_wall", properties: { east: "none", north: "low", south: "none", up: "true", west: "low" } };
blockVariants["white_bed_w_head"] = { base: "white_bed", properties: { facing: "west", occupied: "false", part: "head" } };
blockVariants["white_bed_w"] = { base: "white_bed", properties: { facing: "west", occupied: "false", part: "foot" } };
blockVariants["red_bed_s"] = { base: "red_bed", properties: { facing: "south", occupied: "false", part: "foot" } };
blockVariants["red_bed_s_head"] = { base: "red_bed", properties: { facing: "south", occupied: "false", part: "head" } };
blockVariants["furnace_e"] = { base: "furnace", properties: { facing: "east", lit: "false" } };
blockVariants["diorite_stairs_s"] = { base: "diorite_stairs", properties: { facing: "south", half: "bottom", shape: "straight" } };
blockVariants["spruce_fence_e1_n1_s1"] = { base: "spruce_fence", properties: { east: "true", north: "true", south: "true", west: "false" } };
blockVariants["spruce_stairs_e_outer_right"] = { base: "spruce_stairs", properties: { facing: "east", half: "bottom", shape: "outer_right" } };
blockVariants["spruce_door_s_open"] = { base: "spruce_door", properties: { facing: "south", half: "lower", hinge: "left", open: "true", powered: "false" } };
blockVariants["spruce_door_s_upper_open"] = { base: "spruce_door", properties: { facing: "south", half: "upper", hinge: "left", open: "true", powered: "false" } };
blockVariants["diorite_wall_nl_sl"] = { base: "diorite_wall", properties: { east: "none", north: "low", south: "low", up: "true", west: "none" } };
blockVariants["spruce_door_e_right_open"] = { base: "spruce_door", properties: { facing: "east", half: "lower", hinge: "right", open: "true", powered: "false" } };
blockVariants["spruce_door_e_upper_right_open"] = { base: "spruce_door", properties: { facing: "east", half: "upper", hinge: "right", open: "true", powered: "false" } };
blockVariants["diorite_wall_el"] = { base: "diorite_wall", properties: { east: "low", north: "none", south: "none", up: "true", west: "none" } };
blockVariants["diorite_wall_et"] = { base: "diorite_wall", properties: { east: "tall", north: "none", south: "none", up: "true", west: "none" } };
blockVariants["diorite_stairs_e"] = { base: "diorite_stairs", properties: { facing: "east", half: "bottom", shape: "straight" } };
blockVariants["diorite_wall_el_up_no_wl"] = { base: "diorite_wall", properties: { east: "low", north: "none", south: "none", up: "false", west: "low" } };
blockVariants["spruce_fence_n1_s1_w1"] = { base: "spruce_fence", properties: { east: "false", north: "true", south: "true", west: "true" } };
blockVariants["spruce_fence_gate_e"] = { base: "spruce_fence_gate", properties: { facing: "east", in_wall: "false", open: "false", powered: "false" } };
blockVariants["spruce_stairs_w_inner_right_wet"] = { base: "spruce_stairs", properties: { facing: "west", half: "bottom", shape: "inner_right", waterlogged: "true" } };
blockVariants["spruce_stairs_s_inner_right_wet"] = { base: "spruce_stairs", properties: { facing: "south", half: "bottom", shape: "inner_right", waterlogged: "true" } };
blockVariants["spruce_stairs_inner_right_wet"] = { base: "spruce_stairs", properties: { facing: "north", half: "bottom", shape: "inner_right", waterlogged: "true" } };
blockVariants["spruce_stairs_e_inner_right_wet"] = { base: "spruce_stairs", properties: { facing: "east", half: "bottom", shape: "inner_right", waterlogged: "true" } };
blockVariants["spruce_fence_gate_s"] = { base: "spruce_fence_gate", properties: { facing: "south", in_wall: "false", open: "false", powered: "false" } };
blockVariants["stone_brick_stairs_s_outer_left"] = { base: "stone_brick_stairs", properties: { facing: "south", half: "bottom", shape: "outer_left" } };
blockVariants["stone_brick_stairs_e"] = { base: "stone_brick_stairs", properties: { facing: "east", half: "bottom", shape: "straight" } };
blockVariants["stone_brick_stairs_outer_right"] = { base: "stone_brick_stairs", properties: { facing: "north", half: "bottom", shape: "outer_right" } };
blockVariants["stone_brick_stairs_s"] = { base: "stone_brick_stairs", properties: { facing: "south", half: "bottom", shape: "straight" } };
blockVariants["stone_brick_wall_sl"] = { base: "stone_brick_wall", properties: { east: "none", north: "none", south: "low", up: "true", west: "none" } };
blockVariants["stone_brick_wall_nt"] = { base: "stone_brick_wall", properties: { east: "none", north: "tall", south: "none", up: "true", west: "none" } };
blockVariants["stone_brick_stairs_w"] = { base: "stone_brick_stairs", properties: { facing: "west", half: "bottom", shape: "straight" } };
blockVariants["stone_brick_stairs_w_outer_right"] = { base: "stone_brick_stairs", properties: { facing: "west", half: "bottom", shape: "outer_right" } };
blockVariants["stone_brick_stairs_w_outer_left"] = { base: "stone_brick_stairs", properties: { facing: "west", half: "bottom", shape: "outer_left" } };
blockVariants["stone_brick_stairs_w_inner_left"] = { base: "stone_brick_stairs", properties: { facing: "west", half: "bottom", shape: "inner_left" } };
blockVariants["stone_brick_stairs_s_outer_right"] = { base: "stone_brick_stairs", properties: { facing: "south", half: "bottom", shape: "outer_right" } };
blockVariants["stone_brick_stairs_outer_left"] = { base: "stone_brick_stairs", properties: { facing: "north", half: "bottom", shape: "outer_left" } };
blockVariants["stone_brick_stairs_e_top"] = { base: "stone_brick_stairs", properties: { facing: "east", half: "top", shape: "straight" } };
blockVariants["jungle_log_x"] = { base: "jungle_log", properties: { axis: "x" } };
blockVariants["dark_oak_log_x"] = { base: "dark_oak_log", properties: { axis: "x" } };
blockVariants["jungle_stairs_s_top_outer_right"] = { base: "jungle_stairs", properties: { facing: "south", half: "top", shape: "outer_right" } };
blockVariants["oak_stairs_s_top_outer_right"] = { base: "oak_stairs", properties: { facing: "south", half: "top", shape: "outer_right" } };
blockVariants["dark_oak_stairs_s_top_outer_right"] = { base: "dark_oak_stairs", properties: { facing: "south", half: "top", shape: "outer_right" } };
blockVariants["birch_stairs_s_top_outer_right"] = { base: "birch_stairs", properties: { facing: "south", half: "top", shape: "outer_right" } };
blockVariants["jungle_stairs_top_outer_right"] = { base: "jungle_stairs", properties: { facing: "north", half: "top", shape: "outer_right" } };
blockVariants["oak_stairs_top_outer_right"] = { base: "oak_stairs", properties: { facing: "north", half: "top", shape: "outer_right" } };
blockVariants["dark_oak_stairs_top_outer_right"] = { base: "dark_oak_stairs", properties: { facing: "north", half: "top", shape: "outer_right" } };
blockVariants["birch_stairs_top_outer_right"] = { base: "birch_stairs", properties: { facing: "north", half: "top", shape: "outer_right" } };
blockVariants["oak_stairs_e_top_outer_right"] = { base: "oak_stairs", properties: { facing: "east", half: "top", shape: "outer_right" } };
blockVariants["jungle_stairs_e_top_outer_right"] = { base: "jungle_stairs", properties: { facing: "east", half: "top", shape: "outer_right" } };
blockVariants["dark_oak_stairs_e_top_outer_right"] = { base: "dark_oak_stairs", properties: { facing: "east", half: "top", shape: "outer_right" } };
blockVariants["oak_stairs_w_top_outer_right"] = { base: "oak_stairs", properties: { facing: "west", half: "top", shape: "outer_right" } };
blockVariants["jungle_stairs_w_top_outer_right"] = { base: "jungle_stairs", properties: { facing: "west", half: "top", shape: "outer_right" } };
blockVariants["dark_oak_stairs_w_top_outer_right"] = { base: "dark_oak_stairs", properties: { facing: "west", half: "top", shape: "outer_right" } };
blockVariants["jungle_stairs_w_outer_right"] = { base: "jungle_stairs", properties: { facing: "west", half: "bottom", shape: "outer_right" } };
blockVariants["dark_oak_stairs_w_outer_right"] = { base: "dark_oak_stairs", properties: { facing: "west", half: "bottom", shape: "outer_right" } };
blockVariants["dark_oak_door_s_right"] = { base: "dark_oak_door", properties: { facing: "south", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["jungle_stairs_e_outer_right"] = { base: "jungle_stairs", properties: { facing: "east", half: "bottom", shape: "outer_right" } };
blockVariants["dark_oak_stairs_e_outer_right"] = { base: "dark_oak_stairs", properties: { facing: "east", half: "bottom", shape: "outer_right" } };
blockVariants["dark_oak_door_e_upper_right"] = { base: "dark_oak_door", properties: { facing: "east", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["oak_trapdoor_e"] = { base: "oak_trapdoor", properties: { facing: "east", half: "bottom", open: "false", powered: "false" } };
blockVariants["jungle_trapdoor_e"] = { base: "jungle_trapdoor", properties: { facing: "east", half: "bottom", open: "false", powered: "false" } };
blockVariants["dark_oak_trapdoor_e"] = { base: "dark_oak_trapdoor", properties: { facing: "east", half: "bottom", open: "false", powered: "false" } };
blockVariants["oak_trapdoor_s"] = { base: "oak_trapdoor", properties: { facing: "south", half: "bottom", open: "false", powered: "false" } };
blockVariants["jungle_trapdoor_s"] = { base: "jungle_trapdoor", properties: { facing: "south", half: "bottom", open: "false", powered: "false" } };
blockVariants["dark_oak_trapdoor_s"] = { base: "dark_oak_trapdoor", properties: { facing: "south", half: "bottom", open: "false", powered: "false" } };
blockVariants["oak_trapdoor_w"] = { base: "oak_trapdoor", properties: { facing: "west", half: "bottom", open: "false", powered: "false" } };
blockVariants["jungle_trapdoor_w"] = { base: "jungle_trapdoor", properties: { facing: "west", half: "bottom", open: "false", powered: "false" } };
blockVariants["dark_oak_trapdoor_w"] = { base: "dark_oak_trapdoor", properties: { facing: "west", half: "bottom", open: "false", powered: "false" } };
blockVariants["jungle_stairs_s_outer_right"] = { base: "jungle_stairs", properties: { facing: "south", half: "bottom", shape: "outer_right" } };
blockVariants["dark_oak_stairs_s_outer_right"] = { base: "dark_oak_stairs", properties: { facing: "south", half: "bottom", shape: "outer_right" } };
blockVariants["birch_stairs_s_outer_right"] = { base: "birch_stairs", properties: { facing: "south", half: "bottom", shape: "outer_right" } };
blockVariants["jungle_stairs_outer_right"] = { base: "jungle_stairs", properties: { facing: "north", half: "bottom", shape: "outer_right" } };
blockVariants["dark_oak_stairs_outer_right"] = { base: "dark_oak_stairs", properties: { facing: "north", half: "bottom", shape: "outer_right" } };
blockVariants["birch_stairs_outer_right"] = { base: "birch_stairs", properties: { facing: "north", half: "bottom", shape: "outer_right" } };
blockVariants["birch_stairs_w_top_outer_right"] = { base: "birch_stairs", properties: { facing: "west", half: "top", shape: "outer_right" } };
blockVariants["birch_stairs_e_top_outer_right"] = { base: "birch_stairs", properties: { facing: "east", half: "top", shape: "outer_right" } };
blockVariants["birch_stairs_w_outer_right"] = { base: "birch_stairs", properties: { facing: "west", half: "bottom", shape: "outer_right" } };
blockVariants["birch_stairs_e_outer_right"] = { base: "birch_stairs", properties: { facing: "east", half: "bottom", shape: "outer_right" } };
blockVariants["dark_oak_trapdoor_e_open"] = { base: "dark_oak_trapdoor", properties: { facing: "east", half: "bottom", open: "true", powered: "false" } };
blockVariants["oak_trapdoor_e_top_open"] = { base: "oak_trapdoor", properties: { facing: "east", half: "top", open: "true", powered: "false" } };
blockVariants["jungle_trapdoor_e_top_open"] = { base: "jungle_trapdoor", properties: { facing: "east", half: "top", open: "true", powered: "false" } };
blockVariants["dark_oak_trapdoor_e_top_open"] = { base: "dark_oak_trapdoor", properties: { facing: "east", half: "top", open: "true", powered: "false" } };
blockVariants["jungle_door_e_upper"] = { base: "jungle_door", properties: { facing: "east", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["dark_oak_door_e_upper"] = { base: "dark_oak_door", properties: { facing: "east", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["oak_trapdoor_s_top"] = { base: "oak_trapdoor", properties: { facing: "south", half: "top", open: "false", powered: "false" } };
blockVariants["jungle_trapdoor_s_top"] = { base: "jungle_trapdoor", properties: { facing: "south", half: "top", open: "false", powered: "false" } };
blockVariants["dark_oak_trapdoor_s_top"] = { base: "dark_oak_trapdoor", properties: { facing: "south", half: "top", open: "false", powered: "false" } };
blockVariants["spruce_trapdoor_s_top"] = { base: "spruce_trapdoor", properties: { facing: "south", half: "top", open: "false", powered: "false" } };
blockVariants["oak_trapdoor_top"] = { base: "oak_trapdoor", properties: { facing: "north", half: "top", open: "false", powered: "false" } };
blockVariants["jungle_trapdoor_top"] = { base: "jungle_trapdoor", properties: { facing: "north", half: "top", open: "false", powered: "false" } };
blockVariants["dark_oak_trapdoor_top"] = { base: "dark_oak_trapdoor", properties: { facing: "north", half: "top", open: "false", powered: "false" } };
blockVariants["oak_trapdoor_e_top"] = { base: "oak_trapdoor", properties: { facing: "east", half: "top", open: "false", powered: "false" } };
blockVariants["jungle_trapdoor_e_top"] = { base: "jungle_trapdoor", properties: { facing: "east", half: "top", open: "false", powered: "false" } };
blockVariants["dark_oak_trapdoor_e_top"] = { base: "dark_oak_trapdoor", properties: { facing: "east", half: "top", open: "false", powered: "false" } };
blockVariants["spruce_trapdoor_e_top"] = { base: "spruce_trapdoor", properties: { facing: "east", half: "top", open: "false", powered: "false" } };
blockVariants["oak_trapdoor_w_top"] = { base: "oak_trapdoor", properties: { facing: "west", half: "top", open: "false", powered: "false" } };
blockVariants["jungle_trapdoor_w_top"] = { base: "jungle_trapdoor", properties: { facing: "west", half: "top", open: "false", powered: "false" } };
blockVariants["dark_oak_trapdoor_w_top"] = { base: "dark_oak_trapdoor", properties: { facing: "west", half: "top", open: "false", powered: "false" } };
blockVariants["spruce_trapdoor_w_top"] = { base: "spruce_trapdoor", properties: { facing: "west", half: "top", open: "false", powered: "false" } };
blockVariants["oak_stairs_top_outer_left"] = { base: "oak_stairs", properties: { facing: "north", half: "top", shape: "outer_left" } };
blockVariants["jungle_stairs_e_top"] = { base: "jungle_stairs", properties: { facing: "east", half: "top", shape: "straight" } };
blockVariants["jungle_stairs_w_top"] = { base: "jungle_stairs", properties: { facing: "west", half: "top", shape: "straight" } };
blockVariants["jungle_stairs_w"] = { base: "jungle_stairs", properties: { facing: "west", half: "bottom", shape: "straight" } };
blockVariants["jungle_stairs_s_top"] = { base: "jungle_stairs", properties: { facing: "south", half: "top", shape: "straight" } };
blockVariants["jungle_stairs_top"] = { base: "jungle_stairs", properties: { facing: "north", half: "top", shape: "straight" } };
blockVariants["jungle_stairs_e"] = { base: "jungle_stairs", properties: { facing: "east", half: "bottom", shape: "straight" } };
blockVariants["jungle_stairs_top_outer_left"] = { base: "jungle_stairs", properties: { facing: "north", half: "top", shape: "outer_left" } };
blockVariants["jungle_stairs_s"] = { base: "jungle_stairs", properties: { facing: "south", half: "bottom", shape: "straight" } };
blockVariants["jungle_fence_n1_w1"] = { base: "jungle_fence", properties: { east: "false", north: "true", south: "false", west: "true" } };
blockVariants["jungle_fence_s1_w1"] = { base: "jungle_fence", properties: { east: "false", north: "false", south: "true", west: "true" } };
blockVariants["jungle_fence_w1"] = { base: "jungle_fence", properties: { east: "false", north: "false", south: "false", west: "true" } };
blockVariants["jungle_fence_e1"] = { base: "jungle_fence", properties: { east: "true", north: "false", south: "false", west: "false" } };
blockVariants["jungle_fence_e1_n1"] = { base: "jungle_fence", properties: { east: "true", north: "true", south: "false", west: "false" } };
blockVariants["jungle_fence_e1_s1"] = { base: "jungle_fence", properties: { east: "true", north: "false", south: "true", west: "false" } };
blockVariants["dark_oak_stairs_e_top"] = { base: "dark_oak_stairs", properties: { facing: "east", half: "top", shape: "straight" } };
blockVariants["dark_oak_stairs_w_top"] = { base: "dark_oak_stairs", properties: { facing: "west", half: "top", shape: "straight" } };
blockVariants["dark_oak_stairs_w"] = { base: "dark_oak_stairs", properties: { facing: "west", half: "bottom", shape: "straight" } };
blockVariants["dark_oak_stairs_s_top"] = { base: "dark_oak_stairs", properties: { facing: "south", half: "top", shape: "straight" } };
blockVariants["dark_oak_stairs_top"] = { base: "dark_oak_stairs", properties: { facing: "north", half: "top", shape: "straight" } };
blockVariants["jungle_fence_n1_s1"] = { base: "jungle_fence", properties: { east: "false", north: "true", south: "true", west: "false" } };
blockVariants["dark_oak_stairs_e"] = { base: "dark_oak_stairs", properties: { facing: "east", half: "bottom", shape: "straight" } };
blockVariants["dark_oak_stairs_top_outer_left"] = { base: "dark_oak_stairs", properties: { facing: "north", half: "top", shape: "outer_left" } };
blockVariants["jungle_fence_n1"] = { base: "jungle_fence", properties: { east: "false", north: "true", south: "false", west: "false" } };
blockVariants["jungle_fence_s1"] = { base: "jungle_fence", properties: { east: "false", north: "false", south: "true", west: "false" } };
blockVariants["dark_oak_stairs_s"] = { base: "dark_oak_stairs", properties: { facing: "south", half: "bottom", shape: "straight" } };
blockVariants["dark_oak_fence_n1_w1"] = { base: "dark_oak_fence", properties: { east: "false", north: "true", south: "false", west: "true" } };
blockVariants["dark_oak_fence_s1_w1"] = { base: "dark_oak_fence", properties: { east: "false", north: "false", south: "true", west: "true" } };
blockVariants["dark_oak_fence_w1"] = { base: "dark_oak_fence", properties: { east: "false", north: "false", south: "false", west: "true" } };
blockVariants["dark_oak_fence_e1"] = { base: "dark_oak_fence", properties: { east: "true", north: "false", south: "false", west: "false" } };
blockVariants["dark_oak_fence_e1_n1"] = { base: "dark_oak_fence", properties: { east: "true", north: "true", south: "false", west: "false" } };
blockVariants["dark_oak_fence_e1_s1"] = { base: "dark_oak_fence", properties: { east: "true", north: "false", south: "true", west: "false" } };
blockVariants["spruce_stairs_top_outer_left"] = { base: "spruce_stairs", properties: { facing: "north", half: "top", shape: "outer_left" } };
blockVariants["dark_oak_fence_n1_s1"] = { base: "dark_oak_fence", properties: { east: "false", north: "true", south: "true", west: "false" } };
blockVariants["dark_oak_fence_n1"] = { base: "dark_oak_fence", properties: { east: "false", north: "true", south: "false", west: "false" } };
blockVariants["dark_oak_fence_s1"] = { base: "dark_oak_fence", properties: { east: "false", north: "false", south: "true", west: "false" } };
blockVariants["dark_oak_fence_e1_w1"] = { base: "dark_oak_fence", properties: { east: "true", north: "false", south: "false", west: "true" } };
blockVariants["birch_stairs_s_top"] = { base: "birch_stairs", properties: { facing: "south", half: "top", shape: "straight" } };
blockVariants["birch_stairs_top"] = { base: "birch_stairs", properties: { facing: "north", half: "top", shape: "straight" } };
blockVariants["birch_fence_n1_s1"] = { base: "birch_fence", properties: { east: "false", north: "true", south: "true", west: "false" } };
blockVariants["birch_fence_n1"] = { base: "birch_fence", properties: { east: "false", north: "true", south: "false", west: "false" } };
blockVariants["birch_fence_s1"] = { base: "birch_fence", properties: { east: "false", north: "false", south: "true", west: "false" } };
blockVariants["birch_stairs_s"] = { base: "birch_stairs", properties: { facing: "south", half: "bottom", shape: "straight" } };
blockVariants["birch_stairs_w_top"] = { base: "birch_stairs", properties: { facing: "west", half: "top", shape: "straight" } };
blockVariants["birch_fence_e1"] = { base: "birch_fence", properties: { east: "true", north: "false", south: "false", west: "false" } };
blockVariants["birch_fence_e1_s1"] = { base: "birch_fence", properties: { east: "true", north: "false", south: "true", west: "false" } };
blockVariants["birch_fence_w1"] = { base: "birch_fence", properties: { east: "false", north: "false", south: "false", west: "true" } };
blockVariants["birch_fence_s1_w1"] = { base: "birch_fence", properties: { east: "false", north: "false", south: "true", west: "true" } };
blockVariants["birch_stairs_e_top"] = { base: "birch_stairs", properties: { facing: "east", half: "top", shape: "straight" } };
blockVariants["birch_fence_e1_n1"] = { base: "birch_fence", properties: { east: "true", north: "true", south: "false", west: "false" } };
blockVariants["birch_fence_e1_w1"] = { base: "birch_fence", properties: { east: "true", north: "false", south: "false", west: "true" } };
blockVariants["birch_fence_n1_w1"] = { base: "birch_fence", properties: { east: "false", north: "true", south: "false", west: "true" } };
blockVariants["jungle_stairs_outer_left"] = { base: "jungle_stairs", properties: { facing: "north", half: "bottom", shape: "outer_left" } };
blockVariants["dark_oak_stairs_outer_left"] = { base: "dark_oak_stairs", properties: { facing: "north", half: "bottom", shape: "outer_left" } };
blockVariants["spruce_stairs_outer_left"] = { base: "spruce_stairs", properties: { facing: "north", half: "bottom", shape: "outer_left" } };
blockVariants["birch_stairs_w"] = { base: "birch_stairs", properties: { facing: "west", half: "bottom", shape: "straight" } };
blockVariants["birch_stairs_e"] = { base: "birch_stairs", properties: { facing: "east", half: "bottom", shape: "straight" } };
blockVariants["oak_fence_e1_n1_w1"] = { base: "oak_fence", properties: { east: "true", north: "true", south: "false", west: "true" } };
blockVariants["oak_fence_e1_s1_w1"] = { base: "oak_fence", properties: { east: "true", north: "false", south: "true", west: "true" } };
blockVariants["jungle_fence_e1_n1_w1"] = { base: "jungle_fence", properties: { east: "true", north: "true", south: "false", west: "true" } };
blockVariants["jungle_fence_e1_s1_w1"] = { base: "jungle_fence", properties: { east: "true", north: "false", south: "true", west: "true" } };
blockVariants["jungle_fence_e1_n1_s1"] = { base: "jungle_fence", properties: { east: "true", north: "true", south: "true", west: "false" } };
blockVariants["dark_oak_fence_e1_n1_w1"] = { base: "dark_oak_fence", properties: { east: "true", north: "true", south: "false", west: "true" } };
blockVariants["dark_oak_fence_e1_s1_w1"] = { base: "dark_oak_fence", properties: { east: "true", north: "false", south: "true", west: "true" } };
blockVariants["oak_fence_e1_n1_s1"] = { base: "oak_fence", properties: { east: "true", north: "true", south: "true", west: "false" } };
blockVariants["dark_oak_fence_e1_n1_s1"] = { base: "dark_oak_fence", properties: { east: "true", north: "true", south: "true", west: "false" } };
blockVariants["birch_fence_e1_n1_s1"] = { base: "birch_fence", properties: { east: "true", north: "true", south: "true", west: "false" } };
blockVariants["oak_stairs_e_top_outer_left"] = { base: "oak_stairs", properties: { facing: "east", half: "top", shape: "outer_left" } };
blockVariants["jungle_stairs_e_top_outer_left"] = { base: "jungle_stairs", properties: { facing: "east", half: "top", shape: "outer_left" } };
blockVariants["dark_oak_stairs_e_top_outer_left"] = { base: "dark_oak_stairs", properties: { facing: "east", half: "top", shape: "outer_left" } };
blockVariants["spruce_stairs_e_top_outer_left"] = { base: "spruce_stairs", properties: { facing: "east", half: "top", shape: "outer_left" } };
blockVariants["spruce_stairs_s_top_wet"] = { base: "spruce_stairs", properties: { facing: "south", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["jungle_stairs_s_top_wet"] = { base: "jungle_stairs", properties: { facing: "south", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["oak_stairs_s_top_wet"] = { base: "oak_stairs", properties: { facing: "south", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["dark_oak_stairs_s_top_wet"] = { base: "dark_oak_stairs", properties: { facing: "south", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["birch_stairs_s_top_wet"] = { base: "birch_stairs", properties: { facing: "south", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["spruce_stairs_top_wet"] = { base: "spruce_stairs", properties: { facing: "north", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["jungle_stairs_top_wet"] = { base: "jungle_stairs", properties: { facing: "north", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["oak_stairs_top_wet"] = { base: "oak_stairs", properties: { facing: "north", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["dark_oak_stairs_top_wet"] = { base: "dark_oak_stairs", properties: { facing: "north", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["birch_stairs_top_wet"] = { base: "birch_stairs", properties: { facing: "north", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["oak_stairs_e_top_wet"] = { base: "oak_stairs", properties: { facing: "east", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["jungle_stairs_e_top_wet"] = { base: "jungle_stairs", properties: { facing: "east", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["dark_oak_stairs_e_top_wet"] = { base: "dark_oak_stairs", properties: { facing: "east", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["spruce_stairs_e_top_wet"] = { base: "spruce_stairs", properties: { facing: "east", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["oak_stairs_w_top_wet"] = { base: "oak_stairs", properties: { facing: "west", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["jungle_stairs_w_top_wet"] = { base: "jungle_stairs", properties: { facing: "west", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["dark_oak_stairs_w_top_wet"] = { base: "dark_oak_stairs", properties: { facing: "west", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["spruce_stairs_w_top_wet"] = { base: "spruce_stairs", properties: { facing: "west", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["oak_stairs_w_wet"] = { base: "oak_stairs", properties: { facing: "west", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["jungle_stairs_w_wet"] = { base: "jungle_stairs", properties: { facing: "west", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["dark_oak_stairs_w_wet"] = { base: "dark_oak_stairs", properties: { facing: "west", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["spruce_stairs_w_wet"] = { base: "spruce_stairs", properties: { facing: "west", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["oak_stairs_top_outer_right_wet"] = { base: "oak_stairs", properties: { facing: "north", half: "top", shape: "outer_right", waterlogged: "true" } };
blockVariants["jungle_stairs_top_outer_right_wet"] = { base: "jungle_stairs", properties: { facing: "north", half: "top", shape: "outer_right", waterlogged: "true" } };
blockVariants["dark_oak_stairs_top_outer_right_wet"] = { base: "dark_oak_stairs", properties: { facing: "north", half: "top", shape: "outer_right", waterlogged: "true" } };
blockVariants["spruce_stairs_top_outer_right_wet"] = { base: "spruce_stairs", properties: { facing: "north", half: "top", shape: "outer_right", waterlogged: "true" } };
blockVariants["spruce_fence_n1_s1_wet"] = { base: "spruce_fence", properties: { east: "false", north: "true", south: "true", waterlogged: "true", west: "false" } };
blockVariants["jungle_fence_n1_s1_wet"] = { base: "jungle_fence", properties: { east: "false", north: "true", south: "true", waterlogged: "true", west: "false" } };
blockVariants["oak_fence_n1_s1_wet"] = { base: "oak_fence", properties: { east: "false", north: "true", south: "true", waterlogged: "true", west: "false" } };
blockVariants["dark_oak_fence_n1_s1_wet"] = { base: "dark_oak_fence", properties: { east: "false", north: "true", south: "true", waterlogged: "true", west: "false" } };
blockVariants["birch_fence_n1_s1_wet"] = { base: "birch_fence", properties: { east: "false", north: "true", south: "true", waterlogged: "true", west: "false" } };
blockVariants["oak_stairs_e_wet"] = { base: "oak_stairs", properties: { facing: "east", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["jungle_stairs_e_wet"] = { base: "jungle_stairs", properties: { facing: "east", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["dark_oak_stairs_e_wet"] = { base: "dark_oak_stairs", properties: { facing: "east", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["spruce_stairs_e_wet"] = { base: "spruce_stairs", properties: { facing: "east", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["oak_stairs_top_outer_left_wet"] = { base: "oak_stairs", properties: { facing: "north", half: "top", shape: "outer_left", waterlogged: "true" } };
blockVariants["jungle_stairs_top_outer_left_wet"] = { base: "jungle_stairs", properties: { facing: "north", half: "top", shape: "outer_left", waterlogged: "true" } };
blockVariants["dark_oak_stairs_top_outer_left_wet"] = { base: "dark_oak_stairs", properties: { facing: "north", half: "top", shape: "outer_left", waterlogged: "true" } };
blockVariants["spruce_stairs_top_outer_left_wet"] = { base: "spruce_stairs", properties: { facing: "north", half: "top", shape: "outer_left", waterlogged: "true" } };
blockVariants["spruce_fence_n1_wet"] = { base: "spruce_fence", properties: { east: "false", north: "true", south: "false", waterlogged: "true", west: "false" } };
blockVariants["jungle_fence_n1_wet"] = { base: "jungle_fence", properties: { east: "false", north: "true", south: "false", waterlogged: "true", west: "false" } };
blockVariants["oak_fence_n1_wet"] = { base: "oak_fence", properties: { east: "false", north: "true", south: "false", waterlogged: "true", west: "false" } };
blockVariants["dark_oak_fence_n1_wet"] = { base: "dark_oak_fence", properties: { east: "false", north: "true", south: "false", waterlogged: "true", west: "false" } };
blockVariants["birch_fence_n1_wet"] = { base: "birch_fence", properties: { east: "false", north: "true", south: "false", waterlogged: "true", west: "false" } };
blockVariants["oak_trapdoor_e_wet"] = { base: "oak_trapdoor", properties: { facing: "east", half: "bottom", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["jungle_trapdoor_e_wet"] = { base: "jungle_trapdoor", properties: { facing: "east", half: "bottom", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["dark_oak_trapdoor_e_wet"] = { base: "dark_oak_trapdoor", properties: { facing: "east", half: "bottom", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["spruce_trapdoor_e_wet"] = { base: "spruce_trapdoor", properties: { facing: "east", half: "bottom", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["oak_trapdoor_s_wet"] = { base: "oak_trapdoor", properties: { facing: "south", half: "bottom", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["jungle_trapdoor_s_wet"] = { base: "jungle_trapdoor", properties: { facing: "south", half: "bottom", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["dark_oak_trapdoor_s_wet"] = { base: "dark_oak_trapdoor", properties: { facing: "south", half: "bottom", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["spruce_trapdoor_s_wet"] = { base: "spruce_trapdoor", properties: { facing: "south", half: "bottom", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["oak_trapdoor_wet"] = { base: "oak_trapdoor", properties: { facing: "north", half: "bottom", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["jungle_trapdoor_wet"] = { base: "jungle_trapdoor", properties: { facing: "north", half: "bottom", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["dark_oak_trapdoor_wet"] = { base: "dark_oak_trapdoor", properties: { facing: "north", half: "bottom", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["spruce_trapdoor_wet"] = { base: "spruce_trapdoor", properties: { facing: "north", half: "bottom", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["oak_trapdoor_w_wet"] = { base: "oak_trapdoor", properties: { facing: "west", half: "bottom", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["jungle_trapdoor_w_wet"] = { base: "jungle_trapdoor", properties: { facing: "west", half: "bottom", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["dark_oak_trapdoor_w_wet"] = { base: "dark_oak_trapdoor", properties: { facing: "west", half: "bottom", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["spruce_trapdoor_w_wet"] = { base: "spruce_trapdoor", properties: { facing: "west", half: "bottom", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["spruce_fence_s1_wet"] = { base: "spruce_fence", properties: { east: "false", north: "false", south: "true", waterlogged: "true", west: "false" } };
blockVariants["jungle_fence_s1_wet"] = { base: "jungle_fence", properties: { east: "false", north: "false", south: "true", waterlogged: "true", west: "false" } };
blockVariants["oak_fence_s1_wet"] = { base: "oak_fence", properties: { east: "false", north: "false", south: "true", waterlogged: "true", west: "false" } };
blockVariants["dark_oak_fence_s1_wet"] = { base: "dark_oak_fence", properties: { east: "false", north: "false", south: "true", waterlogged: "true", west: "false" } };
blockVariants["birch_fence_s1_wet"] = { base: "birch_fence", properties: { east: "false", north: "false", south: "true", waterlogged: "true", west: "false" } };
blockVariants["spruce_stairs_s_wet"] = { base: "spruce_stairs", properties: { facing: "south", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["jungle_stairs_s_wet"] = { base: "jungle_stairs", properties: { facing: "south", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["oak_stairs_s_wet"] = { base: "oak_stairs", properties: { facing: "south", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["dark_oak_stairs_s_wet"] = { base: "dark_oak_stairs", properties: { facing: "south", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["birch_stairs_s_wet"] = { base: "birch_stairs", properties: { facing: "south", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["spruce_stairs_wet"] = { base: "spruce_stairs", properties: { facing: "north", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["jungle_stairs_wet"] = { base: "jungle_stairs", properties: { facing: "north", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["oak_stairs_wet"] = { base: "oak_stairs", properties: { facing: "north", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["dark_oak_stairs_wet"] = { base: "dark_oak_stairs", properties: { facing: "north", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["birch_stairs_wet"] = { base: "birch_stairs", properties: { facing: "north", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["oak_fence_n1_wet_w1"] = { base: "oak_fence", properties: { east: "false", north: "true", south: "false", waterlogged: "true", west: "true" } };
blockVariants["jungle_fence_n1_wet_w1"] = { base: "jungle_fence", properties: { east: "false", north: "true", south: "false", waterlogged: "true", west: "true" } };
blockVariants["dark_oak_fence_n1_wet_w1"] = { base: "dark_oak_fence", properties: { east: "false", north: "true", south: "false", waterlogged: "true", west: "true" } };
blockVariants["spruce_fence_n1_wet_w1"] = { base: "spruce_fence", properties: { east: "false", north: "true", south: "false", waterlogged: "true", west: "true" } };
blockVariants["oak_fence_s1_wet_w1"] = { base: "oak_fence", properties: { east: "false", north: "false", south: "true", waterlogged: "true", west: "true" } };
blockVariants["jungle_fence_s1_wet_w1"] = { base: "jungle_fence", properties: { east: "false", north: "false", south: "true", waterlogged: "true", west: "true" } };
blockVariants["dark_oak_fence_s1_wet_w1"] = { base: "dark_oak_fence", properties: { east: "false", north: "false", south: "true", waterlogged: "true", west: "true" } };
blockVariants["spruce_fence_s1_wet_w1"] = { base: "spruce_fence", properties: { east: "false", north: "false", south: "true", waterlogged: "true", west: "true" } };
blockVariants["jungle_fence_wet_w1"] = { base: "jungle_fence", properties: { east: "false", north: "false", south: "false", waterlogged: "true", west: "true" } };
blockVariants["dark_oak_fence_wet_w1"] = { base: "dark_oak_fence", properties: { east: "false", north: "false", south: "false", waterlogged: "true", west: "true" } };
blockVariants["spruce_fence_wet_w1"] = { base: "spruce_fence", properties: { east: "false", north: "false", south: "false", waterlogged: "true", west: "true" } };
blockVariants["oak_fence_e1_wet"] = { base: "oak_fence", properties: { east: "true", north: "false", south: "false", waterlogged: "true", west: "false" } };
blockVariants["jungle_fence_e1_wet"] = { base: "jungle_fence", properties: { east: "true", north: "false", south: "false", waterlogged: "true", west: "false" } };
blockVariants["dark_oak_fence_e1_wet"] = { base: "dark_oak_fence", properties: { east: "true", north: "false", south: "false", waterlogged: "true", west: "false" } };
blockVariants["spruce_fence_e1_wet"] = { base: "spruce_fence", properties: { east: "true", north: "false", south: "false", waterlogged: "true", west: "false" } };
blockVariants["oak_fence_e1_n1_wet"] = { base: "oak_fence", properties: { east: "true", north: "true", south: "false", waterlogged: "true", west: "false" } };
blockVariants["jungle_fence_e1_n1_wet"] = { base: "jungle_fence", properties: { east: "true", north: "true", south: "false", waterlogged: "true", west: "false" } };
blockVariants["dark_oak_fence_e1_n1_wet"] = { base: "dark_oak_fence", properties: { east: "true", north: "true", south: "false", waterlogged: "true", west: "false" } };
blockVariants["spruce_fence_e1_n1_wet"] = { base: "spruce_fence", properties: { east: "true", north: "true", south: "false", waterlogged: "true", west: "false" } };
blockVariants["oak_fence_e1_s1_wet"] = { base: "oak_fence", properties: { east: "true", north: "false", south: "true", waterlogged: "true", west: "false" } };
blockVariants["jungle_fence_e1_s1_wet"] = { base: "jungle_fence", properties: { east: "true", north: "false", south: "true", waterlogged: "true", west: "false" } };
blockVariants["dark_oak_fence_e1_s1_wet"] = { base: "dark_oak_fence", properties: { east: "true", north: "false", south: "true", waterlogged: "true", west: "false" } };
blockVariants["spruce_fence_e1_s1_wet"] = { base: "spruce_fence", properties: { east: "true", north: "false", south: "true", waterlogged: "true", west: "false" } };
blockVariants["birch_stairs_w_top_wet"] = { base: "birch_stairs", properties: { facing: "west", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["birch_fence_e1_wet"] = { base: "birch_fence", properties: { east: "true", north: "false", south: "false", waterlogged: "true", west: "false" } };
blockVariants["birch_fence_e1_s1_wet"] = { base: "birch_fence", properties: { east: "true", north: "false", south: "true", waterlogged: "true", west: "false" } };
blockVariants["birch_fence_wet_w1"] = { base: "birch_fence", properties: { east: "false", north: "false", south: "false", waterlogged: "true", west: "true" } };
blockVariants["birch_fence_s1_wet_w1"] = { base: "birch_fence", properties: { east: "false", north: "false", south: "true", waterlogged: "true", west: "true" } };
blockVariants["birch_stairs_e_top_wet"] = { base: "birch_stairs", properties: { facing: "east", half: "top", shape: "straight", waterlogged: "true" } };
blockVariants["birch_fence_e1_n1_wet"] = { base: "birch_fence", properties: { east: "true", north: "true", south: "false", waterlogged: "true", west: "false" } };
blockVariants["spruce_fence_e1_wet_w1"] = { base: "spruce_fence", properties: { east: "true", north: "false", south: "false", waterlogged: "true", west: "true" } };
blockVariants["jungle_fence_e1_wet_w1"] = { base: "jungle_fence", properties: { east: "true", north: "false", south: "false", waterlogged: "true", west: "true" } };
blockVariants["dark_oak_fence_e1_wet_w1"] = { base: "dark_oak_fence", properties: { east: "true", north: "false", south: "false", waterlogged: "true", west: "true" } };
blockVariants["birch_fence_e1_wet_w1"] = { base: "birch_fence", properties: { east: "true", north: "false", south: "false", waterlogged: "true", west: "true" } };
blockVariants["birch_fence_n1_wet_w1"] = { base: "birch_fence", properties: { east: "false", north: "true", south: "false", waterlogged: "true", west: "true" } };
blockVariants["oak_stairs_outer_right_wet"] = { base: "oak_stairs", properties: { facing: "north", half: "bottom", shape: "outer_right", waterlogged: "true" } };
blockVariants["jungle_stairs_outer_right_wet"] = { base: "jungle_stairs", properties: { facing: "north", half: "bottom", shape: "outer_right", waterlogged: "true" } };
blockVariants["dark_oak_stairs_outer_right_wet"] = { base: "dark_oak_stairs", properties: { facing: "north", half: "bottom", shape: "outer_right", waterlogged: "true" } };
blockVariants["spruce_stairs_outer_right_wet"] = { base: "spruce_stairs", properties: { facing: "north", half: "bottom", shape: "outer_right", waterlogged: "true" } };
blockVariants["oak_stairs_outer_left_wet"] = { base: "oak_stairs", properties: { facing: "north", half: "bottom", shape: "outer_left", waterlogged: "true" } };
blockVariants["jungle_stairs_outer_left_wet"] = { base: "jungle_stairs", properties: { facing: "north", half: "bottom", shape: "outer_left", waterlogged: "true" } };
blockVariants["dark_oak_stairs_outer_left_wet"] = { base: "dark_oak_stairs", properties: { facing: "north", half: "bottom", shape: "outer_left", waterlogged: "true" } };
blockVariants["spruce_stairs_outer_left_wet"] = { base: "spruce_stairs", properties: { facing: "north", half: "bottom", shape: "outer_left", waterlogged: "true" } };
blockVariants["birch_stairs_w_wet"] = { base: "birch_stairs", properties: { facing: "west", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["birch_stairs_e_wet"] = { base: "birch_stairs", properties: { facing: "east", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["spruce_fence_e1_n1_s1_wet"] = { base: "spruce_fence", properties: { east: "true", north: "true", south: "true", waterlogged: "true", west: "false" } };
blockVariants["jungle_fence_e1_n1_s1_wet"] = { base: "jungle_fence", properties: { east: "true", north: "true", south: "true", waterlogged: "true", west: "false" } };
blockVariants["oak_fence_e1_n1_s1_wet"] = { base: "oak_fence", properties: { east: "true", north: "true", south: "true", waterlogged: "true", west: "false" } };
blockVariants["dark_oak_fence_e1_n1_s1_wet"] = { base: "dark_oak_fence", properties: { east: "true", north: "true", south: "true", waterlogged: "true", west: "false" } };
blockVariants["birch_fence_e1_n1_s1_wet"] = { base: "birch_fence", properties: { east: "true", north: "true", south: "true", waterlogged: "true", west: "false" } };
blockVariants["oak_fence_e1_n1_wet_w1"] = { base: "oak_fence", properties: { east: "true", north: "true", south: "false", waterlogged: "true", west: "true" } };
blockVariants["jungle_fence_e1_n1_wet_w1"] = { base: "jungle_fence", properties: { east: "true", north: "true", south: "false", waterlogged: "true", west: "true" } };
blockVariants["dark_oak_fence_e1_n1_wet_w1"] = { base: "dark_oak_fence", properties: { east: "true", north: "true", south: "false", waterlogged: "true", west: "true" } };
blockVariants["spruce_fence_e1_n1_wet_w1"] = { base: "spruce_fence", properties: { east: "true", north: "true", south: "false", waterlogged: "true", west: "true" } };
blockVariants["oak_fence_e1_s1_wet_w1"] = { base: "oak_fence", properties: { east: "true", north: "false", south: "true", waterlogged: "true", west: "true" } };
blockVariants["jungle_fence_e1_s1_wet_w1"] = { base: "jungle_fence", properties: { east: "true", north: "false", south: "true", waterlogged: "true", west: "true" } };
blockVariants["dark_oak_fence_e1_s1_wet_w1"] = { base: "dark_oak_fence", properties: { east: "true", north: "false", south: "true", waterlogged: "true", west: "true" } };
blockVariants["spruce_fence_e1_s1_wet_w1"] = { base: "spruce_fence", properties: { east: "true", north: "false", south: "true", waterlogged: "true", west: "true" } };
blockVariants["oak_trapdoor_e_open_wet"] = { base: "oak_trapdoor", properties: { facing: "east", half: "bottom", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["jungle_trapdoor_e_open_wet"] = { base: "jungle_trapdoor", properties: { facing: "east", half: "bottom", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["dark_oak_trapdoor_e_open_wet"] = { base: "dark_oak_trapdoor", properties: { facing: "east", half: "bottom", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["spruce_trapdoor_e_open_wet"] = { base: "spruce_trapdoor", properties: { facing: "east", half: "bottom", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["oak_trapdoor_e_top_open_wet"] = { base: "oak_trapdoor", properties: { facing: "east", half: "top", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["jungle_trapdoor_e_top_open_wet"] = { base: "jungle_trapdoor", properties: { facing: "east", half: "top", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["dark_oak_trapdoor_e_top_open_wet"] = { base: "dark_oak_trapdoor", properties: { facing: "east", half: "top", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["spruce_trapdoor_e_top_open_wet"] = { base: "spruce_trapdoor", properties: { facing: "east", half: "top", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["oak_stairs_w_top_outer_right_wet"] = { base: "oak_stairs", properties: { facing: "west", half: "top", shape: "outer_right", waterlogged: "true" } };
blockVariants["jungle_stairs_w_top_outer_right_wet"] = { base: "jungle_stairs", properties: { facing: "west", half: "top", shape: "outer_right", waterlogged: "true" } };
blockVariants["dark_oak_stairs_w_top_outer_right_wet"] = { base: "dark_oak_stairs", properties: { facing: "west", half: "top", shape: "outer_right", waterlogged: "true" } };
blockVariants["spruce_stairs_w_top_outer_right_wet"] = { base: "spruce_stairs", properties: { facing: "west", half: "top", shape: "outer_right", waterlogged: "true" } };
blockVariants["oak_trapdoor_s_top_wet"] = { base: "oak_trapdoor", properties: { facing: "south", half: "top", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["jungle_trapdoor_s_top_wet"] = { base: "jungle_trapdoor", properties: { facing: "south", half: "top", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["dark_oak_trapdoor_s_top_wet"] = { base: "dark_oak_trapdoor", properties: { facing: "south", half: "top", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["spruce_trapdoor_s_top_wet"] = { base: "spruce_trapdoor", properties: { facing: "south", half: "top", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["oak_trapdoor_top_wet"] = { base: "oak_trapdoor", properties: { facing: "north", half: "top", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["jungle_trapdoor_top_wet"] = { base: "jungle_trapdoor", properties: { facing: "north", half: "top", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["dark_oak_trapdoor_top_wet"] = { base: "dark_oak_trapdoor", properties: { facing: "north", half: "top", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["spruce_trapdoor_top_wet"] = { base: "spruce_trapdoor", properties: { facing: "north", half: "top", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["oak_trapdoor_e_top_wet"] = { base: "oak_trapdoor", properties: { facing: "east", half: "top", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["jungle_trapdoor_e_top_wet"] = { base: "jungle_trapdoor", properties: { facing: "east", half: "top", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["dark_oak_trapdoor_e_top_wet"] = { base: "dark_oak_trapdoor", properties: { facing: "east", half: "top", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["spruce_trapdoor_e_top_wet"] = { base: "spruce_trapdoor", properties: { facing: "east", half: "top", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["oak_trapdoor_w_top_wet"] = { base: "oak_trapdoor", properties: { facing: "west", half: "top", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["jungle_trapdoor_w_top_wet"] = { base: "jungle_trapdoor", properties: { facing: "west", half: "top", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["dark_oak_trapdoor_w_top_wet"] = { base: "dark_oak_trapdoor", properties: { facing: "west", half: "top", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["spruce_trapdoor_w_top_wet"] = { base: "spruce_trapdoor", properties: { facing: "west", half: "top", open: "false", powered: "false", waterlogged: "true" } };
blockVariants["oak_stairs_e_top_outer_left_wet"] = { base: "oak_stairs", properties: { facing: "east", half: "top", shape: "outer_left", waterlogged: "true" } };
blockVariants["jungle_stairs_e_top_outer_left_wet"] = { base: "jungle_stairs", properties: { facing: "east", half: "top", shape: "outer_left", waterlogged: "true" } };
blockVariants["dark_oak_stairs_e_top_outer_left_wet"] = { base: "dark_oak_stairs", properties: { facing: "east", half: "top", shape: "outer_left", waterlogged: "true" } };
blockVariants["spruce_stairs_e_top_outer_left_wet"] = { base: "spruce_stairs", properties: { facing: "east", half: "top", shape: "outer_left", waterlogged: "true" } };
blockVariants["vine_n1"] = { base: "vine", properties: { east: "false", north: "true", south: "false", up: "false", west: "false" } };
blockVariants["vine_e1"] = { base: "vine", properties: { east: "true", north: "false", south: "false", up: "false", west: "false" } };
blockVariants["vine_s1"] = { base: "vine", properties: { east: "false", north: "false", south: "true", up: "false", west: "false" } };
blockVariants["vine_w1"] = { base: "vine", properties: { east: "false", north: "false", south: "false", up: "false", west: "true" } };
blockVariants["mossy_stone_brick_stairs_top"] = { base: "mossy_stone_brick_stairs", properties: { facing: "north", half: "top", shape: "straight" } };
blockVariants["mossy_stone_brick_stairs_w"] = { base: "mossy_stone_brick_stairs", properties: { facing: "west", half: "bottom", shape: "straight" } };
blockVariants["mossy_stone_brick_stairs_s_top"] = { base: "mossy_stone_brick_stairs", properties: { facing: "south", half: "top", shape: "straight" } };
blockVariants["mossy_stone_brick_stairs_s"] = { base: "mossy_stone_brick_stairs", properties: { facing: "south", half: "bottom", shape: "straight" } };
blockVariants["mossy_stone_brick_stairs_e_top"] = { base: "mossy_stone_brick_stairs", properties: { facing: "east", half: "top", shape: "straight" } };
blockVariants["stone_brick_stairs_top"] = { base: "stone_brick_stairs", properties: { facing: "north", half: "top", shape: "straight" } };
blockVariants["mossy_stone_brick_stairs_e"] = { base: "mossy_stone_brick_stairs", properties: { facing: "east", half: "bottom", shape: "straight" } };
blockVariants["mossy_stone_brick_stairs_w_top"] = { base: "mossy_stone_brick_stairs", properties: { facing: "west", half: "top", shape: "straight" } };
blockVariants["stone_brick_stairs_s_top"] = { base: "stone_brick_stairs", properties: { facing: "south", half: "top", shape: "straight" } };
blockVariants["stone_brick_stairs_w_top"] = { base: "stone_brick_stairs", properties: { facing: "west", half: "top", shape: "straight" } };
blockVariants["stone_brick_stairs_e_outer_right"] = { base: "stone_brick_stairs", properties: { facing: "east", half: "bottom", shape: "outer_right" } };
blockVariants["stone_brick_wall_et"] = { base: "stone_brick_wall", properties: { east: "tall", north: "none", south: "none", up: "true", west: "none" } };
blockVariants["stone_brick_wall_wt"] = { base: "stone_brick_wall", properties: { east: "none", north: "none", south: "none", up: "true", west: "tall" } };
blockVariants["stone_brick_wall_st"] = { base: "stone_brick_wall", properties: { east: "none", north: "none", south: "tall", up: "true", west: "none" } };
blockVariants["stone_brick_stairs_e_inner_left"] = { base: "stone_brick_stairs", properties: { facing: "east", half: "bottom", shape: "inner_left" } };
blockVariants["stone_brick_stairs_inner_left"] = { base: "stone_brick_stairs", properties: { facing: "north", half: "bottom", shape: "inner_left" } };
blockVariants["stone_brick_stairs_inner_right"] = { base: "stone_brick_stairs", properties: { facing: "north", half: "bottom", shape: "inner_right" } };
blockVariants["stone_brick_stairs_e_inner_right"] = { base: "stone_brick_stairs", properties: { facing: "east", half: "bottom", shape: "inner_right" } };
blockVariants["stone_brick_stairs_w_inner_right"] = { base: "stone_brick_stairs", properties: { facing: "west", half: "bottom", shape: "inner_right" } };
blockVariants["stone_brick_stairs_s_inner_right"] = { base: "stone_brick_stairs", properties: { facing: "south", half: "bottom", shape: "inner_right" } };
blockVariants["stone_brick_stairs_s_inner_left"] = { base: "stone_brick_stairs", properties: { facing: "south", half: "bottom", shape: "inner_left" } };
blockVariants["stone_brick_wall_wl"] = { base: "stone_brick_wall", properties: { east: "none", north: "none", south: "none", up: "true", west: "low" } };
blockVariants["stone_brick_wall_el"] = { base: "stone_brick_wall", properties: { east: "low", north: "none", south: "none", up: "true", west: "none" } };
blockVariants["stone_brick_wall_nl"] = { base: "stone_brick_wall", properties: { east: "none", north: "low", south: "none", up: "true", west: "none" } };
blockVariants["stone_brick_stairs_e_outer_left"] = { base: "stone_brick_stairs", properties: { facing: "east", half: "bottom", shape: "outer_left" } };
blockVariants["bell_ceiling_w"] = { base: "bell", properties: { attachment: "ceiling", facing: "west", powered: "false" } };
blockVariants["sandstone_wall_sl"] = { base: "sandstone_wall", properties: { east: "none", north: "none", south: "low", up: "true", west: "none" } };
blockVariants["sandstone_wall_nl"] = { base: "sandstone_wall", properties: { east: "none", north: "low", south: "none", up: "true", west: "none" } };
blockVariants["spruce_stairs_s_inner_right"] = { base: "spruce_stairs", properties: { facing: "south", half: "bottom", shape: "inner_right" } };
blockVariants["spruce_stairs_s_inner_left"] = { base: "spruce_stairs", properties: { facing: "south", half: "bottom", shape: "inner_left" } };
blockVariants["cyan_bed_s"] = { base: "cyan_bed", properties: { facing: "south", occupied: "false", part: "foot" } };
blockVariants["cyan_bed_s_head"] = { base: "cyan_bed", properties: { facing: "south", occupied: "false", part: "head" } };
blockVariants["green_bed_w"] = { base: "green_bed", properties: { facing: "west", occupied: "false", part: "foot" } };
blockVariants["green_bed_w_head"] = { base: "green_bed", properties: { facing: "west", occupied: "false", part: "head" } };
blockVariants["green_bed_e_head"] = { base: "green_bed", properties: { facing: "east", occupied: "false", part: "head" } };
blockVariants["green_bed_e"] = { base: "green_bed", properties: { facing: "east", occupied: "false", part: "foot" } };
blockVariants["cyan_bed_head"] = { base: "cyan_bed", properties: { facing: "north", occupied: "false", part: "head" } };
blockVariants["jungle_door_e"] = { base: "jungle_door", properties: { facing: "east", half: "lower", hinge: "left", open: "false", powered: "false" } };
blockVariants["sandstone_stairs_e"] = { base: "sandstone_stairs", properties: { facing: "east", half: "bottom", shape: "straight" } };
blockVariants["sandstone_stairs_w"] = { base: "sandstone_stairs", properties: { facing: "west", half: "bottom", shape: "straight" } };
blockVariants["ladder_e"] = { base: "ladder", properties: { facing: "east" } };
blockVariants["granite_stairs_w"] = { base: "granite_stairs", properties: { facing: "west", half: "bottom", shape: "straight" } };
blockVariants["granite_stairs_e"] = { base: "granite_stairs", properties: { facing: "east", half: "bottom", shape: "straight" } };
blockVariants["jungle_door_open"] = { base: "jungle_door", properties: { facing: "north", half: "lower", hinge: "left", open: "true", powered: "false" } };
blockVariants["jungle_door_upper_open"] = { base: "jungle_door", properties: { facing: "north", half: "upper", hinge: "left", open: "true", powered: "false" } };
blockVariants["stonecutter_e"] = { base: "stonecutter", properties: { facing: "east" } };
blockVariants["grindstone_floor_w"] = { base: "grindstone", properties: { face: "floor", facing: "west" } };
blockVariants["smooth_sandstone_stairs_e_top"] = { base: "smooth_sandstone_stairs", properties: { facing: "east", half: "top", shape: "straight" } };
blockVariants["smooth_sandstone_stairs_w_top"] = { base: "smooth_sandstone_stairs", properties: { facing: "west", half: "top", shape: "straight" } };
blockVariants["smooth_sandstone_stairs_w_inner_left"] = { base: "smooth_sandstone_stairs", properties: { facing: "west", half: "bottom", shape: "inner_left" } };
blockVariants["smooth_sandstone_stairs_e_inner_right"] = { base: "smooth_sandstone_stairs", properties: { facing: "east", half: "bottom", shape: "inner_right" } };
blockVariants["jungle_fence_gate_w_in_wall"] = { base: "jungle_fence_gate", properties: { facing: "west", in_wall: "true", open: "false", powered: "false" } };
blockVariants["smooth_sandstone_stairs_inner_right_wet"] = { base: "smooth_sandstone_stairs", properties: { facing: "north", half: "bottom", shape: "inner_right", waterlogged: "true" } };
blockVariants["smooth_sandstone_stairs_e_wet"] = { base: "smooth_sandstone_stairs", properties: { facing: "east", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["smooth_sandstone_stairs_w_wet"] = { base: "smooth_sandstone_stairs", properties: { facing: "west", half: "bottom", shape: "straight", waterlogged: "true" } };
blockVariants["spruce_wall_sign_e"] = { base: "spruce_wall_sign", properties: { facing: "east" } };
blockVariants["spruce_wall_sign_w"] = { base: "spruce_wall_sign", properties: { facing: "west" } };
blockVariants["spruce_door_w"] = { base: "spruce_door", properties: { facing: "west", half: "lower", hinge: "left", open: "false", powered: "false" } };
blockVariants["spruce_door_w_upper"] = { base: "spruce_door", properties: { facing: "west", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["cobblestone_wall_wt"] = { base: "cobblestone_wall", properties: { east: "none", north: "none", south: "none", up: "true", west: "tall" } };
blockVariants["cobblestone_stairs_e_top_outer_right"] = { base: "cobblestone_stairs", properties: { facing: "east", half: "top", shape: "outer_right" } };
blockVariants["cobblestone_stairs_top_outer_left"] = { base: "cobblestone_stairs", properties: { facing: "north", half: "top", shape: "outer_left" } };
blockVariants["campfire_e"] = { base: "campfire", properties: { facing: "east", lit: "true", signal_fire: "false" } };
blockVariants["cobblestone_wall_et"] = { base: "cobblestone_wall", properties: { east: "tall", north: "none", south: "none", up: "true", west: "none" } };
blockVariants["loom_w"] = { base: "loom", properties: { facing: "west" } };
blockVariants["blast_furnace_e"] = { base: "blast_furnace", properties: { facing: "east", lit: "false" } };
blockVariants["cobblestone_wall_el_up_no_wl"] = { base: "cobblestone_wall", properties: { east: "low", north: "none", south: "none", up: "false", west: "low" } };
blockVariants["campfire_s_signal_fire"] = { base: "campfire", properties: { facing: "south", lit: "true", signal_fire: "true" } };
blockVariants["oak_door_s"] = { base: "oak_door", properties: { facing: "south", half: "lower", hinge: "left", open: "false", powered: "false" } };
blockVariants["oak_door_s_upper"] = { base: "oak_door", properties: { facing: "south", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["oak_door_w_right_open"] = { base: "oak_door", properties: { facing: "west", half: "lower", hinge: "right", open: "true", powered: "false" } };
blockVariants["oak_door_w_upper_right_open"] = { base: "oak_door", properties: { facing: "west", half: "upper", hinge: "right", open: "true", powered: "false" } };
blockVariants["cobblestone_wall_nl_sl_wl"] = { base: "cobblestone_wall", properties: { east: "none", north: "low", south: "low", up: "true", west: "low" } };
blockVariants["oak_door_right"] = { base: "oak_door", properties: { facing: "north", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["oak_door_upper_right"] = { base: "oak_door", properties: { facing: "north", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["oak_fence_gate_w"] = { base: "oak_fence_gate", properties: { facing: "west", in_wall: "false", open: "false", powered: "false" } };
blockVariants["orange_bed_w"] = { base: "orange_bed", properties: { facing: "west", occupied: "false", part: "foot" } };
blockVariants["orange_bed_w_head"] = { base: "orange_bed", properties: { facing: "west", occupied: "false", part: "head" } };
blockVariants["acacia_door_w_open"] = { base: "acacia_door", properties: { facing: "west", half: "lower", hinge: "left", open: "true", powered: "false" } };
blockVariants["acacia_door_w_upper_open"] = { base: "acacia_door", properties: { facing: "west", half: "upper", hinge: "left", open: "true", powered: "false" } };
blockVariants["acacia_stairs_w_inner_right"] = { base: "acacia_stairs", properties: { facing: "west", half: "bottom", shape: "inner_right" } };
blockVariants["acacia_door_w_right_open"] = { base: "acacia_door", properties: { facing: "west", half: "lower", hinge: "right", open: "true", powered: "false" } };
blockVariants["cobblestone_wall_et_nt"] = { base: "cobblestone_wall", properties: { east: "tall", north: "tall", south: "none", up: "true", west: "none" } };
blockVariants["acacia_door_w_upper_right_open"] = { base: "acacia_door", properties: { facing: "west", half: "upper", hinge: "right", open: "true", powered: "false" } };
blockVariants["acacia_stairs_w_inner_left"] = { base: "acacia_stairs", properties: { facing: "west", half: "bottom", shape: "inner_left" } };
blockVariants["acacia_fence_e1_n1_s1"] = { base: "acacia_fence", properties: { east: "true", north: "true", south: "true", west: "false" } };
blockVariants["yellow_glazed_terracotta_w"] = { base: "yellow_glazed_terracotta", properties: { facing: "west" } };
blockVariants["stripped_acacia_log_z"] = { base: "stripped_acacia_log", properties: { axis: "z" } };
blockVariants["grindstone_s"] = { base: "grindstone", properties: { face: "wall", facing: "south" } };
blockVariants["acacia_fence_gate_w"] = { base: "acacia_fence_gate", properties: { facing: "west", in_wall: "false", open: "false", powered: "false" } };
blockVariants["acacia_fence_gate_e"] = { base: "acacia_fence_gate", properties: { facing: "east", in_wall: "false", open: "false", powered: "false" } };
blockVariants["cobblestone_wall_st_wt"] = { base: "cobblestone_wall", properties: { east: "none", north: "none", south: "tall", up: "true", west: "tall" } };
blockVariants["cobblestone_wall_el_nl"] = { base: "cobblestone_wall", properties: { east: "low", north: "low", south: "none", up: "true", west: "none" } };
blockVariants["red_bed_w"] = { base: "red_bed", properties: { facing: "west", occupied: "false", part: "foot" } };
blockVariants["red_bed_w_head"] = { base: "red_bed", properties: { facing: "west", occupied: "false", part: "head" } };
blockVariants["diorite_stairs_w"] = { base: "diorite_stairs", properties: { facing: "west", half: "bottom", shape: "straight" } };
blockVariants["spruce_door_w_open"] = { base: "spruce_door", properties: { facing: "west", half: "lower", hinge: "left", open: "true", powered: "false" } };
blockVariants["spruce_door_w_upper_open"] = { base: "spruce_door", properties: { facing: "west", half: "upper", hinge: "left", open: "true", powered: "false" } };
blockVariants["diorite_wall_el_wl"] = { base: "diorite_wall", properties: { east: "low", north: "none", south: "none", up: "true", west: "low" } };
blockVariants["spruce_door_s_right_open"] = { base: "spruce_door", properties: { facing: "south", half: "lower", hinge: "right", open: "true", powered: "false" } };
blockVariants["spruce_door_s_upper_right_open"] = { base: "spruce_door", properties: { facing: "south", half: "upper", hinge: "right", open: "true", powered: "false" } };
blockVariants["diorite_wall_sl"] = { base: "diorite_wall", properties: { east: "none", north: "none", south: "low", up: "true", west: "none" } };
blockVariants["diorite_wall_st"] = { base: "diorite_wall", properties: { east: "none", north: "none", south: "tall", up: "true", west: "none" } };
blockVariants["diorite_wall_nl_sl_up_no"] = { base: "diorite_wall", properties: { east: "none", north: "low", south: "low", up: "false", west: "none" } };
blockVariants["spruce_fence_gate_w"] = { base: "spruce_fence_gate", properties: { facing: "west", in_wall: "false", open: "false", powered: "false" } };
blockVariants["jungle_log_z"] = { base: "jungle_log", properties: { axis: "z" } };
blockVariants["dark_oak_log_z"] = { base: "dark_oak_log", properties: { axis: "z" } };
blockVariants["dark_oak_door_w_right"] = { base: "dark_oak_door", properties: { facing: "west", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["dark_oak_door_s_upper_right"] = { base: "dark_oak_door", properties: { facing: "south", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["dark_oak_trapdoor_s_open"] = { base: "dark_oak_trapdoor", properties: { facing: "south", half: "bottom", open: "true", powered: "false" } };
blockVariants["jungle_trapdoor_s_top_open"] = { base: "jungle_trapdoor", properties: { facing: "south", half: "top", open: "true", powered: "false" } };
blockVariants["dark_oak_trapdoor_s_top_open"] = { base: "dark_oak_trapdoor", properties: { facing: "south", half: "top", open: "true", powered: "false" } };
blockVariants["dark_oak_door_s_upper"] = { base: "dark_oak_door", properties: { facing: "south", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["jungle_stairs_e_outer_left"] = { base: "jungle_stairs", properties: { facing: "east", half: "bottom", shape: "outer_left" } };
blockVariants["dark_oak_stairs_e_outer_left"] = { base: "dark_oak_stairs", properties: { facing: "east", half: "bottom", shape: "outer_left" } };
blockVariants["oak_fence_n1_s1_w1"] = { base: "oak_fence", properties: { east: "false", north: "true", south: "true", west: "true" } };
blockVariants["jungle_fence_n1_s1_w1"] = { base: "jungle_fence", properties: { east: "false", north: "true", south: "true", west: "true" } };
blockVariants["dark_oak_fence_n1_s1_w1"] = { base: "dark_oak_fence", properties: { east: "false", north: "true", south: "true", west: "true" } };
blockVariants["birch_fence_e1_s1_w1"] = { base: "birch_fence", properties: { east: "true", north: "false", south: "true", west: "true" } };
blockVariants["oak_stairs_s_top_outer_left"] = { base: "oak_stairs", properties: { facing: "south", half: "top", shape: "outer_left" } };
blockVariants["jungle_stairs_s_top_outer_left"] = { base: "jungle_stairs", properties: { facing: "south", half: "top", shape: "outer_left" } };
blockVariants["dark_oak_stairs_s_top_outer_left"] = { base: "dark_oak_stairs", properties: { facing: "south", half: "top", shape: "outer_left" } };
blockVariants["spruce_stairs_s_top_outer_left"] = { base: "spruce_stairs", properties: { facing: "south", half: "top", shape: "outer_left" } };
blockVariants["oak_stairs_e_top_outer_right_wet"] = { base: "oak_stairs", properties: { facing: "east", half: "top", shape: "outer_right", waterlogged: "true" } };
blockVariants["jungle_stairs_e_top_outer_right_wet"] = { base: "jungle_stairs", properties: { facing: "east", half: "top", shape: "outer_right", waterlogged: "true" } };
blockVariants["dark_oak_stairs_e_top_outer_right_wet"] = { base: "dark_oak_stairs", properties: { facing: "east", half: "top", shape: "outer_right", waterlogged: "true" } };
blockVariants["spruce_stairs_e_top_outer_right_wet"] = { base: "spruce_stairs", properties: { facing: "east", half: "top", shape: "outer_right", waterlogged: "true" } };
blockVariants["oak_stairs_e_outer_right_wet"] = { base: "oak_stairs", properties: { facing: "east", half: "bottom", shape: "outer_right", waterlogged: "true" } };
blockVariants["jungle_stairs_e_outer_right_wet"] = { base: "jungle_stairs", properties: { facing: "east", half: "bottom", shape: "outer_right", waterlogged: "true" } };
blockVariants["dark_oak_stairs_e_outer_right_wet"] = { base: "dark_oak_stairs", properties: { facing: "east", half: "bottom", shape: "outer_right", waterlogged: "true" } };
blockVariants["spruce_stairs_e_outer_right_wet"] = { base: "spruce_stairs", properties: { facing: "east", half: "bottom", shape: "outer_right", waterlogged: "true" } };
blockVariants["oak_stairs_e_outer_left_wet"] = { base: "oak_stairs", properties: { facing: "east", half: "bottom", shape: "outer_left", waterlogged: "true" } };
blockVariants["jungle_stairs_e_outer_left_wet"] = { base: "jungle_stairs", properties: { facing: "east", half: "bottom", shape: "outer_left", waterlogged: "true" } };
blockVariants["dark_oak_stairs_e_outer_left_wet"] = { base: "dark_oak_stairs", properties: { facing: "east", half: "bottom", shape: "outer_left", waterlogged: "true" } };
blockVariants["spruce_stairs_e_outer_left_wet"] = { base: "spruce_stairs", properties: { facing: "east", half: "bottom", shape: "outer_left", waterlogged: "true" } };
blockVariants["birch_fence_e1_s1_wet_w1"] = { base: "birch_fence", properties: { east: "true", north: "false", south: "true", waterlogged: "true", west: "true" } };
blockVariants["oak_fence_n1_s1_wet_w1"] = { base: "oak_fence", properties: { east: "false", north: "true", south: "true", waterlogged: "true", west: "true" } };
blockVariants["jungle_fence_n1_s1_wet_w1"] = { base: "jungle_fence", properties: { east: "false", north: "true", south: "true", waterlogged: "true", west: "true" } };
blockVariants["dark_oak_fence_n1_s1_wet_w1"] = { base: "dark_oak_fence", properties: { east: "false", north: "true", south: "true", waterlogged: "true", west: "true" } };
blockVariants["spruce_fence_n1_s1_wet_w1"] = { base: "spruce_fence", properties: { east: "false", north: "true", south: "true", waterlogged: "true", west: "true" } };
blockVariants["oak_trapdoor_s_open_wet"] = { base: "oak_trapdoor", properties: { facing: "south", half: "bottom", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["jungle_trapdoor_s_open_wet"] = { base: "jungle_trapdoor", properties: { facing: "south", half: "bottom", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["dark_oak_trapdoor_s_open_wet"] = { base: "dark_oak_trapdoor", properties: { facing: "south", half: "bottom", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["spruce_trapdoor_s_open_wet"] = { base: "spruce_trapdoor", properties: { facing: "south", half: "bottom", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["oak_trapdoor_s_top_open_wet"] = { base: "oak_trapdoor", properties: { facing: "south", half: "top", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["jungle_trapdoor_s_top_open_wet"] = { base: "jungle_trapdoor", properties: { facing: "south", half: "top", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["dark_oak_trapdoor_s_top_open_wet"] = { base: "dark_oak_trapdoor", properties: { facing: "south", half: "top", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["spruce_trapdoor_s_top_open_wet"] = { base: "spruce_trapdoor", properties: { facing: "south", half: "top", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["oak_stairs_s_top_outer_left_wet"] = { base: "oak_stairs", properties: { facing: "south", half: "top", shape: "outer_left", waterlogged: "true" } };
blockVariants["jungle_stairs_s_top_outer_left_wet"] = { base: "jungle_stairs", properties: { facing: "south", half: "top", shape: "outer_left", waterlogged: "true" } };
blockVariants["dark_oak_stairs_s_top_outer_left_wet"] = { base: "dark_oak_stairs", properties: { facing: "south", half: "top", shape: "outer_left", waterlogged: "true" } };
blockVariants["spruce_stairs_s_top_outer_left_wet"] = { base: "spruce_stairs", properties: { facing: "south", half: "top", shape: "outer_left", waterlogged: "true" } };
blockVariants["jack_o_lantern_e"] = { base: "jack_o_lantern", properties: { facing: "east" } };
blockVariants["spruce_stairs_w_inner_right"] = { base: "spruce_stairs", properties: { facing: "west", half: "bottom", shape: "inner_right" } };
blockVariants["stone_button_e"] = { base: "stone_button", properties: { face: "wall", facing: "east", powered: "false" } };
blockVariants["jungle_door_e_open"] = { base: "jungle_door", properties: { facing: "east", half: "lower", hinge: "left", open: "true", powered: "false" } };
blockVariants["jungle_door_e_upper_open"] = { base: "jungle_door", properties: { facing: "east", half: "upper", hinge: "left", open: "true", powered: "false" } };
blockVariants["stonecutter_s"] = { base: "stonecutter", properties: { facing: "south" } };
blockVariants["grindstone_floor"] = { base: "grindstone", properties: { face: "floor", facing: "north" } };
blockVariants["jungle_fence_gate_in_wall"] = { base: "jungle_fence_gate", properties: { facing: "north", in_wall: "true", open: "false", powered: "false" } };
blockVariants["smooth_sandstone_stairs_e_inner_right_wet"] = { base: "smooth_sandstone_stairs", properties: { facing: "east", half: "bottom", shape: "inner_right", waterlogged: "true" } };
blockVariants["cobblestone_stairs_s_top_outer_right"] = { base: "cobblestone_stairs", properties: { facing: "south", half: "top", shape: "outer_right" } };
blockVariants["cobblestone_stairs_e_top_outer_left"] = { base: "cobblestone_stairs", properties: { facing: "east", half: "top", shape: "outer_left" } };
blockVariants["campfire_s"] = { base: "campfire", properties: { facing: "south", lit: "true", signal_fire: "false" } };
blockVariants["blast_furnace_s"] = { base: "blast_furnace", properties: { facing: "south", lit: "false" } };
blockVariants["campfire_w_signal_fire"] = { base: "campfire", properties: { facing: "west", lit: "true", signal_fire: "true" } };
blockVariants["oak_door_right_open"] = { base: "oak_door", properties: { facing: "north", half: "lower", hinge: "right", open: "true", powered: "false" } };
blockVariants["oak_door_upper_right_open"] = { base: "oak_door", properties: { facing: "north", half: "upper", hinge: "right", open: "true", powered: "false" } };
blockVariants["cobblestone_wall_el_nl_wl"] = { base: "cobblestone_wall", properties: { east: "low", north: "low", south: "none", up: "true", west: "low" } };
blockVariants["acacia_door_open"] = { base: "acacia_door", properties: { facing: "north", half: "lower", hinge: "left", open: "true", powered: "false" } };
blockVariants["acacia_door_upper_open"] = { base: "acacia_door", properties: { facing: "north", half: "upper", hinge: "left", open: "true", powered: "false" } };
blockVariants["acacia_door_right_open"] = { base: "acacia_door", properties: { facing: "north", half: "lower", hinge: "right", open: "true", powered: "false" } };
blockVariants["acacia_door_upper_right_open"] = { base: "acacia_door", properties: { facing: "north", half: "upper", hinge: "right", open: "true", powered: "false" } };
blockVariants["acacia_stairs_inner_left"] = { base: "acacia_stairs", properties: { facing: "north", half: "bottom", shape: "inner_left" } };
blockVariants["orange_glazed_terracotta_e"] = { base: "orange_glazed_terracotta", properties: { facing: "east" } };
blockVariants["acacia_fence_e1_s1_w1"] = { base: "acacia_fence", properties: { east: "true", north: "false", south: "true", west: "true" } };
blockVariants["grindstone_w"] = { base: "grindstone", properties: { face: "wall", facing: "west" } };
blockVariants["spruce_door_open"] = { base: "spruce_door", properties: { facing: "north", half: "lower", hinge: "left", open: "true", powered: "false" } };
blockVariants["spruce_door_upper_open"] = { base: "spruce_door", properties: { facing: "north", half: "upper", hinge: "left", open: "true", powered: "false" } };
blockVariants["spruce_door_w_right_open"] = { base: "spruce_door", properties: { facing: "west", half: "lower", hinge: "right", open: "true", powered: "false" } };
blockVariants["spruce_door_w_upper_right_open"] = { base: "spruce_door", properties: { facing: "west", half: "upper", hinge: "right", open: "true", powered: "false" } };
blockVariants["diorite_wall_wl"] = { base: "diorite_wall", properties: { east: "none", north: "none", south: "none", up: "true", west: "low" } };
blockVariants["diorite_wall_wt"] = { base: "diorite_wall", properties: { east: "none", north: "none", south: "none", up: "true", west: "tall" } };
blockVariants["dark_oak_door_right"] = { base: "dark_oak_door", properties: { facing: "north", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["dark_oak_door_w_upper_right"] = { base: "dark_oak_door", properties: { facing: "west", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["dark_oak_trapdoor_w_open"] = { base: "dark_oak_trapdoor", properties: { facing: "west", half: "bottom", open: "true", powered: "false" } };
blockVariants["jungle_trapdoor_w_top_open"] = { base: "jungle_trapdoor", properties: { facing: "west", half: "top", open: "true", powered: "false" } };
blockVariants["dark_oak_trapdoor_w_top_open"] = { base: "dark_oak_trapdoor", properties: { facing: "west", half: "top", open: "true", powered: "false" } };
blockVariants["dark_oak_door_w_upper"] = { base: "dark_oak_door", properties: { facing: "west", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["jungle_stairs_s_outer_left"] = { base: "jungle_stairs", properties: { facing: "south", half: "bottom", shape: "outer_left" } };
blockVariants["dark_oak_stairs_s_outer_left"] = { base: "dark_oak_stairs", properties: { facing: "south", half: "bottom", shape: "outer_left" } };
blockVariants["birch_fence_n1_s1_w1"] = { base: "birch_fence", properties: { east: "false", north: "true", south: "true", west: "true" } };
blockVariants["oak_stairs_w_top_outer_left"] = { base: "oak_stairs", properties: { facing: "west", half: "top", shape: "outer_left" } };
blockVariants["jungle_stairs_w_top_outer_left"] = { base: "jungle_stairs", properties: { facing: "west", half: "top", shape: "outer_left" } };
blockVariants["dark_oak_stairs_w_top_outer_left"] = { base: "dark_oak_stairs", properties: { facing: "west", half: "top", shape: "outer_left" } };
blockVariants["spruce_stairs_w_top_outer_left"] = { base: "spruce_stairs", properties: { facing: "west", half: "top", shape: "outer_left" } };
blockVariants["oak_stairs_s_top_outer_right_wet"] = { base: "oak_stairs", properties: { facing: "south", half: "top", shape: "outer_right", waterlogged: "true" } };
blockVariants["jungle_stairs_s_top_outer_right_wet"] = { base: "jungle_stairs", properties: { facing: "south", half: "top", shape: "outer_right", waterlogged: "true" } };
blockVariants["dark_oak_stairs_s_top_outer_right_wet"] = { base: "dark_oak_stairs", properties: { facing: "south", half: "top", shape: "outer_right", waterlogged: "true" } };
blockVariants["spruce_stairs_s_top_outer_right_wet"] = { base: "spruce_stairs", properties: { facing: "south", half: "top", shape: "outer_right", waterlogged: "true" } };
blockVariants["oak_stairs_s_outer_right_wet"] = { base: "oak_stairs", properties: { facing: "south", half: "bottom", shape: "outer_right", waterlogged: "true" } };
blockVariants["jungle_stairs_s_outer_right_wet"] = { base: "jungle_stairs", properties: { facing: "south", half: "bottom", shape: "outer_right", waterlogged: "true" } };
blockVariants["dark_oak_stairs_s_outer_right_wet"] = { base: "dark_oak_stairs", properties: { facing: "south", half: "bottom", shape: "outer_right", waterlogged: "true" } };
blockVariants["spruce_stairs_s_outer_right_wet"] = { base: "spruce_stairs", properties: { facing: "south", half: "bottom", shape: "outer_right", waterlogged: "true" } };
blockVariants["oak_stairs_s_outer_left_wet"] = { base: "oak_stairs", properties: { facing: "south", half: "bottom", shape: "outer_left", waterlogged: "true" } };
blockVariants["jungle_stairs_s_outer_left_wet"] = { base: "jungle_stairs", properties: { facing: "south", half: "bottom", shape: "outer_left", waterlogged: "true" } };
blockVariants["dark_oak_stairs_s_outer_left_wet"] = { base: "dark_oak_stairs", properties: { facing: "south", half: "bottom", shape: "outer_left", waterlogged: "true" } };
blockVariants["spruce_stairs_s_outer_left_wet"] = { base: "spruce_stairs", properties: { facing: "south", half: "bottom", shape: "outer_left", waterlogged: "true" } };
blockVariants["birch_fence_n1_s1_wet_w1"] = { base: "birch_fence", properties: { east: "false", north: "true", south: "true", waterlogged: "true", west: "true" } };
blockVariants["oak_trapdoor_w_open_wet"] = { base: "oak_trapdoor", properties: { facing: "west", half: "bottom", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["jungle_trapdoor_w_open_wet"] = { base: "jungle_trapdoor", properties: { facing: "west", half: "bottom", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["dark_oak_trapdoor_w_open_wet"] = { base: "dark_oak_trapdoor", properties: { facing: "west", half: "bottom", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["spruce_trapdoor_w_open_wet"] = { base: "spruce_trapdoor", properties: { facing: "west", half: "bottom", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["oak_trapdoor_w_top_open_wet"] = { base: "oak_trapdoor", properties: { facing: "west", half: "top", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["jungle_trapdoor_w_top_open_wet"] = { base: "jungle_trapdoor", properties: { facing: "west", half: "top", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["dark_oak_trapdoor_w_top_open_wet"] = { base: "dark_oak_trapdoor", properties: { facing: "west", half: "top", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["spruce_trapdoor_w_top_open_wet"] = { base: "spruce_trapdoor", properties: { facing: "west", half: "top", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["oak_stairs_w_top_outer_left_wet"] = { base: "oak_stairs", properties: { facing: "west", half: "top", shape: "outer_left", waterlogged: "true" } };
blockVariants["jungle_stairs_w_top_outer_left_wet"] = { base: "jungle_stairs", properties: { facing: "west", half: "top", shape: "outer_left", waterlogged: "true" } };
blockVariants["dark_oak_stairs_w_top_outer_left_wet"] = { base: "dark_oak_stairs", properties: { facing: "west", half: "top", shape: "outer_left", waterlogged: "true" } };
blockVariants["spruce_stairs_w_top_outer_left_wet"] = { base: "spruce_stairs", properties: { facing: "west", half: "top", shape: "outer_left", waterlogged: "true" } };
blockVariants["jack_o_lantern_s"] = { base: "jack_o_lantern", properties: { facing: "south" } };
blockVariants["spruce_stairs_inner_right"] = { base: "spruce_stairs", properties: { facing: "north", half: "bottom", shape: "inner_right" } };
blockVariants["stone_button_s"] = { base: "stone_button", properties: { face: "wall", facing: "south", powered: "false" } };
blockVariants["jungle_door_s_open"] = { base: "jungle_door", properties: { facing: "south", half: "lower", hinge: "left", open: "true", powered: "false" } };
blockVariants["jungle_door_s_upper_open"] = { base: "jungle_door", properties: { facing: "south", half: "upper", hinge: "left", open: "true", powered: "false" } };
blockVariants["stonecutter_w"] = { base: "stonecutter", properties: { facing: "west" } };
blockVariants["jungle_fence_gate_e_in_wall"] = { base: "jungle_fence_gate", properties: { facing: "east", in_wall: "true", open: "false", powered: "false" } };
blockVariants["campfire_w"] = { base: "campfire", properties: { facing: "west", lit: "true", signal_fire: "false" } };
blockVariants["campfire_signal_fire"] = { base: "campfire", properties: { facing: "north", lit: "true", signal_fire: "true" } };
blockVariants["oak_door_e_right_open"] = { base: "oak_door", properties: { facing: "east", half: "lower", hinge: "right", open: "true", powered: "false" } };
blockVariants["oak_door_e_upper_right_open"] = { base: "oak_door", properties: { facing: "east", half: "upper", hinge: "right", open: "true", powered: "false" } };
blockVariants["cobblestone_wall_el_nl_sl"] = { base: "cobblestone_wall", properties: { east: "low", north: "low", south: "low", up: "true", west: "none" } };
blockVariants["acacia_door_e_open"] = { base: "acacia_door", properties: { facing: "east", half: "lower", hinge: "left", open: "true", powered: "false" } };
blockVariants["acacia_door_e_upper_open"] = { base: "acacia_door", properties: { facing: "east", half: "upper", hinge: "left", open: "true", powered: "false" } };
blockVariants["acacia_door_e_right_open"] = { base: "acacia_door", properties: { facing: "east", half: "lower", hinge: "right", open: "true", powered: "false" } };
blockVariants["acacia_door_e_upper_right_open"] = { base: "acacia_door", properties: { facing: "east", half: "upper", hinge: "right", open: "true", powered: "false" } };
blockVariants["orange_glazed_terracotta_s"] = { base: "orange_glazed_terracotta", properties: { facing: "south" } };
blockVariants["acacia_fence_n1_s1_w1"] = { base: "acacia_fence", properties: { east: "false", north: "true", south: "true", west: "true" } };
blockVariants["spruce_door_right_open"] = { base: "spruce_door", properties: { facing: "north", half: "lower", hinge: "right", open: "true", powered: "false" } };
blockVariants["spruce_door_upper_right_open"] = { base: "spruce_door", properties: { facing: "north", half: "upper", hinge: "right", open: "true", powered: "false" } };
blockVariants["diorite_wall_nl"] = { base: "diorite_wall", properties: { east: "none", north: "low", south: "none", up: "true", west: "none" } };
blockVariants["diorite_wall_nt"] = { base: "diorite_wall", properties: { east: "none", north: "tall", south: "none", up: "true", west: "none" } };
blockVariants["dark_oak_door_e_right"] = { base: "dark_oak_door", properties: { facing: "east", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["dark_oak_door_upper_right"] = { base: "dark_oak_door", properties: { facing: "north", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["dark_oak_trapdoor_open"] = { base: "dark_oak_trapdoor", properties: { facing: "north", half: "bottom", open: "true", powered: "false" } };
blockVariants["jungle_trapdoor_top_open"] = { base: "jungle_trapdoor", properties: { facing: "north", half: "top", open: "true", powered: "false" } };
blockVariants["dark_oak_trapdoor_top_open"] = { base: "dark_oak_trapdoor", properties: { facing: "north", half: "top", open: "true", powered: "false" } };
blockVariants["dark_oak_door_upper"] = { base: "dark_oak_door", properties: { facing: "north", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["jungle_stairs_w_outer_left"] = { base: "jungle_stairs", properties: { facing: "west", half: "bottom", shape: "outer_left" } };
blockVariants["dark_oak_stairs_w_outer_left"] = { base: "dark_oak_stairs", properties: { facing: "west", half: "bottom", shape: "outer_left" } };
blockVariants["birch_fence_e1_n1_w1"] = { base: "birch_fence", properties: { east: "true", north: "true", south: "false", west: "true" } };
blockVariants["oak_stairs_w_outer_right_wet"] = { base: "oak_stairs", properties: { facing: "west", half: "bottom", shape: "outer_right", waterlogged: "true" } };
blockVariants["jungle_stairs_w_outer_right_wet"] = { base: "jungle_stairs", properties: { facing: "west", half: "bottom", shape: "outer_right", waterlogged: "true" } };
blockVariants["dark_oak_stairs_w_outer_right_wet"] = { base: "dark_oak_stairs", properties: { facing: "west", half: "bottom", shape: "outer_right", waterlogged: "true" } };
blockVariants["spruce_stairs_w_outer_right_wet"] = { base: "spruce_stairs", properties: { facing: "west", half: "bottom", shape: "outer_right", waterlogged: "true" } };
blockVariants["oak_stairs_w_outer_left_wet"] = { base: "oak_stairs", properties: { facing: "west", half: "bottom", shape: "outer_left", waterlogged: "true" } };
blockVariants["jungle_stairs_w_outer_left_wet"] = { base: "jungle_stairs", properties: { facing: "west", half: "bottom", shape: "outer_left", waterlogged: "true" } };
blockVariants["dark_oak_stairs_w_outer_left_wet"] = { base: "dark_oak_stairs", properties: { facing: "west", half: "bottom", shape: "outer_left", waterlogged: "true" } };
blockVariants["spruce_stairs_w_outer_left_wet"] = { base: "spruce_stairs", properties: { facing: "west", half: "bottom", shape: "outer_left", waterlogged: "true" } };
blockVariants["birch_fence_e1_n1_wet_w1"] = { base: "birch_fence", properties: { east: "true", north: "true", south: "false", waterlogged: "true", west: "true" } };
blockVariants["oak_trapdoor_open_wet"] = { base: "oak_trapdoor", properties: { facing: "north", half: "bottom", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["jungle_trapdoor_open_wet"] = { base: "jungle_trapdoor", properties: { facing: "north", half: "bottom", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["dark_oak_trapdoor_open_wet"] = { base: "dark_oak_trapdoor", properties: { facing: "north", half: "bottom", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["spruce_trapdoor_open_wet"] = { base: "spruce_trapdoor", properties: { facing: "north", half: "bottom", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["oak_trapdoor_top_open_wet"] = { base: "oak_trapdoor", properties: { facing: "north", half: "top", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["jungle_trapdoor_top_open_wet"] = { base: "jungle_trapdoor", properties: { facing: "north", half: "top", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["dark_oak_trapdoor_top_open_wet"] = { base: "dark_oak_trapdoor", properties: { facing: "north", half: "top", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["spruce_trapdoor_top_open_wet"] = { base: "spruce_trapdoor", properties: { facing: "north", half: "top", open: "true", powered: "false", waterlogged: "true" } };
blockVariants["jack_o_lantern_w"] = { base: "jack_o_lantern", properties: { facing: "west" } };
blockVariants["rail_east_west"] = { base: "rail", properties: { shape: "east_west" } };
blockVariants["iron_door_right"] = { base: "iron_door", properties: { facing: "north", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["iron_door_upper"] = { base: "iron_door", properties: { facing: "north", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["iron_door_upper_right"] = { base: "iron_door", properties: { facing: "north", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["iron_door_e"] = { base: "iron_door", properties: { facing: "east", half: "lower", hinge: "left", open: "false", powered: "false" } };
blockVariants["iron_door_e_right"] = { base: "iron_door", properties: { facing: "east", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["iron_door_e_upper"] = { base: "iron_door", properties: { facing: "east", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["iron_door_e_upper_right"] = { base: "iron_door", properties: { facing: "east", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["iron_door_s"] = { base: "iron_door", properties: { facing: "south", half: "lower", hinge: "left", open: "false", powered: "false" } };
blockVariants["iron_door_s_right"] = { base: "iron_door", properties: { facing: "south", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["iron_door_s_upper"] = { base: "iron_door", properties: { facing: "south", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["iron_door_s_upper_right"] = { base: "iron_door", properties: { facing: "south", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["iron_door_w"] = { base: "iron_door", properties: { facing: "west", half: "lower", hinge: "left", open: "false", powered: "false" } };
blockVariants["iron_door_w_right"] = { base: "iron_door", properties: { facing: "west", half: "lower", hinge: "right", open: "false", powered: "false" } };
blockVariants["iron_door_w_upper"] = { base: "iron_door", properties: { facing: "west", half: "upper", hinge: "left", open: "false", powered: "false" } };
blockVariants["iron_door_w_upper_right"] = { base: "iron_door", properties: { facing: "west", half: "upper", hinge: "right", open: "false", powered: "false" } };
blockVariants["oak_fence_e1_n1_s1_w1"] = { base: "oak_fence", properties: { east: "true", north: "true", south: "true", west: "true" } };
blockVariants["tripwire_hook_attached_e"] = { base: "tripwire_hook", properties: { attached: "true", facing: "east", powered: "false" } };
blockVariants["tripwire_hook_attached_s"] = { base: "tripwire_hook", properties: { attached: "true", facing: "south", powered: "false" } };
blockVariants["tripwire_hook_attached_w"] = { base: "tripwire_hook", properties: { attached: "true", facing: "west", powered: "false" } };
blockVariants["tripwire_hook_attached"] = { base: "tripwire_hook", properties: { attached: "true", facing: "north", powered: "false" } };
blockVariants["tripwire_attached_e1_w1"] = { base: "tripwire", properties: { attached: "true", disarmed: "false", east: "true", north: "false", powered: "false", south: "false", west: "true" } };
blockVariants["tripwire_attached_n1_s1"] = { base: "tripwire", properties: { attached: "true", disarmed: "false", east: "false", north: "true", powered: "false", south: "true", west: "false" } };
blockVariants["redstone_wire_n0_s0"] = { base: "redstone_wire", properties: { east: "none", north: "side", power: "0", south: "side", west: "none" } };
blockVariants["redstone_wire_e0_w0"] = { base: "redstone_wire", properties: { east: "side", north: "none", power: "0", south: "none", west: "side" } };
blockVariants["redstone_wire_n0_w0"] = { base: "redstone_wire", properties: { east: "none", north: "side", power: "0", south: "none", west: "side" } };
blockVariants["redstone_wire_e0_n0"] = { base: "redstone_wire", properties: { east: "side", north: "side", power: "0", south: "none", west: "none" } };
blockVariants["redstone_wire_s0_w0"] = { base: "redstone_wire", properties: { east: "none", north: "none", power: "0", south: "side", west: "side" } };
blockVariants["dispenser_e"] = { base: "dispenser", properties: { facing: "east", triggered: "false" } };
blockVariants["dispenser_s"] = { base: "dispenser", properties: { facing: "south", triggered: "false" } };
blockVariants["dispenser_w"] = { base: "dispenser", properties: { facing: "west", triggered: "false" } };
blockVariants["redstone_wire_n0_s0_2"] = { base: "redstone_wire", properties: { east: "none", north: "side", power: "0", south: "up", west: "none" } };
blockVariants["redstone_wire_e0_w0_2"] = { base: "redstone_wire", properties: { east: "side", north: "none", power: "0", south: "none", west: "up" } };
blockVariants["redstone_wire_n0_s0_3"] = { base: "redstone_wire", properties: { east: "none", north: "up", power: "0", south: "side", west: "none" } };
blockVariants["redstone_wire_e0_w0_3"] = { base: "redstone_wire", properties: { east: "up", north: "none", power: "0", south: "none", west: "side" } };
blockVariants["lever_e"] = { base: "lever", properties: { face: "wall", facing: "east", powered: "false" } };
blockVariants["lever_s"] = { base: "lever", properties: { face: "wall", facing: "south", powered: "false" } };
blockVariants["lever_w"] = { base: "lever", properties: { face: "wall", facing: "west", powered: "false" } };
blockVariants["redstone_wire_e0_n0_s0_w0"] = { base: "redstone_wire", properties: { east: "side", north: "side", power: "0", south: "side", west: "side" } };
blockVariants["sticky_piston_u"] = { base: "sticky_piston", properties: { extended: "false", facing: "up" } };
blockVariants["sticky_piston_w"] = { base: "sticky_piston", properties: { extended: "false", facing: "west" } };
blockVariants["repeater_e"] = { base: "repeater", properties: { delay: "1", facing: "east", locked: "false", powered: "false" } };
blockVariants["repeater_s"] = { base: "repeater", properties: { delay: "1", facing: "south", locked: "false", powered: "false" } };
blockVariants["repeater_w"] = { base: "repeater", properties: { delay: "1", facing: "west", locked: "false", powered: "false" } };
blockVariants["carrots_a7"] = { base: "carrots", properties: { age: "7" } };
blockVariants["potatoes_a7"] = { base: "potatoes", properties: { age: "7" } };
blockVariants["beetroots_a3"] = { base: "beetroots", properties: { age: "3" } };
// <<< ow_blocks.py

// Fluid levels (water_1 to water_7, and lava_1 to lava_7). Falling fluid
// (vanilla level 8) has no entry of its own: the server treats any flowing
// block with the same fluid above it as falling, and the client draws it
// full height for the same reason.
for (let i = 1; i <= 7; i ++) {
  blockVariants["water_" + i] = { base: "water", properties: { level: `${i}` } };
}
for (let i = 1; i <= 7; i ++) {
  blockVariants["lava_" + i] = { base: "lava", properties: { level: `${i}` } };
}

// Biomes, indexed by W_ ID. Chunk data stores these IDs, so only append.
// The Overworld generator (worldgen.c) uses the Overworld ones; the client
// colors grass, foliage and water from its own copy of each biome.
const biomes = [
  "plains",
  "mangrove_swamp",
  "desert",
  "snowy_plains",
  "beach",
  // Nether
  "nether_wastes",
  "soul_sand_valley",
  "crimson_forest",
  "warped_forest",
  "basalt_deltas",
  // End
  "the_end",
  "end_highlands",
  "end_midlands",
  "small_end_islands",
  "end_barrens",
  // More of the Overworld
  "ocean",
  "deep_ocean",
  "cold_ocean",
  "deep_cold_ocean",
  "frozen_ocean",
  "deep_frozen_ocean",
  "lukewarm_ocean",
  "deep_lukewarm_ocean",
  "warm_ocean",
  "river",
  "frozen_river",
  "snowy_beach",
  "stony_shore",
  "forest",
  "flower_forest",
  "birch_forest",
  "taiga",
  "snowy_taiga",
  "savanna",
  "savanna_plateau",
  "jungle",
  "sparse_jungle",
  "swamp",
  "meadow",
  "grove",
  "snowy_slopes",
  "frozen_peaks",
  "jagged_peaks",
  "stony_peaks",
  "windswept_hills"
];

// Dimension types, indexed by DIM_ ID (used in Login and Respawn packets).
// Only append; "overworld" must stay first.
const dimensionTypes = [
  "overworld",
  "the_nether",
  "the_end"
];

// Apply the substitutions to the frozen palette, checking that no ID moves
function buildPaletteNames () {

  if (frozenPalette.length !== 256) {
    throw new Error(`The frozen palette has ${frozenPalette.length} entries, expected 256`);
  }
  if (new Set(frozenPalette).size !== 256) {
    throw new Error("The frozen palette has duplicate entries");
  }

  const names = [...frozenPalette];
  for (const [oldName, newName] of Object.entries(paletteSubstitutions)) {
    const index = frozenPalette.indexOf(oldName);
    if (index === -1) throw new Error(`Substituted block "${oldName}" isn't in the palette`);
    names[index] = newName;
  }
  names.push(...appendedPalette);
  // 0xFFFF is B_NONE (an empty block change)
  if (names.length >= 0xFFFF) throw new Error("Too many palette entries");

  if (new Set(names).size !== names.length) {
    throw new Error("Palette substitutions created duplicate entries");
  }
  for (const name of names) {
    if (!/^[a-z0-9_]+$/.test(name)) throw new Error(`Invalid palette name "${name}"`);
  }

  return names;

}

// Find the block state ID of a palette name
function resolveBlockState (blockSource, name) {

  const variant = blockVariants[name];
  const baseName = variant ? variant.base : name;

  const entry = blockSource["minecraft:" + baseName];
  if (!entry) throw new Error(`Unknown block "${baseName}" (palette entry "${name}")`);
  const defaultState = entry.states.find(c => c.default);
  if (!defaultState) throw new Error(`Block "${baseName}" has no default state`);

  if (!variant) return defaultState.id;

  const wanted = { ...(defaultState.properties || {}), ...variant.properties };
  const matches = entry.states.filter(state =>
    Object.entries(wanted).every(([key, value]) => state.properties && state.properties[key] === value)
  );
  if (matches.length !== 1) {
    throw new Error(`Variant "${name}" matches ${matches.length} states of "${baseName}", expected 1`);
  }
  return matches[0].id;

}

// Extract item and block data from registry dump
async function extractItemsAndBlocks () {

  // Block network IDs are defined in their own JSON file
  // The item JSON file doesn't define IDs, we get those from the registries
  const blockSource = JSON.parse(await fs.readFile(`${__dirname}/notchian/generated/reports/blocks.json`, "utf8"));

  // Get registry data for extracting item IDs
  const registriesJSON = JSON.parse(await fs.readFile(`${__dirname}/notchian/generated/reports/registries.json`, "utf8"));
  const itemSource = registriesJSON["minecraft:item"].entries;
  // Retrieve the registry list for blocks too, used later in tags
  const blockRegistrySource = registriesJSON["minecraft:block"].entries;

  const items = {};
  for (const item in itemSource) {
    items[item.replace("minecraft:", "")] = itemSource[item].protocol_id;
  }

  /**
   * Build the block network ID palette from the frozen list, and map
   * blocks to items while we're at it. `mapping` feeds I_to_B, so it only
   * holds the item that places each block. `mappingWithOverrides` feeds
   * B_to_I, the item that mining each block gives.
   */
  const paletteNames = buildPaletteNames();
  const palette = {};
  const mapping = [], mappingWithOverrides = [];

  for (let i = 0; i < paletteNames.length; i ++) {
    const block = paletteNames[i];
    const variant = blockVariants[block];
    const baseName = variant ? variant.base : block;

    palette[block] = resolveBlockState(blockSource, block);

    // Variants share their base block's item, which should place the base
    // block
    mapping.push(variant ? 0 : (items[block] || 0));

    // Variants drop what their base block drops
    // (only for the Overworld structure additions, IDs 331 on: older entries keep their drops)
    const overrideName = block in blockToItemOverrides ? block : (i >= 331 && variant && baseName in blockToItemOverrides ? baseName : null);
    if (overrideName !== null) {
      const drop = blockToItemOverrides[overrideName];
      if (drop !== null && !(drop in items)) {
        throw new Error(`Unknown item "${drop}" in drop override for "${block}"`);
      }
      mappingWithOverrides.push(drop === null ? 0 : items[drop]);
    } else {
      mappingWithOverrides.push(items[baseName] || 0);
    }
  }

  // I_to_B is a switch statement, so an item can't place two blocks
  const placingItems = mapping.filter(c => c);
  if (new Set(placingItems).size !== placingItems.length) {
    throw new Error("Two palette entries are placed by the same item");
  }

  // Build list of block IDs, but from the registries
  // Tags refer to these IDs, not the actual blocks
  const blockRegistry = {};
  for (const block in blockRegistrySource) {
    blockRegistry[block.replace("minecraft:", "")] = blockRegistrySource[block].protocol_id;
  }

  return { items, palette, mapping, mappingWithOverrides, blockRegistry };

}

// Write an integer as a VarInt
function writeVarInt (value) {
  const bytes = [];
  while (true) {
    if ((value & ~0x7F) === 0) {
      bytes.push(value);
      return Buffer.from(bytes);
    }
    bytes.push((value & 0x7F) | 0x80);
    value >>>= 7;
  }
}

// Scan directory recursively to find all JSON files
async function scanDirectory (basePath, currentPath = "") {
  const entries = {};
  const items = await fs.readdir(path.join(basePath, currentPath), { withFileTypes: true });
  // Sort for the same order (and IDs) on every file system
  items.sort((a, b) => a.name < b.name ? -1 : a.name > b.name ? 1 : 0);

  for (const item of items) {
    const relativePath = path.join(currentPath, item.name);
    if (item.isDirectory()) {
      const subEntries = await scanDirectory(basePath, relativePath);
      Object.assign(entries, subEntries);
    } else if (item.name.endsWith(".json")) {
      const dirPath = path.dirname(relativePath);
      const registryName = dirPath === "." ? "" : dirPath;
      const entryName = path.basename(item.name, ".json");

      if (!entries[registryName]) {
        entries[registryName] = [];
      }
      entries[registryName].push(entryName);
    }
  }

  return entries;
}

// Serialize a single registry
function serializeRegistry (name, entries) {
  const parts = [];

  // Packet ID for Registry Data
  parts.push(Buffer.from([0x07]));

  // Registry name
  const nameBuf = Buffer.from(name, "utf8");
  parts.push(writeVarInt(nameBuf.length));
  parts.push(nameBuf);

  // Entry count
  parts.push(writeVarInt(entries.length));

  // Serialize entries
  for (const entryName of entries) {
    const entryBuf = Buffer.from(entryName, "utf8");
    parts.push(writeVarInt(entryBuf.length));
    parts.push(entryBuf);
    // No data: the client loads it from the "minecraft:core" known pack
    parts.push(Buffer.from([0x00]));
  }

  // Combine all parts
  const fullData = Buffer.concat(parts);

  // Prepend packet length
  const lengthBuf = writeVarInt(fullData.length);

  return Buffer.concat([lengthBuf, fullData]);
}

// Serialize a tag update
function serializeTags (tags) {
  const parts = [];

  // Packet ID for Update Tags
  parts.push(Buffer.from([0x0D]));

  // Tag type count
  parts.push(writeVarInt(Object.keys(tags).length));

  // Tag registry entry
  for (const type in tags) {

    // Tag registry identifier
    const identifier = Buffer.from(type, "utf8");
    parts.push(writeVarInt(identifier.length));
    parts.push(identifier);

    // Tag count
    parts.push(writeVarInt(Object.keys(tags[type]).length));

    // Write tag data
    for (const tag in tags[type]) {
      // Tag identifier
      const identifier = Buffer.from(tag, "utf8");
      parts.push(writeVarInt(identifier.length));
      parts.push(identifier);
      // Array of IDs
      parts.push(writeVarInt(Object.keys(tags[type][tag]).length));
      for (const id of tags[type][tag]) {
        parts.push(writeVarInt(id));
      }
    }

  }

  // Combine all parts
  const fullData = Buffer.concat(parts);

  // Prepend packet length
  const lengthBuf = writeVarInt(fullData.length);

  return Buffer.concat([lengthBuf, fullData]);
}

function toVarIntBuffer (array) {
  const parts = [];
  for (const num of array) {
    parts.push(writeVarInt(num));
  }
  return Buffer.concat(parts);
}

// Convert to C-style hex byte array string
function toCArray (buffer) {
  const hexBytes = [...buffer].map(b => `0x${b.toString(16).padStart(2, "0")}`);
  const lines = [];
  for (let i = 0; i < hexBytes.length; i += 12) {
    lines.push("  " + hexBytes.slice(i, i + 12).join(", "));
  }
  return lines.join(",\n");
}

const requiredRegistries = [
  "cat_variant",
  "chicken_variant",
  "cow_variant",
  "frog_variant",
  "painting_variant",
  "pig_variant",
  "wolf_sound_variant",
  "wolf_variant",
  "damage_type"
];

async function convert () {

  const inputPath = __dirname + "/notchian/generated/data/minecraft";
  const outputPath = __dirname + "/src/registries.c";
  const headerPath = __dirname + "/include/registries.h";

  const registries = await scanDirectory(inputPath);
  const registryBuffers = [];

  for (const registry of requiredRegistries) {
    if (!(registry in registries)) {
      console.error(`Missing required registry "${registry}"!`);
      return;
    }
    if (registry.endsWith("variant")) {
      // The mob "variants" only require one valid variant to be accepted
      // Send "temperate" if available, otherwise shortest string to save memory
      if (registries[registry].includes("temperate")) {
        registryBuffers.push(serializeRegistry(registry, ["temperate"]));
      } else {
        const shortest = registries[registry].sort((a, b) => a.length - b.length)[0];
        registryBuffers.push(serializeRegistry(registry, [shortest]));
      }
    } else {
      registryBuffers.push(serializeRegistry(registry, registries[registry]));
    }
  }
  // Entries without data must exist in the client's vanilla data
  for (const [registry, entries] of [["worldgen/biome", biomes], ["dimension_type", dimensionTypes]]) {
    for (const entry of entries) {
      if (!(registries[registry] || []).includes(entry)) {
        throw new Error(`"${entry}" isn't in the vanilla "${registry}" registry`);
      }
    }
  }
  // Enchantments: only those items here carry (the Soul Speed book from
  // piglin bartering, src/potions.c ENCHANT_SOUL_SPEED is its index)
  const enchantments = ["soul_speed"];
  for (const entry of enchantments) {
    if (!(registries["enchantment"] || []).includes(entry)) {
      throw new Error(`"${entry}" isn't in the vanilla "enchantment" registry`);
    }
  }
  registryBuffers.push(serializeRegistry("enchantment", enchantments));
  // Send biomes separately - only the biomes that bareiron uses
  registryBuffers.push(serializeRegistry("worldgen/biome", biomes));
  // Send dimensions separately - only the dimensions that bareiron uses
  registryBuffers.push(serializeRegistry("dimension_type", dimensionTypes));
  const fullRegistryBuffer = Buffer.concat(registryBuffers);

  const itemsAndBlocks = await extractItemsAndBlocks();

  // Convert block names to block registry IDs for tags
  const blockTag = names => names.map(name => {
    if (!(name in itemsAndBlocks.blockRegistry)) throw new Error(`Unknown block "${name}" in tags`);
    return itemsAndBlocks.blockRegistry[name];
  });

  // A vanilla block tag (tags/block/<name>.json) cut down to the palette's
  // blocks (variants count as their base block), with nested tags resolved
  const paletteBlocks = [...new Set(Object.keys(itemsAndBlocks.palette).map(name =>
    blockVariants[name] ? blockVariants[name].base : name
  ))];
  const readBlockTag = async name => {
    const file = `${__dirname}/notchian/generated/data/minecraft/tags/block/${name}.json`;
    const blocks = new Set();
    for (const value of JSON.parse(await fs.readFile(file, "utf8")).values) {
      const id = (typeof value === "string" ? value : value.id).replace("minecraft:", "");
      if (id.startsWith("#")) (await readBlockTag(id.slice(1).replace("minecraft:", ""))).forEach(c => blocks.add(c));
      else blocks.add(id);
    }
    return blocks;
  };
  const paletteTag = async name => {
    const vanilla = await readBlockTag(name);
    return blockTag(paletteBlocks.filter(block => vanilla.has(block)));
  };

  // The client predicts mining speed, and whether a block drops anything,
  // from the tags that the tool components in items.json refer to. Without
  // incorrect_for_*_tool, every pickaxe would count as right for every
  // block. The server applies the same rules (getMiningResult and
  // isInstantlyMined in procedures.c).
  const miningTags = {};
  for (const name of [
    "mineable/pickaxe", "mineable/axe", "mineable/shovel", "mineable/hoe",
    "incorrect_for_wooden_tool", "incorrect_for_stone_tool", "incorrect_for_iron_tool",
    "incorrect_for_gold_tool", "incorrect_for_diamond_tool", "incorrect_for_netherite_tool",
    // Shears and swords
    "leaves", "wool", "sword_efficient",
    // Ladders and vines: the client climbs only blocks in this tag
    "climbable",
    // The client loads soul_speed (sent in the enchantment registry) from
    // its own data pack, which refers to this tag; a missing tag fails the
    // whole registry load ("Network Protocol Error" on join)
    "soul_speed_blocks"
  ]) {
    miningTags[name] = await paletteTag(name);
  }

  const sentTags = {
    "fluid": {
      // Water and lava, both flowing and still states
      "water": [ 1, 2 ],
      "lava": [ 3, 4 ]
    },
    "block": miningTags,
    "item": {
      "planks": [
        itemsAndBlocks.items["oak_planks"]
      ],
      // Without it a vanilla client can't draw a bow in survival (it looks
      // for an item in this tag to shoot)
      "arrows": [
        itemsAndBlocks.items["arrow"],
        itemsAndBlocks.items["tipped_arrow"],
        itemsAndBlocks.items["spectral_arrow"]
      ],
      // Referenced by soul_speed's supported_items (see soul_speed_blocks
      // above): without it the client refuses the join
      "enchantable/foot_armor": ["leather_boots", "chainmail_boots", "iron_boots",
        "golden_boots", "diamond_boots", "netherite_boots"].map(name => {
        if (!(name in itemsAndBlocks.items)) throw new Error(`Unknown item "${name}" in tags`);
        return itemsAndBlocks.items[name];
      })
    }
  };
  // The client loads every enchantment we list from its own data pack and
  // refuses the join if that data names a block or item tag we don't send
  // (29x shipped exactly that). Check them here so the build fails instead.
  for (const entry of enchantments) {
    const json = await fs.readFile(`${__dirname}/notchian/generated/data/minecraft/enchantment/${entry}.json`, "utf8");
    for (const [, tag] of json.matchAll(/"#minecraft:([a-z0-9_\/]+)"/g)) {
      if (!(tag in sentTags.block) && !(tag in sentTags.item)) {
        throw new Error(`enchantment "${entry}" needs the tag "${tag}", which isn't sent: the client would refuse to join`);
      }
    }
  }
  const tagBuffer = serializeTags(sentTags);

  const networkBlockPalette = toVarIntBuffer(Object.values(itemsAndBlocks.palette));

  // Everything here is read-only, so it's declared const. On the ESP32
  // this keeps it in flash instead of RAM.
  const sourceCode = `\
#include <stdint.h>
#include "registries.h"

// Binary contents of required "Registry Data" packets
const uint8_t registries_bin[] = {
${toCArray(fullRegistryBuffer)}
};
// Binary contents of "Update Tags" packets
const uint8_t tags_bin[] = {
${toCArray(tagBuffer)}
};

// Block palette
const uint16_t block_palette[] = { ${Object.values(itemsAndBlocks.palette).join(", ")} };
// Block palette as VarInt buffer
const uint8_t network_block_palette[] = {
${toCArray(networkBlockPalette)}
};

// Block-to-item mapping
const uint16_t B_to_I[] = { ${itemsAndBlocks.mappingWithOverrides.join(", ")} };
// Item-to-block mapping
block_t I_to_B (uint16_t item) {
  switch (item) {
    ${itemsAndBlocks.mapping.map((c, i) => c ? `case ${c}: return ${i};\n    ` : "").join("")}
    default: break;
  }
  return 0;
}
`;

  const headerCode = `\
#ifndef H_REGISTRIES
#define H_REGISTRIES

#include <stdint.h>

// Binary packet data (${fullRegistryBuffer.length + tagBuffer.length} bytes total)
extern const uint8_t registries_bin[${fullRegistryBuffer.length}];
extern const uint8_t tags_bin[${tagBuffer.length}];

// A block ID (B_ below): an index into block_palette. 16 bits: the IDs
// below 256 are the old 8-bit ones, so saved worlds keep their blocks.
typedef uint16_t block_t;
// Number of block IDs
#define B_COUNT ${Object.keys(itemsAndBlocks.palette).length}
// Not a block: marks an empty block change entry (and "unknown" in caches)
#define B_NONE 0xFFFF

extern const uint16_t block_palette[B_COUNT]; // Block palette
extern const uint8_t network_block_palette[${networkBlockPalette.length}]; // Block palette as VarInt buffer
extern const uint16_t B_to_I[B_COUNT]; // Block-to-item mapping
block_t I_to_B (uint16_t item); // Item-to-block mapping

// Block identifiers
${Object.keys(itemsAndBlocks.palette).map((c, i) => `#define B_${c} ${i}`).join("\n")}

// Item identifiers
${Object.entries(itemsAndBlocks.items).map(c => `#define I_${c[0]} ${c[1]}`).join("\n")}

// Biome identifiers
${biomes.map((c, i) => `#define W_${c} ${i}`).join("\n")}
#define W_COUNT ${biomes.length}

// Dimension type identifiers
${dimensionTypes.map((c, i) => `#define DIM_${c} ${i}`).join("\n")}

// Damage type identifiers
${registries["damage_type"].map((c, i) => `#define D_${c} ${i}`).join("\n")}

#endif
`;

  await fs.writeFile(outputPath, sourceCode);
  await fs.writeFile(headerPath, headerCode);
  console.log("Done. Wrote to `registries.c` and `registries.h`");

}

convert().catch(err => {
  console.error(err);
  process.exitCode = 1;
});
