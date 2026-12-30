#pragma once

#include "core/config.hpp"
#include "game/combat.hpp"
#include "game/entities.hpp"
#include "game/hud_state.hpp"
#include "game/inventory.hpp"
#include "net/net_client.hpp"
#include "physics/player_physics.hpp"
#include "world/chunk_world.hpp"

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

    // Drains incoming packets, ticks 20 TPS physics, and emits exact C03..C06/C0B packets.
    bool has_incoming() const { return active_ && net_.has_incoming(); }
    void drain_rx_only(uint64_t now_ns_val, const Config& cfg);
    void update(uint64_t now_ns_val, const Config& cfg, const PlayerInput& input, ChunkWorld* world);

    void send_chat(const std::string& msg);
    void request_tab_complete(const std::string& text);

    void select_hotbar_slot(uint8_t slot);
    void use_held_item();
    void drop_held_item(bool whole_stack);
    void abort_digging();
    void release_use_item(bool send_packet);
    void open_player_inventory();
    void close_active_inventory();
    void click_inventory_slot(int16_t slot, int8_t button, int8_t mode);
    void queue_left_click(uint64_t now_ns_val);
    void queue_right_click(uint64_t now_ns_val);
    void queue_left_release();
    void queue_right_release();
    void clear_pending_clicks();
    RaycastResult perform_left_click(
        uint64_t now_ns_val, const Config& cfg, ChunkWorld& world,
        bool record_cps = true, double override_alpha = -1.0);
    RaycastResult perform_right_click(
        uint64_t now_ns_val, ChunkWorld& world,
        bool record_cps = true, double override_alpha = -1.0);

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
    uint64_t chat_version() const { return chat_version_; }
    NetStats net_stats() const { return net_.stats(); }
    NetState net_state() const { return net_.state(); }
    int32_t net_tcp_rtt_ms() const { return net_.tcp_rtt_ms(); }
    /// PlayerControllerMP.getBlockReachDistance and EntityRenderer.getMouseOver
    double block_reach() const { return (gamemode == 1) ? 5.0 : 4.5; }
    double entity_reach() const { return (gamemode == 1) ? 6.0 : 3.0; }

    double tick_alpha() const {
        const double a = static_cast<double>(tick_accum_ns_) / 50000000.0;
        return (a < 0.0) ? 0.0 : (a > 1.0 ? 1.0 : a);
    }
    Vec3 interpolated_eye(double alpha) const;
    void interpolated_eye_d(double alpha, double& ex, double& ey, double& ez) const;
    bool is_using_item() const { return active_use_kind != ItemUseKind::NONE; }
    bool consume_hurt_cue() {
        const bool v = pending_hurt_cue;
        pending_hurt_cue = false;
        return v;
    }
    bool consume_block_cue() {
        const bool v = pending_block_cue;
        pending_block_cue = false;
        return v;
    }
    bool consume_hit_cue() {
        const bool v = pending_hit_cue;
        pending_hit_cue = false;
        return v;
    }
    bool consume_crit_cue() {
        const bool v = pending_crit_cue;
        pending_crit_cue = false;
        return v;
    }

    bool has_joined = false;
    bool has_spawned = false;
    int32_t entity_id = 0;
    uint8_t gamemode = 0;
    int8_t dimension = 0;
    float health = 20.0f;
    int32_t food = 20;
    bool pending_hurt_cue = false;
    bool pending_block_cue = false;
    bool pending_hit_cue = false;
    bool pending_crit_cue = false;
    int haste_amp = -1;
    int mining_fatigue_amp = -1;

    bool is_digging = false;
    int32_t dig_x = 0;
    int32_t dig_y = 0;
    int32_t dig_z = 0;
    int8_t dig_face = 1;
    float dig_progress = 0.0f;
    int dig_delay_ticks = 0;

    ItemUseKind active_use_kind = ItemUseKind::NONE;
    int16_t active_use_item_id = -1;
    int item_use_ticks = 0;
    int item_use_max_ticks = 0;
    int right_click_delay_ticks = 0;

    PlayerPhysics physics;
    InventoryState inv;
    EntityManager entities;
    CombatTracker combat;
    HudState hud_state;

    uint64_t join_count = 0;
    uint64_t respawn_count = 0;
    uint64_t poslook_count = 0;
    uint64_t setback_count = 0;  // S08 packets received AFTER initial spawn sequence
    uint64_t chat_count = 0;
    uint64_t tx_confirm_count = 0;
    uint64_t open_window_count = 0;
    uint64_t close_window_count = 0;
    uint64_t set_slot_count = 0;
    uint64_t window_items_count = 0;
    uint64_t window_click_sent = 0;
    uint64_t attacks_sent = 0;
    uint64_t swings_sent = 0;
    uint64_t block_digs_sent = 0;
    uint64_t block_places_sent = 0;
    uint64_t ticks_sent = 0;

private:
    struct PendingClick {
        uint64_t time_ns = 0;
        double alpha = 1.0;
    };

    void handle_packet(int32_t pkt_id, const uint8_t* payload, size_t payload_len, const Config& cfg);
    void push_chat_line(const std::string& line);
    void sync_entity_hud_meta();
    void select_hotbar_slot_impl(uint8_t slot);
    void restore_autotool_slot();
    bool start_digging_block(const RaycastResult& hit, ChunkWorld& world, bool auto_tool = false);
    void predict_block_change(ChunkWorld& world, int32_t x, int32_t y, int32_t z, uint16_t new_state);
    void reconcile_block_packet(int32_t id, const uint8_t* data, size_t size);
    RaycastResult perform_left_click_impl(
        uint64_t now_ns_val, const Config& cfg, ChunkWorld& world,
        bool record_cps, double override_alpha,
        double snap_alpha, bool has_snap, bool defer_abort_dig);

    struct PendingBlockEdit {
        int32_t x = 0;
        int32_t y = 0;
        int32_t z = 0;
        uint16_t prev_state = 0;
        uint16_t pred_state = 0;
        uint64_t tick = 0;
    };

    NetClient net_;
    bool active_ = false;
    bool chat_open_ = false;
    std::string chat_input_;
    std::deque<std::string> chat_log_;
    uint64_t chat_version_ = 1;
    std::vector<std::string> pending_auto_cmds_;
    size_t next_auto_cmd_ = 0;
    uint64_t spawn_time_ns_ = 0;
    uint64_t last_auto_cmd_ns_ = 0;
    uint64_t last_update_ns_ = 0;

    uint64_t last_tick_update_ns_ = 0;
    uint64_t tick_accum_ns_ = 0;
    std::deque<PendingClick> pending_lmb_clicks_;
    int pending_rmb_clicks_ = 0;
    bool pending_lmb_release_ = false;
    bool pending_rmb_release_ = false;
    AutoToolState autotool_;
    std::vector<PendingBlockEdit> pending_block_edits_;

    RxBatch rx_scratch_;
    std::vector<std::string> tab_matches_;

    WorldResetFn on_world_reset_;
    ChunkPacketFn on_chunk_packet_;
};

}  // namespace ss
