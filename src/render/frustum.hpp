#pragma once

#include "core/types.hpp"

#include <cmath>
#include <xmmintrin.h>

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

    // The same planes transposed for 4-wide tests; the last two lanes repeat plane 5
    struct alignas(16) Lanes {
        float a[8], b[8], c[8], d[8], abs_a[8], abs_b[8], abs_c[8], d_ext8[8];
    } lanes{};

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
        for (int i = 0; i < 8; ++i) {
            const Plane& p = f.planes[i < 6 ? i : 5];
            f.lanes.a[i] = p.a;
            f.lanes.b[i] = p.b;
            f.lanes.c[i] = p.c;
            f.lanes.d[i] = p.d;
            f.lanes.abs_a[i] = p.abs_a;
            f.lanes.abs_b[i] = p.abs_b;
            f.lanes.abs_c[i] = p.abs_c;
            f.lanes.d_ext8[i] = p.d_ext8;
        }
        return f;
    }

    bool aabb_center_extent_visible(float cx, float cy, float cz,
                                    float ex, float ey, float ez) const {
        return classify_aabb_center_extent(cx, cy, cz, ex, ey, ez) != 0;
    }

    // Returns 0 = outside frustum, 1 = intersects/straddles frustum, 2 = fully inside frustum.
    int classify_aabb_center_extent(float cx, float cy, float cz,
                                    float ex, float ey, float ez) const {
        const __m128 x = _mm_set1_ps(cx), y = _mm_set1_ps(cy), z = _mm_set1_ps(cz);
        const __m128 rx = _mm_set1_ps(ex), ry = _mm_set1_ps(ey), rz = _mm_set1_ps(ez);
        int straddles = 0;
        for (int i = 0; i < 8; i += 4) {
            const __m128 dist = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_load_ps(lanes.a + i), x), _mm_mul_ps(_mm_load_ps(lanes.b + i), y)),
                                           _mm_add_ps(_mm_mul_ps(_mm_load_ps(lanes.c + i), z), _mm_load_ps(lanes.d + i)));
            const __m128 rad = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_load_ps(lanes.abs_a + i), rx), _mm_mul_ps(_mm_load_ps(lanes.abs_b + i), ry)),
                                          _mm_mul_ps(_mm_load_ps(lanes.abs_c + i), rz));
            if (_mm_movemask_ps(_mm_cmplt_ps(_mm_add_ps(dist, rad), _mm_setzero_ps())) != 0) return 0;
            straddles |= _mm_movemask_ps(_mm_cmplt_ps(_mm_sub_ps(dist, rad), _mm_setzero_ps()));
        }
        return straddles != 0 ? 1 : 2;
    }

    bool aabb_visible(float min_x, float min_y, float min_z,
                      float max_x, float max_y, float max_z) const {
        return aabb_center_extent_visible(
            (min_x + max_x) * 0.5f, (min_y + max_y) * 0.5f, (min_z + max_z) * 0.5f,
            (max_x - min_x) * 0.5f, (max_y - min_y) * 0.5f, (max_z - min_z) * 0.5f);
    }

    bool section16_visible(float ox, float oy, float oz) const {
        const __m128 x = _mm_set1_ps(ox + 8.0f), y = _mm_set1_ps(oy + 8.0f), z = _mm_set1_ps(oz + 8.0f);
        for (int i = 0; i < 8; i += 4) {
            const __m128 dist = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_load_ps(lanes.a + i), x), _mm_mul_ps(_mm_load_ps(lanes.b + i), y)),
                                           _mm_add_ps(_mm_mul_ps(_mm_load_ps(lanes.c + i), z), _mm_load_ps(lanes.d_ext8 + i)));
            if (_mm_movemask_ps(_mm_cmplt_ps(dist, _mm_setzero_ps())) != 0) return false;
        }
        return true;
    }
};

}  // namespace ss
