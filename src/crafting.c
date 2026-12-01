#include <string.h>
#include <stdio.h>

#include "globals.h"
#include "registries.h"
#include "tools.h"
#include "crafting.h"

/* ------------------------------------------------------ bows and arrows */

// Arrows (flint over a stick over a feather, in any column: 4 arrows),
// spectral arrows (4 glowstone dust around an arrow: 2) and bows (3
// sticks and 3 string, either way around), all shaped recipes
// that need the 3x3 grid of a crafting table. `filled` is how many slots
// hold something. Returns true if the grid holds one of them.
static uint8_t getBowCraftingOutput (PlayerData *player, uint8_t filled, uint8_t *count, uint16_t *item) {
  // Read through player (PlayerData is packed: no uint16_t pointers into it)
  if (filled == 3) {
    for (int col = 0; col < 3; col ++) {
      if (
        player->craft_items[col] == I_flint &&
        player->craft_items[col + 3] == I_stick &&
        player->craft_items[col + 6] == I_feather
      ) {
        *item = I_arrow;
        *count = 4;
        return true;
      }
    }
  } else if (filled == 5) {
    // Spectral arrows: glowstone dust around an arrow (a plus) -> 2
    if (
      player->craft_items[4] == I_arrow &&
      player->craft_items[1] == I_glowstone_dust && player->craft_items[3] == I_glowstone_dust &&
      player->craft_items[5] == I_glowstone_dust && player->craft_items[7] == I_glowstone_dust
    ) {
      *item = I_spectral_arrow;
      *count = 2;
      return true;
    }
  } else if (filled == 6) {
    //  . S T      T S .
    //  S . T  or  T . S    (S stick, T string)
    //  . S T      T S .
    for (int mirror = 0; mirror < 2; mirror ++) {
      int string_col = mirror ? 0 : 2, side_col = mirror ? 2 : 0;
      if (
        player->craft_items[1] == I_stick &&
        player->craft_items[7] == I_stick &&
        player->craft_items[3 + side_col] == I_stick &&
        player->craft_items[string_col] == I_string &&
        player->craft_items[3 + string_col] == I_string &&
        player->craft_items[6 + string_col] == I_string
      ) {
        *item = I_bow;
        *count = 1;
        return true;
      }
    }
  }
  return false;
}

static void getCraftingOutputInner (PlayerData *player, uint8_t *count, uint16_t *item);

// Vanilla takes any planks where these recipes ask for planks: spruce and
// acacia planks (from village logs) count as oak planks while the grid is
// matched (results still come out as the oak version, the only wood set
// this palette has in full), except the bed, which only needs "planks".
void getCraftingOutput (PlayerData *player, uint8_t *count, uint16_t *item) {
  if (player->flags & 0x80) { getCraftingOutputInner(player, count, item); return; }
  uint16_t saved[9];
  uint8_t swapped = 0;
  for (int i = 0; i < 9; i ++) {
    saved[i] = player->craft_items[i];
    if (saved[i] == I_spruce_planks || saved[i] == I_acacia_planks) { player->craft_items[i] = I_oak_planks; swapped = 1; }
  }
  getCraftingOutputInner(player, count, item);
  if (swapped) for (int i = 0; i < 9; i ++) player->craft_items[i] = saved[i];
}

