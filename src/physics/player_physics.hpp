#pragma once

#include "physics/collision.hpp"
#include "world/chunk_world.hpp"

#include <cstdint>
#include <vector>

namespace ss {

struct PlayerInput {
    bool forward = false;
    bool back = false;
    bool left = false;
    bool right = false;
    bool jump = false;
    bool sneak = false;
    bool sprint_hold = false;
    bool toggle_sprint = false;
    bool using_item = false;
    bool lmb_held = false;
    bool rmb_held = false;
};

struct MotionPacketOut {
    enum Type {
        NONE,
        FLYING,
        POSITION,
        LOOK,
        POS_LOOK,
    };
    bool send_sprint_change = false;
    bool sprint_state = false;
    bool send_sneak_change = false;
    bool sneak_state = false;
    Type motion_type = NONE;
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    float yaw = 0.0f;
    float pitch = 0.0f;
    bool on_ground = false;
};

class PlayerPhysics {
public:
    static constexpr double kHalfWidth = 0.3;
    static constexpr double kHeight = 1.8;
    static constexpr double kStepHeight = 0.6;

    double pos_x = 0.0;
    double pos_y = 64.0;
    double pos_z = 0.0;
    double prev_pos_x = 0.0;
    double prev_pos_y = 64.0;
    double prev_pos_z = 0.0;

    double motion_x = 0.0;
    double motion_y = 0.0;
    double motion_z = 0.0;

    float yaw = 0.0f;
    float pitch = 0.0f;

    bool on_ground = false;
    bool is_collided_horiz = false;
    bool is_collided_vert = false;
    bool is_sprinting = false;
    bool is_sneaking = false;
    bool in_water = false;
    bool in_lava = false;
    bool in_web = false;
    int jump_ticks = 0;

    double base_move_speed = 0.10000000149011612;
    float fly_speed = 0.05f;
    bool allow_flying = false;
    bool is_flying = false;
    int jump_boost_amp = -1;
    int speed_amp = -1;
    int slowness_amp = -1;
    bool has_blindness = false;
    int32_t food = 20;

    void reset_spawn(double x, double y, double z, float y_deg, float p_deg);
    void apply_pos_look(double x, double y, double z, float y_deg, float p_deg, uint8_t flags);
    void apply_velocity(int16_t vx, int16_t vy, int16_t vz);
    void apply_explosion_motion(float mx, float my, float mz);
    void apply_abilities(int8_t flags, float f_speed, float w_speed);
    void apply_attributes_packet(const uint8_t* data, size_t size, int32_t self_eid);

    void tick(const PlayerInput& in, const ChunkWorld& world);
    void on_attack_hit(bool has_knockback_enchant = false);
    MotionPacketOut build_walking_packet();
    void reset_packet_tracker();

    float eye_height() const { return is_sneaking ? 1.54f : 1.62f; }
    float last_reported_yaw() const { return last_reported_yaw_; }
    float last_reported_pitch() const { return last_reported_pitch_; }
    AABB bounding_box() const {
        return {pos_x - kHalfWidth, pos_y, pos_z - kHalfWidth,
                pos_x + kHalfWidth, pos_y + kHeight, pos_z + kHalfWidth};
    }

private:
    void move_flying(float strafe, float forward, float friction);
    void move_entity_with_heading(float strafe, float forward, const ChunkWorld& world);
    void move_entity(double dx, double dy, double dz, const ChunkWorld& world);
    bool is_on_ladder(const ChunkWorld& world) const;
    void update_fluid_flags(const ChunkWorld& world);
    bool is_offset_position_in_liquid(double ox, double oy, double oz, const ChunkWorld& world);

    std::vector<AABB> box_scratch_;

    double last_reported_x_ = 0.0;
    double last_reported_y_ = 0.0;
    double last_reported_z_ = 0.0;
    float last_reported_yaw_ = 0.0f;
    float last_reported_pitch_ = 0.0f;
    float jump_movement_factor_ = 0.02f;
    bool server_sprint_state_ = false;
    bool server_sneak_state_ = false;
    int pos_update_ticks_ = 0;
};

}  // namespace ss
