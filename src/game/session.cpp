#include "game/session.hpp"

#include "net/byte_buf.hpp"
#include "net/chat_json.hpp"
#include "net/protocol47.hpp"

#include <algorithm>
#include <cstdio>

namespace ss {

void GameSession::start(const Config& cfg) {
    stop();
    active_ = !cfg.connect_host.empty();
    if (!active_) return;

    has_joined = false;
    has_spawned = false;
    join_count = 0;
    respawn_count = 0;
    poslook_count = 0;
    setback_count = 0;
    chat_count = 0;
    tx_confirm_count = 0;
    open_window_count = 0;
    close_window_count = 0;
    set_slot_count = 0;
    window_items_count = 0;
    window_click_sent = 0;
    attacks_sent = 0;
    swings_sent = 0;
    block_digs_sent = 0;
    block_places_sent = 0;
    ticks_sent = 0;
    chat_log_.clear();
    ++chat_version_;
    pending_auto_cmds_ = cfg.auto_cmds;
    next_auto_cmd_ = 0;
    spawn_time_ns_ = 0;
    last_auto_cmd_ns_ = 0;
    last_tick_update_ns_ = 0;
    tick_accum_ns_ = 0;
    physics.reset_spawn(0.0, 64.0, 0.0, 0.0f, 0.0f);
    inv.reset_all();
    entities.clear();
    combat.clear();
    hud_state.clear();
    pending_hurt_cue = false;
    pending_block_cue = false;
    pending_hit_cue = false;
    pending_crit_cue = false;
    pending_lmb_clicks_.clear();
    pending_rmb_clicks_ = 0;
    pending_lmb_release_ = false;
    pending_rmb_release_ = false;
    autotool_.reset();
    pending_block_edits_.clear();
    haste_amp = -1;
    mining_fatigue_amp = -1;
    is_digging = false;
    dig_progress = 0.0f;
    dig_delay_ticks = 0;
    active_use_kind = ItemUseKind::NONE;
    active_use_item_id = -1;
    item_use_ticks = 0;
    item_use_max_ticks = 0;
    right_click_delay_ticks = 0;
    last_update_ns_ = 0;

    net_.start_connect(cfg.connect_host, cfg.connect_port, cfg.username);
}

void GameSession::stop() {
    if (active_) {
        net_.stop();
        active_ = false;
    }
}

void GameSession::push_chat_line(const std::string& line) {
    if (line.empty()) return;
    if (chat_log_.size() >= 64u) {
        chat_log_.pop_front();
    }
    chat_log_.push_back(line);
    ++chat_version_;
}

void GameSession::sync_entity_hud_meta() {
    for (auto& [eid, ent] : entities.entities) {
        if (ent.kind != Entity::Kind::PLAYER) continue;
        const std::string resolved = hud_state.lookup_player_name(ent.uuid);
        if (!resolved.empty()) {
            ent.name = resolved;
        }
        ent.spectator = hud_state.is_player_spectator(ent.uuid);
        uint32_t col = ent.name.empty() ? 0u : hud_state.team_color_for(ent.name);
        if (col == 0u) {
            col = hud_state.player_display_color(ent.uuid);
        }
        ent.team_rgba = col;
        if (ent.name.empty()) {
            ent.cached_nametag = "P#" + std::to_string(eid);
        } else {
            const std::string pfx = hud_state.team_prefix_for(ent.name);
            if (!pfx.empty() && !ent.name.starts_with(pfx)) {
                ent.cached_nametag = pfx + ent.name;
            } else {
                ent.cached_nametag = ent.name;
            }
        }
    }
}

void GameSession::send_chat(const std::string& msg) {
    if (!active_ || msg.empty()) return;
    net_.send_packet(p47::build_chat(msg));
    std::printf("[chat ->] %s\n", msg.c_str());
}

void GameSession::request_tab_complete(const std::string& text) {
    if (!active_) return;
    net_.send_packet(p47::build_tab_complete(text));
}

void GameSession::interpolated_eye_d(double alpha, double& ex, double& ey, double& ez) const {
    const double t = std::clamp(alpha, 0.0, 1.0);
    ex = physics.prev_pos_x + (physics.pos_x - physics.prev_pos_x) * t;
    ey = physics.prev_pos_y + (physics.pos_y - physics.prev_pos_y) * t + static_cast<double>(physics.eye_height());
    ez = physics.prev_pos_z + (physics.pos_z - physics.prev_pos_z) * t;
}

Vec3 GameSession::interpolated_eye(double alpha) const {
    double ex = 0.0, ey = 0.0, ez = 0.0;
    interpolated_eye_d(alpha, ex, ey, ez);
    return {static_cast<float>(ex), static_cast<float>(ey), static_cast<float>(ez)};
}

void GameSession::predict_block_change(
    ChunkWorld& world, int32_t x, int32_t y, int32_t z, uint16_t new_state) {
    for (auto& e : pending_block_edits_) {
        if (e.x == x && e.y == y && e.z == z) {
            e.pred_state = new_state;
            e.tick = ticks_sent;
            world.set_block_state(x, y, z, new_state);
            return;
        }
    }
    if (pending_block_edits_.size() < 32u) {
        pending_block_edits_.push_back({x, y, z, world.get_block_state(x, y, z), new_state, ticks_sent});
    }
    world.set_block_state(x, y, z, new_state);
}

void GameSession::reconcile_block_packet(int32_t id, const uint8_t* data, size_t size) {
    if (pending_block_edits_.empty()) return;
    auto erase_coord = [&](int32_t wx, int32_t wy, int32_t wz) {
        std::erase_if(pending_block_edits_, [&](const PendingBlockEdit& e) {
            return e.x == wx && e.y == wy && e.z == wz;
        });
    };
    ByteReader r(data, size);
    if (id == p47::kS_BlockChange) {
        int32_t wx = 0, wy = 0, wz = 0;
        if (r.read_position(wx, wy, wz)) {
            erase_coord(wx, wy, wz);
        }
    } else if (id == p47::kS_MultiBlockChange) {
        int32_t cx = 0, cz = 0, count = 0;
        if (!r.read_i32(cx) || !r.read_i32(cz) || !r.read_varint(count) || count < 0 || count > 65536) {
            return;
        }
        for (int32_t i = 0; i < count; ++i) {
            uint8_t horiz = 0, wy = 0;
            int32_t st = 0;
            if (!r.read_u8(horiz) || !r.read_u8(wy) || !r.read_varint(st)) break;
            const int32_t wx = (cx << 4) + ((horiz >> 4) & 0xF);
            const int32_t wz = (cz << 4) + (horiz & 0xF);
            erase_coord(wx, static_cast<int32_t>(wy), wz);
        }
    }
}

void GameSession::abort_digging() {
    if (!is_digging) return;
    if (active_ && net_.is_play()) {
        net_.send_packet(p47::build_player_digging(1, dig_x, dig_y, dig_z, 0));
    }
    is_digging = false;
    dig_progress = 0.0f;
}

void GameSession::release_use_item(bool send_packet) {
    if (active_use_kind == ItemUseKind::NONE) return;
    if (send_packet && active_ && net_.is_play() &&
        (active_use_kind == ItemUseKind::BOW ||
         active_use_kind == ItemUseKind::FOOD ||
         active_use_kind == ItemUseKind::GOLDEN_APPLE ||
         active_use_kind == ItemUseKind::DRINK ||
         active_use_kind == ItemUseKind::SWORD_BLOCK)) {
        if (active_use_kind == ItemUseKind::BOW && item_use_ticks >= 3 &&
            gamemode != 1 && !inv.held_item().has_infinity_enchant) {
            for (int off = 0; off < 36; ++off) {
                const size_t idx = static_cast<size_t>((off < 9) ? (36 + off) : (9 + (off - 9)));
                ItemStack& st = inv.player_slots[idx];
                if (!st.empty() && st.id == 262) {
                    if (st.count <= 1) st.clear();
                    else st.count = static_cast<int8_t>(st.count - 1);
                    break;
                }
            }
        }
        net_.send_packet(p47::build_player_digging(5, 0, 0, 0, 0));
    }
    active_use_kind = ItemUseKind::NONE;
    active_use_item_id = -1;
    item_use_ticks = 0;
    item_use_max_ticks = 0;
}

bool GameSession::start_digging_block(const RaycastResult& hit, ChunkWorld& world, bool auto_tool) {
    const uint16_t bid = world.get_block_state(hit.bx, hit.by, hit.bz) >> 4;
    if (bid == 0) return false;
    if (is_digging && hit.bx == dig_x && hit.by == dig_y && hit.bz == dig_z) {
        return true;
    }
    abort_digging();
    if (auto_tool && gamemode != 1) {
        const uint8_t target_slot = autotool_.on_dig_block(
            bid, inv, physics.on_ground, physics.in_water,
            haste_amp, mining_fatigue_amp);
        if (target_slot != inv.selected_hotbar) {
            select_hotbar_slot_impl(target_slot);
        }
    }
    net_.send_packet_pair(
        p47::build_animation(),
        p47::build_player_digging(0, hit.bx, hit.by, hit.bz, hit.face));
    ++swings_sent;
    ++block_digs_sent;

    if (gamemode == 1) {
        pending_block_cue = true;
        is_digging = false;
        dig_delay_ticks = 5;
        predict_block_change(world, hit.bx, hit.by, hit.bz, 0u);
        return true;
    }
    const float dmg = block_break_damage_per_tick(
        bid, inv.held_item(), physics.on_ground, physics.in_water,
        haste_amp, mining_fatigue_amp);
    if (dmg >= 1.0f) {
        pending_block_cue = true;
        is_digging = false;
        dig_delay_ticks = 0;
        predict_block_change(world, hit.bx, hit.by, hit.bz, 0u);
        return true;
    }
    is_digging = true;
    dig_x = hit.bx;
    dig_y = hit.by;
    dig_z = hit.bz;
    dig_face = hit.face;
    dig_progress = 0.0f;
    return true;
}

void GameSession::select_hotbar_slot_impl(uint8_t slot) {
    if (slot >= 9 || slot == inv.selected_hotbar) return;
    abort_digging();
    release_use_item(false);
    inv.selected_hotbar = slot;
    if (active_ && net_.is_play()) {
        net_.send_packet(p47::build_held_item_change(static_cast<int16_t>(slot)));
    }
}

void GameSession::restore_autotool_slot() {
    const int8_t prev = autotool_.take_restore_slot();
    if (prev >= 0 && prev < 9) {
        select_hotbar_slot_impl(static_cast<uint8_t>(prev));
    }
}

void GameSession::select_hotbar_slot(uint8_t slot) {
    if (slot >= 9) return;
    autotool_.reset();
    select_hotbar_slot_impl(slot);
}

void GameSession::use_held_item() {
    if (!active_ || !net_.is_play()) return;
    p47::SmallBytes held_wire;
    inv.held_item().encode_wire_into(held_wire);
    net_.send_packet(p47::build_block_placement(
        -1, -1, -1, -1, held_wire.data(), held_wire.size(), 0, 0, 0));
}

void GameSession::drop_held_item(bool whole_stack) {
    if (!active_ || !net_.is_play()) return;
    net_.send_packet(p47::build_player_digging(whole_stack ? 3 : 4, 0, 0, 0, 0));
    ItemStack& held = inv.player_slots[36u + inv.selected_hotbar];
    if (!held.empty()) {
        if (whole_stack || held.count <= 1) held.clear();
        else held.count = static_cast<int8_t>(held.count - 1);
    }
}

void GameSession::open_player_inventory() {
    if (inv.any_window_open()) return;
    abort_digging();
    restore_autotool_slot();
    if (active_ && net_.is_play()) {
        net_.send_packet(p47::build_client_status(2));
    }
    inv.open_player_inventory();
}

void GameSession::close_active_inventory() {
    if (!inv.any_window_open()) return;
    const uint8_t wid = inv.close_active_window();
    if (active_ && net_.is_play()) {
        net_.send_packet(p47::build_close_window(wid));
    }
}

void GameSession::click_inventory_slot(int16_t slot, int8_t button, int8_t mode) {
    InventoryClickWire w{};
    if (!inv.click_slot(slot, button, mode, w)) return;
    if (active_ && net_.is_play()) {
        net_.send_packet(p47::build_click_window(
            w.window_id, w.slot, w.button, w.action_num, w.mode,
            w.clicked_slot_wire.data(), w.clicked_slot_wire.size()));
        ++window_click_sent;
    }
}

void GameSession::queue_left_click(uint64_t now_ns_val) {
    combat.record_lmb(now_ns_val);
    if (pending_lmb_clicks_.size() < 4u) {
        pending_lmb_clicks_.push_back({now_ns_val, tick_alpha()});
    }
}

void GameSession::queue_right_click(uint64_t now_ns_val) {
    combat.record_rmb(now_ns_val);
    if (pending_rmb_clicks_ < 4) ++pending_rmb_clicks_;
}

void GameSession::queue_left_release() {
    pending_lmb_release_ = true;
}

void GameSession::queue_right_release() {
    pending_rmb_release_ = true;
}

void GameSession::clear_pending_clicks() {
    pending_lmb_clicks_.clear();
    pending_rmb_clicks_ = 0;
    pending_lmb_release_ = true;
    pending_rmb_release_ = true;
}

RaycastResult GameSession::perform_left_click(
    uint64_t now_ns_val, const Config& cfg, ChunkWorld& world,
    bool record_cps, double override_alpha) {
    return perform_left_click_impl(
        now_ns_val, cfg, world, record_cps, override_alpha,
        override_alpha, false, false);
}

RaycastResult GameSession::perform_left_click_impl(
    uint64_t now_ns_val, const Config& cfg, ChunkWorld& world,
    bool record_cps, double override_alpha,
    double snap_alpha, bool has_snap, bool defer_abort_dig) {
    if (record_cps) combat.record_lmb(now_ns_val);
    if (!active_ || !has_spawned || !net_.is_play()) return {};
    if (!combat.can_left_click(cfg.hit_delay_fix)) return {};
    if (is_using_item()) return {};

    const double alpha = (override_alpha >= 0.0) ? override_alpha : tick_alpha();
    double ex = 0.0, ey = 0.0, ez = 0.0;
    interpolated_eye_d(alpha, ex, ey, ez);
    const double reach_b = block_reach();
    const double reach_e = entity_reach();
    const RaycastResult primary = raycast_combat_d(
        ex, ey, ez, physics.yaw, physics.pitch, reach_b, reach_e, entity_id, world, entities, alpha);
    RaycastResult hit = primary;

    // Server-visible-only click-time & rotation reconciliation (strict <=3.0 reach)
    if (hit.kind != RaycastResult::Kind::ENTITY && has_snap) {
        const double ca = std::clamp(snap_alpha, 0.0, 1.0);
        double sex = 0.0, sey = 0.0, sez = 0.0;
        interpolated_eye_d(ca, sex, sey, sez);
        if (ca < 0.999) {
            const RaycastResult r_alpha = raycast_combat_d(
                sex, sey, sez, physics.yaw, physics.pitch, reach_b, reach_e, entity_id, world, entities, ca);
            if (r_alpha.kind == RaycastResult::Kind::ENTITY) hit = r_alpha;
        }
        if (hit.kind != RaycastResult::Kind::ENTITY &&
            physics.last_reported_yaw() != physics.yaw) {
            const RaycastResult r_srv = raycast_combat_d(
                ex, ey, ez, physics.last_reported_yaw(), physics.pitch,
                reach_b, reach_e, entity_id, world, entities, alpha);
            if (r_srv.kind == RaycastResult::Kind::ENTITY) {
                hit = r_srv;
            } else if (ca < 0.999) {
                const RaycastResult r_srv_snap = raycast_combat_d(
                    sex, sey, sez, physics.last_reported_yaw(), physics.pitch,
                    reach_b, reach_e, entity_id, world, entities, ca);
                if (r_srv_snap.kind == RaycastResult::Kind::ENTITY) hit = r_srv_snap;
            }
        }
    }

    if (hit.kind == RaycastResult::Kind::ENTITY) {
        restore_autotool_slot();
        // Vanilla 1.8.9 order: ALWAYS emit C0A Animation BEFORE C02 UseEntity, flushed atomically
        net_.send_packet_pair(
            p47::build_animation(),
            p47::build_use_entity_attack(hit.entity_id));
        ++swings_sent;
        ++attacks_sent;
        if (!defer_abort_dig && is_digging) {
            abort_digging();
        }
        if (Entity* te = entities.find_mut(hit.entity_id); te && te->hurt_ticks == 0) {
            te->hurt_ticks = 10;
        }
        const bool is_crit = (!physics.on_ground && physics.motion_y < 0.0);
        if (is_crit) pending_crit_cue = true;
        else pending_hit_cue = true;
        physics.on_attack_hit(inv.held_item().has_knockback_enchant);
    } else if (primary.kind == RaycastResult::Kind::BLOCK) {
        start_digging_block(primary, world, cfg.auto_tool);
        hit = primary;
    } else {
        net_.send_packet(p47::build_animation());
        ++swings_sent;
        if (gamemode != 1) combat.on_miss(cfg.hit_delay_fix);
        if (!defer_abort_dig && is_digging) {
            abort_digging();
        }
        if (!defer_abort_dig) {
            restore_autotool_slot();
        }
        hit = primary;
    }
    return hit;
}

RaycastResult GameSession::perform_right_click(
    uint64_t now_ns_val, ChunkWorld& world,
    bool record_cps, double override_alpha) {
    if (record_cps) combat.record_rmb(now_ns_val);
    if (!active_ || !has_spawned || !net_.is_play()) return {};
    if (!is_digging && autotool_.active()) {
        restore_autotool_slot();
    }

    const double alpha = (override_alpha >= 0.0) ? override_alpha : tick_alpha();
    double ex = 0.0, ey = 0.0, ez = 0.0;
    interpolated_eye_d(alpha, ex, ey, ez);
    const double reach_b = block_reach();
    const double reach_e = entity_reach();
    const RaycastResult hit = raycast_combat_d(
        ex, ey, ez, physics.yaw, physics.pitch, reach_b, reach_e, entity_id, world, entities, alpha);

    if (hit.kind == RaycastResult::Kind::ENTITY) {
        const Entity* ent = entities.find(hit.entity_id);
        if (ent) {
            const Vec3 ep = ent->interpolated_pos(alpha);
            net_.send_packet_pair(
                p47::build_use_entity_interact_at(
                    hit.entity_id, hit.hit_wx - ep.x, hit.hit_wy - ep.y, hit.hit_wz - ep.z),
                p47::build_use_entity_interact(hit.entity_id));
        } else {
            net_.send_packet(p47::build_use_entity_interact(hit.entity_id));
        }
        right_click_delay_ticks = 4;
        if (!ent || ent->kind != Entity::Kind::PLAYER) {
            return hit;
        }
        const ItemStack& held_npc = inv.held_item();
        const ItemUseKind uk_npc = held_npc.empty() ? ItemUseKind::NONE : item_use_kind(held_npc.id, held_npc.damage);
        if (uk_npc != ItemUseKind::SWORD_BLOCK &&
            uk_npc != ItemUseKind::BOW &&
            uk_npc != ItemUseKind::FOOD &&
            uk_npc != ItemUseKind::GOLDEN_APPLE &&
            uk_npc != ItemUseKind::DRINK &&
            uk_npc != ItemUseKind::THROWABLE) {
            return hit;
        }
    }

    const ItemStack& held = inv.held_item();
    const ItemUseKind uk = held.empty() ? ItemUseKind::NONE : item_use_kind(held.id, held.damage);
    const uint16_t bid = (hit.kind == RaycastResult::Kind::BLOCK)
        ? (world.get_block_state(hit.bx, hit.by, hit.bz) >> 4)
        : 0;

    if (hit.kind == RaycastResult::Kind::BLOCK) {
        const bool open_or_toggle = (!physics.is_sneaking || held.empty()) && is_interactive_block(bid);
        const bool is_block_item = !held.empty() && held.id >= 1 && held.id < 256;
        const bool placeable = is_block_item || (!held.empty() && uk == ItemUseKind::PLACEABLE_ITEM);
        if (open_or_toggle) {
            p47::SmallBytes hw;
            held.encode_wire_into(hw);
            const int8_t cx = static_cast<int8_t>(std::clamp(static_cast<int>(hit.hit_cx * 16.0f), 0, 16));
            const int8_t cy = static_cast<int8_t>(std::clamp(static_cast<int>(hit.hit_cy * 16.0f), 0, 16));
            const int8_t cz = static_cast<int8_t>(std::clamp(static_cast<int>(hit.hit_cz * 16.0f), 0, 16));
            net_.send_packet_pair(
                p47::build_block_placement(
                    hit.bx, hit.by, hit.bz, hit.face, hw.data(), hw.size(), cx, cy, cz),
                p47::build_animation());
            ++swings_sent;
            right_click_delay_ticks = 4;
            return hit;
        }
        if (placeable) {
            int tx = hit.bx, ty = hit.by, tz = hit.bz;
            uint16_t placed_state = 0;
            bool allow_double_slab = false;
            if (is_block_item) {
                if (held.id == 44 || held.id == 126 || held.id == 182) {
                    const uint16_t cur_st = world.get_block_state(hit.bx, hit.by, hit.bz);
                    const uint16_t cur_id = cur_st >> 4;
                    const uint16_t cur_meta = cur_st & 0xFu;
                    const bool is_top = (cur_meta & 8u) != 0u;
                    if (cur_id == static_cast<uint16_t>(held.id) &&
                        (cur_meta & 7u) == static_cast<uint16_t>(held.damage & 7) &&
                        ((hit.face == 1 && !is_top) || (hit.face == 0 && is_top))) {
                        const uint16_t dbl_id = (held.id == 44) ? 43u : (held.id == 126 ? 125u : 181u);
                        placed_state = static_cast<uint16_t>((dbl_id << 4) | (cur_meta & 7u));
                        const AABB full_cube{static_cast<double>(tx), static_cast<double>(ty), static_cast<double>(tz),
                                             static_cast<double>(tx + 1), static_cast<double>(ty + 1), static_cast<double>(tz + 1)};
                        if (full_cube.intersects(physics.bounding_box())) {
                            return hit;
                        }
                        allow_double_slab = true;
                    }
                }
                if (!allow_double_slab) {
                    compute_placement_target(hit, world, tx, ty, tz);
                    placed_state = predicted_placed_state(held.id, held.damage, hit.face, hit.hit_cy, physics.yaw);
                    if (!can_place_solid_block_at(tx, ty, tz, placed_state, world, physics.bounding_box(), entities)) {
                        return hit;
                    }
                }
            }
            p47::SmallBytes hw;
            held.encode_wire_into(hw);
            const int8_t cx = static_cast<int8_t>(std::clamp(static_cast<int>(hit.hit_cx * 16.0f), 0, 16));
            const int8_t cy = static_cast<int8_t>(std::clamp(static_cast<int>(hit.hit_cy * 16.0f), 0, 16));
            const int8_t cz = static_cast<int8_t>(std::clamp(static_cast<int>(hit.hit_cz * 16.0f), 0, 16));
            net_.send_packet_pair(
                p47::build_block_placement(
                    hit.bx, hit.by, hit.bz, hit.face, hw.data(), hw.size(), cx, cy, cz),
                p47::build_animation());
            ++swings_sent;
            ++block_places_sent;
            right_click_delay_ticks = 4;
            pending_block_cue = true;
            if (is_block_item) {
                const bool complex_multi = (held.id == 26 || held.id == 64 || held.id == 71 ||
                                            (held.id >= 193 && held.id <= 197));
                if (!complex_multi) {
                    predict_block_change(world, tx, ty, tz, placed_state);
                }
                if (gamemode != 1) {
                    ItemStack& slot_ref = inv.player_slots[36u + inv.selected_hotbar];
                    if (slot_ref.count <= 1) slot_ref.clear();
                    else slot_ref.count = static_cast<int8_t>(slot_ref.count - 1);
                }
            }
            return hit;
        }
        // Vanilla reports every right-clicked block, then goes on to use the held item. Signs, NPC skulls and
        // server-side menus depend on it.
        p47::SmallBytes hw;
        held.encode_wire_into(hw);
        net_.send_packet(p47::build_block_placement(
            hit.bx, hit.by, hit.bz, hit.face, hw.data(), hw.size(),
            static_cast<int8_t>(std::clamp(static_cast<int>(hit.hit_cx * 16.0f), 0, 16)),
            static_cast<int8_t>(std::clamp(static_cast<int>(hit.hit_cy * 16.0f), 0, 16)),
            static_cast<int8_t>(std::clamp(static_cast<int>(hit.hit_cz * 16.0f), 0, 16))));
        right_click_delay_ticks = 4;
    }

    if (held.empty()) return hit;

    auto start_use = [&](ItemUseKind kind, int max_ticks) {
        use_held_item();
        active_use_kind = kind;
        active_use_item_id = held.id;
        item_use_ticks = 0;
        item_use_max_ticks = max_ticks;
    };

    if (uk == ItemUseKind::BOW) {
        if (gamemode == 1 || inv.has_item(262)) {
            start_use(ItemUseKind::BOW, 72000);
        }
    } else if (uk == ItemUseKind::GOLDEN_APPLE) {
        start_use(ItemUseKind::GOLDEN_APPLE, 32);
    } else if (uk == ItemUseKind::FOOD) {
        if (food < 20 || gamemode == 1) {
            start_use(ItemUseKind::FOOD, 32);
        }
    } else if (uk == ItemUseKind::DRINK) {
        start_use(ItemUseKind::DRINK, 32);
    } else if (uk == ItemUseKind::SWORD_BLOCK) {
        start_use(ItemUseKind::SWORD_BLOCK, 72000);
    } else if (uk == ItemUseKind::BUCKET) {
        use_held_item();
        right_click_delay_ticks = 4;
        const Vec3 dir = normalize(mc_look_vector(physics.yaw, physics.pitch));
        const double reach = block_reach();
        RaycastResult bhit{};
        if (held.id == 325) {
            if (raycast_world_block_d(ex, ey, ez, dir.x, dir.y, dir.z, reach, world, bhit, true)) {
                const uint16_t st = world.get_block_state(bhit.bx, bhit.by, bhit.bz);
                const uint16_t lbid = st >> 4;
                if ((lbid == 8 || lbid == 9 || lbid == 10 || lbid == 11) && (st & 0xFu) == 0u) {
                    predict_block_change(world, bhit.bx, bhit.by, bhit.bz, 0u);
                    if (gamemode != 1) {
                        ItemStack& slot_ref = inv.player_slots[36u + inv.selected_hotbar];
                        if (slot_ref.count == 1) {
                            slot_ref.clear();
                            slot_ref.id = (lbid == 10 || lbid == 11) ? 327 : 326;
                            slot_ref.count = 1;
                        }
                    }
                }
            }
        } else if (held.id == 326 || held.id == 327) {
            if (raycast_world_block_d(ex, ey, ez, dir.x, dir.y, dir.z, reach, world, bhit, false)) {
                int tx = bhit.bx, ty = bhit.by, tz = bhit.bz;
                compute_placement_target(bhit, world, tx, ty, tz);
                if (ty >= 0 && ty < 256 && is_replaceable_block(world.get_block_state(tx, ty, tz))) {
                    predict_block_change(world, tx, ty, tz, (held.id == 326) ? (8u << 4) : (10u << 4));
                    if (gamemode != 1) {
                        ItemStack& slot_ref = inv.player_slots[36u + inv.selected_hotbar];
                        slot_ref.clear();
                        slot_ref.id = 325;
                        slot_ref.count = 1;
                    }
                }
            }
        }
    } else if (uk == ItemUseKind::THROWABLE) {
        use_held_item();
        right_click_delay_ticks = 4;
        if (held.id != 346 && gamemode != 1) {
            ItemStack& slot_ref = inv.player_slots[36u + inv.selected_hotbar];
            if (slot_ref.count <= 1) slot_ref.clear();
            else slot_ref.count = static_cast<int8_t>(slot_ref.count - 1);
        }
    } else {
        use_held_item();
        right_click_delay_ticks = 4;
    }
    return hit;
}

void GameSession::open_chat(const std::string& initial_prefix) {
    chat_open_ = true;
    chat_input_ = initial_prefix;
}

void GameSession::close_chat() {
    chat_open_ = false;
    chat_input_.clear();
}

void GameSession::handle_char_input(const char* utf8) {
    if (!chat_open_ || !utf8) return;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(utf8); *p; ++p) {
        if (*p >= 0x20u && *p <= 0x7Eu && chat_input_.size() < 100u) {
            chat_input_.push_back(static_cast<char>(*p));
        }
    }
}

