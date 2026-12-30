#include "render/greedy_mesher.hpp"

#include "render/greedy_emit.hpp"

#include <bit>

namespace ss {

namespace {

constexpr uint32_t kInteriorBits = 0x1FFFEu;  // bits 1..16

inline uint32_t lookup_color(uint16_t id, const uint32_t* palette, size_t palette_size) {
    if (id == 0 || static_cast<size_t>(id) >= palette_size) return 0u;
    return palette[id];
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

    auto emit = [&](const uint32_t* m, uint16_t* rows, uint32_t slice, uint32_t face) {
        emit_greedy_quads(m, rows, slice, face, [&](uint32_t u, uint32_t v) {
            return lookup_color(sec.blocks[greedy_front_index(face, slice, u, v)], palette, palette_size) != 0u;
        }, out);
    };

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
        emit(mask, active, x, FACE_POS_X);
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
        emit(mask, active, x, FACE_NEG_X);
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
        if (any_py) emit(mask, active_py, y, FACE_POS_Y);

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
        if (any_ny) emit(mask, active, y, FACE_NEG_Y);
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
        if (any_pz) emit(mask, active, z, FACE_POS_Z);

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
        if (any_nz) emit(mask, active_nz, z, FACE_NEG_Z);
    }
}

}  // namespace ss
