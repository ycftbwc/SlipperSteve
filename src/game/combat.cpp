#include "game/combat.hpp"

#include "physics/collision.hpp"
#include "physics/math_helper.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace ss {

namespace {

void mc_look_vector_lut_d(float yaw_deg, float pitch_deg, double& dx, double& dy, double& dz) {
    const double f = static_cast<double>(mc_cos(-yaw_deg * 0.017453292f - 3.1415927f));
    const double f1 = static_cast<double>(mc_sin(-yaw_deg * 0.017453292f - 3.1415927f));
    const double f2 = -static_cast<double>(mc_cos(-pitch_deg * 0.017453292f));
    const double f3 = static_cast<double>(mc_sin(-pitch_deg * 0.017453292f));
    const double vx = f1 * f2;
    const double vy = f3;
    const double vz = f * f2;
    const double len2 = vx * vx + vy * vy + vz * vz;
    if (len2 > 1e-24) {
        const double inv = 1.0 / std::sqrt(len2);
        dx = vx * inv;
        dy = vy * inv;
        dz = vz * inv;
    } else {
        dx = 0.0;
        dy = 0.0;
        dz = 0.0;
    }
}

bool intersect_ray_aabb(
    double ox, double oy, double oz,
    double dx, double dy, double dz,
    const AABB& b, double max_t,
    double& out_t, int8_t& out_face) {
    double tmin = 0.0;
    double tmax = max_t;
    int8_t hit_face = 1;

    auto slab = [&](double o, double d, double bmin, double bmax, int8_t neg_f, int8_t pos_f) -> bool {
        if (std::abs(d) < 1e-9) {
            return o >= bmin && o <= bmax;
        }
        double inv = 1.0 / d;
        double t1 = (bmin - o) * inv;
        double t2 = (bmax - o) * inv;
        int8_t f = neg_f;
        if (t1 > t2) {
            std::swap(t1, t2);
            f = pos_f;
        }
        if (t1 > tmin) {
            tmin = t1;
            hit_face = f;
        }
        tmax = std::min(tmax, t2);
        return tmin <= tmax;
    };

    if (!slab(ox, dx, b.min_x, b.max_x, 4, 5)) return false;  // -X, +X
    if (!slab(oy, dy, b.min_y, b.max_y, 0, 1)) return false;  // -Y, +Y
    if (!slab(oz, dz, b.min_z, b.max_z, 2, 3)) return false;  // -Z, +Z

    if (tmin < 0.0) tmin = 0.0;
    out_t = tmin;
    out_face = hit_face;
    return true;
}

int count_recent_clicks(const std::deque<uint64_t>& q, uint64_t now_ns) {
    int cnt = 0;
    for (auto it = q.rbegin(); it != q.rend(); ++it) {
        if (now_ns >= *it && (now_ns - *it) <= 1000000000ULL) {
            ++cnt;
        } else if (*it < now_ns) {
            break;
        }
    }
    return cnt;
}

void push_click_time(std::deque<uint64_t>& q, uint64_t now_ns) {
    while (!q.empty() && now_ns >= q.front() && (now_ns - q.front()) > 1000000000ULL) {
        q.pop_front();
    }
    q.push_back(now_ns);
}

}  // namespace

