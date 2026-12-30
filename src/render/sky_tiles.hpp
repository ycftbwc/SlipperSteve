#pragma once

#include "core/types.hpp"
#include "render/section_cover.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <emmintrin.h>
#include <utility>

namespace ss {

/// Coarse screen coverage bitmap, bottom-left origin (GL window space).
struct TileMask {
    uint64_t row[64]{};

    void operator|=(const TileMask& o) {
        for (int i = 0; i < 64; ++i) row[i] |= o.row[i];
    }
    bool operator==(const TileMask&) const = default;
};

struct TileRect {
    uint8_t x0, y0, x1, y1;  // half-open, in tiles
};
static_assert(sizeof(TileRect) == 4, "TileRect must be 4 bytes");

/// Tracks which tiles of each swapchain image hold anything other than flat sky.
///
/// Filling the sky (color clear + CCS resolve) costs as much as drawing the world on Gen9 LP, yet a
/// back buffer reused after `age` swaps already holds the right sky color wherever nothing was drawn.
/// Only tiles drawn on now, or drawn on in the frame the buffer still contains, need sky pixels.
///
/// Every mark must be conservative: a missed tile leaves stale pixels on screen.
class SkyTiles {
public:
    static constexpr uint32_t kMaxTiles = 64;
    static constexpr uint32_t kHistory = 8;
    static constexpr uint32_t kMaxRects = kMaxTiles * kMaxTiles / 2;

    void configure(uint32_t w, uint32_t h) {
        w_ = std::max(1u, w);
        h_ = std::max(1u, h);
        tile_w_ = tile_size(w_);
        tile_h_ = tile_size(h_);
        inv_tile_w_ = 1.0f / static_cast<float>(tile_w_);
        inv_tile_h_ = 1.0f / static_cast<float>(tile_h_);
        cols_ = (w_ + tile_w_ - 1u) / tile_w_;
        rows_ = (h_ + tile_h_ - 1u) / tile_h_;
        touched_ = {};
        reset_history();
    }

    void reset_history() {
        for (bool& v : valid_) v = false;
    }

    void begin_frame() { touched_ = {}; }

    /// Starts a frame and fixes the camera used by mark_box / mark_section.
    void begin_frame(const Mat4& vp) {
        touched_ = {};
        // Rows of a matrix producing (pixel x * w, pixel y * w, w)
        const float hw = 0.5f * static_cast<float>(w_);
        const float hh = 0.5f * static_cast<float>(h_);
        for (int c = 0; c < 4; ++c) {
            const float cw = vp.m[c * 4 + 3];
            col_[c] = _mm_setr_ps((vp.m[c * 4 + 0] + cw) * hw, (vp.m[c * 4 + 1] + cw) * hh, cw, 0.0f);
        }
    }

    /// Record what the image submitted this frame contains. Call exactly once per swap.
    void end_frame() {
        history_[frame_ % kHistory] = touched_;
        valid_[frame_ % kHistory] = true;
        ++frame_;
    }

    /// Record a swap whose contents were not tracked.
    void end_untracked_frame() {
        valid_[frame_ % kHistory] = false;
        ++frame_;
    }

    /// Non-sky tiles in a back buffer of EGL age `age`. False when its contents are unknown.
    bool stale_tiles(int age, TileMask& out) const {
        if (age < 1 || static_cast<uint32_t>(age) > kHistory || static_cast<uint64_t>(age) > frame_) return false;
        const uint64_t f = frame_ - static_cast<uint64_t>(age);
        if (!valid_[f % kHistory]) return false;
        out = history_[f % kHistory];
        return true;
    }

    void mark_all() { mark_tiles({0, 0, static_cast<int>(cols_) - 1, static_cast<int>(rows_) - 1}); }

    /// Window-space pixel rect with a top-left origin (HUD space).
    void mark_rect_top_left(float x0, float y0, float x1, float y1) {
        const float fh = static_cast<float>(h_);
        const TileSpan r = span(x0, fh - y1, x1, fh - y0);
        if (!r.empty()) mark_tiles(r);
    }

    /// Marks the projected silhouette of a world-space box, clipped against the near plane.
    void mark_box(float cx, float cy, float cz, float ex, float ey, float ez) {
        Corners k;
        if (!project(cx, cy, cz, ex, ey, ez, k)) return;
        if (k.behind == 0) {
            const TileSpan r = span(k.x0, k.y0, k.x1, k.y1);
            if (r.empty() || covered(r)) return;
            if (r.x1 - r.x0 < 4 || r.y1 - r.y0 < 4 || r.tiles() <= kRectTiles) {
                mark_tiles(r);
                return;
            }
        }
        mark_outline(k);
    }

