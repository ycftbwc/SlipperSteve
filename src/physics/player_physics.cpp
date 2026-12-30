#include "physics/player_physics.hpp"
#include "net/byte_buf.hpp"
#include "physics/math_helper.hpp"

#include <algorithm>
#include <cmath>

namespace ss {

void PlayerPhysics::reset_spawn(double x, double y, double z, float y_deg, float p_deg) {
    pos_x = prev_pos_x = x;
    pos_y = prev_pos_y = y;
    pos_z = prev_pos_z = z;
    yaw = y_deg;
    pitch = p_deg;
    motion_x = motion_y = motion_z = 0.0;
    on_ground = false;
    is_collided_horiz = false;
    is_collided_vert = false;
    is_sprinting = false;
    is_sneaking = false;
    in_water = in_lava = in_web = false;
    jump_ticks = 0;
    server_sprint_state_ = false;
    server_sneak_state_ = false;
    jump_movement_factor_ = 0.02f;
    base_move_speed = 0.10000000149011612;
    speed_amp = -1;
    slowness_amp = -1;
    jump_boost_amp = -1;
    has_blindness = false;
    reset_packet_tracker();
}

void PlayerPhysics::apply_pos_look(double x, double y, double z, float y_deg, float p_deg, uint8_t flags) {
    if (flags & 0x01u) pos_x += x; else { pos_x = x; motion_x = 0.0; }
    if (flags & 0x02u) pos_y += y; else { pos_y = y; motion_y = 0.0; }
    if (flags & 0x04u) pos_z += z; else { pos_z = z; motion_z = 0.0; }
    if (flags & 0x08u) yaw += y_deg; else yaw = y_deg;
    if (flags & 0x10u) pitch += p_deg; else pitch = p_deg;
    if (!std::isfinite(yaw)) yaw = 0.0f;
    if (!std::isfinite(pitch)) pitch = 0.0f;
    pitch = std::clamp(pitch, -90.0f, 90.0f);

    prev_pos_x = pos_x;
    prev_pos_y = pos_y;
    prev_pos_z = pos_z;
    on_ground = false;
    reset_packet_tracker();
}

void PlayerPhysics::apply_velocity(int16_t vx, int16_t vy, int16_t vz) {
    motion_x = static_cast<double>(vx) / 8000.0;
    motion_y = static_cast<double>(vy) / 8000.0;
    motion_z = static_cast<double>(vz) / 8000.0;
}

void PlayerPhysics::apply_explosion_motion(float mx, float my, float mz) {
    motion_x += static_cast<double>(mx);
    motion_y += static_cast<double>(my);
    motion_z += static_cast<double>(mz);
}

void PlayerPhysics::apply_abilities(int8_t flags, float f_speed, float w_speed) {
    (void)w_speed;  // 1.8.9 S39 walkSpeed is FOV-only and must not overwrite generic.movementSpeed
    is_flying = (flags & 0x02) != 0;
    allow_flying = (flags & 0x04) != 0;
    fly_speed = f_speed;
}

void PlayerPhysics::apply_attributes_packet(const uint8_t* data, size_t size, int32_t self_eid) {
    ByteReader r(data, size);
    int32_t eid = 0;
    int32_t prop_cnt = 0;
    if (!r.read_varint(eid) || eid != self_eid || !r.read_i32(prop_cnt) || prop_cnt < 0 || prop_cnt > 64) {
        return;
    }
    for (int32_t i = 0; i < prop_cnt; ++i) {
        std::string key;
        double base_val = 0.0;
        int32_t mod_cnt = 0;
        if (!r.read_string(key) || !r.read_f64(base_val) || !r.read_varint(mod_cnt) ||
            mod_cnt < 0 || mod_cnt > 128) {
            return;
        }
        double add = 0.0;
        double mul_base = 1.0;
        double mul_total = 1.0;
        for (int32_t m = 0; m < mod_cnt; ++m) {
            uint64_t uuid_hi = 0, uuid_lo = 0;
            double amount = 0.0;
            int8_t op = 0;
            if (!r.read_u64(uuid_hi) || !r.read_u64(uuid_lo) || !r.read_f64(amount) || !r.read_i8(op)) {
                return;
            }
            // Skip vanilla sprint & potion modifiers (Speed/Slowness already applied in move_entity_with_heading)
            const bool is_sprint_mod =
                (uuid_hi == 0x662a6b8dda3e4c1cULL && uuid_lo == 0x881396ea6097278dULL);
            const bool is_speed_mod =
                (uuid_hi == 0x91aeaa56376b4498ULL && uuid_lo == 0x935b2f7f68070635ULL);
            const bool is_slowness_mod =
                (uuid_hi == 0x7107de5e7ce84030ULL && uuid_lo == 0x940e514c1f160890ULL);
            if (is_sprint_mod || is_speed_mod || is_slowness_mod) continue;
            if (op == 0) add += amount;
            else if (op == 1) mul_base += amount;
            else if (op == 2) mul_total *= (1.0 + amount);
        }
        if (key == "generic.movementSpeed") {
            base_move_speed = (base_val + add) * mul_base * mul_total;
        }
    }
}

void PlayerPhysics::reset_packet_tracker() {
    last_reported_x_ = pos_x;
    last_reported_y_ = pos_y;
    last_reported_z_ = pos_z;
    last_reported_yaw_ = yaw;
    last_reported_pitch_ = pitch;
    pos_update_ticks_ = 0;
}

void PlayerPhysics::move_flying(float strafe, float forward, float friction) {
    float f = strafe * strafe + forward * forward;
    if (f >= 1.0E-4f) {
        f = std::sqrt(f);
        if (f < 1.0f) f = 1.0f;
        f = friction / f;
        strafe *= f;
        forward *= f;
        const float sin_y = mc_sin(yaw * 3.1415927f / 180.0f);
        const float cos_y = mc_cos(yaw * 3.1415927f / 180.0f);
        motion_x += static_cast<double>(strafe * cos_y - forward * sin_y);
        motion_z += static_cast<double>(forward * cos_y + strafe * sin_y);
    }
}

bool PlayerPhysics::is_on_ladder(const ChunkWorld& world) const {
    // Vanilla checks only the block at the feet
    return is_block_ladder(world.get_block_state(
        mc_floor_double(pos_x), mc_floor_double(pos_y), mc_floor_double(pos_z)));
}

void PlayerPhysics::update_fluid_flags(const ChunkWorld& world) {
    in_water = false;
    in_lava = false;
    in_web = false;
    const AABB cur_bb = bounding_box();

    // Vanilla Entity.handleWaterMovement(): expand(0, -0.4000000059604645, 0).contract(0.001, 0.001, 0.001)
    const AABB wbb = cur_bb.expand(0.0, -0.4000000059604645, 0.0).contract(0.001, 0.001, 0.001);
    const int wx0 = mc_floor_double(wbb.min_x);
    const int wx1 = mc_floor_double(wbb.max_x + 1.0);
    const int wy0 = mc_floor_double(wbb.min_y);
    const int wy1 = mc_floor_double(wbb.max_y + 1.0);
    const int wz0 = mc_floor_double(wbb.min_z);
    const int wz1 = mc_floor_double(wbb.max_z + 1.0);
    for (int wx = wx0; wx < wx1 && !in_water; ++wx) {
        for (int wy = wy0; wy < wy1 && !in_water; ++wy) {
            for (int wz = wz0; wz < wz1; ++wz) {
                const uint16_t st = world.get_block_state(wx, wy, wz);
                const uint16_t id = st >> 4;
                if (id == 8 || id == 9) {
                    int meta = static_cast<int>(st & 0xFu);
                    if (meta >= 8) meta = 0;
                    const double surf_y = static_cast<double>(wy + 1) - static_cast<double>(static_cast<float>(meta + 1) / 9.0f);
                    if (static_cast<double>(wy1) >= surf_y) {
                        in_water = true;
                        break;
                    }
                }
            }
        }
    }

    // Vanilla Entity.isInLava(): expand(-0.10000000149011612, -0.4000000059604645, -0.10000000149011612)
    const AABB lbb = cur_bb.expand(-0.10000000149011612, -0.4000000059604645, -0.10000000149011612);
    const int lx0 = mc_floor_double(lbb.min_x);
    const int lx1 = mc_floor_double(lbb.max_x + 1.0);
    const int ly0 = mc_floor_double(lbb.min_y);
    const int ly1 = mc_floor_double(lbb.max_y + 1.0);
    const int lz0 = mc_floor_double(lbb.min_z);
    const int lz1 = mc_floor_double(lbb.max_z + 1.0);
    for (int wx = lx0; wx < lx1 && !in_lava; ++wx) {
        for (int wy = ly0; wy < ly1 && !in_lava; ++wy) {
            for (int wz = lz0; wz < lz1; ++wz) {
                const uint16_t id = world.get_block_state(wx, wy, wz) >> 4;
                if (id == 10 || id == 11) {
                    in_lava = true;
                    break;
                }
            }
        }
    }

    // Vanilla Entity.doBlockCollisions(): contract(0.001, 0.001, 0.001)
    const AABB cbb = cur_bb.contract(0.001, 0.001, 0.001);
    const int cx0 = mc_floor_double(cbb.min_x);
    const int cx1 = mc_floor_double(cbb.max_x);
    const int cy0 = mc_floor_double(cbb.min_y);
    const int cy1 = mc_floor_double(cbb.max_y);
    const int cz0 = mc_floor_double(cbb.min_z);
    const int cz1 = mc_floor_double(cbb.max_z);
    for (int wx = cx0; wx <= cx1 && !in_web; ++wx) {
        for (int wy = cy0; wy <= cy1 && !in_web; ++wy) {
            for (int wz = cz0; wz <= cz1; ++wz) {
                if ((world.get_block_state(wx, wy, wz) >> 4) == 30u) {
                    in_web = true;
                    break;
                }
            }
        }
    }
}

bool PlayerPhysics::is_offset_position_in_liquid(double ox, double oy, double oz, const ChunkWorld& world) {
    const AABB test = bounding_box().offset(ox, oy, oz);
    collect_colliding_boxes(world, test, box_scratch_);
    if (!box_scratch_.empty()) return false;
    const int x0 = mc_floor_double(test.min_x);
    const int x1 = mc_floor_double(test.max_x);
    const int y0 = mc_floor_double(test.min_y);
    const int y1 = mc_floor_double(test.max_y);
    const int z0 = mc_floor_double(test.min_z);
    const int z1 = mc_floor_double(test.max_z);
    for (int wx = x0; wx <= x1; ++wx) {
        for (int wy = y0; wy <= y1; ++wy) {
            for (int wz = z0; wz <= z1; ++wz) {
                if (is_block_liquid(world.get_block_state(wx, wy, wz))) {
                    return false;
                }
            }
        }
    }
    return true;
}

void PlayerPhysics::move_entity(double dx, double dy, double dz, const ChunkWorld& world) {
    if (in_web) {
        in_web = false;
        dx *= 0.25;
        dy *= 0.05000000074505806;
        dz *= 0.25;
        motion_x = 0.0;
        motion_y = 0.0;
        motion_z = 0.0;
    }

    double orig_x = dx;
    const double orig_y = dy;
    double orig_z = dz;

    const bool sneak_edge_clamp = on_ground && is_sneaking;
    if (sneak_edge_clamp) {
        const double step = 0.05;
        AABB bb_cur = bounding_box();
        while (dx != 0.0) {
            collect_colliding_boxes(world, bb_cur.offset(dx, -1.0, 0.0), box_scratch_);
            if (!box_scratch_.empty()) break;
            if (dx < step && dx >= -step) dx = 0.0;
            else if (dx > 0.0) dx -= step;
            else dx += step;
            orig_x = dx;
        }
        while (dz != 0.0) {
            collect_colliding_boxes(world, bb_cur.offset(0.0, -1.0, dz), box_scratch_);
            if (!box_scratch_.empty()) break;
            if (dz < step && dz >= -step) dz = 0.0;
            else if (dz > 0.0) dz -= step;
            else dz += step;
            orig_z = dz;
        }
        while (dx != 0.0 && dz != 0.0) {
            collect_colliding_boxes(world, bb_cur.offset(dx, -1.0, dz), box_scratch_);
            if (!box_scratch_.empty()) break;
            if (dx < step && dx >= -step) dx = 0.0;
            else if (dx > 0.0) dx -= step;
            else dx += step;
            orig_x = dx;
            if (dz < step && dz >= -step) dz = 0.0;
            else if (dz > 0.0) dz -= step;
            else dz += step;
            orig_z = dz;
        }
    }

    const AABB start_bb = bounding_box();
    collect_colliding_boxes(world, start_bb.add_coord(dx, dy, dz), box_scratch_);

    AABB bb = start_bb;
    for (const AABB& b : box_scratch_) {
        dy = b.calculate_y_offset(bb, dy);
    }
    bb = bb.offset(0.0, dy, 0.0);

    for (const AABB& b : box_scratch_) {
        dx = b.calculate_x_offset(bb, dx);
    }
    bb = bb.offset(dx, 0.0, 0.0);

    for (const AABB& b : box_scratch_) {
        dz = b.calculate_z_offset(bb, dz);
    }
    bb = bb.offset(0.0, 0.0, dz);

    const bool was_on_ground = on_ground || (orig_y != dy && orig_y < 0.0);
    if (kStepHeight > 0.0 && was_on_ground && (orig_x != dx || orig_z != dz)) {
        const double saved_dx = dx;
        const double saved_dy = dy;
        const double saved_dz = dz;
        const AABB saved_bb = bb;

        collect_colliding_boxes(world, start_bb.add_coord(orig_x, kStepHeight, orig_z), box_scratch_);

        // Vanilla tries two rises: one limited by everything along the path, one only by what is overhead now
        AABB swept_bb = start_bb;
        double swept_dy = kStepHeight;
        const AABB path_bb = start_bb.add_coord(orig_x, 0.0, orig_z);
        for (const AABB& b : box_scratch_) swept_dy = b.calculate_y_offset(path_bb, swept_dy);
        swept_bb = swept_bb.offset(0.0, swept_dy, 0.0);
        double swept_dx = orig_x;
        for (const AABB& b : box_scratch_) swept_dx = b.calculate_x_offset(swept_bb, swept_dx);
        swept_bb = swept_bb.offset(swept_dx, 0.0, 0.0);
        double swept_dz = orig_z;
        for (const AABB& b : box_scratch_) swept_dz = b.calculate_z_offset(swept_bb, swept_dz);
        swept_bb = swept_bb.offset(0.0, 0.0, swept_dz);

        AABB step_bb = start_bb;
        double step_dy = kStepHeight;
        for (const AABB& b : box_scratch_) step_dy = b.calculate_y_offset(step_bb, step_dy);
        step_bb = step_bb.offset(0.0, step_dy, 0.0);

        double step_dx = orig_x;
        for (const AABB& b : box_scratch_) step_dx = b.calculate_x_offset(step_bb, step_dx);
        step_bb = step_bb.offset(step_dx, 0.0, 0.0);

        double step_dz = orig_z;
        for (const AABB& b : box_scratch_) step_dz = b.calculate_z_offset(step_bb, step_dz);
        step_bb = step_bb.offset(0.0, 0.0, step_dz);

        if (swept_dx * swept_dx + swept_dz * swept_dz > step_dx * step_dx + step_dz * step_dz) {
            step_bb = swept_bb;
            step_dx = swept_dx;
            step_dy = swept_dy;
            step_dz = swept_dz;
        }

        double down_dy = -step_dy;
        for (const AABB& b : box_scratch_) down_dy = b.calculate_y_offset(step_bb, down_dy);
        step_bb = step_bb.offset(0.0, down_dy, 0.0);

        if (saved_dx * saved_dx + saved_dz * saved_dz < step_dx * step_dx + step_dz * step_dz) {
            bb = step_bb;
            dx = step_dx;
            dy = down_dy;  // vanilla compares only the way back down with the requested motion
            dz = step_dz;
        } else {
            bb = saved_bb;
            dx = saved_dx;
            dy = saved_dy;
            dz = saved_dz;
        }
    }

    pos_x = (bb.min_x + bb.max_x) * 0.5;
    pos_y = bb.min_y;
    pos_z = (bb.min_z + bb.max_z) * 0.5;

    is_collided_horiz = (orig_x != dx) || (orig_z != dz);
    is_collided_vert = (orig_y != dy);
    on_ground = is_collided_vert && (orig_y < 0.0);

    if (orig_x != dx) motion_x = 0.0;
    if (orig_z != dz) motion_z = 0.0;

    if (orig_y != dy) {
        const uint16_t land_id = world.get_block_state(
            mc_floor_double(pos_x), mc_floor_double(pos_y - 0.2), mc_floor_double(pos_z)) >> 4;
        if (land_id == 165 && !is_sneaking && orig_y < 0.0) {
            motion_y = -motion_y;
        } else {
            motion_y = 0.0;
        }
    }

    // BlockSlime.onEntityCollidedWithBlock
    if (on_ground && !is_sneaking && std::abs(motion_y) < 0.1 &&
        (world.get_block_state(mc_floor_double(pos_x), mc_floor_double(pos_y - 0.20000000298023224),
                               mc_floor_double(pos_z)) >> 4) == 165u) {
        const double k = 0.4 + std::abs(motion_y) * 0.2;
        motion_x *= k;
        motion_z *= k;
    }

    // Soul sand slow-down (Entity.doBlockCollisions: contract(0.001) -> BlockSoulSand.onEntityCollidedWithBlock)
    const AABB dc_bb = bounding_box().contract(0.001, 0.001, 0.001);
    const int sx0 = mc_floor_double(dc_bb.min_x);
    const int sx1 = mc_floor_double(dc_bb.max_x);
    const int sy0 = mc_floor_double(dc_bb.min_y);
    const int sy1 = mc_floor_double(dc_bb.max_y);
    const int sz0 = mc_floor_double(dc_bb.min_z);
    const int sz1 = mc_floor_double(dc_bb.max_z);
    bool touched_soul_sand = false;
    for (int wx = sx0; wx <= sx1 && !touched_soul_sand; ++wx) {
        for (int wy = sy0; wy <= sy1 && !touched_soul_sand; ++wy) {
            for (int wz = sz0; wz <= sz1; ++wz) {
                if ((world.get_block_state(wx, wy, wz) >> 4) == 88u) {
                    touched_soul_sand = true;
                    break;
                }
            }
        }
    }
    if (touched_soul_sand) {
        motion_x *= 0.4;
        motion_z *= 0.4;
    }
}

void PlayerPhysics::move_entity_with_heading(float strafe, float forward, const ChunkWorld& world) {
    if (in_water && !is_flying) {
        const double start_y = pos_y;
        move_flying(strafe, forward, 0.02f);
        move_entity(motion_x, motion_y, motion_z, world);
        motion_x *= 0.800000011920929;
        motion_y *= 0.800000011920929;
        motion_z *= 0.800000011920929;
        motion_y -= 0.02;
        if (is_collided_horiz &&
            is_offset_position_in_liquid(motion_x, motion_y + 0.6000000238418579 - pos_y + start_y, motion_z, world)) {
            motion_y = 0.30000001192092896;
        }
        return;
    }
    if (in_lava && !is_flying) {
        const double start_y = pos_y;
        move_flying(strafe, forward, 0.02f);
        move_entity(motion_x, motion_y, motion_z, world);
        motion_x *= 0.5;
        motion_y *= 0.5;
        motion_z *= 0.5;
        motion_y -= 0.02;
        if (is_collided_horiz &&
            is_offset_position_in_liquid(motion_x, motion_y + 0.6000000238418579 - pos_y + start_y, motion_z, world)) {
            motion_y = 0.30000001192092896;
        }
        return;
    }

    float slipperiness = 0.91f;
    if (on_ground) {
        const uint16_t ground_st = world.get_block_state(
            mc_floor_double(pos_x), mc_floor_double(pos_y) - 1, mc_floor_double(pos_z));
        slipperiness = block_slipperiness(ground_st) * 0.91f;
    }

    const float accel_base = 0.16277136f / (slipperiness * slipperiness * slipperiness);
    const float ai_speed_base = static_cast<float>(base_move_speed) *
        (speed_amp >= 0 ? (1.0f + 0.2f * static_cast<float>(speed_amp + 1)) : 1.0f) *
        (slowness_amp >= 0 ? std::max(0.0f, 1.0f - 0.15f * static_cast<float>(slowness_amp + 1)) : 1.0f);
    const float ai_speed = static_cast<float>(static_cast<double>(ai_speed_base) * (is_sprinting ? 1.3 : 1.0));
    const float jump_factor = is_flying
        ? (fly_speed * (is_sprinting ? 2.0f : 1.0f))
        : jump_movement_factor_;
    const float move_factor = on_ground ? (ai_speed * accel_base) : jump_factor;

    move_flying(strafe, forward, move_factor);

    // Recalculate slipperiness as in vanilla moveEntityWithHeading
    slipperiness = 0.91f;
    if (on_ground) {
        const uint16_t ground_st = world.get_block_state(
            mc_floor_double(pos_x), mc_floor_double(pos_y) - 1, mc_floor_double(pos_z));
        slipperiness = block_slipperiness(ground_st) * 0.91f;
    }

    if (is_on_ladder(world)) {
        const float max_v = 0.15f;
        motion_x = std::clamp(motion_x, static_cast<double>(-max_v), static_cast<double>(max_v));
        motion_z = std::clamp(motion_z, static_cast<double>(-max_v), static_cast<double>(max_v));
        if (motion_y < -0.15) motion_y = -0.15;
        if (is_sneaking && motion_y < 0.0) motion_y = 0.0;
    }

    move_entity(motion_x, motion_y, motion_z, world);

    if (is_collided_horiz && is_on_ladder(world)) {
        motion_y = 0.2;
    }

    motion_y -= 0.08;
    motion_y *= 0.9800000190734863;
    motion_x *= static_cast<double>(slipperiness);
    motion_z *= static_cast<double>(slipperiness);
}

void PlayerPhysics::tick(const PlayerInput& in, const ChunkWorld& world) {
    prev_pos_x = pos_x;
    prev_pos_y = pos_y;
    prev_pos_z = pos_z;

    // Vanilla world.isBlockLoaded guard: freeze until containing chunk arrives
    if (!world.find_chunk(mc_floor_double(pos_x) >> 4, mc_floor_double(pos_z) >> 4)) {
        return;
    }

    update_fluid_flags(world);

    float forward = 0.0f;
    float strafe = 0.0f;
    if (in.forward) forward += 1.0f;
    if (in.back) forward -= 1.0f;
    if (in.left) strafe += 1.0f;
    if (in.right) strafe -= 1.0f;

    is_sneaking = in.sneak && !is_flying;
    if (is_sneaking) {
        strafe = static_cast<float>(static_cast<double>(strafe) * 0.3);
        forward = static_cast<float>(static_cast<double>(forward) * 0.3);
    }
    if (in.using_item) {
        strafe *= 0.2f;
        forward *= 0.2f;
    }

    const bool want_sprint = in.sprint_hold || in.toggle_sprint;
    const bool can_sprint = !is_sneaking && !in.using_item &&
                            forward >= 0.8f && (food > 6 || allow_flying) &&
                            !is_collided_horiz && !has_blindness;
    is_sprinting = want_sprint && can_sprint;

    if (jump_ticks > 0) --jump_ticks;

    if (std::abs(motion_x) < 0.005) motion_x = 0.0;
    if (std::abs(motion_y) < 0.005) motion_y = 0.0;
    if (std::abs(motion_z) < 0.005) motion_z = 0.0;

    if (is_flying) {
        int fly_vert = 0;
        if (in.sneak) { --fly_vert; motion_y -= static_cast<double>(fly_speed * 3.0f); }
        if (in.jump)  { ++fly_vert; motion_y += static_cast<double>(fly_speed * 3.0f); }
        (void)fly_vert;
    } else if (in.jump) {
        if (in_water || in_lava) {
            motion_y += 0.03999999910593033;
        } else if (on_ground && jump_ticks == 0) {
            motion_y = 0.41999998688697815;
            if (jump_boost_amp >= 0) {
                motion_y += static_cast<double>(jump_boost_amp + 1) * 0.1;
            }
            if (is_sprinting) {
                const float rad = yaw * 0.017453292f;
                motion_x -= static_cast<double>(mc_sin(rad) * 0.2f);
                motion_z += static_cast<double>(mc_cos(rad) * 0.2f);
            }
            jump_ticks = 10;
        }
    } else {
        jump_ticks = 0;
    }

    forward *= 0.98f;
    strafe *= 0.98f;

    if (is_flying) {
        const double saved_my = motion_y;
        move_entity_with_heading(strafe, forward, world);
        motion_y = saved_my * 0.6;
        if (on_ground && saved_my < 0.0) motion_y = 0.0;
    } else {
        move_entity_with_heading(strafe, forward, world);
    }

    // 1-tick lagged jumpMovementFactor (EntityPlayer.onLivingUpdate updates after super.onLivingUpdate)
    jump_movement_factor_ = 0.02f;
    if (is_sprinting) {
        jump_movement_factor_ = static_cast<float>(0.02 + 0.02 * 0.3);
    }
}

MotionPacketOut PlayerPhysics::build_walking_packet() {
    MotionPacketOut out{};
    if (is_sprinting != server_sprint_state_) {
        out.send_sprint_change = true;
        out.sprint_state = is_sprinting;
        server_sprint_state_ = is_sprinting;
    }
    if (is_sneaking != server_sneak_state_) {
        out.send_sneak_change = true;
        out.sneak_state = is_sneaking;
        server_sneak_state_ = is_sneaking;
    }

    const double dx = pos_x - last_reported_x_;
    const double dy = pos_y - last_reported_y_;
    const double dz = pos_z - last_reported_z_;
    const float dyaw = yaw - last_reported_yaw_;
    const float dpitch = pitch - last_reported_pitch_;

    const bool moved = (dx * dx + dy * dy + dz * dz > 9.0E-4) || (pos_update_ticks_ >= 20);
    const bool rotated = (dyaw != 0.0f) || (dpitch != 0.0f);
    ++pos_update_ticks_;

    out.x = pos_x;
    out.y = pos_y;
    out.z = pos_z;
    out.yaw = yaw;
    out.pitch = pitch;
    out.on_ground = on_ground;

    if (moved && rotated) {
        out.motion_type = MotionPacketOut::POS_LOOK;
    } else if (moved) {
        out.motion_type = MotionPacketOut::POSITION;
    } else if (rotated) {
        out.motion_type = MotionPacketOut::LOOK;
    } else {
        out.motion_type = MotionPacketOut::FLYING;
    }

    if (moved) {
        last_reported_x_ = pos_x;
        last_reported_y_ = pos_y;
        last_reported_z_ = pos_z;
        pos_update_ticks_ = 0;
    }
    if (rotated) {
        last_reported_yaw_ = yaw;
        last_reported_pitch_ = pitch;
    }
    return out;
}

void PlayerPhysics::on_attack_hit(bool has_knockback_enchant) {
    if (is_sprinting || has_knockback_enchant) {
        motion_x *= 0.6;
        motion_z *= 0.6;
        is_sprinting = false;
    }
}

}  // namespace ss
