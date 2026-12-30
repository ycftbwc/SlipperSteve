#include "render/world_renderer.hpp"

#include "core/clock.hpp"
#include "render/frustum.hpp"
#include "render/gl_loader.hpp"
#include "render/shader_cache.hpp"

#include <algorithm>
#include <bit>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ss {

namespace {

const char* kOpaqueVSSrc = R"GLSL(#version 460 core
layout(location = 0) in uvec3 aQuad;
layout(location = 1) in vec4 aColor;
uniform mat4 uViewProj;
layout(location = 0) flat out vec3 vColor;

void main() {
    uint m = aQuad.z;
    int wx = int(aQuad.x);
    int wy = int(m & 1023u) - 256;
    int wz = int(aQuad.y);
    int w = int((m >> 10u) & 31u);
    int h = int((m >> 15u) & 31u);

    uint vid = uint(gl_VertexID);
    int cu = ((vid & 1u) != 0u) ? w : 0;
    int cv = ((vid & 2u) != 0u) ? h : 0;

    wx += ((m & 0x00100000u) != 0u ? cu : 0) + ((m & 0x00800000u) != 0u ? cv : 0);
    wy += ((m & 0x00200000u) != 0u ? cu : 0) + ((m & 0x01000000u) != 0u ? cv : 0);
    wz += ((m & 0x00400000u) != 0u ? cu : 0) + ((m & 0x02000000u) != 0u ? cv : 0);

    gl_Position = uViewProj * vec4(float(wx), float(wy), float(wz), 1.0);
    vColor = aColor.rgb;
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
layout(location = 0) in uvec3 aQuad;
layout(location = 1) in vec4 aColor;
uniform mat4 uViewProj;
layout(location = 0) flat out vec4 vColor;

void main() {
    uint m = aQuad.z;
    int wx = int(aQuad.x);
    int wy = int(m & 1023u) - 256;
    int wz = int(aQuad.y);
    int w = int((m >> 10u) & 31u);
    int h = int((m >> 15u) & 31u);

    uint vid = uint(gl_VertexID);
    int cu = ((vid & 1u) != 0u) ? w : 0;
    int cv = ((vid & 2u) != 0u) ? h : 0;

    wx += ((m & 0x00100000u) != 0u ? cu : 0) + ((m & 0x00800000u) != 0u ? cv : 0);
    wy += ((m & 0x00200000u) != 0u ? cu : 0) + ((m & 0x01000000u) != 0u ? cv : 0);
    wz += ((m & 0x00400000u) != 0u ? cu : 0) + ((m & 0x02000000u) != 0u ? cv : 0);

    gl_Position = uViewProj * vec4(float(wx), float(wy), float(wz), 1.0);
    vColor = aColor;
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

// Far-plane (z = 0) tile quads; GL_GEQUAL keeps only pixels no opaque geometry covered.
const char* kSkyVSSrc = R"GLSL(#version 460 core
layout(location = 0) in uvec4 aRect;
uniform vec2 uTileNdc;
void main() {
    vec2 t = vec2((gl_VertexID & 1) != 0 ? aRect.z : aRect.x,
                  (gl_VertexID & 2) != 0 ? aRect.w : aRect.y);
    gl_Position = vec4(t * uTileNdc - 1.0, 0.0, 1.0);
}
)GLSL";

// Must round to the same RGB8 value as kSkyColor's glClear
const char* kSkyFSSrc = R"GLSL(#version 460 core
layout(location = 0) out vec4 outColor;
void main() {
    outColor = vec4(0.52, 0.72, 0.96, 1.0);
}
)GLSL";
constexpr float kSkyColor[3] = {0.52f, 0.72f, 0.96f};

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

