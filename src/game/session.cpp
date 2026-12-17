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
    ticks_sent = 0;
    chat_log_.clear();
    pending_auto_cmds_ = cfg.auto_cmds;
    next_auto_cmd_ = 0;
    spawn_time_ns_ = 0;
    last_auto_cmd_ns_ = 0;
    last_tick_update_ns_ = 0;
    tick_accum_ns_ = 0;
    physics.reset_spawn(0.0, 64.0, 0.0, 0.0f, 0.0f);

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

void GameSession::send_chat(const std::string& msg) {
    if (!active_ || msg.empty()) return;
    net_.send_packet(p47::build_chat(msg));
    std::printf("[chat ->] %s\n", msg.c_str());
}

void GameSession::request_tab_complete(const std::string& text) {
    if (!active_) return;
    net_.send_packet(p47::build_tab_complete(text));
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
            if (pos == 2) return;
            const std::string parsed = parse_chat_component(raw);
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
        default:
            break;
    }
}

void GameSession::update(uint64_t now_ns_val, const Config& cfg, const PlayerInput& input, const ChunkWorld* world) {
    if (!active_) return;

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
            ++ticks_sent;
        }
    }
}

}  // namespace ss
