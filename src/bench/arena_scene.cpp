#include "bench/arena_scene.hpp"

#include "core/clock.hpp"
#include "render/greedy_mesher.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>
#include <vector>

namespace ss {

namespace {

constexpr uint32_t rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    return static_cast<uint32_t>(r) |
           (static_cast<uint32_t>(g) << 8) |
           (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(a) << 24);
}

enum BlockId : uint16_t {
    BLK_AIR = 0,
    BLK_STONE = 1,
    BLK_GRASS = 2,
    BLK_DIRT = 3,
    BLK_SANDSTONE = 4,
    BLK_PLANKS = 5,
    BLK_COBBLE = 6,
    BLK_OBSIDIAN = 7,
    BLK_WOOL_RED = 8,
    BLK_WOOL_BLUE = 9,
    BLK_WOOL_YELLOW = 10,
    BLK_WOOL_GREEN = 11,
    BLK_QUARTZ = 12,
    BLK_GOLD = 13,
    BLK_EMERALD = 14,
    BLK_ENDSTONE = 15,
};

constexpr uint32_t kPalette[16] = {
    0u,
    rgba(128, 128, 132),  // stone
    rgba(86, 168, 70),    // grass
    rgba(134, 96, 67),    // dirt
    rgba(218, 209, 158),  // sandstone
    rgba(162, 130, 78),   // planks
    rgba(112, 112, 112),  // cobble
    rgba(36, 26, 52),     // obsidian
    rgba(202, 54, 48),    // wool red
    rgba(52, 82, 198),    // wool blue
    rgba(232, 204, 52),   // wool yellow
    rgba(64, 158, 56),    // wool green
    rgba(232, 228, 220),  // quartz
    rgba(242, 204, 56),   // gold
    rgba(48, 208, 108),   // emerald
    rgba(220, 222, 164),  // endstone
};

// Sections span y = [48..95] (3 vertical 16x16x16 sections per chunk column).
constexpr int kMinSecY = 3;
constexpr int kSecYCount = 3;
constexpr int kMinWorldY = kMinSecY * 16;  // 48
constexpr int kWorldHeight = kSecYCount * 16;  // 48

struct ChunkColumn {
    uint16_t blocks[kWorldHeight * 16 * 16]{};
    bool section_non_empty[kSecYCount]{};

    static inline size_t idx(int lx, int ly, int lz) {
        return static_cast<size_t>((ly * 16 + lz) * 16 + lx);
    }

    void set(int lx, int ly_rel, int lz, uint16_t id) {
        if (ly_rel < 0 || ly_rel >= kWorldHeight || id == BLK_AIR) return;
        blocks[idx(lx, ly_rel, lz)] = id;
        section_non_empty[ly_rel >> 4] = true;
    }

