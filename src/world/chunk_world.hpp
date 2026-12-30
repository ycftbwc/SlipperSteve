#pragma once

#include "render/greedy_mesher.hpp"

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace ss {

struct ChunkCoord {
    int32_t cx = 0;
    int32_t cz = 0;
    bool operator==(const ChunkCoord& o) const { return cx == o.cx && cz == o.cz; }
};

struct ChunkCoordHash {
    size_t operator()(const ChunkCoord& c) const {
        const uint64_t a = static_cast<uint32_t>(c.cx);
        const uint64_t b = static_cast<uint32_t>(c.cz);
        uint64_t h = (a << 32) | b;
        h ^= h >> 30;
        h *= 0xbf58476d1ce4e5b9ULL;
        h ^= h >> 27;
        h *= 0x94d049bb133111ebULL;
        h ^= h >> 31;
        return static_cast<size_t>(h);
    }
};

struct SectionKey {
    int32_t cx = 0;
    int32_t sy = 0;
    int32_t cz = 0;
    bool operator==(const SectionKey& o) const { return cx == o.cx && sy == o.sy && cz == o.cz; }
};

struct SectionKeyHash {
    size_t operator()(const SectionKey& k) const {
        uint64_t h = static_cast<uint64_t>(static_cast<uint32_t>(k.cx)) * 73856093ULL ^
                     static_cast<uint64_t>(static_cast<uint32_t>(k.sy)) * 19349663ULL ^
                     static_cast<uint64_t>(static_cast<uint32_t>(k.cz)) * 83492791ULL;
        return static_cast<size_t>(h);
    }
};

struct ChunkColumn16 {
    int32_t cx = 0;
    int32_t cz = 0;
    std::unique_ptr<uint16_t[]> sections[16];  // 4096 uint16 block states (id<<4 | meta) when allocated
    uint16_t non_air_count[16]{};
    uint16_t dirty_mask = 0;
    uint16_t priority_dirty_mask = 0;

    static constexpr size_t idx(int lx, int ly, int lz) {
        return static_cast<size_t>((ly * 16 + lz) * 16 + lx);
    }

    uint16_t get_state(int lx, int wy, int lz) const {
        if (wy < 0 || wy >= 256) return 0u;
        const int sy = wy >> 4;
        if (!sections[sy]) return 0u;
        return sections[sy][idx(lx, wy & 15, lz)];
    }

    // Returns true if the section became all-air and was freed.
    bool set_state(int lx, int wy, int lz, uint16_t state);
};

class ChunkWorld {
public:
    void clear();
    uint32_t generation() const { return generation_; }
    uint32_t edit_version() const { return edit_version_; }

    bool apply_map_chunk(const uint8_t* data, size_t size);
    bool apply_map_chunk_bulk(const uint8_t* data, size_t size);
    bool apply_multi_block_change(const uint8_t* data, size_t size);
    bool apply_block_change(const uint8_t* data, size_t size);
    bool handle_packet(int32_t packet_id, const uint8_t* data, size_t size);

    uint16_t get_block_state(int wx, int wy, int wz) const;
    bool set_block_state(int wx, int wy, int wz, uint16_t state);
    const ChunkColumn16* find_chunk(int32_t cx, int32_t cz) const;

    // Collects up to `max_jobs` dirty sections, clears their dirty flags, and snapshots
    // L1d-sized PaddedSections ready for worker threads.
    struct DirtySnapshot {
        SectionKey key;
        PaddedSection padded;
    };
    void pop_dirty_snapshots(
        size_t max_jobs, std::vector<DirtySnapshot>& out,
        int32_t cam_cx, int32_t cam_sy, int32_t cam_cz);
    void pop_dirty_snapshots(size_t max_jobs, std::vector<DirtySnapshot>& out) {
        pop_dirty_snapshots(max_jobs, out, 0, 4, 0);
    }

    size_t chunk_count() const { return chunks_.size(); }
    const std::vector<SectionKey>& take_unloaded_sections() { return unloaded_sections_; }
    void clear_unloaded_sections() { unloaded_sections_.clear(); }
    const std::vector<SectionKey>& air_sections() const { return air_sections_; }
    void clear_air_sections() { air_sections_.clear(); }

private:
    void invalidate_chunk_cache() const {
        for (int i = 0; i < 4; ++i) chunk_cache_[i].valid = false;
    }
    ChunkColumn16& get_or_create(int32_t cx, int32_t cz);
    void mark_dirty_with_neighbors(int32_t cx, int32_t sy, int32_t cz);
    void mark_block_dirty(int wx, int wy, int wz);
    void unload_chunk(int32_t cx, int32_t cz);
    bool parse_chunk_column_payload(
        ChunkColumn16& col, uint16_t bitmask, bool continuous, bool has_skylight,
        const uint8_t* ptr, size_t avail, size_t& consumed);

    struct ChunkCacheSlot {
        int32_t cx = 0;
        int32_t cz = 0;
        const ChunkColumn16* ptr = nullptr;
        bool valid = false;
    };

    struct DirtyCandidate {
        uint64_t priority_key = 0;
        ChunkColumn16* col = nullptr;
        int32_t sy = 0;
    };

    uint32_t generation_ = 1;
    uint32_t edit_version_ = 1;
    uint32_t clean_version_ = 0;  // edit_version_ at which no section was waiting to be meshed
    std::unordered_map<ChunkCoord, ChunkColumn16, ChunkCoordHash> chunks_;
    mutable ChunkCacheSlot chunk_cache_[4]{};
    std::vector<SectionKey> unloaded_sections_;
    std::vector<SectionKey> air_sections_;
    std::vector<DirtyCandidate> dirty_candidates_;
};

}  // namespace ss
