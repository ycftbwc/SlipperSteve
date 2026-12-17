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
}

void GameSession::sync_entity_hud_meta() {
    for (auto& [eid, ent] : entities.entities) {
        (void)eid;
        if (ent.kind != Entity::Kind::PLAYER) continue;
        if (ent.name.empty()) {
            ent.name = hud_state.lookup_player_name(ent.uuid);
        }
        if (!ent.name.empty()) {
            const uint32_t col = hud_state.team_color_for(ent.name);
            if (col != 0) ent.team_rgba = col;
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

void GameSession::select_hotbar_slot(uint8_t slot) {
    if (slot >= 9 || slot == inv.selected_hotbar) return;
    inv.selected_hotbar = slot;
    if (active_ && net_.stats().state == NetState::Play) {
        net_.send_packet(p47::build_held_item_change(static_cast<int16_t>(slot)));
    }
}

void GameSession::use_held_item() {
    if (!active_ || net_.stats().state != NetState::Play) return;
    const std::vector<uint8_t> held_wire = inv.held_item().encode_wire();
    net_.send_packet(p47::build_block_placement(
        -1, -1, -1, -1, held_wire.data(), held_wire.size(), 0, 0, 0));
}

void GameSession::drop_held_item(bool whole_stack) {
    if (!active_ || net_.stats().state != NetState::Play) return;
    net_.send_packet(p47::build_player_digging(whole_stack ? 3 : 4, 0, 0, 0, 0));
    ItemStack& held = inv.player_slots[36u + inv.selected_hotbar];
    if (!held.empty()) {
        if (whole_stack || held.count <= 1) held.clear();
        else held.count = static_cast<int8_t>(held.count - 1);
    }
}

void GameSession::open_player_inventory() {
    if (inv.any_window_open()) return;
    if (active_ && net_.stats().state == NetState::Play) {
        net_.send_packet(p47::build_client_status(2));
    }
    inv.open_player_inventory();
}

void GameSession::close_active_inventory() {
    if (!inv.any_window_open()) return;
    const uint8_t wid = inv.close_active_window();
    if (active_ && net_.stats().state == NetState::Play) {
        net_.send_packet(p47::build_close_window(wid));
    }
}

void GameSession::click_inventory_slot(int16_t slot, int8_t button, int8_t mode) {
    InventoryClickWire w{};
    if (!inv.click_slot(slot, button, mode, w)) return;
    if (active_ && net_.stats().state == NetState::Play) {
        net_.send_packet(p47::build_click_window(
            w.window_id, w.slot, w.button, w.action_num, w.mode,
            w.clicked_slot_wire.data(), w.clicked_slot_wire.size()));
        ++window_click_sent;
    }
}

RaycastResult GameSession::perform_left_click(uint64_t now_ns_val, const Config& cfg, const ChunkWorld& world) {
    combat.record_lmb(now_ns_val);
    if (!active_ || !has_spawned || net_.stats().state != NetState::Play) return {};
    if (!combat.can_left_click(cfg.hit_delay_fix)) return {};

    const Vec3 eye{
        static_cast<float>(physics.pos_x),
        static_cast<float>(physics.pos_y) + physics.eye_height(),
        static_cast<float>(physics.pos_z),
    };
    const double reach_b = (gamemode == 1) ? 5.0 : 4.5;
    const double reach_e = (gamemode == 1) ? 4.5 : 3.0;
    const RaycastResult hit = raycast_combat(
        eye, physics.yaw, physics.pitch, reach_b, reach_e, entity_id, world, entities);

    // Vanilla 1.8.9 order: ALWAYS emit C0A Animation BEFORE C02 UseEntity / C07 Digging
    net_.send_packet(p47::build_animation());
    ++swings_sent;

    if (hit.kind == RaycastResult::Kind::ENTITY) {
        net_.send_packet(p47::build_use_entity_attack(hit.entity_id));
        ++attacks_sent;
        if (physics.is_sprinting) {
            physics.motion_x *= 0.6;
            physics.motion_z *= 0.6;
            physics.is_sprinting = false;
        }
    } else if (hit.kind == RaycastResult::Kind::BLOCK) {
        net_.send_packet(p47::build_player_digging(0, hit.bx, hit.by, hit.bz, hit.face));
        const uint16_t bid = world.get_block_state(hit.bx, hit.by, hit.bz) >> 4;
        if (gamemode == 1 || bid == 31 || bid == 50 || bid == 171) {
            net_.send_packet(p47::build_player_digging(2, hit.bx, hit.by, hit.bz, hit.face));
        }
        ++block_digs_sent;
    } else {
        combat.on_miss(cfg.hit_delay_fix);
    }
    return hit;
}

RaycastResult GameSession::perform_right_click(uint64_t now_ns_val, const ChunkWorld& world) {
    combat.record_rmb(now_ns_val);
    if (!active_ || !has_spawned || net_.stats().state != NetState::Play) return {};

    const Vec3 eye{
        static_cast<float>(physics.pos_x),
        static_cast<float>(physics.pos_y) + physics.eye_height(),
        static_cast<float>(physics.pos_z),
    };
    const RaycastResult hit = raycast_combat(
        eye, physics.yaw, physics.pitch, 4.5, 3.0, entity_id, world, entities);

    if (hit.kind == RaycastResult::Kind::ENTITY) {
        net_.send_packet(p47::build_use_entity_interact(hit.entity_id));
    } else if (hit.kind == RaycastResult::Kind::BLOCK &&
               !inv.held_item().empty() && inv.held_item().id >= 1 && inv.held_item().id < 256) {
        const std::vector<uint8_t> hw = inv.held_item().encode_wire();
        const int8_t cx = static_cast<int8_t>(std::clamp(static_cast<int>(hit.hit_cx * 16.0f), 0, 15));
        const int8_t cy = static_cast<int8_t>(std::clamp(static_cast<int>(hit.hit_cy * 16.0f), 0, 15));
        const int8_t cz = static_cast<int8_t>(std::clamp(static_cast<int>(hit.hit_cz * 16.0f), 0, 15));
        net_.send_packet(p47::build_block_placement(
            hit.bx, hit.by, hit.bz, hit.face, hw.data(), hw.size(), cx, cy, cz));
        net_.send_packet(p47::build_animation());
        ++swings_sent;
        ++block_places_sent;
    } else {
        use_held_item();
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

void GameSession::handle_packet(const IncomingPacket& pkt, const Config& cfg) {
    ByteReader r(pkt.payload.data(), pkt.payload.size());
    switch (pkt.id) {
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
            gamemode = gm;
            dimension = dim;
            has_joined = true;
            has_spawned = false;
            ++join_count;
            physics.reset_spawn(0.0, 64.0, 0.0, 0.0f, 0.0f);
            physics.allow_flying = (gm == 1 || gm == 3);
            physics.is_flying = (gm == 3);
            inv.reset_all();
            entities.clear();
            combat.clear();
            hud_state.clear();
            pending_hurt_cue = false;
            if (on_world_reset_) on_world_reset_();

            net_.send_packet(p47::build_custom_payload_brand("vanilla"));
            const int8_t vd = static_cast<int8_t>(std::clamp(cfg.render_distance, 2, 16));
            net_.send_packet(p47::build_client_settings("en_US", vd, 0, true, 0x7Fu));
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
            gamemode = gm;
            has_spawned = false;
            ++respawn_count;
            physics.reset_spawn(0.0, 64.0, 0.0, 0.0f, 0.0f);
            physics.allow_flying = (gm == 1 || gm == 3);
            physics.is_flying = (gm == 3);
            inv.reset_all();
            entities.clear();
            combat.clear();
            hud_state.clear();
            pending_hurt_cue = false;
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
        case p47::kS_EntityProperties: {
            physics.apply_attributes_packet(pkt.payload.data(), pkt.payload.size(), entity_id);
            break;
        }
        case p47::kS_EntityEffect: {
            int32_t eid = 0, dur = 0;
            int8_t eff = 0, amp = 0;
            if (r.read_varint(eid) && eid == entity_id && r.read_i8(eff) &&
                r.read_i8(amp) && r.read_varint(dur)) {
                if (eff == 1) physics.speed_amp = amp;
                else if (eff == 2) physics.slowness_amp = amp;
                else if (eff == 8) physics.jump_boost_amp = amp;
            }
            break;
        }
        case p47::kS_RemoveEntityEffect: {
            int32_t eid = 0;
            int8_t eff = 0;
            if (r.read_varint(eid) && eid == entity_id && r.read_i8(eff)) {
                if (eff == 1) physics.speed_amp = -1;
                else if (eff == 2) physics.slowness_amp = -1;
                else if (eff == 8) physics.jump_boost_amp = -1;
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
            if (!accepted) {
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
                net_.send_packet(p47::build_resource_pack_status(hash, 2));
            }
            break;
        }
        case p47::kS_MapChunk:
        case p47::kS_MultiBlockChange:
        case p47::kS_BlockChange:
        case p47::kS_MapChunkBulk: {
            if (on_chunk_packet_) {
                on_chunk_packet_(pkt.id, pkt.payload.data(), pkt.payload.size());
            }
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
        case p47::kS_EntityStatus:
        case p47::kS_EntityEquipment:
        case p47::kS_EntityMetadata: {
            entities.handle_packet(pkt.id, pkt.payload.data(), pkt.payload.size());
            if (pkt.id == p47::kS_SpawnPlayer) sync_entity_hud_meta();
            break;
        }
        case p47::kS_PlayerListItem:
        case p47::kS_PlayerListHeaderFooter:
        case p47::kS_ScoreboardObjective:
        case p47::kS_UpdateScore:
        case p47::kS_DisplayScoreboard:
        case p47::kS_Teams:
        case p47::kS_Title: {
            hud_state.handle_packet(pkt.id, pkt.payload.data(), pkt.payload.size(), last_update_ns_);
            if (pkt.id == p47::kS_PlayerListItem || pkt.id == p47::kS_Teams) {
                sync_entity_hud_meta();
            }
            break;
        }
        default:
            break;
    }
}

void GameSession::update(uint64_t now_ns_val, const Config& cfg, const PlayerInput& input, const ChunkWorld* world) {
    if (!active_) return;
    last_update_ns_ = now_ns_val;

    net_.drain_incoming(rx_scratch_);
    for (const IncomingPacket& pkt : rx_scratch_) {
        handle_packet(pkt, cfg);
    }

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
    while (tick_accum_ns_ >= kTickNs) {
        tick_accum_ns_ -= kTickNs;
        if (has_spawned && net_.stats().state == NetState::Play) {
            entities.tick();
            combat.tick();
            if (world) {
                physics.tick(input, *world);
            }
            const MotionPacketOut mp = physics.build_walking_packet();
            if (mp.send_sprint_change) {
                net_.send_packet(p47::build_entity_action(entity_id, mp.sprint_state ? 3 : 4, 0));
            }
            if (mp.send_sneak_change) {
                net_.send_packet(p47::build_entity_action(entity_id, mp.sneak_state ? 0 : 1, 0));
            }
            switch (mp.motion_type) {
                case MotionPacketOut::POS_LOOK:
                    net_.send_packet(p47::build_pos_look(mp.x, mp.y, mp.z, mp.yaw, mp.pitch, mp.on_ground));
                    break;
                case MotionPacketOut::POSITION:
                    net_.send_packet(p47::build_position(mp.x, mp.y, mp.z, mp.on_ground));
                    break;
                case MotionPacketOut::LOOK:
                    net_.send_packet(p47::build_look(mp.yaw, mp.pitch, mp.on_ground));
                    break;
                case MotionPacketOut::FLYING:
                    net_.send_packet(p47::build_flying(mp.on_ground));
                    break;
                default:
                    break;
            }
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
}

}  // namespace ss
