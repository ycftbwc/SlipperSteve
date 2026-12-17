#pragma once

#include "core/types.hpp"
#include "render/world_renderer.hpp"

#include <cstdint>
#include <vector>

namespace ss {

struct ArenaBuildResult {
    std::vector<PackedQuad> quads;
    std::vector<SectionMeshInfo> sections;
    double mesh_time_ms = 0.0;
    uint32_t non_empty_sections = 0;
};

// Generates and greedy-meshes a deterministic BedWars/SkyWars-style PvP arena
// across (2 * render_distance + 1)^2 chunks. render_distance == 0 returns an empty scene.
ArenaBuildResult build_pvp_arena(int render_distance);

}  // namespace ss