bool raycast_world_block_d(
    double ox, double oy, double oz,
    double dx, double dy, double dz,
    double max_dist, const ChunkWorld& world, RaycastResult& out,
    bool stop_on_liquid_source) {
    out = RaycastResult{};

    int32_t bx = static_cast<int32_t>(std::floor(ox));
    int32_t by = static_cast<int32_t>(std::floor(oy));
    int32_t bz = static_cast<int32_t>(std::floor(oz));

    const int32_t step_x = (dx >= 0.0) ? 1 : -1;
    const int32_t step_y = (dy >= 0.0) ? 1 : -1;
    const int32_t step_z = (dz >= 0.0) ? 1 : -1;

    auto init_tmax = [](double o, double d, int32_t b, int32_t step) -> double {
        if (std::abs(d) < 1e-9) return 1e30;
        const double next_boundary = static_cast<double>(b + (step > 0 ? 1 : 0));
        return (next_boundary - o) / d;
    };
    double tmax_x = init_tmax(ox, dx, bx, step_x);
    double tmax_y = init_tmax(oy, dy, by, step_y);
    double tmax_z = init_tmax(oz, dz, bz, step_z);

    const double tdelta_x = (std::abs(dx) < 1e-9) ? 1e30 : std::abs(1.0 / dx);
    const double tdelta_y = (std::abs(dy) < 1e-9) ? 1e30 : std::abs(1.0 / dy);
    const double tdelta_z = (std::abs(dz) < 1e-9) ? 1e30 : std::abs(1.0 / dz);

    SmallBoxList boxes;
    double cur_t = 0.0;
    for (int iter = 0; iter < 64 && cur_t <= max_dist; ++iter) {
        const uint16_t st = world.get_block_state(bx, by, bz);
        const uint16_t bid = st >> 4;
        const bool is_liq_src = stop_on_liquid_source && (bid >= 8 && bid <= 11) && ((st & 0xFu) == 0u);
        if (is_liq_src) {
            const AABB full{static_cast<double>(bx), static_cast<double>(by), static_cast<double>(bz),
                            static_cast<double>(bx + 1), static_cast<double>(by + 1), static_cast<double>(bz + 1)};
            double ht = 0.0;
            int8_t hf = 1;
            if (intersect_ray_aabb(ox, oy, oz, dx, dy, dz, full, max_dist, ht, hf) && ht <= max_dist) {
                out.kind = RaycastResult::Kind::BLOCK;
                out.bx = bx;
                out.by = by;
                out.bz = bz;
                out.face = hf;
                out.dist = ht;
                out.hit_wx = static_cast<float>(ox + dx * ht);
                out.hit_wy = static_cast<float>(oy + dy * ht);
                out.hit_wz = static_cast<float>(oz + dz * ht);
                out.hit_cx = std::clamp(out.hit_wx - static_cast<float>(bx), 0.0f, 1.0f);
                out.hit_cy = std::clamp(out.hit_wy - static_cast<float>(by), 0.0f, 1.0f);
                out.hit_cz = std::clamp(out.hit_wz - static_cast<float>(bz), 0.0f, 1.0f);
                return true;
            }
        } else if (bid != 0 && !(bid >= 8 && bid <= 11)) {
            if (bid == 30u) {
                boxes.clear();
                boxes.push_back({static_cast<double>(bx), static_cast<double>(by), static_cast<double>(bz),
                                 static_cast<double>(bx + 1), static_cast<double>(by + 1), static_cast<double>(bz + 1)});
            } else if (bid == 65u) {
                boxes.clear();
                const uint16_t meta = st & 0xFu;
                if (meta == 2u)      boxes.push_back({bx + 0.0,   by + 0.0, bz + 0.875, bx + 1.0,   by + 1.0, bz + 1.0});
                else if (meta == 3u) boxes.push_back({bx + 0.0,   by + 0.0, bz + 0.0,   bx + 1.0,   by + 1.0, bz + 0.125});
                else if (meta == 4u) boxes.push_back({bx + 0.875, by + 0.0, bz + 0.0,   bx + 1.0,   by + 1.0, bz + 1.0});
                else                 boxes.push_back({bx + 0.0,   by + 0.0, bz + 0.0,   bx + 0.125, by + 1.0, bz + 1.0});
            } else {
                get_block_collision_boxes_fast(bx, by, bz, st, &world, boxes);
            }
            double best_t = max_dist + 1.0;
            int8_t best_face = 1;
            bool hit = false;
            for (const AABB& b : boxes) {
                // Vanilla 1.8.9 selection bounds cap fence/wall/gate height at 1.0 (not 1.5 movement box)
                AABB sel = b;
                const double block_top = static_cast<double>(by + 1);
                if (sel.max_y > block_top) sel.max_y = block_top;
                double ht = 0.0;
                int8_t hf = 1;
                if (intersect_ray_aabb(ox, oy, oz, dx, dy, dz, sel, max_dist, ht, hf) && ht < best_t) {
                    best_t = ht;
                    best_face = hf;
                    hit = true;
                }
            }
            if (hit && best_t <= max_dist) {
                out.kind = RaycastResult::Kind::BLOCK;
                out.bx = bx;
                out.by = by;
                out.bz = bz;
                out.face = best_face;
                out.dist = best_t;
                const double hx = ox + dx * best_t;
                const double hy = oy + dy * best_t;
                const double hz = oz + dz * best_t;
                out.hit_wx = static_cast<float>(hx);
                out.hit_wy = static_cast<float>(hy);
                out.hit_wz = static_cast<float>(hz);
                out.hit_cx = std::clamp(static_cast<float>(hx - bx), 0.0f, 1.0f);
                out.hit_cy = std::clamp(static_cast<float>(hy - by), 0.0f, 1.0f);
                out.hit_cz = std::clamp(static_cast<float>(hz - bz), 0.0f, 1.0f);
                return true;
            }
        }

        if (tmax_x < tmax_y && tmax_x < tmax_z) {
            cur_t = tmax_x;
            bx += step_x;
            tmax_x += tdelta_x;
        } else if (tmax_y < tmax_z) {
            cur_t = tmax_y;
            by += step_y;
            tmax_y += tdelta_y;
        } else {
            cur_t = tmax_z;
            bz += step_z;
            tmax_z += tdelta_z;
        }
    }
    return false;
}

