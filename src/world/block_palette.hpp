#pragma once

#include <cstdint>
#include <string>

namespace ss {

enum BlockRenderKind : uint8_t {
    BLK_KIND_AIR = 0,
    BLK_KIND_OPAQUE = 1,
    BLK_KIND_TRANSLUCENT = 2,
};

struct BlockPalette {
    uint32_t state_color[4096]{};
    uint8_t state_kind[4096]{};
    uint8_t state_occludes[4096]{};
    uint32_t loaded_pack_textures = 0;

    void init_defaults(bool remove_ground_foliage = true);
    void load_from_local_packs(const std::string& pack_dir, const std::string& jar_path, bool remove_ground_foliage);
    void rebuild_occludes();

    uint32_t color_for_state(uint16_t state) const {
        return (state < 4096u) ? state_color[state] : 0u;
    }

    uint8_t kind_for_state(uint16_t state) const {
        return (state < 4096u) ? state_kind[state] : BLK_KIND_AIR;
    }

    bool occludes_for_state(uint16_t state) const {
        return (state < 4096u) ? (state_occludes[state] != 0u) : false;
    }
};

}  // namespace ss
