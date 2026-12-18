#include "render/entity_renderer.hpp"
#include "game/inventory.hpp"
#include "render/gl_loader.hpp"
#include "render/shader_cache.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ss {

namespace {

constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;

const char* kEntityVS = R"GLSL(
#version 460 core
struct EntityBox {
    vec4 pos_yaw;
    vec4 scale_shape;
    vec4 rgba;
    vec4 fx;
};
layout(std430, binding = 3) readonly buffer EntityBuf {
    EntityBox boxes[];
};
uniform mat4 uViewProj;

layout(location = 0) out vec3 vNormal;
layout(location = 1) out vec3 vLocalPos;
layout(location = 2) out vec4 vColor;
layout(location = 3) out float vHurt;
layout(location = 4) out float vShape;

const vec3 kCubePos[36] = vec3[36](
    // +Z
    vec3(-0.5,-0.5, 0.5), vec3( 0.5,-0.5, 0.5), vec3( 0.5, 0.5, 0.5),
    vec3(-0.5,-0.5, 0.5), vec3( 0.5, 0.5, 0.5), vec3(-0.5, 0.5, 0.5),
    // -Z
    vec3( 0.5,-0.5,-0.5), vec3(-0.5,-0.5,-0.5), vec3(-0.5, 0.5,-0.5),
    vec3( 0.5,-0.5,-0.5), vec3(-0.5, 0.5,-0.5), vec3( 0.5, 0.5,-0.5),
    // +X
    vec3( 0.5,-0.5, 0.5), vec3( 0.5,-0.5,-0.5), vec3( 0.5, 0.5,-0.5),
    vec3( 0.5,-0.5, 0.5), vec3( 0.5, 0.5,-0.5), vec3( 0.5, 0.5, 0.5),
    // -X
    vec3(-0.5,-0.5,-0.5), vec3(-0.5,-0.5, 0.5), vec3(-0.5, 0.5, 0.5),
    vec3(-0.5,-0.5,-0.5), vec3(-0.5, 0.5, 0.5), vec3(-0.5, 0.5,-0.5),
    // +Y
    vec3(-0.5, 0.5, 0.5), vec3( 0.5, 0.5, 0.5), vec3( 0.5, 0.5,-0.5),
    vec3(-0.5, 0.5, 0.5), vec3( 0.5, 0.5,-0.5), vec3(-0.5, 0.5,-0.5),
    // -Y
    vec3(-0.5,-0.5,-0.5), vec3( 0.5,-0.5,-0.5), vec3( 0.5,-0.5, 0.5),
    vec3(-0.5,-0.5,-0.5), vec3( 0.5,-0.5, 0.5), vec3(-0.5,-0.5, 0.5)
);

const vec3 kCubeNorm[6] = vec3[6](
    vec3( 0, 0, 1), vec3( 0, 0,-1),
    vec3( 1, 0, 0), vec3(-1, 0, 0),
    vec3( 0, 1, 0), vec3( 0,-1, 0)
);

void main() {
    EntityBox b = boxes[gl_InstanceID];
    int vid = gl_VertexID;
    vec3 lp = kCubePos[vid];
    vec3 ln = kCubeNorm[vid / 6];

    vec3 scaled = lp * b.scale_shape.xyz;
    float c = cos(b.pos_yaw.w);
    float s = sin(b.pos_yaw.w);
    vec3 wp = vec3(
        scaled.x * c - scaled.z * s,
        scaled.y,
        scaled.x * s + scaled.z * c
    ) + b.pos_yaw.xyz;

    vNormal = vec3(ln.x * c - ln.z * s, ln.y, ln.x * s + ln.z * c);
    vLocalPos = lp;
    vColor = b.rgba;
    vHurt = b.fx.x;
    vShape = b.scale_shape.w;
    gl_Position = uViewProj * vec4(wp, 1.0);
}
)GLSL";

const char* kEntityFS = R"GLSL(
#version 460 core
layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec3 vLocalPos;
layout(location = 2) in vec4 vColor;
layout(location = 3) in float vHurt;
layout(location = 4) in float vShape;
out vec4 fragColor;

void main() {
    vec3 n = normalize(vNormal);
    float dir_light = 0.72 + 0.28 * max(dot(n, normalize(vec3(0.4, 1.0, 0.3))), 0.0);
    vec3 col = vColor.rgb * dir_light;
    if (vShape > 0.5) {
        // Minimalist Blobbies capsule bevel & soft edge contour
        float edge = max(max(abs(vLocalPos.x), abs(vLocalPos.y)), abs(vLocalPos.z));
        float pill = 1.0 - smoothstep(0.32, 0.50, edge) * 0.20;
        col *= pill;
    }
    col = mix(col, vec3(1.0, 0.16, 0.16), clamp(vHurt, 0.0, 1.0) * 0.70);
    fragColor = vec4(col, vColor.a);
}
)GLSL";

