#pragma once

#include "core/types.hpp"
#include "game/entities.hpp"
#include "render/frustum.hpp"
#include "render/sky_tiles.hpp"
#include "world/block_palette.hpp"
#include "world/chunk_world.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace ss {

inline uint32_t pack_yaw_cs_snorm(float yaw_rad) {
    if (yaw_rad == 0.0f) return 0x00007FFFu;
    const float c = std::clamp(std::cos(yaw_rad), -1.0f, 1.0f);
    const float s = std::clamp(std::sin(yaw_rad), -1.0f, 1.0f);
    const int16_t ic = static_cast<int16_t>(std::lround(c * 32767.0f));
    const int16_t is = static_cast<int16_t>(std::lround(s * 32767.0f));
    return static_cast<uint32_t>(static_cast<uint16_t>(ic)) |
           (static_cast<uint32_t>(static_cast<uint16_t>(is)) << 16u);
}

struct EntityBoxGPU {
    float px, py, pz;
    uint32_t cs_packed;  // packSnorm2x16(cos(yaw), sin(yaw))
    float sx, sy, sz;
    uint8_t r, g, b, shape;
};
static_assert(sizeof(EntityBoxGPU) == 32, "EntityBoxGPU must be 32 bytes");

/// Single-draw-call instanced 3D entity & Blobbies renderer matching Reversed-Z [0,1].
class EntityRenderer {
public:
    EntityRenderer() = default;
    ~EntityRenderer();

    EntityRenderer(const EntityRenderer&) = delete;
    EntityRenderer& operator=(const EntityRenderer&) = delete;

    bool init();
    void destroy();

    void render(
        const Mat4& view_proj, const Frustum& frustum, const Vec3& eye,
        EntityManager& entities, double alpha, bool blobbies,
        int32_t self_eid, uint32_t frame_slot,
        const ChunkWorld* world = nullptr, const BlockPalette* pal = nullptr,
        bool entity_culling = true, int render_distance = 8, SkyTiles* sky = nullptr,
        const AABB* outline = nullptr);

    uint32_t last_box_count() const { return last_box_count_; }
    const std::vector<const Entity*>& visible_nametags() const { return visible_nametags_; }

private:
    static constexpr uint32_t kInFlight = 3;
    static constexpr uint32_t kMaxBoxes = 4096;
    static constexpr size_t kMaxNametags = 48;

    uint32_t program_ = 0;
    int32_t u_view_proj_loc_ = -1;
    int32_t u_eye_loc_ = -1;
    uint32_t vao_ = 0;
    uint32_t cube_ebo_ = 0;
    uint32_t ring_vbo_ = 0;
    EntityBoxGPU* ring_ptr_ = nullptr;
    std::vector<EntityBoxGPU> staging_;
    std::vector<size_t> entity_ends_;  // end index in staging_ of each drawn entity
    std::vector<const Entity*> visible_nametags_;
    std::vector<std::pair<float, const Entity*>> tag_candidates_;  // squared distance
    uint32_t last_box_count_ = 0;
};

}  // namespace ss
