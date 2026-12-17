#pragma once

#include "core/types.hpp"
#include "game/entities.hpp"

#include <cstdint>
#include <vector>

typedef struct __GLsync* GLsync;

namespace ss {

struct alignas(16) EntityBoxGPU {
    float x, y, z, yaw_rad;
    float sx, sy, sz, shape;  // shape > 0.5 = Blobbies smooth silhouette
    float r, g, b, a;
    float hurt, pad1, pad2, pad3;
};
static_assert(sizeof(EntityBoxGPU) == 64, "EntityBoxGPU must be 64 bytes");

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
        const Mat4& view_proj, const EntityManager& entities,
        double alpha, bool blobbies, int32_t self_eid);

    uint32_t last_box_count() const { return last_box_count_; }

private:
    static constexpr uint32_t kInFlight = 2;
    static constexpr uint32_t kMaxBoxes = 4096;

    uint32_t program_ = 0;
    int32_t u_view_proj_loc_ = -1;
    uint32_t vao_ = 0;
    uint32_t ssbo_[kInFlight]{};
    EntityBoxGPU* ssbo_ptr_[kInFlight]{};
    GLsync fences_[kInFlight]{};
    uint32_t frame_idx_ = 0;
    uint32_t last_box_count_ = 0;

    std::vector<EntityBoxGPU> boxes_;
};

}  // namespace ss