static void getCraftingOutputInner (PlayerData *player, uint8_t *count, uint16_t *item) {

  // Exit early if craft_items has been locked
  if (player->flags & 0x80) {
    *count = 0;
    *item = 0;
    return;
  }

  uint8_t i, filled = 0, first = 10, identical = true;
  for (i = 0; i < 9; i ++) {
    if (player->craft_items[i]) {
      filled ++;
      if (first == 10) first = i;
      else if (player->craft_items[i] != player->craft_items[first]) {
        identical = false;
      }
    }
  }

  uint16_t first_item = first < 9 ? player->craft_items[first] : 0;
  uint8_t first_col = first % 3, first_row = first / 3;

  if (getBowCraftingOutput(player, filled, count, item)) return; // Bows and arrows (above)

  /* ---- bareiron+ path to the End (shapeless, like vanilla) ---- */
  // Blaze rod -> 2 blaze powder
  if (filled == 1 && first_item == I_blaze_rod) { *item = I_blaze_powder; *count = 2; return; }
  // Ender pearl + blaze powder -> eye of ender
  if (filled == 2) {
    for (i = first + 1; i < 9 && !player->craft_items[i]; i ++);
    if (i < 9 && (
      (first_item == I_ender_pearl && player->craft_items[i] == I_blaze_powder) ||
      (first_item == I_blaze_powder && player->craft_items[i] == I_ender_pearl)
    )) { *item = I_ender_eye; *count = 1; return; }
  }
  /* ---- end of the path to the End ---- */

  switch (filled) {

    case 0:
      *item = 0;
      *count = 0;
      return;

    case 1:
      switch (first_item) {
        case I_oak_log: *item = I_oak_planks; *count = 4; return;
        case I_spruce_log: *item = I_spruce_planks; *count = 4; return;
        case I_acacia_log: *item = I_acacia_planks; *count = 4; return;
        case I_oak_planks: *item = I_oak_button; *count = 1; return;
        case I_iron_block: *item = I_iron_ingot; *count = 9; return;
        case I_gold_block: *item = I_gold_ingot; *count = 9; return;
        case I_diamond_block: *item = I_diamond; *count = 9; return;
        case I_redstone_block: *item = I_redstone; *count = 9; return;
        case I_coal_block: *item = I_coal; *count = 9; return;
        case I_copper_block: *item = I_copper_ingot; *count = 9; return;
        case I_oak_wood: *item = I_oak_planks; *count = 4; return;
        case I_iron_ingot: *item = I_iron_nugget; *count = 9; return;
        case I_gold_ingot: *item = I_gold_nugget; *count = 9; return;
        case I_bone: *item = I_bone_meal; *count = 3; return;
        case I_hay_block: *item = I_wheat; *count = 9; return;

        default: break;
      }
      break;

    case 2:
      // Flint and steel (shapeless): an iron ingot and a flint anywhere
      for (i = first + 1; i < 9 && !player->craft_items[i]; i ++);
      if (i < 9 && (
        (first_item == I_iron_ingot && player->craft_items[i] == I_flint) ||
        (first_item == I_flint && player->craft_items[i] == I_iron_ingot)
      )) {
        *item = I_flint_and_steel;
        *count = 1;
        return;
      }
      switch (first_item) {
        case I_oak_planks:
          if (first_col != 2 && player->craft_items[first + 1] == I_oak_planks) {
            *item = I_oak_pressure_plate;
            *count = 1;
            return;
          } else if (first_row != 2 && player->craft_items[first + 3] == I_oak_planks) {
            *item = I_stick;
            *count = 4;
            return;
          }
          break;
        case I_charcoal:
        case I_coal:
          if (first_row != 2 && player->craft_items[first + 3] == I_stick) {
            *item = I_torch;
            *count = 4;
            return;
          }
          break;
        case I_iron_ingot:
          if (
            (
              first_row != 2 && first_col != 2 &&
              player->craft_items[first + 4] == I_iron_ingot
            ) || (
              first_row != 2 && first_col != 0 &&
              player->craft_items[first + 2] == I_iron_ingot
            )
          ) {
            *item = I_shears;
            *count = 1;
            return;
          }
          break;

        default: break;
      }
      break;

    case 3:
      // Bread: three wheat in a row
      if (first_item == I_wheat && first_col == 0 &&
          player->craft_items[first + 1] == I_wheat && player->craft_items[first + 2] == I_wheat) {
        *item = I_bread;
        *count = 1;
        return;
      }
      // Bucket: iron ingots in a V
      //   I . I
      //   . I .
      if (
        first_item == I_iron_ingot && first_col == 0 && first_row < 2 &&
        player->craft_items[first + 2] == I_iron_ingot &&
        player->craft_items[first + 4] == I_iron_ingot
      ) {
        *item = I_bucket;
        *count = 1;
        return;
      }
      switch (first_item) {
        case I_oak_planks:
        case I_cobblestone:
        case I_stone:
        case I_snow_block:
          // Slab recipes
          if (
            first_col == 0 &&
            player->craft_items[first + 1] == first_item &&
            player->craft_items[first + 2] == first_item
          ) {
            if (first_item == I_oak_planks) *item = I_oak_slab;
            else if (first_item == I_cobblestone) *item = I_cobblestone_slab;
            else if (first_item == I_stone) *item = I_stone_slab;
            else if (first_item == I_snow_block) *item = I_snow;
            *count = 6;
            return;
          }
          // Stone and snow blocks make no tools (vanilla's stone tools take
          // #stone_tool_materials: cobblestone, blackstone, cobbled deepslate)
          if (first_item == I_stone || first_item == I_snow_block) break;
          __attribute__((fallthrough));
        case I_iron_ingot:
        case I_gold_ingot:
        case I_diamond:
        case I_netherite_ingot:
          // Shovel recipes
          if (
            first_row == 0 &&
            player->craft_items[first + 3] == I_stick &&
            player->craft_items[first + 6] == I_stick
          ) {
            if (first_item == I_oak_planks) *item = I_wooden_shovel;
            else if (first_item == I_cobblestone) *item = I_stone_shovel;
            else if (first_item == I_iron_ingot) *item = I_iron_shovel;
            else if (first_item == I_gold_ingot) *item = I_golden_shovel;
            else if (first_item == I_diamond) *item = I_diamond_shovel;
            else if (first_item == I_netherite_ingot) *item = I_netherite_shovel;
            *count = 1;
            return;
          }
          // Sword recipes
          if (
            first_row == 0 &&
            player->craft_items[first + 3] == first_item &&
            player->craft_items[first + 6] == I_stick
          ) {
            if (first_item == I_oak_planks) *item = I_wooden_sword;
            else if (first_item == I_cobblestone) *item = I_stone_sword;
            else if (first_item == I_iron_ingot) *item = I_iron_sword;
            else if (first_item == I_gold_ingot) *item = I_golden_sword;
            else if (first_item == I_diamond) *item = I_diamond_sword;
            else if (first_item == I_netherite_ingot) *item = I_netherite_sword;
            *count = 1;
            return;
          }
          break;

        default: break;
      }
      break;

    case 4:
      switch (first_item) {
        case I_oak_planks:
        case I_oak_log:
        case I_snowball:
        case I_string:
          // Uniform 2x2 shaped recipes
          if (
            first_col != 2 && first_row != 2 &&
            player->craft_items[first + 1] == first_item &&
            player->craft_items[first + 3] == first_item &&
            player->craft_items[first + 4] == first_item
          ) {
            if (first_item == I_oak_planks) { *item = I_crafting_table; *count = 1; }
            else if (first_item == I_oak_log) { *item = I_oak_wood; *count = 3; }
            else if (first_item == I_snowball) { *item = I_snow_block; *count = 1; }
            else if (first_item == I_string) { *item = I_white_wool; *count = 1; }
            return;
          }
          break;
        // Boot recipes
        case I_leather:
        case I_iron_ingot:
        case I_gold_ingot:
        case I_diamond:
        case I_netherite_ingot:
          if (
            first_col == 0 && first_row < 2 &&
            player->craft_items[first + 2] == first_item &&
            player->craft_items[first + 3] == first_item &&
            player->craft_items[first + 5] == first_item
          ) {
            if (first_item == I_leather) *item = I_leather_boots;
            else if (first_item == I_iron_ingot) *item = I_iron_boots;
            else if (first_item == I_gold_ingot) *item = I_golden_boots;
            else if (first_item == I_diamond) *item = I_diamond_boots;
            else if (first_item == I_netherite_ingot) *item = I_netherite_boots;
            *count = 1;
            return;
          }
          break;

        default: break;
      }
      break;

    case 5:
    switch (first_item) {
        case I_oak_planks:
        case I_cobblestone:
        case I_iron_ingot:
        case I_gold_ingot:
        case I_diamond:
        case I_netherite_ingot:
          // Pickaxe recipes
          if (
            first == 0 &&
            player->craft_items[first + 1] == first_item &&
            player->craft_items[first + 2] == first_item &&
            player->craft_items[first + 4] == I_stick &&
            player->craft_items[first + 7] == I_stick
          ) {
            if (first_item == I_oak_planks) *item = I_wooden_pickaxe;
            else if (first_item == I_cobblestone) *item = I_stone_pickaxe;
            else if (first_item == I_iron_ingot) *item = I_iron_pickaxe;
            else if (first_item == I_gold_ingot) *item = I_golden_pickaxe;
            else if (first_item == I_diamond) *item = I_diamond_pickaxe;
            else if (first_item == I_netherite_ingot) *item = I_netherite_pickaxe;
            *count = 1;
            return;
          }
          // Axe recipes
          if (
            first < 2 &&
            player->craft_items[first + 1] == first_item &&
            ((
              player->craft_items[first + 3] == first_item &&
              player->craft_items[first + 4] == I_stick &&
              player->craft_items[first + 7] == I_stick
            ) || (
              player->craft_items[first + 4] == first_item &&
              player->craft_items[first + 3] == I_stick &&
              player->craft_items[first + 6] == I_stick
            ))
          ) {
            if (first_item == I_oak_planks) *item = I_wooden_axe;
            else if (first_item == I_cobblestone) *item = I_stone_axe;
            else if (first_item == I_iron_ingot) *item = I_iron_axe;
            else if (first_item == I_gold_ingot) *item = I_golden_axe;
            else if (first_item == I_diamond) *item = I_diamond_axe;
            else if (first_item == I_netherite_ingot) *item = I_netherite_axe;
            *count = 1;
            return;
          }
          if (
            first_item == I_oak_planks ||
            first_item == I_cobblestone
          ) break;
          __attribute__((fallthrough));
        case I_leather:
          // Helmet recipes
          if (
            first_col == 0 && first_row < 2 &&
            player->craft_items[first + 1] == first_item &&
            player->craft_items[first + 2] == first_item &&
            player->craft_items[first + 3] == first_item &&
            player->craft_items[first + 5] == first_item
          ) {
            if (first_item == I_leather) *item = I_leather_helmet;
            else if (first_item == I_iron_ingot) *item = I_iron_helmet;
            else if (first_item == I_gold_ingot) *item = I_golden_helmet;
            else if (first_item == I_diamond) *item = I_diamond_helmet;
            else if (first_item == I_netherite_ingot) *item = I_netherite_helmet;
            *count = 1;
            return;
          }
          break;

        default: break;
      }
      break;

    case 6:
      // Bed: three wool of one colour over three planks (any row pair)
      if (first_col == 0 && first_row < 2 &&
          (first_item == I_white_wool || first_item == I_red_wool) &&
          player->craft_items[first + 1] == first_item &&
          player->craft_items[first + 2] == first_item &&
          player->craft_items[first + 3] == I_oak_planks &&
          player->craft_items[first + 4] == I_oak_planks &&
          player->craft_items[first + 5] == I_oak_planks) {
        *item = first_item == I_red_wool ? I_red_bed : I_white_bed;
        *count = 1;
        return;
      }
      // Glass panes and iron bars: two full rows of glass / iron ingots -> 16
      if (first_col == 0 && first_row < 2 && identical &&
          (first_item == I_glass || first_item == I_iron_ingot) &&
          player->craft_items[first + 1] && player->craft_items[first + 2] &&
          player->craft_items[first + 3] && player->craft_items[first + 4] &&
          player->craft_items[first + 5]) {
        *item = first_item == I_glass ? I_glass_pane : I_iron_bars;
        *count = 16;
        return;
      }
      // Oak door: planks two wide, three tall -> 3 doors
      if (first_row == 0 && first_col < 2 && identical && first_item == I_oak_planks &&
          player->craft_items[first + 1] == I_oak_planks &&
          player->craft_items[first + 3] == I_oak_planks &&
          player->craft_items[first + 4] == I_oak_planks &&
          player->craft_items[first + 6] == I_oak_planks &&
          player->craft_items[first + 7] == I_oak_planks) {
        *item = I_oak_door;
        *count = 3;
        return;
      }
      break;

    case 7:
      // Shield: planks in a Y shape with an iron ingot in the top middle
      //   P I P
      //   P P P
      //     P
      if (
        player->craft_items[1] == I_iron_ingot &&
        player->craft_items[0] == I_oak_planks &&
        player->craft_items[2] == I_oak_planks &&
        player->craft_items[3] == I_oak_planks &&
        player->craft_items[4] == I_oak_planks &&
        player->craft_items[5] == I_oak_planks &&
        player->craft_items[7] == I_oak_planks
      ) {
        *item = I_shield;
        *count = 1;
        return;
      }
      // Legging recipes
      if (identical && player->craft_items[4] == 0 && player->craft_items[7] == 0) {
        switch (first_item) {
          case I_leather: *item = I_leather_leggings; *count = 1; return;
          case I_iron_ingot: *item = I_iron_leggings; *count = 1; return;
          case I_gold_ingot: *item = I_golden_leggings; *count = 1; return;
          case I_diamond: *item = I_diamond_leggings; *count = 1; return;
          case I_netherite_ingot: *item = I_netherite_leggings; *count = 1; return;
          default: break;
        }
      }
      switch (first_item) {
        case I_oak_slab:
          if (
            identical &&
            player->craft_items[1] == 0 &&
            player->craft_items[4] == 0
          ) {
            *item = I_composter;
            *count = 1;
            return;
          }
          break;

        default: break;
      }
      break;

    case 8:
      if (identical) {
        if (player->craft_items[4] == 0) {
          // Center slot clear
          switch (first_item) {
            case I_cobblestone: *item = I_furnace; *count = 1; return;
            #ifdef ALLOW_CHESTS
            case I_oak_planks: *item = I_chest; *count = 1; return;
            #endif
            default: break;
          }
        } else if (player->craft_items[1] == 0) {
          // Top-middle slot clear (chestplate recipes)
          switch (first_item) {
            case I_leather: *item = I_leather_chestplate; *count = 1; return;
            case I_iron_ingot: *item = I_iron_chestplate; *count = 1; return;
            case I_gold_ingot: *item = I_golden_chestplate; *count = 1; return;
            case I_diamond: *item = I_diamond_chestplate; *count = 1; return;
            case I_netherite_ingot: *item = I_netherite_chestplate; *count = 1; return;
            default: break;
          }
        }
      }
      break;

    case 9:
      // Uniform 3x3 shaped recipes
      if (identical) switch (first_item) {
        case I_iron_ingot: *item = I_iron_block; *count = 1; return;
        case I_gold_ingot: *item = I_gold_block; *count = 1; return;
        case I_diamond: *item = I_diamond_block; *count = 1; return;
        case I_redstone: *item = I_redstone_block; *count = 1; return;
        case I_coal: *item = I_coal_block; *count = 1; return;
        case I_copper_ingot: *item = I_copper_block; *count = 1; return;
        case I_gold_nugget: *item = I_gold_ingot; *count = 1; return;
        case I_iron_nugget: *item = I_iron_ingot; *count = 1; return;
        case I_wheat: *item = I_hay_block; *count = 1; return;
        default: break;
      }
      break;

    default: break;

  }

  *count = 0;
  *item = 0;

}

