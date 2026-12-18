#pragma once

#include "core/types.hpp"
#include "render/quad_pool.hpp"
#include "world/chunk_world.hpp"

#include <cstdint>
#include <unordered_map>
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

struct DrawArraysIndirectCommand {
    uint32_t count;
    uint32_t instanceCount;
    uint32_t first;
    uint32_t baseInstance;
};
static_assert(sizeof(DrawArraysIndirectCommand) == 16, "DrawArraysIndirectCommand must be 16 bytes");

struct alignas(16) GpuQuad {
    int32_t wx;     // ox + x + face_off_x
    int32_t wz;     // oz + z + face_off_z
    uint32_t meta;  // (wy + 256)[0..9] | w[10..14] | h[15..19] | u_axis_mask[20..22] | v_axis_mask[23..25]
    uint32_t rgba;  // face-shaded RGBA8
};
static_assert(sizeof(GpuQuad) == 16, "GpuQuad must be 16 bytes");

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

    bool init(uint32_t win_w, uint32_t win_h, float render_scale, uint32_t max_sections, bool streaming_pool = false);
    void destroy();

    void resize(uint32_t win_w, uint32_t win_h);

    // M1 static world upload
    void upload_static_world(const std::vector<PackedQuad>& quads, const std::vector<SectionMeshInfo>& sections);

    // M3 streaming world updates
    void upsert_section(
        const SectionKey& key,
        const std::vector<PackedQuad>& opaque_quads,
        const std::vector<PackedQuad>& translucent_quads,
        uint64_t vis_mask);
    void upsert_empty_air_section(const SectionKey& key);
    void remove_section(const SectionKey& key);
    void clear_sections();

    void wait_next_frame_slot();
    uint32_t current_slot() const { return frame_index_ % kInFlight; }
    RenderFrameMetrics begin_world_pass(const Vec3& eye, const Mat4& view_proj, bool occlusion_culling = true, uint64_t* out_t_start = nullptr);
    bool end_world_pass(RenderFrameMetrics& metrics, uint64_t t_start, bool keep_2d_state = false);
    void mark_frame_complete();
    RenderFrameMetrics render_frame(const Vec3& eye, const Mat4& view_proj, bool occlusion_culling = true);

    uint64_t total_quads() const { return total_quads_; }
    uint32_t total_sections() const { return active_sections_; }

private:
    struct FaceBuckets {
        uint32_t first[6]{};
        uint32_t count[6]{};
        int32_t plane[6]{};  // +X/+Y/+Z: min world plane; -X/-Y/-Z: max world plane
        float min_x = 0.0f, min_y = 0.0f, min_z = 0.0f;
        float max_x = 0.0f, max_y = 0.0f, max_z = 0.0f;
    };

    struct SectionRecord {
        SectionKey key{};
        int32_t origin_x = 0;
        int32_t origin_y = 0;
        int32_t origin_z = 0;
        uint64_t vis_mask = 0xFFFFFFFFFULL;
        QuadAlloc opaque_alloc{};
        uint32_t opaque_first_quad = 0;
        uint32_t opaque_quad_count = 0;
        FaceBuckets op_buckets{};
        QuadAlloc translucent_alloc{};
        uint32_t translucent_first_quad = 0;
        uint32_t translucent_quad_count = 0;
        FaceBuckets tr_buckets{};
        int32_t neighbors[6]{-1, -1, -1, -1, -1, -1};
        bool active = false;
    };

    struct SectionCullHot {
        float min_x = 0.0f, min_y = 0.0f, min_z = 0.0f;
        float max_x = 0.0f, max_y = 0.0f, max_z = 0.0f;
        float cx = 0.0f, cy = 0.0f, cz = 0.0f;
        uint32_t flags = 0u;  // bit 0 = has_opaque, bit 1 = has_translucent
    };

    struct DeferredFree {
        QuadAlloc alloc;
        uint32_t retire_frame;
    };

    struct BfsNode {
        uint32_t sec_idx;
        uint8_t enter_face;
        uint8_t forbid_mask;
    };

    bool create_shaders();
    bool create_render_scale_fbo();
    void destroy_render_scale_fbo();
    uint32_t get_or_alloc_section_slot(const SectionKey& key);
    void link_neighbors(uint32_t slot);
    void unlink_neighbors(uint32_t slot);
    void retire_deferred_frees();

    static constexpr uint32_t kInFlight = 3;
    static constexpr uint32_t kMaxQuadsPerSection = 16384;

    uint32_t program_ = 0;
    int32_t u_view_proj_loc_ = -1;
    uint32_t translucent_program_ = 0;
    int32_t tr_u_vp_loc_ = -1;
    uint32_t blit_program_ = 0;
    uint32_t vao_ = 0;
    uint32_t blit_vao_ = 0;
    uint32_t quad_ssbo_ = 0;

    uint32_t indirect_buf_[kInFlight]{};
    DrawArraysIndirectCommand* indirect_ptr_[kInFlight]{};
    uint32_t tr_indirect_buf_[kInFlight]{};
    DrawArraysIndirectCommand* tr_indirect_ptr_[kInFlight]{};
    GLsync fences_[kInFlight]{};

    uint32_t gpu_query_ = 0;
    bool query_pending_ = false;
    bool query_active_ = false;
    uint32_t query_issued_frame_ = 0;

    uint32_t fbo_ = 0;
    uint32_t color_tex_ = 0;
    uint32_t depth_rb_ = 0;
    uint32_t fbo_w_ = 0;
    uint32_t fbo_h_ = 0;

    uint32_t win_w_ = 1024;
    uint32_t win_h_ = 768;
    float render_scale_ = 1.0f;
    uint32_t max_sections_ = 16384;
    uint32_t max_draws_ = 0;
    uint32_t max_tr_draws_ = 0;
    bool streaming_pool_ = false;
    uint32_t frame_index_ = 0;
    uint64_t total_quads_ = 0;
    uint32_t active_sections_ = 0;

    QuadPool quad_pool_;
    std::vector<GpuQuad> upload_scratch_;
    std::vector<DeferredFree> deferred_frees_;
    std::vector<SectionRecord> sections_;
    std::vector<SectionCullHot> cull_hot_;
    std::vector<uint32_t> free_section_slots_;
    std::unordered_map<SectionKey, uint32_t, SectionKeyHash> section_map_;

    std::vector<uint64_t> visible_keys_;
    std::vector<uint64_t> translucent_keys_;
    std::vector<uint8_t> bfs_visited_;
    std::vector<BfsNode> bfs_queue_;
};

}  // namespace ss
