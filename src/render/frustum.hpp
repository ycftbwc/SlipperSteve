#pragma once

#include "core/types.hpp"

#include <cmath>

namespace ss {

struct Plane {
    float a = 0.0f;
    float b = 0.0f;
    float c = 0.0f;
    float d = 0.0f;
};

struct Frustum {
    Plane planes[6]{};

    // Extracts 6 normalized Gribb-Hartmann planes from a column-major clip matrix
    // matching OpenGL ZERO_TO_ONE depth (z_ndc in [0, 1]).
    static Frustum from_view_proj(const Mat4& m) {
        Frustum f;
        auto row = [&](int r) -> Plane {
            return {m.m[0 * 4 + r], m.m[1 * 4 + r], m.m[2 * 4 + r], m.m[3 * 4 + r]};
        };
        const Plane r0 = row(0);
        const Plane r1 = row(1);
        const Plane r2 = row(2);
        const Plane r3 = row(3);

        auto add = [](Plane x, Plane y) -> Plane { return {x.a + y.a, x.b + y.b, x.c + y.c, x.d + y.d}; };
        auto sub = [](Plane x, Plane y) -> Plane { return {x.a - y.a, x.b - y.b, x.c - y.c, x.d - y.d}; };
        auto norm = [](Plane p) -> Plane {
            const float len = std::sqrt(p.a * p.a + p.b * p.b + p.c * p.c);
            if (len <= 1e-12f) return p;
            const float inv = 1.0f / len;
            return {p.a * inv, p.b * inv, p.c * inv, p.d * inv};
        };

        f.planes[0] = norm(add(r3, r0));  // Left
        f.planes[1] = norm(sub(r3, r0));  // Right
        f.planes[2] = norm(add(r3, r1));  // Bottom
        f.planes[3] = norm(sub(r3, r1));  // Top
        f.planes[4] = norm(r2);           // Far (z_clip >= 0)
        f.planes[5] = norm(sub(r3, r2));  // Near (z_clip <= w_clip)
        return f;
    }

    bool aabb_visible(float min_x, float min_y, float min_z,
                      float max_x, float max_y, float max_z) const {
        for (int i = 0; i < 6; ++i) {
            const Plane& p = planes[i];
            const float px = p.a >= 0.0f ? max_x : min_x;
            const float py = p.b >= 0.0f ? max_y : min_y;
            const float pz = p.c >= 0.0f ? max_z : min_z;
            if (p.a * px + p.b * py + p.c * pz + p.d < 0.0f) {
                return false;
            }
        }
        return true;
    }
};

}  // namespace ss
