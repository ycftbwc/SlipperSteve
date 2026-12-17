#include "game/combat.hpp"

#include "physics/collision.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace ss {

namespace {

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

bool raycast_world_block(
    const Vec3& eye, const Vec3& dir, double max_dist,
    const ChunkWorld& world, RaycastResult& out) {
    out = RaycastResult{};
    const double ox = eye.x;
    const double oy = eye.y;
    const double oz = eye.z;
    const double dx = dir.x;
    const double dy = dir.y;
    const double dz = dir.z;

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

    std::vector<AABB> boxes;
    double cur_t = 0.0;
    for (int iter = 0; iter < 64 && cur_t <= max_dist; ++iter) {
        const uint16_t st = world.get_block_state(bx, by, bz);
        const uint16_t bid = st >> 4;
        if (bid != 0 && !(bid >= 8 && bid <= 11)) {
            boxes.clear();
            get_block_collision_boxes(bx, by, bz, st, &world, boxes);
            double best_t = max_dist + 1.0;
            int8_t best_face = 1;
            bool hit = false;
            for (const AABB& b : boxes) {
                double ht = 0.0;
                int8_t hf = 1;
                if (intersect_ray_aabb(ox, oy, oz, dx, dy, dz, b, max_dist, ht, hf) && ht < best_t) {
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

RaycastResult raycast_combat(
    const Vec3& eye, float yaw_deg, float pitch_deg,
    double block_reach, double entity_reach, int32_t self_eid,
    const ChunkWorld& world, const EntityManager& entities) {
    const Vec3 dir = normalize(mc_look_vector(yaw_deg, pitch_deg));

    RaycastResult block_hit{};
    const bool has_block = raycast_world_block(eye, dir, block_reach, world, block_hit);
    const double max_e_dist = has_block ? std::min(entity_reach, block_hit.dist) : entity_reach;

    RaycastResult best = has_block ? block_hit : RaycastResult{};
    double best_e_dist = max_e_dist;
    bool hit_entity = false;

    for (const auto& [eid, e] : entities.entities) {
        if (eid == self_eid || e.invisible) continue;
        if (e.kind != Entity::Kind::PLAYER && e.kind != Entity::Kind::MOB) continue;

        // Vanilla 1.8.9 getCollisionBorderSize() adds +0.1f expansion on every face
        const AABB box = e.bounding_box().expand(0.1, 0.1, 0.1);
        double ht = 0.0;
        int8_t hf = 1;
        if (intersect_ray_aabb(eye.x, eye.y, eye.z, dir.x, dir.y, dir.z, box, best_e_dist, ht, hf)) {
            if (ht <= best_e_dist) {
                best_e_dist = ht;
                best.kind = RaycastResult::Kind::ENTITY;
                best.entity_id = eid;
                best.dist = ht;
                hit_entity = true;
            }
        }
    }

    (void)hit_entity;
    return best;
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