void GameSession::handle_backspace() {
    if (!chat_open_ || chat_input_.empty()) return;
    chat_input_.pop_back();
}

void GameSession::handle_enter() {
    if (!chat_open_) return;
    if (!chat_input_.empty()) {
        send_chat(chat_input_);
    }
    close_chat();
}

void GameSession::handle_tab() {
    if (!chat_open_) return;
    request_tab_complete(chat_input_);
}

void GameSession::handle_packet(int32_t pkt_id, const uint8_t* payload, size_t payload_len, const Config& cfg) {
    ByteReader r(payload, payload_len);
    switch (pkt_id) {
        case p47::kS_JoinGame: {
            int32_t eid = 0;
            uint8_t gm = 0, diff = 0, max_p = 0;
            int8_t dim = 0;
            std::string lvl;
            bool rdi = false;
            if (!r.read_i32(eid) || !r.read_u8(gm) || !r.read_i8(dim) ||
                !r.read_u8(diff) || !r.read_u8(max_p) || !r.read_string(lvl) || !r.read_bool(rdi)) {
                return;
            }
            entity_id = eid;
            gamemode = static_cast<uint8_t>(gm & 0x07u);
            dimension = dim;
            has_joined = true;
            has_spawned = false;
            ++join_count;
            physics.reset_spawn(0.0, 64.0, 0.0, 0.0f, 0.0f);
            physics.allow_flying = (gamemode == 1 || gamemode == 3);
            physics.is_flying = (gamemode == 3);
            inv.reset_all();
            entities.clear();
            combat.clear();
            hud_state.on_respawn();
            pending_hurt_cue = false;
            pending_block_cue = false;
            pending_hit_cue = false;
            pending_crit_cue = false;
            pending_lmb_clicks_.clear();
            pending_rmb_clicks_ = 0;
            pending_lmb_release_ = false;
            pending_rmb_release_ = false;
            autotool_.reset();
            pending_block_edits_.clear();
            haste_amp = -1;
            mining_fatigue_amp = -1;
            is_digging = false;
            dig_progress = 0.0f;
            dig_delay_ticks = 0;
            release_use_item(false);
            right_click_delay_ticks = 0;
            net_.send_packet_pair(
                p47::build_custom_payload_brand("vanilla"),
                p47::build_client_settings("en_US", static_cast<int8_t>(std::clamp(cfg.render_distance, 2, 16)), 0, true, 0x7Fu));
            net_.flush_tx_batch_now();
            if (on_world_reset_) on_world_reset_();
            std::printf("[play] JoinGame entity=%d gm=%u dim=%d level=%s\n",
                        entity_id, static_cast<unsigned>(gamemode), static_cast<int>(dimension), lvl.c_str());
            break;
        }
        case p47::kS_Respawn: {
            int32_t dim = 0;
            uint8_t diff = 0, gm = 0;
            std::string lvl;
            if (!r.read_i32(dim) || !r.read_u8(diff) || !r.read_u8(gm) || !r.read_string(lvl)) {
                return;
            }
            dimension = static_cast<int8_t>(dim);
            gamemode = static_cast<uint8_t>(gm & 0x07u);
            has_spawned = false;
            ++respawn_count;
            physics.reset_spawn(0.0, 64.0, 0.0, 0.0f, 0.0f);
            physics.allow_flying = (gamemode == 1 || gamemode == 3);
            physics.is_flying = (gamemode == 3);
            inv.reset_all();
            entities.clear();
            combat.clear();
            hud_state.on_respawn();
            pending_hurt_cue = false;
            pending_block_cue = false;
            pending_hit_cue = false;
            pending_crit_cue = false;
            pending_lmb_clicks_.clear();
            pending_rmb_clicks_ = 0;
            pending_lmb_release_ = false;
            pending_rmb_release_ = false;
            autotool_.reset();
            pending_block_edits_.clear();
            haste_amp = -1;
            mining_fatigue_amp = -1;
            is_digging = false;
            dig_progress = 0.0f;
            dig_delay_ticks = 0;
            release_use_item(false);
            right_click_delay_ticks = 0;
            if (on_world_reset_) on_world_reset_();
            std::printf("[play] Respawn dim=%d gm=%u level=%s\n", dim, static_cast<unsigned>(gm), lvl.c_str());
            break;
        }
        case p47::kS_PlayerPosLook: {
            double x = 0, y = 0, z = 0;
            float ryaw = 0, rpitch = 0;
            uint8_t flags = 0;
            if (!r.read_f64(x) || !r.read_f64(y) || !r.read_f64(z) ||
                !r.read_f32(ryaw) || !r.read_f32(rpitch) || !r.read_u8(flags)) {
                return;
            }
            const bool already_moving = (has_spawned && ticks_sent > 5);
            physics.apply_pos_look(x, y, z, ryaw, rpitch, flags);
            net_.send_packet(p47::build_pos_look(
                physics.pos_x, physics.pos_y, physics.pos_z, physics.yaw, physics.pitch, false));
            net_.flush_tx_batch_now();
            has_spawned = true;
            ++poslook_count;
            if (already_moving) {
                ++setback_count;
                std::printf("[play] S08 setback/tp #%llu -> (%.2f, %.2f, %.2f)\n",
                            static_cast<unsigned long long>(setback_count),
                            physics.pos_x, physics.pos_y, physics.pos_z);
            } else if (poslook_count <= 3) {
                std::printf("[play] PosLook #%llu -> (%.2f, %.2f, %.2f) yaw=%.1f pitch=%.1f\n",
                            static_cast<unsigned long long>(poslook_count),
                            physics.pos_x, physics.pos_y, physics.pos_z, physics.yaw, physics.pitch);
            }
            break;
        }
        case p47::kS_HeldItemSlot: {
            int8_t slot = 0;
            if (r.read_i8(slot)) {
                autotool_.reset();
                abort_digging();
                release_use_item(false);
                inv.on_held_item_slot(slot);
            }
            break;
        }
        case p47::kS_OpenWindow: {
            uint8_t wid = 0, slot_cnt = 0;
            std::string type, title_json;
            if (!r.read_u8(wid) || !r.read_string(type) ||
                !r.read_string(title_json) || !r.read_u8(slot_cnt)) {
                return;
            }
            if (type == "EntityHorse") {
                int32_t horse_eid = 0;
                r.read_i32(horse_eid);
            }
            abort_digging();
            restore_autotool_slot();
            release_use_item(false);
            inv.on_open_window(wid, type, title_json, slot_cnt);
            ++open_window_count;
            std::printf("[inv] OpenWindow id=%u type=%s slots=%u title=\"%s\"\n",
                        static_cast<unsigned>(wid), type.c_str(),
                        static_cast<unsigned>(slot_cnt), inv.container_title.c_str());
            break;
        }
        case p47::kS_CloseWindow: {
            uint8_t wid = 0;
            if (r.read_u8(wid)) {
                inv.on_close_window(wid);
                ++close_window_count;
            }
            break;
        }
        case p47::kS_SetSlot: {
            int8_t wid = 0;
            int16_t slot = 0;
            ItemStack item;
            if (r.read_i8(wid) && r.read_i16(slot) && ItemStack::read_wire(r, item)) {
                inv.on_set_slot(wid, slot, item);
                ++set_slot_count;
                if (is_using_item() && (wid == 0 || wid == -2)) {
                    const ItemStack& held = inv.held_item();
                    if (held.empty() || held.id != active_use_item_id) {
                        release_use_item(false);
                    }
                }
            }
            break;
        }
        case p47::kS_WindowItems: {
            uint8_t wid = 0;
            int16_t cnt = 0;
            if (!r.read_u8(wid) || !r.read_i16(cnt) || cnt < 0 || cnt > 512) return;
            std::vector<ItemStack> items(static_cast<size_t>(cnt));
            for (int16_t i = 0; i < cnt; ++i) {
                if (!ItemStack::read_wire(r, items[static_cast<size_t>(i)])) return;
            }
            inv.on_window_items(wid, items);
            ++window_items_count;
            break;
        }
        case p47::kS_EntityVelocity: {
            int32_t eid = 0;
            int16_t vx = 0, vy = 0, vz = 0;
            if (r.read_varint(eid) && eid == entity_id &&
                r.read_i16(vx) && r.read_i16(vy) && r.read_i16(vz)) {
                physics.apply_velocity(vx, vy, vz);
            }
            break;
        }
        case p47::kS_Explosion: {
            float ex = 0, ey = 0, ez = 0, rad = 0;
            int32_t cnt = 0;
            if (!r.read_f32(ex) || !r.read_f32(ey) || !r.read_f32(ez) ||
                !r.read_f32(rad) || !r.read_i32(cnt) || cnt < 0 || cnt > 100000) {
                return;
            }
            if (!r.skip(static_cast<size_t>(cnt) * 3u)) return;
            float mx = 0, my = 0, mz = 0;
            if (r.read_f32(mx) && r.read_f32(my) && r.read_f32(mz)) {
                physics.apply_explosion_motion(mx, my, mz);
            }
            break;
        }
        case p47::kS_ChangeGameState: {
            uint8_t reason = 0;
            float val = 0.0f;
            if (r.read_u8(reason) && r.read_f32(val) && reason == 3u) {
                gamemode = static_cast<uint8_t>(std::clamp(static_cast<int>(val), 0, 3));
                physics.allow_flying = (gamemode == 1 || gamemode == 3);
                physics.is_flying = (gamemode == 3);
            }
            break;
        }
        case p47::kS_EntityProperties: {
            physics.apply_attributes_packet(payload, payload_len, entity_id);
            break;
        }
        case p47::kS_EntityEffect: {
            int32_t eid = 0, dur = 0;
            int8_t eff = 0, amp = 0;
            if (r.read_varint(eid) && eid == entity_id && r.read_i8(eff) &&
                r.read_i8(amp) && r.read_varint(dur)) {
                if (eff == 1) physics.speed_amp = amp;
                else if (eff == 2) physics.slowness_amp = amp;
                else if (eff == 3) haste_amp = amp;
                else if (eff == 4) mining_fatigue_amp = amp;
                else if (eff == 8) physics.jump_boost_amp = amp;
                else if (eff == 15) physics.has_blindness = true;
            }
            break;
        }
        case p47::kS_RemoveEntityEffect: {
            int32_t eid = 0;
            int8_t eff = 0;
            if (r.read_varint(eid) && eid == entity_id && r.read_i8(eff)) {
                if (eff == 1) physics.speed_amp = -1;
                else if (eff == 2) physics.slowness_amp = -1;
                else if (eff == 3) haste_amp = -1;
                else if (eff == 4) mining_fatigue_amp = -1;
                else if (eff == 8) physics.jump_boost_amp = -1;
                else if (eff == 15) physics.has_blindness = false;
            }
            break;
        }
        case p47::kS_PlayerAbilities: {
            int8_t flags = 0;
            float fs = 0.05f, ws = 0.1f;
            if (r.read_i8(flags) && r.read_f32(fs) && r.read_f32(ws)) {
                physics.apply_abilities(flags, fs, ws);
            }
            break;
        }
        case p47::kS_Chat: {
            std::string raw;
            int8_t pos = 0;
            if (!r.read_string(raw) || !r.read_i8(pos)) return;
            const std::string parsed = parse_chat_component(raw);
            if (pos == 2) {
                hud_state.set_actionbar(parsed, last_update_ns_);
                return;
            }
            if (!parsed.empty()) {
                push_chat_line(parsed);
                ++chat_count;
                std::printf("[chat] %s\n", parsed.c_str());
            }
            break;
        }
        case p47::kS_UpdateHealth: {
            float hp = 20.0f;
            int32_t fd = 20;
            if (r.read_f32(hp) && r.read_varint(fd)) {
                if (has_spawned && hp < health) pending_hurt_cue = true;
                health = hp;
                food = fd;
                physics.food = fd;
            }
            break;
        }
        case p47::kS_ConfirmTransaction: {
            int8_t wid = 0;
            int16_t action = 0;
            bool accepted = false;
            if (!r.read_i8(wid) || !r.read_i16(action) || !r.read_bool(accepted)) return;
            if (!accepted && (wid == 0 || static_cast<uint8_t>(wid) == inv.active_window_id())) {
                net_.send_packet(p47::build_confirm_transaction(wid, action, true));
                ++tx_confirm_count;
            }
            break;
        }
        case p47::kS_TabComplete: {
            int32_t cnt = 0;
            if (!r.read_varint(cnt) || cnt < 0 || cnt > 4096) return;
            tab_matches_.clear();
            for (int32_t i = 0; i < cnt; ++i) {
                std::string m;
                if (!r.read_string(m)) break;
                tab_matches_.push_back(std::move(m));
            }
            if (chat_open_ && !tab_matches_.empty()) {
                const size_t sp = chat_input_.rfind(' ');
                if (sp == std::string::npos) {
                    chat_input_ = tab_matches_[0];
                } else {
                    chat_input_ = chat_input_.substr(0, sp + 1) + tab_matches_[0];
                }
            }
            break;
        }
        case p47::kS_ResourcePackSend: {
            std::string url, hash;
            if (r.read_string(url) && r.read_string(hash)) {
                net_.send_packet(p47::build_resource_pack_status(hash, 1));  // DECLINED
            }
            break;
        }
        case p47::kS_MapChunk:
        case p47::kS_MultiBlockChange:
        case p47::kS_BlockChange:
        case p47::kS_MapChunkBulk: {
            if (pkt_id == p47::kS_BlockChange || pkt_id == p47::kS_MultiBlockChange) {
                reconcile_block_packet(pkt_id, payload, payload_len);
            }
            if (on_chunk_packet_) {
                on_chunk_packet_(pkt_id, payload, payload_len);
            }
            break;
        }
        case p47::kS_EntityStatus: {
            ByteReader sr(payload, payload_len);
            int32_t eid = 0;
            int8_t status = 0;
            if (sr.read_i32(eid) && sr.read_i8(status) && eid == entity_id) {
                if (status == 2) pending_hurt_cue = true;
                else if (status == 9) release_use_item(false);
            }
            entities.handle_packet(pkt_id, payload, payload_len);
            break;
        }
        case p47::kS_Animation:
        case p47::kS_SpawnPlayer:
        case p47::kS_CollectItem:
        case p47::kS_SpawnObject:
        case p47::kS_SpawnMob:
        case p47::kS_DestroyEntities:
        case p47::kS_EntityRelMove:
        case p47::kS_EntityLook:
        case p47::kS_EntityMoveLook:
        case p47::kS_EntityTeleport:
        case p47::kS_EntityHeadLook:
        case p47::kS_EntityEquipment:
        case p47::kS_EntityMetadata: {
            entities.handle_packet(pkt_id, payload, payload_len);
            if (pkt_id == p47::kS_SpawnPlayer) sync_entity_hud_meta();
            break;
        }
        case p47::kS_PlayerListItem:
        case p47::kS_PlayerListHeaderFooter:
        case p47::kS_ScoreboardObjective:
        case p47::kS_UpdateScore:
        case p47::kS_DisplayScoreboard:
        case p47::kS_Teams:
        case p47::kS_Title: {
            hud_state.handle_packet(pkt_id, payload, payload_len, last_update_ns_);
            if (pkt_id == p47::kS_PlayerListItem || pkt_id == p47::kS_Teams) {
                sync_entity_hud_meta();
            }
            break;
        }
        default:
            break;
    }
}