    uint16_t get(int lx, int ly_rel, int lz) const {
        if (ly_rel < 0 || ly_rel >= kWorldHeight) return BLK_AIR;
        return blocks[idx(lx, ly_rel, lz)];
    }
};

struct IslandSpec {
    int cx;
    int cz;
    int radius;
    uint16_t team_wool;
};

void build_arena_specs(int render_distance, std::vector<IslandSpec>& islands) {
    islands.clear();
    const int max_block = render_distance * 16 - 12;
    const int rings[] = {56, 104, 152};
    const uint16_t wools[4] = {BLK_WOOL_RED, BLK_WOOL_BLUE, BLK_WOOL_YELLOW, BLK_WOOL_GREEN};
    constexpr float kPi = 3.14159265358979323846f;

    for (int r_idx = 0; r_idx < 3; ++r_idx) {
        const int dist = rings[r_idx];
        if (dist > max_block) break;
        const int count = (r_idx == 0) ? 8 : 12;
        for (int i = 0; i < count; ++i) {
            const float ang = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(count) +
                              static_cast<float>(r_idx) * 0.25f;
            const int ix = static_cast<int>(std::lround(std::cos(ang) * static_cast<float>(dist)));
            const int iz = static_cast<int>(std::lround(std::sin(ang) * static_cast<float>(dist)));
            islands.push_back({ix, iz, 9, wools[i & 3]});
        }
    }
}

void populate_chunk_column(int chunk_x, int chunk_z, const std::vector<IslandSpec>& islands, ChunkColumn& col) {
    const int base_x = chunk_x * 16;
    const int base_z = chunk_z * 16;
    const int max_x = base_x + 15;
    const int max_z = base_z + 15;

    // Pre-filter islands overlapping this 16x16 chunk column
    IslandSpec local_islands[32];
    int local_count = 0;
    for (const IslandSpec& isl : islands) {
        const int r = isl.radius + 2;
        if (max_x >= isl.cx - r && base_x <= isl.cx + r &&
            max_z >= isl.cz - r && base_z <= isl.cz + r) {
            if (local_count < 32) {
                local_islands[local_count++] = isl;
            }
        }
    }

    const bool has_mid = (max_x >= -26 && base_x <= 26 && max_z >= -26 && base_z <= 26);
    const bool has_cardinal_bridge =
        ((max_z >= -1 && base_z <= 1) && (max_x >= 22 || base_x <= -22) && (base_x <= 145 && max_x >= -145)) ||
        ((max_x >= -1 && base_x <= 1) && (max_z >= 22 || base_z <= -22) && (base_z <= 145 && max_z >= -145));
    const bool has_diag_bridge =
        (std::max(std::abs(base_x), std::abs(max_x)) >= 18 && std::min(std::abs(base_x), std::abs(max_x)) <= 108 &&
         std::max(std::abs(base_z), std::abs(max_z)) >= 18 && std::min(std::abs(base_z), std::abs(max_z)) <= 108);

    if (!has_mid && !has_cardinal_bridge && !has_diag_bridge && local_count == 0) {
        return;
    }

    // Helper: set using absolute world Y in [48..95]
    auto set_world = [&](int lx, int wy, int lz, uint16_t id) {
        col.set(lx, wy - kMinWorldY, lz, id);
    };

    for (int lz = 0; lz < 16; ++lz) {
        const int wz = base_z + lz;
        for (int lx = 0; lx < 16; ++lx) {
            const int wx = base_x + lx;
            const int r2_mid = wx * wx + wz * wz;

            // 1. Central mid island (radius 24)
            if (has_mid && r2_mid <= 24 * 24) {
                const float dist = std::sqrt(static_cast<float>(r2_mid));
                const int depth = static_cast<int>(12.0f * (1.0f - (dist / 25.0f) * (dist / 25.0f)));
                const int top_y = 63;
                const int bot_y = std::max(kMinWorldY, top_y - depth);
                for (int y = bot_y; y < top_y; ++y) {
                    set_world(lx, y, lz, (y >= top_y - 2) ? BLK_DIRT : BLK_STONE);
                }
                set_world(lx, top_y, lz, (dist < 10.0f) ? BLK_SANDSTONE : BLK_GRASS);

                // Central emerald monument + obsidian ring
                if (r2_mid <= 4) {
                    for (int y = 64; y <= 73; ++y) {
                        set_world(lx, y, lz, (y == 73) ? BLK_EMERALD : BLK_QUARTZ);
                    }
                } else if (r2_mid >= 25 && r2_mid <= 36 && ((wx + wz) & 1) == 0) {
                    for (int y = 64; y <= 66; ++y) set_world(lx, y, lz, BLK_COBBLE);
                }

                // 4 corner PvP pillars & diagonal walls
                const int ax = std::abs(wx);
                const int az = std::abs(wz);
                if (ax >= 13 && ax <= 15 && az >= 13 && az <= 15) {
                    for (int y = 64; y <= 78; ++y) {
                        set_world(lx, y, lz, (y == 78) ? BLK_GOLD : BLK_OBSIDIAN);
                    }
                } else if ((ax == 19 || az == 19) && r2_mid <= 22 * 22 && ((wx ^ wz) & 3) != 0) {
                    set_world(lx, 64, lz, BLK_COBBLE);
                    set_world(lx, 65, lz, BLK_COBBLE);
                }
            }

            // 2. Cardinal + diagonal wool PvP bridges from mid outward
            if (has_cardinal_bridge) {
                const int ax = std::abs(wx);
                const int az = std::abs(wz);
                if ((az <= 1 && ax >= 22 && ax <= 145) || (ax <= 1 && az >= 22 && az <= 145)) {
                    const int step = std::max(ax, az);
                    const int wave_y = 63 + ((step / 8) & 1);
                    set_world(lx, wave_y, lz, (ax <= 1) ? BLK_WOOL_RED : BLK_WOOL_BLUE);
                    if (az == 1 || ax == 1) {
                        if ((step & 3) == 0) set_world(lx, wave_y + 1, lz, BLK_SANDSTONE);
                    }
                }
            }
            if (has_diag_bridge) {
                const int ax = std::abs(wx);
                const int az = std::abs(wz);
                const int d1 = std::abs(ax - az);
                if (d1 <= 1 && ax >= 18 && ax <= 108) {
                    set_world(lx, 63, lz, BLK_PLANKS);
                }
            }

            // 3. Base islands with bed defense domes & wood towers
            for (int ii = 0; ii < local_count; ++ii) {
                const IslandSpec& isl = local_islands[ii];
                const int dx = wx - isl.cx;
                const int dz = wz - isl.cz;
                const int d2 = dx * dx + dz * dz;
                if (d2 > (isl.radius + 2) * (isl.radius + 2)) continue;

                if (d2 <= isl.radius * isl.radius) {
                    const float d = std::sqrt(static_cast<float>(d2));
                    const int depth = static_cast<int>(9.0f * (1.0f - (d / static_cast<float>(isl.radius + 1))));
                    for (int y = std::max(kMinWorldY, 63 - depth); y < 63; ++y) {
                        set_world(lx, y, lz, BLK_STONE);
                    }
                    set_world(lx, 63, lz, BLK_GRASS);

                    // Bed defense pyramid (obsidian + endstone + wool shell)
                    if (d2 <= 16) {
                        const int shell_h = 67 - static_cast<int>(d);
                        for (int y = 64; y <= shell_h; ++y) {
                            uint16_t b = isl.team_wool;
                            if (d2 <= 2) b = BLK_OBSIDIAN;
                            else if (d2 <= 6) b = BLK_ENDSTONE;
                            set_world(lx, y, lz, b);
                        }
                    }
                }
                // Small corner watchtower on each island
                if (dx >= 4 && dx <= 6 && dz >= -1 && dz <= 1) {
                    if (dx == 5 && dz == 0) {
                        for (int y = 64; y <= 72; ++y) set_world(lx, y, lz, BLK_PLANKS);
                    } else {
                        set_world(lx, 64, lz, BLK_SANDSTONE);
                    }
                }
            }
        }
    }
}

}  // namespace

