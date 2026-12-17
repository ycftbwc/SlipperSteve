#include "render/world_renderer.hpp"

#include "core/clock.hpp"
#include "render/frustum.hpp"
#include "render/gl_loader.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ss {

namespace {

const char* kVertexShaderSrc = R"GLSL(#version 460 core
layout(std430, binding = 0) readonly buffer QuadBuffer {
    uvec2 quads[];
};
layout(std430, binding = 1) readonly buffer OriginBuffer {
    ivec4 origins[];
};

uniform mat4 uViewProj;

layout(location = 0) out vec4 vColor;

const vec3 kFaceOffset[6] = vec3[6](
    vec3(1.0, 0.0, 0.0), // +X
    vec3(0.0, 0.0, 0.0), // -X
    vec3(0.0, 1.0, 0.0), // +Y
    vec3(0.0, 0.0, 0.0), // -Y
    vec3(0.0, 0.0, 1.0), // +Z
    vec3(0.0, 0.0, 0.0)  // -Z
);

const vec3 kFaceAxisU[6] = vec3[6](
    vec3(0.0, 1.0, 0.0), // +X: u=+Y
    vec3(0.0, 0.0, 1.0), // -X: u=+Z
    vec3(0.0, 0.0, 1.0), // +Y: u=+Z
    vec3(1.0, 0.0, 0.0), // -Y: u=+X
    vec3(1.0, 0.0, 0.0), // +Z: u=+X
    vec3(0.0, 1.0, 0.0)  // -Z: u=+Y
);

const vec3 kFaceAxisV[6] = vec3[6](
    vec3(0.0, 0.0, 1.0), // +X: v=+Z
    vec3(0.0, 1.0, 0.0), // -X: v=+Y
    vec3(1.0, 0.0, 0.0), // +Y: v=+X
    vec3(0.0, 0.0, 1.0), // -Y: v=+Z
    vec3(0.0, 1.0, 0.0), // +Z: v=+Y
    vec3(1.0, 0.0, 0.0)  // -Z: v=+X
);

const float kFaceShade[6] = float[6](
    0.68, // +X
    0.68, // -X
    1.00, // +Y
    0.50, // -Y
    0.82, // +Z
    0.82  // -Z
);

void main() {
    uint quadIdx = uint(gl_BaseInstance) + (uint(gl_VertexID) >> 2u);
    uint corner = uint(gl_VertexID) & 3u;

    uvec2 q = quads[quadIdx];
    uint w0 = q.x;
    vec3 base = vec3(
        float(w0 & 15u),
        float((w0 >> 4u) & 15u),
        float((w0 >> 8u) & 15u));
    float w = float(((w0 >> 12u) & 15u) + 1u);
    float h = float(((w0 >> 16u) & 15u) + 1u);
    uint face = min((w0 >> 20u) & 7u, 5u);

    float cu = ((corner == 1u) || (corner == 2u)) ? w : 0.0;
    float cv = (corner >= 2u) ? h : 0.0;

    vec3 localPos = base + kFaceOffset[face] + kFaceAxisU[face] * cu + kFaceAxisV[face] * cv;

    ivec3 secOrigin = origins[gl_DrawID].xyz;
    gl_Position = uViewProj * vec4(vec3(secOrigin) + localPos, 1.0);

    vec4 rgba = unpackUnorm4x8(q.y);
    vColor = vec4(rgba.rgb * kFaceShade[face], rgba.a);
}
)GLSL";

const char* kFragmentShaderSrc = R"GLSL(#version 460 core
layout(location = 0) in vec4 vColor;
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
    outColor = vec4(texture(uSceneTex, vUV).rgb, 1.0);
}
)GLSL";

GLuint compile_shader(GLenum type, const char* src) {
    GLuint sh = gl::glCreateShader(type);
    gl::glShaderSource(sh, 1, &src, nullptr);
    gl::glCompileShader(sh);
    GLint ok = 0;
    gl::glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024]{};
        gl::glGetShaderInfoLog(sh, sizeof(log), nullptr, log);
        std::fprintf(stderr, "Shader compile error: %s\n", log);
        gl::glDeleteShader(sh);
        return 0;
    }
    return sh;
}

constexpr int kDirDx[6] = {1, -1, 0, 0, 0, 0};
constexpr int kDirDy[6] = {0, 0, 1, -1, 0, 0};
constexpr int kDirDz[6] = {0, 0, 0, 0, 1, -1};

}  // namespace

WorldRenderer::~WorldRenderer() {
    destroy();
}

