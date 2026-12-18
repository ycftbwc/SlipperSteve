#include "physics/collision.hpp"
#include "physics/math_helper.hpp"
#include "world/chunk_world.hpp"

#include <algorithm>

namespace ss {

namespace {

inline bool is_solid_cube_for_connect(uint16_t state) {
    const uint16_t id = state >> 4;
    if (id == 0 || id == 8 || id == 9 || id == 10 || id == 11 || id == 30 || id == 31 ||
        id == 32 || id == 37 || id == 38 || id == 39 || id == 40 || id == 50 || id == 51 ||
        id == 55 || id == 59 || id == 63 || id == 66 || id == 68 || id == 69 || id == 70 ||
        id == 72 || id == 75 || id == 76 || id == 77 || id == 83 || id == 90 || id == 106 ||
        id == 119 || id == 131 || id == 132 || id == 143 || id == 147 || id == 148 || id == 157 ||
        id == 175 || id == 176 || id == 177) {
        return false;
    }
    return true;
}

inline bool is_fence_id(uint16_t id) {
    return id == 85 || id == 113 || (id >= 188 && id <= 192);
}

inline bool is_wall_id(uint16_t id) {
    return id == 139;
}

inline bool is_pane_id(uint16_t id) {
    return id == 101 || id == 102 || id == 160;
}

inline bool is_stairs_id(uint16_t id) {
    return id == 53 || id == 67 || id == 108 || id == 109 || id == 114 || id == 128 ||
           id == 134 || id == 135 || id == 136 || id == 156 || id == 163 || id == 164 || id == 180;
}

inline bool is_door_id(uint16_t id) {
    return id == 64 || id == 71 || (id >= 193 && id <= 197);
}

inline bool is_fence_gate_id(uint16_t id) {
    return id == 107 || (id >= 183 && id <= 187);
}

}  // namespace

float block_slipperiness(uint16_t state) {
    const uint16_t id = state >> 4;
    if (id == 79 || id == 174) return 0.98f;  // ice, packed_ice
    if (id == 165) return 0.8f;               // slime
    return 0.6f;
}

bool is_block_liquid(uint16_t state) {
    const uint16_t id = state >> 4;
    return id == 8 || id == 9 || id == 10 || id == 11;
}

bool is_block_ladder(uint16_t state) {
    const uint16_t id = state >> 4;
    return id == 65 || id == 106;
}

namespace {

enum class ColKind : uint8_t {
    EMPTY = 0,
    FULL_CUBE = 1,
    STATIC_BOXES = 2,
    NEIGHBOR_DEP = 3,
};

struct StaticColEntry {
    ColKind kind = ColKind::EMPTY;
    uint8_t count = 0;
    AABB boxes[5]{};
};

void compute_static_boxes_uncached(
    int wx, int wy, int wz,
    uint16_t state,
    const ChunkWorld* world,
    SmallBoxList& out) {
    const uint16_t id = state >> 4;
    if (id >= 198u) return;
    const uint16_t meta = state & 0xFu;

    auto push = [&](double x0, double y0, double z0, double x1, double y1, double z1) {
        out.push_back({wx + x0, wy + y0, wz + z0, wx + x1, wy + y1, wz + z1});
    };

    switch (id) {
        // Non-collidable blocks
        case 0: case 6: case 8: case 9: case 10: case 11: case 27: case 28: case 30:
        case 31: case 32: case 36: case 37: case 38: case 39: case 40: case 50: case 51:
        case 55: case 59: case 63: case 65: case 66: case 68: case 69: case 70: case 72:
        case 75: case 76: case 77: case 83: case 90: case 104: case 105: case 106: case 115:
        case 119: case 131: case 132: case 140: case 141: case 142: case 143: case 147:
        case 148: case 157: case 175: case 176: case 177:
            return;

        case 26:  // bed
            push(0.0, 0.0, 0.0, 1.0, 0.5625, 1.0);
            return;
        case 44: case 126: case 182:  // slabs
            if (meta & 8u) push(0.0, 0.5, 0.0, 1.0, 1.0, 1.0);
            else           push(0.0, 0.0, 0.0, 1.0, 0.5, 1.0);
            return;
        case 54: case 130: case 146:  // chests
            push(0.0625, 0.0, 0.0625, 0.9375, 0.875, 0.9375);
            return;
        case 60:  // farmland
            push(0.0, 0.0, 0.0, 1.0, 0.9375, 1.0);
            return;
        case 78: {  // snow_layer (height = layers * 0.125; 0 layers = non-collidable)
            const uint16_t layers = meta & 7u;
            if (layers > 0u) {
                push(0.0, 0.0, 0.0, 1.0, static_cast<double>(layers) * 0.125, 1.0);
            }
            return;
        }
        case 81:  // cactus
            push(0.0625, 0.0, 0.0625, 0.9375, 0.9375, 0.9375);
            return;
        case 88:  // soul_sand
            push(0.0, 0.0, 0.0, 1.0, 0.875, 1.0);
            return;
        case 92: {  // cake
            const double left = static_cast<double>(1 + (meta * 2)) / 16.0;
            push(left, 0.0, 0.0625, 0.9375, 0.5, 0.9375);
            return;
        }
        case 93: case 94: case 149: case 150:  // repeater / comparator
            push(0.0, 0.0, 0.0, 1.0, 0.125, 1.0);
            return;
        case 96: case 167: {  // trapdoor
            if (meta & 4u) {
                const uint16_t dir = meta & 3u;
                if (dir == 0u) push(0.0, 0.0, 0.8125, 1.0, 1.0, 1.0);
                else if (dir == 1u) push(0.0, 0.0, 0.0, 1.0, 1.0, 0.1875);
                else if (dir == 2u) push(0.8125, 0.0, 0.0, 1.0, 1.0, 1.0);
                else push(0.0, 0.0, 0.0, 0.1875, 1.0, 1.0);
            } else if (meta & 8u) {
                push(0.0, 0.8125, 0.0, 1.0, 1.0, 1.0);
            } else {
                push(0.0, 0.0, 0.0, 1.0, 0.1875, 1.0);
            }
            return;
        }
        case 111:  // waterlily
            push(0.0, 0.0, 0.0, 1.0, 0.015625, 1.0);
            return;
        case 116:  // enchanting_table
            push(0.0, 0.0, 0.0, 1.0, 0.75, 1.0);
            return;
        case 117:  // brewing_stand
            push(0.4375, 0.0, 0.4375, 0.5625, 0.875, 0.5625);
            push(0.0, 0.0, 0.0, 1.0, 0.125, 1.0);
            return;
        case 118:  // cauldron
            push(0.0, 0.0, 0.0, 1.0, 0.3125, 1.0);
            push(0.0, 0.0, 0.0, 0.125, 1.0, 1.0);
            push(0.875, 0.0, 0.0, 1.0, 1.0, 1.0);
            push(0.0, 0.0, 0.0, 1.0, 1.0, 0.125);
            push(0.0, 0.0, 0.875, 1.0, 1.0, 1.0);
            return;
        case 120:  // end_portal_frame
            push(0.0, 0.0, 0.0, 1.0, 0.8125, 1.0);
            if (meta & 4u) push(0.3125, 0.8125, 0.3125, 0.6875, 1.0, 0.6875);
            return;
        case 144:  // skull
            push(0.25, 0.0, 0.25, 0.75, 0.5, 0.75);
            return;
        case 145:  // anvil
            if ((meta & 1u) == 0u) push(0.125, 0.0, 0.0, 0.875, 1.0, 1.0);
            else                   push(0.0, 0.0, 0.125, 1.0, 1.0, 0.875);
            return;
        case 151: case 178:  // daylight_detector
            push(0.0, 0.0, 0.0, 1.0, 0.375, 1.0);
            return;
        case 154:  // hopper
            push(0.0, 0.0, 0.0, 1.0, 0.625, 1.0);
            return;
        case 171:  // carpet
            push(0.0, 0.0, 0.0, 1.0, 0.0625, 1.0);
            return;
        default:
            break;
    }

    if (is_stairs_id(id)) {
        const bool top = (meta & 4u) != 0u;
        if (top) push(0.0, 0.5, 0.0, 1.0, 1.0, 1.0);
        else     push(0.0, 0.0, 0.0, 1.0, 0.5, 1.0);
        const double y0 = top ? 0.0 : 0.5;
        const double y1 = top ? 0.5 : 1.0;
        switch (meta & 3u) {
            case 0u: push(0.5, y0, 0.0, 1.0, y1, 1.0); break;
            case 1u: push(0.0, y0, 0.0, 0.5, y1, 1.0); break;
            case 2u: push(0.0, y0, 0.5, 1.0, y1, 1.0); break;
            case 3u: push(0.0, y0, 0.0, 1.0, y1, 0.5); break;
        }
        return;
    }

    if (is_fence_gate_id(id)) {
        if ((meta & 4u) != 0u) return;  // open gate
        if ((meta & 1u) == 0u) push(0.0, 0.0, 0.375, 1.0, 1.5, 0.625);
        else                   push(0.375, 0.0, 0.0, 0.625, 1.5, 1.0);
        return;
    }

    if (is_fence_id(id) || is_wall_id(id)) {
        const double rad = is_wall_id(id) ? 0.25 : 0.375;
        const double mx = 1.0 - rad;
        bool n = false, s = false, w = false, e = false;
        if (world) {
            auto conn = [&](int nx, int nz) {
                const uint16_t nst = world->get_block_state(nx, wy, nz);
                const uint16_t nid = nst >> 4;
                return is_fence_id(nid) || is_wall_id(nid) || is_fence_gate_id(nid) || is_solid_cube_for_connect(nst);
            };
            n = conn(wx, wz - 1);
            s = conn(wx, wz + 1);
            w = conn(wx - 1, wz);
            e = conn(wx + 1, wz);
        }
        double x0 = w ? 0.0 : rad;
        double x1 = e ? 1.0 : mx;
        double z0 = n ? 0.0 : rad;
        double z1 = s ? 1.0 : mx;
        if ((w || e) && !(n || s)) {
            push(x0, 0.0, rad, x1, 1.5, mx);
        } else if ((n || s) && !(w || e)) {
            push(rad, 0.0, z0, mx, 1.5, z1);
        } else {
            if (w || e) push(x0, 0.0, rad, x1, 1.5, mx);
            if (n || s) push(rad, 0.0, z0, mx, 1.5, z1);
            if (!w && !e && !n && !s) push(rad, 0.0, rad, mx, 1.5, mx);
        }
        return;
    }

    if (is_pane_id(id)) {
        bool n = false, s = false, w = false, e = false;
        if (world) {
            auto conn = [&](int nx, int nz) {
                const uint16_t nst = world->get_block_state(nx, wy, nz);
                const uint16_t nid = nst >> 4;
                return is_pane_id(nid) || is_solid_cube_for_connect(nst);
            };
            n = conn(wx, wz - 1);
            s = conn(wx, wz + 1);
            w = conn(wx - 1, wz);
            e = conn(wx + 1, wz);
        }
        if (!w && !e && !n && !s) {
            push(0.0, 0.0, 0.4375, 1.0, 1.0, 0.5625);
            push(0.4375, 0.0, 0.0, 0.5625, 1.0, 1.0);
        } else if (w && e && !n && !s) {
            push(0.0, 0.0, 0.4375, 1.0, 1.0, 0.5625);
        } else if (n && s && !w && !e) {
            push(0.4375, 0.0, 0.0, 0.5625, 1.0, 1.0);
        } else {
            if (w || e) push(w ? 0.0 : 0.4375, 0.0, 0.4375, e ? 1.0 : 0.5625, 1.0, 0.5625);
            if (n || s) push(0.4375, 0.0, n ? 0.0 : 0.4375, 0.5625, 1.0, s ? 1.0 : 0.4375);
        }
        return;
    }

    if (is_door_id(id)) {
        uint16_t lower_meta = meta;
        uint16_t upper_meta = 0;
        if ((meta & 8u) != 0u) {
            upper_meta = meta;
            if (world && wy > 0) lower_meta = world->get_block_state(wx, wy - 1, wz) & 0xFu;
        } else if (world && wy < 255) {
            upper_meta = world->get_block_state(wx, wy + 1, wz) & 0xFu;
        }
        const uint16_t facing = lower_meta & 3u;
        const bool is_open = (lower_meta & 4u) != 0u;
        const bool hinge_right = (upper_meta & 1u) != 0u;
        const double t = 0.1875;
        if (!is_open) {
            if (facing == 0u) push(0.0, 0.0, 0.0, t, 1.0, 1.0);
            else if (facing == 1u) push(0.0, 0.0, 0.0, 1.0, 1.0, t);
            else if (facing == 2u) push(1.0 - t, 0.0, 0.0, 1.0, 1.0, 1.0);
            else push(0.0, 0.0, 1.0 - t, 1.0, 1.0, 1.0);
        } else {
            if (facing == 0u) {
                if (!hinge_right) push(0.0, 0.0, 0.0, 1.0, 1.0, t);
                else push(0.0, 0.0, 1.0 - t, 1.0, 1.0, 1.0);
            } else if (facing == 1u) {
                if (!hinge_right) push(1.0 - t, 0.0, 0.0, 1.0, 1.0, 1.0);
                else push(0.0, 0.0, 0.0, t, 1.0, 1.0);
            } else if (facing == 2u) {
                if (!hinge_right) push(0.0, 0.0, 1.0 - t, 1.0, 1.0, 1.0);
                else push(0.0, 0.0, 0.0, 1.0, 1.0, t);
            } else {
                if (!hinge_right) push(0.0, 0.0, 0.0, t, 1.0, 1.0);
                else push(1.0 - t, 0.0, 0.0, 1.0, 1.0, 1.0);
            }
        }
        return;
    }

    // All remaining solid blocks (including barrier 166) -> full 1x1x1 cube
    push(0.0, 0.0, 0.0, 1.0, 1.0, 1.0);
}

struct StaticCollisionTable {
    StaticColEntry entries[4096]{};

