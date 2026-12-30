#pragma once

#include "core/types.hpp"
#include "render/frustum.hpp"
#include "render/section_cover.hpp"
#include "render/sky_tiles.hpp"
#include "world/chunk_world.hpp"

#include <cstdint>
#include <functional>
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
    float sky_fill = 1.0f;  // fraction of the screen considered for sky fill (1 = full clear)
};

class WorldRenderer {
public:
    WorldRenderer() = default;
    ~WorldRenderer();

    WorldRenderer(const WorldRenderer&) = delete;
    WorldRenderer& operator=(const WorldRenderer&) = delete;

    bool init(uint32_t win_w, uint32_t win_h, float render_scale, uint32_t max_sections,
              bool streaming_pool = false, uint32_t max_in_flight = 3);
    void destroy();

    void resize(uint32_t win_w, uint32_t win_h);

    // M1 static world upload
    void upload_static_world(const std::vector<PackedQuad>& quads, const std::vector<SectionMeshInfo>& sections);

    // M3 streaming world updates
    void upsert_section(
        const SectionKey& key,
        const std::vector<PackedQuad>& opaque_quads,
        const std::vector<PackedQuad>& translucent_quads,
        const std::vector<PackedQuad>& far_quads,
        uint64_t vis_mask);
    void upsert_empty_air_section(const SectionKey& key);
    void remove_section(const SectionKey& key);
    void clear_sections();

    void wait_next_frame_slot();
    void wait_next_frame_slot(void (*on_wait_slice)(void*), void* ctx);
    uint32_t current_slot() const { return frame_index_ % kInFlight; }
    RenderFrameMetrics begin_world_pass(
        const Vec3& eye, const Mat4& view_proj, bool occlusion_culling = true,
        uint64_t* out_t_start = nullptr, float max_render_dist_blocks = 0.0f,
        const std::function<void()>& draw_first = {});  // runs after the clear, for whatever occludes the world
    bool end_world_pass(RenderFrameMetrics& metrics, uint64_t t_start, bool keep_2d_state = false);
    void mark_frame_complete();
    RenderFrameMetrics render_frame(
        const Vec3& eye, const Mat4& view_proj, bool occlusion_culling = true,
        float max_render_dist_blocks = 0.0f);

    const Frustum& last_frustum() const { return last_frustum_; }
    uint64_t total_quads() const { return total_quads_; }
    uint32_t total_sections() const { return active_sections_; }
    void invalidate_gl_state() { world_gl_bound_ = false; }

    void set_sky_reuse(bool on) { sky_reuse_ = on; }
    /// Sections farther than this use softened colors and fewer quads. 0 disables it.
    void set_simple_terrain_distance(float blocks) { simple_dist_ = blocks; }
    /// Reuse the visibility result while neither the camera nor the world changes.
    void set_view_reuse(bool on) { view_reuse_ = on; }
    void set_color_bits(int bits) { color_bits_ = bits; }
    /// EGL buffer age of the image about to be drawn (0 = contents undefined).
    void set_backbuffer_age(int age) { backbuffer_age_ = age; }
    /// Debug: read frames back and count uncovered pixels that are not exactly sky-colored.
    void set_verify_sky(bool on) { verify_sky_ = on; }
    uint64_t verify_sky_frames() const { return verify_frames_; }
    uint64_t verify_sky_bad_pixels() const { return verify_bad_; }
    /// Everything drawn into the default framebuffer outside this class must be marked here.
    SkyTiles& sky_tiles() { return sky_; }

private:
    struct FaceBuckets {
        uint32_t first[6]{};
        uint32_t count[6]{};
        float plane[6]{};  // +X/+Y/+Z: min world plane; -X/-Y/-Z: max world plane
        float min_x = 0.0f, min_y = 0.0f, min_z = 0.0f;
        float max_x = 0.0f, max_y = 0.0f, max_z = 0.0f;
    };

    struct SectionRecord {
        // Read for every visible section each frame
        int32_t origin_x = 0;
        int32_t origin_y = 0;
        int32_t origin_z = 0;
        uint32_t opaque_quad_count = 0;
        FaceBuckets op_buckets{};
        SectionCover cover{};
        std::vector<GpuQuad> op_quads;
        std::vector<GpuQuad> far_quads;
        FaceBuckets far_buckets{};
        // Rest
        uint32_t translucent_quad_count = 0;
        FaceBuckets tr_buckets{};
        std::vector<GpuQuad> tr_quads;
        SectionKey key{};
        bool active = false;
    };

    // Everything the visibility search reads about a section besides its bounds
    struct alignas(32) SectionLinks {
        int32_t neighbors[6]{-1, -1, -1, -1, -1, -1};
        uint64_t vis_mask = 0xFFFFFFFFFULL;
    };