bool WorldRenderer::create_shaders() {
    GLuint vs = compile_shader(GL_VERTEX_SHADER, kVertexShaderSrc);
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, kFragmentShaderSrc);
    if (!vs || !fs) {
        if (vs) gl::glDeleteShader(vs);
        if (fs) gl::glDeleteShader(fs);
        return false;
    }
    program_ = gl::glCreateProgram();
    gl::glAttachShader(program_, vs);
    gl::glAttachShader(program_, fs);
    gl::glLinkProgram(program_);
    gl::glDeleteShader(vs);
    gl::glDeleteShader(fs);

    GLint ok = 0;
    gl::glGetProgramiv(program_, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024]{};
        gl::glGetProgramInfoLog(program_, sizeof(log), nullptr, log);
        std::fprintf(stderr, "Program link error: %s\n", log);
        gl::glDeleteProgram(program_);
        program_ = 0;
        return false;
    }
    u_view_proj_loc_ = gl::glGetUniformLocation(program_, "uViewProj");

    GLuint bvs = compile_shader(GL_VERTEX_SHADER, kBlitVertexShaderSrc);
    GLuint bfs = compile_shader(GL_FRAGMENT_SHADER, kBlitFragmentShaderSrc);
    if (!bvs || !bfs) {
        if (bvs) gl::glDeleteShader(bvs);
        if (bfs) gl::glDeleteShader(bfs);
        gl::glDeleteProgram(program_);
        program_ = 0;
        return false;
    }
    blit_program_ = gl::glCreateProgram();
    gl::glAttachShader(blit_program_, bvs);
    gl::glAttachShader(blit_program_, bfs);
    gl::glLinkProgram(blit_program_);
    gl::glDeleteShader(bvs);
    gl::glDeleteShader(bfs);
    ok = 0;
    gl::glGetProgramiv(blit_program_, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024]{};
        gl::glGetProgramInfoLog(blit_program_, sizeof(log), nullptr, log);
        std::fprintf(stderr, "Blit program link error: %s\n", log);
        gl::glDeleteProgram(blit_program_);
        blit_program_ = 0;
        gl::glDeleteProgram(program_);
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

    std::vector<uint16_t> indices(kMaxQuadsPerSection * 6u);
    for (uint32_t i = 0; i < kMaxQuadsPerSection; ++i) {
        const uint16_t v = static_cast<uint16_t>(i * 4u);
        indices[i * 6u + 0u] = v + 0u;
        indices[i * 6u + 1u] = v + 1u;
        indices[i * 6u + 2u] = v + 2u;
        indices[i * 6u + 3u] = v + 0u;
        indices[i * 6u + 4u] = v + 2u;
        indices[i * 6u + 5u] = v + 3u;
    }

    gl::glCreateVertexArrays(1, &vao_);
    gl::glCreateBuffers(1, &ebo_);
    gl::glNamedBufferStorage(ebo_, static_cast<GLsizeiptr>(indices.size() * sizeof(uint16_t)), indices.data(), 0);
    gl::glVertexArrayElementBuffer(vao_, ebo_);

    // Note: *2 capacity in indirect/origin buffers handles opaque + translucent sub-draws cleanly if needed
    const GLbitfield map_flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    const GLsizeiptr indirect_bytes = static_cast<GLsizeiptr>(max_sections_) * sizeof(DrawElementsIndirectCommand);
    const GLsizeiptr origin_bytes = static_cast<GLsizeiptr>(max_sections_) * sizeof(SectionOriginGPU);

    for (uint32_t i = 0; i < kInFlight; ++i) {
        gl::glCreateBuffers(1, &indirect_buf_[i]);
        gl::glNamedBufferStorage(indirect_buf_[i], indirect_bytes, nullptr, map_flags);
        indirect_ptr_[i] = static_cast<DrawElementsIndirectCommand*>(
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
        for (uint32_t i = 0; i < kInFlight; ++i) {
            gl::glCreateBuffers(1, &tr_indirect_buf_[i]);
            gl::glNamedBufferStorage(tr_indirect_buf_[i], indirect_bytes, nullptr, map_flags);
            tr_indirect_ptr_[i] = static_cast<DrawElementsIndirectCommand*>(
                gl::glMapNamedBufferRange(tr_indirect_buf_[i], 0, indirect_bytes, map_flags));

            gl::glCreateBuffers(1, &tr_origin_buf_[i]);
            gl::glNamedBufferStorage(tr_origin_buf_[i], origin_bytes, nullptr, map_flags);
            tr_origin_ptr_[i] = static_cast<SectionOriginGPU*>(
                gl::glMapNamedBufferRange(tr_origin_buf_[i], 0, origin_bytes, map_flags));

            if (!tr_indirect_ptr_[i] || !tr_origin_ptr_[i]) {
                std::fprintf(stderr, "glMapNamedBufferRange (translucent) failed\n");
                return false;
            }
        }
        quad_pool_.reset(3145728u);  // 24 MiB pre-allocated GPU quad SSBO
        gl::glCreateBuffers(1, &quad_ssbo_);
        gl::glNamedBufferStorage(
            quad_ssbo_,
            static_cast<GLsizeiptr>(quad_pool_.capacity()) * sizeof(PackedQuad),
            nullptr,
            GL_DYNAMIC_STORAGE_BIT);
    }

    gl::glGenQueries(kQueryRing, gpu_queries_);
    if (!create_render_scale_fbo()) return false;

    gl::glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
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
    return true;
}

