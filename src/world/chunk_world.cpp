#include "world/chunk_world.hpp"

#include "net/byte_buf.hpp"
#include "net/protocol47.hpp"

#include <algorithm>
#include <cstring>

namespace ss {

bool ChunkColumn16::set_state(int lx, int wy, int lz, uint16_t state) {
    if (wy < 0 || wy >= 256) return false;
    const int sy = wy >> 4;
    if (!sections[sy]) {
        if (state == 0u) return false;
        sections[sy] = std::make_unique<uint16_t[]>(4096);
        non_air_count[sy] = 0u;
    }
    uint16_t& cell = sections[sy][idx(lx, wy & 15, lz)];
    const uint16_t old = cell;
    if (old == state) return false;
    cell = state;
    if (old == 0u && state != 0u) {
        ++non_air_count[sy];
    } else if (old != 0u && state == 0u && non_air_count[sy] > 0u) {
        --non_air_count[sy];
        if (non_air_count[sy] == 0u) {
            sections[sy].reset();
            const uint16_t bit = static_cast<uint16_t>(1u << sy);
            dirty_mask &= static_cast<uint16_t>(~bit);
            priority_dirty_mask &= static_cast<uint16_t>(~bit);
            return true;
        }
    }
    dirty_mask |= static_cast<uint16_t>(1u << sy);
    return false;
}

void ChunkWorld::clear() {
    chunks_.clear();
    invalidate_chunk_cache();
    unloaded_sections_.clear();
    air_sections_.clear();
    dirty_candidates_.clear();
    ++generation_;
    ++edit_version_;
}

const ChunkColumn16* ChunkWorld::find_chunk(int32_t cx, int32_t cz) const {
    const uint32_t slot = (static_cast<uint32_t>(cx) * 3u ^ static_cast<uint32_t>(cz)) & 3u;
    const ChunkCacheSlot& c = chunk_cache_[slot];
    if (c.valid && c.cx == cx && c.cz == cz) {
        return c.ptr;
    }
    auto it = chunks_.find({cx, cz});
    if (it != chunks_.end()) {
        chunk_cache_[slot] = {cx, cz, &it->second, true};
        return &it->second;
    }
    return nullptr;
}

ChunkColumn16& ChunkWorld::get_or_create(int32_t cx, int32_t cz) {
    ChunkCoord key{cx, cz};
    auto [it, inserted] = chunks_.emplace(key, ChunkColumn16{});
    if (inserted) {
        it->second.cx = cx;
        it->second.cz = cz;
    }
    return it->second;
}

void ChunkWorld::unload_chunk(int32_t cx, int32_t cz) {
    auto it = chunks_.find({cx, cz});
    if (it == chunks_.end()) return;
    invalidate_chunk_cache();
    for (int sy = 0; sy < 16; ++sy) {
        if (it->second.sections[sy]) {
            unloaded_sections_.push_back({cx, sy, cz});
        }
    }
    chunks_.erase(it);
    ++edit_version_;
}

void ChunkWorld::mark_dirty_with_neighbors(int32_t cx, int32_t sy, int32_t cz) {
    if (auto it = chunks_.find({cx, cz}); it != chunks_.end()) {
        it->second.dirty_mask |= static_cast<uint16_t>(1u << sy);
    }
    if (sy > 0) {
        if (auto it = chunks_.find({cx, cz}); it != chunks_.end() && it->second.sections[sy - 1]) {
            it->second.dirty_mask |= static_cast<uint16_t>(1u << (sy - 1));
        }
    }
    if (sy < 15) {
        if (auto it = chunks_.find({cx, cz}); it != chunks_.end() && it->second.sections[sy + 1]) {
            it->second.dirty_mask |= static_cast<uint16_t>(1u << (sy + 1));
        }
    }
    const int dx[4] = {1, -1, 0, 0};
    const int dz[4] = {0, 0, 1, -1};
    for (int d = 0; d < 4; ++d) {
        if (auto it = chunks_.find({cx + dx[d], cz + dz[d]});
            it != chunks_.end() && it->second.sections[sy]) {
            it->second.dirty_mask |= static_cast<uint16_t>(1u << sy);
        }
    }
}

void ChunkWorld::mark_block_dirty(int wx, int wy, int wz) {
    if (wy < 0 || wy >= 256) return;
    const int32_t cx = wx >> 4;
    const int32_t cz = wz >> 4;
    const int32_t sy = wy >> 4;
    const int lx = wx & 15;
    const int ly = wy & 15;
    const int lz = wz & 15;

    if (auto it = chunks_.find({cx, cz}); it != chunks_.end()) {
        it->second.dirty_mask |= static_cast<uint16_t>(1u << sy);
        if (ly == 0 && sy > 0 && it->second.sections[sy - 1]) {
            it->second.dirty_mask |= static_cast<uint16_t>(1u << (sy - 1));
        }
        if (ly == 15 && sy < 15 && it->second.sections[sy + 1]) {
            it->second.dirty_mask |= static_cast<uint16_t>(1u << (sy + 1));
        }
    }
    if (lx == 0) {
        if (auto it = chunks_.find({cx - 1, cz}); it != chunks_.end() && it->second.sections[sy]) {
            it->second.dirty_mask |= static_cast<uint16_t>(1u << sy);
        }
    } else if (lx == 15) {
        if (auto it = chunks_.find({cx + 1, cz}); it != chunks_.end() && it->second.sections[sy]) {
            it->second.dirty_mask |= static_cast<uint16_t>(1u << sy);
        }
    }
    if (lz == 0) {
        if (auto it = chunks_.find({cx, cz - 1}); it != chunks_.end() && it->second.sections[sy]) {
            it->second.dirty_mask |= static_cast<uint16_t>(1u << sy);
        }
    } else if (lz == 15) {
        if (auto it = chunks_.find({cx, cz + 1}); it != chunks_.end() && it->second.sections[sy]) {
            it->second.dirty_mask |= static_cast<uint16_t>(1u << sy);
        }
    }
}

uint16_t ChunkWorld::get_block_state(int wx, int wy, int wz) const {
    if (wy < 0 || wy >= 256) return 0u;
    const ChunkColumn16* c = find_chunk(wx >> 4, wz >> 4);
    if (!c) return 0u;
    return c->get_state(wx & 15, wy, wz & 15);
}

bool ChunkWorld::set_block_state(int wx, int wy, int wz, uint16_t state) {
    if (wy < 0 || wy >= 256) return false;
    const int32_t cx = wx >> 4;
    const int32_t cz = wz >> 4;
    const int32_t sy = wy >> 4;
    auto it = chunks_.find({cx, cz});
    if (it == chunks_.end()) return false;
    const bool emptied = it->second.set_state(wx & 15, wy, wz & 15, state);
    if (emptied) {
        unloaded_sections_.push_back({cx, sy, cz});
        air_sections_.push_back({cx, sy, cz});
    } else if (it->second.sections[sy]) {
        it->second.priority_dirty_mask |= static_cast<uint16_t>(1u << sy);
    }
    mark_block_dirty(wx, wy, wz);
    if (emptied) {
        const uint16_t bit = static_cast<uint16_t>(1u << sy);
        it->second.dirty_mask &= static_cast<uint16_t>(~bit);
        it->second.priority_dirty_mask &= static_cast<uint16_t>(~bit);
    }
    ++edit_version_;
    return true;
}

bool ChunkWorld::parse_chunk_column_payload(
    ChunkColumn16& col, uint16_t bitmask, bool continuous, bool has_skylight,
    const uint8_t* ptr, size_t avail, size_t& consumed) {
    int sec_count = 0;
    for (int sy = 0; sy < 16; ++sy) {
        if (bitmask & (1u << sy)) ++sec_count;
    }
    const size_t block_bytes = static_cast<size_t>(sec_count) * 8192u;
    const size_t block_light_bytes = static_cast<size_t>(sec_count) * 2048u;
    const size_t sky_light_bytes = has_skylight ? (static_cast<size_t>(sec_count) * 2048u) : 0u;
    const size_t biome_bytes = continuous ? 256u : 0u;
    const size_t needed = block_bytes + block_light_bytes + sky_light_bytes + biome_bytes;
    if (needed > avail) return false;

    size_t offset = 0;
    for (int sy = 0; sy < 16; ++sy) {
        if (bitmask & (1u << sy)) {
            const uint8_t* sec_src = ptr + offset;
            offset += 8192u;
            uint16_t non_air = 0u;
            uint16_t tmp_vals[4096];
            std::memcpy(tmp_vals, sec_src, 8192u);
            for (int i = 0; i < 4096; ++i) {
                non_air = static_cast<uint16_t>(non_air + (tmp_vals[i] != 0u ? 1u : 0u));
            }
            if (non_air == 0u) {
                const uint16_t bit = static_cast<uint16_t>(1u << sy);
                if (col.sections[sy]) {
                    col.sections[sy].reset();
                    col.non_air_count[sy] = 0u;
                    unloaded_sections_.push_back({col.cx, sy, col.cz});
                }
                col.dirty_mask &= static_cast<uint16_t>(~bit);
                col.priority_dirty_mask &= static_cast<uint16_t>(~bit);
                air_sections_.push_back({col.cx, sy, col.cz});
                mark_dirty_with_neighbors(col.cx, sy, col.cz);
                col.dirty_mask &= static_cast<uint16_t>(~bit);
            } else {
                if (!col.sections[sy]) {
                    col.sections[sy] = std::make_unique<uint16_t[]>(4096);
                }
                std::memcpy(col.sections[sy].get(), tmp_vals, 8192u);
                col.non_air_count[sy] = non_air;
                mark_dirty_with_neighbors(col.cx, sy, col.cz);
            }
        } else if (continuous) {
            if (col.sections[sy]) {
                col.sections[sy].reset();
                col.non_air_count[sy] = 0u;
                unloaded_sections_.push_back({col.cx, sy, col.cz});
            }
            const uint16_t bit = static_cast<uint16_t>(1u << sy);
            col.dirty_mask &= static_cast<uint16_t>(~bit);
            col.priority_dirty_mask &= static_cast<uint16_t>(~bit);
            air_sections_.push_back({col.cx, sy, col.cz});
        }
    }
    consumed = needed;
    ++edit_version_;
    return true;
}

bool ChunkWorld::apply_map_chunk(const uint8_t* data, size_t size) {
    ByteReader r(data, size);
    int32_t cx = 0, cz = 0;
    bool ground_up = false;
    uint16_t bitmask = 0;
    int32_t data_len = 0;
    if (!r.read_i32(cx) || !r.read_i32(cz) || !r.read_bool(ground_up) ||
        !r.read_u16(bitmask) || !r.read_varint(data_len) ||
        data_len < 0 || static_cast<size_t>(data_len) > r.remaining()) {
        return false;
    }

    if (ground_up && bitmask == 0u) {
        unload_chunk(cx, cz);
        return true;
    }

    ChunkColumn16& col = get_or_create(cx, cz);
    size_t consumed = 0;
    // Note: in 1.8.9 S21, whether skylight is present depends on dimension,
    // or can be inferred cleanly from data_len == block + blocklight + skylight + biome!
    int sec_count = 0;
    for (int sy = 0; sy < 16; ++sy) {
        if (bitmask & (1u << sy)) ++sec_count;
    }
    const size_t without_sky = static_cast<size_t>(sec_count) * (8192u + 2048u) + (ground_up ? 256u : 0u);
    const size_t with_sky = without_sky + static_cast<size_t>(sec_count) * 2048u;
    const bool has_sky = (static_cast<size_t>(data_len) >= with_sky);

    if (!parse_chunk_column_payload(col, bitmask, ground_up, has_sky,
                                    r.cursor(), static_cast<size_t>(data_len), consumed)) {
        return false;
    }
    return true;
}

bool ChunkWorld::apply_map_chunk_bulk(const uint8_t* data, size_t size) {
    ByteReader r(data, size);
    bool sky_light = false;
    int32_t col_count = 0;
    if (!r.read_bool(sky_light) || !r.read_varint(col_count) ||
        col_count < 0 || col_count > 4096) {
        return false;
    }

    struct Meta {
        int32_t cx;
        int32_t cz;
        uint16_t bitmask;
    };
    std::vector<Meta> metas(static_cast<size_t>(col_count));
    for (int32_t i = 0; i < col_count; ++i) {
        if (!r.read_i32(metas[static_cast<size_t>(i)].cx) ||
            !r.read_i32(metas[static_cast<size_t>(i)].cz) ||
            !r.read_u16(metas[static_cast<size_t>(i)].bitmask)) {
            return false;
        }
    }

    const uint8_t* ptr = r.cursor();
    size_t rem = r.remaining();
    for (int32_t i = 0; i < col_count; ++i) {
        const Meta& m = metas[static_cast<size_t>(i)];
        ChunkColumn16& col = get_or_create(m.cx, m.cz);
        size_t consumed = 0;
        if (!parse_chunk_column_payload(col, m.bitmask, true, sky_light, ptr, rem, consumed)) {
            return false;
        }
        ptr += consumed;
        rem -= consumed;
    }
    return true;
}

bool ChunkWorld::apply_multi_block_change(const uint8_t* data, size_t size) {
    ByteReader r(data, size);
    int32_t cx = 0, cz = 0, count = 0;
    if (!r.read_i32(cx) || !r.read_i32(cz) || !r.read_varint(count) ||
        count < 0 || count > 65536) {
        return false;
    }
    ChunkColumn16& col = get_or_create(cx, cz);
    for (int32_t i = 0; i < count; ++i) {
        uint8_t horiz = 0, wy = 0;
        int32_t block_state = 0;
        if (!r.read_u8(horiz) || !r.read_u8(wy) || !r.read_varint(block_state)) {
            return false;
        }
        const int lx = (horiz >> 4) & 0xF;
        const int lz = horiz & 0xF;
        const int32_t sy = static_cast<int32_t>(wy) >> 4;
        const bool emptied = col.set_state(lx, static_cast<int>(wy), lz, static_cast<uint16_t>(block_state));
        if (emptied) {
            unloaded_sections_.push_back({cx, sy, cz});
            air_sections_.push_back({cx, sy, cz});
        } else if (col.sections[sy]) {
            col.priority_dirty_mask |= static_cast<uint16_t>(1u << sy);
        }
        mark_block_dirty((cx << 4) + lx, static_cast<int>(wy), (cz << 4) + lz);
        if (emptied) {
            const uint16_t bit = static_cast<uint16_t>(1u << sy);
            col.dirty_mask &= static_cast<uint16_t>(~bit);
            col.priority_dirty_mask &= static_cast<uint16_t>(~bit);
        }
    }
    ++edit_version_;
    return true;
}

bool ChunkWorld::apply_block_change(const uint8_t* data, size_t size) {
    ByteReader r(data, size);
    int32_t wx = 0, wy = 0, wz = 0, block_state = 0;
    if (!r.read_position(wx, wy, wz) || !r.read_varint(block_state)) {
        return false;
    }
    if (wy < 0 || wy >= 256) return true;
    const int32_t cx = wx >> 4;
    const int32_t cz = wz >> 4;
    const int32_t sy = wy >> 4;
    ChunkColumn16& col = get_or_create(cx, cz);
    const bool emptied = col.set_state(wx & 15, wy, wz & 15, static_cast<uint16_t>(block_state));
    if (emptied) {
        unloaded_sections_.push_back({cx, sy, cz});
        air_sections_.push_back({cx, sy, cz});
    } else if (col.sections[sy]) {
        col.priority_dirty_mask |= static_cast<uint16_t>(1u << sy);
    }
    mark_block_dirty(wx, wy, wz);
    if (emptied) {
        const uint16_t bit = static_cast<uint16_t>(1u << sy);
        col.dirty_mask &= static_cast<uint16_t>(~bit);
        col.priority_dirty_mask &= static_cast<uint16_t>(~bit);
    }
    ++edit_version_;
    return true;
}

bool ChunkWorld::handle_packet(int32_t packet_id, const uint8_t* data, size_t size) {
    switch (packet_id) {
        case p47::kS_MapChunk: return apply_map_chunk(data, size);
        case p47::kS_MapChunkBulk: return apply_map_chunk_bulk(data, size);
        case p47::kS_MultiBlockChange: return apply_multi_block_change(data, size);
        case p47::kS_BlockChange: return apply_block_change(data, size);
        default: return false;
    }
}

void ChunkWorld::pop_dirty_snapshots(
    size_t max_jobs, std::vector<DirtySnapshot>& out,
    int32_t cam_cx, int32_t cam_sy, int32_t cam_cz) {
    out.clear();
    if (max_jobs == 0u || clean_version_ == edit_version_) return;

    dirty_candidates_.clear();
    for (auto& [coord, col] : chunks_) {
        uint16_t dm = col.dirty_mask;
        if (dm == 0u) continue;
        const int64_t dx = static_cast<int64_t>(coord.cx) - cam_cx;
        const int64_t dz = static_cast<int64_t>(coord.cz) - cam_cz;
        const int64_t horiz_d2 = dx * dx + dz * dz;
        while (dm != 0u) {
            const int sy = __builtin_ctz(static_cast<unsigned>(dm));
            const uint16_t bit = static_cast<uint16_t>(1u << sy);
            dm &= static_cast<uint16_t>(~bit);
            if (!col.sections[sy]) {
                col.dirty_mask &= static_cast<uint16_t>(~bit);
                col.priority_dirty_mask &= static_cast<uint16_t>(~bit);
                unloaded_sections_.push_back({coord.cx, sy, coord.cz});
                continue;
            }
            const int64_t dy = static_cast<int64_t>(sy) - cam_sy;
            const uint32_t d2 = static_cast<uint32_t>(
                std::min<int64_t>(horiz_d2 + dy * dy, 0xFFFFFFFFLL));
            const bool prio = (col.priority_dirty_mask & bit) != 0u;
            const uint64_t key = (prio ? 0ULL : (1ULL << 32)) | static_cast<uint64_t>(d2);
            dirty_candidates_.push_back({key, &col, sy});
        }
    }
    if (dirty_candidates_.size() <= max_jobs) clean_version_ = edit_version_;
    if (dirty_candidates_.empty()) return;

    const size_t take = std::min(max_jobs, dirty_candidates_.size());
    auto cmp = [](const DirtyCandidate& a, const DirtyCandidate& b) {
        return a.priority_key < b.priority_key;
    };
    if (dirty_candidates_.size() > take) {
        std::nth_element(dirty_candidates_.begin(),
                         dirty_candidates_.begin() + static_cast<ptrdiff_t>(take),
                         dirty_candidates_.end(), cmp);
    }
    std::sort(dirty_candidates_.begin(),
              dirty_candidates_.begin() + static_cast<ptrdiff_t>(take), cmp);

    out.reserve(take);
    for (size_t i = 0; i < take; ++i) {
        ChunkColumn16& col = *dirty_candidates_[i].col;
        const int sy = dirty_candidates_[i].sy;
        const uint16_t bit = static_cast<uint16_t>(1u << sy);
        col.dirty_mask &= static_cast<uint16_t>(~bit);
        col.priority_dirty_mask &= static_cast<uint16_t>(~bit);

        DirtySnapshot snap;
        snap.key = {col.cx, sy, col.cz};
        snap.padded.clear();

        const uint16_t* cur = col.sections[sy].get();
        for (int ly = 0; ly < 16; ++ly) {
            for (int lz = 0; lz < 16; ++lz) {
                std::memcpy(
                    &snap.padded.blocks[PaddedSection::index(1, ly + 1, lz + 1)],
                    &cur[ChunkColumn16::idx(0, ly, lz)],
                    16u * sizeof(uint16_t));
            }
        }

        if (const ChunkColumn16* px = find_chunk(col.cx + 1, col.cz); px && px->sections[sy]) {
            const uint16_t* p = px->sections[sy].get();
            for (int ly = 0; ly < 16; ++ly)
                for (int lz = 0; lz < 16; ++lz)
                    snap.padded.set_padded(17, ly + 1, lz + 1, p[ChunkColumn16::idx(0, ly, lz)]);
        }
        if (const ChunkColumn16* nx = find_chunk(col.cx - 1, col.cz); nx && nx->sections[sy]) {
            const uint16_t* p = nx->sections[sy].get();
            for (int ly = 0; ly < 16; ++ly)
                for (int lz = 0; lz < 16; ++lz)
                    snap.padded.set_padded(0, ly + 1, lz + 1, p[ChunkColumn16::idx(15, ly, lz)]);
        }
        if (sy < 15 && col.sections[sy + 1]) {
            const uint16_t* p = col.sections[sy + 1].get();
            for (int lz = 0; lz < 16; ++lz)
                std::memcpy(&snap.padded.blocks[PaddedSection::index(1, 17, lz + 1)],
                            &p[ChunkColumn16::idx(0, 0, lz)], 16u * sizeof(uint16_t));
        }
        if (sy > 0 && col.sections[sy - 1]) {
            const uint16_t* p = col.sections[sy - 1].get();
            for (int lz = 0; lz < 16; ++lz)
                std::memcpy(&snap.padded.blocks[PaddedSection::index(1, 0, lz + 1)],
                            &p[ChunkColumn16::idx(0, 15, lz)], 16u * sizeof(uint16_t));
        }
        if (const ChunkColumn16* pz = find_chunk(col.cx, col.cz + 1); pz && pz->sections[sy]) {
            const uint16_t* p = pz->sections[sy].get();
            for (int ly = 0; ly < 16; ++ly)
                std::memcpy(&snap.padded.blocks[PaddedSection::index(1, ly + 1, 17)],
                            &p[ChunkColumn16::idx(0, ly, 0)], 16u * sizeof(uint16_t));
        }
        if (const ChunkColumn16* nz = find_chunk(col.cx, col.cz - 1); nz && nz->sections[sy]) {
            const uint16_t* p = nz->sections[sy].get();
            for (int ly = 0; ly < 16; ++ly)
                std::memcpy(&snap.padded.blocks[PaddedSection::index(1, ly + 1, 0)],
                            &p[ChunkColumn16::idx(0, ly, 15)], 16u * sizeof(uint16_t));
        }

        out.push_back(std::move(snap));
    }
}

}  // namespace ss
