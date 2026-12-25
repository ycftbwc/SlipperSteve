#pragma once

#include "core/types.hpp"

#include <cmath>

namespace ss {

struct Plane {
    float a = 0.0f;
    float b = 0.0f;
    float c = 0.0f;
    float d = 0.0f;
    float abs_a = 0.0f;
    float abs_b = 0.0f;
    float abs_c = 0.0f;
    float d_ext8 = 0.0f;
};

struct Frustum {
    Plane planes[6]{};

    // Extracts 6 normalized Gribb-Hartmann planes from a column-major clip matrix
    // matching OpenGL ZERO_TO_ONE depth (z_ndc in [0, 1]).
    static Frustum from_view_proj(const Mat4& m) {
        Frustum f;
        auto row = [&](int r) -> Plane {
            Plane p{};
            p.a = m.m[0 * 4 + r];
            p.b = m.m[1 * 4 + r];
            p.c = m.m[2 * 4 + r];
            p.d = m.m[3 * 4 + r];
            return p;
        };
        const Plane r0 = row(0);
        const Plane r1 = row(1);
        const Plane r2 = row(2);
        const Plane r3 = row(3);

        auto add = [](Plane x, Plane y) -> Plane {
            Plane p{};
            p.a = x.a + y.a; p.b = x.b + y.b; p.c = x.c + y.c; p.d = x.d + y.d;
            return p;
        };
        auto sub = [](Plane x, Plane y) -> Plane {
            Plane p{};
            p.a = x.a - y.a; p.b = x.b - y.b; p.c = x.c - y.c; p.d = x.d - y.d;
            return p;
        };
        auto norm = [](Plane p) -> Plane {
            const float len = std::sqrt(p.a * p.a + p.b * p.b + p.c * p.c);
            const float inv = (len > 1e-12f) ? (1.0f / len) : 1.0f;
            p.a *= inv;
            p.b *= inv;
            p.c *= inv;
            p.d *= inv;
            p.abs_a = std::fabs(p.a);
            p.abs_b = std::fabs(p.b);
            p.abs_c = std::fabs(p.c);
            p.d_ext8 = p.d + 8.0f * (p.abs_a + p.abs_b + p.abs_c);
            return p;
        };

        f.planes[0] = norm(sub(r3, r2));  // Near (rejects behind-camera first)
        f.planes[1] = norm(add(r3, r0));  // Left
        f.planes[2] = norm(sub(r3, r0));  // Right
        f.planes[3] = norm(add(r3, r1));  // Bottom
        f.planes[4] = norm(sub(r3, r1));  // Top
        f.planes[5] = norm(r2);           // Far (z_clip >= 0)
        return f;
    }

    bool aabb_center_extent_visible(float cx, float cy, float cz,
                                    float ex, float ey, float ez) const {
        for (int i = 0; i < 6; ++i) {
            const Plane& p = planes[i];
            if ((p.a * cx + p.b * cy + p.c * cz + p.d) +
                (p.abs_a * ex + p.abs_b * ey + p.abs_c * ez) < 0.0f) {
                return false;
            }
        }
        return true;
    }

    // Returns 0 = outside frustum, 1 = intersects/straddles frustum, 2 = fully inside frustum.
    int classify_aabb_center_extent(float cx, float cy, float cz,
                                    float ex, float ey, float ez) const {
        int inside = 2;
        for (int i = 0; i < 6; ++i) {
            const Plane& p = planes[i];
            const float dist = p.a * cx + p.b * cy + p.c * cz + p.d;
            const float rad = p.abs_a * ex + p.abs_b * ey + p.abs_c * ez;
            if (dist + rad < 0.0f) return 0;
            if (dist - rad < 0.0f) inside = 1;
        }
        return inside;
    }

    bool aabb_visible(float min_x, float min_y, float min_z,
                      float max_x, float max_y, float max_z) const {
        return aabb_center_extent_visible(
            (min_x + max_x) * 0.5f, (min_y + max_y) * 0.5f, (min_z + max_z) * 0.5f,
            (max_x - min_x) * 0.5f, (max_y - min_y) * 0.5f, (max_z - min_z) * 0.5f);
    }

    bool section16_visible(float ox, float oy, float oz) const {
        const float cx = ox + 8.0f;
        const float cy = oy + 8.0f;
        const float cz = oz + 8.0f;
        for (int i = 0; i < 6; ++i) {
            const Plane& p = planes[i];
            if (p.a * cx + p.b * cy + p.c * cz + p.d_ext8 < 0.0f) {
                return false;
            }
        }
        return true;
    }
};

}  // namespace ss