void WorldRenderer::resize(uint32_t win_w, uint32_t win_h) {
    if (win_w == win_w_ && win_h == win_h_) return;
    win_w_ = win_w;
    win_h_ = win_h;
    create_render_scale_fbo();
}

void WorldRenderer::upload_static_world(const std::vector<PackedQuad>& quads, const std::vector<SectionMeshInfo>& sections) {
    sections_.clear();
    section_map_.clear();
    free_section_slots_.clear();
    active_sections_ = 0;
    total_quads_ = quads.size();

    sections_.resize(sections.size());
    for (size_t i = 0; i < sections.size(); ++i) {
        SectionRecord& r = sections_[i];
        r.origin_x = sections[i].origin_x;
        r.origin_y = sections[i].origin_y;
        r.origin_z = sections[i].origin_z;
        r.key = {r.origin_x >> 4, r.origin_y >> 4, r.origin_z >> 4};
        r.opaque_first_quad = sections[i].first_quad;
        r.opaque_quad_count = sections[i].quad_count;
        r.active = (sections[i].quad_count > 0u);
        if (r.active) ++active_sections_;
    }

    if (quad_ssbo_) {
        gl::glDeleteBuffers(1, &quad_ssbo_);
        quad_ssbo_ = 0;
    }
    gl::glCreateBuffers(1, &quad_ssbo_);
    const size_t bytes = std::max<size_t>(1, quads.size()) * sizeof(PackedQuad);
    const void* data = quads.empty() ? nullptr : static_cast<const void*>(quads.data());
    gl::glNamedBufferStorage(quad_ssbo_, static_cast<GLsizeiptr>(bytes), data, 0);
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
    }

    SectionRecord& r = sections_[slot];
    r = SectionRecord{};
    r.key = key;
    r.origin_x = key.cx * 16;
    r.origin_y = key.sy * 16;
    r.origin_z = key.cz * 16;
    r.active = true;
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
            gl::glNamedBufferSubData(
                quad_ssbo_,
                static_cast<GLintptr>(a.offset) * sizeof(PackedQuad),
                static_cast<GLsizeiptr>(op_cnt) * sizeof(PackedQuad),
                opaque_quads.data());
            r.opaque_alloc = a;
            r.opaque_first_quad = a.offset;
            r.opaque_quad_count = op_cnt;
        } else {
            r.opaque_first_quad = 0u;
            r.opaque_quad_count = 0u;
        }
    } else {
        r.opaque_first_quad = 0u;
        r.opaque_quad_count = 0u;
    }

    const uint32_t tr_cnt = std::min<uint32_t>(static_cast<uint32_t>(translucent_quads.size()), kMaxQuadsPerSection);
    if (tr_cnt > 0u) {
        QuadAlloc a = quad_pool_.alloc(tr_cnt);
        if (a.valid()) {
            gl::glNamedBufferSubData(
                quad_ssbo_,
                static_cast<GLintptr>(a.offset) * sizeof(PackedQuad),
                static_cast<GLsizeiptr>(tr_cnt) * sizeof(PackedQuad),
                translucent_quads.data());
            r.translucent_alloc = a;
            r.translucent_first_quad = a.offset;
            r.translucent_quad_count = tr_cnt;
        } else {
            r.translucent_first_quad = 0u;
            r.translucent_quad_count = 0u;
        }
    } else {
        r.translucent_first_quad = 0u;
        r.translucent_quad_count = 0u;
    }

    total_quads_ += (r.opaque_quad_count + r.translucent_quad_count);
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
    r.translucent_quad_count = 0;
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
    free_section_slots_.clear();
    section_map_.clear();
    active_sections_ = 0;
    total_quads_ = 0;
    if (streaming_pool_) {
        quad_pool_.reset();
    }
}

