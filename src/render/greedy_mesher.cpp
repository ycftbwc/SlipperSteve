#include "render/greedy_mesher.hpp"

#include <bit>

namespace ss {

namespace {

constexpr uint32_t kInteriorBits = 0x1FFFEu;  // bits 1..16

inline uint32_t lookup_color(uint16_t id, const uint32_t* palette, size_t palette_size) {
    if (id == 0 || static_cast<size_t>(id) >= palette_size) return 0u;
    return palette[id];
}

// Emits greedy-merged quads using 16-bit row occupancy masks (zero memset).
inline void emit_greedy_mask_bits(
    const uint32_t* mask,
    uint16_t active_rows[16],
    uint32_t slice,
    uint32_t face,
    std::vector<PackedQuad>& out) {
    for (uint32_t v = 0; v < 16u; ++v) {
        uint16_t row_bits = active_rows[v];
        while (row_bits != 0u) {
            const uint32_t u = static_cast<uint32_t>(std::countr_zero(row_bits));
            const uint32_t color = mask[v * 16u + u];

            uint32_t w = 1u;
            uint32_t span_bits = (1u << u);
            while (u + w < 16u) {
                const uint32_t next_bit = (1u << (u + w));
                if ((row_bits & next_bit) == 0u || mask[v * 16u + (u + w)] != color) {
                    break;
                }
                span_bits |= next_bit;
                ++w;
            }

            uint32_t h = 1u;
            while (v + h < 16u) {
                if ((active_rows[v + h] & span_bits) != span_bits) {
                    break;
                }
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

            const uint16_t clear_mask = static_cast<uint16_t>(~span_bits);
            row_bits &= clear_mask;
            active_rows[v] = row_bits;
            for (uint32_t dv = 1u; dv < h; ++dv) {
                active_rows[v + dv] &= clear_mask;
            }
        }
    }
}

}  // namespace

void greedy_mesh_section(
    const PaddedSection& sec,
    const uint32_t* palette,
    size_t palette_size,
    std::vector<PackedQuad>& out) {
    uint32_t occ[18][18]{};
    uint32_t interior_any = 0u;
    for (int py = 0; py < 18; ++py) {
        const bool in_y = (py >= 1 && py <= 16);
        for (int pz = 0; pz < 18; ++pz) {
            const uint16_t* row_ptr = &sec.blocks[PaddedSection::index(0, py, pz)];
            uint32_t bits = 0u;
            for (int px = 0; px < 18; ++px) {
                if (lookup_color(row_ptr[px], palette, palette_size) != 0u) {
                    bits |= (1u << static_cast<uint32_t>(px));
                }
            }
            occ[py][pz] = bits;
            if (in_y && pz >= 1 && pz <= 16) {
                interior_any |= (bits & kInteriorBits);
            }
        }
    }
    if (interior_any == 0u) return;

    uint32_t mask[16 * 16];
    uint16_t active[16];

    // +X (u=y, v=z) and -X (u=z, v=y) via bit-parallel shift along X
    uint16_t exp_px[16][16]{};
    uint16_t exp_nx[16][16]{};
    uint16_t px_slices = 0u;
    uint16_t nx_slices = 0u;
    for (uint32_t y = 0; y < 16u; ++y) {
        const int py = static_cast<int>(y) + 1;
        const uint16_t y_bit = static_cast<uint16_t>(1u << y);
        for (uint32_t z = 0; z < 16u; ++z) {
            const uint32_t row = occ[py][static_cast<int>(z) + 1];
            uint32_t pos = ((row & ~(row >> 1)) & kInteriorBits) >> 1;
            while (pos != 0u) {
                const uint32_t x = static_cast<uint32_t>(std::countr_zero(pos));
                pos &= pos - 1u;
                exp_px[x][z] |= y_bit;
                px_slices |= static_cast<uint16_t>(1u << x);
            }
            uint32_t neg = ((row & ~(row << 1)) & kInteriorBits) >> 1;
            const uint16_t z_bit = static_cast<uint16_t>(1u << z);
            while (neg != 0u) {
                const uint32_t x = static_cast<uint32_t>(std::countr_zero(neg));
                neg &= neg - 1u;
                exp_nx[x][y] |= z_bit;
                nx_slices |= static_cast<uint16_t>(1u << x);
            }
        }
    }
    while (px_slices != 0u) {
        const uint32_t x = static_cast<uint32_t>(std::countr_zero(px_slices));
        px_slices &= px_slices - 1u;
        const int px = static_cast<int>(x) + 1;
        for (uint32_t z = 0; z < 16u; ++z) {
            uint16_t yb = exp_px[x][z];
            active[z] = yb;
            while (yb != 0u) {
                const uint32_t y = static_cast<uint32_t>(std::countr_zero(yb));
                yb &= yb - 1u;
                mask[z * 16u + y] = lookup_color(
                    sec.blocks[PaddedSection::index(px, static_cast<int>(y) + 1, static_cast<int>(z) + 1)],
                    palette, palette_size);
            }
        }
        emit_greedy_mask_bits(mask, active, x, FACE_POS_X, out);
    }
    while (nx_slices != 0u) {
        const uint32_t x = static_cast<uint32_t>(std::countr_zero(nx_slices));
        nx_slices &= nx_slices - 1u;
        const int px = static_cast<int>(x) + 1;
        for (uint32_t y = 0; y < 16u; ++y) {
            uint16_t zb = exp_nx[x][y];
            active[y] = zb;
            while (zb != 0u) {
                const uint32_t z = static_cast<uint32_t>(std::countr_zero(zb));
                zb &= zb - 1u;
                mask[y * 16u + z] = lookup_color(
                    sec.blocks[PaddedSection::index(px, static_cast<int>(y) + 1, static_cast<int>(z) + 1)],
                    palette, palette_size);
            }
        }
        emit_greedy_mask_bits(mask, active, x, FACE_NEG_X, out);
    }

    // +Y (u=z, v=x) and -Y (u=x, v=z)
    for (uint32_t y = 0; y < 16u; ++y) {
        const int py = static_cast<int>(y) + 1;
        uint16_t active_py[16]{};
        bool any_py = false;
        for (uint32_t z = 0; z < 16u; ++z) {
            const int pz = static_cast<int>(z) + 1;
            uint32_t bits = ((occ[py][pz] & ~occ[py + 1][pz]) & kInteriorBits) >> 1;
            if (bits == 0u) continue;
            any_py = true;
            const uint16_t z_bit = static_cast<uint16_t>(1u << z);
            const uint16_t* row_ptr = &sec.blocks[PaddedSection::index(1, py, pz)];
            while (bits != 0u) {
                const uint32_t x = static_cast<uint32_t>(std::countr_zero(bits));
                bits &= bits - 1u;
                mask[x * 16u + z] = lookup_color(row_ptr[x], palette, palette_size);
                active_py[x] |= z_bit;
            }
        }
        if (any_py) emit_greedy_mask_bits(mask, active_py, y, FACE_POS_Y, out);

        bool any_ny = false;
        for (uint32_t z = 0; z < 16u; ++z) {
            const int pz = static_cast<int>(z) + 1;
            uint32_t bits = ((occ[py][pz] & ~occ[py - 1][pz]) & kInteriorBits) >> 1;
            active[z] = static_cast<uint16_t>(bits);
            if (bits == 0u) continue;
            any_ny = true;
            const uint16_t* row_ptr = &sec.blocks[PaddedSection::index(1, py, pz)];
            while (bits != 0u) {
                const uint32_t x = static_cast<uint32_t>(std::countr_zero(bits));
                bits &= bits - 1u;
                mask[z * 16u + x] = lookup_color(row_ptr[x], palette, palette_size);
            }
        }
        if (any_ny) emit_greedy_mask_bits(mask, active, y, FACE_NEG_Y, out);
    }

    // +Z (u=x, v=y) and -Z (u=y, v=x)
    for (uint32_t z = 0; z < 16u; ++z) {
        const int pz = static_cast<int>(z) + 1;
        bool any_pz = false;
        for (uint32_t y = 0; y < 16u; ++y) {
            const int py = static_cast<int>(y) + 1;
            uint32_t bits = ((occ[py][pz] & ~occ[py][pz + 1]) & kInteriorBits) >> 1;
            active[y] = static_cast<uint16_t>(bits);
            if (bits == 0u) continue;
            any_pz = true;
            const uint16_t* row_ptr = &sec.blocks[PaddedSection::index(1, py, pz)];
            while (bits != 0u) {
                const uint32_t x = static_cast<uint32_t>(std::countr_zero(bits));
                bits &= bits - 1u;
                mask[y * 16u + x] = lookup_color(row_ptr[x], palette, palette_size);
            }
        }
        if (any_pz) emit_greedy_mask_bits(mask, active, z, FACE_POS_Z, out);

        uint16_t active_nz[16]{};
        bool any_nz = false;
        for (uint32_t y = 0; y < 16u; ++y) {
            const int py = static_cast<int>(y) + 1;
            uint32_t bits = ((occ[py][pz] & ~occ[py][pz - 1]) & kInteriorBits) >> 1;
            if (bits == 0u) continue;
            any_nz = true;
            const uint16_t y_bit = static_cast<uint16_t>(1u << y);
            const uint16_t* row_ptr = &sec.blocks[PaddedSection::index(1, py, pz)];
            while (bits != 0u) {
                const uint32_t x = static_cast<uint32_t>(std::countr_zero(bits));
                bits &= bits - 1u;
                mask[x * 16u + y] = lookup_color(row_ptr[x], palette, palette_size);
                active_nz[x] |= y_bit;
            }
        }
        if (any_nz) emit_greedy_mask_bits(mask, active_nz, z, FACE_NEG_Z, out);
    }
}

}  // namespace ss
