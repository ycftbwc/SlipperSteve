#include "render/world_renderer.hpp"

#include "core/clock.hpp"
#include "render/frustum.hpp"
#include "render/gl_loader.hpp"
#include "render/shader_cache.hpp"

#include <algorithm>
#include <bit>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ss {

namespace {

const char* kOpaqueVSSrc = R"GLSL(#version 460 core
layout(location = 0) in uvec3 aQuad0;
layout(location = 1) in vec4 aColor0;
layout(location = 2) in uvec3 aQuad1;
layout(location = 3) in vec4 aColor1;
uniform mat4 uViewProj;
layout(location = 0) flat out vec3 vColor;

void main() {
    uint vid = uint(gl_VertexID);
    bool q1 = (vid & 4u) != 0u;
    uvec3 q = q1 ? aQuad1 : aQuad0;
    uint m = q.z;
    int wx = int(q.x);
    int wy = int(m & 1023u) - 256;
    int wz = int(q.y);
    int w = int((m >> 10u) & 31u);
    int h = int((m >> 15u) & 31u);

    int cu = ((vid & 1u) != 0u) ? w : 0;
    int cv = ((vid & 2u) != 0u) ? h : 0;

    wx += ((m & 0x00100000u) != 0u ? cu : 0) + ((m & 0x00800000u) != 0u ? cv : 0);
    wy += ((m & 0x00200000u) != 0u ? cu : 0) + ((m & 0x01000000u) != 0u ? cv : 0);
    wz += ((m & 0x00400000u) != 0u ? cu : 0) + ((m & 0x02000000u) != 0u ? cv : 0);

    gl_Position = uViewProj * vec4(float(wx), float(wy), float(wz), 1.0);
    vColor = (q1 ? aColor1 : aColor0).rgb;
}
)GLSL";

const char* kOpaqueFSSrc = R"GLSL(#version 460 core
layout(location = 0) flat in vec3 vColor;
layout(location = 0) out vec4 outColor;

void main() {
    outColor = vec4(vColor, 1.0);
}
)GLSL";

const char* kTranslucentVSSrc = R"GLSL(#version 460 core
layout(location = 0) in uvec3 aQuad0;
layout(location = 1) in vec4 aColor0;
layout(location = 2) in uvec3 aQuad1;
layout(location = 3) in vec4 aColor1;
uniform mat4 uViewProj;
layout(location = 0) flat out vec4 vColor;

void main() {
    uint vid = uint(gl_VertexID);
    bool q1 = (vid & 4u) != 0u;
    uvec3 q = q1 ? aQuad1 : aQuad0;
    uint m = q.z;
    int wx = int(q.x);
    int wy = int(m & 1023u) - 256;
    int wz = int(q.y);
    int w = int((m >> 10u) & 31u);
    int h = int((m >> 15u) & 31u);

    int cu = ((vid & 1u) != 0u) ? w : 0;
    int cv = ((vid & 2u) != 0u) ? h : 0;

    wx += ((m & 0x00100000u) != 0u ? cu : 0) + ((m & 0x00800000u) != 0u ? cv : 0);
    wy += ((m & 0x00200000u) != 0u ? cu : 0) + ((m & 0x01000000u) != 0u ? cv : 0);
    wz += ((m & 0x00400000u) != 0u ? cu : 0) + ((m & 0x02000000u) != 0u ? cv : 0);

    gl_Position = uViewProj * vec4(float(wx), float(wy), float(wz), 1.0);
    vColor = q1 ? aColor1 : aColor0;
}
)GLSL";

const char* kTranslucentFSSrc = R"GLSL(#version 460 core
layout(location = 0) flat in vec4 vColor;
layout(location = 0) out vec4 outColor;

void main() {
    outColor = vColor;
}
)GLSL";

const char* kBlitVertexShaderSrc = R"GLSL(#version 460 core
layout(location = 0) out vec2 vUV;
void main() {
    vec2 p = vec2((gl_VertexID == 1) ? 3.0 : -1.0,
                  (gl_VertexID == 2) ? 3.0 : -1.0);
    vUV = p * 0.5 + 0.5;
    gl_Position = vec4(p, 0.0, 1.0);
}
)GLSL";

const char* kBlitFragmentShaderSrc = R"GLSL(#version 460 core
layout(binding = 0) uniform sampler2D uSceneTex;
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;
void main() {
    outColor = vec4(textureLod(uSceneTex, vUV, 0.0).rgb, 1.0);
}
)GLSL";

constexpr int kDirDx[6] = {1, -1, 0, 0, 0, 0};
constexpr int kDirDy[6] = {0, 0, 1, -1, 0, 0};
constexpr int kDirDz[6] = {0, 0, 0, 0, 1, -1};

constexpr float kFaceShade[6] = {0.68f, 0.68f, 1.00f, 0.50f, 0.82f, 0.82f};
constexpr int32_t kFaceOffXi[6] = {1, 0, 0, 0, 0, 0};
constexpr int32_t kFaceOffYi[6] = {0, 0, 1, 0, 0, 0};
constexpr int32_t kFaceOffZi[6] = {0, 0, 0, 0, 1, 0};
constexpr uint32_t kFaceMetaAxis[6] = {
    (2u << 20u) | (4u << 23u),  // +X: u=+Y, v=+Z
    (4u << 20u) | (2u << 23u),  // -X: u=+Z, v=+Y
    (4u << 20u) | (1u << 23u),  // +Y: u=+Z, v=+X
    (1u << 20u) | (4u << 23u),  // -Y: u=+X, v=+Z
    (1u << 20u) | (2u << 23u),  // +Z: u=+X, v=+Y
    (2u << 20u) | (1u << 23u)   // -Z: u=+Y, v=+X
};
// Bucket order: 0=+X, 1=+Y, 2=+Z, 3=-X, 4=-Y, 5=-Z (contiguous octant coalescing)
constexpr uint32_t kFaceToBucket[6] = {0u, 3u, 1u, 4u, 2u, 5u};

