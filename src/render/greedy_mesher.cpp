#include "render/greedy_mesher.hpp"

#include <cstring>

namespace ss {

namespace {

inline uint32_t lookup_color(uint16_t id, const uint32_t* palette, size_t palette_size) {
    if (id == 0 || static_cast<size_t>(id) >= palette_size) return 0u;
    return palette[id];
}

// Emits greedy-merged quads for one 16x16 slice mask[v * 16 + u].
inline void emit_greedy_mask(
    uint32_t* mask,
    uint32_t slice,
    uint32_t face,
    std::vector<PackedQuad>& out) {
    for (uint32_t v = 0; v < 16u; ++v) {
        for (uint32_t u = 0; u < 16u;) {
            const uint32_t color = mask[v * 16u + u];
            if (color == 0u) {
                ++u;
                continue;
            }

            uint32_t w = 1u;
            while (u + w < 16u && mask[v * 16u + (u + w)] == color) {
                ++w;
            }

            uint32_t h = 1u;
            while (v + h < 16u) {
                bool row_match = true;
                const uint32_t* row = &mask[(v + h) * 16u + u];
                for (uint32_t k = 0; k < w; ++k) {
                    if (row[k] != color) {
                        row_match = false;
                        break;
                    }
                }
                if (!row_match) break;
                ++h;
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

            for (uint32_t dv = 0; dv < h; ++dv) {
                std::memset(&mask[(v + dv) * 16u + u], 0, w * sizeof(uint32_t));
            }
            u += w;
        }
    }
}

}  // namespace

void greedy_mesh_section(
    const PaddedSection& sec,
    const uint32_t* palette,
    size_t palette_size,
    std::vector<PackedQuad>& out) {
    uint32_t mask[16 * 16];

    // +X (u=y, v=z) and -X (u=z, v=y)
    for (uint32_t x = 0; x < 16u; ++x) {
        const int px = static_cast<int>(x) + 1;
        // +X
        bool any = false;
        for (uint32_t z = 0; z < 16u; ++z) {
            for (uint32_t y = 0; y < 16u; ++y) {
                const uint32_t c = lookup_color(
                    sec.blocks[PaddedSection::index(px, static_cast<int>(y) + 1, static_cast<int>(z) + 1)],
                    palette, palette_size);
                const uint32_t nb = lookup_color(
                    sec.blocks[PaddedSection::index(px + 1, static_cast<int>(y) + 1, static_cast<int>(z) + 1)],
                    palette, palette_size);
                const uint32_t m = (c != 0u && nb == 0u) ? c : 0u;
                mask[z * 16u + y] = m;
                any |= (m != 0u);
            }
        }
        if (any) emit_greedy_mask(mask, x, FACE_POS_X, out);

        // -X
        any = false;
        for (uint32_t y = 0; y < 16u; ++y) {
            for (uint32_t z = 0; z < 16u; ++z) {
                const uint32_t c = lookup_color(
                    sec.blocks[PaddedSection::index(px, static_cast<int>(y) + 1, static_cast<int>(z) + 1)],
                    palette, palette_size);
                const uint32_t nb = lookup_color(
                    sec.blocks[PaddedSection::index(px - 1, static_cast<int>(y) + 1, static_cast<int>(z) + 1)],
                    palette, palette_size);
                const uint32_t m = (c != 0u && nb == 0u) ? c : 0u;
                mask[y * 16u + z] = m;
                any |= (m != 0u);
            }
        }
        if (any) emit_greedy_mask(mask, x, FACE_NEG_X, out);
    }

    // +Y (u=z, v=x) and -Y (u=x, v=z)
    for (uint32_t y = 0; y < 16u; ++y) {
        const int py = static_cast<int>(y) + 1;
        // +Y
        bool any = false;
        for (uint32_t x = 0; x < 16u; ++x) {
            for (uint32_t z = 0; z < 16u; ++z) {
                const uint32_t c = lookup_color(
                    sec.blocks[PaddedSection::index(static_cast<int>(x) + 1, py, static_cast<int>(z) + 1)],
                    palette, palette_size);
                const uint32_t nb = lookup_color(
                    sec.blocks[PaddedSection::index(static_cast<int>(x) + 1, py + 1, static_cast<int>(z) + 1)],
                    palette, palette_size);
                const uint32_t m = (c != 0u && nb == 0u) ? c : 0u;
                mask[x * 16u + z] = m;
                any |= (m != 0u);
            }
        }
        if (any) emit_greedy_mask(mask, y, FACE_POS_Y, out);

        // -Y
        any = false;
        for (uint32_t z = 0; z < 16u; ++z) {
            for (uint32_t x = 0; x < 16u; ++x) {
                const uint32_t c = lookup_color(
                    sec.blocks[PaddedSection::index(static_cast<int>(x) + 1, py, static_cast<int>(z) + 1)],
                    palette, palette_size);
                const uint32_t nb = lookup_color(
                    sec.blocks[PaddedSection::index(static_cast<int>(x) + 1, py - 1, static_cast<int>(z) + 1)],
                    palette, palette_size);
                const uint32_t m = (c != 0u && nb == 0u) ? c : 0u;
                mask[z * 16u + x] = m;
                any |= (m != 0u);
            }
        }
        if (any) emit_greedy_mask(mask, y, FACE_NEG_Y, out);
    }

    // +Z (u=x, v=y) and -Z (u=y, v=x)
    for (uint32_t z = 0; z < 16u; ++z) {
        const int pz = static_cast<int>(z) + 1;
        // +Z
        bool any = false;
        for (uint32_t y = 0; y < 16u; ++y) {
            for (uint32_t x = 0; x < 16u; ++x) {
                const uint32_t c = lookup_color(
                    sec.blocks[PaddedSection::index(static_cast<int>(x) + 1, static_cast<int>(y) + 1, pz)],
                    palette, palette_size);
                const uint32_t nb = lookup_color(
                    sec.blocks[PaddedSection::index(static_cast<int>(x) + 1, static_cast<int>(y) + 1, pz + 1)],
                    palette, palette_size);
                const uint32_t m = (c != 0u && nb == 0u) ? c : 0u;
                mask[y * 16u + x] = m;
                any |= (m != 0u);
            }
        }
        if (any) emit_greedy_mask(mask, z, FACE_POS_Z, out);

        // -Z
        any = false;
        for (uint32_t x = 0; x < 16u; ++x) {
            for (uint32_t y = 0; y < 16u; ++y) {
                const uint32_t c = lookup_color(
                    sec.blocks[PaddedSection::index(static_cast<int>(x) + 1, static_cast<int>(y) + 1, pz)],
                    palette, palette_size);
                const uint32_t nb = lookup_color(
                    sec.blocks[PaddedSection::index(static_cast<int>(x) + 1, static_cast<int>(y) + 1, pz - 1)],
                    palette, palette_size);
                const uint32_t m = (c != 0u && nb == 0u) ? c : 0u;
                mask[x * 16u + y] = m;
                any |= (m != 0u);
            }
        }
        if (any) emit_greedy_mask(mask, z, FACE_NEG_Z, out);
    }
}

}  // namespace ss
