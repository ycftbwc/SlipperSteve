#pragma once

#include "core/config.hpp"
#include "net/net_client.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace ss {

class GameSession {
public:
    using WorldResetFn = std::function<void()>;
    using ChunkPacketFn = std::function<void(int32_t id, const uint8_t* data, size_t size)>;

    void start(const Config& cfg);
    void stop();

    void set_world_callbacks(WorldResetFn on_reset, ChunkPacketFn on_chunk_pkt) {
        on_world_reset_ = std::move(on_reset);
        on_chunk_packet_ = std::move(on_chunk_pkt);
    }

    // Drains incoming packets and steps 20 TPS protocol tick heartbeat.
    void update(uint64_t now_ns_val, const Config& cfg);

    void send_chat(const std::string& msg);
    void request_tab_complete(const std::string& text);

    // Interactive chat UI state
    void open_chat(const std::string& initial_prefix = "");
    void close_chat();
    void handle_char_input(const char* utf8);
    void handle_backspace();
    void handle_enter();
    void handle_tab();

    bool is_active() const { return active_; }
    bool is_chat_open() const { return chat_open_; }
    const std::string& chat_input() const { return chat_input_; }
    const std::deque<std::string>& chat_log() const { return chat_log_; }
    NetStats net_stats() const { return net_.stats(); }

    bool has_joined = false;
    bool has_spawned = false;
    int32_t entity_id = 0;
    uint8_t gamemode = 0;
    int8_t dimension = 0;
    double pos_x = 0.0;
    double pos_y = 64.0;
    double pos_z = 0.0;
    float yaw = 0.0f;
    float pitch = 0.0f;
    bool on_ground = false;
    float health = 20.0f;
    int32_t food = 20;

    uint64_t join_count = 0;
    uint64_t respawn_count = 0;
    uint64_t poslook_count = 0;
    uint64_t chat_count = 0;
    uint64_t tx_confirm_count = 0;
    uint64_t ticks_sent = 0;

private:
    void handle_packet(const IncomingPacket& pkt, const Config& cfg);
    void push_chat_line(const std::string& line);

    NetClient net_;
    bool active_ = false;
    bool chat_open_ = false;
    std::string chat_input_;
    std::deque<std::string> chat_log_;
    std::vector<std::string> pending_auto_cmds_;
    size_t next_auto_cmd_ = 0;
    uint64_t spawn_time_ns_ = 0;
    uint64_t last_auto_cmd_ns_ = 0;

    uint64_t last_tick_update_ns_ = 0;
    uint64_t tick_accum_ns_ = 0;
    float prev_sent_yaw_ = 0.0f;
    float prev_sent_pitch_ = 0.0f;

    std::vector<IncomingPacket> rx_scratch_;
    std::vector<std::string> tab_matches_;

    WorldResetFn on_world_reset_;
    ChunkPacketFn on_chunk_packet_;
};

}  // namespace ss
