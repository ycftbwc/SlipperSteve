#pragma once

#include "core/types.hpp"
#include "physics/collision.hpp"

#include <climits>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace ss {

/// Tracked remote entity in Protocol 47 world coordinates with exact 1/32 fixed-point positions.
struct Entity {
    enum class Kind : uint8_t {
        PLAYER = 0,
        MOB = 1,
        ITEM = 2,
        PROJECTILE = 3,
        OTHER = 4,
        ARMOR_STAND = 5,
    };

    int32_t id = 0;
    Kind kind = Kind::OTHER;
    uint8_t mob_type = 0;
    uint8_t uuid[16]{};
    std::string name;

    // Fixed-point server coordinates (1/32 block units) preventing S15/S17 delta drift
    int32_t srv_x = 0;
    int32_t srv_y = 0;
    int32_t srv_z = 0;

    // 20 TPS interpolation state (vanilla 3-step lerp)
    double prev_x = 0.0;
    double prev_y = 0.0;
    double prev_z = 0.0;
    double pos_x = 0.0;
    double pos_y = 0.0;
    double pos_z = 0.0;
    double target_x = 0.0;
    double target_y = 0.0;
    double target_z = 0.0;
    int lerp_steps = 0;

    float prev_yaw = 0.0f;
    float yaw = 0.0f;
    float pitch = 0.0f;
    float prev_head_yaw = 0.0f;
    float head_yaw = 0.0f;
    bool on_ground = false;

    float half_width = 0.3f;
    float height = 1.8f;
    float half_depth = 0.0f;  // half extent on Z when it differs from half_width (item frames)
    bool pickable = false;    // OTHER kinds the crosshair can target

    int hurt_ticks = 0;
    int swing_ticks = 0;
    bool sneaking = false;
    bool invisible = false;
    bool on_fire = false;
    bool dead = false;
    bool spectator = false;
    bool armor_stand_small = false;
    bool armor_stand_marker = false;
    bool custom_name_visible = false;

    int16_t equipment_id[5]{-1, -1, -1, -1, -1};  // 0=held, 1=boots..4=helmet
    int16_t equipment_damage[5]{0, 0, 0, 0, 0};
    uint32_t equipment_rgba[5]{0, 0, 0, 0, 0};  // 0xAARRGGBB dyed leather color if non-zero
    uint8_t equipment_enchant_mask = 0;          // bit `slot` set if item in slot 0..4 is enchanted
    uint32_t team_rgba = 0;

    // Cached formatted nametag & voxel-DDA entity occlusion result
    std::string cached_nametag;
    int32_t occ_eye_bx = INT32_MIN;
    int32_t occ_eye_by = INT32_MIN;
    int32_t occ_eye_bz = INT32_MIN;
    int32_t occ_ent_bx = INT32_MIN;
    int32_t occ_ent_by = INT32_MIN;
    int32_t occ_ent_bz = INT32_MIN;
    uint32_t occ_world_ver = 0;
    bool occ_visible = true;

    bool is_item_frame() const { return kind == Kind::OTHER && mob_type == 71; }

    /// Entity.canBeCollidedWith: what the crosshair can target. Dragons only through parts, never items or arrows.
    bool can_be_targeted() const {
        switch (kind) {
            case Kind::PLAYER: return true;
            case Kind::MOB: return mob_type != 63;
            case Kind::ARMOR_STAND: return !armor_stand_marker;
            case Kind::PROJECTILE: return mob_type == 63;
            case Kind::OTHER: return pickable;
            default: return false;
        }
    }

    double half_z() const { return static_cast<double>(half_depth > 0.0f ? half_depth : half_width); }

    Vec3 interpolated_pos(double alpha) const {
        return {
            static_cast<float>(prev_x + (pos_x - prev_x) * alpha),
            static_cast<float>(prev_y + (pos_y - prev_y) * alpha),
            static_cast<float>(prev_z + (pos_z - prev_z) * alpha),
        };
    }

    static float lerp_angle_deg(float prev_deg, float cur_deg, double alpha) {
        float diff = cur_deg - prev_deg;
        while (diff < -180.0f) diff += 360.0f;
        while (diff >= 180.0f) diff -= 360.0f;
        return prev_deg + diff * static_cast<float>(alpha);
    }

    float interpolated_yaw(double alpha) const {
        const double t = (alpha < 0.0) ? 0.0 : (alpha > 1.0 ? 1.0 : alpha);
        return lerp_angle_deg(prev_yaw, yaw, t);
    }

    float interpolated_head_yaw(double alpha) const {
        const double t = (alpha < 0.0) ? 0.0 : (alpha > 1.0 ? 1.0 : alpha);
        return lerp_angle_deg(prev_head_yaw, head_yaw, t);
    }

    AABB bounding_box() const {
        return {
            pos_x - static_cast<double>(half_width),
            pos_y,
            pos_z - half_z(),
            pos_x + static_cast<double>(half_width),
            pos_y + static_cast<double>(height),
            pos_z + half_z(),
        };
    }

    AABB bounding_box_at(double alpha) const {
        const double t = (alpha < 0.0) ? 0.0 : (alpha > 1.0 ? 1.0 : alpha);
        const double ix = prev_x + (pos_x - prev_x) * t;
        const double iy = prev_y + (pos_y - prev_y) * t;
        const double iz = prev_z + (pos_z - prev_z) * t;
        return {
            ix - static_cast<double>(half_width),
            iy,
            iz - half_z(),
            ix + static_cast<double>(half_width),
            iy + static_cast<double>(height),
            iz + half_z(),
        };
    }
};

/// Decodes Protocol 47 entity packets and advances 20 TPS interpolation/animation state.
class EntityManager {
public:
    std::unordered_map<int32_t, Entity> entities;

    void clear();
    void tick();
    bool handle_packet(int32_t id, const uint8_t* data, size_t size);
    const Entity* find(int32_t id) const;
    Entity* find_mut(int32_t id) {
        auto it = entities.find(id);
        return (it == entities.end()) ? nullptr : &it->second;
    }
};

}  // namespace ss
