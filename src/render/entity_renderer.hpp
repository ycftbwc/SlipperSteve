#pragma once

#include "core/types.hpp"
#include "game/entities.hpp"
#include "render/frustum.hpp"
#include "world/block_palette.hpp"
#include "world/chunk_world.hpp"

#include <cstdint>

namespace ss {

struct EntityBoxGPU {
    float px, py, pz, yaw;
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
        bool entity_culling = true, int render_distance = 8);

    uint32_t last_box_count() const { return last_box_count_; }

private:
    static constexpr uint32_t kInFlight = 3;
    static constexpr uint32_t kMaxBoxes = 4096;

    uint32_t program_ = 0;
    int32_t u_view_proj_loc_ = -1;
    uint32_t vao_ = 0;
    uint32_t cube_vbo_ = 0;
    uint32_t cube_ebo_ = 0;
    uint32_t ring_vbo_ = 0;
    EntityBoxGPU* ring_ptr_ = nullptr;
    uint32_t last_box_count_ = 0;
};

}  // namespace ss
