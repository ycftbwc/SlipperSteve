#include "world/chunk_mesher.hpp"

#include "render/greedy_emit.hpp"

#include <bit>
#include <sched.h>
#include <sys/resource.h>

namespace ss {

namespace {

constexpr uint32_t kInteriorBits = 0x1FFFEu;  // bits 1..16

inline bool translucent_face_visible(uint16_t st, uint16_t nst, const BlockPalette& pal) {
    const uint8_t nk = pal.kind_for_state(nst);
    return (nk == BLK_KIND_AIR) || (nk == BLK_KIND_TRANSLUCENT && (st >> 4) != (nst >> 4));
}

}  // namespace

uint64_t compute_section_visibility(const PaddedSection& sec, const BlockPalette& pal) {
    uint16_t op_occ[16][16]{};
    int opaque_count = 0;
    for (int y = 0; y < 16; ++y) {
        for (int z = 0; z < 16; ++z) {
            const uint16_t* row_ptr = &sec.blocks[PaddedSection::index(1, y + 1, z + 1)];
            uint16_t bits = 0u;
            for (int x = 0; x < 16; ++x) {
                if (pal.kind_for_state(row_ptr[x]) == BLK_KIND_OPAQUE) {
                    bits |= static_cast<uint16_t>(1u << x);
                }
            }
            op_occ[y][z] = bits;
            opaque_count += std::popcount(bits);
        }
    }

    // By Menger's Theorem, the min vertex cut between any pair of faces in a 16^3 grid is 256.
    if (opaque_count < 256) return 0xFFFFFFFFFULL;
    if (opaque_count == 4096) return 0ULL;

    uint8_t visited[4096]{};
    uint16_t bfs_q[4096];
    uint64_t vis_mask = 0;

    auto cell_idx = [](int x, int y, int z) -> uint16_t {
        return static_cast<uint16_t>((y << 8) | (z << 4) | x);
    };

    for (int sy = 0; sy < 16; ++sy) {
        for (int sz = 0; sz < 16; ++sz) {
            for (int sx = 0; sx < 16; ++sx) {
                if (sx != 0 && sx != 15 && sy != 0 && sy != 15 && sz != 0 && sz != 15) continue;
                if ((op_occ[sy][sz] & static_cast<uint16_t>(1u << sx)) != 0u) continue;
                const uint16_t start_id = cell_idx(sx, sy, sz);
                if (visited[start_id]) continue;

                uint8_t faces_touched = 0;
                int head = 0, tail = 0;
                visited[start_id] = 1;
                bfs_q[tail++] = start_id;

                while (head < tail) {
                    const uint16_t cur = bfs_q[head++];
                    const int x = cur & 15;
                    const int z = (cur >> 4) & 15;
                    const int y = (cur >> 8) & 15;

                    if (x == 15) faces_touched |= (1u << FACE_POS_X);
                    if (x == 0)  faces_touched |= (1u << FACE_NEG_X);
                    if (y == 15) faces_touched |= (1u << FACE_POS_Y);
                    if (y == 0)  faces_touched |= (1u << FACE_NEG_Y);
                    if (z == 15) faces_touched |= (1u << FACE_POS_Z);
                    if (z == 0)  faces_touched |= (1u << FACE_NEG_Z);

                    auto try_push = [&](int nx, int ny, int nz) {
                        if (nx < 0 || nx >= 16 || ny < 0 || ny >= 16 || nz < 0 || nz >= 16) return;
                        if ((op_occ[ny][nz] & static_cast<uint16_t>(1u << nx)) != 0u) return;
                        const uint16_t nid = cell_idx(nx, ny, nz);
                        if (visited[nid]) return;
                        visited[nid] = 1;
                        bfs_q[tail++] = nid;
                    };
                    try_push(x + 1, y, z);
                    try_push(x - 1, y, z);
                    try_push(x, y + 1, z);
                    try_push(x, y - 1, z);
                    try_push(x, y, z + 1);
                    try_push(x, y, z - 1);
                }

                for (int f1 = 0; f1 < 6; ++f1) {
                    if ((faces_touched & (1u << f1)) == 0) continue;
                    for (int f2 = 0; f2 < 6; ++f2) {
                        if (faces_touched & (1u << f2)) {
                            vis_mask |= (1ULL << (f1 * 6 + f2));
                        }
                    }
                }
                if (vis_mask == 0xFFFFFFFFFULL) return 0xFFFFFFFFFULL;
            }
        }
    }
    return vis_mask;
}

void greedy_mesh_section_world(
    const PaddedSection& sec,
    const BlockPalette& pal,
    std::vector<PackedQuad>& out_opaque,
    std::vector<PackedQuad>& out_translucent,
    std::vector<PackedQuad>* out_far) {
    uint32_t op_occ[18][18]{};
    uint32_t tr_occ[18][18]{};
    uint32_t any_interior_op = 0u;
    uint32_t any_interior_tr = 0u;

    for (int py = 0; py < 18; ++py) {
        const bool in_y = (py >= 1 && py <= 16);
        for (int pz = 0; pz < 18; ++pz) {
            const uint16_t* row_ptr = &sec.blocks[PaddedSection::index(0, py, pz)];
            uint32_t op_bits = 0u;
            uint32_t tr_bits = 0u;
            for (int px = 0; px < 18; ++px) {
                const uint8_t k = pal.kind_for_state(row_ptr[px]);
                const uint32_t bit = 1u << static_cast<uint32_t>(px);
                if (k == BLK_KIND_OPAQUE) op_bits |= bit;
                else if (k == BLK_KIND_TRANSLUCENT) tr_bits |= bit;
            }
            op_occ[py][pz] = op_bits;
            tr_occ[py][pz] = tr_bits;
            if (in_y && pz >= 1 && pz <= 16) {
                any_interior_op |= (op_bits & kInteriorBits);
                any_interior_tr |= (tr_bits & kInteriorBits);
            }
        }
    }
    if (any_interior_op == 0u && any_interior_tr == 0u) return;

    auto emit_opaque = [&](const uint32_t* m, uint16_t* rows, uint32_t slice, uint32_t face) {
        auto hidden = [&](uint32_t u, uint32_t v) {
            const uint16_t front = sec.blocks[greedy_front_index(face, slice, u, v)];
            return pal.kind_for_state(front) == BLK_KIND_OPAQUE && pal.color_for_state(front) != 0u;
        };
        if (out_far) {
            uint32_t soft[16 * 16];
            uint16_t far_rows[16];
            std::copy(rows, rows + 16, far_rows);
            soften_face_colors(m, rows, soft);
            emit_greedy_quads(soft, far_rows, slice, face, hidden, *out_far);
        }
        emit_greedy_quads(m, rows, slice, face, hidden, out_opaque);
    };
    // Blended quads must not overlap anything, so they never extend past exposed cells
    auto emit_translucent = [&](const uint32_t* m, uint16_t* rows, uint32_t slice, uint32_t face) {
        emit_greedy_quads(m, rows, slice, face, [](uint32_t, uint32_t) { return false; }, out_translucent);
    };

    uint32_t mask[16 * 16];
    uint16_t active[16];

    // 1. Bit-parallel opaque meshing
    if (any_interior_op != 0u) {
        uint16_t exp_px[16][16]{};
        uint16_t exp_nx[16][16]{};
        uint16_t px_slices = 0u;
        uint16_t nx_slices = 0u;
        for (uint32_t y = 0; y < 16u; ++y) {
            const int py = static_cast<int>(y) + 1;
            const uint16_t y_bit = static_cast<uint16_t>(1u << y);
            for (uint32_t z = 0; z < 16u; ++z) {
                const uint32_t row = op_occ[py][static_cast<int>(z) + 1];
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
                uint16_t act = 0u;
                while (yb != 0u) {
                    const uint32_t y = static_cast<uint32_t>(std::countr_zero(yb));
                    yb &= yb - 1u;
                    const uint32_t c = pal.color_for_state(
                        sec.blocks[PaddedSection::index(px, static_cast<int>(y) + 1, static_cast<int>(z) + 1)]);
                    if (c != 0u) {
                        mask[z * 16u + y] = c;
                        act |= static_cast<uint16_t>(1u << y);
                    }
                }
                active[z] = act;
            }
            emit_opaque(mask, active, x, FACE_POS_X);
        }
        while (nx_slices != 0u) {
            const uint32_t x = static_cast<uint32_t>(std::countr_zero(nx_slices));
            nx_slices &= nx_slices - 1u;
            const int px = static_cast<int>(x) + 1;
            for (uint32_t y = 0; y < 16u; ++y) {
                uint16_t zb = exp_nx[x][y];
                uint16_t act = 0u;
                while (zb != 0u) {
                    const uint32_t z = static_cast<uint32_t>(std::countr_zero(zb));
                    zb &= zb - 1u;
                    const uint32_t c = pal.color_for_state(
                        sec.blocks[PaddedSection::index(px, static_cast<int>(y) + 1, static_cast<int>(z) + 1)]);
                    if (c != 0u) {
                        mask[y * 16u + z] = c;
                        act |= static_cast<uint16_t>(1u << z);
                    }
                }
                active[y] = act;
            }
            emit_opaque(mask, active, x, FACE_NEG_X);
        }

        // +Y / -Y
        for (uint32_t y = 0; y < 16u; ++y) {
            const int py = static_cast<int>(y) + 1;
            uint16_t active_py[16]{};
            bool any_py = false;
            for (uint32_t z = 0; z < 16u; ++z) {
                const int pz = static_cast<int>(z) + 1;
                uint32_t bits = ((op_occ[py][pz] & ~op_occ[py + 1][pz]) & kInteriorBits) >> 1;
                if (bits == 0u) continue;
                const uint16_t z_bit = static_cast<uint16_t>(1u << z);
                const uint16_t* row_ptr = &sec.blocks[PaddedSection::index(1, py, pz)];
                while (bits != 0u) {
                    const uint32_t x = static_cast<uint32_t>(std::countr_zero(bits));
                    bits &= bits - 1u;
                    const uint32_t c = pal.color_for_state(row_ptr[x]);
                    if (c != 0u) {
                        mask[x * 16u + z] = c;
                        active_py[x] |= z_bit;
                        any_py = true;
                    }
                }
            }
            if (any_py) emit_opaque(mask, active_py, y, FACE_POS_Y);

            bool any_ny = false;
            for (uint32_t z = 0; z < 16u; ++z) {
                const int pz = static_cast<int>(z) + 1;
                uint32_t bits = ((op_occ[py][pz] & ~op_occ[py - 1][pz]) & kInteriorBits) >> 1;
                uint16_t act = 0u;
                if (bits != 0u) {
                    const uint16_t* row_ptr = &sec.blocks[PaddedSection::index(1, py, pz)];
                    while (bits != 0u) {
                        const uint32_t x = static_cast<uint32_t>(std::countr_zero(bits));
                        bits &= bits - 1u;
                        const uint32_t c = pal.color_for_state(row_ptr[x]);
                        if (c != 0u) {
                            mask[z * 16u + x] = c;
                            act |= static_cast<uint16_t>(1u << x);
                            any_ny = true;
                        }
                    }
                }
                active[z] = act;
            }
            if (any_ny) emit_opaque(mask, active, y, FACE_NEG_Y);
        }

        // +Z / -Z
        for (uint32_t z = 0; z < 16u; ++z) {
            const int pz = static_cast<int>(z) + 1;
            bool any_pz = false;
            for (uint32_t y = 0; y < 16u; ++y) {
                const int py = static_cast<int>(y) + 1;
                uint32_t bits = ((op_occ[py][pz] & ~op_occ[py][pz + 1]) & kInteriorBits) >> 1;
                uint16_t act = 0u;
                if (bits != 0u) {
                    const uint16_t* row_ptr = &sec.blocks[PaddedSection::index(1, py, pz)];
                    while (bits != 0u) {
                        const uint32_t x = static_cast<uint32_t>(std::countr_zero(bits));
                        bits &= bits - 1u;
                        const uint32_t c = pal.color_for_state(row_ptr[x]);
                        if (c != 0u) {
                            mask[y * 16u + x] = c;
                            act |= static_cast<uint16_t>(1u << x);
                            any_pz = true;
                        }
                    }
                }
                active[y] = act;
            }
            if (any_pz) emit_opaque(mask, active, z, FACE_POS_Z);

            uint16_t active_nz[16]{};
            bool any_nz = false;
            for (uint32_t y = 0; y < 16u; ++y) {
                const int py = static_cast<int>(y) + 1;
                uint32_t bits = ((op_occ[py][pz] & ~op_occ[py][pz - 1]) & kInteriorBits) >> 1;
                if (bits == 0u) continue;
                const uint16_t y_bit = static_cast<uint16_t>(1u << y);
                const uint16_t* row_ptr = &sec.blocks[PaddedSection::index(1, py, pz)];
                while (bits != 0u) {
                    const uint32_t x = static_cast<uint32_t>(std::countr_zero(bits));
                    bits &= bits - 1u;
                    const uint32_t c = pal.color_for_state(row_ptr[x]);
                    if (c != 0u) {
                        mask[x * 16u + y] = c;
                        active_nz[x] |= y_bit;
                        any_nz = true;
                    }
                }
            }
            if (any_nz) emit_opaque(mask, active_nz, z, FACE_NEG_Z);
        }
    }

    // 2. Translucent meshing (only executed when the section contains translucent blocks)
    if (any_interior_tr != 0u) {
        uint16_t exp_px[16][16]{};
        uint16_t exp_nx[16][16]{};
        uint16_t px_slices = 0u;
        uint16_t nx_slices = 0u;
        for (uint32_t y = 0; y < 16u; ++y) {
            const int py = static_cast<int>(y) + 1;
            const uint16_t y_bit = static_cast<uint16_t>(1u << y);
            for (uint32_t z = 0; z < 16u; ++z) {
                const int pz = static_cast<int>(z) + 1;
                const uint32_t tr_row = tr_occ[py][pz];
                if ((tr_row & kInteriorBits) == 0u) continue;
                const uint32_t op_row = op_occ[py][pz];
                uint32_t pos = ((tr_row & ~(op_row >> 1)) & kInteriorBits) >> 1;
                while (pos != 0u) {
                    const uint32_t x = static_cast<uint32_t>(std::countr_zero(pos));
                    pos &= pos - 1u;
                    exp_px[x][z] |= y_bit;
                    px_slices |= static_cast<uint16_t>(1u << x);
                }
                uint32_t neg = ((tr_row & ~(op_row << 1)) & kInteriorBits) >> 1;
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
            bool any = false;
            for (uint32_t z = 0; z < 16u; ++z) {
                uint16_t yb = exp_px[x][z];
                uint16_t act = 0u;
                while (yb != 0u) {
                    const uint32_t y = static_cast<uint32_t>(std::countr_zero(yb));
                    yb &= yb - 1u;
                    const uint16_t st = sec.blocks[PaddedSection::index(px, static_cast<int>(y) + 1, static_cast<int>(z) + 1)];
                    const uint16_t nst = sec.blocks[PaddedSection::index(px + 1, static_cast<int>(y) + 1, static_cast<int>(z) + 1)];
                    if (translucent_face_visible(st, nst, pal)) {
                        const uint32_t c = pal.color_for_state(st);
                        if (c != 0u) {
                            mask[z * 16u + y] = c;
                            act |= static_cast<uint16_t>(1u << y);
                            any = true;
                        }
                    }
                }
                active[z] = act;
            }
            if (any) emit_translucent(mask, active, x, FACE_POS_X);
        }
        while (nx_slices != 0u) {
            const uint32_t x = static_cast<uint32_t>(std::countr_zero(nx_slices));
            nx_slices &= nx_slices - 1u;
            const int px = static_cast<int>(x) + 1;
            bool any = false;
            for (uint32_t y = 0; y < 16u; ++y) {
                uint16_t zb = exp_nx[x][y];
                uint16_t act = 0u;
                while (zb != 0u) {
                    const uint32_t z = static_cast<uint32_t>(std::countr_zero(zb));
                    zb &= zb - 1u;
                    const uint16_t st = sec.blocks[PaddedSection::index(px, static_cast<int>(y) + 1, static_cast<int>(z) + 1)];
                    const uint16_t nst = sec.blocks[PaddedSection::index(px - 1, static_cast<int>(y) + 1, static_cast<int>(z) + 1)];
                    if (translucent_face_visible(st, nst, pal)) {
                        const uint32_t c = pal.color_for_state(st);
                        if (c != 0u) {
                            mask[y * 16u + z] = c;
                            act |= static_cast<uint16_t>(1u << z);
                            any = true;
                        }
                    }
                }
                active[y] = act;
            }
            if (any) emit_translucent(mask, active, x, FACE_NEG_X);
        }

        // +Y / -Y
        for (uint32_t y = 0; y < 16u; ++y) {
            const int py = static_cast<int>(y) + 1;
            uint16_t active_py[16]{};
            bool any_py = false;
            for (uint32_t z = 0; z < 16u; ++z) {
                const int pz = static_cast<int>(z) + 1;
                uint32_t bits = ((tr_occ[py][pz] & ~op_occ[py + 1][pz]) & kInteriorBits) >> 1;
                if (bits == 0u) continue;
                const uint16_t z_bit = static_cast<uint16_t>(1u << z);
                const uint16_t* row_ptr = &sec.blocks[PaddedSection::index(1, py, pz)];
                const uint16_t* nb_ptr = &sec.blocks[PaddedSection::index(1, py + 1, pz)];
                while (bits != 0u) {
                    const uint32_t x = static_cast<uint32_t>(std::countr_zero(bits));
                    bits &= bits - 1u;
                    const uint16_t st = row_ptr[x];
                    if (translucent_face_visible(st, nb_ptr[x], pal)) {
                        const uint32_t c = pal.color_for_state(st);
                        if (c != 0u) {
                            mask[x * 16u + z] = c;
                            active_py[x] |= z_bit;
                            any_py = true;
                        }
                    }
                }
            }
            if (any_py) emit_translucent(mask, active_py, y, FACE_POS_Y);

            bool any_ny = false;
            for (uint32_t z = 0; z < 16u; ++z) {
                const int pz = static_cast<int>(z) + 1;
                uint32_t bits = ((tr_occ[py][pz] & ~op_occ[py - 1][pz]) & kInteriorBits) >> 1;
                uint16_t act = 0u;
                if (bits != 0u) {
                    const uint16_t* row_ptr = &sec.blocks[PaddedSection::index(1, py, pz)];
                    const uint16_t* nb_ptr = &sec.blocks[PaddedSection::index(1, py - 1, pz)];
                    while (bits != 0u) {
                        const uint32_t x = static_cast<uint32_t>(std::countr_zero(bits));
                        bits &= bits - 1u;
                        const uint16_t st = row_ptr[x];
                        if (translucent_face_visible(st, nb_ptr[x], pal)) {
                            const uint32_t c = pal.color_for_state(st);
                            if (c != 0u) {
                                mask[z * 16u + x] = c;
                                act |= static_cast<uint16_t>(1u << x);
                                any_ny = true;
                            }
                        }
                    }
                }
                active[z] = act;
            }
            if (any_ny) emit_translucent(mask, active, y, FACE_NEG_Y);
        }

        // +Z / -Z
        for (uint32_t z = 0; z < 16u; ++z) {
            const int pz = static_cast<int>(z) + 1;
            bool any_pz = false;
            for (uint32_t y = 0; y < 16u; ++y) {
                const int py = static_cast<int>(y) + 1;
                uint32_t bits = ((tr_occ[py][pz] & ~op_occ[py][pz + 1]) & kInteriorBits) >> 1;
                uint16_t act = 0u;
                if (bits != 0u) {
                    const uint16_t* row_ptr = &sec.blocks[PaddedSection::index(1, py, pz)];
                    const uint16_t* nb_ptr = &sec.blocks[PaddedSection::index(1, py, pz + 1)];
                    while (bits != 0u) {
                        const uint32_t x = static_cast<uint32_t>(std::countr_zero(bits));
                        bits &= bits - 1u;
                        const uint16_t st = row_ptr[x];
                        if (translucent_face_visible(st, nb_ptr[x], pal)) {
                            const uint32_t c = pal.color_for_state(st);
                            if (c != 0u) {
                                mask[y * 16u + x] = c;
                                act |= static_cast<uint16_t>(1u << x);
                                any_pz = true;
                            }
                        }
                    }
                }
                active[y] = act;
            }
            if (any_pz) emit_translucent(mask, active, z, FACE_POS_Z);

            uint16_t active_nz[16]{};
            bool any_nz = false;
            for (uint32_t y = 0; y < 16u; ++y) {
                const int py = static_cast<int>(y) + 1;
                uint32_t bits = ((tr_occ[py][pz] & ~op_occ[py][pz - 1]) & kInteriorBits) >> 1;
                if (bits == 0u) continue;
                const uint16_t y_bit = static_cast<uint16_t>(1u << y);
                const uint16_t* row_ptr = &sec.blocks[PaddedSection::index(1, py, pz)];
                const uint16_t* nb_ptr = &sec.blocks[PaddedSection::index(1, py, pz - 1)];
                while (bits != 0u) {
                    const uint32_t x = static_cast<uint32_t>(std::countr_zero(bits));
                    bits &= bits - 1u;
                    const uint16_t st = row_ptr[x];
                    if (translucent_face_visible(st, nb_ptr[x], pal)) {
                        const uint32_t c = pal.color_for_state(st);
                        if (c != 0u) {
                            mask[x * 16u + y] = c;
                            active_nz[x] |= y_bit;
                            any_nz = true;
                        }
                    }
                }
            }
            if (any_nz) emit_translucent(mask, active_nz, z, FACE_NEG_Z);
        }
    }
}

ChunkMesherPool::~ChunkMesherPool() {
    stop();
}

void ChunkMesherPool::start(const BlockPalette* palette, size_t num_threads) {
    stop();
    palette_ = palette;
    stop_flag_.store(false, std::memory_order_release);
    workers_.reserve(num_threads);
    for (size_t i = 0; i < num_threads; ++i) {
        workers_.emplace_back(&ChunkMesherPool::worker_loop, this);
    }
}

void ChunkMesherPool::stop() {
    stop_flag_.store(true, std::memory_order_release);
    job_cv_.notify_all();
    for (auto& th : workers_) {
        if (th.joinable()) th.join();
    }
    workers_.clear();
    clear_queues();
}

void ChunkMesherPool::clear_queues() {
    {
        std::lock_guard<std::mutex> lk(job_mu_);
        job_queue_.clear();
    }
    {
        std::lock_guard<std::mutex> lk(done_mu_);
        done_queue_.clear();
    }
}

void ChunkMesherPool::enqueue(MeshJob&& job) {
    {
        std::lock_guard<std::mutex> lk(job_mu_);
        job_queue_.push_back(std::move(job));
    }
    job_cv_.notify_one();
}

void ChunkMesherPool::drain_completed(size_t max_count, std::vector<CompletedMesh>& out) {
    out.clear();
    std::lock_guard<std::mutex> lk(done_mu_);
    while (!done_queue_.empty() && out.size() < max_count) {
        out.push_back(std::move(done_queue_.front()));
        done_queue_.pop_front();
    }
}

size_t ChunkMesherPool::pending_jobs() const {
    std::lock_guard<std::mutex> lk(job_mu_);
    return job_queue_.size();
}

void ChunkMesherPool::worker_loop() {
    setpriority(PRIO_PROCESS, 0, 10);
#ifdef SCHED_BATCH
    {
        struct sched_param sp{};
        sched_setscheduler(0, SCHED_BATCH, &sp);
    }
#endif
    while (true) {
        MeshJob job;
        {
            std::unique_lock<std::mutex> lk(job_mu_);
            job_cv_.wait(lk, [&]() {
                return stop_flag_.load(std::memory_order_acquire) || !job_queue_.empty();
            });
            if (stop_flag_.load(std::memory_order_acquire)) break;
            job = std::move(job_queue_.front());
            job_queue_.pop_front();
        }

        CompletedMesh done;
        done.key = job.key;
        done.generation = job.generation;
        done.opaque_quads.reserve(256);
        done.vis_mask = compute_section_visibility(job.padded, *palette_);
        greedy_mesh_section_world(job.padded, *palette_, done.opaque_quads, done.translucent_quads, &done.far_quads);
        if (done.far_quads.size() * 5u > done.opaque_quads.size() * 4u) std::vector<PackedQuad>().swap(done.far_quads);

        {
            std::lock_guard<std::mutex> lk(done_mu_);
            done_queue_.push_back(std::move(done));
        }
    }
}

}  // namespace ss