bool raycast_world_block(
    const Vec3& eye, const Vec3& dir, double max_dist,
    const ChunkWorld& world, RaycastResult& out,
    bool stop_on_liquid_source) {
    return raycast_world_block_d(
        static_cast<double>(eye.x), static_cast<double>(eye.y), static_cast<double>(eye.z),
        static_cast<double>(dir.x), static_cast<double>(dir.y), static_cast<double>(dir.z),
        max_dist, world, out, stop_on_liquid_source);
}

RaycastResult raycast_combat_d(
    double ex, double ey, double ez, float yaw_deg, float pitch_deg,
    double block_reach, double entity_reach, int32_t self_eid,
    const ChunkWorld& world, const EntityManager& entities,
    double alpha) {
    double dx = 0.0, dy = 0.0, dz = 0.0;
    mc_look_vector_lut_d(yaw_deg, pitch_deg, dx, dy, dz);

    RaycastResult block_hit{};
    const bool has_block = raycast_world_block_d(ex, ey, ez, dx, dy, dz, block_reach, world, block_hit);
    const double block_limit = has_block ? block_hit.dist : std::max(block_reach, entity_reach);

    RaycastResult primary_hit{};
    bool found_primary = false;
    double best_primary_dist = block_limit;

    RaycastResult invis_stand_hit{};
    bool found_invis_stand = false;
    double best_invis_stand_dist = block_limit;

    for (const auto& [eid, e] : entities.entities) {
        if (eid == self_eid || e.dead || e.spectator || e.armor_stand_marker) continue;
        const bool is_fireball = (e.kind == Entity::Kind::PROJECTILE && (e.mob_type == 63 || e.mob_type == 64));
        const bool is_crystal = (e.kind == Entity::Kind::OTHER && e.mob_type == 51);
        const bool is_armor_stand = (e.kind == Entity::Kind::ARMOR_STAND);
        if (e.kind != Entity::Kind::PLAYER && e.kind != Entity::Kind::MOB &&
            !is_armor_stand && !is_fireball && !is_crystal) {
            continue;
        }

        // Fast coarse AABB range reject (Accelerated Recoiling style)
        const double rpad = block_limit + static_cast<double>(std::max(e.half_width, e.height)) + 2.0;
        const double min_ex = std::min(e.pos_x, e.prev_x), max_ex = std::max(e.pos_x, e.prev_x);
        const double min_ey = std::min(e.pos_y, e.prev_y), max_ey = std::max(e.pos_y, e.prev_y);
        const double min_ez = std::min(e.pos_z, e.prev_z), max_ez = std::max(e.pos_z, e.prev_z);
        if (ex < min_ex - rpad || ex > max_ex + rpad ||
            ey < min_ey - rpad || ey > max_ey + rpad ||
            ez < min_ez - rpad || ez > max_ez + rpad) {
            continue;
        }

        const bool is_invis_stand = is_armor_stand && e.invisible;
        RaycastResult& dst_hit = is_invis_stand ? invis_stand_hit : primary_hit;
        bool& dst_found = is_invis_stand ? found_invis_stand : found_primary;
        double& dst_best = is_invis_stand ? best_invis_stand_dist : best_primary_dist;

        // Vanilla 1.8.9 getCollisionBorderSize(): +0.1f for living/players/stands/crystals, +1.0f for EntityFireball
        const double border = (e.kind == Entity::Kind::PROJECTILE) ? 1.0 : 0.1;
        const AABB box = e.bounding_box_at(alpha).expand(border, border, border);
        const bool inside = (ex >= box.min_x && ex <= box.max_x &&
                             ey >= box.min_y && ey <= box.max_y &&
                             ez >= box.min_z && ez <= box.max_z);
        if (inside) {
            if (!dst_found || dst_best > 0.0) {
                dst_best = 0.0;
                dst_hit = RaycastResult{};
                dst_hit.kind = RaycastResult::Kind::ENTITY;
                dst_hit.entity_id = eid;
                dst_hit.dist = 0.0;
                dst_hit.hit_wx = static_cast<float>(ex);
                dst_hit.hit_wy = static_cast<float>(ey);
                dst_hit.hit_wz = static_cast<float>(ez);
                dst_found = true;
            }
            continue;
        }

        double ht = 0.0;
        int8_t hf = 1;
        if (intersect_ray_aabb(ex, ey, ez, dx, dy, dz, box, dst_best, ht, hf)) {
            if (!dst_found ? (ht <= dst_best) : (ht < dst_best)) {
                dst_best = ht;
                dst_hit = RaycastResult{};
                dst_hit.kind = RaycastResult::Kind::ENTITY;
                dst_hit.entity_id = eid;
                dst_hit.dist = ht;
                dst_hit.hit_wx = static_cast<float>(ex + dx * ht);
                dst_hit.hit_wy = static_cast<float>(ey + dy * ht);
                dst_hit.hit_wz = static_cast<float>(ez + dz * ht);
                dst_found = true;
            }
        }
    }

    if (found_primary) {
        if (best_primary_dist <= entity_reach) {
            return primary_hit;
        }
        // Vanilla EntityRenderer.getMouseOver: entity at 3.0..4.5 blocks turns block behind into MISS
        return RaycastResult{};
    }
    if (found_invis_stand) {
        if (best_invis_stand_dist <= entity_reach) {
            return invis_stand_hit;
        }
        return RaycastResult{};
    }
    return has_block ? block_hit : RaycastResult{};
}

