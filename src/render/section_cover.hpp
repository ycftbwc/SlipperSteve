#pragma once

#include "core/types.hpp"

#include <algorithm>
#include <cstdint>

namespace ss {

/// A few tight boxes covering every quad of a section, in section-local block units.
/// One AABB around a floor plus a post covers mostly air; this keeps screen coverage estimates tight.
struct SectionCover {
    struct Box {
        uint8_t lo[3];
        uint8_t hi[3];
    };
    static constexpr uint32_t kMaxBoxes = 8;
    Box box[kMaxBoxes]{};
    uint32_t count = 0;
};

/// Local bounds of a quad (flat along its normal).
inline SectionCover::Box quad_local_box(const PackedQuad& q) {
    const uint32_t x = quad_x(q), y = quad_y(q), z = quad_z(q), w = quad_w(q), h = quad_h(q);
    auto mk = [](uint32_t x0, uint32_t y0, uint32_t z0, uint32_t x1, uint32_t y1, uint32_t z1) {
        return SectionCover::Box{{static_cast<uint8_t>(x0), static_cast<uint8_t>(y0), static_cast<uint8_t>(z0)},
                                 {static_cast<uint8_t>(x1), static_cast<uint8_t>(y1), static_cast<uint8_t>(z1)}};
    };
    switch (quad_face(q)) {
        case FACE_POS_X: return mk(x + 1u, y, z, x + 1u, y + w, z + h);
        case FACE_NEG_X: return mk(x, y, z, x, y + h, z + w);
        case FACE_POS_Y: return mk(x, y + 1u, z, x + h, y + 1u, z + w);
        case FACE_NEG_Y: return mk(x, y, z, x + w, y, z + h);
        case FACE_POS_Z: return mk(x, y, z + 1u, x + w, y + h, z + 1u);
        default:         return mk(x, y, z, x + h, y + w, z);
    }
}

class SectionCoverBuilder {
public:
    void add(const PackedQuad* quads, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) {
            const SectionCover::Box b = quad_local_box(quads[i]);
            add_to_grid(fine_, 4u, b);
            add_to_grid(coarse_, 8u, b);
        }
    }

    SectionCover build() {
        SectionCover out;
        if (!merge(fine_, 4u, out)) merge(coarse_, 8u, out);
        return out;
    }

private:
    struct Cell {
        uint8_t lo[3]{255, 255, 255};
        uint8_t hi[3]{0, 0, 0};
        bool used = false;
    };

    // Clips the box to each grid cell it overlaps and grows that cell's bounds
    static void add_to_grid(Cell* grid, uint32_t cell, const SectionCover::Box& b) {
        const uint32_t n = 16u / cell;
        uint32_t c0[3], c1[3];
        for (int a = 0; a < 3; ++a) {
            c0[a] = std::min(b.lo[a] / cell, n - 1u);
            c1[a] = (b.hi[a] > b.lo[a]) ? (b.hi[a] - 1u) / cell : c0[a];
        }
        for (uint32_t y = c0[1]; y <= c1[1]; ++y) {
            for (uint32_t z = c0[2]; z <= c1[2]; ++z) {
                for (uint32_t x = c0[0]; x <= c1[0]; ++x) {
                    Cell& c = grid[(y * n + z) * n + x];
                    const uint32_t at[3] = {x, y, z};
                    for (int a = 0; a < 3; ++a) {
                        uint32_t lo = b.lo[a], hi = b.hi[a];
                        if (hi > lo) {
                            lo = std::max(lo, at[a] * cell);
                            hi = std::min(hi, (at[a] + 1u) * cell);
                        }
                        c.lo[a] = static_cast<uint8_t>(std::min<uint32_t>(c.lo[a], lo));
                        c.hi[a] = static_cast<uint8_t>(std::max<uint32_t>(c.hi[a], hi));
                    }
                    c.used = true;
                }
            }
        }
    }

    // Joins neighbors that share the same cross-section. False when more than kMaxBoxes remain.
    static bool merge(Cell* grid, uint32_t cell, SectionCover& out) {
        const uint32_t n = 16u / cell;
        const uint32_t stride[3] = {1u, n * n, n};  // x, y, z
        for (const int axis : {0, 2, 1}) {
            const int b = (axis + 1) % 3;
            const int c = (axis + 2) % 3;
            for (uint32_t i = 0; i < n; ++i) {
                for (uint32_t j = 0; j < n; ++j) {
                    Cell* run = nullptr;
                    for (uint32_t k = 0; k < n; ++k) {
                        Cell& cur = grid[k * stride[axis] + i * stride[b] + j * stride[c]];
                        if (!cur.used) {
                            run = nullptr;
                            continue;
                        }
                        if (run && run->hi[axis] == cur.lo[axis] &&
                            run->lo[b] == cur.lo[b] && run->hi[b] == cur.hi[b] &&
                            run->lo[c] == cur.lo[c] && run->hi[c] == cur.hi[c]) {
                            run->hi[axis] = cur.hi[axis];
                            cur.used = false;
                        } else {
                            run = &cur;
                        }
                    }
                }
            }
        }
        out.count = 0;
        for (uint32_t i = 0; i < n * n * n; ++i) {
            if (!grid[i].used) continue;
            if (out.count == SectionCover::kMaxBoxes) return false;
            SectionCover::Box& d = out.box[out.count++];
            for (int a = 0; a < 3; ++a) {
                d.lo[a] = grid[i].lo[a];
                d.hi[a] = grid[i].hi[a];
            }
        }
        return true;
    }

    Cell fine_[64]{};
    Cell coarse_[8]{};
};

}  // namespace ss
