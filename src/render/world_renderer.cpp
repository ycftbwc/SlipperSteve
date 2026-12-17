#include "render/world_renderer.hpp"

#include "core/clock.hpp"
#include "render/frustum.hpp"
#include "render/gl_loader.hpp"

#include <algorithm>
#include <bit>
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

layout(location = 0) out vec3 vColor;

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
    vColor = rgba.rgb * kFaceShade[face];
}
)GLSL";

const char* kFragmentShaderSrc = R"GLSL(#version 460 core
layout(location = 0) in vec3 vColor;
layout(location = 0) out vec4 outColor;

void main() {
    outColor = vec4(vColor, 1.0);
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
    return true;
}

bool WorldRenderer::create_render_scale_fbo() {
    destroy_render_scale_fbo();
    if (render_scale_ >= 0.999f) return true;

    fbo_w_ = std::max(1u, static_cast<uint32_t>(static_cast<float>(win_w_) * render_scale_ + 0.5f));
    fbo_h_ = std::max(1u, static_cast<uint32_t>(static_cast<float>(win_h_) * render_scale_ + 0.5f));

    gl::glCreateFramebuffers(1, &fbo_);
    gl::glCreateRenderbuffers(1, &color_rb_);
    gl::glCreateRenderbuffers(1, &depth_rb_);
    gl::glNamedRenderbufferStorage(color_rb_, GL_RGB8, static_cast<GLsizei>(fbo_w_), static_cast<GLsizei>(fbo_h_));
    gl::glNamedRenderbufferStorage(depth_rb_, GL_DEPTH_COMPONENT24, static_cast<GLsizei>(fbo_w_), static_cast<GLsizei>(fbo_h_));
    gl::glNamedFramebufferRenderbuffer(fbo_, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color_rb_);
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
    if (fbo_) {
        gl::glDeleteFramebuffers(1, &fbo_);
        fbo_ = 0;
    }
    if (color_rb_) {
        gl::glDeleteRenderbuffers(1, &color_rb_);
        color_rb_ = 0;
    }
    if (depth_rb_) {
        gl::glDeleteRenderbuffers(1, &depth_rb_);
        depth_rb_ = 0;
    }
    fbo_w_ = 0;
    fbo_h_ = 0;
}

bool WorldRenderer::init(uint32_t win_w, uint32_t win_h, float render_scale, uint32_t max_sections) {
    win_w_ = win_w;
    win_h_ = win_h;
    render_scale_ = render_scale;
    max_sections_ = std::max(64u, max_sections);

    if (!create_shaders()) return false;

    // Static shared EBO for up to 16,384 quads per section (65,536 uint16 indices fit every possible 16^3 section)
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

    // Persistent-coherent indirect command + section origin ring buffers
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

    gl::glGenQueries(kQueryRing, gpu_queries_);

    if (!create_render_scale_fbo()) return false;

    // Reversed-Z [0, 1] + backface culling + clean PvP sky color
    gl::glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    gl::glEnable(GL_DEPTH_TEST);
    gl::glDepthFunc(GL_GREATER);
    gl::glClearDepth(0.0);
    gl::glEnable(GL_CULL_FACE);
    gl::glCullFace(GL_BACK);
    gl::glFrontFace(GL_CCW);
    gl::glClearColor(0.52f, 0.72f, 0.96f, 1.0f);

    visible_keys_.reserve(max_sections_);
    return true;
}

void WorldRenderer::resize(uint32_t win_w, uint32_t win_h) {
    if (win_w == win_w_ && win_h == win_h_) return;
    win_w_ = win_w;
    win_h_ = win_h;
    create_render_scale_fbo();
}

void WorldRenderer::upload_static_world(const std::vector<PackedQuad>& quads, const std::vector<SectionMeshInfo>& sections) {
    sections_ = sections;
    total_quads_ = quads.size();
    visible_keys_.reserve(std::max<size_t>(visible_keys_.capacity(), sections_.size()));

    if (quad_ssbo_) {
        gl::glDeleteBuffers(1, &quad_ssbo_);
        quad_ssbo_ = 0;
    }
    gl::glCreateBuffers(1, &quad_ssbo_);
    const size_t bytes = std::max<size_t>(1, quads.size()) * sizeof(PackedQuad);
    const void* data = quads.empty() ? nullptr : static_cast<const void*>(quads.data());
    gl::glNamedBufferStorage(quad_ssbo_, static_cast<GLsizeiptr>(bytes), data, 0);
}