RenderFrameMetrics WorldRenderer::begin_world_pass(const Vec3& eye, const Mat4& view_proj, bool occlusion_culling, uint64_t* out_t_start) {
    const uint64_t t_start = now_ns();
    if (out_t_start) *out_t_start = t_start;
    RenderFrameMetrics out{};

    const uint32_t slot = frame_index_ % kInFlight;
    if (fences_[slot]) {
        gl::glClientWaitSync(fences_[slot], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ULL);
        gl::glDeleteSync(fences_[slot]);
        fences_[slot] = nullptr;
    }

    if (streaming_pool_ && !deferred_frees_.empty()) {
        retire_deferred_frees();
    }

    const uint32_t read_q = (frame_index_ + 1u) % kQueryRing;
    if (query_issued_[read_q]) {
        GLint avail = 0;
        gl::glGetQueryObjectiv(gpu_queries_[read_q], GL_QUERY_RESULT_AVAILABLE, &avail);
        if (avail) {
            GLuint64 ns = 0;
            gl::glGetQueryObjectui64v(gpu_queries_[read_q], GL_QUERY_RESULT, &ns);
            out.gpu_elapsed_ns = ns;
            query_issued_[read_q] = false;
        }
    }

    const uint32_t write_q = frame_index_ % kQueryRing;
    gl::glBeginQuery(GL_TIME_ELAPSED, gpu_queries_[write_q]);
    query_issued_[write_q] = true;

    const bool use_fbo = (fbo_ != 0);
    gl::glBindFramebuffer(GL_FRAMEBUFFER, use_fbo ? fbo_ : 0);
    gl::glViewport(0, 0, static_cast<GLsizei>(use_fbo ? fbo_w_ : win_w_),
                   static_cast<GLsizei>(use_fbo ? fbo_h_ : win_h_));
    gl::glEnable(GL_DEPTH_TEST);
    gl::glDepthMask(GL_TRUE);
    gl::glDepthFunc(GL_GREATER);
    gl::glEnable(GL_CULL_FACE);
    gl::glDisable(GL_BLEND);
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

                    if (s.opaque_quad_count > 0u || s.translucent_quad_count > 0u) {
                        const float dx = (static_cast<float>(s.origin_x) + 8.0f) - eye.x;
                        const float dy = (static_cast<float>(s.origin_y) + 8.0f) - eye.y;
                        const float dz = (static_cast<float>(s.origin_z) + 8.0f) - eye.z;
                        const uint32_t d_bits = std::bit_cast<uint32_t>(dx * dx + dy * dy + dz * dz);
                        if (s.opaque_quad_count > 0u) {
                            visible_keys_.push_back((static_cast<uint64_t>(d_bits) << 32) | cur.sec_idx);
                        }
                        if (s.translucent_quad_count > 0u) {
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
                        if (!frustum.aabb_visible(mx, my, mz, mx + 16.0f, my + 16.0f, mz + 16.0f)) {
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
            const size_t n = sections_.size();
            for (size_t i = 0; i < n; ++i) {
                const SectionRecord& s = sections_[i];
                if (!s.active || (s.opaque_quad_count == 0u && s.translucent_quad_count == 0u)) continue;
                const float min_x = static_cast<float>(s.origin_x);
                const float min_y = static_cast<float>(s.origin_y);
                const float min_z = static_cast<float>(s.origin_z);
                if (!frustum.aabb_visible(min_x, min_y, min_z, min_x + 16.0f, min_y + 16.0f, min_z + 16.0f)) {
                    continue;
                }
                const float dx = (min_x + 8.0f) - eye.x;
                const float dy = (min_y + 8.0f) - eye.y;
                const float dz = (min_z + 8.0f) - eye.z;
                const uint32_t d_bits = std::bit_cast<uint32_t>(dx * dx + dy * dy + dz * dz);
                if (s.opaque_quad_count > 0u) {
                    visible_keys_.push_back((static_cast<uint64_t>(d_bits) << 32) | static_cast<uint64_t>(i));
                }
                if (s.translucent_quad_count > 0u) {
                    translucent_keys_.push_back((static_cast<uint64_t>(d_bits) << 32) | static_cast<uint64_t>(i));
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

    if (op_vis > 0u || tr_vis > 0u) {
        gl::glUseProgram(program_);
        gl::glUniformMatrix4fv(u_view_proj_loc_, 1, GL_FALSE, view_proj.m);
        gl::glBindVertexArray(vao_);
        gl::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, quad_ssbo_);

        if (op_vis > 0u) {
            DrawElementsIndirectCommand* cmds = indirect_ptr_[slot];
            SectionOriginGPU* origs = origin_ptr_[slot];
            for (uint32_t i = 0; i < op_vis; ++i) {
                const SectionRecord& s = sections_[static_cast<uint32_t>(visible_keys_[i] & 0xFFFFFFFFu)];
                cmds[i] = {s.opaque_quad_count * 6u, 1u, 0u, 0, s.opaque_first_quad};
                origs[i] = {s.origin_x, s.origin_y, s.origin_z, 0};
            }
            gl::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, origin_buf_[slot]);
            gl::glBindBuffer(GL_DRAW_INDIRECT_BUFFER, indirect_buf_[slot]);
            gl::glMultiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_SHORT, nullptr,
                                             static_cast<GLsizei>(op_vis), 0);
            ++out.draw_calls;
        }

        if (tr_vis > 0u) {
            DrawElementsIndirectCommand* tcmds = tr_indirect_ptr_[slot];
            SectionOriginGPU* torigs = tr_origin_ptr_[slot];
            for (uint32_t i = 0; i < tr_vis; ++i) {
                const SectionRecord& s = sections_[static_cast<uint32_t>(translucent_keys_[i] & 0xFFFFFFFFu)];
                tcmds[i] = {s.translucent_quad_count * 6u, 1u, 0u, 0, s.translucent_first_quad};
                torigs[i] = {s.origin_x, s.origin_y, s.origin_z, 0};
            }
            gl::glEnable(GL_BLEND);
            gl::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            gl::glDepthMask(GL_FALSE);
            gl::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, tr_origin_buf_[slot]);
            gl::glBindBuffer(GL_DRAW_INDIRECT_BUFFER, tr_indirect_buf_[slot]);
            gl::glMultiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_SHORT, nullptr,
                                             static_cast<GLsizei>(tr_vis), 0);
            ++out.draw_calls;
            gl::glDepthMask(GL_TRUE);
            gl::glDisable(GL_BLEND);
        }
    }

    out.visible_sections = op_vis + tr_vis;
    return out;
}