#define registerSmeltingRecipe(a, b) \
  if (material == a && (output_item == b || output_item == 0)) output_item = b

void getSmeltingOutput (PlayerData *player) {

  // Exit early if craft_items has been locked (it holds a chest pointer)
  if (player->flags & 0x80) return;

  // The furnace's material, fuel and output are the first 3 crafting
  // table slots. Worked on in copies: PlayerData is packed, so pointers to
  // its fields would be misaligned.
  uint16_t material = player->craft_items[0];
  uint16_t fuel = player->craft_items[1];
  uint16_t output_item = player->craft_items[2];
  uint8_t material_count = player->craft_count[0];
  uint8_t fuel_count = player->craft_count[1];
  uint8_t output_count = player->craft_count[2];

  // Burn one fuel item at a time while there's material and fuel
  while (material_count != 0 && fuel_count != 0 && material != 0 && fuel != 0) {

    // A full output slot stops smelting (vanilla). Every result here
    // stacks to 64.
    if (output_count >= 64) break;
    // An empty output takes any result
    if (output_count == 0) output_item = 0;

    // Determine fuel efficiency based on the type of item
    // Since we can't represent fractions, some items use a random component
    // to represent the fractional part. In some cases (e.g. sticks), this
    // can lead to a fuel_value of 0, which means that the fuel gets consumed
    // without processing any materials.
    uint8_t fuel_value = 0;
    if (fuel == I_coal) fuel_value = 8;
    else if (fuel == I_charcoal) fuel_value = 8;
    else if (fuel == I_coal_block) fuel_value = 80;
    else if (fuel == I_oak_planks) fuel_value = 1 + (fast_rand() & 1);
    else if (fuel == I_oak_log) fuel_value = 1 + (fast_rand() & 1);
    else if (fuel == I_oak_wood || fuel == I_spruce_log || fuel == I_acacia_log) fuel_value = 1 + (fast_rand() & 1);
    else if (fuel == I_spruce_planks || fuel == I_acacia_planks) fuel_value = 1 + (fast_rand() & 1);
    else if (fuel == I_blaze_rod) fuel_value = 12;
    else if (fuel == I_crafting_table) fuel_value = 1 + (fast_rand() & 1);
    else if (fuel == I_stick) fuel_value = (fast_rand() & 1);
    else if (fuel == I_oak_sapling) fuel_value = (fast_rand() & 1);
    else if (fuel == I_wooden_axe) fuel_value = 1;
    else if (fuel == I_wooden_pickaxe) fuel_value = 1;
    else if (fuel == I_wooden_shovel) fuel_value = 1;
    else if (fuel == I_wooden_sword) fuel_value = 1;
    else if (fuel == I_wooden_hoe) fuel_value = 1;
    else break;

    uint8_t exchange = material_count > fuel_value ? fuel_value : material_count;

    registerSmeltingRecipe(I_cobblestone, I_stone);
    else registerSmeltingRecipe(I_oak_log, I_charcoal);
    else registerSmeltingRecipe(I_oak_wood, I_charcoal);
    else registerSmeltingRecipe(I_spruce_log, I_charcoal);
    else registerSmeltingRecipe(I_acacia_log, I_charcoal);
    else registerSmeltingRecipe(I_raw_copper, I_copper_ingot);
    else registerSmeltingRecipe(I_potato, I_baked_potato);
    else registerSmeltingRecipe(I_ancient_debris, I_netherite_scrap);
    else registerSmeltingRecipe(I_raw_iron, I_iron_ingot);
    else registerSmeltingRecipe(I_raw_gold, I_gold_ingot);
    else registerSmeltingRecipe(I_sand, I_glass);
    else registerSmeltingRecipe(I_chicken, I_cooked_chicken);
    else registerSmeltingRecipe(I_beef, I_cooked_beef);
    else registerSmeltingRecipe(I_porkchop, I_cooked_porkchop);
    else registerSmeltingRecipe(I_mutton, I_cooked_mutton);
    else break;

    // Only as much as fits in the output slot gets smelted; the rest of the
    // fuel burns away, like in a vanilla furnace that fills up
    if (exchange > 64 - output_count) exchange = 64 - output_count;

    output_count += exchange;
    material_count -= exchange;

    fuel_count -= 1;
    if (fuel_count == 0) fuel = 0;

    if (material_count == 0) material = 0;
  }

  player->craft_items[0] = material;
  player->craft_items[1] = fuel;
  player->craft_items[2] = output_item;
  player->craft_count[0] = material_count;
  player->craft_count[1] = fuel_count;
  player->craft_count[2] = output_count;

}