void unpack_rgba_f(uint32_t rgba, float& r, float& g, float& b, float& a) {
    r = static_cast<float>((rgba >> 16) & 0xFFu) / 255.0f;
    g = static_cast<float>((rgba >> 8) & 0xFFu) / 255.0f;
    b = static_cast<float>(rgba & 0xFFu) / 255.0f;
    a = static_cast<float>((rgba >> 24) & 0xFFu) / 255.0f;
}

}  // namespace

EntityRenderer::~EntityRenderer() {
    destroy();
}

bool EntityRenderer::init() {
    program_ = gl::build_or_load_cached_program("entity", kEntityVS, kEntityFS);
    if (!program_) return false;
    u_view_proj_loc_ = gl::glGetUniformLocation(program_, "uViewProj");
    gl::glCreateVertexArrays(1, &vao_);

    const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    const GLsizeiptr bytes = static_cast<GLsizeiptr>(kMaxBoxes * sizeof(EntityBoxGPU));
    for (uint32_t i = 0; i < kInFlight; ++i) {
        gl::glCreateBuffers(1, &ssbo_[i]);
        gl::glNamedBufferStorage(ssbo_[i], bytes, nullptr, flags);
        ssbo_ptr_[i] = static_cast<EntityBoxGPU*>(gl::glMapNamedBufferRange(ssbo_[i], 0, bytes, flags));
        if (!ssbo_ptr_[i]) return false;
    }
    boxes_.reserve(256);
    return true;
}