    StaticCollisionTable() {
        SmallBoxList tmp;
        for (uint16_t st = 0; st < 4096u; ++st) {
            const uint16_t id = st >> 4;
            if (is_fence_id(id) || is_wall_id(id) || is_pane_id(id) || is_door_id(id)) {
                entries[st].kind = ColKind::NEIGHBOR_DEP;
                continue;
            }
            tmp.clear();
            compute_static_boxes_uncached(0, 0, 0, st, nullptr, tmp);
            if (tmp.count == 0u) {
                entries[st].kind = ColKind::EMPTY;
            } else if (tmp.count == 1u &&
                       tmp.data[0].min_x == 0.0 && tmp.data[0].min_y == 0.0 && tmp.data[0].min_z == 0.0 &&
                       tmp.data[0].max_x == 1.0 && tmp.data[0].max_y == 1.0 && tmp.data[0].max_z == 1.0) {
                entries[st].kind = ColKind::FULL_CUBE;
            } else {
                entries[st].kind = ColKind::STATIC_BOXES;
                entries[st].count = std::min<uint8_t>(tmp.count, 5u);
                for (uint8_t i = 0; i < entries[st].count; ++i) {
                    entries[st].boxes[i] = tmp.data[i];
                }
            }
        }
    }
};

const StaticCollisionTable& static_collision_table() {
    static const StaticCollisionTable kTable;
    return kTable;
}

}  // namespace

bool block_affects_movement(uint16_t state) {
    const uint16_t id = state >> 4;
    if (id == 0u || id >= 198u) return false;
    if (is_block_liquid(state) || id == 30u || id == 65u) return true;
    const StaticColEntry& e = static_collision_table().entries[state & 0x0FFFu];
    return e.kind != ColKind::EMPTY;
}

void get_block_collision_boxes_fast(
    int wx, int wy, int wz,
    uint16_t state,
    const ChunkWorld* world,
    SmallBoxList& out) {
    out.clear();
    if ((state >> 4) >= 198u) return;
    const StaticColEntry& e = static_collision_table().entries[state & 0x0FFFu];
    switch (e.kind) {
        case ColKind::EMPTY:
            return;
        case ColKind::FULL_CUBE:
            out.push_back({static_cast<double>(wx), static_cast<double>(wy), static_cast<double>(wz),
                           static_cast<double>(wx + 1), static_cast<double>(wy + 1), static_cast<double>(wz + 1)});
            return;
        case ColKind::STATIC_BOXES:
            for (uint8_t i = 0; i < e.count; ++i) {
                const AABB& b = e.boxes[i];
                out.push_back({wx + b.min_x, wy + b.min_y, wz + b.min_z,
                               wx + b.max_x, wy + b.max_y, wz + b.max_z});
            }
            return;
        case ColKind::NEIGHBOR_DEP:
            compute_static_boxes_uncached(wx, wy, wz, state, world, out);
            return;
    }
}

void get_block_collision_boxes(
    int wx, int wy, int wz,
    uint16_t state,
    const ChunkWorld* world,
    std::vector<AABB>& out) {
    out.clear();
    SmallBoxList fast;
    get_block_collision_boxes_fast(wx, wy, wz, state, world, fast);
    for (const AABB& b : fast) {
        out.push_back(b);
    }
}

void collect_colliding_boxes(
    const ChunkWorld& world,
    const AABB& query,
    std::vector<AABB>& out) {
    out.clear();
    const int min_x = mc_floor_double(query.min_x);
    const int max_x = mc_floor_double(query.max_x + 1.0);
    const int min_y = std::max(0, mc_floor_double(query.min_y) - 1);
    const int max_y = std::min(255, mc_floor_double(query.max_y + 1.0));
    const int min_z = mc_floor_double(query.min_z);
    const int max_z = mc_floor_double(query.max_z + 1.0);

    SmallBoxList tmp;
    for (int wx = min_x; wx <= max_x; ++wx) {
        for (int wz = min_z; wz <= max_z; ++wz) {
            const ChunkColumn16* col = world.find_chunk(wx >> 4, wz >> 4);
            if (!col) continue;
            const int lx = wx & 15;
            const int lz = wz & 15;
            for (int wy = min_y; wy <= max_y; ++wy) {
                const uint16_t st = col->get_state(lx, wy, lz);
                if (st == 0u) continue;
                get_block_collision_boxes_fast(wx, wy, wz, st, &world, tmp);
                for (const AABB& b : tmp) {
                    if (b.intersects(query)) {
                        out.push_back(b);
                    }
                }
            }
        }
    }
}

}  // namespace ss
