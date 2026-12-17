#pragma once

#include "core/types.hpp"
#include "game/entities.hpp"
#include "game/inventory.hpp"
#include "world/chunk_world.hpp"

#include <cstdint>
#include <deque>

namespace ss {

struct RaycastResult {
    enum class Kind : uint8_t {
        MISS = 0,
        BLOCK = 1,
        ENTITY = 2,
    };
    Kind kind = Kind::MISS;
    int32_t entity_id = 0;
    int32_t bx = 0;
    int32_t by = 0;
    int32_t bz = 0;
    int8_t face = 1;
    float hit_cx = 0.5f;
    float hit_cy = 0.5f;
    float hit_cz = 0.5f;
    double dist = 0.0;
};

/// 3D voxel DDA + block collision AABB raycast matching 1.8.9 block reach.
bool raycast_world_block(
    const Vec3& eye, const Vec3& dir, double max_dist,
    const ChunkWorld& world, RaycastResult& out);

/// Vanilla 1.8.9 combat raycast: block occlusion + 0.1-expanded interpolated entity AABB reach test.
RaycastResult raycast_combat(
    const Vec3& eye, float yaw_deg, float pitch_deg,
    double block_reach, double entity_reach, int32_t self_eid,
    const ChunkWorld& world, const EntityManager& entities,
    double alpha = 1.0);

/// Vanilla 1.8.9 per-tick block breaking progress (returns >=1.0 for instant break, 0.0 for unbreakable).
float block_break_damage_per_tick(
    uint16_t block_id, const ItemStack& held,
    bool on_ground, bool in_water,
    int haste_amp, int mining_fatigue_amp);

/// Tracks vanilla 1.8.9 leftClickCounter (miss penalty) and sliding-window CPS counters.
struct CombatTracker {
    int left_click_counter = 0;
    std::deque<uint64_t> lmb_times_ns;
    std::deque<uint64_t> rmb_times_ns;

    void clear();
    void tick();
    void record_lmb(uint64_t now_ns);
    void record_rmb(uint64_t now_ns);
    int lmb_cps(uint64_t now_ns) const;
    int rmb_cps(uint64_t now_ns) const;

    bool can_left_click(bool hit_delay_fix) const {
        return hit_delay_fix || left_click_counter <= 0;
    }

    void on_miss(bool hit_delay_fix) {
        if (!hit_delay_fix) left_click_counter = 10;
    }
};

}  // namespace ss