void EntityRenderer::destroy() {
    for (uint32_t i = 0; i < kInFlight; ++i) {
        if (fences_[i]) {
            gl::glDeleteSync(fences_[i]);
            fences_[i] = nullptr;
        }
        if (ssbo_[i]) {
            if (ssbo_ptr_[i]) gl::glUnmapNamedBuffer(ssbo_[i]);
            gl::glDeleteBuffers(1, &ssbo_[i]);
            ssbo_[i] = 0;
            ssbo_ptr_[i] = nullptr;
        }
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

void EntityRenderer::render(
    const Mat4& view_proj, const EntityManager& entities,
    double alpha, bool blobbies, int32_t self_eid) {
    boxes_.clear();
    last_box_count_ = 0;

    const float shape_v = blobbies ? 1.0f : 0.0f;

    for (const auto& [eid, e] : entities.entities) {
        if (eid == self_eid) continue;
        if (e.dead || e.spectator) continue;
        if (e.invisible && (e.kind != Entity::Kind::PLAYER || e.equipment_id[0] <= 0)) continue;
        if (boxes_.size() + 6u >= kMaxBoxes) break;

        const Vec3 p = e.interpolated_pos(alpha);
        const float hurt = std::clamp(static_cast<float>(e.hurt_ticks) / 10.0f, 0.0f, 1.0f);
        const float yaw_rad = e.interpolated_yaw(alpha) * kDegToRad;
        const float head_rad = e.interpolated_head_yaw(alpha) * kDegToRad;

        if (e.kind == Entity::Kind::PLAYER) {
            if (!e.invisible) {
                float br = 0.28f, bg = 0.62f, bb = 0.88f, ba = 1.0f;
                if (e.team_rgba != 0) {
                    unpack_rgba_f(e.team_rgba, br, bg, bb, ba);
                } else if (e.equipment_id[3] > 0) {
                    unpack_rgba_f(item_meta_for(e.equipment_id[3], 0).rgba, br, bg, bb, ba);
                }
                if (e.sneaking) {
                    br *= 0.78f;
                    bg *= 0.78f;
                    bb *= 0.78f;
                }
                // Exact 0.60 x 1.80 x 0.60 axis-aligned 1.8.9 hitbox (never shrinks on sneak)
                boxes_.push_back({p.x, p.y + 0.675f, p.z, 0.0f,
                                  0.60f, 1.35f, 0.60f, shape_v,
                                  br, bg, bb, 1.0f, hurt, 0, 0, 0});
                boxes_.push_back({p.x, p.y + 1.575f, p.z, 0.0f,
                                  0.60f, 0.45f, 0.60f, shape_v,
                                  0.94f, 0.80f, 0.68f, 1.0f, hurt, 0, 0, 0});
                // Directional eye/visor bar at exact 1.8.9 eye height (1.54 sneaking, 1.62 standing)
                const float eye_y = p.y + (e.sneaking ? 1.54f : 1.62f);
                const float vx = p.x - std::sin(head_rad) * 0.305f;
                const float vz = p.z + std::cos(head_rad) * 0.305f;
                boxes_.push_back({vx, eye_y, vz, head_rad,
                                  0.36f, 0.08f, 0.04f, 0.0f,
                                  0.12f, 0.14f, 0.18f, 1.0f, hurt, 0, 0, 0});
            }
            // Held weapon/block box with attack swing pitch (still visible when invisible)
            if (e.equipment_id[0] > 0) {
                const ItemMeta im = item_meta_for(e.equipment_id[0], 0);
                float ir = 1.0f, ig = 1.0f, ib = 1.0f, ia = 1.0f;
                unpack_rgba_f(im.rgba, ir, ig, ib, ia);
                const float swing = (e.swing_ticks > 0) ? (0.35f * static_cast<float>(e.swing_ticks) / 6.0f) : 0.0f;
                const float hx = p.x - std::cos(yaw_rad) * 0.35f - std::sin(yaw_rad) * (0.24f + swing);
                const float hz = p.z - std::sin(yaw_rad) * 0.35f + std::cos(yaw_rad) * (0.24f + swing);
                boxes_.push_back({hx, p.y + 0.90f - swing * 0.35f, hz, yaw_rad,
                                  0.10f, 0.10f, 0.44f, 0.0f,
                                  ir, ig, ib, 1.0f, hurt, 0, 0, 0});
            }
        } else if (e.kind == Entity::Kind::MOB) {
            float mr = 0.42f, mg = 0.72f, mb = 0.36f;
            if (e.mob_type == 50) { mr = 0.22f; mg = 0.75f; mb = 0.22f; }       // Creeper
            else if (e.mob_type == 51) { mr = 0.82f; mg = 0.82f; mb = 0.82f; }  // Skeleton
            else if (e.mob_type == 58) { mr = 0.14f; mg = 0.10f; mb = 0.18f; }  // Enderman
            else if (e.mob_type == 120) { mr = 0.65f; mg = 0.46f; mb = 0.32f; } // Villager
            boxes_.push_back({p.x, p.y + e.height * 0.5f, p.z, 0.0f,
                              e.half_width * 2.0f, e.height, e.half_width * 2.0f, shape_v,
                              mr, mg, mb, 1.0f, hurt, 0, 0, 0});
        } else if (e.kind == Entity::Kind::ITEM || e.kind == Entity::Kind::PROJECTILE) {
            const bool is_proj = (e.kind == Entity::Kind::PROJECTILE);
            boxes_.push_back({p.x, p.y + e.height * 0.5f, p.z, 0.0f,
                              e.half_width * 2.0f, e.height, e.half_width * 2.0f, 0.0f,
                              is_proj ? 0.30f : 1.00f, is_proj ? 0.90f : 0.82f, is_proj ? 1.00f : 0.24f, 1.0f,
                              0.0f, 0, 0, 0});
        }
    }

    if (boxes_.empty()) return;

    const uint32_t slot = frame_idx_ % kInFlight;
    if (fences_[slot]) {
        gl::glClientWaitSync(fences_[slot], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ULL);
        gl::glDeleteSync(fences_[slot]);
        fences_[slot] = nullptr;
    }

    const uint32_t count = static_cast<uint32_t>(boxes_.size());
    last_box_count_ = count;
    std::memcpy(ssbo_ptr_[slot], boxes_.data(), count * sizeof(EntityBoxGPU));

    gl::glEnable(GL_DEPTH_TEST);
    gl::glDepthFunc(GL_GREATER);
    gl::glDepthMask(GL_TRUE);
    gl::glEnable(GL_CULL_FACE);
    gl::glCullFace(GL_BACK);
    gl::glDisable(GL_BLEND);

    gl::glUseProgram(program_);
    gl::glUniformMatrix4fv(u_view_proj_loc_, 1, GL_FALSE, view_proj.m);
    gl::glBindVertexArray(vao_);
    gl::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, ssbo_[slot]);
    gl::glDrawArraysInstanced(GL_TRIANGLES, 0, 36, static_cast<GLsizei>(count));

    fences_[slot] = gl::glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    ++frame_idx_;
}

}  // namespace ss
