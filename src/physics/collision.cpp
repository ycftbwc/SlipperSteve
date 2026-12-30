#include "physics/collision.hpp"
#include "physics/math_helper.hpp"
#include "world/chunk_world.hpp"

#include <algorithm>

namespace ss {

namespace {

// Block.isFullCube() with an opaque material, not a gourd and not a barrier: what fences and walls attach to
inline bool is_fence_support(uint16_t id) {
    switch (id) {
        case 0: case 6: case 8: case 9: case 10: case 11: case 18: case 20: case 26: case 27: case 28:
        case 29: case 30: case 31: case 32: case 33: case 34: case 36: case 37: case 38: case 39: case 40:
        case 44: case 46: case 50: case 51: case 53: case 54: case 55: case 59: case 60: case 63: case 64:
        case 65: case 66: case 67: case 68: case 69: case 70: case 71: case 72: case 75: case 76: case 77:
        case 78: case 79: case 81: case 83: case 85: case 86: case 89: case 90: case 91: case 92: case 93:
        case 94: case 95: case 96: case 101: case 102: case 103: case 104: case 105: case 106: case 107:
        case 108: case 109: case 111: case 113: case 114: case 115: case 116: case 117: case 118: case 119:
        case 122: case 126: case 127: case 128: case 130: case 131: case 132: case 134: case 135: case 136:
        case 138: case 139: case 140: case 141: case 142: case 143: case 144: case 145: case 146: case 147:
        case 148: case 149: case 150: case 151: case 154: case 156: case 157: case 160: case 161: case 163:
        case 164: case 166: case 167: case 169: case 171: case 175: case 176: case 177: case 178: case 180:
        case 182:
            return false;
        default:
            return id < 183;
    }
}

// Block.isFullBlock() plus glass and other panes: what glass panes and iron bars attach to
inline bool is_pane_support(uint16_t id) {
    switch (id) {
        case 18: case 20: case 46: case 86: case 89: case 91: case 95: case 101: case 102: case 103:
        case 160: case 161: case 169:
            return true;
        case 52: case 120: case 165:  // full cubes that are not opaque
            return false;
        default:
            return is_fence_support(id);
    }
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

// Plate of the given thickness on the wall a block with EnumFacing meta (2=N 3=S 4=W 5=E) hangs from
template <typename Push>
inline void push_wall_plate(uint16_t meta, double t, double y0, double y1, Push&& push) {
    switch (meta & 7u) {
        case 2u: push(0.0, y0, 1.0 - t, 1.0, y1, 1.0); break;
        case 3u: push(0.0, y0, 0.0, 1.0, y1, t); break;
        case 4u: push(1.0 - t, y0, 0.0, 1.0, y1, 1.0); break;
        case 5u: push(0.0, y0, 0.0, t, y1, 1.0); break;
        default: push(0.0, y0, 1.0 - t, 1.0, y1, 1.0); break;  // invalid meta reads as north
    }
}

// Slab of thickness t on the side a 6-way facing points to (0=D 1=U 2=N 3=S 4=W 5=E)
template <typename Push>
inline void push_facing_slab(uint16_t facing, double t, Push&& push) {
    switch (facing) {
        case 0u: push(0.0, 0.0, 0.0, 1.0, t, 1.0); break;
        case 1u: push(0.0, 1.0 - t, 0.0, 1.0, 1.0, 1.0); break;
        case 2u: push(0.0, 0.0, 0.0, 1.0, 1.0, t); break;
        case 3u: push(0.0, 0.0, 1.0 - t, 1.0, 1.0, 1.0); break;
        case 4u: push(0.0, 0.0, 0.0, t, 1.0, 1.0); break;
        default: push(1.0 - t, 0.0, 0.0, 1.0, 1.0, 1.0); break;
    }
}

struct Sides {
    bool n = false, s = false, w = false, e = false;
};

Sides connections(int wx, int wy, int wz, uint16_t id, const ChunkWorld* world) {
    if (!world) return {};
    auto conn = [&](int nx, int nz) {
        const uint16_t nid = world->get_block_state(nx, wy, nz) >> 4;
        if (is_pane_id(id)) return is_pane_support(nid);
        if (is_fence_gate_id(nid)) return true;
        if (is_wall_id(id)) return is_wall_id(nid) || is_fence_support(nid);
        // Nether brick fences and wooden fences do not join each other
        if (is_fence_id(nid)) return (nid == 113) == (id == 113);
        return is_fence_support(nid);
    };
    return {conn(wx, wz - 1), conn(wx, wz + 1), conn(wx - 1, wz), conn(wx + 1, wz)};
}

template <typename Push>
inline void push_wall(const Sides& c, double height, Push&& push) {
    double x0 = c.w ? 0.0 : 0.25, x1 = c.e ? 1.0 : 0.75;
    double z0 = c.n ? 0.0 : 0.25, z1 = c.s ? 1.0 : 0.75;
    if (c.n && c.s && !c.w && !c.e) {
        x0 = 0.3125;
        x1 = 0.6875;
    } else if (!c.n && !c.s && c.w && c.e) {
        z0 = 0.3125;
        z1 = 0.6875;
    }
    push(x0, 0.0, z0, x1, height, z1);
}

// BlockStairs: base slab, then the step, which shrinks at outer corners and gains a quarter at inner ones.
// Facing meta: 0=E 1=W 2=S 3=N; +4 = upside down.
template <typename Push>
void push_stairs(int wx, int wy, int wz, uint16_t meta, const ChunkWorld* world, Push&& push) {
    const bool top = (meta & 4u) != 0u;
    if (top) push(0.0, 0.5, 0.0, 1.0, 1.0, 1.0);
    else     push(0.0, 0.0, 0.0, 1.0, 0.5, 1.0);
    const double y0 = top ? 0.0 : 0.5;
    const double y1 = top ? 0.5 : 1.0;

    enum : int { E = 0, W = 1, S = 2, N = 3 };
    const int facing = meta & 3;
    constexpr int kDx[4] = {1, -1, 0, 0};
    constexpr int kDz[4] = {0, 0, 1, -1};
    // Facing of a neighboring stair with the same half, else -1
    auto stair = [&](int dir) -> int {
        if (!world) return -1;
        const uint16_t st = world->get_block_state(wx + kDx[dir], wy, wz + kDz[dir]);
        if (!is_stairs_id(st >> 4) || ((st & 4u) != 0u) != top) return -1;
        return st & 3;
    };
    auto same = [&](int dir) { return stair(dir) == facing; };

    double x0 = (facing == E) ? 0.5 : 0.0, x1 = (facing == W) ? 0.5 : 1.0;
    double z0 = (facing == S) ? 0.5 : 0.0, z1 = (facing == N) ? 0.5 : 1.0;
    bool outer = false;
    const int ahead = stair(facing);
    if (facing == E || facing == W) {
        if (ahead == N && !same(S))      { z1 = 0.5; outer = true; }
        else if (ahead == S && !same(N)) { z0 = 0.5; outer = true; }
    } else {
        if (ahead == W && !same(E))      { x1 = 0.5; outer = true; }
        else if (ahead == E && !same(W)) { x0 = 0.5; outer = true; }
    }
    push(x0, y0, z0, x1, y1, z1);
    if (outer) return;

    const int behind = stair(facing ^ 1);
    if (facing == E || facing == W) {
        const double qx = (facing == E) ? 0.0 : 0.5;
        if (behind == N && !same(N))      push(qx, y0, 0.0, qx + 0.5, y1, 0.5);
        else if (behind == S && !same(S)) push(qx, y0, 0.5, qx + 0.5, y1, 1.0);
    } else {
        const double qz = (facing == S) ? 0.0 : 0.5;
        if (behind == W && !same(W))      push(0.0, y0, qz, 0.5, y1, qz + 0.5);
        else if (behind == E && !same(E)) push(0.5, y0, qz, 1.0, y1, qz + 0.5);
    }
}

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
        case 55: case 59: case 63: case 66: case 68: case 69: case 70: case 72:
        case 75: case 76: case 77: case 83: case 90: case 104: case 105: case 106: case 115:
        case 119: case 131: case 132: case 141: case 142: case 143: case 147:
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
        case 34: {  // piston head and arm
            push_facing_slab(meta & 7u, 0.25, push);
            switch (meta & 7u) {
                case 0u: push(0.375, 0.25, 0.375, 0.625, 1.0, 0.625); break;
                case 1u: push(0.375, 0.0, 0.375, 0.625, 0.75, 0.625); break;
                case 2u: push(0.25, 0.375, 0.25, 0.75, 0.625, 1.0); break;
                case 3u: push(0.25, 0.375, 0.0, 0.75, 0.625, 0.75); break;
                case 4u: push(0.375, 0.25, 0.25, 0.625, 0.75, 1.0); break;
                default: push(0.0, 0.375, 0.25, 0.75, 0.625, 0.75); break;
            }
            return;
        }
        case 65:  // ladder: a thin solid plate, climbing works by walking into it
            push_wall_plate(meta, 0.125, 0.0, 1.0, push);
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
        case 127: {  // cocoa
            const double j = static_cast<double>(4 + ((meta >> 2u) & 3u) * 2);
            const double y0 = (12.0 - (j + 1.0)) / 16.0;
            const double h0 = (8.0 - j * 0.5) / 16.0;
            const double h1 = (8.0 + j * 0.5) / 16.0;
            switch (meta & 3u) {
                case 0u: push(h0, y0, (15.0 - j) / 16.0, h1, 0.75, 0.9375); break;
                case 1u: push(0.0625, y0, h0, (1.0 + j) / 16.0, 0.75, h1); break;
                case 2u: push(h0, y0, 0.0625, h1, 0.75, (1.0 + j) / 16.0); break;
                default: push((15.0 - j) / 16.0, y0, h0, 0.9375, 0.75, h1); break;
            }
            return;
        }
        case 140:  // flower_pot
            push(0.3125, 0.0, 0.3125, 0.6875, 0.375, 0.6875);
            return;
        case 122:  // dragon_egg
            push(0.0625, 0.0, 0.0625, 0.9375, 1.0, 0.9375);
            return;
        case 144:  // skull
            switch (meta & 7u) {
                case 2u: push(0.25, 0.25, 0.5, 0.75, 0.75, 1.0); break;
                case 3u: push(0.25, 0.25, 0.0, 0.75, 0.75, 0.5); break;
                case 4u: push(0.5, 0.25, 0.25, 1.0, 0.75, 0.75); break;
                case 5u: push(0.0, 0.25, 0.25, 0.5, 0.75, 0.75); break;
                default: push(0.25, 0.0, 0.25, 0.75, 0.5, 0.75); break;
            }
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
            push(0.0, 0.0, 0.0, 0.125, 1.0, 1.0);
            push(0.0, 0.0, 0.0, 1.0, 1.0, 0.125);
            push(0.875, 0.0, 0.0, 1.0, 1.0, 1.0);
            push(0.0, 0.0, 0.875, 1.0, 1.0, 1.0);
            return;
        case 171:  // carpet
            push(0.0, 0.0, 0.0, 1.0, 0.0625, 1.0);
            return;
        default:
            break;
    }

