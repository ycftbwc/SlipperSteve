#include "render/entity_renderer.hpp"
#include "game/combat.hpp"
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

// At most three faces of a box can face the camera. The vertex index picks an axis and a corner, and the side of
// that axis comes from where the eye is, so hidden faces never reach the rasterizer.
const char* kEntityVS = R"GLSL(
#version 460 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in uint aCs;
layout(location = 2) in vec3 aScale;
layout(location = 3) in vec4 aColorShape;
uniform mat4 uViewProj;
uniform vec3 uEye;

layout(location = 0) out vec3 vLocalPos;
layout(location = 1) flat out vec4 vColorShape;

void main() {
    vec2 cs = unpackSnorm2x16(aCs);
    float c = cs.x;
    float s = cs.y;

    vec3 d = uEye - aPos;
    vec3 eye_local = vec3(d.x * c + d.z * s, d.y, d.z * c - d.x * s);

    int axis = gl_VertexID >> 2;
    float side = (eye_local[axis] >= 0.0) ? 0.5 : -0.5;
    float u = ((gl_VertexID & 1) != 0) ? 0.5 : -0.5;
    float v = ((gl_VertexID & 2) != 0) ? 0.5 : -0.5;
    u *= side * 2.0;  // keeps the winding outward on the negative side
    vec3 lp = (axis == 0) ? vec3(side, u, v) : (axis == 1) ? vec3(v, side, u) : vec3(u, v, side);
    vec3 n = vec3(0.0);
    n[axis] = side * 2.0;

    vec3 scaled = lp * aScale;
    vec3 wp = vec3(scaled.x * c - scaled.z * s, scaled.y, scaled.x * s + scaled.z * c) + aPos;

    const vec3 kLightDir = vec3(0.35777088, 0.89442719, 0.26832816);
    vec3 wn = vec3(n.x * c - n.z * s, n.y, n.x * s + n.z * c);
    float dir_light = 0.72 + 0.28 * max(dot(wn, kLightDir), 0.0);

    vLocalPos = lp;
    vColorShape = vec4(aColorShape.rgb * dir_light, aColorShape.a);
    gl_Position = uViewProj * vec4(wp, 1.0);
}
)GLSL";

const char* kEntityFS = R"GLSL(
#version 460 core
layout(location = 0) in vec3 vLocalPos;
layout(location = 1) flat in vec4 vColorShape;
out vec4 fragColor;

void main() {
    vec3 col = vColorShape.rgb;
    if (vColorShape.a > 0.5) {
        // Minimalist Blobbies capsule bevel & soft edge contour
        float edge = max(max(abs(vLocalPos.x), abs(vLocalPos.y)), abs(vLocalPos.z));
        float pill = 1.0 - smoothstep(0.32, 0.50, edge) * 0.20;
        col *= pill;
    }
    fragColor = vec4(col, 1.0);
}
)GLSL";

constexpr uint8_t kBoxIndices[18] = {
    0, 1, 2,   2, 1, 3,
    4, 5, 6,   6, 5, 7,
    8, 9, 10,  10, 9, 11
};

void unpack_rgba_f(uint32_t rgba, float& r, float& g, float& b, float& a) {
    r = static_cast<float>((rgba >> 16) & 0xFFu) / 255.0f;
    g = static_cast<float>((rgba >> 8) & 0xFFu) / 255.0f;
    b = static_cast<float>(rgba & 0xFFu) / 255.0f;
    a = static_cast<float>((rgba >> 24) & 0xFFu) / 255.0f;
}

inline uint8_t to_u8(float v) {
    return static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
}

inline void apply_enchant_glint(float& r, float& g, float& b) {
    r = r * 0.82f + 0.68f * 0.18f;
    g = g * 0.82f + 0.35f * 0.18f;
    b = b * 0.82f + 1.00f * 0.18f;
}