    /// Marks a section's cover boxes, or just its bounds when those are small or already marked.
    void mark_section(float ox, float oy, float oz, const SectionCover& cover,
                      float cx, float cy, float cz, float ex, float ey, float ez) {
        if (cover.count > 1u) {
            Corners k;
            if (!project(cx, cy, cz, ex, ey, ez, k)) return;
            if (k.behind == 0) {
                const TileSpan r = span(k.x0, k.y0, k.x1, k.y1);
                if (r.empty() || covered(r)) return;
                if (r.tiles() <= kRectTiles) {
                    mark_tiles(r);
                    return;
                }
            }
        }
        for (uint32_t i = 0; i < cover.count; ++i) {
            const SectionCover::Box& b = cover.box[i];
            mark_box(ox + 0.5f * static_cast<float>(b.lo[0] + b.hi[0]),
                     oy + 0.5f * static_cast<float>(b.lo[1] + b.hi[1]),
                     oz + 0.5f * static_cast<float>(b.lo[2] + b.hi[2]),
                     0.5f * static_cast<float>(b.hi[0] - b.lo[0]),
                     0.5f * static_cast<float>(b.hi[1] - b.lo[1]),
                     0.5f * static_cast<float>(b.hi[2] - b.lo[2]));
        }
    }

    /// Splits a mask into disjoint rects, merging equal neighboring rows. Returns the count.
    uint32_t build_rects(const TileMask& mask, TileRect* out) const {
        uint32_t n = 0;
        for (uint32_t y = 0; y < rows_;) {
            uint32_t end = y + 1u;
            while (end < rows_ && mask.row[end] == mask.row[y]) ++end;
            uint64_t bits = mask.row[y];
            while (bits != 0u) {
                const uint32_t x0 = static_cast<uint32_t>(std::countr_zero(bits));
                const uint32_t len = static_cast<uint32_t>(std::countr_one(bits >> x0));
                out[n++] = {static_cast<uint8_t>(x0), static_cast<uint8_t>(y),
                            static_cast<uint8_t>(x0 + len), static_cast<uint8_t>(end)};
                bits &= ~(low_bits(len) << x0);
            }
            y = end;
        }
        return n;
    }

