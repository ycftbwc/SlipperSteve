#pragma once

#include "core/types.hpp"
#include "game/entities.hpp"
#include "game/inventory.hpp"
#include "world/block_palette.hpp"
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
    float hit_wx = 0.0f;
    float hit_wy = 0.0f;
    float hit_wz = 0.0f;
    double dist = 0.0;
};

/// 3D voxel DDA + block collision AABB raycast matching 1.8.9 block reach (double precision).
bool raycast_world_block_d(
    double ox, double oy, double oz,
    double dx, double dy, double dz,
    double max_dist, const ChunkWorld& world, RaycastResult& out,
    bool stop_on_liquid_source = false);

bool raycast_world_block(
    const Vec3& eye, const Vec3& dir, double max_dist,
    const ChunkWorld& world, RaycastResult& out,
    bool stop_on_liquid_source = false);

/// Vanilla 1.8.9 EntityRenderer.getMouseOver raycast in full double precision.
RaycastResult raycast_combat_d(
    double ex, double ey, double ez, float yaw_deg, float pitch_deg,
    double block_reach, double entity_reach, int32_t self_eid,
    const ChunkWorld& world, const EntityManager& entities,
    double alpha = 1.0);

/// Wrapper around raycast_combat_d taking Vec3 eye.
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

/// Selects the fastest hotbar slot (0..8) for breaking `block_id`, preserving `current_slot` on ties/instant/unbreakable.
uint8_t select_best_hotbar_tool(
    uint16_t block_id, const InventoryState& inv, uint8_t current_slot,
    bool on_ground, bool in_water,
    int haste_amp, int mining_fatigue_amp);

/// Tracks the original hotbar slot saved by AutoTool so it switches back when digging ends.
struct AutoToolState {
    int8_t prev_slot = -1;

    bool active() const { return prev_slot >= 0 && prev_slot < 9; }
    void reset() { prev_slot = -1; }

    uint8_t on_dig_block(
        uint16_t block_id, const InventoryState& inv,
        bool on_ground, bool in_water,
        int haste_amp, int mining_fatigue_amp) {
        const uint8_t cur = (inv.selected_hotbar < 9u) ? inv.selected_hotbar : 0u;
        const uint8_t pref = active() ? static_cast<uint8_t>(prev_slot) : cur;
        const uint8_t best = select_best_hotbar_tool(
            block_id, inv, pref, on_ground, in_water, haste_amp, mining_fatigue_amp);
        if (best == pref) {
            prev_slot = -1;
            return pref;
        }
        if (!active()) {
            prev_slot = static_cast<int8_t>(cur);
        }
        return best;
    }

    int8_t take_restore_slot() {
        if (!active()) {
            prev_slot = -1;
            return -1;
        }
        const int8_t slot = prev_slot;
        prev_slot = -1;
        return slot;
    }
};

/// 3D Amanatides-Woo integer voxel DDA line-of-sight check (skips start and target voxels; unloaded = transparent).
bool ray_unoccluded_voxel_dda(
    double ox, double oy, double oz,
    double tx, double ty, double tz,
    const ChunkWorld& world, const BlockPalette& pal);

/// Conservative 6-ray silhouette visibility test with close-range combat safety radius.
bool is_aabb_visible_from_eye(
    const Vec3& eye, const AABB& box,
    const ChunkWorld& world, const BlockPalette& pal,
    float force_visible_radius = 6.0f);

/// Cached per-entity voxel DDA occlusion query keyed on eye voxel, entity voxel, and world edit_version.
bool check_entity_occluded_cached(
    Entity& ent, const Vec3& eye, double alpha,
    const ChunkWorld& world, const BlockPalette& pal);

/// True for air, fluids, tallgrass, deadbush, fire, 0-layer snow, vines, double_plant.
bool is_replaceable_block(uint16_t state);

/// Computes the destination block coordinates (tx, ty, tz) for a right-click placement raycast.
void compute_placement_target(
    const RaycastResult& hit, const ChunkWorld& world,
    int& tx, int& ty, int& tz);

/// Computes the predicted local block state (id<<4 | meta) for client-side placement prediction.
uint16_t predicted_placed_state(
    int16_t item_id, int16_t item_damage, int8_t face, float hit_cy,
    float player_yaw_deg = 0.0f);

/// Vanilla 1.8.9 block placement validity check against world state, player AABB, and nearby entities.
bool can_place_solid_block_at(
    int tx, int ty, int tz,
    uint16_t placed_state,
    const ChunkWorld& world,
    const AABB& player_bb,
    const EntityManager& entities);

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

    /// Vanilla Minecraft.sendClickBlockToController: the miss penalty ends once the button is up at the end of a tick.
    void end_tick(bool attack_held) {
        if (!attack_held) left_click_counter = 0;
    }

    void on_miss(bool hit_delay_fix) {
        if (!hit_delay_fix) left_click_counter = 10;
    }
};

}  // namespace ss