    if (is_stairs_id(id)) {
        push_stairs(wx, wy, wz, meta, world, push);
        return;
    }

    if (is_fence_gate_id(id)) {
        if ((meta & 4u) != 0u) return;  // open gate
        if ((meta & 1u) == 0u) push(0.0, 0.0, 0.375, 1.0, 1.5, 0.625);
        else                   push(0.375, 0.0, 0.0, 0.625, 1.5, 1.0);
        return;
    }

    if (is_fence_id(id)) {
        const Sides c = connections(wx, wy, wz, id, world);
        if (c.n || c.s) push(0.375, 0.0, c.n ? 0.0 : 0.375, 0.625, 1.5, c.s ? 1.0 : 0.625);
        if (c.w || c.e || (!c.n && !c.s)) push(c.w ? 0.0 : 0.375, 0.0, 0.375, c.e ? 1.0 : 0.625, 1.5, 0.625);
        return;
    }

    if (is_wall_id(id)) {
        push_wall(connections(wx, wy, wz, id, world), 1.5, push);
        return;
    }

    if (is_pane_id(id)) {
        const Sides c = connections(wx, wy, wz, id, world);
        const bool any = c.n || c.s || c.w || c.e;
        if ((c.w && c.e) || !any) push(0.0, 0.0, 0.4375, 1.0, 1.0, 0.5625);
        else if (c.w)             push(0.0, 0.0, 0.4375, 0.5, 1.0, 0.5625);
        else if (c.e)             push(0.5, 0.0, 0.4375, 1.0, 1.0, 0.5625);
        if ((c.n && c.s) || !any) push(0.4375, 0.0, 0.0, 0.5625, 1.0, 1.0);
        else if (c.n)             push(0.4375, 0.0, 0.0, 0.5625, 1.0, 0.5);
        else if (c.s)             push(0.4375, 0.0, 0.5, 0.5625, 1.0, 1.0);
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
            if (is_fence_id(id) || is_wall_id(id) || is_pane_id(id) || is_door_id(id) ||
                is_stairs_id(id)) {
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
    if (is_block_liquid(state) || id == 30u || is_block_ladder(state)) return true;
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

void get_block_selection_boxes(
    int wx, int wy, int wz,
    uint16_t state,
    const ChunkWorld* world,
    SmallBoxList& out) {
    out.clear();
    const uint16_t id = state >> 4;
    const uint16_t meta = state & 0xFu;
    if (id >= 198u) return;
    auto push = [&](double x0, double y0, double z0, double x1, double y1, double z1) {
        out.push_back({wx + x0, wy + y0, wz + z0, wx + x1, wy + y1, wz + z1});
    };
    auto centered = [&](double r, double h) { push(0.5 - r, 0.0, 0.5 - r, 0.5 + r, h, 0.5 + r); };
    // Levers, torches and hooks stick out of the wall they hang from
    auto wall_stub = [&](int facing, double r) {
        const double d = r * 2.0;
        switch (facing) {
            case 5: push(0.0, 0.2, 0.5 - r, d, 0.8, 0.5 + r); break;
            case 4: push(1.0 - d, 0.2, 0.5 - r, 1.0, 0.8, 0.5 + r); break;
            case 3: push(0.5 - r, 0.2, 0.0, 0.5 + r, 0.8, d); break;
            default: push(0.5 - r, 0.2, 1.0 - d, 0.5 + r, 0.8, 1.0); break;
        }
    };
    constexpr int kAttach[6] = {0, 5, 4, 3, 2, 1};      // torch, button and lever meta -> EnumFacing
    constexpr int kHorizontal[4] = {3, 4, 2, 5};        // EnumFacing.getHorizontal

    switch (id) {
        case 0: case 8: case 9: case 10: case 11: case 36: case 51:
            return;  // not targetable
        case 6: case 31: case 32: centered(0.4, 0.8); return;                    // sapling, grass, dead bush
        case 37: case 38: centered(0.2, 0.6); return;                            // flowers
        case 39: case 40: centered(0.2, 0.4); return;                            // mushrooms
        case 59: case 115: case 141: case 142: push(0.0, 0.0, 0.0, 1.0, 0.25, 1.0); return;  // crops
        case 104: case 105: centered(0.125, static_cast<double>((meta & 7u) * 2u + 2u) / 16.0); return;  // stems
        case 83: centered(0.375, 1.0); return;                                   // reeds
        case 63: case 176: centered(0.25, 1.0); return;                          // standing sign, banner
        case 68: push_wall_plate(meta, 0.125, 0.28125, 0.78125, push); return;   // wall sign
        case 177: push_wall_plate(meta, 0.125, 0.0, 0.78125, push); return;      // wall banner
        case 27: case 28: case 157: case 66: {                                   // rails
            const uint16_t shape = (id == 66) ? meta : static_cast<uint16_t>(meta & 7u);
            push(0.0, 0.0, 0.0, 1.0, (shape >= 2u && shape <= 5u) ? 0.625 : 0.125, 1.0);
            return;
        }
        case 29: case 33:                                                        // piston base
            if ((meta & 8u) == 0u) push(0.0, 0.0, 0.0, 1.0, 1.0, 1.0);
            else push_facing_slab(static_cast<uint16_t>((meta & 7u) ^ 1u), 0.75, push);
            return;
        case 34: push_facing_slab(meta & 7u, 0.25, push); return;                // piston head
        case 50: case 75: case 76:                                               // torches
            if (meta >= 1u && meta <= 4u) wall_stub(kAttach[meta], 0.15);
            else centered(0.1, 0.6);
            return;
        case 55: push(0.0, 0.0, 0.0, 1.0, 0.0625, 1.0); return;                  // redstone wire
        case 69:                                                                 // lever
            switch (meta & 7u) {
                case 1u: case 2u: case 3u: case 4u: wall_stub(kAttach[meta & 7u], 0.1875); return;
                case 5u: case 6u: centered(0.25, 0.6); return;
                default: push(0.25, 0.4, 0.25, 0.75, 1.0, 0.75); return;
            }
        case 70: case 72: case 147: case 148:                                    // pressure plates
            push(0.0625, 0.0, 0.0625, 0.9375, (meta != 0u) ? 0.03125 : 0.0625, 0.9375);
            return;
        case 77: case 143: {                                                     // buttons
            const double t = (meta & 8u) ? 0.0625 : 0.125;
            const uint16_t m = meta & 7u;
            switch (m <= 5u ? kAttach[m] : 1) {
                case 5: push(0.0, 0.375, 0.3125, t, 0.625, 0.6875); return;
                case 4: push(1.0 - t, 0.375, 0.3125, 1.0, 0.625, 0.6875); return;
                case 3: push(0.3125, 0.375, 0.0, 0.6875, 0.625, t); return;
                case 2: push(0.3125, 0.375, 1.0 - t, 0.6875, 0.625, 1.0); return;
                case 1: push(0.3125, 0.0, 0.375, 0.6875, t, 0.625); return;
                default: push(0.3125, 1.0 - t, 0.375, 0.6875, 1.0, 0.625); return;
            }
        }
        case 78: push(0.0, 0.0, 0.0, 1.0, static_cast<double>((meta & 7u) + 1u) * 0.125, 1.0); return;  // snow
        case 90: {                                                               // portal
            const bool z_axis = (meta & 3u) == 2u;
            push(z_axis ? 0.375 : 0.0, 0.0, z_axis ? 0.0 : 0.375, z_axis ? 0.625 : 1.0, 1.0, z_axis ? 1.0 : 0.625);
            return;
        }
        case 54: case 146: {                                                     // chest, joined to its other half
            bool n = false, s = false, w = false, e = false;
            if (world) {
                n = (world->get_block_state(wx, wy, wz - 1) >> 4) == id;
                s = !n && (world->get_block_state(wx, wy, wz + 1) >> 4) == id;
                w = !n && !s && (world->get_block_state(wx - 1, wy, wz) >> 4) == id;
                e = !n && !s && !w && (world->get_block_state(wx + 1, wy, wz) >> 4) == id;
            }
            push(w ? 0.0 : 0.0625, 0.0, n ? 0.0 : 0.0625, e ? 1.0 : 0.9375, 0.875, s ? 1.0 : 0.9375);
            return;
        }
        case 60: push(0.0, 0.0, 0.0, 1.0, 0.9375, 1.0); return;                  // farmland
        case 117: push(0.0, 0.0, 0.0, 1.0, 0.125, 1.0); return;                  // brewing stand
        case 119: push(0.0, 0.0, 0.0, 1.0, 0.0625, 1.0); return;                 // end portal
        case 120: push(0.0, 0.0, 0.0, 1.0, 0.8125, 1.0); return;                 // end portal frame
        case 131: wall_stub(kHorizontal[meta & 3u], 0.1875); return;             // tripwire hook
        case 132:                                                                // tripwire
            if ((meta & 2u) == 0u)      push(0.0, 0.0, 0.0, 1.0, 0.09375, 1.0);
            else if ((meta & 4u) == 0u) push(0.0, 0.0, 0.0, 1.0, 0.5, 1.0);
            else                        push(0.0, 0.0625, 0.0, 1.0, 0.15625, 1.0);
            return;
        case 106: {                                                              // vine: S=1 W=2 N=4 E=8
            const bool vs = (meta & 1u) != 0u, vw = (meta & 2u) != 0u, vn = (meta & 4u) != 0u, ve = (meta & 8u) != 0u;
            const int sides = vs + vw + vn + ve;
            if (sides == 0) {
                const uint16_t up = world ? (world->get_block_state(wx, wy + 1, wz) >> 4) : uint16_t{0};
                if (is_pane_support(up)) push(0.0, 0.9375, 0.0, 1.0, 1.0, 1.0);
            } else if (sides > 1) {
                push(0.0, 0.0, 0.0, 1.0, 1.0, 1.0);
            } else {
                push(ve ? 0.9375 : 0.0, 0.0, vs ? 0.9375 : 0.0, vw ? 0.0625 : 1.0, 1.0, vn ? 0.0625 : 1.0);
            }
            return;
        }
        case 30: case 81: case 88: case 118: case 154: case 175:                 // solid shape differs from outline
            push(0.0, 0.0, 0.0, 1.0, 1.0, 1.0);
            return;
        default:
            break;
    }
    if (is_fence_id(id)) {
        const Sides c = connections(wx, wy, wz, id, world);
        push(c.w ? 0.0 : 0.375, 0.0, c.n ? 0.0 : 0.375, c.e ? 1.0 : 0.625, 1.0, c.s ? 1.0 : 0.625);
        return;
    }
    if (is_wall_id(id)) {
        const Sides c = connections(wx, wy, wz, id, world);
        const bool straight = (c.n && c.s && !c.w && !c.e) || (!c.n && !c.s && c.w && c.e);
        push_wall(c, straight ? 0.8125 : 1.0, push);
        return;
    }
    if (is_fence_gate_id(id)) {
        if ((meta & 1u) == 0u) push(0.0, 0.0, 0.375, 1.0, 1.0, 0.625);
        else                   push(0.375, 0.0, 0.0, 0.625, 1.0, 1.0);
        return;
    }
    if (is_pane_id(id)) {
        const Sides c = connections(wx, wy, wz, id, world);
        const bool any = c.n || c.s || c.w || c.e;
        const bool full_x = (c.w && c.e) || !any;
        const bool full_z = (c.n && c.s) || !any;
        push((full_x || c.w) ? 0.0 : 0.4375, 0.0, (full_z || c.n) ? 0.0 : 0.4375,
             (full_x || c.e) ? 1.0 : 0.5625, 1.0, (full_z || c.s) ? 1.0 : 0.5625);
        return;
    }
    if (is_stairs_id(id)) {
        push_stairs(wx, wy, wz, meta, nullptr, push);  // vanilla ray traces the straight shape even at corners
        return;
    }
    get_block_collision_boxes_fast(wx, wy, wz, state, world, out);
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