    const TileMask& touched() const { return touched_; }
    void merge(const TileMask& m) { touched_ |= m; }
    uint32_t cols() const { return cols_; }
    uint32_t rows() const { return rows_; }
    uint32_t tile_w() const { return tile_w_; }
    uint32_t tile_h() const { return tile_h_; }

private:
    static constexpr float kNearW = 0.04f;  // slightly in front of the 0.05 near plane
    // Below this many tiles a bounding rect replaces finer shapes: tighter marks save fewer sky pixels
    // than they cost in CPU time (measured on N5000)
    static constexpr int kRectTiles = 30;
    static constexpr uint8_t kBoxEdges[12][2] = {
        {0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};

    /// Inclusive tile range.
    struct TileSpan {
        int x0, y0, x1, y1;
        bool empty() const { return x1 < x0; }
        int tiles() const { return (x1 - x0 + 1) * (y1 - y0 + 1); }
    };

    /// Projected box corners. Corner index bits 0/1/2 select +x/+y/+z.
    struct Corners {
        __m128 X[2], Y[2], W[2];  // homogeneous pixels
        int behind;               // corners nearer than kNearW
        float x0, y0, x1, y1;     // pixel bounds, only when behind == 0
    };

    /// Horizontal pixel extent of a convex shape within each tile row.
    struct Outline {
        float lo[kMaxTiles];
        float hi[kMaxTiles];
        int y0, y1;  // initialized rows
        bool bad = false;
        Outline(int first, int last) : y0(first), y1(last) {
            for (int i = first; i <= last; ++i) {
                lo[i] = 1e30f;
                hi[i] = -1e30f;
            }
        }
    };

    // False when the whole box is behind the near plane
    bool project(float cx, float cy, float cz, float ex, float ey, float ez, Corners& k) const {
        const __m128 c = _mm_add_ps(_mm_add_ps(_mm_mul_ps(col_[0], _mm_set1_ps(cx)), _mm_mul_ps(col_[1], _mm_set1_ps(cy))),
                                    _mm_add_ps(_mm_mul_ps(col_[2], _mm_set1_ps(cz)), col_[3]));
        const __m128 dx = _mm_mul_ps(col_[0], _mm_set1_ps(ex));
        const __m128 dy = _mm_mul_ps(col_[1], _mm_set1_ps(ey));
        const __m128 dz = _mm_mul_ps(col_[2], _mm_set1_ps(ez));
        const __m128 lo_y = _mm_sub_ps(c, dy), hi_y = _mm_add_ps(c, dy);
        const __m128 near_w = _mm_set1_ps(kNearW);
        int behind = 0;
        for (int z = 0; z < 2; ++z) {
            const __m128 a = z ? _mm_add_ps(lo_y, dz) : _mm_sub_ps(lo_y, dz);
            const __m128 b = z ? _mm_add_ps(hi_y, dz) : _mm_sub_ps(hi_y, dz);
            __m128 v0 = _mm_sub_ps(a, dx), v1 = _mm_add_ps(a, dx), v2 = _mm_sub_ps(b, dx), v3 = _mm_add_ps(b, dx);
            _MM_TRANSPOSE4_PS(v0, v1, v2, v3);
            k.X[z] = v0;
            k.Y[z] = v1;
            k.W[z] = v2;
            behind |= _mm_movemask_ps(_mm_cmplt_ps(v2, near_w)) << (z * 4);
        }
        k.behind = behind;
        if (behind == 0xFF) return false;
        if (behind != 0) return true;

        const __m128 one = _mm_set1_ps(1.0f);
        for (int z = 0; z < 2; ++z) {
            const __m128 inv = _mm_div_ps(one, k.W[z]);
            k.X[z] = _mm_mul_ps(k.X[z], inv);
            k.Y[z] = _mm_mul_ps(k.Y[z], inv);
            k.W[z] = one;
        }
        // Columns become x_min, y_min, -x_max, -y_max; then a horizontal min
        const __m128 neg = _mm_set1_ps(-0.0f);
        __m128 r0 = _mm_min_ps(k.X[0], k.X[1]), r1 = _mm_min_ps(k.Y[0], k.Y[1]);
        __m128 r2 = _mm_xor_ps(_mm_max_ps(k.X[0], k.X[1]), neg), r3 = _mm_xor_ps(_mm_max_ps(k.Y[0], k.Y[1]), neg);
        _MM_TRANSPOSE4_PS(r0, r1, r2, r3);
        alignas(16) float b[4];
        _mm_store_ps(b, _mm_min_ps(_mm_min_ps(r0, r1), _mm_min_ps(r2, r3)));
        k.x0 = b[0];
        k.y0 = b[1];
        k.x1 = -b[2];
        k.y1 = -b[3];
        return true;
    }

    // The extremes of a convex shape inside a row band lie on its edges, so edges alone give exact spans
    void add_edge(Outline& o, float xa, float ya, float xb, float yb) const {
        if (ya > yb) {
            std::swap(xa, xb);
            std::swap(ya, yb);
        }
        const float th = static_cast<float>(tile_h_);
        const float fh = static_cast<float>(h_);
        if (yb + 1.0f < 0.0f || ya - 1.0f >= fh) return;
        const int r0 = std::max(o.y0, static_cast<int>(std::max(ya - 1.0f, 0.0f) * inv_tile_h_));
        const int r1 = std::min(o.y1, static_cast<int>(std::min(yb + 1.0f, fh - 1.0f) * inv_tile_h_));
        const float dy = yb - ya;
        if (r0 >= r1 || dy < 1e-3f) {
            for (int r = r0; r <= r1; ++r) {
                o.lo[r] = std::min(o.lo[r], std::min(xa, xb));
                o.hi[r] = std::max(o.hi[r], std::max(xa, xb));
            }
            return;
        }
        const float slope = (xb - xa) / dy;
        for (int r = r0; r <= r1; ++r) {
            const float band0 = static_cast<float>(r) * th - 1.0f;
            const float band1 = static_cast<float>(r + 1) * th + 1.0f;
            const float x0 = (band0 > ya) ? xa + (band0 - ya) * slope : xa;
            const float x1 = (band1 < yb) ? xa + (band1 - ya) * slope : xb;
            o.lo[r] = std::min(o.lo[r], std::min(x0, x1));
            o.hi[r] = std::max(o.hi[r], std::max(x0, x1));
        }
    }

    void mark_outline(const Corners& k) {
        alignas(16) float px[8], py[8];
        for (int z = 0; z < 2; ++z) {
            _mm_store_ps(px + z * 4, k.X[z]);
            _mm_store_ps(py + z * 4, k.Y[z]);
        }
        if (k.behind == 0) {
            const TileSpan r = span(k.x0, k.y0, k.x1, k.y1);
            if (r.empty()) return;
            Outline o(r.y0, r.y1);
            for (const auto& e : kBoxEdges) add_edge(o, px[e[0]], py[e[0]], px[e[1]], py[e[1]]);
            fill(o);
            return;
        }

        alignas(16) float pw[8];
        _mm_store_ps(pw, k.W[0]);
        _mm_store_ps(pw + 4, k.W[1]);
        Outline o(0, static_cast<int>(rows_) - 1);
        auto add = [&](float xa, float ya, float xb, float yb) {
            // Points on the near plane project far off screen; give up on precision before floats do
            constexpr float kMaxPx = 1e7f;
            if (std::fabs(xa) < kMaxPx && std::fabs(ya) < kMaxPx && std::fabs(xb) < kMaxPx && std::fabs(yb) < kMaxPx) {
                add_edge(o, xa, ya, xb, yb);
            } else {
                o.bad = true;
            }
        };
        float qx[12], qy[12];  // near-plane cut points
        int nq = 0;
        for (const auto& e : kBoxEdges) {
            int i = e[0], j = e[1];
            const bool bi = ((k.behind >> i) & 1) != 0;
            const bool bj = ((k.behind >> j) & 1) != 0;
            if (bi && bj) continue;
            if (!bi && !bj) {
                add(px[i] / pw[i], py[i] / pw[i], px[j] / pw[j], py[j] / pw[j]);
                continue;
            }
            if (bi) std::swap(i, j);
            const float t = (kNearW - pw[i]) / (pw[j] - pw[i]);
            qx[nq] = (px[i] + t * (px[j] - px[i])) / kNearW;
            qy[nq] = (py[i] + t * (py[j] - py[i])) / kNearW;
            add(px[i] / pw[i], py[i] / pw[i], qx[nq], qy[nq]);
            ++nq;
        }
        // Every pair of cut points includes the edges of the cut polygon
        for (int i = 0; i < nq; ++i) {
            for (int j = i + 1; j < nq; ++j) add(qx[i], qy[i], qx[j], qy[j]);
        }
        fill(o);
    }

    void fill(const Outline& o) {
        if (o.bad) {
            mark_all();
            return;
        }
        const float fw = static_cast<float>(w_);
        for (int r = o.y0; r <= o.y1; ++r) {
            const float x0 = o.lo[r] - 1.0f;
            const float x1 = o.hi[r] + 1.0f;
            if (x1 <= 0.0f || x0 >= fw || x1 < x0) continue;
            const int t0 = static_cast<int>(std::max(x0, 0.0f) * inv_tile_w_);
            const int t1 = static_cast<int>(std::min(x1, fw - 1.0f) * inv_tile_w_);
            touched_.row[r] |= low_bits(static_cast<uint32_t>(t1 - t0 + 1)) << t0;
        }
    }

    static uint64_t low_bits(uint32_t n) { return (n >= 64u) ? ~0ULL : ((1ULL << n) - 1ULL); }

    static uint32_t tile_size(uint32_t px) {
        const uint32_t t = std::max(16u, (px + kMaxTiles - 1u) / kMaxTiles);
        return (t + 7u) & ~7u;
    }

    // Tiles under a pixel rect, grown 1 px to absorb rasterizer rounding
    TileSpan span(float x0, float y0, float x1, float y1) const {
        const float fw = static_cast<float>(w_);
        const float fh = static_cast<float>(h_);
        x0 -= 1.0f;
        y0 -= 1.0f;
        x1 += 1.0f;
        y1 += 1.0f;
        if (x1 <= 0.0f || y1 <= 0.0f || x0 >= fw || y0 >= fh) return {0, 0, -1, -1};
        if (!(x0 <= x1 && y0 <= y1)) {  // NaN bounds
            return {0, 0, static_cast<int>(cols_) - 1, static_cast<int>(rows_) - 1};
        }
        return {static_cast<int>(std::max(x0, 0.0f) * inv_tile_w_), static_cast<int>(std::max(y0, 0.0f) * inv_tile_h_),
                static_cast<int>(std::min(x1, fw - 1.0f) * inv_tile_w_), static_cast<int>(std::min(y1, fh - 1.0f) * inv_tile_h_)};
    }

    bool covered(const TileSpan& r) const {
        const uint64_t bits = low_bits(static_cast<uint32_t>(r.x1 - r.x0 + 1)) << r.x0;
        for (int y = r.y0; y <= r.y1; ++y) {
            if ((touched_.row[y] & bits) != bits) return false;
        }
        return true;
    }

    void mark_tiles(const TileSpan& r) {
        const uint64_t bits = low_bits(static_cast<uint32_t>(r.x1 - r.x0 + 1)) << r.x0;
        for (int y = r.y0; y <= r.y1; ++y) touched_.row[y] |= bits;
    }

    __m128 col_[4]{};
    float inv_tile_w_ = 1.0f / 16.0f, inv_tile_h_ = 1.0f / 16.0f;
    uint32_t w_ = 1, h_ = 1;
    uint32_t tile_w_ = 16, tile_h_ = 16;
    uint32_t cols_ = 1, rows_ = 1;
    TileMask touched_{};
    TileMask history_[kHistory]{};
    bool valid_[kHistory]{};
    uint64_t frame_ = 0;
};

}  // namespace ss