inline uint32_t bake_face_shade(uint32_t rgba, uint32_t face) {
    if (face == FACE_POS_Y) return rgba;
    const float s = kFaceShade[face];
    const uint32_t r = static_cast<uint32_t>(static_cast<float>(rgba & 0xFFu) * s + 0.5f);
    const uint32_t g = static_cast<uint32_t>(static_cast<float>((rgba >> 8u) & 0xFFu) * s + 0.5f);
    const uint32_t b = static_cast<uint32_t>(static_cast<float>((rgba >> 16u) & 0xFFu) * s + 0.5f);
    return (rgba & 0xFF000000u) | (r & 0xFFu) | ((g & 0xFFu) << 8u) | ((b & 0xFFu) << 16u);
}

template <typename FaceBucketsT>
inline void build_face_buckets(
    const PackedQuad* src,
    uint32_t count,
    uint32_t base_offset,
    int32_t ox,
    int32_t oy,
    int32_t oz,
    GpuQuad* dst,
    FaceBucketsT& out) {
    out = FaceBucketsT{};
    if (count == 0u) return;

    uint32_t counts[6]{};
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t f = std::min(quad_face(src[i]), 5u);
        ++counts[kFaceToBucket[f]];
    }

    uint32_t write_idx[6]{};
    uint32_t prefix = 0u;
    for (uint32_t bk = 0; bk < 6u; ++bk) {
        out.first[bk] = base_offset + prefix;
        out.count[bk] = counts[bk];
        write_idx[bk] = prefix;
        prefix += counts[bk];
    }

    out.plane[0] = INT32_MAX;
    out.plane[1] = INT32_MIN;
    out.plane[2] = INT32_MAX;
    out.plane[3] = INT32_MIN;
    out.plane[4] = INT32_MAX;
    out.plane[5] = INT32_MIN;

    int32_t lx_min = 16, ly_min = 16, lz_min = 16;
    int32_t lx_max = 0, ly_max = 0, lz_max = 0;

    for (uint32_t i = 0; i < count; ++i) {
        const PackedQuad q = src[i];
        const uint32_t f = std::min(quad_face(q), 5u);
        const uint32_t bk = kFaceToBucket[f];

        const uint32_t ux = quad_x(q);
        const uint32_t uy = quad_y(q);
        const uint32_t uz = quad_z(q);
        const uint32_t uw = quad_w(q);
        const uint32_t uh = quad_h(q);
        const int32_t x = static_cast<int32_t>(ux);
        const int32_t y = static_cast<int32_t>(uy);
        const int32_t z = static_cast<int32_t>(uz);
        const int32_t w = static_cast<int32_t>(uw);
        const int32_t h = static_cast<int32_t>(uh);
        const int32_t wx = ox + x + kFaceOffXi[f];
        const int32_t wy = oy + y + kFaceOffYi[f];
        const int32_t wz = oz + z + kFaceOffZi[f];
        const uint32_t wy_enc = static_cast<uint32_t>(std::clamp(wy + 256, 0, 1023));
        const uint32_t meta = wy_enc | (uw << 10u) | (uh << 15u) | kFaceMetaAxis[f];
        dst[write_idx[bk]++] = {wx, wz, meta, bake_face_shade(q.word1, f)};

        int32_t x0 = x, x1 = x, y0 = y, y1 = y, z0 = z, z1 = z;
        switch (f) {
            case FACE_POS_X:
                out.plane[0] = std::min(out.plane[0], ox + x + 1);
                x0 = x + 1; x1 = x + 1; y0 = y; y1 = y + w; z0 = z; z1 = z + h;
                break;
            case FACE_NEG_X:
                out.plane[1] = std::max(out.plane[1], ox + x);
                x0 = x; x1 = x; y0 = y; y1 = y + h; z0 = z; z1 = z + w;
                break;
            case FACE_POS_Y:
                out.plane[2] = std::min(out.plane[2], oy + y + 1);
                x0 = x; x1 = x + h; y0 = y + 1; y1 = y + 1; z0 = z; z1 = z + w;
                break;
            case FACE_NEG_Y:
                out.plane[3] = std::max(out.plane[3], oy + y);
                x0 = x; x1 = x + w; y0 = y; y1 = y; z0 = z; z1 = z + h;
                break;
            case FACE_POS_Z:
                out.plane[4] = std::min(out.plane[4], oz + z + 1);
                x0 = x; x1 = x + w; y0 = y; y1 = y + h; z0 = z + 1; z1 = z + 1;
                break;
            case FACE_NEG_Z:
                out.plane[5] = std::max(out.plane[5], oz + z);
                x0 = x; x1 = x + h; y0 = y; y1 = y + w; z0 = z; z1 = z;
                break;
            default:
                break;
        }
        lx_min = std::min(lx_min, x0); lx_max = std::max(lx_max, x1);
        ly_min = std::min(ly_min, y0); ly_max = std::max(ly_max, y1);
        lz_min = std::min(lz_min, z0); lz_max = std::max(lz_max, z1);
    }

    out.min_x = static_cast<float>(ox + lx_min);
    out.min_y = static_cast<float>(oy + ly_min);
    out.min_z = static_cast<float>(oz + lz_min);
    out.max_x = static_cast<float>(ox + lx_max);
    out.max_y = static_cast<float>(oy + ly_max);
    out.max_z = static_cast<float>(oz + lz_max);
}

}  // namespace

