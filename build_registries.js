const fs = require("fs/promises");
const path = require("path");

// Overrides for block-to-item conversion (what mining a block gives, B_to_I)
// Blocks not listed here give their own item, if they have one.
// A value of null means the block gives nothing.
const blockToItemOverrides = {
  "grass_block": "dirt",
  "snowy_grass_block": "dirt",
  "stone": "cobblestone",
  "diamond_ore": "diamond",
  "gold_ore": "raw_gold",
  "redstone_ore": "redstone",
  "iron_ore": "raw_iron",
  "coal_ore": "coal",
  "copper_ore": "raw_copper",
  "snow": "snowball",
  "dead_bush": "stick",
  "nether_gold_ore": "gold_nugget",
  "nether_quartz_ore": "quartz",
  "crimson_nylium": "netherrack",
  "warped_nylium": "netherrack",
  "weeping_vines_plant": "weeping_vines",
  "twisting_vines_plant": "twisting_vines",
  "spawner": null
};

/**
 * The block palette. A block's index in this list is its 8-bit B_ ID,
 * and the world is saved to flash as raw B_ IDs. This list is therefore
 * frozen: never reorder, insert or remove entries, or saved blocks will
 * turn into other blocks.
 *
 * It is the palette that the old whitelist + registry order algorithm
 * built from the 1.21.8 data. New blocks take over unused filler entries
 * through `paletteSubstitutions` below; this list itself stays as it is.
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
 * Never reuse entry 255: block_changes uses 0xFF to mark an empty entry,
 * so a block with ID 255 can't be placed or saved.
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
  "prismarine_stairs": "twisting_vines_plant"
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
  "white_bed_head": { base: "white_bed", properties: { part: "head" } },
  "red_bed_head": { base: "red_bed", properties: { part: "head" } }
};
// Fluid levels (water_1 to water_7, and lava_2, lava_4, lava_6)
for (let i = 1; i <= 7; i ++) {
  blockVariants["water_" + i] = { base: "water", properties: { level: `${i}` } };
}
for (const i of [2, 4, 6]) {
  blockVariants["lava_" + i] = { base: "lava", properties: { level: `${i}` } };
}

// Biomes, indexed by W_ ID. Chunk data stores these IDs, so only append.
// The overworld generator uses the first 4, plus "beach" between them.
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
  "end_barrens"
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
    if (index === 255) throw new Error(`Can't substitute "${oldName}": ID 255 can't be stored in block_changes`);
    names[index] = newName;
  }

  if (new Set(names).size !== 256) {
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
    // block. Nothing may place ID 255 (0xFF marks empty block changes).
    mapping.push(variant || i === 255 ? 0 : (items[block] || 0));

    if (block in blockToItemOverrides) {
      const drop = blockToItemOverrides[block];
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

  // The client predicts mining speed from these tags
  const tagBuffer = serializeTags({
    "fluid": {
      // Water and lava, both flowing and still states
      "water": [ 1, 2 ],
      "lava": [ 3, 4 ]
    },
    "block": {
      "mineable/pickaxe": blockTag([
        "stone",
        "stone_slab",
        "cobblestone",
        "cobblestone_slab",
        "sandstone",
        "sandstone_slab",
        "ice",
        "diamond_ore",
        "gold_ore",
        "redstone_ore",
        "iron_ore",
        "coal_ore",
        "copper_ore",
        "furnace",
        "iron_block",
        "gold_block",
        "diamond_block",
        "redstone_block",
        "coal_block",
        "copper_block",
        // Nether, stronghold and End blocks
        "netherrack",
        "nether_quartz_ore",
        "nether_gold_ore",
        "ancient_debris",
        "crimson_nylium",
        "warped_nylium",
        "basalt",
        "polished_basalt",
        "blackstone",
        "gilded_blackstone",
        "polished_blackstone_bricks",
        "cracked_polished_blackstone_bricks",
        "magma_block",
        "obsidian",
        "crying_obsidian",
        "nether_bricks",
        "nether_brick_fence",
        "nether_brick_stairs",
        "spawner",
        "bone_block",
        "stone_bricks",
        "mossy_stone_bricks",
        "cracked_stone_bricks",
        "chiseled_stone_bricks",
        "iron_bars",
        "end_stone",
        "end_stone_bricks"
      ]),
      "mineable/axe": blockTag([
        "oak_log",
        "oak_planks",
        "oak_wood",
        "oak_slab",
        "crafting_table",
        "chest",
        "crimson_stem",
        "warped_stem"
      ]),
      "mineable/shovel": blockTag([
        "grass_block",
        "dirt",
        "sand",
        "snow",
        "snow_block",
        "mud",
        "soul_sand",
        "soul_soil"
      ]),
      "leaves": blockTag([
        "oak_leaves"
      ])
    },
    "item": {
      "planks": [
        itemsAndBlocks.items["oak_planks"]
      ]
    }
  });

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
uint8_t I_to_B (uint16_t item) {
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

extern const uint16_t block_palette[256]; // Block palette
extern const uint8_t network_block_palette[${networkBlockPalette.length}]; // Block palette as VarInt buffer
extern const uint16_t B_to_I[256]; // Block-to-item mapping
uint8_t I_to_B (uint16_t item); // Item-to-block mapping

// Block identifiers
${Object.keys(itemsAndBlocks.palette).map((c, i) => `#define B_${c} ${i}`).join("\n")}

// Item identifiers
${Object.entries(itemsAndBlocks.items).map(c => `#define I_${c[0]} ${c[1]}`).join("\n")}

// Biome identifiers
${biomes.map((c, i) => `#define W_${c} ${i}`).join("\n")}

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
