#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace ss {

struct IconUV {
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 0.0f;
    float v1 = 0.0f;
    bool tint_fallback = false;
};

/// 512x256 RGBA8 item/block icon atlas (512 16x16 slots) loaded from local 1.8.9 packs with procedural fallbacks.
class ItemTextureAtlas {
public:
    static constexpr uint32_t kAtlasW = 512;
    static constexpr uint32_t kAtlasH = 256;
    static constexpr uint32_t kTile = 16;
    static constexpr uint32_t kCols = 32;
    static constexpr uint32_t kRows = 16;
    static constexpr uint32_t kMaxSlots = 512;

    std::vector<uint8_t> pixels;
    uint32_t loaded_pack_icons = 0;

    void init_fallbacks();
    void load(const std::string& pack_dir, const std::string& jar_path);
    IconUV lookup(int16_t id, int16_t damage) const;

private:
    static uint32_t make_key(int16_t id, int16_t damage) {
        return (static_cast<uint32_t>(static_cast<uint16_t>(id)) << 16) |
               static_cast<uint32_t>(static_cast<uint16_t>(damage));
    }

    IconUV slot_uv(uint32_t slot, bool tint_fallback) const;
    void blit_rgba_tile(uint32_t slot, const uint8_t* src, uint32_t w, uint32_t h);
    uint32_t fallback_slot_for(int16_t id) const;

    uint32_t next_slot_ = 0;
    std::unordered_map<uint32_t, uint32_t> slot_map_;
    uint16_t fast_slot_[512]{};
};

}  // namespace ss