RaycastResult raycast_combat(
    const Vec3& eye, float yaw_deg, float pitch_deg,
    double block_reach, double entity_reach, int32_t self_eid,
    const ChunkWorld& world, const EntityManager& entities,
    double alpha) {
    return raycast_combat_d(
        static_cast<double>(eye.x), static_cast<double>(eye.y), static_cast<double>(eye.z),
        yaw_deg, pitch_deg, block_reach, entity_reach, self_eid, world, entities, alpha);
}

namespace {

enum class ToolCat : uint8_t {
    NONE = 0,
    PICK,
    AXE,
    SHOVEL,
    SWORD,
    SHEARS,
};

struct BlockBreakSpec {
    float hardness = 1.5f;
    ToolCat req_tool = ToolCat::PICK;
    uint8_t min_tier = 0;
    bool hand_harvestable = false;
};

void classify_held_tool(int16_t id, ToolCat& cat, uint8_t& tier, float& speed) {
    cat = ToolCat::NONE;
    tier = 0;
    speed = 1.0f;
    switch (id) {
        case 269: cat = ToolCat::SHOVEL; tier = 0; speed = 2.0f; break;
        case 273: cat = ToolCat::SHOVEL; tier = 1; speed = 4.0f; break;
        case 256: cat = ToolCat::SHOVEL; tier = 2; speed = 6.0f; break;
        case 277: cat = ToolCat::SHOVEL; tier = 3; speed = 8.0f; break;
        case 284: cat = ToolCat::SHOVEL; tier = 0; speed = 12.0f; break;

        case 270: cat = ToolCat::PICK; tier = 0; speed = 2.0f; break;
        case 274: cat = ToolCat::PICK; tier = 1; speed = 4.0f; break;
        case 257: cat = ToolCat::PICK; tier = 2; speed = 6.0f; break;
        case 278: cat = ToolCat::PICK; tier = 3; speed = 8.0f; break;
        case 285: cat = ToolCat::PICK; tier = 0; speed = 12.0f; break;

        case 271: cat = ToolCat::AXE; tier = 0; speed = 2.0f; break;
        case 275: cat = ToolCat::AXE; tier = 1; speed = 4.0f; break;
        case 258: cat = ToolCat::AXE; tier = 2; speed = 6.0f; break;
        case 279: cat = ToolCat::AXE; tier = 3; speed = 8.0f; break;
        case 286: cat = ToolCat::AXE; tier = 0; speed = 12.0f; break;

        case 268: cat = ToolCat::SWORD; tier = 0; speed = 1.5f; break;
        case 272: cat = ToolCat::SWORD; tier = 1; speed = 1.5f; break;
        case 267: cat = ToolCat::SWORD; tier = 2; speed = 1.5f; break;
        case 276: cat = ToolCat::SWORD; tier = 3; speed = 1.5f; break;
        case 283: cat = ToolCat::SWORD; tier = 0; speed = 1.5f; break;

        case 359: cat = ToolCat::SHEARS; tier = 0; speed = 1.5f; break;
        default: break;
    }
}

BlockBreakSpec block_break_spec(uint16_t id) {
    switch (id) {
        case 0: case 7: case 8: case 9: case 10: case 11:
        case 119: case 120: case 137: case 166:
            return {-1.0f, ToolCat::NONE, 0, false};  // Unbreakable / fluid

        case 6: case 31: case 32: case 37: case 38: case 39: case 40:
        case 46: case 50: case 51: case 55: case 59: case 75: case 76:
        case 83: case 90: case 93: case 94: case 104: case 105: case 111:
        case 115: case 131: case 132: case 140: case 141: case 142:
        case 149: case 150: case 165: case 175: case 177:
            return {0.0f, ToolCat::NONE, 0, true};    // Instant break

        case 1: return {1.5f, ToolCat::PICK, 0, false};
        case 2: return {0.6f, ToolCat::SHOVEL, 0, true};
        case 3: return {0.5f, ToolCat::SHOVEL, 0, true};
        case 4: case 43: case 44: case 45: case 48: case 67: case 108:
        case 112: case 113: case 114: case 125: case 126: case 139:
            return {2.0f, ToolCat::PICK, 0, false};
        case 5: case 17: case 47: case 53: case 58: case 84: case 85:
        case 107: case 134: case 135: case 136: case 162: case 163: case 164:
        case 183: case 184: case 185: case 186: case 187:
        case 188: case 189: case 190: case 191: case 192:
            return {2.0f, ToolCat::AXE, 0, true};
        case 54: case 146: return {2.5f, ToolCat::AXE, 0, true};
        case 63: case 68: case 86: case 91: case 103: case 170:
            return {1.0f, ToolCat::AXE, 0, true};
        case 64: case 193: case 194: case 195: case 196: case 197:
            return {3.0f, ToolCat::AXE, 0, true};
        case 71: return {5.0f, ToolCat::PICK, 0, false};
        case 96: return {3.0f, ToolCat::AXE, 0, true};
        case 167: return {5.0f, ToolCat::PICK, 0, false};
        case 65: return {0.4f, ToolCat::AXE, 0, true};
        case 12: case 13: case 60: case 82: case 88: case 110:
            return {(id == 13 || id == 60 || id == 82 || id == 110) ? 0.6f : 0.5f, ToolCat::SHOVEL, 0, true};
        case 78: return {0.1f, ToolCat::SHOVEL, 0, false};
        case 80: return {0.2f, ToolCat::SHOVEL, 0, false};
        case 14: case 56: case 73: case 74: case 129:
            return {3.0f, ToolCat::PICK, 2, false};
        case 15: case 21:
            return {3.0f, ToolCat::PICK, 1, false};
        case 16:
            return {3.0f, ToolCat::PICK, 0, false};
        case 18: case 161: return {0.2f, ToolCat::SHEARS, 0, true};
        case 19: return {0.6f, ToolCat::NONE, 0, true};
        case 20: case 95: case 102: case 160:
            return {0.3f, ToolCat::NONE, 0, true};
        case 22: case 121: case 138:
            return {3.0f, ToolCat::PICK, 0, id == 138};
        case 23: case 61: case 62: case 158:
            return {3.5f, ToolCat::PICK, 0, false};
        case 24: case 128: case 155: case 156: case 179: case 180: case 181: case 182:
            return {0.8f, ToolCat::PICK, 0, false};
        case 25: case 151: case 178:
            return {0.8f, ToolCat::AXE, 0, true};
        case 26: return {0.2f, ToolCat::NONE, 0, true};
        case 27: case 28: case 66: case 157:
            return {0.7f, ToolCat::PICK, 0, true};
        case 29: case 33: case 69: case 70: case 72: case 77: case 143: case 147: case 148:
            return {0.5f, ToolCat::NONE, 0, true};
        case 30: return {4.0f, ToolCat::SHEARS, 0, false};
        case 35: return {0.8f, ToolCat::SHEARS, 0, true};
        case 41: return {3.0f, ToolCat::PICK, 2, false};
        case 42: return {5.0f, ToolCat::PICK, 1, false};
        case 49: return {50.0f, ToolCat::PICK, 3, false};
        case 52: case 116: case 145:
            return {5.0f, ToolCat::PICK, 0, false};
        case 57: case 133:
            return {5.0f, ToolCat::PICK, 2, false};
        case 79: case 174:
            return {0.5f, ToolCat::PICK, 0, true};
        case 81: return {0.4f, ToolCat::NONE, 0, true};
        case 87: return {0.4f, ToolCat::PICK, 0, false};
        case 89: case 169:
            return {0.3f, ToolCat::NONE, 0, true};
        case 98: case 109:
            return {1.5f, ToolCat::PICK, 0, false};
        case 101: return {5.0f, ToolCat::PICK, 0, false};
        case 106: return {0.2f, ToolCat::AXE, 0, true};
        case 130: return {22.5f, ToolCat::PICK, 0, false};
        case 152: case 173:
            return {5.0f, ToolCat::PICK, 0, false};
        case 154: return {3.0f, ToolCat::PICK, 0, false};
        case 159: case 172:
            return {1.25f, ToolCat::PICK, 0, false};
        case 168: return {1.5f, ToolCat::PICK, 0, false};
        case 171: return {0.1f, ToolCat::NONE, 0, true};
        default: return {1.5f, ToolCat::PICK, 0, true};
    }
}

}  // namespace

