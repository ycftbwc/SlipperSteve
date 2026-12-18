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
layout(location = 0) in uvec2 aQuad;
struct SectionOrigin {
    float ox, oy, oz;
    uint shifts;
};
layout(std430, binding = 1) readonly buffer OriginBuffer {
    SectionOrigin origins[];
};

uniform mat4 uViewProj;

layout(location = 0) flat out vec3 vColor;

void main() {
    uint w0 = aQuad.x;
    uint w = (w0 >> 15u) & 31u;
    uint h = (w0 >> 20u) & 31u;

    uint vid = uint(gl_VertexID);
    uint cu = ((vid & 1u) != 0u) ? w : 0u;
    uint cv = ((vid & 2u) != 0u) ? h : 0u;

    SectionOrigin o = origins[gl_DrawID];
    uint p = (w0 & 0x7FFFu) + (cu << (o.shifts & 15u)) + (cv << (o.shifts >> 8u));

    vec3 wp = vec3(
        o.ox + float(p & 31u),
        o.oy + float((p >> 5u) & 31u),
        o.oz + float(p >> 10u));
    gl_Position = uViewProj * vec4(wp, 1.0);
    vColor = unpackUnorm4x8(aQuad.y).rgb;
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
layout(location = 0) in uvec2 aQuad;
struct SectionOrigin {
    float ox, oy, oz;
    uint shifts;
};
layout(std430, binding = 1) readonly buffer OriginBuffer {
    SectionOrigin origins[];
};

uniform mat4 uViewProj;

layout(location = 0) flat out vec4 vColor;

void main() {
    uint w0 = aQuad.x;
    uint w = (w0 >> 15u) & 31u;
    uint h = (w0 >> 20u) & 31u;

    uint vid = uint(gl_VertexID);
    uint cu = ((vid & 1u) != 0u) ? w : 0u;
    uint cv = ((vid & 2u) != 0u) ? h : 0u;

    SectionOrigin o = origins[gl_DrawID];
    uint p = (w0 & 0x7FFFu) + (cu << (o.shifts & 15u)) + (cv << (o.shifts >> 8u));

    vec3 wp = vec3(
        o.ox + float(p & 31u),
        o.oy + float((p >> 5u) & 31u),
        o.oz + float(p >> 10u));
    gl_Position = uViewProj * vec4(wp, 1.0);
    vColor = unpackUnorm4x8(aQuad.y);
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
constexpr float kFaceOffX[6] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
constexpr float kFaceOffY[6] = {0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f};
constexpr float kFaceOffZ[6] = {0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
constexpr uint32_t kFaceAxisShifts[6] = {
    5u  | (10u << 8u),  // +X: u=+Y(5),  v=+Z(10)
    10u | (5u  << 8u),  // -X: u=+Z(10), v=+Y(5)
    10u | (0u  << 8u),  // +Y: u=+Z(10), v=+X(0)
    0u  | (10u << 8u),  // -Y: u=+X(0),  v=+Z(10)
    0u  | (5u  << 8u),  // +Z: u=+X(0),  v=+Y(5)
    5u  | (0u  << 8u)   // -Z: u=+Y(5),  v=+X(0)
};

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
    PackedQuad* dst,
    FaceBucketsT& out) {
    out = FaceBucketsT{};
    if (count == 0u) return;

    uint32_t counts[6]{};
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t f = std::min(quad_face(src[i]), 5u);
        ++counts[f];
    }

    uint32_t write_idx[6]{};
    uint32_t prefix = 0u;
    for (uint32_t f = 0; f < 6u; ++f) {
        out.first[f] = base_offset + prefix;
        out.count[f] = counts[f];
        write_idx[f] = prefix;
        prefix += counts[f];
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

        const uint32_t ux = quad_x(q);
        const uint32_t uy = quad_y(q);
        const uint32_t uz = quad_z(q);
        const uint32_t uw = quad_w(q);
        const uint32_t uh = quad_h(q);
        const uint32_t gpu_w0 = ux | (uy << 5u) | (uz << 10u) | (uw << 15u) | (uh << 20u);
        dst[write_idx[f]++] = {gpu_w0, bake_face_shade(q.word1, f)};

        const int32_t x = static_cast<int32_t>(ux);
        const int32_t y = static_cast<int32_t>(uy);
        const int32_t z = static_cast<int32_t>(uz);
        const int32_t w = static_cast<int32_t>(uw);
        const int32_t h = static_cast<int32_t>(uh);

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
    gl::glVertexArrayAttribIFormat(vao_, 0, 2, GL_UNSIGNED_INT, 0);
    gl::glVertexArrayAttribBinding(vao_, 0, 0);
    gl::glVertexArrayBindingDivisor(vao_, 0, 1);
    gl::glCreateVertexArrays(1, &blit_vao_);

    // Up to 3 front-facing face buckets per visible section in 1 MDI call
    max_draws_ = std::min<uint32_t>(max_sections_ * 3u + 64u, 32768u);
    max_tr_draws_ = std::min<uint32_t>(max_sections_ * 2u + 64u, 16384u);
    const GLbitfield map_flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    const GLsizeiptr indirect_bytes = static_cast<GLsizeiptr>(max_draws_) * sizeof(DrawArraysIndirectCommand);
    const GLsizeiptr origin_bytes = static_cast<GLsizeiptr>(max_draws_) * sizeof(SectionOriginGPU);

    for (uint32_t i = 0; i < kInFlight; ++i) {
        gl::glCreateBuffers(1, &indirect_buf_[i]);
        gl::glNamedBufferStorage(indirect_buf_[i], indirect_bytes, nullptr, map_flags);
        indirect_ptr_[i] = static_cast<DrawArraysIndirectCommand*>(
            gl::glMapNamedBufferRange(indirect_buf_[i], 0, indirect_bytes, map_flags));

        gl::glCreateBuffers(1, &origin_buf_[i]);
        gl::glNamedBufferStorage(origin_buf_[i], origin_bytes, nullptr, map_flags);
        origin_ptr_[i] = static_cast<SectionOriginGPU*>(
            gl::glMapNamedBufferRange(origin_buf_[i], 0, origin_bytes, map_flags));

        if (!indirect_ptr_[i] || !origin_ptr_[i]) {
            std::fprintf(stderr, "glMapNamedBufferRange failed\n");
            return false;
        }
    }

    if (streaming_pool_) {
        const GLsizeiptr tr_indirect_bytes = static_cast<GLsizeiptr>(max_tr_draws_) * sizeof(DrawArraysIndirectCommand);
        const GLsizeiptr tr_origin_bytes = static_cast<GLsizeiptr>(max_tr_draws_) * sizeof(SectionOriginGPU);
        for (uint32_t i = 0; i < kInFlight; ++i) {
            gl::glCreateBuffers(1, &tr_indirect_buf_[i]);
            gl::glNamedBufferStorage(tr_indirect_buf_[i], tr_indirect_bytes, nullptr, map_flags);
            tr_indirect_ptr_[i] = static_cast<DrawArraysIndirectCommand*>(
                gl::glMapNamedBufferRange(tr_indirect_buf_[i], 0, tr_indirect_bytes, map_flags));

            gl::glCreateBuffers(1, &tr_origin_buf_[i]);
            gl::glNamedBufferStorage(tr_origin_buf_[i], tr_origin_bytes, nullptr, map_flags);
            tr_origin_ptr_[i] = static_cast<SectionOriginGPU*>(
                gl::glMapNamedBufferRange(tr_origin_buf_[i], 0, tr_origin_bytes, map_flags));

            if (!tr_indirect_ptr_[i] || !tr_origin_ptr_[i]) {
                std::fprintf(stderr, "glMapNamedBufferRange (translucent) failed\n");
                return false;
            }
        }
        quad_pool_.reset(3145728u);  // 24 MiB pre-allocated GPU quad VBO
        gl::glCreateBuffers(1, &quad_ssbo_);
        gl::glNamedBufferStorage(
            quad_ssbo_,
            static_cast<GLsizeiptr>(quad_pool_.capacity()) * sizeof(PackedQuad),
            nullptr,
            GL_DYNAMIC_STORAGE_BIT);
        gl::glVertexArrayVertexBuffer(vao_, 0, quad_ssbo_, 0, static_cast<GLsizei>(sizeof(PackedQuad)));
    }

    gl::glGenQueries(1, &gpu_query_);
    if (!create_render_scale_fbo()) return false;

    gl::glViewport(0, 0, static_cast<GLsizei>(win_w_), static_cast<GLsizei>(win_h_));
    gl::glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    gl::glDisable(GL_DITHER);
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
    std::vector<PackedQuad> gpu_quads(quads.size());
    for (size_t i = 0; i < sections.size(); ++i) {
        SectionRecord& r = sections_[i];
        r.origin_x = sections[i].origin_x;
        r.origin_y = sections[i].origin_y;
        r.origin_z = sections[i].origin_z;
        r.key = {r.origin_x >> 4, r.origin_y >> 4, r.origin_z >> 4};
        r.opaque_first_quad = sections[i].first_quad;
        r.opaque_quad_count = sections[i].quad_count;
        if (sections[i].quad_count > 0u) {
            build_face_buckets(
                quads.data() + sections[i].first_quad,
                sections[i].quad_count,
                sections[i].first_quad,
                r.origin_x, r.origin_y, r.origin_z,
                gpu_quads.data() + sections[i].first_quad,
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
            r.op_buckets = {};
            r.active = false;
        }
    }

    if (quad_ssbo_) {
        gl::glDeleteBuffers(1, &quad_ssbo_);
        quad_ssbo_ = 0;
    }
    gl::glCreateBuffers(1, &quad_ssbo_);
    const size_t bytes = std::max<size_t>(1, gpu_quads.size()) * sizeof(PackedQuad);
    const void* data = gpu_quads.empty() ? nullptr : static_cast<const void*>(gpu_quads.data());
    gl::glNamedBufferStorage(quad_ssbo_, static_cast<GLsizeiptr>(bytes), data, 0);
    gl::glVertexArrayVertexBuffer(vao_, 0, quad_ssbo_, 0, static_cast<GLsizei>(sizeof(PackedQuad)));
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

void WorldRenderer::retire_deferred_frees() {
    size_t write = 0;
    for (size_t i = 0; i < deferred_frees_.size(); ++i) {
        if (frame_index_ >= deferred_frees_[i].retire_frame + kInFlight) {
            quad_pool_.free(deferred_frees_[i].alloc);
        } else {
            deferred_frees_[write++] = deferred_frees_[i];
        }
    }
    deferred_frees_.resize(write);
}

void WorldRenderer::upsert_section(
    const SectionKey& key,
    const std::vector<PackedQuad>& opaque_quads,
    const std::vector<PackedQuad>& translucent_quads,
    uint64_t vis_mask) {
    if (!streaming_pool_ || !quad_ssbo_) return;

    const uint32_t slot = get_or_alloc_section_slot(key);
    SectionRecord& r = sections_[slot];
    r.vis_mask = vis_mask;

    if (r.opaque_alloc.valid()) {
        deferred_frees_.push_back({r.opaque_alloc, frame_index_});
        r.opaque_alloc = {};
    }
    if (r.translucent_alloc.valid()) {
        deferred_frees_.push_back({r.translucent_alloc, frame_index_});
        r.translucent_alloc = {};
    }

    total_quads_ -= (r.opaque_quad_count + r.translucent_quad_count);

    const uint32_t op_cnt = std::min<uint32_t>(static_cast<uint32_t>(opaque_quads.size()), kMaxQuadsPerSection);
    if (op_cnt > 0u) {
        QuadAlloc a = quad_pool_.alloc(op_cnt);
        if (a.valid()) {
            upload_scratch_.resize(op_cnt);
            build_face_buckets(
                opaque_quads.data(), op_cnt, a.offset,
                r.origin_x, r.origin_y, r.origin_z,
                upload_scratch_.data(), r.op_buckets);
            gl::glNamedBufferSubData(
                quad_ssbo_,
                static_cast<GLintptr>(a.offset) * sizeof(PackedQuad),
                static_cast<GLsizeiptr>(op_cnt) * sizeof(PackedQuad),
                upload_scratch_.data());
            r.opaque_alloc = a;
            r.opaque_first_quad = a.offset;
            r.opaque_quad_count = op_cnt;
        } else {
            r.opaque_first_quad = 0u;
            r.opaque_quad_count = 0u;
            r.op_buckets = {};
        }
    } else {
        r.opaque_first_quad = 0u;
        r.opaque_quad_count = 0u;
        r.op_buckets = {};
    }

    const uint32_t tr_cnt = std::min<uint32_t>(static_cast<uint32_t>(translucent_quads.size()), kMaxQuadsPerSection);
    if (tr_cnt > 0u) {
        QuadAlloc a = quad_pool_.alloc(tr_cnt);
        if (a.valid()) {
            upload_scratch_.resize(tr_cnt);
            build_face_buckets(
                translucent_quads.data(), tr_cnt, a.offset,
                r.origin_x, r.origin_y, r.origin_z,
                upload_scratch_.data(), r.tr_buckets);
            gl::glNamedBufferSubData(
                quad_ssbo_,
                static_cast<GLintptr>(a.offset) * sizeof(PackedQuad),
                static_cast<GLsizeiptr>(tr_cnt) * sizeof(PackedQuad),
                upload_scratch_.data());
            r.translucent_alloc = a;
            r.translucent_first_quad = a.offset;
            r.translucent_quad_count = tr_cnt;
        } else {
            r.translucent_first_quad = 0u;
            r.translucent_quad_count = 0u;
            r.tr_buckets = {};
        }
    } else {
        r.translucent_first_quad = 0u;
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
    if (r.opaque_alloc.valid()) {
        deferred_frees_.push_back({r.opaque_alloc, frame_index_});
        r.opaque_alloc = {};
    }
    if (r.translucent_alloc.valid()) {
        deferred_frees_.push_back({r.translucent_alloc, frame_index_});
        r.translucent_alloc = {};
    }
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
    deferred_frees_.clear();
    sections_.clear();
    cull_hot_.clear();
    free_section_slots_.clear();
    section_map_.clear();
    active_sections_ = 0;
    total_quads_ = 0;
    if (streaming_pool_) {
        quad_pool_.reset();
    }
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

    if (streaming_pool_ && !deferred_frees_.empty()) {
        retire_deferred_frees();
    }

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

    if (!sections_.empty() && quad_ssbo_) {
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

    auto emit_buckets = [&](const SectionRecord& s, const FaceBuckets& b,
                            DrawArraysIndirectCommand* cmds, SectionOriginGPU* origs,
                            uint32_t& draw_count, uint32_t draw_cap) -> bool {
        if (draw_count + 6u > draw_cap) return false;
        const float ox = static_cast<float>(s.origin_x);
        const float oy = static_cast<float>(s.origin_y);
        const float oz = static_cast<float>(s.origin_z);
        const bool face_vis[6] = {
            eye.x > static_cast<float>(b.plane[0]),
            eye.x < static_cast<float>(b.plane[1]),
            eye.y > static_cast<float>(b.plane[2]),
            eye.y < static_cast<float>(b.plane[3]),
            eye.z > static_cast<float>(b.plane[4]),
            eye.z < static_cast<float>(b.plane[5])
        };
        for (uint32_t f = 0; f < 6u; ++f) {
            const uint32_t cnt = b.count[f];
            if (cnt == 0u || !face_vis[f]) continue;
            cmds[draw_count] = {4u, cnt, 0u, b.first[f]};
            origs[draw_count] = {ox + kFaceOffX[f], oy + kFaceOffY[f], oz + kFaceOffZ[f], kFaceAxisShifts[f]};
            ++draw_count;
        }
        return true;
    };

    if (op_vis > 0u || tr_vis > 0u) {
        gl::glBindVertexArray(vao_);

        if (op_vis > 0u) {
            DrawArraysIndirectCommand* cmds = indirect_ptr_[slot];
            SectionOriginGPU* origs = origin_ptr_[slot];
            uint32_t op_draw_count = 0u;
            for (uint32_t i = 0; i < op_vis; ++i) {
                const SectionRecord& s = sections_[static_cast<uint32_t>(visible_keys_[i] & 0xFFFFFFFFu)];
                if (!emit_buckets(s, s.op_buckets, cmds, origs, op_draw_count, max_draws_)) break;
            }
            if (op_draw_count > 0u) {
                gl::glUseProgram(program_);
                gl::glUniformMatrix4fv(u_view_proj_loc_, 1, GL_FALSE, view_proj.m);
                gl::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, origin_buf_[slot]);
                gl::glBindBuffer(GL_DRAW_INDIRECT_BUFFER, indirect_buf_[slot]);
                gl::glMultiDrawArraysIndirect(GL_TRIANGLE_STRIP, nullptr,
                                              static_cast<GLsizei>(op_draw_count), 0);
                ++out.draw_calls;
            }
        }

        if (tr_vis > 0u) {
            DrawArraysIndirectCommand* tcmds = tr_indirect_ptr_[slot];
            SectionOriginGPU* torigs = tr_origin_ptr_[slot];
            uint32_t tr_draw_count = 0u;
            for (uint32_t i = 0; i < tr_vis; ++i) {
                const SectionRecord& s = sections_[static_cast<uint32_t>(translucent_keys_[i] & 0xFFFFFFFFu)];
                if (!emit_buckets(s, s.tr_buckets, tcmds, torigs, tr_draw_count, max_tr_draws_)) break;
            }
            if (tr_draw_count > 0u) {
                gl::glEnable(GL_BLEND);
                gl::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                gl::glDepthMask(GL_FALSE);
                gl::glUseProgram(translucent_program_);
                gl::glUniformMatrix4fv(tr_u_vp_loc_, 1, GL_FALSE, view_proj.m);
                gl::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, tr_origin_buf_[slot]);
                gl::glBindBuffer(GL_DRAW_INDIRECT_BUFFER, tr_indirect_buf_[slot]);
                gl::glMultiDrawArraysIndirect(GL_TRIANGLE_STRIP, nullptr,
                                              static_cast<GLsizei>(tr_draw_count), 0);
                ++out.draw_calls;
                gl::glDepthMask(GL_TRUE);
                gl::glDisable(GL_BLEND);
            }
        }
    }

    out.visible_sections = op_vis + tr_vis;
    return out;
}

void WorldRenderer::end_world_pass(RenderFrameMetrics& metrics, uint64_t t_start) {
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
        gl::glEnable(GL_CULL_FACE);
        gl::glEnable(GL_DEPTH_TEST);
    } else {
        const GLenum def_depth = GL_DEPTH;
        gl::glInvalidateNamedFramebufferData(0, 1, &def_depth);
    }

    if (query_active_) {
        gl::glEndQuery(GL_TIME_ELAPSED);
        query_active_ = false;
    }

    metrics.cpu_submit_ns = now_ns() - t_start;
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
        if (indirect_buf_[i]) {
            if (indirect_ptr_[i]) gl::glUnmapNamedBuffer(indirect_buf_[i]);
            gl::glDeleteBuffers(1, &indirect_buf_[i]);
            indirect_buf_[i] = 0;
            indirect_ptr_[i] = nullptr;
        }
        if (origin_buf_[i]) {
            if (origin_ptr_[i]) gl::glUnmapNamedBuffer(origin_buf_[i]);
            gl::glDeleteBuffers(1, &origin_buf_[i]);
            origin_buf_[i] = 0;
            origin_ptr_[i] = nullptr;
        }
        if (tr_indirect_buf_[i]) {
            if (tr_indirect_ptr_[i]) gl::glUnmapNamedBuffer(tr_indirect_buf_[i]);
            gl::glDeleteBuffers(1, &tr_indirect_buf_[i]);
            tr_indirect_buf_[i] = 0;
            tr_indirect_ptr_[i] = nullptr;
        }
        if (tr_origin_buf_[i]) {
            if (tr_origin_ptr_[i]) gl::glUnmapNamedBuffer(tr_origin_buf_[i]);
            gl::glDeleteBuffers(1, &tr_origin_buf_[i]);
            tr_origin_buf_[i] = 0;
            tr_origin_ptr_[i] = nullptr;
        }
    }
    if (gpu_query_) {
        gl::glDeleteQueries(1, &gpu_query_);
        gpu_query_ = 0;
    }
    query_pending_ = false;
    query_active_ = false;
    query_issued_frame_ = 0;
    if (quad_ssbo_) { gl::glDeleteBuffers(1, &quad_ssbo_); quad_ssbo_ = 0; }
    if (blit_vao_) { gl::glDeleteVertexArrays(1, &blit_vao_); blit_vao_ = 0; }
    if (vao_) { gl::glDeleteVertexArrays(1, &vao_); vao_ = 0; }
    if (blit_program_) { gl::glDeleteProgram(blit_program_); blit_program_ = 0; }
    if (translucent_program_) { gl::glDeleteProgram(translucent_program_); translucent_program_ = 0; }
    if (program_) { gl::glDeleteProgram(program_); program_ = 0; }
}

}  // namespace ss