void GameSession::drain_rx_only(uint64_t now_ns_val, const Config& cfg) {
    if (!active_ || !net_.has_incoming()) return;
    last_update_ns_ = now_ns_val;
    net_.drain_incoming(rx_scratch_);
    if (rx_scratch_.empty()) return;
    {
        NetClient::ScopedTxBatch rx_reply_batch(net_);
        const uint8_t* base = rx_scratch_.data.data();
        for (const RxPacketSpan& sp : rx_scratch_.spans) {
            if (sp.id == p47::kS_MapChunk || sp.id == p47::kS_MapChunkBulk) {
                net_.flush_tx_batch_now();
            }
            handle_packet(sp.id, base + sp.offset, sp.size, cfg);
        }
    }
    net_.mark_rx_handled(rx_scratch_.causal_end_seq);
}

void GameSession::update(uint64_t now_ns_val, const Config& cfg, const PlayerInput& input, ChunkWorld* world) {
    if (!active_) return;
    last_update_ns_ = now_ns_val;

    drain_rx_only(now_ns_val, cfg);

    if (has_spawned && spawn_time_ns_ == 0) {
        spawn_time_ns_ = now_ns_val;
    }

    if (has_spawned && next_auto_cmd_ < pending_auto_cmds_.size()) {
        if (now_ns_val - spawn_time_ns_ >= 500000000ULL &&
            (last_auto_cmd_ns_ == 0 || now_ns_val - last_auto_cmd_ns_ >= 1000000000ULL)) {
            send_chat(pending_auto_cmds_[next_auto_cmd_++]);
            last_auto_cmd_ns_ = now_ns_val;
        }
    }

    if (last_tick_update_ns_ == 0) {
        last_tick_update_ns_ = now_ns_val;
        return;
    }
    const uint64_t dt = now_ns_val - last_tick_update_ns_;
    last_tick_update_ns_ = now_ns_val;
    tick_accum_ns_ = std::min<uint64_t>(tick_accum_ns_ + dt, 500000000ULL);

    constexpr uint64_t kTickNs = 50000000ULL;
    int catchup_ticks = 0;
    while (tick_accum_ns_ >= kTickNs && catchup_ticks < 3) {
        tick_accum_ns_ -= kTickNs;
        ++catchup_ticks;
        if (has_spawned && net_.is_play()) {
            NetClient::ScopedTxBatch tick_batch(net_);
            combat.tick();
            if (right_click_delay_ticks > 0) --right_click_delay_ticks;
            if (dig_delay_ticks > 0) --dig_delay_ticks;

            // Vanilla 1.8.9 runTick order (GrimAC PacketOrderI compliant):
            // (1) while using item -> release on !rmbHeld (deferring attack to next tick), never mix C07(5)+C02;
            // (2) otherwise -> queued LMB clicks -> RMB clicks -> held RMB repeat -> held dig controller -> physics
            bool lmb_fired_this_tick = false;
            bool rmb_fired_this_tick = false;
            bool lmb_hit_non_block = false;

            if (is_using_item()) {
                const ItemStack& held = inv.held_item();
                if (!input.rmb_held || pending_rmb_release_ || held.empty() || held.id != active_use_item_id) {
                    release_use_item(!input.rmb_held || pending_rmb_release_);
                    if (!input.rmb_held && !pending_lmb_clicks_.empty()) {
                        const PendingClick last = pending_lmb_clicks_.back();
                        pending_lmb_clicks_.clear();
                        pending_lmb_clicks_.push_back(last);
                    } else {
                        pending_lmb_clicks_.clear();
                    }
                } else {
                    ++item_use_ticks;
                    if (item_use_max_ticks <= 32 && item_use_ticks >= item_use_max_ticks) {
                        if (gamemode != 1) {
                            ItemStack& slot_ref = inv.player_slots[36u + inv.selected_hotbar];
                            if (!slot_ref.empty()) {
                                if (slot_ref.id == 373) {
                                    slot_ref.clear();
                                    slot_ref.id = 374;
                                    slot_ref.count = 1;
                                } else if (slot_ref.id == 335) {
                                    slot_ref.clear();
                                    slot_ref.id = 325;
                                    slot_ref.count = 1;
                                } else if (slot_ref.id == 282) {
                                    slot_ref.clear();
                                    slot_ref.id = 281;
                                    slot_ref.count = 1;
                                } else if (slot_ref.count <= 1) {
                                    slot_ref.clear();
                                } else {
                                    slot_ref.count = static_cast<int8_t>(slot_ref.count - 1);
                                }
                            }
                        }
                        release_use_item(false);
                        right_click_delay_ticks = 4;
                    }
                    pending_lmb_clicks_.clear();
                }
                pending_rmb_clicks_ = 0;
            } else {
                while (world && !pending_lmb_clicks_.empty()) {
                    const PendingClick click = pending_lmb_clicks_.front();
                    pending_lmb_clicks_.pop_front();
                    const RaycastResult res = perform_left_click_impl(
                        click.time_ns, cfg, *world, false, 1.0,
                        click.alpha, true, true);
                    lmb_fired_this_tick = true;
                    if (res.kind == RaycastResult::Kind::BLOCK) {
                        break;
                    }
                    if (res.kind == RaycastResult::Kind::ENTITY || res.kind == RaycastResult::Kind::MISS) {
                        lmb_hit_non_block = true;
                    }
                }
                if (world && pending_rmb_clicks_ > 0) {
                    --pending_rmb_clicks_;
                    if (!is_using_item() && !is_digging) {
                        perform_right_click(now_ns_val, *world, false, 1.0);
                        rmb_fired_this_tick = true;
                    }
                }
                if (!rmb_fired_this_tick && !is_using_item() && input.rmb_held &&
                    right_click_delay_ticks == 0 && !is_digging && world) {
                    if (autotool_.active()) {
                        restore_autotool_slot();
                    }
                    const ItemStack& held = inv.held_item();
                    if (!held.empty()) {
                        const ItemUseKind uk = item_use_kind(held.id, held.damage);
                        if ((held.id >= 1 && held.id < 256) || uk != ItemUseKind::NONE) {
                            perform_right_click(now_ns_val, *world, false, 1.0);
                        }
                    }
                }
            }
            pending_rmb_release_ = false;

            if (lmb_hit_non_block) {
                if (is_digging) abort_digging();
                restore_autotool_slot();
            }
            if (pending_lmb_release_) {
                pending_lmb_release_ = false;
                if (!input.lmb_held) {
                    abort_digging();
                    restore_autotool_slot();
                }
            }
            combat.end_tick(input.lmb_held);
            if (!lmb_fired_this_tick) {
                if (is_digging) {
                    if (!input.lmb_held || !world || is_using_item()) {
                        abort_digging();
                        restore_autotool_slot();
                    } else {
                        const double reach_b = block_reach();
                        const double reach_e = entity_reach();
                        const RaycastResult cur = raycast_combat_d(
                            physics.pos_x, physics.pos_y + static_cast<double>(physics.eye_height()), physics.pos_z,
                            physics.yaw, physics.pitch, reach_b, reach_e, entity_id, *world, entities, 1.0);
                        if (cur.kind != RaycastResult::Kind::BLOCK ||
                            cur.bx != dig_x || cur.by != dig_y || cur.bz != dig_z) {
                            abort_digging();
                            if (cur.kind == RaycastResult::Kind::BLOCK && dig_delay_ticks == 0) {
                                start_digging_block(cur, *world, cfg.auto_tool);
                            } else if (cur.kind != RaycastResult::Kind::BLOCK) {
                                restore_autotool_slot();
                            }
                        } else {
                            const uint16_t bid = world->get_block_state(dig_x, dig_y, dig_z) >> 4;
                            if (bid == 0) {
                                abort_digging();
                            } else {
                                net_.send_packet(p47::build_animation());
                                ++swings_sent;
                                const float dmg = block_break_damage_per_tick(
                                    bid, inv.held_item(), physics.on_ground, physics.in_water,
                                    haste_amp, mining_fatigue_amp);
                                dig_progress += dmg;
                                if (dig_progress >= 1.0f) {
                                    net_.send_packet(p47::build_player_digging(2, dig_x, dig_y, dig_z, cur.face));
                                    ++block_digs_sent;
                                    predict_block_change(*world, dig_x, dig_y, dig_z, 0u);
                                    is_digging = false;
                                    dig_progress = 0.0f;
                                    dig_delay_ticks = 5;
                                    pending_block_cue = true;
                                }
                            }
                        }
                    }
                } else if (input.lmb_held && dig_delay_ticks == 0 && !is_using_item() && world &&
                           combat.can_left_click(cfg.hit_delay_fix)) {
                    const double reach_b = block_reach();
                    const double reach_e = entity_reach();
                    const RaycastResult cur = raycast_combat_d(
                        physics.pos_x, physics.pos_y + static_cast<double>(physics.eye_height()), physics.pos_z,
                        physics.yaw, physics.pitch, reach_b, reach_e, entity_id, *world, entities, 1.0);
                    if (cur.kind == RaycastResult::Kind::BLOCK) {
                        start_digging_block(cur, *world, cfg.auto_tool);
                    } else {
                        restore_autotool_slot();
                    }
                }
            }
            if (!is_digging && autotool_.active()) {
                if (!input.lmb_held || !world || is_using_item()) {
                    restore_autotool_slot();
                } else if (dig_delay_ticks > 0 || !lmb_fired_this_tick) {
                    const double reach_b = block_reach();
                    const double reach_e = entity_reach();
                    const RaycastResult cur = raycast_combat_d(
                        physics.pos_x, physics.pos_y + static_cast<double>(physics.eye_height()), physics.pos_z,
                        physics.yaw, physics.pitch, reach_b, reach_e, entity_id, *world, entities, 1.0);
                    if (cur.kind != RaycastResult::Kind::BLOCK) {
                        restore_autotool_slot();
                    }
                }
            }
            if (world && !pending_block_edits_.empty()) {
                for (auto it = pending_block_edits_.begin(); it != pending_block_edits_.end();) {
                    if (ticks_sent >= it->tick && (ticks_sent - it->tick) >= 16ULL) {
                        if (world->get_block_state(it->x, it->y, it->z) == it->pred_state) {
                            world->set_block_state(it->x, it->y, it->z, it->prev_state);
                        }
                        it = pending_block_edits_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }

            if (world) {
                PlayerInput phys_in = input;
                phys_in.using_item = is_using_item();
                physics.tick(phys_in, *world);
            }
            const MotionPacketOut mp = physics.build_walking_packet();
            p47::RawPacket move_batch[3];
            size_t move_batch_n = 0;
            if (mp.send_sprint_change) {
                move_batch[move_batch_n++] = p47::build_entity_action(entity_id, mp.sprint_state ? 3 : 4, 0);
            }
            if (mp.send_sneak_change) {
                move_batch[move_batch_n++] = p47::build_entity_action(entity_id, mp.sneak_state ? 0 : 1, 0);
            }
            switch (mp.motion_type) {
                case MotionPacketOut::POS_LOOK:
                    move_batch[move_batch_n++] = p47::build_pos_look(mp.x, mp.y, mp.z, mp.yaw, mp.pitch, mp.on_ground);
                    break;
                case MotionPacketOut::POSITION:
                    move_batch[move_batch_n++] = p47::build_position(mp.x, mp.y, mp.z, mp.on_ground);
                    break;
                case MotionPacketOut::LOOK:
                    move_batch[move_batch_n++] = p47::build_look(mp.yaw, mp.pitch, mp.on_ground);
                    break;
                case MotionPacketOut::FLYING:
                    move_batch[move_batch_n++] = p47::build_flying(mp.on_ground);
                    break;
                default:
                    break;
            }
            net_.send_packet_batch(move_batch, move_batch_n);
            entities.tick();
            std::vector<InventoryClickWire> scroller_clicks;
            inv.flush_item_scroller_tick(cfg, scroller_clicks);
            for (const auto& w : scroller_clicks) {
                net_.send_packet(p47::build_click_window(
                    w.window_id, w.slot, w.button, w.action_num, w.mode,
                    w.clicked_slot_wire.data(), w.clicked_slot_wire.size()));
                ++window_click_sent;
            }
            ++ticks_sent;
        }
    }
    if (catchup_ticks >= 3 && tick_accum_ns_ > kTickNs) {
        tick_accum_ns_ %= kTickNs;
    }
}

}  // namespace ss