void armor_slot_rgb(const Entity& e, int slot, float& r, float& g, float& b) {
    const int16_t id = e.equipment_id[slot];
    if (e.equipment_rgba[slot] != 0) {
        float a = 1.0f;
        unpack_rgba_f(e.equipment_rgba[slot], r, g, b, a);
    } else if (id >= 298 && id <= 301) {
        r = 0.58f; g = 0.36f; b = 0.18f;  // Leather (warm brown)
    } else if (id >= 302 && id <= 305) {
        r = 0.42f; g = 0.45f; b = 0.50f;  // Chainmail (dark gunmetal)
    } else if (id >= 306 && id <= 309) {
        r = 0.90f; g = 0.92f; b = 0.95f;  // Iron (bright polished silver)
    } else if (id >= 310 && id <= 313) {
        r = 0.22f; g = 0.92f; b = 0.88f;  // Diamond (vibrant cyan)
    } else if (id >= 314 && id <= 317) {
        r = 0.99f; g = 0.88f; b = 0.24f;  // Gold (bright gold)
    } else {
        float a = 1.0f;
        unpack_rgba_f(item_meta_for(id, e.equipment_damage[slot]).rgba, r, g, b, a);
    }
    if ((e.equipment_enchant_mask & static_cast<uint8_t>(1u << slot)) != 0u) {
        apply_enchant_glint(r, g, b);
    }
}

void held_item_dimensions(int16_t id, float& sx, float& sy, float& sz) {
    switch (id) {
        case 267: case 268: case 272: case 276: case 283:  // Swords
            sx = 0.08f; sy = 0.12f; sz = 0.64f; break;
        case 258: case 271: case 275: case 279: case 286:  // Axes
            sx = 0.12f; sy = 0.24f; sz = 0.48f; break;
        case 261:  // Bow
            sx = 0.08f; sy = 0.56f; sz = 0.18f; break;
        case 346:  // Fishing Rod
            sx = 0.05f; sy = 0.05f; sz = 0.72f; break;
        case 373:  // Potion
            sx = 0.16f; sy = 0.20f; sz = 0.16f; break;
        case 322:  // Golden Apple
            sx = 0.18f; sy = 0.18f; sz = 0.18f; break;
        default:
            if (id > 0 && id < 256) {
                sx = 0.22f; sy = 0.22f; sz = 0.22f;
            } else {
                sx = 0.10f; sy = 0.10f; sz = 0.44f;
            }
            break;
    }
}

inline EntityBoxGPU make_box(
    float px, float py, float pz, uint32_t cs_packed,
    float sx, float sy, float sz, bool smooth,
    float r, float g, float b, float hurt) {
    const float hf = std::clamp(hurt, 0.0f, 1.0f) * 0.70f;
    const float inv = 1.0f - hf;
    return {
        px, py, pz, cs_packed, sx, sy, sz,
        to_u8(r * inv + 1.00f * hf),
        to_u8(g * inv + 0.16f * hf),
        to_u8(b * inv + 0.16f * hf),
        static_cast<uint8_t>(smooth ? 255u : 0u)
    };
}

}  // namespace

EntityRenderer::~EntityRenderer() {
    destroy();
}

bool EntityRenderer::init() {
    program_ = gl::build_or_load_cached_program("entity_v3", kEntityVS, kEntityFS);
    if (!program_) return false;
    u_view_proj_loc_ = gl::glGetUniformLocation(program_, "uViewProj");
    u_eye_loc_ = gl::glGetUniformLocation(program_, "uEye");

    const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    const GLsizeiptr bytes = static_cast<GLsizeiptr>(kInFlight * kMaxBoxes * sizeof(EntityBoxGPU));
    gl::glCreateBuffers(1, &ring_vbo_);
    gl::glNamedBufferStorage(ring_vbo_, bytes, nullptr, flags);
    ring_ptr_ = static_cast<EntityBoxGPU*>(gl::glMapNamedBufferRange(ring_vbo_, 0, bytes, flags));
    if (!ring_ptr_) return false;

    gl::glCreateBuffers(1, &cube_ebo_);
    gl::glNamedBufferStorage(cube_ebo_, sizeof(kBoxIndices), kBoxIndices, 0);

    gl::glCreateVertexArrays(1, &vao_);
    gl::glVertexArrayElementBuffer(vao_, cube_ebo_);
    gl::glVertexArrayVertexBuffer(vao_, 0, ring_vbo_, 0, static_cast<GLsizei>(sizeof(EntityBoxGPU)));
    gl::glEnableVertexArrayAttrib(vao_, 0);
    gl::glVertexArrayAttribFormat(vao_, 0, 3, GL_FLOAT, GL_FALSE, 0);
    gl::glVertexArrayAttribBinding(vao_, 0, 0);
    gl::glEnableVertexArrayAttrib(vao_, 1);
    gl::glVertexArrayAttribIFormat(vao_, 1, 1, GL_UNSIGNED_INT, 12);
    gl::glVertexArrayAttribBinding(vao_, 1, 0);
    gl::glEnableVertexArrayAttrib(vao_, 2);
    gl::glVertexArrayAttribFormat(vao_, 2, 3, GL_FLOAT, GL_FALSE, 16);
    gl::glVertexArrayAttribBinding(vao_, 2, 0);
    gl::glEnableVertexArrayAttrib(vao_, 3);
    gl::glVertexArrayAttribFormat(vao_, 3, 4, GL_UNSIGNED_BYTE, GL_TRUE, 28);
    gl::glVertexArrayAttribBinding(vao_, 3, 0);
    gl::glVertexArrayBindingDivisor(vao_, 0, 1);

    staging_.reserve(256u);
    visible_nametags_.reserve(48u);
    return true;
}

