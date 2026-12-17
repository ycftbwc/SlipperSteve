#pragma once

#include <cmath>
#include <cstdint>

namespace ss {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    constexpr Vec3() = default;
    constexpr Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}
};

inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }

inline float dot(Vec3 a, Vec3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3 cross(Vec3 a, Vec3 b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x,
    };
}

inline Vec3 normalize(Vec3 v) {
    const float len2 = dot(v, v);
    if (len2 <= 1e-12f) return {0.0f, 0.0f, 0.0f};
    const float inv = 1.0f / std::sqrt(len2);
    return {v.x * inv, v.y * inv, v.z * inv};
}

// Column-major 4x4 matrix: m[col * 4 + row]
struct Mat4 {
    float m[16]{};

    static Mat4 identity() {
        Mat4 out{};
        out.m[0] = out.m[5] = out.m[10] = out.m[15] = 1.0f;
        return out;
    }
};

inline Mat4 mat4_mul(const Mat4& a, const Mat4& b) {
    Mat4 out{};
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            out.m[c * 4 + r] =
                a.m[0 * 4 + r] * b.m[c * 4 + 0] +
                a.m[1 * 4 + r] * b.m[c * 4 + 1] +
                a.m[2 * 4 + r] * b.m[c * 4 + 2] +
                a.m[3 * 4 + r] * b.m[c * 4 + 3];
        }
    }
    return out;
}

// Reversed-Z [0, 1] perspective matrix for glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE).
// near_plane maps to z_ndc = 1.0, far_plane maps to z_ndc = 0.0.
inline Mat4 mat4_perspective_reversed_z(float fov_y_rad, float aspect, float near_plane, float far_plane) {
    const float f = 1.0f / std::tan(fov_y_rad * 0.5f);
    const float denom = far_plane - near_plane;
    Mat4 out{};
    out.m[0] = f / aspect;
    out.m[5] = f;
    out.m[10] = near_plane / denom;
    out.m[11] = -1.0f;
    out.m[14] = (near_plane * far_plane) / denom;
    return out;
}

// Exact Minecraft 1.8.9 look vector from yaw & pitch in degrees.
// yaw=0 -> +Z, yaw=90 -> -X, pitch=-90 -> +Y, pitch=+90 -> -Y.
inline Vec3 mc_look_vector(float yaw_deg, float pitch_deg) {
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    constexpr float kPi = 3.14159265358979323846f;
    const float pitch_rad = pitch_deg * kDegToRad;
    const float yaw_rad = -yaw_deg * kDegToRad - kPi;
    const float cos_pitch = std::cos(pitch_rad);
    return {
        std::sin(yaw_rad) * -cos_pitch,
        -std::sin(pitch_rad),
        std::cos(yaw_rad) * -cos_pitch,
    };
}

inline Mat4 mat4_look_mc(Vec3 eye, float yaw_deg, float pitch_deg) {
    const float clamped_pitch = pitch_deg < -89.9f ? -89.9f : (pitch_deg > 89.9f ? 89.9f : pitch_deg);
    const Vec3 forward = normalize(mc_look_vector(yaw_deg, clamped_pitch));
    const Vec3 right = normalize(cross(forward, Vec3{0.0f, 1.0f, 0.0f}));
    const Vec3 up = cross(right, forward);

    Mat4 out{};
    out.m[0] = right.x;
    out.m[4] = right.y;
    out.m[8] = right.z;
    out.m[12] = -dot(right, eye);

    out.m[1] = up.x;
    out.m[5] = up.y;
    out.m[9] = up.z;
    out.m[13] = -dot(up, eye);

    out.m[2] = -forward.x;
    out.m[6] = -forward.y;
    out.m[10] = -forward.z;
    out.m[14] = dot(forward, eye);

    out.m[15] = 1.0f;
    return out;
}

enum FaceDir : uint32_t {
    FACE_POS_X = 0,
    FACE_NEG_X = 1,
    FACE_POS_Y = 2,
    FACE_NEG_Y = 3,
    FACE_POS_Z = 4,
    FACE_NEG_Z = 5,
};

// Compact 8-byte greedy quad inside a 16x16x16 section.
// word0: x[0..3], y[4..7], z[8..11], w-1[12..15], h-1[16..19], face[20..22], shade[23..25], flags[26..31]
// word1: packed RGBA8 (R | G<<8 | B<<16 | A<<24)
struct alignas(8) PackedQuad {
    uint32_t word0 = 0;
    uint32_t word1 = 0;
};
static_assert(sizeof(PackedQuad) == 8, "PackedQuad must stay 8 bytes");

inline constexpr PackedQuad pack_quad(
    uint32_t x, uint32_t y, uint32_t z,
    uint32_t w, uint32_t h,
    uint32_t face, uint32_t shade, uint32_t flags,
    uint32_t rgba) {
    PackedQuad q{};
    q.word0 = (x & 0xFu) |
              ((y & 0xFu) << 4) |
              ((z & 0xFu) << 8) |
              (((w - 1u) & 0xFu) << 12) |
              (((h - 1u) & 0xFu) << 16) |
              ((face & 0x7u) << 20) |
              ((shade & 0x7u) << 23) |
              ((flags & 0x3Fu) << 26);
    q.word1 = rgba;
    return q;
}

inline constexpr uint32_t quad_x(const PackedQuad& q) { return q.word0 & 0xFu; }
inline constexpr uint32_t quad_y(const PackedQuad& q) { return (q.word0 >> 4) & 0xFu; }
inline constexpr uint32_t quad_z(const PackedQuad& q) { return (q.word0 >> 8) & 0xFu; }
inline constexpr uint32_t quad_w(const PackedQuad& q) { return ((q.word0 >> 12) & 0xFu) + 1u; }
inline constexpr uint32_t quad_h(const PackedQuad& q) { return ((q.word0 >> 16) & 0xFu) + 1u; }
inline constexpr uint32_t quad_face(const PackedQuad& q) { return (q.word0 >> 20) & 0x7u; }
inline constexpr uint32_t quad_shade(const PackedQuad& q) { return (q.word0 >> 23) & 0x7u; }
inline constexpr uint32_t quad_flags(const PackedQuad& q) { return (q.word0 >> 26) & 0x3Fu; }

}  // namespace ss