ArenaBuildResult build_pvp_arena(int render_distance) {
    ArenaBuildResult res;
    if (render_distance <= 0) {
        return res;
    }

    const uint64_t t0 = now_ns();
    const int side = render_distance * 2 + 1;
    const int num_chunks = side * side;

    std::vector<IslandSpec> islands;
    build_arena_specs(render_distance, islands);

    std::vector<ChunkColumn> columns(static_cast<size_t>(num_chunks));
    const int num_threads = std::min(4, std::max(1, static_cast<int>(std::thread::hardware_concurrency())));

    // Pass 1: generate chunk columns across 2 worker threads
    {
        std::vector<std::thread> workers;
        workers.reserve(static_cast<size_t>(num_threads));
        for (int tid = 0; tid < num_threads; ++tid) {
            workers.emplace_back([&, tid]() {
                for (int idx = tid; idx < num_chunks; idx += num_threads) {
                    const int cz = (idx / side) - render_distance;
                    const int cx = (idx % side) - render_distance;
                    populate_chunk_column(cx, cz, islands, columns[static_cast<size_t>(idx)]);
                }
            });
        }
        for (auto& th : workers) th.join();
    }

    // Collect non-empty sections
    struct SectionJob {
        int chunk_idx;
        int cx;
        int cz;
        int sy;
    };
    std::vector<SectionJob> jobs;
    jobs.reserve(static_cast<size_t>(num_chunks * kSecYCount));
    for (int idx = 0; idx < num_chunks; ++idx) {
        const int cz = (idx / side) - render_distance;
        const int cx = (idx % side) - render_distance;
        for (int sy = 0; sy < kSecYCount; ++sy) {
            if (columns[static_cast<size_t>(idx)].section_non_empty[sy]) {
                jobs.push_back({idx, cx, cz, sy});
            }
        }
    }

    const size_t total_jobs = jobs.size();
    res.non_empty_sections = static_cast<uint32_t>(total_jobs);
    res.sections.resize(total_jobs);
    std::vector<std::vector<PackedQuad>> job_quads(total_jobs);

    auto chunk_ptr = [&](int cx, int cz) -> const ChunkColumn* {
        const int gx = cx + render_distance;
        const int gz = cz + render_distance;
        if (gx < 0 || gx >= side || gz < 0 || gz >= side) return nullptr;
        return &columns[static_cast<size_t>(gz * side + gx)];
    };

    // Pass 2: assemble L1d-sized PaddedSection + greedy mesh in parallel
    {
        std::vector<std::thread> workers;
        workers.reserve(static_cast<size_t>(num_threads));
        for (int tid = 0; tid < num_threads; ++tid) {
            workers.emplace_back([&, tid]() {
                PaddedSection psec;
                for (size_t j = static_cast<size_t>(tid); j < total_jobs; j += static_cast<size_t>(num_threads)) {
                    const SectionJob& job = jobs[j];
                    const ChunkColumn& cur = columns[static_cast<size_t>(job.chunk_idx)];
                    const int base_ly = job.sy * 16;

                    psec.clear();
                    // Interior 16x16x16
                    for (int ly = 0; ly < 16; ++ly) {
                        const int wy = base_ly + ly;
                        for (int lz = 0; lz < 16; ++lz) {
                            std::memcpy(
                                &psec.blocks[PaddedSection::index(1, ly + 1, lz + 1)],
                                &cur.blocks[ChunkColumn::idx(0, wy, lz)],
                                16u * sizeof(uint16_t));
                        }
                    }

                    // +X / -X neighbor slices
                    if (const ChunkColumn* px_col = chunk_ptr(job.cx + 1, job.cz)) {
                        for (int ly = 0; ly < 16; ++ly) {
                            for (int lz = 0; lz < 16; ++lz) {
                                psec.set_padded(17, ly + 1, lz + 1, px_col->get(0, base_ly + ly, lz));
                            }
                        }
                    }
                    if (const ChunkColumn* nx_col = chunk_ptr(job.cx - 1, job.cz)) {
                        for (int ly = 0; ly < 16; ++ly) {
                            for (int lz = 0; lz < 16; ++lz) {
                                psec.set_padded(0, ly + 1, lz + 1, nx_col->get(15, base_ly + ly, lz));
                            }
                        }
                    }

                    // +Y / -Y neighbor slices (within same chunk column)
                    if (job.sy + 1 < kSecYCount) {
                        for (int lz = 0; lz < 16; ++lz) {
                            std::memcpy(
                                &psec.blocks[PaddedSection::index(1, 17, lz + 1)],
                                &cur.blocks[ChunkColumn::idx(0, base_ly + 16, lz)],
                                16u * sizeof(uint16_t));
                        }
                    }
                    if (job.sy > 0) {
                        for (int lz = 0; lz < 16; ++lz) {
                            std::memcpy(
                                &psec.blocks[PaddedSection::index(1, 0, lz + 1)],
                                &cur.blocks[ChunkColumn::idx(0, base_ly - 1, lz)],
                                16u * sizeof(uint16_t));
                        }
                    }

                    // +Z / -Z neighbor slices
                    if (const ChunkColumn* pz_col = chunk_ptr(job.cx, job.cz + 1)) {
                        for (int ly = 0; ly < 16; ++ly) {
                            std::memcpy(
                                &psec.blocks[PaddedSection::index(1, ly + 1, 17)],
                                &pz_col->blocks[ChunkColumn::idx(0, base_ly + ly, 0)],
                                16u * sizeof(uint16_t));
                        }
                    }
                    if (const ChunkColumn* nz_col = chunk_ptr(job.cx, job.cz - 1)) {
                        for (int ly = 0; ly < 16; ++ly) {
                            std::memcpy(
                                &psec.blocks[PaddedSection::index(1, ly + 1, 0)],
                                &nz_col->blocks[ChunkColumn::idx(0, base_ly + ly, 15)],
                                16u * sizeof(uint16_t));
                        }
                    }

                    std::vector<PackedQuad>& out = job_quads[j];
                    out.reserve(512);
                    greedy_mesh_section(psec, kPalette, sizeof(kPalette) / sizeof(kPalette[0]), out);

                    res.sections[j].origin_x = job.cx * 16;
                    res.sections[j].origin_y = (kMinSecY + job.sy) * 16;
                    res.sections[j].origin_z = job.cz * 16;
                    res.sections[j].quad_count = static_cast<uint32_t>(out.size());
                }
            });
        }
        for (auto& th : workers) th.join();
    }

    // Free temporary block storage before packing final quad SSBO buffer
    std::vector<ChunkColumn>().swap(columns);

    size_t total_quads = 0;
    for (size_t j = 0; j < total_jobs; ++j) {
        total_quads += job_quads[j].size();
    }
    res.quads.reserve(total_quads);
    for (size_t j = 0; j < total_jobs; ++j) {
        res.sections[j].first_quad = static_cast<uint32_t>(res.quads.size());
        res.quads.insert(res.quads.end(), job_quads[j].begin(), job_quads[j].end());
        std::vector<PackedQuad>().swap(job_quads[j]);
    }

    res.mesh_time_ms = static_cast<double>(now_ns() - t0) * 1e-6;
    return res;
}

}  // namespace ss