void EntityRenderer::destroy() {
    staging_.clear();
    visible_nametags_.clear();
    if (ring_vbo_) {
        if (ring_ptr_) gl::glUnmapNamedBuffer(ring_vbo_);
        gl::glDeleteBuffers(1, &ring_vbo_);
        ring_vbo_ = 0;
        ring_ptr_ = nullptr;
    }
    if (cube_ebo_) {
        gl::glDeleteBuffers(1, &cube_ebo_);
        cube_ebo_ = 0;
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
    const Mat4& view_proj, const Frustum& frustum, const Vec3& eye,
    EntityManager& entities, double alpha, bool blobbies,
    int32_t self_eid, uint32_t frame_slot,
    const ChunkWorld* world, const BlockPalette* pal,
    bool entity_culling, int render_distance, SkyTiles* sky,
    const AABB* outline) {
    last_box_count_ = 0;
    staging_.clear();
    visible_nametags_.clear();
    tag_candidates_.clear();
    entity_ends_.clear();
    if (!ring_ptr_) return;

    const uint32_t slot = frame_slot % kInFlight;
    const float player_max_d = std::max(64.0f, static_cast<float>(render_distance) * 16.0f + 8.0f);
    const float player_max_d2 = player_max_d * player_max_d;
    constexpr float kMobMaxD2 = 48.0f * 48.0f;
    constexpr float kSmallMaxD2 = 32.0f * 32.0f;
    constexpr float kTagPlayerD2 = 32.0f * 32.0f;
    constexpr float kTagOtherD2 = 24.0f * 24.0f;
    constexpr uint32_t kZeroCs = 0x00007FFFu;

    for (auto& [eid, e] : entities.entities) {
        if (eid == self_eid || e.dead || e.spectator) continue;

        const bool is_player = (e.kind == Entity::Kind::PLAYER);
        const bool is_stand = (e.kind == Entity::Kind::ARMOR_STAND);
        const bool is_mob = (e.kind == Entity::Kind::MOB);

        const Vec3 p = e.interpolated_pos(alpha);
        const float dx = p.x - eye.x;
        const float dy = p.y - eye.y;
        const float dz = p.z - eye.z;
        const float d2 = dx * dx + dy * dy + dz * dz;

        const bool may_tag =
            ((is_player && !e.invisible && d2 <= kTagPlayerD2) ||
             (is_stand && !e.name.empty() && d2 <= kTagOtherD2) ||
             (is_mob && !e.invisible && !e.name.empty() && d2 <= kTagOtherD2));

        // Marker armor stands carry holograms (nametag only, no 3D box)
        if (e.armor_stand_marker) {
            if (may_tag) {
                const float pad = 0.5f;
                if (frustum.aabb_visible(p.x - pad, p.y - 0.1f, p.z - pad,
                                         p.x + pad, p.y + e.height + 0.5f, p.z + pad) &&
                    (!entity_culling || !world || !pal ||
                     check_entity_occluded_cached(e, eye, alpha, *world, *pal))) {
                    tag_candidates_.push_back({d2, &e});
                }
            }
            continue;
        }

        if (e.invisible && (!is_player || e.equipment_id[0] <= 0)) continue;
        if (staging_.size() + 8u >= kMaxBoxes) continue;

        const float max_d2 = is_player
            ? player_max_d2
            : ((e.kind == Entity::Kind::ITEM || is_stand) ? kSmallMaxD2 : kMobMaxD2);
        if (d2 > max_d2) continue;

        const float pad = std::max(e.half_width, 0.5f) + 0.4f;
        if (!frustum.aabb_visible(p.x - pad, p.y - 0.1f, p.z - pad,
                                  p.x + pad, p.y + e.height + 0.2f, p.z + pad)) {
            continue;
        }
        if (entity_culling && world && pal &&
            !check_entity_occluded_cached(e, eye, alpha, *world, *pal)) {
            continue;
        }

        if (may_tag) tag_candidates_.push_back({d2, &e});

        const float hurt = std::clamp(static_cast<float>(e.hurt_ticks) / 10.0f, 0.0f, 1.0f);
        const float yaw_rad = e.interpolated_yaw(alpha) * kDegToRad;
        const float head_rad = e.interpolated_head_yaw(alpha) * kDegToRad;

        if (is_player) {
            const float sneak_mul = e.sneaking ? 0.78f : 1.0f;
            if (!e.invisible) {
                float br = 0.28f, bg = 0.62f, bb = 0.88f, ba = 1.0f;
                if (e.team_rgba != 0) {
                    unpack_rgba_f(e.team_rgba, br, bg, bb, ba);
                }

                // Boots zone (y = 0.00..0.30)
                if (e.equipment_id[1] > 0) {
                    float ar = br, ag = bg, ab = bb;
                    armor_slot_rgb(e, 1, ar, ag, ab);
                    staging_.push_back(make_box(p.x, p.y + 0.15f, p.z, kZeroCs,
                                                0.62f, 0.30f, 0.62f, blobbies,
                                                ar * sneak_mul, ag * sneak_mul, ab * sneak_mul, hurt));
                } else {
                    staging_.push_back(make_box(p.x, p.y + 0.15f, p.z, kZeroCs,
                                                0.58f, 0.30f, 0.58f, blobbies,
                                                br * 0.82f * sneak_mul, bg * 0.82f * sneak_mul, bb * 0.82f * sneak_mul, hurt));
                }

                // Leggings zone (y = 0.30..0.72)
                if (e.equipment_id[2] > 0) {
                    float ar = br, ag = bg, ab = bb;
                    armor_slot_rgb(e, 2, ar, ag, ab);
                    staging_.push_back(make_box(p.x, p.y + 0.51f, p.z, kZeroCs,
                                                0.61f, 0.42f, 0.61f, blobbies,
                                                ar * sneak_mul, ag * sneak_mul, ab * sneak_mul, hurt));
                } else {
                    staging_.push_back(make_box(p.x, p.y + 0.51f, p.z, kZeroCs,
                                                0.58f, 0.42f, 0.58f, blobbies,
                                                br * 0.88f * sneak_mul, bg * 0.88f * sneak_mul, bb * 0.88f * sneak_mul, hurt));
                }

                // Chestplate / torso zone (y = 0.72..1.35)
                if (e.equipment_id[3] > 0) {
                    float ar = br, ag = bg, ab = bb;
                    armor_slot_rgb(e, 3, ar, ag, ab);
                    staging_.push_back(make_box(p.x, p.y + 1.035f, p.z, kZeroCs,
                                                0.62f, 0.63f, 0.62f, blobbies,
                                                ar * sneak_mul, ag * sneak_mul, ab * sneak_mul, hurt));
                } else {
                    staging_.push_back(make_box(p.x, p.y + 1.035f, p.z, kZeroCs,
                                                0.60f, 0.63f, 0.60f, blobbies,
                                                br * sneak_mul, bg * sneak_mul, bb * sneak_mul, hurt));
                }

                // Team waist sash when wearing non-dyed armor so team color remains visible
                if (e.team_rgba != 0 && e.equipment_id[3] > 0 && e.equipment_rgba[3] == 0) {
                    staging_.push_back(make_box(p.x, p.y + 0.74f, p.z, kZeroCs,
                                                0.64f, 0.10f, 0.64f, false,
                                                br * sneak_mul, bg * sneak_mul, bb * sneak_mul, hurt));
                }

                // Exact 0.60 x 1.80 x 0.60 head top at y = 1.35..1.80
                staging_.push_back(make_box(p.x, p.y + 1.575f, p.z, kZeroCs,
                                            0.60f, 0.45f, 0.60f, blobbies, 0.94f, 0.80f, 0.68f, hurt));

                // Helmet cap (slot 4)
                if (e.equipment_id[4] > 0) {
                    float hr = br, hg = bg, hb = bb;
                    armor_slot_rgb(e, 4, hr, hg, hb);
                    staging_.push_back(make_box(p.x, p.y + 1.70f, p.z, kZeroCs,
                                                0.64f, 0.24f, 0.64f, blobbies,
                                                hr * sneak_mul, hg * sneak_mul, hb * sneak_mul, hurt));
                }

                // Directional eye/visor bar at exact 1.8.9 eye height (1.54 sneaking, 1.62 standing)
                const float eye_y = p.y + (e.sneaking ? 1.54f : 1.62f);
                const float vx = p.x - std::sin(head_rad) * 0.315f;
                const float vz = p.z + std::cos(head_rad) * 0.315f;
                staging_.push_back(make_box(vx, eye_y, vz, pack_yaw_cs_snorm(head_rad),
                                            0.36f, 0.08f, 0.04f, false, 0.12f, 0.14f, 0.18f, hurt));
            }
            // Held weapon/block box with attack swing pitch (still visible when invisible)
            if (e.equipment_id[0] > 0) {
                float ir = 1.0f, ig = 1.0f, ib = 1.0f, ia = 1.0f;
                if (e.equipment_rgba[0] != 0) {
                    unpack_rgba_f(e.equipment_rgba[0], ir, ig, ib, ia);
                } else {
                    const ItemMeta im = item_meta_for(e.equipment_id[0], e.equipment_damage[0]);
                    unpack_rgba_f(im.rgba, ir, ig, ib, ia);
                }
                if ((e.equipment_enchant_mask & 1u) != 0u) {
                    apply_enchant_glint(ir, ig, ib);
                }
                float wx = 0.10f, wy = 0.10f, wz = 0.44f;
                held_item_dimensions(e.equipment_id[0], wx, wy, wz);
                const float swing = (e.swing_ticks > 0) ? (0.35f * static_cast<float>(e.swing_ticks) / 6.0f) : 0.0f;
                const float cy = std::cos(yaw_rad);
                const float sy = std::sin(yaw_rad);
                const float hx = p.x - cy * 0.35f - sy * (0.24f + swing);
                const float hz = p.z - sy * 0.35f + cy * (0.24f + swing);
                const uint32_t ycs = static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int16_t>(std::lround(std::clamp(cy, -1.0f, 1.0f) * 32767.0f)))) |
                                     (static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int16_t>(std::lround(std::clamp(sy, -1.0f, 1.0f) * 32767.0f)))) << 16u);
                staging_.push_back(make_box(hx, p.y + 0.90f - swing * 0.35f, hz, ycs,
                                            wx, wy, wz, false, ir, ig, ib, hurt));
            }
        } else if (is_mob) {
            float mr = 0.42f, mg = 0.72f, mb = 0.36f;
            if (e.mob_type == 50) { mr = 0.22f; mg = 0.75f; mb = 0.22f; }       // Creeper
            else if (e.mob_type == 51) { mr = 0.82f; mg = 0.82f; mb = 0.82f; }  // Skeleton
            else if (e.mob_type == 58) { mr = 0.14f; mg = 0.10f; mb = 0.18f; }  // Enderman
            else if (e.mob_type == 120) { mr = 0.65f; mg = 0.46f; mb = 0.32f; } // Villager
            staging_.push_back(make_box(p.x, p.y + e.height * 0.5f, p.z, kZeroCs,
                                        e.half_width * 2.0f, e.height, e.half_width * 2.0f,
                                        blobbies, mr, mg, mb, hurt));
        } else if (is_stand && !e.invisible) {
            staging_.push_back(make_box(p.x, p.y + e.height * 0.5f, p.z, kZeroCs,
                                        e.half_width * 2.0f, e.height, e.half_width * 2.0f,
                                        false, 0.72f, 0.58f, 0.38f, hurt));
        } else if (e.kind == Entity::Kind::ITEM || e.kind == Entity::Kind::PROJECTILE) {
            const bool is_proj = (e.kind == Entity::Kind::PROJECTILE);
            staging_.push_back(make_box(p.x, p.y + e.height * 0.5f, p.z, kZeroCs,
                                        e.half_width * 2.0f, e.height, e.half_width * 2.0f, false,
                                        is_proj ? 0.30f : 1.00f, is_proj ? 0.90f : 0.82f, is_proj ? 1.00f : 0.24f, 0.0f));
        } else if (e.kind == Entity::Kind::OTHER && e.pickable) {
            float r = 0.56f, g = 0.50f, b = 0.44f;                               // falling block
            if (e.mob_type == 50)      { r = 0.86f; g = 0.22f; b = 0.18f; }      // primed TNT
            else if (e.mob_type == 1)  { r = 0.52f; g = 0.36f; b = 0.20f; }      // boat
            else if (e.mob_type == 10) { r = 0.48f; g = 0.50f; b = 0.54f; }      // minecart
            else if (e.mob_type == 51) { r = 0.78f; g = 0.42f; b = 0.90f; }      // ender crystal
            else if (e.mob_type == 71) { r = 0.66f; g = 0.48f; b = 0.30f; }      // item frame
            staging_.push_back(make_box(p.x, p.y + e.height * 0.5f, p.z, kZeroCs,
                                        e.half_width * 2.0f, e.height, static_cast<float>(e.half_z() * 2.0), false,
                                        r, g, b, 0.0f));
        }
        entity_ends_.push_back(staging_.size());
    }

    // Nearest first, so a crowd never costs the players next to you their tags
    const size_t tags = std::min<size_t>(tag_candidates_.size(), kMaxNametags);
    std::partial_sort(tag_candidates_.begin(), tag_candidates_.begin() + static_cast<ptrdiff_t>(tags), tag_candidates_.end(),
                      [](const auto& a, const auto& b) { return a.first < b.first; });
    for (size_t i = 0; i < tags; ++i) visible_nametags_.push_back(tag_candidates_[i].second);

    if (outline && staging_.size() + 12u <= kMaxBoxes) {
        const float x0 = static_cast<float>(outline->min_x) - 0.004f, x1 = static_cast<float>(outline->max_x) + 0.004f;
        const float y0 = static_cast<float>(outline->min_y) - 0.004f, y1 = static_cast<float>(outline->max_y) + 0.004f;
        const float z0 = static_cast<float>(outline->min_z) - 0.004f, z1 = static_cast<float>(outline->max_z) + 0.004f;
        const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f, cz = (z0 + z1) * 0.5f;
        const float dist = std::sqrt((cx - eye.x) * (cx - eye.x) + (cy - eye.y) * (cy - eye.y) + (cz - eye.z) * (cz - eye.z));
        const float t = std::clamp(dist * 0.005f, 0.006f, 0.025f);  // about two pixels at any distance
        auto edge = [&](float px, float py, float pz, float sx, float sy, float sz) {
            staging_.push_back(make_box(px, py, pz, kZeroCs, sx, sy, sz, false, 0.05f, 0.05f, 0.05f, 0.0f));
        };
        for (const float y : {y0, y1}) {
            for (const float z : {z0, z1}) edge(cx, y, z, x1 - x0 + t, t, t);
            for (const float x : {x0, x1}) edge(x, y, cz, t, t, z1 - z0 + t);
        }
        for (const float x : {x0, x1}) {
            for (const float z : {z0, z1}) edge(x, cy, z, t, y1 - y0 + t, t);
        }
        entity_ends_.push_back(staging_.size());
    }

    const uint32_t count = static_cast<uint32_t>(staging_.size());
    if (count == 0u) return;
    last_box_count_ = count;
    if (sky) {
        // One mark per run of boxes belonging to the same entity
        size_t first = 0;
        for (const size_t end : entity_ends_) {
            if (end == first) continue;
            float lo[3] = {1e30f, 1e30f, 1e30f};
            float hi[3] = {-1e30f, -1e30f, -1e30f};
            for (size_t i = first; i < end; ++i) {
                const EntityBoxGPU& b = staging_[i];
                const float r = 0.5f * (b.sx + b.sz);  // covers any yaw
                const float c[3] = {b.px, b.py, b.pz};
                const float e[3] = {r, 0.5f * b.sy, r};
                for (int a = 0; a < 3; ++a) {
                    lo[a] = std::min(lo[a], c[a] - e[a]);
                    hi[a] = std::max(hi[a], c[a] + e[a]);
                }
            }
            sky->mark_box(0.5f * (lo[0] + hi[0]), 0.5f * (lo[1] + hi[1]), 0.5f * (lo[2] + hi[2]),
                          0.5f * (hi[0] - lo[0]), 0.5f * (hi[1] - lo[1]), 0.5f * (hi[2] - lo[2]));
            first = end;
        }
    }
    std::memcpy(ring_ptr_ + static_cast<size_t>(slot) * kMaxBoxes,
                staging_.data(),
                static_cast<size_t>(count) * sizeof(EntityBoxGPU));

    gl::glUseProgram(program_);
    gl::glUniformMatrix4fv(u_view_proj_loc_, 1, GL_FALSE, view_proj.m);
    gl::glUniform3f(u_eye_loc_, eye.x, eye.y, eye.z);
    gl::glBindVertexArray(vao_);
    gl::glDrawElementsInstancedBaseInstance(
        GL_TRIANGLES, 18, GL_UNSIGNED_BYTE, nullptr,
        static_cast<GLsizei>(count),
        slot * kMaxBoxes);
}

}  // namespace ss