    out.plane[0] = FLT_MAX;
    out.plane[1] = -FLT_MAX;
    out.plane[2] = FLT_MAX;
    out.plane[3] = -FLT_MAX;
    out.plane[4] = FLT_MAX;
    out.plane[5] = -FLT_MAX;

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
                out.plane[0] = std::min(out.plane[0], static_cast<float>(ox + x + 1));
                x0 = x + 1; x1 = x + 1; y0 = y; y1 = y + w; z0 = z; z1 = z + h;
                break;
            case FACE_NEG_X:
                out.plane[1] = std::max(out.plane[1], static_cast<float>(ox + x));
                x0 = x; x1 = x; y0 = y; y1 = y + h; z0 = z; z1 = z + w;
                break;
            case FACE_POS_Y:
                out.plane[2] = std::min(out.plane[2], static_cast<float>(oy + y + 1));
                x0 = x; x1 = x + h; y0 = y + 1; y1 = y + 1; z0 = z; z1 = z + w;
                break;
            case FACE_NEG_Y:
                out.plane[3] = std::max(out.plane[3], static_cast<float>(oy + y));
                x0 = x; x1 = x + w; y0 = y; y1 = y; z0 = z; z1 = z + h;
                break;
            case FACE_POS_Z:
                out.plane[4] = std::min(out.plane[4], static_cast<float>(oz + z + 1));
                x0 = x; x1 = x + w; y0 = y; y1 = y + h; z0 = z + 1; z1 = z + 1;
                break;
            case FACE_NEG_Z:
                out.plane[5] = std::max(out.plane[5], static_cast<float>(oz + z));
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

bool WorldRenderer::create_sky_pass() {
    sky_program_ = gl::build_or_load_cached_program("sky_tiles", kSkyVSSrc, kSkyFSSrc);
    if (!sky_program_) return false;
    u_sky_tile_loc_ = gl::glGetUniformLocation(sky_program_, "uTileNdc");

    const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    const GLsizeiptr bytes = static_cast<GLsizeiptr>(kInFlight * SkyTiles::kMaxRects * sizeof(TileRect));
    gl::glCreateBuffers(1, &sky_vbo_);
    gl::glNamedBufferStorage(sky_vbo_, bytes, nullptr, flags);
    sky_ptr_ = static_cast<TileRect*>(gl::glMapNamedBufferRange(sky_vbo_, 0, bytes, flags));
    if (!sky_ptr_) return false;

    gl::glCreateVertexArrays(1, &sky_vao_);
    gl::glEnableVertexArrayAttrib(sky_vao_, 0);
    gl::glVertexArrayAttribIFormat(sky_vao_, 0, 4, GL_UNSIGNED_BYTE, 0);
    gl::glVertexArrayAttribBinding(sky_vao_, 0, 0);
    gl::glVertexArrayBindingDivisor(sky_vao_, 0, 1);
    gl::glVertexArrayVertexBuffer(sky_vao_, 0, sky_vbo_, 0, static_cast<GLsizei>(sizeof(TileRect)));
    return true;
}

void WorldRenderer::draw_sky_tiles(const TileMask& mask, uint32_t slot) {
    const uint32_t first = slot * SkyTiles::kMaxRects;
    const uint32_t count = sky_.build_rects(mask, sky_ptr_ + first);
    if (count == 0u) return;

    gl::glDepthMask(GL_FALSE);
    gl::glDepthFunc(GL_GEQUAL);
    gl::glUseProgram(sky_program_);
    gl::glUniform2f(u_sky_tile_loc_,
                    2.0f * static_cast<float>(sky_.tile_w()) / static_cast<float>(win_w_),
                    2.0f * static_cast<float>(sky_.tile_h()) / static_cast<float>(win_h_));
    gl::glBindVertexArray(sky_vao_);
    gl::glDrawArraysInstancedBaseInstance(GL_TRIANGLE_STRIP, 0, 4, static_cast<GLsizei>(count), first);
    gl::glDepthFunc(GL_GREATER);
    gl::glDepthMask(GL_TRUE);
    world_gl_bound_ = false;
}

void WorldRenderer::verify_sky_pixels() {
    const size_t n = static_cast<size_t>(win_w_) * win_h_;
    std::vector<uint32_t> color(n);
    std::vector<float> depth(n);
    const GLsizei w = static_cast<GLsizei>(win_w_);
    const GLsizei h = static_cast<GLsizei>(win_h_);
    gl::glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, color.data());
    gl::glReadPixels(0, 0, w, h, GL_DEPTH_COMPONENT, GL_FLOAT, depth.data());
    // What the framebuffer stores, read back as 8 bits per channel
    auto stored = [&](int k) {
        const float max = (color_bits_ >= 8) ? 255.0f : (k == 1 ? 63.0f : 31.0f);
        return static_cast<int>(std::floor(kSkyColor[k] * max + 0.5f) / max * 255.0f + 0.5f);
    };
    const int sky[3] = {stored(0), stored(1), stored(2)};
    const int slack = (color_bits_ >= 8) ? 0 : 1;  // rounding of the readback expansion
    for (size_t i = 0; i < n; ++i) {
        if (depth[i] != 0.0f) continue;
        for (int k = 0; k < 3; ++k) {
            if (std::abs(static_cast<int>((color[i] >> (k * 8)) & 0xFFu) - sky[k]) > slack) {
                ++verify_bad_;
                break;
            }
        }
    }
    ++verify_frames_;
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

bool WorldRenderer::init(uint32_t win_w, uint32_t win_h, float render_scale, uint32_t max_sections,
                         bool streaming_pool, uint32_t max_in_flight) {
    win_w_ = win_w;
    win_h_ = win_h;
    render_scale_ = render_scale;
    max_sections_ = std::max(64u, max_sections);
    streaming_pool_ = streaming_pool;
    wait_depth_ = std::clamp(max_in_flight, 1u, kInFlight);

    if (!create_shaders()) return false;

    gl::glCreateVertexArrays(1, &vao_);
    gl::glEnableVertexArrayAttrib(vao_, 0);
    gl::glVertexArrayAttribIFormat(vao_, 0, 3, GL_UNSIGNED_INT, 0);
    gl::glVertexArrayAttribBinding(vao_, 0, 0);
    gl::glEnableVertexArrayAttrib(vao_, 1);
    gl::glVertexArrayAttribFormat(vao_, 1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 12);
    gl::glVertexArrayAttribBinding(vao_, 1, 0);
    gl::glVertexArrayBindingDivisor(vao_, 0, 1);
    gl::glCreateVertexArrays(1, &blit_vao_);

    const GLbitfield map_flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    const GLsizeiptr frame_bytes =
        static_cast<GLsizeiptr>(kOpVboSlots * kMaxFrameQuads + kInFlight * kMaxTransQuads) * sizeof(GpuQuad);
    gl::glCreateBuffers(1, &frame_vbo_);
    gl::glNamedBufferStorage(frame_vbo_, frame_bytes, nullptr, map_flags);
    frame_ptr_ = static_cast<GpuQuad*>(gl::glMapNamedBufferRange(frame_vbo_, 0, frame_bytes, map_flags));
    if (!frame_ptr_) {
        std::fprintf(stderr, "glMapNamedBufferRange (frame_vbo) failed\n");
        return false;
    }
    gl::glVertexArrayVertexBuffer(vao_, 0, frame_vbo_, 0, static_cast<GLsizei>(sizeof(GpuQuad)));
    for (uint32_t i = 0; i < kInFlight; ++i) fence_frame_[i] = UINT32_MAX;
    for (uint32_t i = 0; i < kOpVboSlots; ++i) op_slot_last_frame_[i] = UINT32_MAX;
    world_gl_bound_ = false;

    gl::glGenQueries(1, &gpu_query_);
    if (!create_render_scale_fbo()) return false;
    if (!create_sky_pass()) return false;
    sky_.configure(win_w_, win_h_);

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
    gl::glClearColor(kSkyColor[0], kSkyColor[1], kSkyColor[2], 1.0f);

    visible_unsorted_.reserve(max_sections_);
    visible_sorted_.reserve(max_sections_);
    translucent_keys_.reserve(max_sections_);
    sections_.reserve(streaming_pool_ ? 4096u : max_sections_);
    cull_hot_.reserve(streaming_pool_ ? 4096u : max_sections_);
    links_.reserve(streaming_pool_ ? 4096u : max_sections_);
    return true;
}

void WorldRenderer::resize(uint32_t win_w, uint32_t win_h) {
    if (win_w == win_w_ && win_h == win_h_) return;
    win_w_ = win_w;
    win_h_ = win_h;
    sky_.configure(win_w_, win_h_);
    view_valid_ = false;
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
    ++world_mesh_gen_;
    op_cache_count_ = 0;

    sections_.resize(sections.size());
    cull_hot_.assign(sections.size(), {});
    links_.assign(sections.size(), {});
    for (size_t i = 0; i < sections.size(); ++i) {
        SectionRecord& r = sections_[i];
        r.origin_x = sections[i].origin_x;
        r.origin_y = sections[i].origin_y;
        r.origin_z = sections[i].origin_z;
        r.key = {r.origin_x >> 4, r.origin_y >> 4, r.origin_z >> 4};
        r.opaque_quad_count = sections[i].quad_count;
        SectionCoverBuilder cover;
        cover.add(quads.data() + sections[i].first_quad, sections[i].quad_count);
        r.cover = cover.build();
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
                (r.op_buckets.min_x + r.op_buckets.max_x) * 0.5f,
                (r.op_buckets.min_y + r.op_buckets.max_y) * 0.5f,
                (r.op_buckets.min_z + r.op_buckets.max_z) * 0.5f,
                (r.op_buckets.max_x - r.op_buckets.min_x) * 0.5f,
                (r.op_buckets.max_y - r.op_buckets.min_y) * 0.5f,
                (r.op_buckets.max_z - r.op_buckets.min_z) * 0.5f,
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
    const SectionKey key = sections_[slot].key;
    for (int d = 0; d < 6; ++d) {
        const SectionKey nk{key.cx + kDirDx[d], key.sy + kDirDy[d], key.cz + kDirDz[d]};
        auto it = section_map_.find(nk);
        if (it != section_map_.end()) {
            const uint32_t nb = it->second;
            links_[slot].neighbors[d] = static_cast<int32_t>(nb);
            links_[nb].neighbors[d ^ 1] = static_cast<int32_t>(slot);
        } else {
            links_[slot].neighbors[d] = -1;
        }
    }
}

void WorldRenderer::unlink_neighbors(uint32_t slot) {
    for (int d = 0; d < 6; ++d) {
        int32_t& nb = links_[slot].neighbors[d];
        if (nb >= 0) {
            links_[static_cast<size_t>(nb)].neighbors[d ^ 1] = -1;
            nb = -1;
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
        links_.emplace_back();
    }

    SectionRecord& r = sections_[slot];
    r = SectionRecord{};
    links_[slot] = {};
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
    const std::vector<PackedQuad>& far_quads,
    uint64_t vis_mask) {
    if (!streaming_pool_) return;

    const uint32_t slot = get_or_alloc_section_slot(key);
    SectionRecord& r = sections_[slot];
    links_[slot].vis_mask = vis_mask;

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

    r.far_quads.resize(far_quads.size() < op_cnt ? far_quads.size() : 0u);
    r.far_buckets = {};
    if (!r.far_quads.empty()) {
        build_face_buckets(
            far_quads.data(), static_cast<uint32_t>(r.far_quads.size()), 0u,
            r.origin_x, r.origin_y, r.origin_z,
            r.far_quads.data(), r.far_buckets);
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

    SectionCoverBuilder cover;
    cover.add(opaque_quads.data(), op_cnt);
    cover.add(translucent_quads.data(), tr_cnt);
    r.cover = cover.build();

    total_quads_ += (r.opaque_quad_count + r.translucent_quad_count);
    ++world_mesh_gen_;
    op_cache_count_ = 0;

    SectionCullHot& ch = cull_hot_[slot];
    const uint32_t fl = (r.opaque_quad_count > 0u ? 1u : 0u) | (r.translucent_quad_count > 0u ? 2u : 0u);
    ch.flags = fl;
    if (fl == 1u) {
        ch.bx = (r.op_buckets.min_x + r.op_buckets.max_x) * 0.5f;
        ch.by = (r.op_buckets.min_y + r.op_buckets.max_y) * 0.5f;
        ch.bz = (r.op_buckets.min_z + r.op_buckets.max_z) * 0.5f;
        ch.ex = (r.op_buckets.max_x - r.op_buckets.min_x) * 0.5f;
        ch.ey = (r.op_buckets.max_y - r.op_buckets.min_y) * 0.5f;
        ch.ez = (r.op_buckets.max_z - r.op_buckets.min_z) * 0.5f;
    } else if (fl == 2u) {
        ch.bx = (r.tr_buckets.min_x + r.tr_buckets.max_x) * 0.5f;
        ch.by = (r.tr_buckets.min_y + r.tr_buckets.max_y) * 0.5f;
        ch.bz = (r.tr_buckets.min_z + r.tr_buckets.max_z) * 0.5f;
        ch.ex = (r.tr_buckets.max_x - r.tr_buckets.min_x) * 0.5f;
        ch.ey = (r.tr_buckets.max_y - r.tr_buckets.min_y) * 0.5f;
        ch.ez = (r.tr_buckets.max_z - r.tr_buckets.min_z) * 0.5f;
    } else if (fl == 3u) {
        const float min_x = std::min(r.op_buckets.min_x, r.tr_buckets.min_x);
        const float min_y = std::min(r.op_buckets.min_y, r.tr_buckets.min_y);
        const float min_z = std::min(r.op_buckets.min_z, r.tr_buckets.min_z);
        const float max_x = std::max(r.op_buckets.max_x, r.tr_buckets.max_x);
        const float max_y = std::max(r.op_buckets.max_y, r.tr_buckets.max_y);
        const float max_z = std::max(r.op_buckets.max_z, r.tr_buckets.max_z);
        ch.bx = (min_x + max_x) * 0.5f;
        ch.by = (min_y + max_y) * 0.5f;
        ch.bz = (min_z + max_z) * 0.5f;
        ch.ex = (max_x - min_x) * 0.5f;
        ch.ey = (max_y - min_y) * 0.5f;
        ch.ez = (max_z - min_z) * 0.5f;
    }
}

void WorldRenderer::upsert_empty_air_section(const SectionKey& key) {
    if (!streaming_pool_) return;
    if (section_map_.find(key) != section_map_.end()) return;
    const uint32_t slot = get_or_alloc_section_slot(key);
    links_[slot].vis_mask = 0xFFFFFFFFFULL;
    ++world_mesh_gen_;  // new connectivity can reveal sections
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
    ++world_mesh_gen_;
    op_cache_count_ = 0;
}

void WorldRenderer::clear_sections() {
    for (uint32_t i = 0; i < kInFlight; ++i) {
        if (fences_[i]) {
            gl::glClientWaitSync(fences_[i], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ULL);
            gl::glDeleteSync(fences_[i]);
            fences_[i] = nullptr;
            fence_frame_[i] = UINT32_MAX;
        }
    }
    for (uint32_t i = 0; i < kOpVboSlots; ++i) {
        op_slot_last_frame_[i] = UINT32_MAX;
    }
    ++world_mesh_gen_;
    op_cache_mesh_gen_ = 0;
    op_cache_count_ = 0;
    op_cache_key_ = 0;
    op_cache_vis_count_ = 0;
    world_gl_bound_ = false;
    sections_.clear();
    cull_hot_.clear();
    links_.clear();
    free_section_slots_.clear();
    section_map_.clear();
    active_sections_ = 0;
    total_quads_ = 0;
}

void WorldRenderer::wait_next_frame_slot() {
    const uint32_t target = (frame_index_ + kInFlight - wait_depth_) % kInFlight;
    if (fences_[target]) {
        gl::glClientWaitSync(fences_[target], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ULL);
        gl::glDeleteSync(fences_[target]);
        fences_[target] = nullptr;
        fence_frame_[target] = UINT32_MAX;
    }
}

void WorldRenderer::wait_next_frame_slot(void (*on_wait_slice)(void*), void* ctx) {
    const uint32_t target = (frame_index_ + kInFlight - wait_depth_) % kInFlight;
    if (!fences_[target]) return;
    if (!on_wait_slice) {
        wait_next_frame_slot();
        return;
    }
    GLenum res = gl::glClientWaitSync(fences_[target], GL_SYNC_FLUSH_COMMANDS_BIT, 200000ULL);
    for (int i = 0; i < 5000 && res == GL_TIMEOUT_EXPIRED; ++i) {
        on_wait_slice(ctx);
        res = gl::glClientWaitSync(fences_[target], 0u, 200000ULL);
    }
    gl::glDeleteSync(fences_[target]);
    fences_[target] = nullptr;
    fence_frame_[target] = UINT32_MAX;
}

RenderFrameMetrics WorldRenderer::begin_world_pass(
    const Vec3& eye, const Mat4& view_proj, bool occlusion_culling,
    uint64_t* out_t_start, float max_render_dist_blocks, const std::function<void()>& draw_first) {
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

    if (!query_pending_ && (frame_index_ & 255u) == 0u) {
        gl::glBeginQuery(GL_TIME_ELAPSED, gpu_query_);
        query_pending_ = true;
        query_active_ = true;
        query_issued_frame_ = frame_index_;
    }

    if (fbo_ != 0) {
        gl::glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        gl::glViewport(0, 0, static_cast<GLsizei>(fbo_w_), static_cast<GLsizei>(fbo_h_));
    }

    last_frustum_ = Frustum::from_view_proj(view_proj);
    const bool same_view =
        view_reuse_ && view_valid_ && view_gen_ == world_mesh_gen_ && view_occlusion_ == occlusion_culling &&
        view_dist_ == max_render_dist_blocks && std::memcmp(&view_vp_, &view_proj, sizeof(Mat4)) == 0 &&
        std::memcmp(&view_eye_, &eye, sizeof(Vec3)) == 0;
    view_valid_ = true;
    view_gen_ = world_mesh_gen_;
    view_occlusion_ = occlusion_culling;
    view_dist_ = max_render_dist_blocks;
    view_vp_ = view_proj;
    view_eye_ = eye;
    if (!same_view) {
        visible_unsorted_.clear();
        translucent_keys_.clear();
    }

    const bool use_sphere_cull = (max_render_dist_blocks > 0.0f);
    const float max_horiz_r2 = use_sphere_cull ? (max_render_dist_blocks * max_render_dist_blocks) : 0.0f;
    const float max_vert_d = use_sphere_cull ? std::max(max_render_dist_blocks, 128.0f) : 0.0f;

    auto dist_bucket = [](float d2) -> uint8_t {
        const uint32_t d_bits = std::bit_cast<uint32_t>(d2);
        return static_cast<uint8_t>(std::clamp<int>(static_cast<int>(d_bits >> 22) - (124 << 1), 0, 63));
    };

    if (same_view) {
        // visible_sorted_ and translucent_keys_ still hold the answer
    } else if (!sections_.empty() && frame_ptr_) {
        const Frustum& frustum = last_frustum_;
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
                    const SectionLinks& link = links_[cur.sec_idx];
                    const SectionCullHot& ch = cull_hot_[cur.sec_idx];

                    bool vis_op = false;
                    bool vis_tr = false;
                    uint8_t op_straddle = 0u;
                    if (ch.flags == 1u) {
                        const int cls = frustum.classify_aabb_center_extent(ch.bx, ch.by, ch.bz, ch.ex, ch.ey, ch.ez);
                        vis_op = (cls != 0);
                        op_straddle = static_cast<uint8_t>(cls == 1);
                    } else if (ch.flags != 0u) {
                        const SectionRecord& s = sections_[cur.sec_idx];
                        if (s.opaque_quad_count > 0u) {
                            const int cls = frustum.classify_aabb_center_extent(
                                (s.op_buckets.min_x + s.op_buckets.max_x) * 0.5f,
                                (s.op_buckets.min_y + s.op_buckets.max_y) * 0.5f,
                                (s.op_buckets.min_z + s.op_buckets.max_z) * 0.5f,
                                (s.op_buckets.max_x - s.op_buckets.min_x) * 0.5f,
                                (s.op_buckets.max_y - s.op_buckets.min_y) * 0.5f,
                                (s.op_buckets.max_z - s.op_buckets.min_z) * 0.5f);
                            vis_op = (cls != 0);
                            op_straddle = static_cast<uint8_t>(cls == 1);
                        }
                        vis_tr = (s.translucent_quad_count > 0u) &&
                                 frustum.aabb_visible(s.tr_buckets.min_x, s.tr_buckets.min_y, s.tr_buckets.min_z,
                                                      s.tr_buckets.max_x, s.tr_buckets.max_y, s.tr_buckets.max_z);
                    }
                    if (vis_op || vis_tr) {
                        const float dx = ch.cx - eye.x;
                        const float dy = ch.cy - eye.y;
                        const float dz = ch.cz - eye.z;
                        const float d2 = dx * dx + dy * dy + dz * dz;
                        if (vis_op) {
                            visible_unsorted_.push_back({cur.sec_idx, dist_bucket(d2), op_straddle});
                        }
                        if (vis_tr) {
                            const uint32_t d_bits = std::bit_cast<uint32_t>(d2);
                            translucent_keys_.push_back((static_cast<uint64_t>(d_bits) << 32) | cur.sec_idx);
                        }
                    }

                    for (uint8_t d = 0; d < 6u; ++d) {
                        if ((cur.forbid_mask & (1u << d)) != 0u) continue;
                        if (cur.enter_face != 0xFFu &&
                            ((link.vis_mask >> (cur.enter_face * 6u + d)) & 1ULL) == 0ULL) {
                            continue;
                        }
                        const int32_t nb_i = link.neighbors[d];
                        if (nb_i < 0) continue;
                        const uint32_t nb = static_cast<uint32_t>(nb_i);
                        if (bfs_visited_[nb]) continue;
                        const SectionCullHot& nch = cull_hot_[nb];
                        if (use_sphere_cull) {
                            const float hdx = nch.cx - eye.x;
                            const float hdz = nch.cz - eye.z;
                            if (hdx * hdx + hdz * hdz > max_horiz_r2 ||
                                std::fabs(nch.cy - eye.y) > max_vert_d) {
                                continue;
                            }
                        }
                        if (!frustum.section16_visible(nch.cx - 8.0f, nch.cy - 8.0f, nch.cz - 8.0f)) {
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
                const float dx = c.cx - eye.x;
                const float dy = c.cy - eye.y;
                const float dz = c.cz - eye.z;
                if (use_sphere_cull &&
                    (dx * dx + dz * dz > max_horiz_r2 || std::fabs(dy) > max_vert_d)) {
                    continue;
                }
                const int cls = frustum.classify_aabb_center_extent(c.bx, c.by, c.bz, c.ex, c.ey, c.ez);
                if (cls == 0) {
                    continue;
                }
                const float d2 = dx * dx + dy * dy + dz * dz;
                if (c.flags == 1u) {
                    visible_unsorted_.push_back({static_cast<uint32_t>(i), dist_bucket(d2), static_cast<uint8_t>(cls == 1)});
                } else {
                    const SectionRecord& s = sections_[i];
                    if (s.opaque_quad_count > 0u) {
                        const int ocls = frustum.classify_aabb_center_extent(
                            (s.op_buckets.min_x + s.op_buckets.max_x) * 0.5f,
                            (s.op_buckets.min_y + s.op_buckets.max_y) * 0.5f,
                            (s.op_buckets.min_z + s.op_buckets.max_z) * 0.5f,
                            (s.op_buckets.max_x - s.op_buckets.min_x) * 0.5f,
                            (s.op_buckets.max_y - s.op_buckets.min_y) * 0.5f,
                            (s.op_buckets.max_z - s.op_buckets.min_z) * 0.5f);
                        if (ocls != 0) {
                            visible_unsorted_.push_back({static_cast<uint32_t>(i), dist_bucket(d2), static_cast<uint8_t>(ocls == 1)});
                        }
                    }
                    if (s.translucent_quad_count > 0u &&
                        frustum.aabb_visible(s.tr_buckets.min_x, s.tr_buckets.min_y, s.tr_buckets.min_z,
                                             s.tr_buckets.max_x, s.tr_buckets.max_y, s.tr_buckets.max_z)) {
                        const uint32_t d_bits = std::bit_cast<uint32_t>(d2);
                        translucent_keys_.push_back((static_cast<uint64_t>(d_bits) << 32) | static_cast<uint64_t>(i));
                    }
                }
            }
        }

        // O(N) 64-bucket logarithmic front-to-back counting sort for opaque sections
        const size_t n_op = visible_unsorted_.size();
        visible_sorted_.resize(n_op);
        if (n_op > 1u) {
            uint32_t counts[64]{};
            for (size_t i = 0; i < n_op; ++i) {
                ++counts[visible_unsorted_[i].bucket];
            }
            uint32_t offset = 0u;
            uint32_t offsets[64];
            for (int b = 0; b < 64; ++b) {
                offsets[b] = offset;
                offset += counts[b];
            }
            for (size_t i = 0; i < n_op; ++i) {
                const SortEntry e = visible_unsorted_[i];
                visible_sorted_[offsets[e.bucket]++] = {e.sec_idx, e.straddle, 0u, 0u};
            }
        } else if (n_op == 1u) {
            visible_sorted_[0] = {visible_unsorted_[0].sec_idx, visible_unsorted_[0].straddle, 0u, 0u};
        }
        if (!translucent_keys_.empty()) {
            std::sort(translucent_keys_.begin(), translucent_keys_.end(), std::greater<uint64_t>());
        }
    } else {
        visible_sorted_.clear();
    }

    const uint32_t op_vis = std::min<uint32_t>(static_cast<uint32_t>(visible_sorted_.size()), max_sections_);
    const uint32_t tr_vis = streaming_pool_
        ? std::min<uint32_t>(static_cast<uint32_t>(translucent_keys_.size()), max_sections_)
        : 0u;

    sky_.begin_frame(view_proj);
    TileMask sky_mask{};
    bool reuse_sky = false;
    sky_tracked_ = sky_reuse_ && fbo_ == 0;
    if (sky_tracked_ && same_view && view_tracked_) {
        sky_.merge(view_tiles_);
        reuse_sky = sky_.stale_tiles(backbuffer_age_, sky_mask);
    } else if (sky_tracked_) {
        mark_frame_.resize(sections_.size(), UINT32_MAX);
        auto mark_section = [&](uint32_t idx) {
            mark_frame_[idx] = frame_index_;
            const SectionRecord& s = sections_[idx];
            const SectionCullHot& c = cull_hot_[idx];
            sky_.mark_section(static_cast<float>(s.origin_x), static_cast<float>(s.origin_y), static_cast<float>(s.origin_z),
                              s.cover, c.bx, c.by, c.bz, c.ex, c.ey, c.ez);
        };
        for (uint32_t i = 0; i < op_vis; ++i) {
            prefetch_section(i + 4u);
            mark_section(visible_sorted_[i].sec_idx);
        }
        for (uint32_t i = 0; i < tr_vis; ++i) {
            const uint32_t idx = static_cast<uint32_t>(translucent_keys_[i] & 0xFFFFFFFFu);
            if (mark_frame_[idx] != frame_index_) mark_section(idx);  // cover boxes include both layers
        }
        view_tiles_ = sky_.touched();
        reuse_sky = sky_.stale_tiles(backbuffer_age_, sky_mask);
    }
    view_tracked_ = sky_tracked_;
    if (reuse_sky) {
        sky_mask |= sky_.touched();
        uint32_t tiles = 0;
        for (uint64_t r : sky_mask.row) tiles += static_cast<uint32_t>(std::popcount(r));
        out.sky_fill = static_cast<float>(tiles) / static_cast<float>(sky_.cols() * sky_.rows());
        gl::glClear(GL_DEPTH_BUFFER_BIT);
    } else {
        gl::glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }
    if (draw_first) {
        draw_first();
        world_gl_bound_ = false;
    }

    auto copy_buckets_masked = [&](const std::vector<GpuQuad>& src_q, const FaceBuckets& b,
                                   uint8_t vis_bmask, GpuQuad* out_ptr, uint32_t& written, uint32_t cap) {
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
            if ((vis_bmask & static_cast<uint8_t>(1u << bk)) == 0u) continue;
            const uint32_t cnt = b.count[bk];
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

    auto compute_bucket_mask = [&](const FaceBuckets& b, bool check_bucket_frustum) -> uint8_t {
        const bool bucket_vis[6] = {
            eye.x > b.plane[0],  // +X
            eye.y > b.plane[2],  // +Y
            eye.z > b.plane[4],  // +Z
            eye.x < b.plane[1],  // -X
            eye.y < b.plane[3],  // -Y
            eye.z < b.plane[5]   // -Z
        };
        uint8_t mask = 0u;
        for (uint32_t bk = 0; bk < 6u; ++bk) {
            if (b.count[bk] == 0u || !bucket_vis[bk]) continue;
            if (check_bucket_frustum) {
                float bmin_x = b.min_x, bmin_y = b.min_y, bmin_z = b.min_z;
                float bmax_x = b.max_x, bmax_y = b.max_y, bmax_z = b.max_z;
                switch (bk) {
                    case 0u: bmin_x = b.plane[0]; break;
                    case 1u: bmin_y = b.plane[2]; break;
                    case 2u: bmin_z = b.plane[4]; break;
                    case 3u: bmax_x = b.plane[1]; break;
                    case 4u: bmax_y = b.plane[3]; break;
                    case 5u: bmax_z = b.plane[5]; break;
                    default: break;
                }
                if (!last_frustum_.aabb_visible(bmin_x, bmin_y, bmin_z, bmax_x, bmax_y, bmax_z)) {
                    continue;
                }
            }
            mask |= static_cast<uint8_t>(1u << bk);
        }
        return mask;
    };

    if (frame_ptr_) {
        if (op_vis > 0u) {
            uint64_t op_key = 0x9E3779B97F4A7C15ULL ^ world_mesh_gen_;
            uint32_t expected_quads = 0u;
            if (same_view) {
                op_key = view_key_;
                expected_quads = view_quads_;
            }
            section_far_.resize(sections_.size(), 0u);
            const float far_in = (simple_dist_ + 4.0f) * (simple_dist_ + 4.0f);
            const float far_out = std::max(simple_dist_ - 4.0f, 0.0f) * std::max(simple_dist_ - 4.0f, 0.0f);
            for (uint32_t i = 0; !same_view && i < op_vis && expected_quads < kMaxFrameQuads; ++i) {
                SortedSection& ss = visible_sorted_[i];
                const SectionRecord& s = sections_[ss.sec_idx];
                ss.far = 0u;
                if (simple_dist_ > 0.0f && !s.far_quads.empty()) {
                    const SectionCullHot& c = cull_hot_[ss.sec_idx];
                    const float dx = c.cx - eye.x, dy = c.cy - eye.y, dz = c.cz - eye.z;
                    const float d2 = dx * dx + dy * dy + dz * dz;
                    uint8_t& level = section_far_[ss.sec_idx];
                    if (d2 > far_in) level = 1u;
                    else if (d2 < far_out) level = 0u;
                    ss.far = level;
                }
                const FaceBuckets& buckets = ss.far ? s.far_buckets : s.op_buckets;
                const uint8_t bmask = compute_bucket_mask(buckets, ss.straddle != 0u);
                ss.vis_bmask = bmask;
                if (bmask == 0u) continue;
                uint32_t sec_q = 0u;
                for (uint32_t bk = 0; bk < 6u; ++bk) {
                    if ((bmask & static_cast<uint8_t>(1u << bk)) != 0u) {
                        sec_q += buckets.count[bk];
                    }
                }
                const uint64_t v = (static_cast<uint64_t>(ss.sec_idx) << 8u) | (static_cast<uint64_t>(ss.far) << 7u) | bmask;
                op_key ^= v;
                op_key *= 0xBF58476D1CE4E5B9ULL;
                op_key ^= (op_key >> 31u);
                expected_quads = std::min(expected_quads + sec_q, kMaxFrameQuads);
            }

            view_key_ = op_key;
            view_quads_ = expected_quads;

            uint32_t draw_slot = op_cache_slot_;
            uint32_t draw_count = 0u;
            if (expected_quads > 0u) {
                const bool cache_hit =
                    (op_cache_count_ == expected_quads &&
                     op_cache_mesh_gen_ == world_mesh_gen_ &&
                     op_cache_key_ == op_key &&
                     op_cache_vis_count_ == op_vis);
                if (cache_hit) {
                    draw_slot = op_cache_slot_;
                    draw_count = op_cache_count_;
                    op_slot_last_frame_[draw_slot] = frame_index_;
                } else {
                    uint32_t next_slot = kOpVboSlots;
                    for (uint32_t cand = 0; cand < kOpVboSlots; ++cand) {
                        if (cand == op_cache_slot_ && op_cache_count_ > 0u) continue;
                        if (op_slot_last_frame_[cand] == UINT32_MAX) {
                            next_slot = cand;
                            break;
                        }
                    }
                    if (next_slot == kOpVboSlots) {
                        uint32_t best_age = 0u;
                        for (uint32_t cand = 0; cand < kOpVboSlots; ++cand) {
                            if (cand == op_cache_slot_ && op_cache_count_ > 0u) continue;
                            const uint32_t age = frame_index_ - op_slot_last_frame_[cand];
                            if (next_slot == kOpVboSlots || age > best_age) {
                                next_slot = cand;
                                best_age = age;
                            }
                        }
                    }
                    if (op_slot_last_frame_[next_slot] != UINT32_MAX) {
                        const uint32_t used_frame = op_slot_last_frame_[next_slot];
                        for (uint32_t k = 0; k < kInFlight; ++k) {
                            if (fences_[k] && fence_frame_[k] == used_frame) {
                                gl::glClientWaitSync(fences_[k], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ULL);
                                gl::glDeleteSync(fences_[k]);
                                fences_[k] = nullptr;
                                fence_frame_[k] = UINT32_MAX;
                            }
                        }
                    }

                    GpuQuad* dst = frame_ptr_ + static_cast<size_t>(next_slot) * kMaxFrameQuads;
                    uint32_t op_written = 0u;
                    for (uint32_t i = 0; i < op_vis && op_written < kMaxFrameQuads; ++i) {
                        const SortedSection ss = visible_sorted_[i];
                        if (ss.vis_bmask == 0u) continue;
                        const SectionRecord& s = sections_[ss.sec_idx];
                        copy_buckets_masked(ss.far ? s.far_quads : s.op_quads, ss.far ? s.far_buckets : s.op_buckets, ss.vis_bmask, dst, op_written, kMaxFrameQuads);
                    }
                    op_cache_slot_ = next_slot;
                    op_cache_count_ = op_written;
                    op_cache_key_ = op_key;
                    op_cache_mesh_gen_ = world_mesh_gen_;
                    op_cache_vis_count_ = op_vis;
                    op_slot_last_frame_[next_slot] = frame_index_;
                    draw_slot = next_slot;
                    draw_count = op_written;
                }
            }

            if (draw_count > 0u) {
                if (!world_gl_bound_) {
                    gl::glBindVertexArray(vao_);
                    gl::glUseProgram(program_);
                    world_gl_bound_ = true;
                }
                gl::glUniformMatrix4fv(u_view_proj_loc_, 1, GL_FALSE, view_proj.m);
                gl::glDrawArraysInstancedBaseInstance(
                    GL_TRIANGLE_STRIP, 0, 4,
                    static_cast<GLsizei>(draw_count),
                    draw_slot * kMaxFrameQuads);
                ++out.draw_calls;
            }
        }

        // After opaque geometry (depth-rejected under it), before anything that blends
        if (reuse_sky) {
            draw_sky_tiles(sky_mask, slot);
            if (verify_sky_ && frame_index_ % 7u == 0u) verify_sky_pixels();
        }

        if (tr_vis > 0u) {
            GpuQuad* tdst = frame_ptr_ + static_cast<size_t>(kTransBaseQuad + slot * kMaxTransQuads);
            uint32_t tr_written = 0u;
            for (uint32_t i = 0; i < tr_vis && tr_written < kMaxTransQuads; ++i) {
                const SectionRecord& s = sections_[static_cast<uint32_t>(translucent_keys_[i] & 0xFFFFFFFFu)];
                const uint8_t bmask = compute_bucket_mask(s.tr_buckets, false);
                if (bmask == 0u) continue;
                copy_buckets_masked(s.tr_quads, s.tr_buckets, bmask, tdst, tr_written, kMaxTransQuads);
            }
            if (tr_written > 0u) {
                if (!world_gl_bound_) {
                    gl::glBindVertexArray(vao_);
                }
                gl::glEnable(GL_BLEND);
                gl::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                gl::glDepthMask(GL_FALSE);
                gl::glUseProgram(translucent_program_);
                gl::glUniformMatrix4fv(tr_u_vp_loc_, 1, GL_FALSE, view_proj.m);
                gl::glDrawArraysInstancedBaseInstance(
                    GL_TRIANGLE_STRIP, 0, 4,
                    static_cast<GLsizei>(tr_written),
                    kTransBaseQuad + slot * kMaxTransQuads);
                ++out.draw_calls;
                gl::glDepthMask(GL_TRUE);
                gl::glDisable(GL_BLEND);
                world_gl_bound_ = false;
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
        world_gl_bound_ = false;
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
    if (fences_[slot]) {
        gl::glDeleteSync(fences_[slot]);
    }
    fences_[slot] = gl::glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    fence_frame_[slot] = frame_index_;
    ++frame_index_;
    if (sky_tracked_) {
        sky_.end_frame();
    } else {
        sky_.end_untracked_frame();
    }
}

RenderFrameMetrics WorldRenderer::render_frame(
    const Vec3& eye, const Mat4& view_proj, bool occlusion_culling, float max_render_dist_blocks) {
    uint64_t t_start = 0;
    RenderFrameMetrics out = begin_world_pass(eye, view_proj, occlusion_culling, &t_start, max_render_dist_blocks);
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
    if (sky_vbo_) {
        if (sky_ptr_) gl::glUnmapNamedBuffer(sky_vbo_);
        gl::glDeleteBuffers(1, &sky_vbo_);
        sky_vbo_ = 0;
        sky_ptr_ = nullptr;
    }
    if (sky_vao_) { gl::glDeleteVertexArrays(1, &sky_vao_); sky_vao_ = 0; }
    if (sky_program_) { gl::glDeleteProgram(sky_program_); sky_program_ = 0; }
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
