#pragma once

#include "core/types.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace ss {

// Padded 18x18x18 block ID array (11,664 bytes — fits inside Goldmont Plus 24 KiB L1d cache).
// Interior voxels occupy [1..16] on each axis; 0 and 17 hold neighbor border slices.
struct alignas(64) PaddedSection {
    uint16_t blocks[18 * 18 * 18]{};

    static constexpr size_t index(int px, int py, int pz) {
        return static_cast<size_t>((py * 18 + pz) * 18 + px);
    }

    void clear() {
        std::memset(blocks, 0, sizeof(blocks));
    }

    void set_local(int x, int y, int z, uint16_t id) {
        blocks[index(x + 1, y + 1, z + 1)] = id;
    }

    uint16_t get_local(int x, int y, int z) const {
        return blocks[index(x + 1, y + 1, z + 1)];
    }

    void set_padded(int px, int py, int pz, uint16_t id) {
        blocks[index(px, py, pz)] = id;
    }
};

// Greedy-meshes all 6 face directions of a 16x16x16 section into 8-byte PackedQuads.
// palette[id] yields packed RGBA8 (0 = air/invisible).
// Appends quads to `out` without clearing it (caller controls reserve/clear).
void greedy_mesh_section(
    const PaddedSection& sec,
    const uint32_t* palette,
    size_t palette_size,
    std::vector<PackedQuad>& out);

}  // namespace ss
