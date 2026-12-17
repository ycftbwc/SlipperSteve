#include "render/item_atlas.hpp"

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
    {7, 0, "assets/minecraft/textures/blocks/bedrock.png"},
    {17, 0, "assets/minecraft/textures/blocks/log_oak.png"},
    {20, 0, "assets/minecraft/textures/blocks/glass.png"},
    {24, 0, "assets/minecraft/textures/blocks/sandstone_normal.png"},
    {30, 0, "assets/minecraft/textures/blocks/web.png"},
    {41, 0, "assets/minecraft/textures/blocks/gold_block.png"},
    {42, 0, "assets/minecraft/textures/blocks/iron_block.png"},
    {45, 0, "assets/minecraft/textures/blocks/brick.png"},
    {46, 0, "assets/minecraft/textures/blocks/tnt_side.png"},
    {47, 0, "assets/minecraft/textures/blocks/bookshelf.png"},
    {49, 0, "assets/minecraft/textures/blocks/obsidian.png"},
    {50, 0, "assets/minecraft/textures/blocks/torch_on.png"},
    {54, 0, "assets/minecraft/textures/blocks/planks_oak.png"},
    {57, 0, "assets/minecraft/textures/blocks/diamond_block.png"},
    {58, 0, "assets/minecraft/textures/blocks/crafting_table_front.png"},
    {61, 0, "assets/minecraft/textures/blocks/furnace_front_off.png"},
    {65, 0, "assets/minecraft/textures/blocks/ladder.png"},
    {89, 0, "assets/minecraft/textures/blocks/glowstone.png"},
    {121, 0, "assets/minecraft/textures/blocks/end_stone.png"},
    {130, 0, "assets/minecraft/textures/blocks/obsidian.png"},
    {133, 0, "assets/minecraft/textures/blocks/emerald_block.png"},
    {155, 0, "assets/minecraft/textures/blocks/quartz_block_side.png"},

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
    {272, 0, "assets/minecraft/textures/items/stone_sword.png"},
    {276, 0, "assets/minecraft/textures/items/diamond_sword.png"},
    {278, 0, "assets/minecraft/textures/items/diamond_pickaxe.png"},
    {279, 0, "assets/minecraft/textures/items/diamond_axe.png"},
    {280, 0, "assets/minecraft/textures/items/stick.png"},
    {282, 0, "assets/minecraft/textures/items/mushroom_stew.png"},
    {283, 0, "assets/minecraft/textures/items/gold_sword.png"},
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
    {320, 0, "assets/minecraft/textures/items/porkchop_cooked.png"},
    {322, 0, "assets/minecraft/textures/items/apple_golden.png"},
    {325, 0, "assets/minecraft/textures/items/bucket_empty.png"},
    {326, 0, "assets/minecraft/textures/items/bucket_water.png"},
    {327, 0, "assets/minecraft/textures/items/bucket_lava.png"},
    {332, 0, "assets/minecraft/textures/items/snowball.png"},
    {339, 0, "assets/minecraft/textures/items/paper.png"},
    {340, 0, "assets/minecraft/textures/items/book_normal.png"},
    {341, 0, "assets/minecraft/textures/items/slimeball.png"},
    {344, 0, "assets/minecraft/textures/items/egg.png"},
    {345, 0, "assets/minecraft/textures/items/compass.png"},
    {346, 0, "assets/minecraft/textures/items/fishing_rod_uncast.png"},
    {347, 0, "assets/minecraft/textures/items/clock.png"},
    {354, 0, "assets/minecraft/textures/items/cake.png"},
    {355, 0, "assets/minecraft/textures/items/bed.png"},
    {359, 0, "assets/minecraft/textures/items/shears.png"},
    {364, 0, "assets/minecraft/textures/items/beef_cooked.png"},
    {368, 0, "assets/minecraft/textures/items/ender_pearl.png"},
    {373, 0, "assets/minecraft/textures/items/potion_bottle_drinkable.png"},
    {373, 1, "assets/minecraft/textures/items/potion_bottle_splash.png"},
    {377, 0, "assets/minecraft/textures/items/blaze_powder.png"},
    {384, 0, "assets/minecraft/textures/items/experience_bottle.png"},
    {385, 0, "assets/minecraft/textures/items/fireball.png"},
    {388, 0, "assets/minecraft/textures/items/emerald.png"},
    {399, 0, "assets/minecraft/textures/items/nether_star.png"},
    {403, 0, "assets/minecraft/textures/items/book_enchanted.png"},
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
            const size_t off = (static_cast<size_t>(by + y) * ItemTextureAtlas::kAtlasSize + (bx + x)) * 4u;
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
    pixels.assign(static_cast<size_t>(kAtlasSize) * kAtlasSize * 4u, 0u);
    slot_map_.clear();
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
            const size_t doff = (static_cast<size_t>(by + y) * kAtlasSize + (bx + x)) * 4u;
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
        load_one(95, d, std::string("assets/minecraft/textures/blocks/glass_") + nm + ".png");
        load_one(159, d, std::string("assets/minecraft/textures/blocks/hardened_clay_stained_") + nm + ".png");
        // In 1.8.9 dye metadata 0=black(15), 15=white(0)
        load_one(351, static_cast<int16_t>(15 - d),
                 std::string("assets/minecraft/textures/items/dye_powder_") + nm + ".png");
    }
}

IconUV ItemTextureAtlas::slot_uv(uint32_t slot, bool tint_fallback) const {
    const float col = static_cast<float>(slot % kCols);
    const float row = static_cast<float>(slot / kCols);
    const float inv = static_cast<float>(kTile) / static_cast<float>(kAtlasSize);
    return {col * inv, row * inv, (col + 1.0f) * inv, (row + 1.0f) * inv, tint_fallback};
}

uint32_t ItemTextureAtlas::fallback_slot_for(int16_t id) const {
    if (id == 267 || id == 268 || id == 272 || id == 276 || id == 283) return kFbSword;
    if (id == 345 || id == 347) return kFbCompass;
    if (id == 355) return kFbBed;
    if (id == 260 || id == 322) return kFbApple;
    if (id == 373 || id == 384) return kFbPotion;
    if (id == 368 || id == 332 || id == 344 || id == 341) return kFbOrb;
    if (id >= 298 && id <= 317) return kFbArmor;
    if (id >= 1 && id < 256) return kFbBlock;
    return kFbGeneric;
}

IconUV ItemTextureAtlas::lookup(int16_t id, int16_t damage) const {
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