void WorldRenderer::end_world_pass(RenderFrameMetrics& metrics, uint64_t t_start) {
    if (fbo_ != 0 && color_tex_ != 0 && blit_program_ != 0) {
        gl::glBindFramebuffer(GL_FRAMEBUFFER, 0);
        gl::glViewport(0, 0, static_cast<GLsizei>(win_w_), static_cast<GLsizei>(win_h_));
        gl::glDisable(GL_DEPTH_TEST);
        gl::glDisable(GL_CULL_FACE);
        gl::glDisable(GL_BLEND);
        gl::glUseProgram(blit_program_);
        gl::glBindVertexArray(vao_);
        gl::glBindTextureUnit(0, color_tex_);
        gl::glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 1);
        gl::glEnable(GL_CULL_FACE);
        gl::glEnable(GL_DEPTH_TEST);
    }

    gl::glEndQuery(GL_TIME_ELAPSED);
    const uint32_t slot = frame_index_ % kInFlight;
    fences_[slot] = gl::glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);

    metrics.cpu_submit_ns = now_ns() - t_start;
    ++frame_index_;
}

RenderFrameMetrics WorldRenderer::render_frame(const Vec3& eye, const Mat4& view_proj, bool occlusion_culling) {
    uint64_t t_start = 0;
    RenderFrameMetrics out = begin_world_pass(eye, view_proj, occlusion_culling, &t_start);
    end_world_pass(out, t_start);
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
    if (gpu_queries_[0]) {
        gl::glDeleteQueries(kQueryRing, gpu_queries_);
        std::memset(gpu_queries_, 0, sizeof(gpu_queries_));
    }
    if (quad_ssbo_) { gl::glDeleteBuffers(1, &quad_ssbo_); quad_ssbo_ = 0; }
    if (ebo_) { gl::glDeleteBuffers(1, &ebo_); ebo_ = 0; }
    if (vao_) { gl::glDeleteVertexArrays(1, &vao_); vao_ = 0; }
    if (blit_program_) { gl::glDeleteProgram(blit_program_); blit_program_ = 0; }
    if (program_) { gl::glDeleteProgram(program_); program_ = 0; }
}

}  // namespace ss