float block_break_damage_per_tick(
    uint16_t block_id, const ItemStack& held,
    bool on_ground, bool in_water,
    int haste_amp, int mining_fatigue_amp) {
    const BlockBreakSpec spec = block_break_spec(block_id);
    if (spec.hardness < 0.0f) return 0.0f;
    if (spec.hardness == 0.0f) return 1.0f;

    ToolCat held_cat = ToolCat::NONE;
    uint8_t held_tier = 0;
    float held_speed = 1.0f;
    if (!held.empty()) {
        classify_held_tool(held.id, held_cat, held_tier, held_speed);
    }

    bool effective = false;
    float tool_speed = 1.0f;
    if (held_cat != ToolCat::NONE) {
        if (held_cat == ToolCat::SWORD) {
            if (block_id == 30) {
                effective = true;
                tool_speed = 15.0f;
            } else if (spec.hand_harvestable && block_id != 35) {
                tool_speed = 1.5f;
            }
        } else if (held_cat == ToolCat::SHEARS) {
            if (block_id == 35) {
                effective = true;
                tool_speed = 5.0f;
            } else if (block_id == 18 || block_id == 161 || block_id == 30) {
                effective = true;
                tool_speed = 15.0f;
            } else if (block_id == 106) {
                effective = true;
                tool_speed = 2.0f;
            }
        } else if (held_cat == spec.req_tool) {
            effective = true;
            tool_speed = held_speed;
        }
    }

    // Apply Efficiency when the tool has a speed bonus (> 1.0f) or matches the block
    float speed = tool_speed;
    if (speed > 1.0f && held.efficiency_level > 0) {
        speed += static_cast<float>(held.efficiency_level * held.efficiency_level + 1);
    }

    if (haste_amp >= 0) {
        speed *= 1.0f + static_cast<float>(haste_amp + 1) * 0.2f;
    }
    if (mining_fatigue_amp >= 0) {
        static constexpr float kFatigueMul[4] = {0.3f, 0.09f, 0.0027f, 0.00081f};
        speed *= kFatigueMul[std::min(mining_fatigue_amp, 3)];
    }
    if (in_water) speed *= 0.2f;
    if (!on_ground) speed *= 0.2f;

    const bool can_harvest = spec.hand_harvestable || (effective && held_tier >= spec.min_tier);
    const float divisor = can_harvest ? 30.0f : 100.0f;
    return speed / spec.hardness / divisor;
}