WorldRenderer::~WorldRenderer() {
    destroy();
}

bool WorldRenderer::create_shaders() {
    program_ = gl::build_or_load_cached_program("world_op", kOpaqueVSSrc, kOpaqueFSSrc);
    if (!program_) return false;
    u_view_proj_loc_ = gl::glGetUniformLocation(program_, "uViewProj");

    translucent_program_ = gl::build_or_load_cached_program("world_tr", kTranslucentVSSrc, kTranslucentFSSrc);
    if (!translucent_program_) {
        gl::glDeleteProgram(program_);
        program_ = 0;
        return false;
    }
    tr_u_vp_loc_ = gl::glGetUniformLocation(translucent_program_, "uViewProj");

    blit_program_ = gl::build_or_load_cached_program("blit", kBlitVertexShaderSrc, kBlitFragmentShaderSrc);
    if (!blit_program_) {
        gl::glDeleteProgram(translucent_program_);
        gl::glDeleteProgram(program_);
        translucent_program_ = 0;
        program_ = 0;
        return false;
    }
    return true;
}

bool WorldRenderer::create_render_scale_fbo() {
    destroy_render_scale_fbo();
    if (render_scale_ >= 0.999f) return true;

    fbo_w_ = std::max(1u, static_cast<uint32_t>(static_cast<float>(win_w_) * render_scale_ + 0.5f));
    fbo_h_ = std::max(1u, static_cast<uint32_t>(static_cast<float>(win_h_) * render_scale_ + 0.5f));

    gl::glCreateFramebuffers(1, &fbo_);
    gl::glCreateTextures(GL_TEXTURE_2D, 1, &color_tex_);
    gl::glTextureStorage2D(color_tex_, 1, GL_RGBA8, static_cast<GLsizei>(fbo_w_), static_cast<GLsizei>(fbo_h_));
    gl::glTextureParameteri(color_tex_, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl::glTextureParameteri(color_tex_, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl::glTextureParameteri(color_tex_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl::glTextureParameteri(color_tex_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    gl::glCreateRenderbuffers(1, &depth_rb_);
    gl::glNamedRenderbufferStorage(depth_rb_, GL_DEPTH_COMPONENT24, static_cast<GLsizei>(fbo_w_), static_cast<GLsizei>(fbo_h_));
    gl::glNamedFramebufferTexture(fbo_, GL_COLOR_ATTACHMENT0, color_tex_, 0);
    gl::glNamedFramebufferRenderbuffer(fbo_, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth_rb_);

    GLenum status = gl::glCheckNamedFramebufferStatus(fbo_, GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        std::fprintf(stderr, "Render-scale FBO incomplete: 0x%x\n", status);
        destroy_render_scale_fbo();
        return false;
    }
    return true;
}

void WorldRenderer::destroy_render_scale_fbo() {
    if (fbo_) { gl::glDeleteFramebuffers(1, &fbo_); fbo_ = 0; }
    if (color_tex_) { gl::glDeleteTextures(1, &color_tex_); color_tex_ = 0; }
    if (depth_rb_) { gl::glDeleteRenderbuffers(1, &depth_rb_); depth_rb_ = 0; }
    fbo_w_ = 0;
    fbo_h_ = 0;
}

bool WorldRenderer::init(uint32_t win_w, uint32_t win_h, float render_scale, uint32_t max_sections, bool streaming_pool) {
    win_w_ = win_w;
    win_h_ = win_h;
    render_scale_ = render_scale;
    max_sections_ = std::max(64u, max_sections);
    streaming_pool_ = streaming_pool;

    if (!create_shaders()) return false;

    gl::glCreateVertexArrays(1, &vao_);
    gl::glEnableVertexArrayAttrib(vao_, 0);
    gl::glVertexArrayAttribIFormat(vao_, 0, 3, GL_UNSIGNED_INT, 0);
    gl::glVertexArrayAttribBinding(vao_, 0, 0);
    gl::glEnableVertexArrayAttrib(vao_, 1);
    gl::glVertexArrayAttribFormat(vao_, 1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 12);
    gl::glVertexArrayAttribBinding(vao_, 1, 0);
    gl::glEnableVertexArrayAttrib(vao_, 2);
    gl::glVertexArrayAttribIFormat(vao_, 2, 3, GL_UNSIGNED_INT, 16);
    gl::glVertexArrayAttribBinding(vao_, 2, 0);
    gl::glEnableVertexArrayAttrib(vao_, 3);
    gl::glVertexArrayAttribFormat(vao_, 3, 4, GL_UNSIGNED_BYTE, GL_TRUE, 28);
    gl::glVertexArrayAttribBinding(vao_, 3, 0);
    gl::glVertexArrayBindingDivisor(vao_, 0, 1);

    static constexpr uint8_t kPairIdx[12] = {0, 1, 2, 2, 1, 3, 4, 5, 6, 6, 5, 7};
    gl::glCreateBuffers(1, &pair_ebo_);
    gl::glNamedBufferStorage(pair_ebo_, sizeof(kPairIdx), kPairIdx, 0);
    gl::glVertexArrayElementBuffer(vao_, pair_ebo_);
    gl::glCreateVertexArrays(1, &blit_vao_);

    const GLbitfield map_flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    const GLsizeiptr frame_bytes = static_cast<GLsizeiptr>(kInFlight) * kMaxFrameQuads * sizeof(GpuQuad);
    gl::glCreateBuffers(1, &frame_vbo_);
    gl::glNamedBufferStorage(frame_vbo_, frame_bytes, nullptr, map_flags);
    frame_ptr_ = static_cast<GpuQuad*>(gl::glMapNamedBufferRange(frame_vbo_, 0, frame_bytes, map_flags));
    if (!frame_ptr_) {
        std::fprintf(stderr, "glMapNamedBufferRange (frame_vbo) failed\n");
        return false;
    }
    gl::glVertexArrayVertexBuffer(vao_, 0, frame_vbo_, 0, static_cast<GLsizei>(2u * sizeof(GpuQuad)));

    gl::glGenQueries(1, &gpu_query_);
    if (!create_render_scale_fbo()) return false;

    gl::glViewport(0, 0, static_cast<GLsizei>(win_w_), static_cast<GLsizei>(win_h_));
    gl::glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    gl::glDisable(GL_DITHER);
    gl::glDisable(GL_MULTISAMPLE);
    gl::glEnable(GL_DEPTH_TEST);
    gl::glDepthFunc(GL_GREATER);
    gl::glClearDepth(0.0);
    gl::glEnable(GL_CULL_FACE);
    gl::glCullFace(GL_BACK);
    gl::glFrontFace(GL_CCW);
    gl::glClearColor(0.52f, 0.72f, 0.96f, 1.0f);

    visible_keys_.reserve(max_sections_);
    translucent_keys_.reserve(max_sections_);
    sections_.reserve(streaming_pool_ ? 4096u : max_sections_);
    cull_hot_.reserve(streaming_pool_ ? 4096u : max_sections_);
    return true;
}

void WorldRenderer::resize(uint32_t win_w, uint32_t win_h) {
    if (win_w == win_w_ && win_h == win_h_) return;
    win_w_ = win_w;
    win_h_ = win_h;
    create_render_scale_fbo();
    if (fbo_ == 0) {
        gl::glViewport(0, 0, static_cast<GLsizei>(win_w_), static_cast<GLsizei>(win_h_));
    }
}

void WorldRenderer::upload_static_world(const std::vector<PackedQuad>& quads, const std::vector<SectionMeshInfo>& sections) {
    sections_.clear();
    section_map_.clear();
    free_section_slots_.clear();
    active_sections_ = 0;
    total_quads_ = quads.size();

    sections_.resize(sections.size());
    cull_hot_.assign(sections.size(), {});
    for (size_t i = 0; i < sections.size(); ++i) {
        SectionRecord& r = sections_[i];
        r.origin_x = sections[i].origin_x;
        r.origin_y = sections[i].origin_y;
        r.origin_z = sections[i].origin_z;
        r.key = {r.origin_x >> 4, r.origin_y >> 4, r.origin_z >> 4};
        r.opaque_quad_count = sections[i].quad_count;
        if (sections[i].quad_count > 0u) {
            r.op_quads.resize(sections[i].quad_count);
            build_face_buckets(
                quads.data() + sections[i].first_quad,
                sections[i].quad_count,
                0u,
                r.origin_x, r.origin_y, r.origin_z,
                r.op_quads.data(),
                r.op_buckets);
            cull_hot_[i] = {
                r.op_buckets.min_x, r.op_buckets.min_y, r.op_buckets.min_z,
                r.op_buckets.max_x, r.op_buckets.max_y, r.op_buckets.max_z,
                static_cast<float>(r.origin_x) + 8.0f,
                static_cast<float>(r.origin_y) + 8.0f,
                static_cast<float>(r.origin_z) + 8.0f,
                1u
            };
            r.active = true;
            ++active_sections_;
        } else {
            r.op_quads.clear();
            r.op_buckets = {};
            r.active = false;
        }
    }
}

void WorldRenderer::link_neighbors(uint32_t slot) {
    SectionRecord& r = sections_[slot];
    for (int d = 0; d < 6; ++d) {
        const SectionKey nk{r.key.cx + kDirDx[d], r.key.sy + kDirDy[d], r.key.cz + kDirDz[d]};
        auto it = section_map_.find(nk);
        if (it != section_map_.end()) {
            const uint32_t nb = it->second;
            r.neighbors[d] = static_cast<int32_t>(nb);
            sections_[nb].neighbors[d ^ 1] = static_cast<int32_t>(slot);
        } else {
            r.neighbors[d] = -1;
        }
    }
}

void WorldRenderer::unlink_neighbors(uint32_t slot) {
    SectionRecord& r = sections_[slot];
    for (int d = 0; d < 6; ++d) {
        if (r.neighbors[d] >= 0) {
            sections_[static_cast<size_t>(r.neighbors[d])].neighbors[d ^ 1] = -1;
            r.neighbors[d] = -1;
        }
    }
}

uint32_t WorldRenderer::get_or_alloc_section_slot(const SectionKey& key) {
    auto it = section_map_.find(key);
    if (it != section_map_.end()) return it->second;

    uint32_t slot = 0;
    if (!free_section_slots_.empty()) {
        slot = free_section_slots_.back();
        free_section_slots_.pop_back();
    } else {
        slot = static_cast<uint32_t>(sections_.size());
        sections_.emplace_back();
        cull_hot_.emplace_back();
    }

    SectionRecord& r = sections_[slot];
    r = SectionRecord{};
    r.key = key;
    r.origin_x = key.cx * 16;
    r.origin_y = key.sy * 16;
    r.origin_z = key.cz * 16;
    r.active = true;
    cull_hot_[slot] = {
        0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
        static_cast<float>(r.origin_x) + 8.0f,
        static_cast<float>(r.origin_y) + 8.0f,
        static_cast<float>(r.origin_z) + 8.0f,
        0u
    };
    ++active_sections_;
    section_map_.emplace(key, slot);
    link_neighbors(slot);
    return slot;
}

void WorldRenderer::upsert_section(
    const SectionKey& key,
    const std::vector<PackedQuad>& opaque_quads,
    const std::vector<PackedQuad>& translucent_quads,
    uint64_t vis_mask) {
    if (!streaming_pool_) return;

    const uint32_t slot = get_or_alloc_section_slot(key);
    SectionRecord& r = sections_[slot];
    r.vis_mask = vis_mask;

    total_quads_ -= (r.opaque_quad_count + r.translucent_quad_count);

    const uint32_t op_cnt = std::min<uint32_t>(static_cast<uint32_t>(opaque_quads.size()), kMaxQuadsPerSection);
    if (op_cnt > 0u) {
        r.op_quads.resize(op_cnt);
        build_face_buckets(
            opaque_quads.data(), op_cnt, 0u,
            r.origin_x, r.origin_y, r.origin_z,
            r.op_quads.data(), r.op_buckets);
        r.opaque_quad_count = op_cnt;
    } else {
        r.op_quads.clear();
        r.opaque_quad_count = 0u;
        r.op_buckets = {};
    }

    const uint32_t tr_cnt = std::min<uint32_t>(static_cast<uint32_t>(translucent_quads.size()), kMaxQuadsPerSection);
    if (tr_cnt > 0u) {
        r.tr_quads.resize(tr_cnt);
        build_face_buckets(
            translucent_quads.data(), tr_cnt, 0u,
            r.origin_x, r.origin_y, r.origin_z,
            r.tr_quads.data(), r.tr_buckets);
        r.translucent_quad_count = tr_cnt;
    } else {
        r.tr_quads.clear();
        r.translucent_quad_count = 0u;
        r.tr_buckets = {};
    }

    total_quads_ += (r.opaque_quad_count + r.translucent_quad_count);

    SectionCullHot& ch = cull_hot_[slot];
    const uint32_t fl = (r.opaque_quad_count > 0u ? 1u : 0u) | (r.translucent_quad_count > 0u ? 2u : 0u);
    ch.flags = fl;
    if (fl == 1u) {
        ch.min_x = r.op_buckets.min_x; ch.min_y = r.op_buckets.min_y; ch.min_z = r.op_buckets.min_z;
        ch.max_x = r.op_buckets.max_x; ch.max_y = r.op_buckets.max_y; ch.max_z = r.op_buckets.max_z;
    } else if (fl == 2u) {
        ch.min_x = r.tr_buckets.min_x; ch.min_y = r.tr_buckets.min_y; ch.min_z = r.tr_buckets.min_z;
        ch.max_x = r.tr_buckets.max_x; ch.max_y = r.tr_buckets.max_y; ch.max_z = r.tr_buckets.max_z;
    } else if (fl == 3u) {
        ch.min_x = std::min(r.op_buckets.min_x, r.tr_buckets.min_x);
        ch.min_y = std::min(r.op_buckets.min_y, r.tr_buckets.min_y);
        ch.min_z = std::min(r.op_buckets.min_z, r.tr_buckets.min_z);
        ch.max_x = std::max(r.op_buckets.max_x, r.tr_buckets.max_x);
        ch.max_y = std::max(r.op_buckets.max_y, r.tr_buckets.max_y);
        ch.max_z = std::max(r.op_buckets.max_z, r.tr_buckets.max_z);
    }
}

void WorldRenderer::upsert_empty_air_section(const SectionKey& key) {
    if (!streaming_pool_) return;
    if (section_map_.find(key) != section_map_.end()) return;
    const uint32_t slot = get_or_alloc_section_slot(key);
    sections_[slot].vis_mask = 0xFFFFFFFFFULL;
}

void WorldRenderer::remove_section(const SectionKey& key) {
    auto it = section_map_.find(key);
    if (it == section_map_.end()) return;
    const uint32_t slot = it->second;
    SectionRecord& r = sections_[slot];
    total_quads_ -= (r.opaque_quad_count + r.translucent_quad_count);
    r.op_quads.clear();
    r.tr_quads.clear();
    r.opaque_quad_count = 0;
    r.op_buckets = {};
    r.translucent_quad_count = 0;
    r.tr_buckets = {};
    cull_hot_[slot].flags = 0u;
    unlink_neighbors(slot);
    if (r.active) {
        r.active = false;
        --active_sections_;
    }
    section_map_.erase(it);
    free_section_slots_.push_back(slot);
}

void WorldRenderer::clear_sections() {
    for (uint32_t i = 0; i < kInFlight; ++i) {
        if (fences_[i]) {
            gl::glClientWaitSync(fences_[i], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ULL);
            gl::glDeleteSync(fences_[i]);
            fences_[i] = nullptr;
        }
    }
    sections_.clear();
    cull_hot_.clear();
    free_section_slots_.clear();
    section_map_.clear();
    active_sections_ = 0;
    total_quads_ = 0;
}

void WorldRenderer::wait_next_frame_slot() {
    const uint32_t slot = frame_index_ % kInFlight;
    if (fences_[slot]) {
        gl::glClientWaitSync(fences_[slot], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ULL);
        gl::glDeleteSync(fences_[slot]);
        fences_[slot] = nullptr;
    }
}

RenderFrameMetrics WorldRenderer::begin_world_pass(const Vec3& eye, const Mat4& view_proj, bool occlusion_culling, uint64_t* out_t_start) {
    const uint64_t t_start = now_ns();
    if (out_t_start) *out_t_start = t_start;
    RenderFrameMetrics out{};

    wait_next_frame_slot();
    const uint32_t slot = frame_index_ % kInFlight;

    if (query_pending_ && (frame_index_ - query_issued_frame_) >= 4u) {
        GLint avail = 0;
        gl::glGetQueryObjectiv(gpu_query_, GL_QUERY_RESULT_AVAILABLE, &avail);
        if (avail) {
            GLuint64 ns = 0;
            gl::glGetQueryObjectui64v(gpu_query_, GL_QUERY_RESULT, &ns);
            out.gpu_elapsed_ns = ns;
            query_pending_ = false;
        }
    }

    if (!query_pending_ && (frame_index_ & 63u) == 0u) {
        gl::glBeginQuery(GL_TIME_ELAPSED, gpu_query_);
        query_pending_ = true;
        query_active_ = true;
        query_issued_frame_ = frame_index_;
    }

    if (fbo_ != 0) {
        gl::glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        gl::glViewport(0, 0, static_cast<GLsizei>(fbo_w_), static_cast<GLsizei>(fbo_h_));
    }
    gl::glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    visible_keys_.clear();
    translucent_keys_.clear();

    if (!sections_.empty() && frame_ptr_) {
        const Frustum frustum = Frustum::from_view_proj(view_proj);
        bool used_bfs = false;

        if (streaming_pool_ && occlusion_culling) {
            const SectionKey cam_key{
                static_cast<int32_t>(std::floor(eye.x)) >> 4,
                static_cast<int32_t>(std::floor(eye.y)) >> 4,
                static_cast<int32_t>(std::floor(eye.z)) >> 4};
            auto it = section_map_.find(cam_key);
            if (it != section_map_.end()) {
                used_bfs = true;
                if (bfs_visited_.size() < sections_.size()) {
                    bfs_visited_.resize(sections_.size(), 0u);
                }
                std::memset(bfs_visited_.data(), 0, sections_.size());
                bfs_queue_.clear();

                const uint32_t start_idx = it->second;
                bfs_visited_[start_idx] = 1u;
                bfs_queue_.push_back({start_idx, 0xFFu, 0u});

                size_t qh = 0;
                while (qh < bfs_queue_.size()) {
                    const BfsNode cur = bfs_queue_[qh++];
                    const SectionRecord& s = sections_[cur.sec_idx];

                    const bool vis_op = (s.opaque_quad_count > 0u) &&
                                        frustum.aabb_visible(s.op_buckets.min_x, s.op_buckets.min_y, s.op_buckets.min_z,
                                                             s.op_buckets.max_x, s.op_buckets.max_y, s.op_buckets.max_z);
                    const bool vis_tr = (s.translucent_quad_count > 0u) &&
                                        frustum.aabb_visible(s.tr_buckets.min_x, s.tr_buckets.min_y, s.tr_buckets.min_z,
                                                             s.tr_buckets.max_x, s.tr_buckets.max_y, s.tr_buckets.max_z);
                    if (vis_op || vis_tr) {
                        const float dx = (static_cast<float>(s.origin_x) + 8.0f) - eye.x;
                        const float dy = (static_cast<float>(s.origin_y) + 8.0f) - eye.y;
                        const float dz = (static_cast<float>(s.origin_z) + 8.0f) - eye.z;
                        const uint32_t d_bits = std::bit_cast<uint32_t>(dx * dx + dy * dy + dz * dz);
                        if (vis_op) {
                            visible_keys_.push_back((static_cast<uint64_t>(d_bits) << 32) | cur.sec_idx);
                        }
                        if (vis_tr) {
                            translucent_keys_.push_back((static_cast<uint64_t>(d_bits) << 32) | cur.sec_idx);
                        }
                    }

                    for (uint8_t d = 0; d < 6u; ++d) {
                        if ((cur.forbid_mask & (1u << d)) != 0u) continue;
                        if (cur.enter_face != 0xFFu &&
                            ((s.vis_mask >> (cur.enter_face * 6u + d)) & 1ULL) == 0ULL) {
                            continue;
                        }
                        const int32_t nb_i = s.neighbors[d];
                        if (nb_i < 0) continue;
                        const uint32_t nb = static_cast<uint32_t>(nb_i);
                        if (bfs_visited_[nb]) continue;
                        const SectionRecord& ns = sections_[nb];
                        if (!ns.active) continue;
                        const float mx = static_cast<float>(ns.origin_x);
                        const float my = static_cast<float>(ns.origin_y);
                        const float mz = static_cast<float>(ns.origin_z);
                        if (!frustum.section16_visible(mx, my, mz)) {
                            continue;
                        }
                        bfs_visited_[nb] = 1u;
                        const uint8_t opp = d ^ 1u;
                        bfs_queue_.push_back({nb, opp, static_cast<uint8_t>(cur.forbid_mask | (1u << opp))});
                    }
                }
            }
        }

        if (!used_bfs) {
            const size_t n = cull_hot_.size();
            for (size_t i = 0; i < n; ++i) {
                const SectionCullHot& c = cull_hot_[i];
                if (c.flags == 0u) continue;
                if (!frustum.aabb_visible(c.min_x, c.min_y, c.min_z, c.max_x, c.max_y, c.max_z)) {
                    continue;
                }
                const float dx = c.cx - eye.x;
                const float dy = c.cy - eye.y;
                const float dz = c.cz - eye.z;
                const uint32_t d_bits = std::bit_cast<uint32_t>(dx * dx + dy * dy + dz * dz);
                if (c.flags == 1u) {
                    visible_keys_.push_back((static_cast<uint64_t>(d_bits) << 32) | static_cast<uint64_t>(i));
                } else {
                    const SectionRecord& s = sections_[i];
                    if (s.opaque_quad_count > 0u &&
                        frustum.aabb_visible(s.op_buckets.min_x, s.op_buckets.min_y, s.op_buckets.min_z,
                                             s.op_buckets.max_x, s.op_buckets.max_y, s.op_buckets.max_z)) {
                        visible_keys_.push_back((static_cast<uint64_t>(d_bits) << 32) | static_cast<uint64_t>(i));
                    }
                    if (s.translucent_quad_count > 0u &&
                        frustum.aabb_visible(s.tr_buckets.min_x, s.tr_buckets.min_y, s.tr_buckets.min_z,
                                             s.tr_buckets.max_x, s.tr_buckets.max_y, s.tr_buckets.max_z)) {
                        translucent_keys_.push_back((static_cast<uint64_t>(d_bits) << 32) | static_cast<uint64_t>(i));
                    }
                }
            }
        }

        std::sort(visible_keys_.begin(), visible_keys_.end());
        if (!translucent_keys_.empty()) {
            std::sort(translucent_keys_.begin(), translucent_keys_.end(), std::greater<uint64_t>());
        }
    }

    const uint32_t op_vis = std::min<uint32_t>(static_cast<uint32_t>(visible_keys_.size()), max_sections_);
    const uint32_t tr_vis = streaming_pool_
        ? std::min<uint32_t>(static_cast<uint32_t>(translucent_keys_.size()), max_sections_)
        : 0u;

    auto copy_buckets = [&](const std::vector<GpuQuad>& src_q, const FaceBuckets& b,
                            GpuQuad* out_ptr, uint32_t& written, uint32_t cap) {
        const bool bucket_vis[6] = {
            eye.x > static_cast<float>(b.plane[0]),  // +X
            eye.y > static_cast<float>(b.plane[2]),  // +Y
            eye.z > static_cast<float>(b.plane[4]),  // +Z
            eye.x < static_cast<float>(b.plane[1]),  // -X
            eye.y < static_cast<float>(b.plane[3]),  // -Y
            eye.z < static_cast<float>(b.plane[5])   // -Z
        };
        uint32_t run_first = 0u;
        uint32_t run_cnt = 0u;
        auto flush = [&]() {
            if (run_cnt == 0u || written >= cap) {
                run_cnt = 0u;
                return;
            }
            const uint32_t take = std::min(run_cnt, cap - written);
            std::memcpy(out_ptr + written, src_q.data() + run_first,
                        static_cast<size_t>(take) * sizeof(GpuQuad));
            written += take;
            run_cnt = 0u;
        };
        for (uint32_t bk = 0; bk < 6u; ++bk) {
            const uint32_t cnt = b.count[bk];
            if (cnt == 0u || !bucket_vis[bk]) continue;
            const uint32_t first = b.first[bk];
            if (run_cnt > 0u && run_first + run_cnt == first) {
                run_cnt += cnt;
            } else {
                flush();
                run_first = first;
                run_cnt = cnt;
            }
        }
        flush();
    };

    if ((op_vis > 0u || tr_vis > 0u) && frame_ptr_) {
        gl::glBindVertexArray(vao_);
        GpuQuad* dst = frame_ptr_ + static_cast<size_t>(slot) * kMaxFrameQuads;
        uint32_t op_written = 0u;

        if (op_vis > 0u) {
            for (uint32_t i = 0; i < op_vis && op_written < kMaxFrameQuads; ++i) {
                const SectionRecord& s = sections_[static_cast<uint32_t>(visible_keys_[i] & 0xFFFFFFFFu)];
                copy_buckets(s.op_quads, s.op_buckets, dst, op_written, kMaxFrameQuads);
            }
            if (op_written > 0u) {
                if ((op_written & 1u) != 0u) {
                    dst[op_written++] = {0, 0, 0u, 0u};
                }
                gl::glUseProgram(program_);
                gl::glUniformMatrix4fv(u_view_proj_loc_, 1, GL_FALSE, view_proj.m);
                gl::glDrawElementsInstancedBaseInstance(
                    GL_TRIANGLES, 12, GL_UNSIGNED_BYTE, nullptr,
                    static_cast<GLsizei>(op_written >> 1u),
                    (slot * kMaxFrameQuads) >> 1u);
                ++out.draw_calls;
            }
        }

        if (tr_vis > 0u && op_written < kMaxFrameQuads) {
            const uint32_t tr_cap = kMaxFrameQuads - op_written;
            GpuQuad* tdst = dst + op_written;
            uint32_t tr_written = 0u;
            for (uint32_t i = 0; i < tr_vis && tr_written < tr_cap; ++i) {
                const SectionRecord& s = sections_[static_cast<uint32_t>(translucent_keys_[i] & 0xFFFFFFFFu)];
                copy_buckets(s.tr_quads, s.tr_buckets, tdst, tr_written, tr_cap);
            }
            if (tr_written > 0u) {
                if ((tr_written & 1u) != 0u) {
                    tdst[tr_written++] = {0, 0, 0u, 0u};
                }
                gl::glEnable(GL_BLEND);
                gl::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                gl::glDepthMask(GL_FALSE);
                gl::glUseProgram(translucent_program_);
                gl::glUniformMatrix4fv(tr_u_vp_loc_, 1, GL_FALSE, view_proj.m);
                gl::glDrawElementsInstancedBaseInstance(
                    GL_TRIANGLES, 12, GL_UNSIGNED_BYTE, nullptr,
                    static_cast<GLsizei>(tr_written >> 1u),
                    (slot * kMaxFrameQuads + op_written) >> 1u);
                ++out.draw_calls;
                gl::glDepthMask(GL_TRUE);
                gl::glDisable(GL_BLEND);
            }
        }
    }

    out.visible_sections = op_vis + tr_vis;
    return out;
}

bool WorldRenderer::end_world_pass(RenderFrameMetrics& metrics, uint64_t t_start, bool keep_2d_state) {
    bool left_2d_state = false;
    if (fbo_ != 0 && color_tex_ != 0 && blit_program_ != 0) {
        const GLenum depth_att = GL_DEPTH_ATTACHMENT;
        gl::glInvalidateNamedFramebufferData(fbo_, 1, &depth_att);
        gl::glBindFramebuffer(GL_FRAMEBUFFER, 0);
        gl::glViewport(0, 0, static_cast<GLsizei>(win_w_), static_cast<GLsizei>(win_h_));
        gl::glDisable(GL_DEPTH_TEST);
        gl::glDisable(GL_CULL_FACE);
        gl::glUseProgram(blit_program_);
        gl::glBindVertexArray(blit_vao_);
        gl::glBindTextureUnit(0, color_tex_);
        gl::glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 1);
        const GLenum color_att = GL_COLOR_ATTACHMENT0;
        gl::glInvalidateNamedFramebufferData(fbo_, 1, &color_att);
        if (keep_2d_state) {
            left_2d_state = true;
        } else {
            gl::glEnable(GL_CULL_FACE);
            gl::glEnable(GL_DEPTH_TEST);
        }
    } else {
        const GLenum def_depth = GL_DEPTH;
        gl::glInvalidateNamedFramebufferData(0, 1, &def_depth);
    }

    if (query_active_) {
        gl::glEndQuery(GL_TIME_ELAPSED);
        query_active_ = false;
    }

    metrics.cpu_submit_ns = now_ns() - t_start;
    return left_2d_state;
}

void WorldRenderer::mark_frame_complete() {
    const uint32_t slot = frame_index_ % kInFlight;
    fences_[slot] = gl::glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    ++frame_index_;
}

RenderFrameMetrics WorldRenderer::render_frame(const Vec3& eye, const Mat4& view_proj, bool occlusion_culling) {
    uint64_t t_start = 0;
    RenderFrameMetrics out = begin_world_pass(eye, view_proj, occlusion_culling, &t_start);
    end_world_pass(out, t_start);
    mark_frame_complete();
    return out;
}

void WorldRenderer::destroy() {
    destroy_render_scale_fbo();
    for (uint32_t i = 0; i < kInFlight; ++i) {
        if (fences_[i]) {
            gl::glDeleteSync(fences_[i]);
            fences_[i] = nullptr;
        }
    }
    if (gpu_query_) {
        gl::glDeleteQueries(1, &gpu_query_);
        gpu_query_ = 0;
    }
    query_pending_ = false;
    query_active_ = false;
    query_issued_frame_ = 0;
    if (pair_ebo_) {
        gl::glDeleteBuffers(1, &pair_ebo_);
        pair_ebo_ = 0;
    }
    if (frame_vbo_) {
        if (frame_ptr_) gl::glUnmapNamedBuffer(frame_vbo_);
        gl::glDeleteBuffers(1, &frame_vbo_);
        frame_vbo_ = 0;
        frame_ptr_ = nullptr;
    }
    if (blit_vao_) { gl::glDeleteVertexArrays(1, &blit_vao_); blit_vao_ = 0; }
    if (vao_) { gl::glDeleteVertexArrays(1, &vao_); vao_ = 0; }
    if (blit_program_) { gl::glDeleteProgram(blit_program_); blit_program_ = 0; }
    if (translucent_program_) { gl::glDeleteProgram(translucent_program_); translucent_program_ = 0; }
    if (program_) { gl::glDeleteProgram(program_); program_ = 0; }
}

}  // namespace ss