    struct SectionCullHot {
        float bx = 0.0f, by = 0.0f, bz = 0.0f;  // tight AABB center
        float ex = 0.0f, ey = 0.0f, ez = 0.0f;  // tight AABB half-extents
        float cx = 0.0f, cy = 0.0f, cz = 0.0f;  // section center (ox+8, oy+8, oz+8)
        uint32_t flags = 0u;  // bit 0 = has_opaque, bit 1 = has_translucent
    };

    struct SortEntry {
        uint32_t sec_idx;
        uint8_t bucket;
        uint8_t straddle;  // 0 = fully inside frustum, 1 = straddles a frustum plane
    };

    struct SortedSection {
        uint32_t sec_idx;
        uint8_t straddle;
        uint8_t vis_bmask;
        uint8_t far;
    };

    struct BfsNode {
        uint32_t sec_idx;
        uint8_t enter_face;
        uint8_t forbid_mask;
    };

    bool create_shaders();
    bool create_sky_pass();
    void draw_sky_tiles(const TileMask& mask, uint32_t slot);
    void verify_sky_pixels();
    bool create_render_scale_fbo();
    void destroy_render_scale_fbo();
    uint32_t get_or_alloc_section_slot(const SectionKey& key);
    void prefetch_section(size_t sorted_i) const {
        if (sorted_i >= visible_sorted_.size()) return;
        const char* p = reinterpret_cast<const char*>(&sections_[visible_sorted_[sorted_i].sec_idx]);
        __builtin_prefetch(p);
        __builtin_prefetch(p + 64);
        __builtin_prefetch(p + 128);
    }
    void link_neighbors(uint32_t slot);
    void unlink_neighbors(uint32_t slot);

    static constexpr uint32_t kInFlight = 3;
    static constexpr uint32_t kOpVboSlots = 4;
    static constexpr uint32_t kMaxQuadsPerSection = 16384;
    static constexpr uint32_t kMaxFrameQuads = 131072;
    static constexpr uint32_t kMaxTransQuads = 16384;
    static constexpr uint32_t kTransBaseQuad = kOpVboSlots * kMaxFrameQuads;

    uint32_t program_ = 0;
    int32_t u_view_proj_loc_ = -1;
    uint32_t translucent_program_ = 0;
    int32_t tr_u_vp_loc_ = -1;
    uint32_t blit_program_ = 0;
    uint32_t vao_ = 0;
    uint32_t blit_vao_ = 0;
    uint32_t frame_vbo_ = 0;

    SkyTiles sky_;
    bool sky_reuse_ = true;
    int backbuffer_age_ = 0;
    uint32_t sky_program_ = 0;
    int32_t u_sky_tile_loc_ = -1;
    uint32_t sky_vao_ = 0;
    uint32_t sky_vbo_ = 0;
    TileRect* sky_ptr_ = nullptr;
    bool sky_tracked_ = false;
    bool verify_sky_ = false;
    uint64_t verify_frames_ = 0;
    uint64_t verify_bad_ = 0;
    GpuQuad* frame_ptr_ = nullptr;
    GLsync fences_[kInFlight]{};
    uint32_t fence_frame_[kInFlight]{UINT32_MAX, UINT32_MAX, UINT32_MAX};
    uint32_t op_slot_last_frame_[kOpVboSlots]{UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};

    uint64_t world_mesh_gen_ = 1;
    uint64_t op_cache_mesh_gen_ = 0;
    uint64_t op_cache_key_ = 0;
    uint32_t op_cache_vis_count_ = 0;
    uint32_t op_cache_count_ = 0;
    uint32_t op_cache_slot_ = 0;
    bool world_gl_bound_ = false;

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
    bool streaming_pool_ = false;
    uint32_t frame_index_ = 0;
    uint32_t wait_depth_ = kInFlight;
    uint64_t total_quads_ = 0;
    uint32_t active_sections_ = 0;

    std::vector<SectionRecord> sections_;
    std::vector<SectionCullHot> cull_hot_;
    std::vector<SectionLinks> links_;
    std::vector<uint32_t> free_section_slots_;
    std::unordered_map<SectionKey, uint32_t, SectionKeyHash> section_map_;

    float simple_dist_ = 64.0f;
    std::vector<uint8_t> section_far_;  // current level per section, with hysteresis
    int color_bits_ = 8;

    // Inputs and results of the last visibility pass
    bool view_reuse_ = true;
    bool view_valid_ = false;
    bool view_tracked_ = false;
    bool view_occlusion_ = false;
    float view_dist_ = 0.0f;
    Mat4 view_vp_{};
    Vec3 view_eye_{};
    uint64_t view_gen_ = 0;
    TileMask view_tiles_{};
    uint32_t view_quads_ = 0;
    uint64_t view_key_ = 0;

    Frustum last_frustum_{};
    std::vector<SortEntry> visible_unsorted_;
    std::vector<SortedSection> visible_sorted_;
    std::vector<uint64_t> translucent_keys_;
    std::vector<uint8_t> bfs_visited_;
    std::vector<BfsNode> bfs_queue_;
    std::vector<uint32_t> mark_frame_;  // frame each section last marked its sky tiles
};

}  // namespace ss