uint8_t select_best_hotbar_tool(
    uint16_t block_id, const InventoryState& inv, uint8_t current_slot,
    bool on_ground, bool in_water,
    int haste_amp, int mining_fatigue_amp) {
    current_slot = (current_slot < 9u) ? current_slot : 0u;
    const float cur_dmg = block_break_damage_per_tick(
        block_id, inv.player_slots[36u + current_slot],
        on_ground, in_water, haste_amp, mining_fatigue_amp);
    if (cur_dmg >= 1.0f) return current_slot;

    uint8_t best_slot = current_slot;
    float best_eff = -1.0f;
    bool best_is_sword = true;
    uint8_t best_tier = 255u;

    for (uint8_t s = 0; s < 9u; ++s) {
        const ItemStack& st = inv.player_slots[36u + s];
        const float dmg = block_break_damage_per_tick(
            block_id, st, on_ground, in_water, haste_amp, mining_fatigue_amp);
        const float eff = std::min(dmg, 1.0f);
        ToolCat cat = ToolCat::NONE;
        uint8_t tier = 0u;
        float sp = 1.0f;
        if (!st.empty()) {
            classify_held_tool(st.id, cat, tier, sp);
        }
        const bool is_sword = (cat == ToolCat::SWORD);

        bool take = false;
        if (eff > best_eff + 1e-5f) {
            take = true;
        } else if (std::fabs(eff - best_eff) <= 1e-5f) {
            if (!is_sword && best_is_sword) {
                take = true;
            } else if (is_sword == best_is_sword && eff >= 1.0f && tier < best_tier) {
                take = true;
            }
        }
        if (take) {
            best_slot = s;
            best_eff = eff;
            best_is_sword = is_sword;
            best_tier = tier;
        }
    }

    if (best_eff <= 0.0f) return current_slot;
    if (std::min(cur_dmg, 1.0f) + 1e-5f >= best_eff) return current_slot;
    return best_slot;
}