RenderFrameMetrics WorldRenderer::render_frame(const Vec3& eye, const Mat4& view_proj) {
    const uint64_t t_start = now_ns();
    RenderFrameMetrics out{};

    const uint32_t slot = frame_index_ % kInFlight;
    if (fences_[slot]) {
        gl::glClientWaitSync(fences_[slot], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ULL);
        gl::glDeleteSync(fences_[slot]);
        fences_[slot] = nullptr;
    }

    // Read oldest GPU elapsed timer non-blockingly if available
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
    gl::glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    // CPU frustum cull + front-to-back uint64 key sort (zero allocations)
    visible_keys_.clear();
    if (!sections_.empty() && quad_ssbo_) {
        const Frustum frustum = Frustum::from_view_proj(view_proj);
        const size_t n = sections_.size();
        for (size_t i = 0; i < n; ++i) {
            const SectionMeshInfo& s = sections_[i];
            if (s.quad_count == 0u) continue;
            const float min_x = static_cast<float>(s.origin_x);
            const float min_y = static_cast<float>(s.origin_y);
            const float min_z = static_cast<float>(s.origin_z);
            if (!frustum.aabb_visible(min_x, min_y, min_z, min_x + 16.0f, min_y + 16.0f, min_z + 16.0f)) {
                continue;
            }
            const float dx = (min_x + 8.0f) - eye.x;
            const float dy = (min_y + 8.0f) - eye.y;
            const float dz = (min_z + 8.0f) - eye.z;
            const float dist2 = dx * dx + dy * dy + dz * dz;
            const uint32_t d_bits = std::bit_cast<uint32_t>(dist2);
            visible_keys_.push_back((static_cast<uint64_t>(d_bits) << 32) | static_cast<uint64_t>(i));
        }
        std::sort(visible_keys_.begin(), visible_keys_.end());
    }

    const uint32_t vis_count = std::min<uint32_t>(static_cast<uint32_t>(visible_keys_.size()), max_sections_);
    if (vis_count > 0u) {
        DrawElementsIndirectCommand* cmds = indirect_ptr_[slot];
        SectionOriginGPU* origs = origin_ptr_[slot];
        for (uint32_t i = 0; i < vis_count; ++i) {
            const uint32_t sidx = static_cast<uint32_t>(visible_keys_[i] & 0xFFFFFFFFu);
            const SectionMeshInfo& s = sections_[sidx];
            cmds[i].count = s.quad_count * 6u;
            cmds[i].instanceCount = 1u;
            cmds[i].firstIndex = 0u;
            cmds[i].baseVertex = 0;
            cmds[i].baseInstance = s.first_quad;

            origs[i].x = s.origin_x;
            origs[i].y = s.origin_y;
            origs[i].z = s.origin_z;
            origs[i].pad = 0;
        }

        gl::glUseProgram(program_);
        gl::glUniformMatrix4fv(u_view_proj_loc_, 1, GL_FALSE, view_proj.m);
        gl::glBindVertexArray(vao_);
        gl::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, quad_ssbo_);
        gl::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, origin_buf_[slot]);
        gl::glBindBuffer(GL_DRAW_INDIRECT_BUFFER, indirect_buf_[slot]);
        gl::glMultiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_SHORT, nullptr,
                                         static_cast<GLsizei>(vis_count), 0);
        out.draw_calls = 1u;
    }

    if (use_fbo) {
        gl::glBlitNamedFramebuffer(fbo_, 0,
                                   0, 0, static_cast<GLint>(fbo_w_), static_cast<GLint>(fbo_h_),
                                   0, 0, static_cast<GLint>(win_w_), static_cast<GLint>(win_h_),
                                   GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }

    gl::glEndQuery(GL_TIME_ELAPSED);
    fences_[slot] = gl::glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);

    out.visible_sections = vis_count;
    out.cpu_submit_ns = now_ns() - t_start;
    ++frame_index_;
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
    }
    if (gpu_queries_[0]) {
        gl::glDeleteQueries(kQueryRing, gpu_queries_);
        std::memset(gpu_queries_, 0, sizeof(gpu_queries_));
    }
    if (quad_ssbo_) {
        gl::glDeleteBuffers(1, &quad_ssbo_);
        quad_ssbo_ = 0;
    }
    if (ebo_) {
        gl::glDeleteBuffers(1, &ebo_);
        ebo_ = 0;
    }
    if (vao_) {
        gl::glDeleteVertexArrays(1, &vao_);
        vao_ = 0;
    }
    if (program_) {
        gl::glDeleteProgram(program_);
        program_ = 0;
    }
}

}  // namespace ss
