#pragma once

#include "core/types.hpp"

#include <cstdint>
#include <vector>

typedef struct __GLsync* GLsync;

namespace ss {

struct SectionMeshInfo {
    int32_t origin_x = 0;
    int32_t origin_y = 0;
    int32_t origin_z = 0;
    uint32_t first_quad = 0;
    uint32_t quad_count = 0;
};

struct DrawElementsIndirectCommand {
    uint32_t count;
    uint32_t instanceCount;
    uint32_t firstIndex;
    int32_t baseVertex;
    uint32_t baseInstance;
};

struct SectionOriginGPU {
    int32_t x;
    int32_t y;
    int32_t z;
    int32_t pad;
};

struct RenderFrameMetrics {
    uint32_t draw_calls = 0;
    uint32_t visible_sections = 0;
    uint64_t gpu_elapsed_ns = 0;
    uint64_t cpu_submit_ns = 0;
};

class WorldRenderer {
public:
    WorldRenderer() = default;
    ~WorldRenderer();

    WorldRenderer(const WorldRenderer&) = delete;
    WorldRenderer& operator=(const WorldRenderer&) = delete;

    bool init(uint32_t win_w, uint32_t win_h, float render_scale, uint32_t max_sections);
    void destroy();

    void resize(uint32_t win_w, uint32_t win_h);
    void upload_static_world(const std::vector<PackedQuad>& quads, const std::vector<SectionMeshInfo>& sections);

    RenderFrameMetrics render_frame(const Vec3& eye, const Mat4& view_proj);

    uint64_t total_quads() const { return total_quads_; }
    uint32_t total_sections() const { return static_cast<uint32_t>(sections_.size()); }

private:
    struct VisibleEntry {
        uint32_t section_idx;
        float dist2;
    };

    bool create_shaders();
    bool create_render_scale_fbo();
    void destroy_render_scale_fbo();

    static constexpr uint32_t kInFlight = 2;
    static constexpr uint32_t kQueryRing = 3;
    static constexpr uint32_t kMaxQuadsPerSection = 16384;

    uint32_t program_ = 0;
    int32_t u_view_proj_loc_ = -1;
    uint32_t vao_ = 0;
    uint32_t ebo_ = 0;
    uint32_t quad_ssbo_ = 0;

    uint32_t indirect_buf_[kInFlight]{};
    uint32_t origin_buf_[kInFlight]{};
    DrawElementsIndirectCommand* indirect_ptr_[kInFlight]{};
    SectionOriginGPU* origin_ptr_[kInFlight]{};
    GLsync fences_[kInFlight]{};

    uint32_t gpu_queries_[kQueryRing]{};
    bool query_issued_[kQueryRing]{};

    uint32_t fbo_ = 0;
    uint32_t color_rb_ = 0;
    uint32_t depth_rb_ = 0;
    uint32_t fbo_w_ = 0;
    uint32_t fbo_h_ = 0;

    uint32_t win_w_ = 1024;
    uint32_t win_h_ = 768;
    float render_scale_ = 1.0f;
    uint32_t max_sections_ = 16384;
    uint32_t frame_index_ = 0;
    uint64_t total_quads_ = 0;

    std::vector<SectionMeshInfo> sections_;
    std::vector<VisibleEntry> visible_scratch_;
};

}  // namespace ss