bool ray_unoccluded_voxel_dda(
    double ox, double oy, double oz,
    double tx, double ty, double tz,
    const ChunkWorld& world, const BlockPalette& pal) {
    int32_t bx = static_cast<int32_t>(std::floor(ox));
    int32_t by = static_cast<int32_t>(std::floor(oy));
    int32_t bz = static_cast<int32_t>(std::floor(oz));
    const int32_t ex = static_cast<int32_t>(std::floor(tx));
    const int32_t ey = static_cast<int32_t>(std::floor(ty));
    const int32_t ez = static_cast<int32_t>(std::floor(tz));
    if (bx == ex && by == ey && bz == ez) return true;

    const double dx = tx - ox;
    const double dy = ty - oy;
    const double dz = tz - oz;

    const int32_t step_x = (dx >= 0.0) ? 1 : -1;
    const int32_t step_y = (dy >= 0.0) ? 1 : -1;
    const int32_t step_z = (dz >= 0.0) ? 1 : -1;

    auto init_tmax = [](double o, double d, int32_t b, int32_t step) -> double {
        if (std::abs(d) < 1e-9) return 1e30;
        const double next_b = static_cast<double>(b + (step > 0 ? 1 : 0));
        return (next_b - o) / d;
    };
    double tmax_x = init_tmax(ox, dx, bx, step_x);
    double tmax_y = init_tmax(oy, dy, by, step_y);
    double tmax_z = init_tmax(oz, dz, bz, step_z);

    const double tdelta_x = (std::abs(dx) < 1e-9) ? 1e30 : std::abs(1.0 / dx);
    const double tdelta_y = (std::abs(dy) < 1e-9) ? 1e30 : std::abs(1.0 / dy);
    const double tdelta_z = (std::abs(dz) < 1e-9) ? 1e30 : std::abs(1.0 / dz);

    for (int iter = 0; iter < 128; ++iter) {
        double cur_t = 0.0;
        if (tmax_x < tmax_y && tmax_x < tmax_z) {
            cur_t = tmax_x;
            bx += step_x;
            tmax_x += tdelta_x;
        } else if (tmax_y < tmax_z) {
            cur_t = tmax_y;
            by += step_y;
            tmax_y += tdelta_y;
        } else {
            cur_t = tmax_z;
            bz += step_z;
            tmax_z += tdelta_z;
        }
        if (cur_t >= 1.0) return true;
        if (bx == ex && by == ey && bz == ez) return true;
        if (pal.occludes_for_state(world.get_block_state(bx, by, bz))) {
            return false;
        }
    }
    return true;
}

bool is_aabb_visible_from_eye(
    const Vec3& eye, const AABB& box,
    const ChunkWorld& world, const BlockPalette& pal,
    float force_visible_radius) {
    const double ex = static_cast<double>(eye.x);
    const double ey = static_cast<double>(eye.y);
    const double ez = static_cast<double>(eye.z);

    const double cx = (box.min_x + box.max_x) * 0.5;
    const double cy = (box.min_y + box.max_y) * 0.5;
    const double cz = (box.min_z + box.max_z) * 0.5;
    const double dx = cx - ex, dy = cy - ey, dz = cz - ez;
    const double r = static_cast<double>(force_visible_radius);
    if (dx * dx + dy * dy + dz * dz <= r * r) return true;

    if (ex >= box.min_x - 0.5 && ex <= box.max_x + 0.5 &&
        ey >= box.min_y - 0.5 && ey <= box.max_y + 0.5 &&
        ez >= box.min_z - 0.5 && ez <= box.max_z + 0.5) {
        return true;
    }

    const double upper_y = box.min_y + (box.max_y - box.min_y) * 0.75;
    const double pts[6][3] = {
        {cx, box.max_y + 0.15, cz},
        {cx, cy, cz},
        {box.min_x - 0.25, upper_y, box.min_z - 0.25},
        {box.max_x + 0.25, upper_y, box.min_z - 0.25},
        {box.min_x - 0.25, upper_y, box.max_z + 0.25},
        {box.max_x + 0.25, upper_y, box.max_z + 0.25},
    };
    for (int i = 0; i < 6; ++i) {
        if (ray_unoccluded_voxel_dda(ex, ey, ez, pts[i][0], pts[i][1], pts[i][2], world, pal)) {
            return true;
        }
    }
    return false;
}

bool check_entity_occluded_cached(
    Entity& ent, const Vec3& eye, double alpha,
    const ChunkWorld& world, const BlockPalette& pal) {
    const Vec3 ep = ent.interpolated_pos(alpha);
    const int32_t eye_bx = static_cast<int32_t>(std::floor(eye.x));
    const int32_t eye_by = static_cast<int32_t>(std::floor(eye.y));
    const int32_t eye_bz = static_cast<int32_t>(std::floor(eye.z));
    const int32_t ent_bx = static_cast<int32_t>(std::floor(ep.x));
    const int32_t ent_by = static_cast<int32_t>(std::floor(ep.y));
    const int32_t ent_bz = static_cast<int32_t>(std::floor(ep.z));
    const uint32_t wver = world.edit_version();

    if (ent.occ_world_ver == wver &&
        ent.occ_eye_bx == eye_bx && ent.occ_eye_by == eye_by && ent.occ_eye_bz == eye_bz &&
        ent.occ_ent_bx == ent_bx && ent.occ_ent_by == ent_by && ent.occ_ent_bz == ent_bz) {
        return ent.occ_visible;
    }

    AABB box{};
    if (ent.kind == Entity::Kind::ARMOR_STAND && ent.armor_stand_marker) {
        box = {
            static_cast<double>(ep.x) - 0.15, static_cast<double>(ep.y) + 0.10, static_cast<double>(ep.z) - 0.15,
            static_cast<double>(ep.x) + 0.15, static_cast<double>(ep.y) + 0.40, static_cast<double>(ep.z) + 0.15
        };
    } else {
        box = ent.bounding_box_at(alpha);
    }

    const bool vis = is_aabb_visible_from_eye(eye, box, world, pal, 6.0f);
    ent.occ_eye_bx = eye_bx;
    ent.occ_eye_by = eye_by;
    ent.occ_eye_bz = eye_bz;
    ent.occ_ent_bx = ent_bx;
    ent.occ_ent_by = ent_by;
    ent.occ_ent_bz = ent_bz;
    ent.occ_world_ver = wver;
    ent.occ_visible = vis;
    return vis;
}

