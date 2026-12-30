#pragma once

#include "render/greedy_mesher.hpp"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ss {

/// PaddedSection index of the block in front of face cell (u, v) of a slice.
inline size_t greedy_front_index(uint32_t face, uint32_t slice, uint32_t u, uint32_t v) {
    const int s = static_cast<int>(slice) + 1;
    const int a = static_cast<int>(u) + 1;
    const int b = static_cast<int>(v) + 1;
    switch (face) {
        case FACE_POS_X: return PaddedSection::index(s + 1, a, b);
        case FACE_NEG_X: return PaddedSection::index(s - 1, b, a);
        case FACE_POS_Y: return PaddedSection::index(b, s + 1, a);
        case FACE_NEG_Y: return PaddedSection::index(a, s - 1, b);
        case FACE_POS_Z: return PaddedSection::index(a, b, s + 1);
        default:         return PaddedSection::index(b, a, s - 1);
    }
}

/// Greedy-merges the exposed cells of one 16x16 face slice into quads.
///
/// `hidden(u, v)` reports cells whose front block is opaque. The face plane cannot be seen there, so quads
/// may run across them to join same-colored cells on the far side. Runs are trimmed to end on exposed cells.
template <typename HiddenFn>
inline void emit_greedy_quads(
    const uint32_t* mask, uint16_t active_rows[16], uint32_t slice, uint32_t face,
    HiddenFn&& hidden, std::vector<PackedQuad>& out) {
    for (uint32_t v = 0; v < 16u; ++v) {
        while (active_rows[v] != 0u) {
            const uint32_t row_bits = active_rows[v];
            const uint32_t u = static_cast<uint32_t>(std::countr_zero(row_bits));
            const uint32_t color = mask[v * 16u + u];

            uint32_t w = 1u;
            for (uint32_t k = u + 1u; k < 16u; ++k) {
                if ((row_bits >> k) & 1u) {
                    if (mask[v * 16u + k] != color) break;
                    w = k - u + 1u;
                } else if ((row_bits >> k) == 0u || !hidden(k, v)) {
                    break;
                }
            }

            uint32_t h = 1u;
            for (uint32_t r = v + 1u; r < 16u; ++r) {
                const uint32_t bits = active_rows[r];
                bool fits = true;
                bool any = false;
                for (uint32_t k = u; k < u + w; ++k) {
                    if ((bits >> k) & 1u) {
                        any = true;
                        fits = (mask[r * 16u + k] == color);
                    } else {
                        fits = hidden(k, r);
                    }
                    if (!fits) break;
                }
                if (!fits) break;
                if (any) h = r - v + 1u;
            }

            uint32_t x = 0, y = 0, z = 0;
            switch (face) {
                case FACE_POS_X: x = slice; y = u;     z = v;     break;
                case FACE_NEG_X: x = slice; y = v;     z = u;     break;
                case FACE_POS_Y: x = v;     y = slice; z = u;     break;
                case FACE_NEG_Y: x = u;     y = slice; z = v;     break;
                case FACE_POS_Z: x = u;     y = v;     z = slice; break;
                case FACE_NEG_Z: x = v;     y = u;     z = slice; break;
                default: break;
            }
            out.push_back(pack_quad(x, y, z, w, h, face, 0u, 0u, color));

            const uint16_t keep = static_cast<uint16_t>(~(((1u << w) - 1u) << u));
            for (uint32_t r = v; r < v + h; ++r) active_rows[r] &= keep;
        }
    }
}

}  // namespace ss
