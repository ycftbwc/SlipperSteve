#include "render/item_atlas.hpp"

#include "core/disk_cache.hpp"
#include "world/zip_png.hpp"

#include <algorithm>
#include <cstring>

namespace ss {

namespace {

enum FallbackSlot : uint32_t {
    kFbGeneric = 0,
    kFbSword = 1,
    kFbBlock = 2,
    kFbOrb = 3,
    kFbApple = 4,
    kFbPotion = 5,
    kFbCompass = 6,
    kFbBed = 7,
    kFbArmor = 8,
    kFbCount = 9,
};

constexpr const char* kDyeNames[16] = {
    "white", "orange", "magenta", "light_blue",
    "yellow", "lime", "pink", "gray",
    "silver", "cyan", "purple", "blue",
    "brown", "green", "red", "black",
};

struct ItemTexSpec {
    int16_t id;
    int16_t damage;
    const char* rel_path;
};

constexpr ItemTexSpec kStaticItemSpecs[] = {
    {1, 0, "assets/minecraft/textures/blocks/stone.png"},
    {2, 0, "assets/minecraft/textures/blocks/grass_side.png"},
    {3, 0, "assets/minecraft/textures/blocks/dirt.png"},
    {4, 0, "assets/minecraft/textures/blocks/cobblestone.png"},
    {5, 0, "assets/minecraft/textures/blocks/planks_oak.png"},
    {5, 1, "assets/minecraft/textures/blocks/planks_spruce.png"},
    {5, 2, "assets/minecraft/textures/blocks/planks_birch.png"},
    {5, 3, "assets/minecraft/textures/blocks/planks_jungle.png"},
    {5, 4, "assets/minecraft/textures/blocks/planks_acacia.png"},
    {5, 5, "assets/minecraft/textures/blocks/planks_big_oak.png"},
    {7, 0, "assets/minecraft/textures/blocks/bedrock.png"},
    {12, 0, "assets/minecraft/textures/blocks/sand.png"},
    {12, 1, "assets/minecraft/textures/blocks/red_sand.png"},
    {13, 0, "assets/minecraft/textures/blocks/gravel.png"},
    {14, 0, "assets/minecraft/textures/blocks/gold_ore.png"},
    {15, 0, "assets/minecraft/textures/blocks/iron_ore.png"},
    {16, 0, "assets/minecraft/textures/blocks/coal_ore.png"},
    {17, 0, "assets/minecraft/textures/blocks/log_oak.png"},
    {18, 0, "assets/minecraft/textures/blocks/leaves_oak.png"},
    {19, 0, "assets/minecraft/textures/blocks/sponge.png"},
    {20, 0, "assets/minecraft/textures/blocks/glass.png"},
    {21, 0, "assets/minecraft/textures/blocks/lapis_ore.png"},
    {22, 0, "assets/minecraft/textures/blocks/lapis_block.png"},
    {23, 0, "assets/minecraft/textures/blocks/dispenser_front_horizontal.png"},
    {24, 0, "assets/minecraft/textures/blocks/sandstone_normal.png"},
    {25, 0, "assets/minecraft/textures/blocks/noteblock.png"},
    {29, 0, "assets/minecraft/textures/blocks/piston_top_sticky.png"},
    {30, 0, "assets/minecraft/textures/blocks/web.png"},
    {33, 0, "assets/minecraft/textures/blocks/piston_top_normal.png"},
    {41, 0, "assets/minecraft/textures/blocks/gold_block.png"},
    {42, 0, "assets/minecraft/textures/blocks/iron_block.png"},
    {44, 0, "assets/minecraft/textures/blocks/stone_slab_side.png"},
    {45, 0, "assets/minecraft/textures/blocks/brick.png"},
    {46, 0, "assets/minecraft/textures/blocks/tnt_side.png"},
    {47, 0, "assets/minecraft/textures/blocks/bookshelf.png"},
    {48, 0, "assets/minecraft/textures/blocks/cobblestone_mossy.png"},
    {49, 0, "assets/minecraft/textures/blocks/obsidian.png"},
    {50, 0, "assets/minecraft/textures/blocks/torch_on.png"},
    {53, 0, "assets/minecraft/textures/blocks/planks_oak.png"},
    {54, 0, "assets/minecraft/textures/blocks/planks_oak.png"},
    {56, 0, "assets/minecraft/textures/blocks/diamond_ore.png"},
    {57, 0, "assets/minecraft/textures/blocks/diamond_block.png"},
    {58, 0, "assets/minecraft/textures/blocks/crafting_table_front.png"},
    {61, 0, "assets/minecraft/textures/blocks/furnace_front_off.png"},
    {65, 0, "assets/minecraft/textures/blocks/ladder.png"},
    {67, 0, "assets/minecraft/textures/blocks/cobblestone.png"},
    {73, 0, "assets/minecraft/textures/blocks/redstone_ore.png"},
    {78, 0, "assets/minecraft/textures/blocks/snow.png"},
    {79, 0, "assets/minecraft/textures/blocks/ice.png"},
    {80, 0, "assets/minecraft/textures/blocks/snow.png"},
    {81, 0, "assets/minecraft/textures/blocks/cactus_side.png"},
    {82, 0, "assets/minecraft/textures/blocks/clay.png"},
    {84, 0, "assets/minecraft/textures/blocks/jukebox_top.png"},
    {85, 0, "assets/minecraft/textures/blocks/planks_oak.png"},
    {86, 0, "assets/minecraft/textures/blocks/pumpkin_face_off.png"},
    {87, 0, "assets/minecraft/textures/blocks/netherrack.png"},
    {88, 0, "assets/minecraft/textures/blocks/soul_sand.png"},
    {89, 0, "assets/minecraft/textures/blocks/glowstone.png"},
    {96, 0, "assets/minecraft/textures/blocks/trapdoor.png"},
    {98, 0, "assets/minecraft/textures/blocks/stonebrick.png"},
    {101, 0, "assets/minecraft/textures/blocks/iron_bars.png"},
    {102, 0, "assets/minecraft/textures/blocks/glass.png"},
    {103, 0, "assets/minecraft/textures/blocks/melon_side.png"},
    {106, 0, "assets/minecraft/textures/blocks/vine.png"},
    {110, 0, "assets/minecraft/textures/blocks/mycelium_side.png"},
    {111, 0, "assets/minecraft/textures/blocks/waterlily.png"},
    {112, 0, "assets/minecraft/textures/blocks/nether_brick.png"},
    {116, 0, "assets/minecraft/textures/blocks/enchanting_table_side.png"},
    {121, 0, "assets/minecraft/textures/blocks/end_stone.png"},
    {126, 0, "assets/minecraft/textures/blocks/planks_oak.png"},
    {129, 0, "assets/minecraft/textures/blocks/emerald_ore.png"},
    {130, 0, "assets/minecraft/textures/blocks/obsidian.png"},
    {133, 0, "assets/minecraft/textures/blocks/emerald_block.png"},
    {138, 0, "assets/minecraft/textures/blocks/beacon.png"},
    {139, 0, "assets/minecraft/textures/blocks/cobblestone.png"},
    {145, 0, "assets/minecraft/textures/blocks/anvil_base.png"},
    {146, 0, "assets/minecraft/textures/blocks/planks_oak.png"},
    {152, 0, "assets/minecraft/textures/blocks/redstone_block.png"},
    {154, 0, "assets/minecraft/textures/items/hopper.png"},
    {155, 0, "assets/minecraft/textures/blocks/quartz_block_side.png"},
    {158, 0, "assets/minecraft/textures/blocks/dropper_front_horizontal.png"},
    {165, 0, "assets/minecraft/textures/blocks/slime.png"},
    {168, 0, "assets/minecraft/textures/blocks/prismarine_rough.png"},
    {169, 0, "assets/minecraft/textures/blocks/sea_lantern.png"},
    {170, 0, "assets/minecraft/textures/blocks/hay_block_side.png"},
    {172, 0, "assets/minecraft/textures/blocks/hardened_clay.png"},
    {173, 0, "assets/minecraft/textures/blocks/coal_block.png"},
    {174, 0, "assets/minecraft/textures/blocks/ice_packed.png"},
    {179, 0, "assets/minecraft/textures/blocks/red_sandstone_normal.png"},

    {256, 0, "assets/minecraft/textures/items/iron_shovel.png"},
    {257, 0, "assets/minecraft/textures/items/iron_pickaxe.png"},
    {258, 0, "assets/minecraft/textures/items/iron_axe.png"},
    {259, 0, "assets/minecraft/textures/items/flint_and_steel.png"},
    {260, 0, "assets/minecraft/textures/items/apple.png"},
    {261, 0, "assets/minecraft/textures/items/bow_standby.png"},
    {262, 0, "assets/minecraft/textures/items/arrow.png"},
    {263, 0, "assets/minecraft/textures/items/coal.png"},
    {264, 0, "assets/minecraft/textures/items/diamond.png"},
    {265, 0, "assets/minecraft/textures/items/iron_ingot.png"},
    {266, 0, "assets/minecraft/textures/items/gold_ingot.png"},
    {267, 0, "assets/minecraft/textures/items/iron_sword.png"},
    {268, 0, "assets/minecraft/textures/items/wood_sword.png"},
    {269, 0, "assets/minecraft/textures/items/wood_shovel.png"},
    {270, 0, "assets/minecraft/textures/items/wood_pickaxe.png"},
    {271, 0, "assets/minecraft/textures/items/wood_axe.png"},
    {272, 0, "assets/minecraft/textures/items/stone_sword.png"},
    {273, 0, "assets/minecraft/textures/items/stone_shovel.png"},
    {274, 0, "assets/minecraft/textures/items/stone_pickaxe.png"},
    {275, 0, "assets/minecraft/textures/items/stone_axe.png"},
    {276, 0, "assets/minecraft/textures/items/diamond_sword.png"},
    {277, 0, "assets/minecraft/textures/items/diamond_shovel.png"},
    {278, 0, "assets/minecraft/textures/items/diamond_pickaxe.png"},
    {279, 0, "assets/minecraft/textures/items/diamond_axe.png"},
    {280, 0, "assets/minecraft/textures/items/stick.png"},
    {281, 0, "assets/minecraft/textures/items/bowl.png"},
    {282, 0, "assets/minecraft/textures/items/mushroom_stew.png"},
    {283, 0, "assets/minecraft/textures/items/gold_sword.png"},
    {284, 0, "assets/minecraft/textures/items/gold_shovel.png"},
    {285, 0, "assets/minecraft/textures/items/gold_pickaxe.png"},
    {286, 0, "assets/minecraft/textures/items/gold_axe.png"},
    {287, 0, "assets/minecraft/textures/items/string.png"},
    {288, 0, "assets/minecraft/textures/items/feather.png"},
    {289, 0, "assets/minecraft/textures/items/gunpowder.png"},
    {290, 0, "assets/minecraft/textures/items/wood_hoe.png"},
    {291, 0, "assets/minecraft/textures/items/stone_hoe.png"},
    {292, 0, "assets/minecraft/textures/items/iron_hoe.png"},
    {293, 0, "assets/minecraft/textures/items/diamond_hoe.png"},
    {294, 0, "assets/minecraft/textures/items/gold_hoe.png"},
    {295, 0, "assets/minecraft/textures/items/seeds_wheat.png"},
    {296, 0, "assets/minecraft/textures/items/wheat.png"},
    {297, 0, "assets/minecraft/textures/items/bread.png"},
    {298, 0, "assets/minecraft/textures/items/leather_helmet.png"},
    {299, 0, "assets/minecraft/textures/items/leather_chestplate.png"},
    {300, 0, "assets/minecraft/textures/items/leather_leggings.png"},
    {301, 0, "assets/minecraft/textures/items/leather_boots.png"},
    {302, 0, "assets/minecraft/textures/items/chainmail_helmet.png"},
    {303, 0, "assets/minecraft/textures/items/chainmail_chestplate.png"},
    {304, 0, "assets/minecraft/textures/items/chainmail_leggings.png"},
    {305, 0, "assets/minecraft/textures/items/chainmail_boots.png"},
    {306, 0, "assets/minecraft/textures/items/iron_helmet.png"},
    {307, 0, "assets/minecraft/textures/items/iron_chestplate.png"},
    {308, 0, "assets/minecraft/textures/items/iron_leggings.png"},
    {309, 0, "assets/minecraft/textures/items/iron_boots.png"},
    {310, 0, "assets/minecraft/textures/items/diamond_helmet.png"},
    {311, 0, "assets/minecraft/textures/items/diamond_chestplate.png"},
    {312, 0, "assets/minecraft/textures/items/diamond_leggings.png"},
    {313, 0, "assets/minecraft/textures/items/diamond_boots.png"},
    {314, 0, "assets/minecraft/textures/items/gold_helmet.png"},
    {315, 0, "assets/minecraft/textures/items/gold_chestplate.png"},
    {316, 0, "assets/minecraft/textures/items/gold_leggings.png"},
    {317, 0, "assets/minecraft/textures/items/gold_boots.png"},
    {318, 0, "assets/minecraft/textures/items/flint.png"},
    {319, 0, "assets/minecraft/textures/items/porkchop_raw.png"},
    {320, 0, "assets/minecraft/textures/items/porkchop_cooked.png"},
    {321, 0, "assets/minecraft/textures/items/painting.png"},
    {322, 0, "assets/minecraft/textures/items/apple_golden.png"},
    {323, 0, "assets/minecraft/textures/items/sign.png"},
    {324, 0, "assets/minecraft/textures/items/door_wood.png"},
    {325, 0, "assets/minecraft/textures/items/bucket_empty.png"},
    {326, 0, "assets/minecraft/textures/items/bucket_water.png"},
    {327, 0, "assets/minecraft/textures/items/bucket_lava.png"},
    {330, 0, "assets/minecraft/textures/items/door_iron.png"},
    {331, 0, "assets/minecraft/textures/items/redstone_dust.png"},
    {332, 0, "assets/minecraft/textures/items/snowball.png"},
    {333, 0, "assets/minecraft/textures/items/boat.png"},
    {334, 0, "assets/minecraft/textures/items/leather.png"},
    {335, 0, "assets/minecraft/textures/items/bucket_milk.png"},
    {336, 0, "assets/minecraft/textures/items/brick.png"},
    {337, 0, "assets/minecraft/textures/items/clay_ball.png"},
    {338, 0, "assets/minecraft/textures/items/reeds.png"},
    {339, 0, "assets/minecraft/textures/items/paper.png"},
    {340, 0, "assets/minecraft/textures/items/book_normal.png"},
    {341, 0, "assets/minecraft/textures/items/slimeball.png"},
    {344, 0, "assets/minecraft/textures/items/egg.png"},
    {345, 0, "assets/minecraft/textures/items/compass.png"},
    {346, 0, "assets/minecraft/textures/items/fishing_rod_uncast.png"},
    {347, 0, "assets/minecraft/textures/items/clock.png"},
    {348, 0, "assets/minecraft/textures/items/glowstone_dust.png"},
    {349, 0, "assets/minecraft/textures/items/fish_cod_raw.png"},
    {350, 0, "assets/minecraft/textures/items/fish_cod_cooked.png"},
    {352, 0, "assets/minecraft/textures/items/bone.png"},
    {353, 0, "assets/minecraft/textures/items/sugar.png"},
    {354, 0, "assets/minecraft/textures/items/cake.png"},
    {355, 0, "assets/minecraft/textures/items/bed.png"},
    {356, 0, "assets/minecraft/textures/items/repeater.png"},
    {357, 0, "assets/minecraft/textures/items/cookie.png"},
    {358, 0, "assets/minecraft/textures/items/map_filled.png"},
    {359, 0, "assets/minecraft/textures/items/shears.png"},
    {360, 0, "assets/minecraft/textures/items/melon.png"},
    {363, 0, "assets/minecraft/textures/items/beef_raw.png"},
    {364, 0, "assets/minecraft/textures/items/beef_cooked.png"},
    {365, 0, "assets/minecraft/textures/items/chicken_raw.png"},
    {366, 0, "assets/minecraft/textures/items/chicken_cooked.png"},
    {367, 0, "assets/minecraft/textures/items/rotten_flesh.png"},
    {368, 0, "assets/minecraft/textures/items/ender_pearl.png"},
    {369, 0, "assets/minecraft/textures/items/blaze_rod.png"},
    {370, 0, "assets/minecraft/textures/items/ghast_tear.png"},
    {371, 0, "assets/minecraft/textures/items/gold_nugget.png"},
    {372, 0, "assets/minecraft/textures/items/nether_wart.png"},
    {373, 0, "assets/minecraft/textures/items/potion_bottle_drinkable.png"},
    {373, 1, "assets/minecraft/textures/items/potion_bottle_splash.png"},
    {374, 0, "assets/minecraft/textures/items/potion_bottle_empty.png"},
    {375, 0, "assets/minecraft/textures/items/spider_eye.png"},
    {376, 0, "assets/minecraft/textures/items/spider_eye_fermented.png"},
    {377, 0, "assets/minecraft/textures/items/blaze_powder.png"},
    {378, 0, "assets/minecraft/textures/items/magma_cream.png"},
    {379, 0, "assets/minecraft/textures/items/brewing_stand.png"},
    {380, 0, "assets/minecraft/textures/items/cauldron.png"},
    {381, 0, "assets/minecraft/textures/items/ender_eye.png"},
    {382, 0, "assets/minecraft/textures/items/melon_speckled.png"},
    {383, 0, "assets/minecraft/textures/items/spawn_egg.png"},
    {384, 0, "assets/minecraft/textures/items/experience_bottle.png"},
    {385, 0, "assets/minecraft/textures/items/fireball.png"},
    {386, 0, "assets/minecraft/textures/items/book_writable.png"},
    {387, 0, "assets/minecraft/textures/items/book_written.png"},
    {388, 0, "assets/minecraft/textures/items/emerald.png"},
    {389, 0, "assets/minecraft/textures/items/item_frame.png"},
    {390, 0, "assets/minecraft/textures/items/flower_pot.png"},
    {391, 0, "assets/minecraft/textures/items/carrot.png"},
    {392, 0, "assets/minecraft/textures/items/potato.png"},
    {393, 0, "assets/minecraft/textures/items/potato_baked.png"},
    {394, 0, "assets/minecraft/textures/items/potato_poisonous.png"},
    {396, 0, "assets/minecraft/textures/items/carrot_golden.png"},
    {399, 0, "assets/minecraft/textures/items/nether_star.png"},
    {400, 0, "assets/minecraft/textures/items/pumpkin_pie.png"},
    {401, 0, "assets/minecraft/textures/items/fireworks.png"},
    {403, 0, "assets/minecraft/textures/items/book_enchanted.png"},
    {404, 0, "assets/minecraft/textures/items/comparator.png"},
    {405, 0, "assets/minecraft/textures/items/netherbrick.png"},
    {406, 0, "assets/minecraft/textures/items/quartz.png"},
    {411, 0, "assets/minecraft/textures/items/rabbit_raw.png"},
    {412, 0, "assets/minecraft/textures/items/rabbit_cooked.png"},
    {413, 0, "assets/minecraft/textures/items/rabbit_stew.png"},
    {414, 0, "assets/minecraft/textures/items/rabbit_foot.png"},
    {415, 0, "assets/minecraft/textures/items/rabbit_hide.png"},
    {416, 0, "assets/minecraft/textures/items/wooden_armorstand.png"},
    {420, 0, "assets/minecraft/textures/items/lead.png"},
    {421, 0, "assets/minecraft/textures/items/name_tag.png"},
    {423, 0, "assets/minecraft/textures/items/mutton_raw.png"},
    {424, 0, "assets/minecraft/textures/items/mutton_cooked.png"},
};

void draw_bitmap_16(uint8_t* dst_atlas, uint32_t slot, const uint16_t rows[16], uint32_t rgba_le) {
    const uint32_t col = slot % ItemTextureAtlas::kCols;
    const uint32_t row = slot / ItemTextureAtlas::kCols;
    const uint32_t bx = col * ItemTextureAtlas::kTile;
    const uint32_t by = row * ItemTextureAtlas::kTile;
    for (uint32_t y = 0; y < 16u; ++y) {
        const uint16_t bits = rows[y];
        for (uint32_t x = 0; x < 16u; ++x) {
            if ((bits & static_cast<uint16_t>(0x8000u >> x)) == 0u) continue;
            const size_t off = (static_cast<size_t>(by + y) * ItemTextureAtlas::kAtlasW + (bx + x)) * 4u;
            std::memcpy(dst_atlas + off, &rgba_le, 4u);
        }
    }
}

void build_procedural_fallbacks(uint8_t* atlas) {
    static constexpr uint16_t kGeneric[16] = {
        0x0000,0x3FFC,0x7FFE,0x7FFE,0x7FFE,0x7FFE,0x7FFE,0x7FFE,
        0x7FFE,0x7FFE,0x7FFE,0x7FFE,0x7FFE,0x7FFE,0x3FFC,0x0000
    };
    static constexpr uint16_t kBlock[16] = {
        0x0000,0x7FFE,0x7FFE,0x7FFE,0x7FFE,0x7FFE,0x7FFE,0x7FFE,
        0x7FFE,0x7FFE,0x7FFE,0x7FFE,0x7FFE,0x7FFE,0x7FFE,0x0000
    };
    static constexpr uint16_t kSword[16] = {
        0x0000,0x0006,0x000E,0x001C,0x0038,0x0070,0x00E0,0x09C0,
        0x1B80,0x1F00,0x0F00,0x1D80,0x38C0,0x7000,0x6000,0x0000
    };
    static constexpr uint16_t kOrb[16] = {
        0x0000,0x07E0,0x1FF8,0x3FFC,0x7FFE,0x7FFE,0x7FFE,0x7FFE,
        0x7FFE,0x7FFE,0x7FFE,0x7FFE,0x3FFC,0x1FF8,0x07E0,0x0000
    };
    static constexpr uint16_t kApple[16] = {
        0x0080,0x0180,0x0E70,0x1FF8,0x3FFC,0x3FFC,0x3FFC,0x3FFC,
        0x3FFC,0x3FFC,0x3FFC,0x1FF8,0x1FF8,0x0E70,0x0000,0x0000
    };
    static constexpr uint16_t kPotion[16] = {
        0x03C0,0x03C0,0x0180,0x03C0,0x07E0,0x1FF8,0x3FFC,0x3FFC,
        0x3FFC,0x3FFC,0x3FFC,0x3FFC,0x1FF8,0x0FF0,0x0000,0x0000
    };
    static constexpr uint16_t kCompass[16] = {
        0x0000,0x07E0,0x1818,0x2004,0x4032,0x4062,0x80C1,0x8181,
        0x8381,0x8601,0x4402,0x4002,0x2004,0x1818,0x07E0,0x0000
    };
    static constexpr uint16_t kBed[16] = {
        0x0000,0x0000,0x0000,0x0000,0x6000,0x6000,0x7FFE,0x7FFE,
        0x7FFE,0x7FFE,0x7FFE,0x6006,0x6006,0x0000,0x0000,0x0000
    };
    static constexpr uint16_t kArmor[16] = {
        0x0000,0x381C,0x7FFE,0x7FFE,0xFFFF,0xFFFF,0x3FFC,0x3FFC,
        0x3FFC,0x3FFC,0x3FFC,0x3FFC,0x3FFC,0x1FF8,0x0000,0x0000
    };

    draw_bitmap_16(atlas, kFbGeneric, kGeneric, 0xFFFFFFFFu);
    draw_bitmap_16(atlas, kFbSword,   kSword,   0xFFEEDDBBu);
    draw_bitmap_16(atlas, kFbBlock,   kBlock,   0xFFFFFFFFu);
    draw_bitmap_16(atlas, kFbOrb,     kOrb,     0xFFBB8822u);
    draw_bitmap_16(atlas, kFbApple,   kApple,   0xFF44D8FFu);
    draw_bitmap_16(atlas, kFbPotion,  kPotion,  0xFFEE55CCu);
    draw_bitmap_16(atlas, kFbCompass, kCompass, 0xFF4466EEu);
    draw_bitmap_16(atlas, kFbBed,     kBed,     0xFF3333DDu);
    draw_bitmap_16(atlas, kFbArmor,   kArmor,   0xFFEECC88u);
}

}  // namespace

void ItemTextureAtlas::init_fallbacks() {
    pixels.assign(static_cast<size_t>(kAtlasW) * kAtlasH * 4u, 0u);
    slot_map_.clear();
    std::fill(std::begin(fast_slot_), std::end(fast_slot_), uint16_t{0xFFFFu});
    loaded_pack_icons = 0;
    next_slot_ = kFbCount;
    build_procedural_fallbacks(pixels.data());
}

void ItemTextureAtlas::blit_rgba_tile(uint32_t slot, const uint8_t* src, uint32_t w, uint32_t h) {
    if (w == 0 || h == 0 || slot >= kMaxSlots) return;
    // Animated vertical strips (compass/clock) use top square frame [0..w)
    const uint32_t crop_h = (h > w) ? w : h;
    const uint32_t col = slot % kCols;
    const uint32_t row = slot / kCols;
    const uint32_t bx = col * kTile;
    const uint32_t by = row * kTile;
    for (uint32_t y = 0; y < kTile; ++y) {
        const uint32_t sy = (y * crop_h) / kTile;
        for (uint32_t x = 0; x < kTile; ++x) {
            const uint32_t sx = (x * w) / kTile;
            const size_t soff = (static_cast<size_t>(sy) * w + sx) * 4u;
            const size_t doff = (static_cast<size_t>(by + y) * kAtlasW + (bx + x)) * 4u;
            std::memcpy(pixels.data() + doff, src + soff, 4u);
        }
    }
}

void ItemTextureAtlas::load(const std::string& pack_dir, const std::string& jar_path) {
    init_fallbacks();

    std::vector<std::string> archive_paths;
    if (!pack_dir.empty()) {
        archive_paths.push_back(pack_dir + "/F8thful - 1.8.9 - v1.2.zip");
        archive_paths.push_back(pack_dir + "/OneCraft-1.8.zip");
    }
    if (!jar_path.empty()) {
        archive_paths.push_back(jar_path);
    }

    struct AtlasCacheHeader {
        uint32_t magic;
        uint32_t loaded_icons;
        uint32_t next_slot;
        uint32_t map_count;
        uint64_t key;
    };
    struct AtlasMapEntry {
        uint32_t key;
        uint32_t slot;
    };
    constexpr uint32_t kAtlasMagic = 0x53534932u;
    constexpr size_t kPixBytes = static_cast<size_t>(kAtlasW) * kAtlasH * 4u;
    uint64_t cache_key = fnv1a_str("SS_IATLAS_V2", 14695981039346656037ULL);
    cache_key = fingerprint_files(cache_key, archive_paths);
    const std::string cache_path = cache_dir_path() + "/item_atlas_v2.bin";

    std::vector<uint8_t> cached;
    if (read_cache_file(cache_path, cached, sizeof(AtlasCacheHeader) + kPixBytes + kMaxSlots * sizeof(AtlasMapEntry)) &&
        cached.size() >= sizeof(AtlasCacheHeader) + kPixBytes) {
        AtlasCacheHeader hdr{};
        std::memcpy(&hdr, cached.data(), sizeof(hdr));
        const size_t expected = sizeof(hdr) + kPixBytes + static_cast<size_t>(hdr.map_count) * sizeof(AtlasMapEntry);
        if (hdr.magic == kAtlasMagic && hdr.key == cache_key &&
            hdr.map_count <= kMaxSlots && cached.size() == expected) {
            std::memcpy(pixels.data(), cached.data() + sizeof(hdr), kPixBytes);
            loaded_pack_icons = hdr.loaded_icons;
            next_slot_ = hdr.next_slot;
            slot_map_.clear();
            std::fill(std::begin(fast_slot_), std::end(fast_slot_), uint16_t{0xFFFFu});
            const auto* entries = reinterpret_cast<const AtlasMapEntry*>(cached.data() + sizeof(hdr) + kPixBytes);
            for (uint32_t i = 0; i < hdr.map_count; ++i) {
                slot_map_[entries[i].key] = entries[i].slot;
                const int16_t id = static_cast<int16_t>(entries[i].key >> 16);
                const int16_t dmg = static_cast<int16_t>(entries[i].key & 0xFFFFu);
                if (dmg == 0 && id >= 0 && id < 512) {
                    fast_slot_[id] = static_cast<uint16_t>(entries[i].slot);
                }
            }
            return;
        }
    }

    std::vector<ZipArchive> archives;
    for (const auto& ap : archive_paths) {
        ZipArchive za;
        if (za.open(ap)) {
            archives.push_back(std::move(za));
        }
    }
    if (archives.empty()) return;

    std::vector<uint8_t> png_bytes;
    std::vector<uint8_t> rgba;
    auto load_one = [&](int16_t id, int16_t damage, const std::string& rel_path) {
        const uint32_t key = make_key(id, damage);
        if (slot_map_.find(key) != slot_map_.end() || next_slot_ >= kMaxSlots) return;
        for (const ZipArchive& za : archives) {
            if (!za.has(rel_path)) continue;
            if (!za.read_file(rel_path, png_bytes)) continue;
            uint32_t w = 0, h = 0;
            if (!decode_png_rgba(png_bytes.data(), png_bytes.size(), w, h, rgba)) continue;
            const uint32_t slot = next_slot_++;
            blit_rgba_tile(slot, rgba.data(), w, h);
            slot_map_[key] = slot;
            if (damage == 0 && id >= 0 && id < 512) {
                fast_slot_[id] = static_cast<uint16_t>(slot);
            }
            ++loaded_pack_icons;
            return;
        }
    };

    for (const ItemTexSpec& s : kStaticItemSpecs) {
        load_one(s.id, s.damage, s.rel_path);
    }
    for (int16_t d = 0; d < 16; ++d) {
        const char* nm = kDyeNames[d];
        load_one(35, d, std::string("assets/minecraft/textures/blocks/wool_colored_") + nm + ".png");
        load_one(171, d, std::string("assets/minecraft/textures/blocks/wool_colored_") + nm + ".png");
        load_one(95, d, std::string("assets/minecraft/textures/blocks/glass_") + nm + ".png");
        load_one(160, d, std::string("assets/minecraft/textures/blocks/glass_") + nm + ".png");
        load_one(159, d, std::string("assets/minecraft/textures/blocks/hardened_clay_stained_") + nm + ".png");
        // In 1.8.9 dye metadata 0=black(15), 15=white(0)
        load_one(351, static_cast<int16_t>(15 - d),
                 std::string("assets/minecraft/textures/items/dye_powder_") + nm + ".png");
    }

    if (loaded_pack_icons > 0u) {
        const uint32_t map_cnt = static_cast<uint32_t>(slot_map_.size());
        std::vector<uint8_t> out(sizeof(AtlasCacheHeader) + kPixBytes + static_cast<size_t>(map_cnt) * sizeof(AtlasMapEntry));
        AtlasCacheHeader hdr{kAtlasMagic, loaded_pack_icons, next_slot_, map_cnt, cache_key};
        std::memcpy(out.data(), &hdr, sizeof(hdr));
        std::memcpy(out.data() + sizeof(hdr), pixels.data(), kPixBytes);
        auto* entries = reinterpret_cast<AtlasMapEntry*>(out.data() + sizeof(hdr) + kPixBytes);
        uint32_t idx = 0;
        for (const auto& [k, v] : slot_map_) {
            entries[idx++] = {k, v};
        }
        atomic_write_file(cache_path, out.data(), out.size());
    }
}

IconUV ItemTextureAtlas::slot_uv(uint32_t slot, bool tint_fallback) const {
    const float col = static_cast<float>(slot % kCols);
    const float row = static_cast<float>(slot / kCols);
    const float inv_u = static_cast<float>(kTile) / static_cast<float>(kAtlasW);
    const float inv_v = static_cast<float>(kTile) / static_cast<float>(kAtlasH);
    return {col * inv_u, row * inv_v, (col + 1.0f) * inv_u, (row + 1.0f) * inv_v, tint_fallback};
}

uint32_t ItemTextureAtlas::fallback_slot_for(int16_t id) const {
    if ((id >= 256 && id <= 258) || (id >= 267 && id <= 279) ||
        (id >= 283 && id <= 286) || (id >= 290 && id <= 294) || id == 359) {
        return kFbSword;
    }
    if (id == 261 || id == 345 || id == 346 || id == 347) return kFbCompass;
    if (id == 355) return kFbBed;
    if (id == 260 || id == 282 || id == 297 || id == 319 || id == 320 || id == 322 ||
        id == 349 || id == 350 || id == 357 || id == 360 || (id >= 363 && id <= 367) ||
        (id >= 391 && id <= 396) || id == 400 || (id >= 411 && id <= 413) || id == 423 || id == 424) {
        return kFbApple;
    }
    if (id == 373 || id == 384 || id == 335) return kFbPotion;
    if (id == 368 || id == 332 || id == 344 || id == 341 || id == 381 || id == 385) return kFbOrb;
    if (id >= 298 && id <= 317) return kFbArmor;
    if (id >= 1 && id < 256) return kFbBlock;
    return kFbGeneric;
}

IconUV ItemTextureAtlas::lookup(int16_t id, int16_t damage) const {
    if (damage == 0 && id >= 0 && id < 512 && fast_slot_[id] != 0xFFFFu) {
        return slot_uv(fast_slot_[id], false);
    }
    if (id == 373) {
        const int16_t pot_key = (damage & 0x4000) ? 1 : 0;
        if (auto it = slot_map_.find(make_key(373, pot_key)); it != slot_map_.end()) {
            return slot_uv(it->second, false);
        }
    }
    if (auto it = slot_map_.find(make_key(id, damage)); it != slot_map_.end()) {
        return slot_uv(it->second, false);
    }
    if (damage != 0) {
        if (auto it = slot_map_.find(make_key(id, 0)); it != slot_map_.end()) {
            return slot_uv(it->second, false);
        }
    }
    const uint32_t fb = fallback_slot_for(id);
    const bool tint = (fb == kFbGeneric || fb == kFbBlock);
    return slot_uv(fb, tint);
}

}  // namespace ss