bool is_replaceable_block(uint16_t state) {
    const uint16_t id = state >> 4;
    const uint16_t meta = state & 0xFu;
    return id == 0u || (id >= 8u && id <= 11u) ||
           id == 31u || id == 32u || id == 51u ||
           (id == 78u && (meta & 7u) == 0u) ||
           id == 106u || id == 175u;
}

void compute_placement_target(
    const RaycastResult& hit, const ChunkWorld& world,
    int& tx, int& ty, int& tz) {
    tx = hit.bx;
    ty = hit.by;
    tz = hit.bz;
    const uint16_t cur = world.get_block_state(hit.bx, hit.by, hit.bz);
    if (is_replaceable_block(cur)) return;
    switch (hit.face) {
        case 0: --ty; break;
        case 1: ++ty; break;
        case 2: --tz; break;
        case 3: ++tz; break;
        case 4: --tx; break;
        case 5: ++tx; break;
        default: break;
    }
}

uint16_t predicted_placed_state(
    int16_t item_id, int16_t item_damage, int8_t face, float hit_cy,
    float player_yaw_deg) {
    uint16_t meta = static_cast<uint16_t>(item_damage & 0xF);
    if (item_id == 44 || item_id == 126 || item_id == 182) {
        if (face == 0 || (face != 1 && hit_cy > 0.5f)) {
            meta |= 8u;
        }
    } else if (item_id == 53 || item_id == 67 || item_id == 108 || item_id == 109 ||
               item_id == 114 || item_id == 128 || item_id == 134 || item_id == 135 ||
               item_id == 136 || item_id == 156 || item_id == 163 || item_id == 164 ||
               item_id == 180) {
        // Vanilla BlockStairs.onBlockPlaced: MathHelper.floor_double(yaw * 4 / 360 + 0.5) & 3
        const int dir = mc_floor_double(static_cast<double>(player_yaw_deg) * 4.0 / 360.0 + 0.5) & 3;
        static constexpr uint16_t kStairMeta[4] = {2u, 1u, 3u, 0u};
        meta = kStairMeta[dir];
        if (face == 0 || (face != 1 && hit_cy > 0.5f)) {
            meta |= 4u;
        }
    } else if (item_id == 17 || item_id == 162) {
        meta &= 3u;
        if (face == 4 || face == 5) meta |= 4u;
        else if (face == 2 || face == 3) meta |= 8u;
    }
    return static_cast<uint16_t>(((item_id & 0xFF) << 4) | (meta & 0xFu));
}

bool can_place_solid_block_at(
    int tx, int ty, int tz,
    uint16_t placed_state,
    const ChunkWorld& world,
    const AABB& player_bb,
    const EntityManager& entities) {
    if (ty < 0 || ty >= 256) return false;
    const uint16_t existing = world.get_block_state(tx, ty, tz);
    if (!is_replaceable_block(existing)) return false;

    SmallBoxList boxes;
    get_block_collision_boxes_fast(tx, ty, tz, placed_state, &world, boxes);
    for (const AABB& b : boxes) {
        if (b.intersects(player_bb)) return false;
        for (const auto& [eid, ent] : entities.entities) {
            (void)eid;
            if (ent.kind != Entity::Kind::PLAYER && ent.kind != Entity::Kind::MOB) continue;
            if (b.intersects(ent.bounding_box())) return false;
        }
    }
    return true;
}

void CombatTracker::clear() {
    left_click_counter = 0;
    lmb_times_ns.clear();
    rmb_times_ns.clear();
}

void CombatTracker::tick() {
    if (left_click_counter > 0) --left_click_counter;
}

void CombatTracker::record_lmb(uint64_t now_ns) {
    push_click_time(lmb_times_ns, now_ns);
}

void CombatTracker::record_rmb(uint64_t now_ns) {
    push_click_time(rmb_times_ns, now_ns);
}

int CombatTracker::lmb_cps(uint64_t now_ns) const {
    return count_recent_clicks(lmb_times_ns, now_ns);
}

int CombatTracker::rmb_cps(uint64_t now_ns) const {
    return count_recent_clicks(rmb_times_ns, now_ns);
}

}  // namespace ss
