#include "audio/sound_cues.hpp"
#include "bench/arena_scene.hpp"
#include "core/bench.hpp"
#include "core/clock.hpp"
#include "core/config.hpp"
#include "core/types.hpp"
#include "game/server_list.hpp"
#include "game/session.hpp"
#include "platform/wayland_window.hpp"
#include "render/entity_renderer.hpp"
#include "render/frustum.hpp"
#include "render/gl_loader.hpp"
#include "render/hud_renderer.hpp"
#include "render/item_atlas.hpp"
#include "render/world_renderer.hpp"
#include "world/block_palette.hpp"
#include "world/chunk_mesher.hpp"
#include "world/chunk_world.hpp"

#include <linux/input-event-codes.h>
#include <sys/prctl.h>
#include <sys/resource.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <thread>
#include <vector>

namespace {

volatile sig_atomic_t g_stop_requested = 0;

void handle_stop_signal(int) {
    g_stop_requested = 1;
}

constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;

struct UiSlotRect {
    int16_t window_slot = -1;
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};

int evdev_digit_hotbar(uint32_t code) {
    if (code >= KEY_1 && code <= KEY_9) return static_cast<int>(code - KEY_1);
    return -1;
}

void build_inventory_layout(const ss::InventoryState& inv, uint32_t win_w, uint32_t win_h,
                            std::vector<UiSlotRect>& out,
                            float& panel_x, float& panel_y, float& panel_w, float& panel_h) {
    out.clear();
    constexpr float kSlot = 38.0f;
    constexpr float kGap = 4.0f;
    constexpr float kStep = kSlot + kGap;
    constexpr float kPad = 12.0f;
    constexpr float kHeaderH = 22.0f;

    const int container_rows = (inv.container_window_id != 0)
        ? std::max(1, (static_cast<int>(inv.container_slot_count) + 8) / 9)
        : 2;
    const float sec_gap = 10.0f;
    panel_w = kPad * 2.0f + 9.0f * kSlot + 8.0f * kGap;
    panel_h = kPad * 2.0f + kHeaderH +
              static_cast<float>(container_rows) * kStep + sec_gap +
              3.0f * kStep + sec_gap + kSlot;
    panel_x = std::floor((static_cast<float>(win_w) - panel_w) * 0.5f);
    panel_y = std::floor((static_cast<float>(win_h) - panel_h) * 0.5f);

    float y = panel_y + kPad + kHeaderH;
    const float x0 = panel_x + kPad;

    if (inv.container_window_id != 0) {
        const int cs = static_cast<int>(inv.container_slot_count);
        for (int i = 0; i < cs; ++i) {
            const int r = i / 9;
            const int c = i % 9;
            out.push_back({static_cast<int16_t>(i), x0 + c * kStep, y + r * kStep, kSlot, kSlot});
        }
        y += static_cast<float>(container_rows) * kStep + sec_gap;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 9; ++c) {
                const int16_t slot = static_cast<int16_t>(cs + r * 9 + c);
                out.push_back({slot, x0 + c * kStep, y + r * kStep, kSlot, kSlot});
            }
        }
        y += 3.0f * kStep + sec_gap;
        for (int c = 0; c < 9; ++c) {
            out.push_back({static_cast<int16_t>(cs + 27 + c), x0 + c * kStep, y, kSlot, kSlot});
        }
    } else {
        // Armor (5..8) as 2x2 on left, 2x2 Craft (1..4) + Output (0) on right
        for (int a = 0; a < 4; ++a) {
            out.push_back({static_cast<int16_t>(5 + a), x0 + (a % 2) * kStep, y + (a / 2) * kStep, kSlot, kSlot});
        }
        out.push_back({1, x0 + 5 * kStep, y, kSlot, kSlot});
        out.push_back({2, x0 + 6 * kStep, y, kSlot, kSlot});
        out.push_back({3, x0 + 5 * kStep, y + kStep, kSlot, kSlot});
        out.push_back({4, x0 + 6 * kStep, y + kStep, kSlot, kSlot});
        out.push_back({0, x0 + 8 * kStep, y + 0.5f * kStep, kSlot, kSlot});
        y += 2.0f * kStep + sec_gap;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 9; ++c) {
                out.push_back({static_cast<int16_t>(9 + r * 9 + c), x0 + c * kStep, y + r * kStep, kSlot, kSlot});
            }
        }
        y += 3.0f * kStep + sec_gap;
        for (int c = 0; c < 9; ++c) {
            out.push_back({static_cast<int16_t>(36 + c), x0 + c * kStep, y, kSlot, kSlot});
        }
    }
}

int16_t hit_test_slot(const std::vector<UiSlotRect>& rects, float mx, float my) {
    for (const UiSlotRect& r : rects) {
        if (mx >= r.x && mx <= r.x + r.w && my >= r.y && my <= r.y + r.h) {
            return r.window_slot;
        }
    }
    return -1;
}

// The single color that blends like `bottom` followed by `top` (alpha in the high byte)
constexpr uint32_t mix_over(uint32_t top, uint32_t bottom) {
    const float at = static_cast<float>(top >> 24) / 255.0f;
    const float ab = static_cast<float>(bottom >> 24) / 255.0f;
    const float a = at + ab * (1.0f - at);
    uint32_t out = static_cast<uint32_t>(a * 255.0f + 0.5f) << 24;
    for (int k = 0; k < 24; k += 8) {
        const float ct = static_cast<float>((top >> k) & 0xFFu);
        const float cb = static_cast<float>((bottom >> k) & 0xFFu);
        out |= static_cast<uint32_t>((ct * at + cb * ab * (1.0f - at)) / a + 0.5f) << k;
    }
    return out;
}

uint32_t argb_to_abgr(uint32_t c) {
    return (c & 0xFF00FF00u) | ((c & 0xFFu) << 16) | ((c >> 16) & 0xFFu);
}

void draw_item_tile(
    ss::HudRenderer& hud, const ss::ItemTextureAtlas& atlas,
    float x, float y, float sz, const ss::ItemStack& st) {
    if (st.empty()) return;
    const ss::IconUV uv = atlas.lookup(st.id, st.damage);
    uint32_t tint = 0xFFFFFFFFu;
    if (uv.tint_fallback) {
        const ss::ItemMeta meta = ss::item_meta_for(st.id, st.damage);
        tint = argb_to_abgr((meta.rgba & 0x00FFFFFFu) | 0xFF000000u);
    }
    hud.push_textured_rect(x + 3.0f, y + 3.0f, sz - 6.0f, sz - 6.0f, uv.u0, uv.v0, uv.u1, uv.v1, tint);
    if (st.count > 1) {
        char cb[8];
        std::snprintf(cb, sizeof(cb), "%d", static_cast<int>(st.count));
        const float tx = x + sz - 3.0f - static_cast<float>(std::strlen(cb)) * 8.0f;
        hud.push_text_shadowed(tx, y + sz - 11.0f, 0xFF88FFFFu, cb);
    }
}

void wrap_chat_lines(
    const std::deque<std::string>& log, size_t max_cols, size_t max_rows,
    std::vector<std::string>& out) {
    out.clear();
    if (max_cols < 8u || log.empty()) return;
    for (const std::string& line : log) {
        if (line.empty()) continue;
        size_t pos = 0;
        while (pos < line.size()) {
            const size_t rem = line.size() - pos;
            if (rem <= max_cols) {
                out.push_back(line.substr(pos));
                break;
            }
            size_t cut = max_cols;
            const size_t sp = line.rfind(' ', pos + max_cols);
            if (sp != std::string::npos && sp > pos + max_cols / 3u) {
                cut = sp - pos;
            }
            out.push_back(line.substr(pos, cut));
            pos += cut;
            while (pos < line.size() && line[pos] == ' ') ++pos;
        }
    }
    if (out.size() > max_rows) {
        out.erase(out.begin(), out.begin() + static_cast<ptrdiff_t>(out.size() - max_rows));
    }
}

const char* mc_cardinal_dir(float yaw_deg) {
    float y = std::fmod(yaw_deg, 360.0f);
    if (y < 0.0f) y += 360.0f;
    static constexpr const char* kDirs[8] = {"S", "SW", "W", "NW", "N", "NE", "E", "SE"};
    return kDirs[static_cast<int>((y + 22.5f) / 45.0f) & 7];
}

int armor_points_for_id(int16_t id) {
    switch (id) {
        case 298: case 301: case 305: case 317: return 1;
        case 300: case 302: case 306: case 309: case 314: return 2;
        case 299: case 313: case 310: case 316: return 3;
        case 304: return 4;
        case 303: case 308: case 315: return 5;
        case 307: case 312: return 6;
        case 311: return 8;
        default: return 0;
    }
}

int total_armor_points(const ss::InventoryState& inv) {
    int pts = 0;
    for (int s = 5; s <= 8; ++s) {
        pts += armor_points_for_id(inv.player_slots[static_cast<size_t>(s)].id);
    }
    return std::min(20, pts);
}

void draw_key_box(ss::HudRenderer& hud, float x, float y, float w, float h, bool down, std::string_view label) {
    hud.push_rect(x, y, w, h, down ? 0xDDFFFFFFu : 0x88141414u);
    const float tx = x + std::floor((w - static_cast<float>(label.size()) * 8.0f) * 0.5f);
    const float ty = y + std::floor((h - 8.0f) * 0.5f);
    hud.push_text(tx, ty, 1.0f, down ? 0xFF111111u : 0xFFEEEEEEu, label);
}

}  // namespace

int main(int argc, char** argv) {
    const uint64_t t_launch_start = ss::now_ns();
#ifdef PR_SET_TIMERSLACK
    prctl(PR_SET_TIMERSLACK, 1L, 0L, 0L, 0L);
#endif
    setpriority(PRIO_PROCESS, 0, -5);

    ss::Config cfg;
    const ss::CliParseStatus cli_st = ss::parse_cli(argc, argv, cfg);
    if (cli_st == ss::CliParseStatus::Help) {
        return 0;
    }
    if (cli_st == ss::CliParseStatus::Error) {
        return 1;
    }
    if (cfg.output_mode.list_only) {
        return ss::WaylandWindow::list_output_modes() ? 0 : 1;
    }
    std::signal(SIGINT, handle_stop_signal);
    std::signal(SIGTERM, handle_stop_signal);

    const bool streaming_mode = (!cfg.connect_host.empty() || cfg.start_menu);
    const bool offline_bench = cfg.benchmark && !streaming_mode;
    bool online_mode = !cfg.connect_host.empty() && !cfg.start_menu;
    ss::GameSession session;
    struct SessionStopGuard {
        ss::GameSession& s;
        ~SessionStopGuard() { s.stop(); }
    } session_guard{session};
    if (online_mode) {
        session.start(cfg);
    }
    ss::ArenaBuildResult arena;
    ss::BlockPalette palette;
    ss::ItemTextureAtlas item_atlas;
    if (streaming_mode) {
        palette.load_from_local_packs(cfg.pack_dir, cfg.jar_path, cfg.remove_ground_foliage);
        item_atlas.load(cfg.pack_dir, cfg.jar_path);
    } else {
        arena = ss::build_pvp_arena(cfg.render_distance);
        item_atlas.init_fallbacks();
    }

    std::vector<ss::ServerEntry> servers;
    const bool servers_dat_ok = ss::load_servers_dat(cfg.servers_dat_path, servers);
    const size_t servers_dat_count = servers.size();
    if (servers.empty()) {
        servers.push_back({"Local Mock 1.8.9", "127.0.0.1", 25565});
    }
    int initial_switcher_sel = 0;
    if (cfg.start_menu && !cfg.connect_host.empty()) {
        bool found_entry = false;
        for (size_t si = 0; si < servers.size(); ++si) {
            if (servers[si].host == cfg.connect_host && servers[si].port == cfg.connect_port) {
                initial_switcher_sel = static_cast<int>(si);
                found_entry = true;
                break;
            }
        }
        if (!found_entry) {
            servers.insert(servers.begin(), ss::ServerEntry{cfg.connect_host, cfg.connect_host, cfg.connect_port});
            initial_switcher_sel = 0;
        }
    }

    std::atomic<bool> dns_prewarm_stop{false};
    std::thread dns_prewarm_thread;
    struct DnsPrewarmGuard {
        std::atomic<bool>& stop;
        std::thread& th;
        ~DnsPrewarmGuard() {
            stop.store(true, std::memory_order_release);
            if (th.joinable()) th.join();
        }
    } dns_prewarm_guard{dns_prewarm_stop, dns_prewarm_thread};
    if (cfg.start_menu && !servers.empty()) {
        std::vector<std::string> hosts;
        hosts.reserve(servers.size());
        for (const auto& se : servers) hosts.push_back(se.host);
        dns_prewarm_thread = std::thread([hosts = std::move(hosts), &dns_prewarm_stop]() {
            ss::NetClient::prewarm_dns(hosts, dns_prewarm_stop);
        });
    }

    ss::WaylandWindow window;
    if (!window.create(cfg)) {
        return 1;
    }
    if (!ss::gl::load_all()) {
        return 1;
    }

    const uint32_t max_sections = streaming_mode
        ? 16384u
        : std::max<uint32_t>(64u, static_cast<uint32_t>(arena.sections.size()) + 64u);
    const float fbo_scale = window.viewport_scaling_active() ? 1.0f : cfg.render_scale;
    ss::WorldRenderer renderer;
    if (!renderer.init(window.width(), window.height(), fbo_scale, max_sections,
                       streaming_mode, cfg.effective_max_in_flight())) {
        return 1;
    }

    ss::HudRenderer hud;
    if (!hud.init()) {
        return 1;
    }
    hud.upload_item_atlas(item_atlas.pixels.data());

    ss::EntityRenderer entity_renderer;
    if (streaming_mode && !entity_renderer.init()) {
        return 1;
    }

    ss::SoundCueEngine audio;
    const bool audio_ready = !offline_bench && audio.init(cfg.enable_audio);

    uint64_t static_quads = arena.quads.size();
    if (!streaming_mode) {
        renderer.upload_static_world(arena.quads, arena.sections);
        std::vector<ss::PackedQuad>().swap(arena.quads);
        std::vector<ss::SectionMeshInfo>().swap(arena.sections);
    }

    const char* gl_vendor = reinterpret_cast<const char*>(ss::gl::glGetString(GL_VENDOR));
    const char* gl_renderer = reinterpret_cast<const char*>(ss::gl::glGetString(GL_RENDERER));
    const char* gl_version = reinterpret_cast<const char*>(ss::gl::glGetString(GL_VERSION));

    auto build_view_proj = [&](const ss::Vec3& eye, float yaw_deg, float pitch_deg) -> ss::Mat4 {
        const float aspect = static_cast<float>(window.width()) /
                             static_cast<float>(std::max(1u, window.height()));
        const ss::Mat4 proj = ss::mat4_perspective_reversed_z(
            cfg.fov_deg * kDegToRad, aspect, 0.05f, 2048.0f);
        const ss::Mat4 view = ss::mat4_look_mc(eye, yaw_deg, pitch_deg);
        return ss::mat4_mul(proj, view);
    };

    auto eval_bench_camera = [&](double t_sec, ss::Vec3& eye, float& yaw_deg, float& pitch_deg) {
        const double ang = t_sec * 0.65;
        const float radius = 42.0f + 8.0f * static_cast<float>(std::sin(t_sec * 0.9));
        eye = {
            static_cast<float>(std::cos(ang)) * radius,
            73.5f + 5.0f * static_cast<float>(std::sin(t_sec * 1.1)),
            static_cast<float>(std::sin(ang)) * radius,
        };
        const ss::Vec3 dir = ss::normalize(ss::Vec3{-eye.x, 66.0f - eye.y, -eye.z});
        yaw_deg = std::atan2(-dir.x, dir.z) / kDegToRad;
        pitch_deg = -std::asin(std::clamp(dir.y, -0.999f, 0.999f)) / kDegToRad;
    };

    ss::ChunkWorld world;
    ss::ChunkMesherPool mesher;
    std::vector<ss::ChunkWorld::DirtySnapshot> dirty_snaps;
    std::vector<ss::CompletedMesh> done_meshes;
    bool switcher_open = cfg.start_menu;
    int switcher_sel = initial_switcher_sel;
    bool prev_spawned = false;
    uint64_t prev_join_count = 0;
    uint64_t prev_respawn_count = 0;
    uint8_t prev_container_wid = 0;
    bool prev_suppress_world_input = switcher_open;

    if (streaming_mode) {
        mesher.start(&palette, 2);
        session.set_world_callbacks(
            [&]() {
                mesher.clear_queues();
                world.clear();
                renderer.clear_sections();
            },
            [&](int32_t id, const uint8_t* data, size_t size) {
                world.handle_packet(id, data, size);
            });
        if (online_mode) {
            session.drain_rx_only(ss::now_ns(), cfg);
        }
    }

    auto connect_to_server = [&](const std::string& host, uint16_t port) {
        cfg.connect_host = host;
        cfg.connect_port = port;
        online_mode = true;
        switcher_open = false;
        prev_spawned = false;
        window.set_ui_open(false);
        window.set_chat_open(false);
        window.request_auto_lock();
        mesher.clear_queues();
        world.clear();
        renderer.clear_sections();
        session.start(cfg);
        std::printf("[menu] Switching server -> %s:%u\n", host.c_str(), port);
    };

    ss::Vec3 eye{0.0f, 70.0f, -28.0f};
    float yaw_deg = 0.0f;
    float pitch_deg = 10.0f;
    if (offline_bench) {
        eval_bench_camera(0.0, eye, yaw_deg, pitch_deg);
    }

    renderer.set_sky_reuse(cfg.sky_reuse);
    renderer.set_verify_sky(cfg.verify_sky);
    renderer.set_color_bits(window.color_bits());
    renderer.set_simple_terrain_distance(static_cast<float>(cfg.simple_terrain));
    renderer.set_view_reuse(cfg.view_reuse);
    renderer.render_frame(eye, build_view_proj(eye, yaw_deg, pitch_deg), cfg.occlusion_culling);
    window.swap_buffers();
    const double launch_ms = static_cast<double>(ss::now_ns() - t_launch_start) * 1e-6;

    if (!cfg.json_output) {
        std::printf(
            "SlipperSteve M7 | user=%s | %ux%u (scale=%.2f) | fullscreen=%d vsync=%d tearing=%d (active=%d) occ=%d | servers_dat=%zu audio=%d\n"
            "GL: %s | %s | %s\n",
            cfg.username.c_str(), window.width(), window.height(), cfg.render_scale,
            cfg.fullscreen ? 1 : 0, cfg.vsync ? 1 : 0, cfg.tearing ? 1 : 0,
            window.is_tearing_active() ? 1 : 0, cfg.occlusion_culling ? 1 : 0, servers_dat_count, audio_ready ? 1 : 0,
            gl_vendor ? gl_vendor : "?", gl_renderer ? gl_renderer : "?", gl_version ? gl_version : "?");
        if (online_mode) {
            std::printf("Connecting to %s:%u | pack_textures=%u item_icons=%u | launch=%.2f ms\n",
                        cfg.connect_host.c_str(), cfg.connect_port,
                        palette.loaded_pack_textures, item_atlas.loaded_pack_icons, launch_ms);
        } else if (streaming_mode) {
            std::printf("Server Switcher ready (%zu entries) | pack_textures=%u item_icons=%u | launch=%.2f ms\n",
                        servers.size(), palette.loaded_pack_textures, item_atlas.loaded_pack_icons, launch_ms);
        } else {
            std::printf(
                "World: chunks=%d (%u non-empty sections, %llu greedy quads, meshed in %.2f ms) | launch=%.2f ms\n",
                cfg.render_distance, renderer.total_sections(),
                static_cast<unsigned long long>(static_quads), arena.mesh_time_ms, launch_ms);
        }
    }

    ss::BenchRecorder bench;
    if (cfg.benchmark || cfg.auto_quit_seconds > 0.0) {
        bench.reserve(250000);
    }

    const uint64_t t_loop_start = ss::now_ns();
    const uint64_t warmup_ns = static_cast<uint64_t>(cfg.bench_warmup_seconds * 1e9);
    const uint64_t bench_ns = static_cast<uint64_t>(cfg.bench_seconds * 1e9);
    const uint64_t auto_quit_ns = static_cast<uint64_t>(cfg.auto_quit_seconds * 1e9);

    uint64_t t_prev = t_loop_start;
    uint64_t t_last_report = t_loop_start;
    uint64_t report_frames = 0;
    double live_fps = 0.0;

    char cached_info_line[256]{};
    float cached_info_w = 0.0f;
    int cached_fps_i = -1;
    int cached_gpu_c = -1;
    uint32_t cached_vis = UINT32_MAX;
    int32_t cached_ping = -999999;
    int cached_lmb_cps = -1;
    int cached_rmb_cps = -1;
    size_t cached_chunks = static_cast<size_t>(-1);
    uint64_t cached_quads = UINT64_MAX;
    bool cached_online = false;
    bool cached_pvp_hud = false;
    std::string cached_status_text;
    double live_gpu_ms = 0.0;
    uint32_t last_draw_calls = 0;
    std::vector<ss::KeyEvent> key_events;
    std::vector<ss::MouseEvent> mouse_events;
    std::vector<UiSlotRect> ui_slots;
    std::vector<std::string> wrapped_chat;
    uint64_t cached_chat_ver = 0;
    size_t cached_chat_cols = 0;
    std::string cached_sb_title;
    std::vector<ss::SidebarLine> cached_sb_lines;
    uint64_t cached_sb_ver = 0;
    int32_t cached_tab_ping = -1;
    uint64_t cached_tab_ver = 0;
    int exit_code = 0;

    const bool allow_dynamic_fps =
        cfg.dynamic_fps && !cfg.benchmark && cfg.auto_quit_seconds <= 0.0 &&
        cfg.auto_walk_seconds <= 0.0 && !cfg.auto_menu_test && !cfg.auto_combat_test;

    bool toggle_sprint = cfg.always_sprint;
    bool scoreboard_visible = cfg.show_scoreboard;
    ss::PlayerInput live_input{};
    double mouse_rem_x = 0.0;
    double mouse_rem_y = 0.0;
    uint64_t hit_flash_until_ns = 0;
    uint64_t hurt_flash_until_ns = 0;
    uint64_t auto_walk_start_ns = 0;
    const uint64_t auto_walk_ns = static_cast<uint64_t>(cfg.auto_walk_seconds * 1e9);
    int auto_menu_stage = 0;
    int auto_combat_stage = 0;
    uint64_t t_prev_frame_end = t_loop_start;
    uint64_t ewma_work_ns = 1500000ULL;
    ss::RaycastResult cached_hover_hit{};
    uint64_t last_hover_ns = 0;
    uint64_t last_hover_edit_ver = UINT64_MAX;
    uint64_t last_hover_tick = UINT64_MAX;
    float last_hover_yaw = 1e9f;
    float last_hover_pitch = 1e9f;

    while (!window.should_close() && !g_stop_requested) {
        const uint64_t t_frame_start = ss::now_ns();
        const double dt_s = static_cast<double>(t_frame_start - t_prev) * 1e-9;
        t_prev = t_frame_start;

        // Wait on ring-slot N-2 BEFORE polling input so input->packet->photon is freshest
        if (online_mode) {
            struct WaitSliceCtx {
                ss::GameSession* session;
                const ss::Config* cfg;
            } wctx{&session, &cfg};
            renderer.wait_next_frame_slot(
                [](void* p) {
                    auto* c = static_cast<WaitSliceCtx*>(p);
                    if (c->session->has_incoming()) {
                        c->session->drain_rx_only(ss::now_ns(), *c->cfg);
                    }
                },
                &wctx);
        } else {
            renderer.wait_next_frame_slot();
        }
        // Acquires the back buffer, so any wait for one happens before input is sampled
        renderer.set_backbuffer_age(window.backbuffer_age());
        window.poll_events();
        const uint64_t t_input_now = ss::now_ns();
        renderer.resize(window.width(), window.height());

        if (cfg.auto_quit_seconds > 0.0 && (t_frame_start - t_loop_start) >= auto_quit_ns) {
            break;
        }

        if (offline_bench) {
            const uint64_t since_start = t_frame_start - t_loop_start;
            if (since_start >= warmup_ns + bench_ns) {
                break;
            }
            eval_bench_camera(static_cast<double>(since_start) * 1e-9, eye, yaw_deg, pitch_deg);
        } else {
            window.consume_key_events(key_events);
            window.consume_mouse_events(mouse_events);
            const int scroll_steps = window.consume_scroll_steps();
            const float mx = window.cursor_x();
            const float my = window.cursor_y();
            const bool shift_down = window.is_key_down(KEY_LEFTSHIFT) || window.is_key_down(KEY_RIGHTSHIFT);
            const bool ctrl_down = window.is_key_down(KEY_LEFTCTRL) || window.is_key_down(KEY_RIGHTCTRL);

            float inv_px = 0.0f, inv_py = 0.0f, inv_pw = 0.0f, inv_ph = 0.0f;
            if (online_mode && session.inv.any_window_open()) {
                build_inventory_layout(session.inv, window.width(), window.height(),
                                       ui_slots, inv_px, inv_py, inv_pw, inv_ph);
            } else {
                ui_slots.clear();
            }
            const int16_t hovered_slot = ui_slots.empty() ? -1 : hit_test_slot(ui_slots, mx, my);

            for (const ss::KeyEvent& ev : key_events) {
                if (!ev.pressed) continue;

                if (switcher_open) {
                    if (ev.evdev_code == KEY_ESC || ev.evdev_code == KEY_F6) {
                        if (online_mode) switcher_open = false;
                        else if (ev.evdev_code == KEY_ESC) window.request_close();
                    } else if (ev.evdev_code == KEY_UP && !servers.empty()) {
                        switcher_sel = (switcher_sel + static_cast<int>(servers.size()) - 1) % static_cast<int>(servers.size());
                    } else if (ev.evdev_code == KEY_DOWN && !servers.empty()) {
                        switcher_sel = (switcher_sel + 1) % static_cast<int>(servers.size());
                    } else if (ev.evdev_code == KEY_ENTER && !servers.empty()) {
                        const auto& se = servers[static_cast<size_t>(switcher_sel)];
                        connect_to_server(se.host, se.port);
                    } else {
                        const int d = evdev_digit_hotbar(ev.evdev_code);
                        if (d >= 0 && static_cast<size_t>(d) < servers.size()) {
                            const auto& se = servers[static_cast<size_t>(d)];
                            connect_to_server(se.host, se.port);
                        }
                    }
                    continue;
                }

                if (online_mode && session.is_chat_open()) {
                    if (ev.evdev_code == KEY_ESC) {
                        session.close_chat();
                        window.set_chat_open(false);
                    } else if (ev.evdev_code == KEY_ENTER) {
                        session.handle_enter();
                        window.set_chat_open(false);
                    } else if (ev.evdev_code == KEY_BACKSPACE) {
                        session.handle_backspace();
                    } else if (ev.evdev_code == KEY_TAB) {
                        session.handle_tab();
                    } else {
                        session.handle_char_input(ev.utf8);
                    }
                    continue;
                }

                if (online_mode && session.inv.any_window_open()) {
                    if (ev.evdev_code == KEY_ESC || ev.evdev_code == KEY_E) {
                        session.close_active_inventory();
                    } else if (ev.evdev_code == KEY_F6) {
                        session.close_active_inventory();
                        switcher_open = true;
                    } else if (hovered_slot >= 0) {
                        const int d = evdev_digit_hotbar(ev.evdev_code);
                        if (d >= 0) {
                            session.click_inventory_slot(hovered_slot, static_cast<int8_t>(d), 2);
                        } else if (ev.evdev_code == KEY_Q) {
                            session.click_inventory_slot(hovered_slot, ctrl_down ? 1 : 0, 4);
                        }
                    }
                    continue;
                }

                if (ev.evdev_code == KEY_F6 && streaming_mode) {
                    switcher_open = !switcher_open;
                    if (switcher_open) window.unlock_pointer();
                    continue;
                }

                if (online_mode) {
                    if (ev.evdev_code == KEY_T) {
                        session.open_chat("");
                        window.set_chat_open(true);
                        window.unlock_pointer();
                    } else if (ev.evdev_code == KEY_SLASH) {
                        session.open_chat("/");
                        window.set_chat_open(true);
                        window.unlock_pointer();
                    } else if (ev.evdev_code == KEY_E) {
                        session.open_player_inventory();
                        window.unlock_pointer();
                    } else if (ev.evdev_code == KEY_Q) {
                        session.drop_held_item(ctrl_down);
                    } else if (ev.evdev_code == KEY_F) {
                        toggle_sprint = !toggle_sprint;
                        session.hud_state.set_actionbar(
                            toggle_sprint ? "Sprint: ON" : "Sprint: OFF", t_frame_start);
                    } else if (ev.evdev_code == KEY_F7) {
                        scoreboard_visible = !scoreboard_visible;
                    } else {
                        const int d = evdev_digit_hotbar(ev.evdev_code);
                        if (d >= 0) session.select_hotbar_slot(static_cast<uint8_t>(d));
                    }
                }
            }

            if (switcher_open) {
                const float sw_w = 560.0f;
                const float sw_h = 340.0f;
                const float sw_x = std::floor((static_cast<float>(window.width()) - sw_w) * 0.5f);
                const float sw_y = std::floor((static_cast<float>(window.height()) - sw_h) * 0.5f);
                for (const ss::MouseEvent& me : mouse_events) {
                    if (me.pressed && me.button == BTN_LEFT &&
                        me.x >= sw_x + 12.0f && me.x <= sw_x + sw_w - 12.0f) {
                        const int row = static_cast<int>((me.y - (sw_y + 42.0f)) / 28.0f);
                        if (row >= 0 && static_cast<size_t>(row) < std::min<size_t>(servers.size(), 9u)) {
                            switcher_sel = row;
                            const auto& se = servers[static_cast<size_t>(row)];
                            connect_to_server(se.host, se.port);
                            mouse_events.clear();
                            break;
                        }
                    }
                }
            } else if (online_mode && session.inv.any_window_open()) {
                for (const ss::MouseEvent& me : mouse_events) {
                    if (!me.pressed) {
                        if (me.button == BTN_LEFT) session.inv.reset_item_scroller_drag();
                        continue;
                    }
                    const int16_t slot = hit_test_slot(ui_slots, me.x, me.y);
                    const bool inside_panel =
                        (me.x >= inv_px && me.x <= inv_px + inv_pw &&
                         me.y >= inv_py && me.y <= inv_py + inv_ph);
                    if (slot >= 0) {
                        if (me.button == BTN_LEFT) {
                            if (shift_down && cfg.item_scroller) {
                                session.inv.queue_item_scroller_slot(slot);
                            } else {
                                session.click_inventory_slot(slot, 0, shift_down ? 1 : 0);
                            }
                        } else if (me.button == BTN_RIGHT) {
                            session.click_inventory_slot(slot, 1, 0);
                        }
                    } else if (!inside_panel && (me.button == BTN_LEFT || me.button == BTN_RIGHT)) {
                        session.click_inventory_slot(-999, me.button == BTN_RIGHT ? 1 : 0, 0);
                    }
                }
                if (cfg.item_scroller && shift_down && window.is_mouse_button_down(BTN_LEFT)) {
                    if (hovered_slot >= 0) session.inv.queue_item_scroller_slot(hovered_slot);
                } else {
                    session.inv.reset_item_scroller_drag();
                }
            } else if (online_mode && !session.is_chat_open()) {
                if (scroll_steps != 0) {
                    const int next_slot = ((static_cast<int>(session.inv.selected_hotbar) + scroll_steps) % 9 + 9) % 9;
                    session.select_hotbar_slot(static_cast<uint8_t>(next_slot));
                }
            }

            const bool modal_ui_open = switcher_open || (online_mode && session.inv.any_window_open());
            window.set_ui_open(modal_ui_open);
            const bool chat_is_open = online_mode && session.is_chat_open();
            window.set_chat_open(chat_is_open);
            const bool suppress_world_input = modal_ui_open || chat_is_open;
            if (prev_suppress_world_input && !suppress_world_input) {
                window.request_auto_lock();
            }
            if (suppress_world_input && online_mode) {
                session.clear_pending_clicks();
            }
            if (suppress_world_input) {
                mouse_rem_x = 0.0;
                mouse_rem_y = 0.0;
            }
            prev_suppress_world_input = suppress_world_input;

            if (!suppress_world_input) {
                // Consume mouse delta BEFORE click events & physics ticks so aim is zero-latency
                double raw_dx = 0.0, raw_dy = 0.0;
                window.consume_mouse_delta(raw_dx, raw_dy);
                mouse_rem_x += raw_dx;
                mouse_rem_y += raw_dy;
                const double step_dx = std::trunc(mouse_rem_x);
                const double step_dy = std::trunc(mouse_rem_y);
                mouse_rem_x -= step_dx;
                mouse_rem_y -= step_dy;
                if (step_dx != 0.0 || step_dy != 0.0) {
                    if (online_mode) {
                        ss::apply_vanilla_mouse_delta(
                            step_dx, step_dy, cfg.mouse_sensitivity,
                            session.physics.yaw, session.physics.pitch);
                        yaw_deg = session.physics.yaw;
                        pitch_deg = session.physics.pitch;
                    } else {
                        ss::apply_vanilla_mouse_delta(
                            step_dx, step_dy, cfg.mouse_sensitivity, yaw_deg, pitch_deg);
                    }
                }

                if (online_mode) {
                    for (const ss::MouseEvent& me : mouse_events) {
                        if (me.button == BTN_LEFT) {
                            if (me.pressed && window.is_pointer_locked()) {
                                session.queue_left_click(t_input_now);
                            } else if (!me.pressed) {
                                session.queue_left_release();
                            }
                        } else if (me.button == BTN_RIGHT) {
                            if (me.pressed && window.is_pointer_locked()) {
                                session.queue_right_click(t_input_now);
                            } else if (!me.pressed) {
                                session.queue_right_release();
                            }
                        }
                    }
                }

                if (online_mode && cfg.auto_walk_seconds <= 0.0) {
                    live_input.forward = window.is_key_down(KEY_W);
                    live_input.back = window.is_key_down(KEY_S);
                    live_input.left = window.is_key_down(KEY_A);
                    live_input.right = window.is_key_down(KEY_D);
                    live_input.jump = window.is_key_down(KEY_SPACE);
                    live_input.sneak = window.is_key_down(KEY_LEFTSHIFT);
                    live_input.sprint_hold = window.is_key_down(KEY_LEFTCTRL);
                    live_input.toggle_sprint = toggle_sprint;
                    live_input.lmb_held = window.is_pointer_locked() && window.is_mouse_button_down(BTN_LEFT);
                    live_input.rmb_held = window.is_pointer_locked() && window.is_mouse_button_down(BTN_RIGHT);
                } else if (!online_mode) {
                    const ss::Vec3 fwd = ss::normalize(ss::mc_look_vector(yaw_deg, 0.0f));
                    const ss::Vec3 right = ss::normalize(ss::cross(fwd, ss::Vec3{0.0f, 1.0f, 0.0f}));
                    ss::Vec3 move{};
                    if (window.is_key_down(KEY_W)) move = move + fwd;
                    if (window.is_key_down(KEY_S)) move = move - fwd;
                    if (window.is_key_down(KEY_D)) move = move + right;
                    if (window.is_key_down(KEY_A)) move = move - right;
                    if (window.is_key_down(KEY_SPACE)) move.y += 1.0f;
                    if (window.is_key_down(KEY_LEFTSHIFT)) move.y -= 1.0f;

                    const float speed = window.is_key_down(KEY_LEFTCTRL) ? 32.0f : 18.0f;
                    if (ss::dot(move, move) > 1e-6f) {
                        eye = eye + ss::normalize(move) * (speed * static_cast<float>(dt_s));
                    }
                }
            } else {
                if (online_mode && cfg.auto_walk_seconds <= 0.0) {
                    live_input = ss::PlayerInput{};
                }
                double dummy_dx = 0.0, dummy_dy = 0.0;
                window.consume_mouse_delta(dummy_dx, dummy_dy);
            }
        }

        if (online_mode) {
            if (cfg.auto_walk_seconds > 0.0 && session.has_spawned &&
                world.find_chunk(static_cast<int32_t>(std::floor(session.physics.pos_x)) >> 4,
                                 static_cast<int32_t>(std::floor(session.physics.pos_z)) >> 4)) {
                if (auto_walk_start_ns == 0) auto_walk_start_ns = t_frame_start;
                const uint64_t aw_el = t_frame_start - auto_walk_start_ns;
                live_input = ss::PlayerInput{};
                if (aw_el < auto_walk_ns) {
                    const double aw_s = static_cast<double>(aw_el) * 1e-9;
                    if (aw_s < 1.8) {
                        live_input.forward = true;
                        live_input.toggle_sprint = true;
                        live_input.jump = (std::fmod(aw_s, 0.85) < 0.2);
                    } else if (aw_s < 3.4) {
                        live_input.forward = true;
                        live_input.left = true;
                        live_input.toggle_sprint = true;
                    } else if (aw_s < 4.8) {
                        live_input.forward = true;
                        live_input.sneak = true;
                    }
                }
            }
            session.update(t_input_now, cfg, live_input, &world);
            if (session.net_state() == ss::NetState::Failed) {
                const ss::NetStats nst = session.net_stats();
                std::fprintf(stderr, "[error] %s\n", nst.status_text.c_str());
                exit_code = 1;
                break;
            }

            // Stream chunk unloads, empty air connectivity, dirty meshing, and GPU uploads
            if (!world.take_unloaded_sections().empty()) {
                for (const ss::SectionKey& k : world.take_unloaded_sections()) {
                    renderer.remove_section(k);
                }
                world.clear_unloaded_sections();
            }
            if (!world.air_sections().empty()) {
                for (const ss::SectionKey& k : world.air_sections()) {
                    renderer.upsert_empty_air_section(k);
                }
                world.clear_air_sections();
            }

            const bool initial_load = (renderer.total_quads() == 0u);
            const uint64_t stream_t0 = ss::now_ns();
            const uint64_t stream_budget_ns = initial_load ? 4000000ULL : 400000ULL;
            const size_t snap_budget = initial_load ? 64u : 8u;
            const int32_t cam_cx = static_cast<int32_t>(std::floor(eye.x)) >> 4;
            const int32_t cam_sy = std::clamp(static_cast<int32_t>(std::floor(eye.y)) >> 4, 0, 15);
            const int32_t cam_cz = static_cast<int32_t>(std::floor(eye.z)) >> 4;
            world.pop_dirty_snapshots(snap_budget, dirty_snaps, cam_cx, cam_sy, cam_cz);
            const uint32_t gen = world.generation();
            for (auto& snap : dirty_snaps) {
                ss::MeshJob job;
                job.key = snap.key;
                job.generation = gen;
                job.padded = snap.padded;
                mesher.enqueue(std::move(job));
            }

            const size_t drain_step = initial_load ? 64u : 4u;
            for (int iter = 0; iter < (initial_load ? 1 : 8); ++iter) {
                mesher.drain_completed(drain_step, done_meshes);
                if (done_meshes.empty()) break;
                for (const auto& dm : done_meshes) {
                    if (dm.generation == gen) {
                        renderer.upsert_section(dm.key, dm.opaque_quads, dm.translucent_quads, dm.far_quads, dm.vis_mask);
                    }
                }
                if (ss::now_ns() - stream_t0 >= stream_budget_ns) break;
            }

            if (session.has_spawned) {
                const double alpha = session.tick_alpha();
                eye = session.interpolated_eye(alpha);
                yaw_deg = session.physics.yaw;
                pitch_deg = session.physics.pitch;

                if (cfg.auto_menu_test) {
                    if (auto_menu_stage == 0 && session.inv.player_slots[36].id == 345) {
                        session.select_hotbar_slot(1);
                        session.select_hotbar_slot(0);
                        session.use_held_item();
                        auto_menu_stage = 1;
                    } else if (auto_menu_stage == 1 && session.inv.container_window_id != 0 &&
                               session.inv.container_slots.size() > 11u &&
                               session.inv.container_slots[11].id == 355) {
                        session.click_inventory_slot(11, 0, 0);
                        auto_menu_stage = 2;
                    } else if (auto_menu_stage == 2 && session.respawn_count >= 2 &&
                               session.inv.container_window_id == 0) {
                        std::printf("[auto-menu] PASS (held=0->1->0, C08 compass, S2D menu, C0E slot=11, S07 switched)\n");
                        auto_menu_stage = 3;
                    }
                }

                if (cfg.auto_combat_test) {
                    const ss::Entity* bot = session.entities.find(200);
                    if (auto_combat_stage == 0 && bot) {
                        const double dx = bot->pos_x - session.physics.pos_x;
                        const double dy = (bot->pos_y + 1.0) - (session.physics.pos_y + session.physics.eye_height());
                        const double dz = bot->pos_z - session.physics.pos_z;
                        const double horiz = std::sqrt(dx * dx + dz * dz);
                        session.physics.yaw = static_cast<float>(std::atan2(-dx, dz) / kDegToRad);
                        session.physics.pitch = static_cast<float>(-std::atan2(dy, std::max(0.01, horiz)) / kDegToRad);
                        yaw_deg = session.physics.yaw;
                        pitch_deg = session.physics.pitch;
                        const ss::RaycastResult res = session.perform_left_click(t_frame_start, cfg, world);
                        if (res.kind == ss::RaycastResult::Kind::ENTITY && res.entity_id == 200) {
                            auto_combat_stage = 1;
                        }
                    } else if (auto_combat_stage == 1 && bot && bot->hurt_ticks > 0) {
                        std::string sb_title;
                        std::vector<ss::SidebarLine> sb_lines;
                        session.hud_state.build_sidebar(sb_title, sb_lines);
                        if (session.hud_state.tab_players.size() >= 2u && sb_lines.size() >= 2u) {
                            std::printf(
                                "[auto-combat] PASS (aimed eid=200 dist=%.2f, C0A->C02 sent, S1A hurt_ticks=%d, tab=%zu sidebar=%zu actionbar=\"%s\" audio=%d)\n",
                                std::sqrt((bot->pos_x - session.physics.pos_x) * (bot->pos_x - session.physics.pos_x) +
                                          (bot->pos_z - session.physics.pos_z) * (bot->pos_z - session.physics.pos_z)),
                                bot->hurt_ticks,
                                session.hud_state.tab_players.size(), sb_lines.size(),
                                session.hud_state.actionbar_text.c_str(), audio_ready ? 1 : 0);
                            auto_combat_stage = 2;
                        }
                    }
                }
            }

            if (session.consume_crit_cue()) {
                audio.play(ss::SoundCue::Crit);
                hit_flash_until_ns = t_frame_start + 100000000ULL;
            } else if (session.consume_hit_cue()) {
                audio.play(ss::SoundCue::Hit);
                hit_flash_until_ns = t_frame_start + 100000000ULL;
            }
            if (session.consume_block_cue()) {
                audio.play(ss::SoundCue::Block);
            }
            if (session.consume_hurt_cue()) {
                audio.play(ss::SoundCue::Hurt);
                hurt_flash_until_ns = t_frame_start + 140000000ULL;
            }

            const bool spawned_now = session.has_spawned;
            const uint64_t joins_now = session.join_count;
            const uint64_t respawns_now = session.respawn_count;
            if (session.inv.container_window_id != 0 && prev_container_wid == 0) {
                window.set_ui_open(true);
                window.unlock_pointer();
            } else if (session.inv.container_window_id == 0 && prev_container_wid != 0) {
                if (!switcher_open && !session.inv.any_window_open() && !session.is_chat_open()) {
                    window.set_ui_open(false);
                    window.request_auto_lock();
                }
            }
            if ((!prev_spawned && spawned_now) ||
                (joins_now != prev_join_count) ||
                (respawns_now != prev_respawn_count)) {
                if (!switcher_open && !session.inv.any_window_open() && !session.is_chat_open()) {
                    window.set_ui_open(false);
                    window.set_chat_open(false);
                    window.request_auto_lock();
                }
            }
            prev_spawned = spawned_now;
            prev_join_count = joins_now;
            prev_respawn_count = respawns_now;
            prev_container_wid = session.inv.container_window_id;
        }

        if (!offline_bench && !prev_suppress_world_input && window.is_pointer_locked()) {
            window.poll_events();
            double late_dx = 0.0, late_dy = 0.0;
            window.consume_mouse_delta(late_dx, late_dy);
            if (late_dx != 0.0 || late_dy != 0.0) {
                mouse_rem_x += late_dx;
                mouse_rem_y += late_dy;
                const double step_dx = std::trunc(mouse_rem_x);
                const double step_dy = std::trunc(mouse_rem_y);
                mouse_rem_x -= step_dx;
                mouse_rem_y -= step_dy;
                if (step_dx != 0.0 || step_dy != 0.0) {
                    if (online_mode) {
                        ss::apply_vanilla_mouse_delta(
                            step_dx, step_dy, cfg.mouse_sensitivity,
                            session.physics.yaw, session.physics.pitch);
                        yaw_deg = session.physics.yaw;
                        pitch_deg = session.physics.pitch;
                    } else {
                        ss::apply_vanilla_mouse_delta(
                            step_dx, step_dy, cfg.mouse_sensitivity, yaw_deg, pitch_deg);
                    }
                }
            }
        }

        const ss::Mat4 vp = build_view_proj(eye, yaw_deg, pitch_deg);
        uint64_t world_pass_t0 = 0;
        const float max_rd_blocks = (streaming_mode && cfg.spherical_culling)
            ? ((static_cast<float>(cfg.render_distance) + 0.5f) * 16.0f)
            : 0.0f;
        const double frame_alpha = online_mode ? session.tick_alpha() : 0.0;
        ss::RaycastResult hover_hit{};
        if (online_mode && session.has_spawned && !switcher_open && !session.inv.any_window_open()) {
            const uint64_t cur_edit_ver = world.edit_version();
            const uint64_t cur_tick = session.ticks_sent;
            if ((t_frame_start - last_hover_ns >= 4000000ULL) ||
                cur_edit_ver != last_hover_edit_ver ||
                cur_tick != last_hover_tick ||
                std::fabs(yaw_deg - last_hover_yaw) > 0.05f ||
                std::fabs(pitch_deg - last_hover_pitch) > 0.05f) {
                const double hb = session.block_reach();
                const double he = session.entity_reach();
                double hx = 0.0, hy = 0.0, hz = 0.0;
                session.interpolated_eye_d(frame_alpha, hx, hy, hz);
                cached_hover_hit = ss::raycast_combat_d(
                    hx, hy, hz, yaw_deg, pitch_deg, hb, he, session.entity_id, world, session.entities, frame_alpha);
                last_hover_ns = t_frame_start;
                last_hover_edit_ver = cur_edit_ver;
                last_hover_tick = cur_tick;
                last_hover_yaw = yaw_deg;
                last_hover_pitch = pitch_deg;
            }
            hover_hit = cached_hover_hit;
        } else {
            last_hover_ns = 0;
        }

        // Outline the targeted block, so small or hidden shapes show what a click will hit
        ss::AABB outline{};
        bool has_outline = false;
        if (hover_hit.kind == ss::RaycastResult::Kind::BLOCK) {
            const uint16_t st = world.get_block_state(hover_hit.bx, hover_hit.by, hover_hit.bz);
            ss::SmallBoxList shape;
            if (palette.kind_for_state(st) != ss::BLK_KIND_AIR) {
                // Drawn as a full cube
                shape.push_back({static_cast<double>(hover_hit.bx), static_cast<double>(hover_hit.by),
                                 static_cast<double>(hover_hit.bz), hover_hit.bx + 1.0, hover_hit.by + 1.0,
                                 hover_hit.bz + 1.0});
            } else {
                ss::get_block_selection_boxes(hover_hit.bx, hover_hit.by, hover_hit.bz, st, &world, shape);
            }
            for (const ss::AABB& b : shape) {
                if (!has_outline) {
                    outline = b;
                    has_outline = true;
                    continue;
                }
                outline = {std::min(outline.min_x, b.min_x), std::min(outline.min_y, b.min_y), std::min(outline.min_z, b.min_z),
                           std::max(outline.max_x, b.max_x), std::max(outline.max_y, b.max_y), std::max(outline.max_z, b.max_z)};
            }
        }
        // Entities go first: whatever they cover is then rejected instead of painted twice
        const std::function<void()> draw_entities = [&]() {
            if (!online_mode) return;
            entity_renderer.render(
                vp, renderer.last_frustum(), eye, session.entities, frame_alpha,
                cfg.blobbies, session.entity_id, renderer.current_slot(),
                &world, &palette, cfg.entity_culling, cfg.render_distance,
                &renderer.sky_tiles(),
                has_outline ? &outline : nullptr);
        };
        ss::RenderFrameMetrics rm = renderer.begin_world_pass(
            eye, vp, cfg.occlusion_culling, &world_pass_t0, max_rd_blocks, draw_entities);
        if (rm.draw_calls > last_draw_calls) last_draw_calls = rm.draw_calls;
        if (rm.gpu_elapsed_ns > 0) {
            live_gpu_ms = static_cast<double>(rm.gpu_elapsed_ns) * 1e-6;
        }

        const bool draw_hud = (!offline_bench || cfg.show_hud_in_bench || online_mode || switcher_open);
        const bool hud_2d_state = renderer.end_world_pass(rm, world_pass_t0, draw_hud);

        if (draw_hud) {
            hud.begin_frame(renderer.current_slot());
            if (online_mode && t_frame_start < hurt_flash_until_ns) {
                const float fw = static_cast<float>(window.width());
                const float fh = static_cast<float>(window.height());
                constexpr uint32_t kHurtEdge = 0x772222EEu;
                hud.push_rect(0.0f, 0.0f, fw, 3.0f, kHurtEdge);
                hud.push_rect(0.0f, fh - 3.0f, fw, 3.0f, kHurtEdge);
                hud.push_rect(0.0f, 3.0f, 3.0f, fh - 6.0f, kHurtEdge);
                hud.push_rect(fw - 3.0f, 3.0f, 3.0f, fh - 6.0f, kHurtEdge);
            }
            if (!switcher_open && !(online_mode && session.inv.any_window_open())) {
                uint32_t cross_col = 0xE6FFFFFFu;
                if (hover_hit.kind == ss::RaycastResult::Kind::ENTITY) {
                    cross_col = 0xFF4444FFu;
                } else if (online_mode && t_frame_start < hit_flash_until_ns) {
                    cross_col = 0xFF44EEFFu;
                }
                hud.push_crosshair(window.width(), window.height(), cross_col);
                if (online_mode && t_frame_start < hit_flash_until_ns) {
                    hud.push_hitmarker(window.width(), window.height(), 0xFF33EEFFu);
                }

                if (online_mode && session.is_digging) {
                    const float p = std::clamp(session.dig_progress, 0.0f, 1.0f);
                    const float bw = 44.0f;
                    const float bx = std::floor((static_cast<float>(window.width()) - bw) * 0.5f);
                    const float by = std::floor(static_cast<float>(window.height()) * 0.5f) + 12.0f;
                    hud.push_rect(bx, by, bw, 5.0f, 0xAA101010u);
                    hud.push_rect(bx + 1.0f, by + 1.0f, (bw - 2.0f) * p, 3.0f, 0xFF44BBFFu);
                } else if (online_mode && session.is_using_item()) {
                    const float bw = 44.0f;
                    const float bx = std::floor((static_cast<float>(window.width()) - bw) * 0.5f);
                    const float by = std::floor(static_cast<float>(window.height()) * 0.5f) + 12.0f;
                    if (session.active_use_kind == ss::ItemUseKind::BOW) {
                        const float charge = std::clamp(static_cast<float>(session.item_use_ticks) / 20.0f, 0.0f, 1.0f);
                        const uint32_t col = (charge >= 1.0f) ? 0xFF44FF44u : 0xFF44DDFFu;
                        hud.push_rect(bx, by, bw, 5.0f, 0xAA101010u);
                        hud.push_rect(bx + 1.0f, by + 1.0f, (bw - 2.0f) * charge, 3.0f, col);
                    } else if (session.active_use_kind == ss::ItemUseKind::FOOD ||
                               session.active_use_kind == ss::ItemUseKind::GOLDEN_APPLE ||
                               session.active_use_kind == ss::ItemUseKind::DRINK) {
                        const float prog = std::clamp(static_cast<float>(session.item_use_ticks) / 32.0f, 0.0f, 1.0f);
                        hud.push_rect(bx, by, bw, 5.0f, 0xAA101010u);
                        hud.push_rect(bx + 1.0f, by + 1.0f, (bw - 2.0f) * prog, 3.0f, 0xFF44DDFFu);
                    } else if (session.active_use_kind == ss::ItemUseKind::SWORD_BLOCK) {
                        hud.push_rect(bx + 14.0f, by, 16.0f, 3.0f, 0xFFFFDD66u);
                    }
                }
            }

            if (online_mode && !switcher_open) {
                auto argb_to_hud_abgr = [](uint32_t argb) -> uint32_t {
                    const uint32_t a = (argb >> 24) & 0xFFu;
                    const uint32_t r = (argb >> 16) & 0xFFu;
                    const uint32_t g = (argb >> 8) & 0xFFu;
                    const uint32_t b = argb & 0xFFu;
                    return (a << 24) | (b << 16) | (g << 8) | r;
                };
                auto readable_tag_abgr = [](uint32_t argb) -> uint32_t {
                    uint32_t r = (argb >> 16) & 0xFFu;
                    uint32_t g = (argb >> 8) & 0xFFu;
                    uint32_t b = argb & 0xFFu;
                    if (r + g + b < 210u) {
                        r = std::max(r, 90u);
                        g = std::max(g, 90u);
                        b = std::max(b, 90u);
                    }
                    return 0xFF000000u | (b << 16) | (g << 8) | r;
                };
                auto armor_pip_argb = [](const ss::Entity& pe, int slot) -> uint32_t {
                    if (pe.equipment_rgba[slot] != 0) return pe.equipment_rgba[slot];
                    const int16_t id = pe.equipment_id[slot];
                    if (id >= 298 && id <= 301) return 0xFF945C2Eu;
                    if (id >= 302 && id <= 305) return 0xFF6B7380u;
                    if (id >= 306 && id <= 309) return 0xFFE6ECF2u;
                    if (id >= 310 && id <= 313) return 0xFF38EBE0u;
                    if (id >= 314 && id <= 317) return 0xFFFCE03Du;
                    return ss::item_meta_for(id, pe.equipment_damage[slot]).rgba;
                };

                int nametags_drawn = 0;
                char fallback_tag[24]{};
                for (const ss::Entity* ent_ptr : entity_renderer.visible_nametags()) {
                    if (nametags_drawn >= 48) break;
                    const ss::Entity& ent = *ent_ptr;
                    const int32_t eid = ent.id;

                    std::string_view tag;
                    float y_off = ent.height + 0.35f;
                    uint32_t bg_col = 0x77000000u;
                    uint32_t tag_argb = 0;
                    bool show_armor_pips = false;

                    if (ent.kind == ss::Entity::Kind::PLAYER) {
                        if (!ent.cached_nametag.empty()) {
                            tag = ent.cached_nametag;
                        } else if (!ent.name.empty()) {
                            tag = ent.name;
                        } else {
                            std::snprintf(fallback_tag, sizeof(fallback_tag), "P#%d", eid);
                            tag = fallback_tag;
                        }
                        tag_argb = ent.team_rgba;
                        if (tag_argb == 0) {
                            for (int slot : {3, 4, 2, 1}) {
                                if (ent.equipment_rgba[slot] != 0) {
                                    tag_argb = ent.equipment_rgba[slot];
                                    break;
                                }
                            }
                        }
                        for (int slot = 1; slot <= 4; ++slot) {
                            if (ent.equipment_id[slot] > 0) {
                                show_armor_pips = true;
                                break;
                            }
                        }
                    } else if (ent.kind == ss::Entity::Kind::ARMOR_STAND) {
                        tag = ent.name;
                        y_off = ent.armor_stand_marker ? 0.25f : (ent.height + 0.20f);
                        bg_col = 0x66000000u;
                    } else if (ent.kind == ss::Entity::Kind::MOB) {
                        tag = ent.name;
                        y_off = ent.height + 0.30f;
                    } else {
                        continue;
                    }

                    const ss::Vec3 ep = ent.interpolated_pos(frame_alpha);
                    const float nx = ep.x, ny = ep.y + y_off, nz = ep.z;
                    const float cw = vp.m[3] * nx + vp.m[7] * ny + vp.m[11] * nz + vp.m[15];
                    if (cw <= 0.1f) continue;
                    const float cx = (vp.m[0] * nx + vp.m[4] * ny + vp.m[8] * nz + vp.m[12]) / cw;
                    const float cy = (vp.m[1] * nx + vp.m[5] * ny + vp.m[9] * nz + vp.m[13]) / cw;
                    if (std::abs(cx) < 0.98f && std::abs(cy) < 0.98f) {
                        const float bar_pad = (tag_argb != 0) ? 3.0f : 0.0f;
                        const float tw = static_cast<float>(tag.size()) * 8.0f + 8.0f + bar_pad;
                        const float center_x = (cx * 0.5f + 0.5f) * static_cast<float>(window.width());
                        const float sx = std::floor(center_x - tw * 0.5f);
                        const float sy = std::floor((0.5f - cy * 0.5f) * static_cast<float>(window.height()) - 12.0f);
                        hud.push_rect(sx, sy, tw, 13.0f, bg_col);
                        if (tag_argb != 0) {
                            hud.push_rect(sx, sy, 3.0f, 13.0f, argb_to_hud_abgr(tag_argb));
                        }
                        const uint32_t text_abgr = (tag_argb != 0) ? readable_tag_abgr(tag_argb) : 0xFFFFFFFFu;
                        hud.push_text(sx + 4.0f + bar_pad, sy + 3.0f, 1.0f, text_abgr, tag);
                        if (show_armor_pips) {
                            const float px0 = std::floor(center_x - 14.5f);
                            const float py0 = sy + 14.0f;
                            hud.push_rect(px0, py0, 29.0f, 6.0f, 0x88000000u);
                            constexpr int kSlots[4] = {4, 3, 2, 1};
                            for (int idx = 0; idx < 4; ++idx) {
                                const int slot = kSlots[idx];
                                const float px = px0 + 1.0f + static_cast<float>(idx) * 7.0f;
                                if (ent.equipment_id[slot] > 0) {
                                    hud.push_rect(px, py0 + 1.0f, 6.0f, 4.0f, argb_to_hud_abgr(armor_pip_argb(ent, slot)));
                                    if ((ent.equipment_enchant_mask & static_cast<uint8_t>(1u << slot)) != 0u) {
                                        hud.push_rect(px, py0 + 1.0f, 6.0f, 1.0f, 0xFFFF66CCu);
                                    }
                                } else {
                                    hud.push_rect(px, py0 + 1.0f, 6.0f, 4.0f, 0x66282828u);
                                }
                            }
                        }
                        ++nametags_drawn;
                    }
                }
            }

            const bool need_status_text = (online_mode && !cfg.show_pvp_hud);
            const ss::NetStats ns = need_status_text ? session.net_stats() : ss::NetStats{};
            if (online_mode && session.hud_state.tab_version != cached_tab_ver) {
                cached_tab_ver = session.hud_state.tab_version;
                cached_tab_ping = session.hud_state.lookup_self_ping(cfg.username);
            }
            int32_t self_ping = online_mode ? cached_tab_ping : 0;
            if (online_mode && self_ping < 0) {
                self_ping = need_status_text ? ns.tcp_rtt_ms : session.net_tcp_rtt_ms();
            }
            const int fps_i = static_cast<int>(std::llround(live_fps));
            const int gpu_c = static_cast<int>(std::llround(live_gpu_ms * 100.0));
            const int lmb_cps = online_mode ? session.combat.lmb_cps(t_frame_start) : 0;
            const int rmb_cps = online_mode ? session.combat.rmb_cps(t_frame_start) : 0;
            const size_t cur_chunks = online_mode ? world.chunk_count() : 0u;
            const uint64_t cur_quads = online_mode ? renderer.total_quads() : 0u;
            const bool need_reformat =
                cfg.show_coords ||
                fps_i != cached_fps_i ||
                gpu_c != cached_gpu_c ||
                rm.visible_sections != cached_vis ||
                self_ping != cached_ping ||
                lmb_cps != cached_lmb_cps ||
                rmb_cps != cached_rmb_cps ||
                cur_chunks != cached_chunks ||
                cur_quads != cached_quads ||
                online_mode != cached_online ||
                cfg.show_pvp_hud != cached_pvp_hud ||
                (online_mode && !cfg.show_pvp_hud && ns.status_text != cached_status_text);
            if (need_reformat) {
                cached_fps_i = fps_i;
                cached_gpu_c = gpu_c;
                cached_vis = rm.visible_sections;
                cached_ping = self_ping;
                cached_lmb_cps = lmb_cps;
                cached_rmb_cps = rmb_cps;
                cached_chunks = cur_chunks;
                cached_quads = cur_quads;
                cached_online = online_mode;
                cached_pvp_hud = cfg.show_pvp_hud;
                if (online_mode && !cfg.show_pvp_hud) cached_status_text = ns.status_text;

                if (online_mode && cfg.show_pvp_hud) {
                    if (cfg.show_coords) {
                        std::snprintf(cached_info_line, sizeof(cached_info_line),
                                      "FPS %.0f | %dms | XYZ %.1f %.1f %.1f (%s) | CPS %d|%d",
                                      live_fps, self_ping,
                                      eye.x, eye.y - 1.62f, eye.z, mc_cardinal_dir(yaw_deg),
                                      lmb_cps, rmb_cps);
                    } else {
                        std::snprintf(cached_info_line, sizeof(cached_info_line),
                                      "FPS %.0f | %dms | CPS %d|%d",
                                      live_fps, self_ping, lmb_cps, rmb_cps);
                    }
                } else if (online_mode) {
                    if (cfg.show_coords) {
                        std::snprintf(cached_info_line, sizeof(cached_info_line),
                                      "FPS %.0f | %s | C:%zu Q:%llu V:%u | XYZ %.1f %.1f %.1f",
                                      live_fps, ns.status_text.c_str(), cur_chunks,
                                      static_cast<unsigned long long>(cur_quads),
                                      rm.visible_sections, eye.x, eye.y - 1.62f, eye.z);
                    } else {
                        std::snprintf(cached_info_line, sizeof(cached_info_line),
                                      "FPS %.0f | %s | C:%zu Q:%llu V:%u",
                                      live_fps, ns.status_text.c_str(), cur_chunks,
                                      static_cast<unsigned long long>(cur_quads),
                                      rm.visible_sections);
                    }
                } else {
                    if (cfg.show_coords) {
                        std::snprintf(cached_info_line, sizeof(cached_info_line),
                                      "FPS %.0f | gpu %.2f ms | vis %u | XYZ %.1f %.1f %.1f",
                                      live_fps, live_gpu_ms, rm.visible_sections, eye.x, eye.y, eye.z);
                    } else {
                        std::snprintf(cached_info_line, sizeof(cached_info_line),
                                      "FPS %.0f | gpu %.2f ms | vis %u",
                                      live_fps, live_gpu_ms, rm.visible_sections);
                    }
                }
                cached_info_w = static_cast<float>(std::strlen(cached_info_line)) * 8.0f + 12.0f;
            }
            hud.push_rect(8.0f, 8.0f, cached_info_w, 16.0f, 0x88000000u);
            hud.push_text(14.0f, 12.0f, 1.0f, 0xFFFFFFFFu, cached_info_line);

            if (online_mode) {
                constexpr float kHbSlot = 36.0f;
                constexpr float kHbGap = 3.0f;
                const float hb_w = 9.0f * kHbSlot + 8.0f * kHbGap + 8.0f;
                const float hb_x = std::floor((static_cast<float>(window.width()) - hb_w) * 0.5f);
                const float hb_y = static_cast<float>(window.height()) - 44.0f;

                if (cfg.show_pvp_hud && !switcher_open) {
                    if (cfg.show_keystrokes) {
                        const float kx = 8.0f;
                        const float ky = 30.0f;
                        draw_key_box(hud, kx + 28.0f, ky, 26.0f, 22.0f, window.is_key_down(KEY_W), "W");
                        draw_key_box(hud, kx,         ky + 24.0f, 26.0f, 22.0f, window.is_key_down(KEY_A), "A");
                        draw_key_box(hud, kx + 28.0f, ky + 24.0f, 26.0f, 22.0f, window.is_key_down(KEY_S), "S");
                        draw_key_box(hud, kx + 56.0f, ky + 24.0f, 26.0f, 22.0f, window.is_key_down(KEY_D), "D");
                        draw_key_box(hud, kx,         ky + 48.0f, 40.0f, 18.0f, window.is_mouse_button_down(BTN_LEFT), "LMB");
                        draw_key_box(hud, kx + 42.0f, ky + 48.0f, 40.0f, 18.0f, window.is_mouse_button_down(BTN_RIGHT), "RMB");
                        draw_key_box(hud, kx,         ky + 68.0f, 82.0f, 16.0f, window.is_key_down(KEY_SPACE), "SPACE");
                    }

                    // Worn armor display (left column, hidden by default; opt-in via --armor-hud)
                    if (cfg.show_armor_hud) {
                        float ay = cfg.show_keystrokes ? 122.0f : 32.0f;
                        for (int s = 5; s <= 8; ++s) {
                            const ss::ItemStack& ast = session.inv.player_slots[static_cast<size_t>(s)];
                            if (!ast.empty()) {
                                hud.push_rect(8.0f, ay, 34.0f, 34.0f, 0x88101010u);
                                draw_item_tile(hud, item_atlas, 8.0f, ay, 34.0f, ast);
                                ay += 36.0f;
                            }
                        }
                    }

                    // Compact Scoreboard Sidebar (disabled by default; toggle with F7 or --scoreboard)
                    if (scoreboard_visible) {
                        if (session.hud_state.sidebar_version != cached_sb_ver) {
                            cached_sb_ver = session.hud_state.sidebar_version;
                            session.hud_state.build_sidebar(cached_sb_title, cached_sb_lines);
                        }
                        const std::string& sb_title = cached_sb_title;
                        const std::vector<ss::SidebarLine>& sb_lines = cached_sb_lines;
                        if (!sb_lines.empty()) {
                            const float sc = 0.75f;
                            const float adv = 8.0f * sc;
                            const float row_h = 10.0f;
                            size_t max_ch = sb_title.size();
                            for (const auto& sl : sb_lines) {
                                max_ch = std::max(max_ch, sl.text.size() + (cfg.scoreboard_numbers ? 4u : 0u));
                            }
                            max_ch = std::clamp<size_t>(max_ch, 10u, 24u);
                            const float sb_w = static_cast<float>(max_ch) * adv + 12.0f;
                            const float sb_h = static_cast<float>(sb_lines.size() + 1u) * row_h + 8.0f;
                            const float sb_x = static_cast<float>(window.width()) - sb_w - 8.0f;
                            const float sb_y = std::floor((static_cast<float>(window.height()) - sb_h) * 0.5f);
                            hud.push_rect(sb_x, sb_y, sb_w, 12.0f, 0x66000000u);
                            hud.push_text(sb_x + 6.0f, sb_y + 3.0f, sc, 0xFF55EEFFu, sb_title);
                            hud.push_rect(sb_x, sb_y + 12.0f, sb_w, sb_h - 12.0f, 0x44000000u);
                            for (size_t i = 0; i < sb_lines.size(); ++i) {
                                std::string_view ltxt = sb_lines[i].text;
                                if (ltxt.size() > 22u) ltxt = ltxt.substr(0, 22u);
                                const float ly = sb_y + 14.0f + static_cast<float>(i) * row_h;
                                hud.push_text(sb_x + 6.0f, ly, sc, 0xFFFFFFFFu, ltxt);
                                if (cfg.scoreboard_numbers) {
                                    char scb[16];
                                    std::snprintf(scb, sizeof(scb), "%d", sb_lines[i].score);
                                    const float scx = sb_x + sb_w - 5.0f - static_cast<float>(std::strlen(scb)) * adv;
                                    hud.push_text(scx, ly, sc, 0xFF5555FFu, scb);
                                }
                            }
                        }
                    }

                    // Tab List overlay on KEY_TAB
                    if (window.is_key_down(KEY_TAB) && !session.inv.any_window_open() && !session.is_chat_open()) {
                        const size_t n_tab = std::min<size_t>(session.hud_state.tab_players.size(), 16u);
                        const float tw = 420.0f;
                        const float th = 32.0f + static_cast<float>(std::max<size_t>(1u, n_tab)) * 16.0f +
                                         (session.hud_state.tab_header.empty() ? 0.0f : 16.0f) +
                                         (session.hud_state.tab_footer.empty() ? 0.0f : 16.0f);
                        const float tx = std::floor((static_cast<float>(window.width()) - tw) * 0.5f);
                        const float ty = 32.0f;
                        hud.push_rect(tx, ty, tw, th, 0xCC0D1016u);
                        float ry = ty + 8.0f;
                        if (!session.hud_state.tab_header.empty()) {
                            hud.push_text(tx + 12.0f, ry, 1.0f, 0xFFFFCC88u, session.hud_state.tab_header);
                            ry += 16.0f;
                        }
                        for (size_t i = 0; i < n_tab; ++i) {
                            const auto& tp = session.hud_state.tab_players[i];
                            const std::string& nm = tp.display_name.empty() ? tp.name : tp.display_name;
                            hud.push_rect(tx + 8.0f, ry, tw - 16.0f, 14.0f, 0x55222A36u);
                            hud.push_text(tx + 12.0f, ry + 3.0f, 1.0f, 0xFFFFFFFFu, nm);
                            char pb[16];
                            std::snprintf(pb, sizeof(pb), "%dms", tp.ping_ms);
                            const uint32_t pcol = (tp.ping_ms < 60) ? 0xFF55FF55u : ((tp.ping_ms < 130) ? 0xFF55FFFFu : 0xFF5555FFu);
                            hud.push_text(tx + tw - 12.0f - static_cast<float>(std::strlen(pb)) * 8.0f, ry + 3.0f, 1.0f, pcol, pb);
                            ry += 16.0f;
                        }
                        if (!session.hud_state.tab_footer.empty()) {
                            hud.push_text(tx + 12.0f, ry + 2.0f, 1.0f, 0xFFAAAAAAu, session.hud_state.tab_footer);
                        }
                    }

                    // ActionBar & Title banners
                    if (t_frame_start < session.hud_state.actionbar_until_ns && !session.hud_state.actionbar_text.empty()) {
                        const std::string& ab = session.hud_state.actionbar_text;
                        const float aw = static_cast<float>(ab.size()) * 8.0f + 16.0f;
                        const float ax = std::floor((static_cast<float>(window.width()) - aw) * 0.5f);
                        const float ay_bar = static_cast<float>(window.height()) - 106.0f;
                        hud.push_rect(ax, ay_bar, aw, 16.0f, 0x88000000u);
                        hud.push_text(ax + 8.0f, ay_bar + 4.0f, 1.0f, 0xFF88FF88u, ab);
                    }
                    if (t_frame_start < session.hud_state.title_until_ns && !session.hud_state.title_text.empty()) {
                        const std::string& tt = session.hud_state.title_text;
                        const float ttx = std::floor((static_cast<float>(window.width()) - static_cast<float>(tt.size()) * 16.0f) * 0.5f);
                        const float tty = std::floor(static_cast<float>(window.height()) * 0.34f);
                        hud.push_text(ttx, tty, 2.0f, 0xFF55EEFFu, tt);
                        if (!session.hud_state.subtitle_text.empty()) {
                            const std::string& stt = session.hud_state.subtitle_text;
                            const float stx = std::floor((static_cast<float>(window.width()) - static_cast<float>(stt.size()) * 8.0f) * 0.5f);
                            hud.push_text(stx, tty + 24.0f, 1.0f, 0xFFFFFFFFu, stt);
                        }
                    }
                }

                // Transparent chat bounded strictly left of 1st hotbar slot
                const float chat_max_w = std::max(120.0f, hb_x - 16.0f);
                const size_t chat_max_cols = std::max<size_t>(12u, static_cast<size_t>(chat_max_w / 8.0f));
                if (session.chat_version() != cached_chat_ver || chat_max_cols != cached_chat_cols) {
                    cached_chat_ver = session.chat_version();
                    cached_chat_cols = chat_max_cols;
                    wrap_chat_lines(session.chat_log(), chat_max_cols, 10u, wrapped_chat);
                }
                const float chat_bottom = static_cast<float>(window.height()) - 38.0f;
                const float row_h = 11.0f;
                for (size_t row = 0; row < wrapped_chat.size(); ++row) {
                    const float ry = chat_bottom - static_cast<float>(wrapped_chat.size() - row) * row_h;
                    hud.push_text_shadowed(8.0f, ry, 0xFFEEEEEEu, wrapped_chat[row]);
                }
                if (session.is_chat_open()) {
                    const float iy = static_cast<float>(window.height()) - 24.0f;
                    char prompt_buf[128];
                    const int pn = std::snprintf(prompt_buf, sizeof(prompt_buf), "> %s_", session.chat_input().c_str());
                    std::string_view prompt_sv(prompt_buf, pn > 0 ? static_cast<size_t>(std::min<int>(pn, 127)) : 0u);
                    if (prompt_sv.size() > chat_max_cols) {
                        prompt_sv.remove_prefix(prompt_sv.size() - chat_max_cols);
                    }
                    hud.push_rect(8.0f, iy + 11.0f, chat_max_w, 2.0f, 0xAA88FF88u);
                    hud.push_text_shadowed(8.0f, iy + 1.0f, 0xFF88FF88u, prompt_sv);
                }

                // Bottom-center 9-slot Hotbar + Health/Armor/Food bars
                if (cfg.show_pvp_hud && session.gamemode != 1 && session.gamemode != 3) {
                    const float bar_y = hb_y - 18.0f;
                    const float bar_w = 148.0f;
                    const float hp_frac = std::clamp(session.health / 20.0f, 0.0f, 1.0f);
                    const float fd_frac = std::clamp(static_cast<float>(session.food) / 20.0f, 0.0f, 1.0f);
                    hud.push_rect(hb_x, bar_y, bar_w, 10.0f, 0xAA101010u);
                    hud.push_rect(hb_x + 1.0f, bar_y + 1.0f, (bar_w - 2.0f) * hp_frac, 8.0f, 0xFF3333E5u);
                    if (cfg.show_armor_hud) {
                        const int armor_pts = total_armor_points(session.inv);
                        if (armor_pts > 0) {
                            const float ar_y = bar_y - 11.0f;
                            hud.push_rect(hb_x, ar_y, bar_w, 9.0f, 0xAA101010u);
                            hud.push_rect(hb_x + 1.0f, ar_y + 1.0f, (bar_w - 2.0f) * (static_cast<float>(armor_pts) / 20.0f), 7.0f, 0xFFFFCC99u);
                        }
                    }
                    const float fx = hb_x + hb_w - bar_w;
                    hud.push_rect(fx, bar_y, bar_w, 10.0f, 0xAA101010u);
                    hud.push_rect(fx + 1.0f + (bar_w - 2.0f) * (1.0f - fd_frac), bar_y + 1.0f, (bar_w - 2.0f) * fd_frac, 8.0f, 0xFF3894E0u);
                }
                // One blended layer per pixel: panel strips around the slots, slots already mixed with the panel
                constexpr uint32_t kPanel = 0xAA101010u;
                constexpr uint32_t kSlotMixed = mix_over(0xCC262626u, kPanel);
                constexpr uint32_t kSelMixed = mix_over(0xDD444444u, 0xFFFFFFFFu);
                hud.push_rect(hb_x, hb_y - 4.0f, hb_w, 4.0f, kPanel);
                hud.push_rect(hb_x, hb_y + kHbSlot, hb_w, 4.0f, kPanel);
                hud.push_rect(hb_x, hb_y, 4.0f, kHbSlot, kPanel);
                for (int i = 0; i < 9; ++i) {
                    const float gx = hb_x + 4.0f + static_cast<float>(i) * (kHbSlot + kHbGap) + kHbSlot;
                    hud.push_rect(gx, hb_y, (i < 8) ? kHbGap : hb_x + hb_w - gx, kHbSlot, kPanel);
                }
                for (int i = 0; i < 9; ++i) {
                    const float sx = hb_x + 4.0f + static_cast<float>(i) * (kHbSlot + kHbGap);
                    const bool sel = (i == static_cast<int>(session.inv.selected_hotbar));
                    if (sel) {
                        hud.push_rect(sx - 2.0f, hb_y - 2.0f, kHbSlot + 4.0f, 2.0f, 0xFFFFFFFFu);
                        hud.push_rect(sx - 2.0f, hb_y + kHbSlot, kHbSlot + 4.0f, 2.0f, 0xFFFFFFFFu);
                        hud.push_rect(sx - 2.0f, hb_y, 2.0f, kHbSlot, 0xFFFFFFFFu);
                        hud.push_rect(sx + kHbSlot, hb_y, 2.0f, kHbSlot, 0xFFFFFFFFu);
                    }
                    hud.push_rect(sx, hb_y, kHbSlot, kHbSlot, sel ? kSelMixed : kSlotMixed);
                    draw_item_tile(hud, item_atlas, sx, hb_y, kHbSlot, session.inv.player_slots[static_cast<size_t>(36 + i)]);
                }
                const ss::ItemStack& held = session.inv.held_item();
                if (!held.empty()) {
                    const std::string_view lbl = held.label_view();
                    const float lw = static_cast<float>(lbl.size()) * 8.0f;
                    const float lx = std::floor((static_cast<float>(window.width()) - lw) * 0.5f);
                    hud.push_text(lx, hb_y - 40.0f, 1.0f, 0xFFFFFFFFu, lbl);
                }

                // Inventory / Chest Container UI overlay
                if (session.inv.any_window_open()) {
                    float px = 0.0f, py = 0.0f, pw = 0.0f, ph = 0.0f;
                    build_inventory_layout(session.inv, window.width(), window.height(),
                                           ui_slots, px, py, pw, ph);
                    hud.push_rect(px - 2.0f, py - 2.0f, pw + 4.0f, ph + 4.0f, 0xFFAAAAAAu);
                    hud.push_rect(px, py, pw, ph, 0xEE222222u);
                    const std::string title = (session.inv.container_window_id != 0)
                        ? session.inv.container_title
                        : std::string("Inventory");
                    hud.push_text(px + 12.0f, py + 12.0f, 1.0f, 0xFF88EEFFu, title);

                    const float mx = window.cursor_x();
                    const float my = window.cursor_y();
                    const int16_t hov = hit_test_slot(ui_slots, mx, my);
                    const ss::ItemStack* hov_stack = nullptr;
                    for (const UiSlotRect& r : ui_slots) {
                        const bool is_hov = (r.window_slot == hov);
                        hud.push_rect(r.x, r.y, r.w, r.h, is_hov ? 0xEE585858u : 0xDD383838u);
                        if (const ss::ItemStack* st = session.inv.view_slot(r.window_slot)) {
                            draw_item_tile(hud, item_atlas, r.x, r.y, r.w, *st);
                            if (is_hov && !st->empty()) hov_stack = st;
                        }
                    }
                    if (!session.inv.cursor_item.empty()) {
                        draw_item_tile(hud, item_atlas, mx - 18.0f, my - 18.0f, 36.0f, session.inv.cursor_item);
                    } else if (hov_stack) {
                        const std::string lbl = hov_stack->label();
                        size_t max_chars = lbl.size();
                        for (const auto& lr : hov_stack->lore) max_chars = std::max(max_chars, lr.size());
                        const float tw = static_cast<float>(std::min<size_t>(max_chars, 42u)) * 8.0f + 14.0f;
                        const float th = static_cast<float>(1 + hov_stack->lore.size()) * 12.0f + 10.0f;
                        const float tx = std::min(mx + 14.0f, static_cast<float>(window.width()) - tw - 8.0f);
                        const float ty = std::max(8.0f, my - th - 6.0f);
                        hud.push_rect(tx, ty, tw, th, 0xEE100820u);
                        hud.push_text(tx + 7.0f, ty + 6.0f, 1.0f, 0xFF88FF88u, lbl);
                        for (size_t li = 0; li < hov_stack->lore.size(); ++li) {
                            std::string_view lsv = hov_stack->lore[li];
                            if (lsv.size() > 42u) lsv = lsv.substr(0, 42u);
                            hud.push_text(tx + 7.0f, ty + 18.0f + static_cast<float>(li) * 12.0f, 1.0f, 0xFFCCCCCCu, lsv);
                        }
                    }
                }
            }

            // Server Switcher panel
            if (switcher_open) {
                const float sw_w = 560.0f;
                const float sw_h = 340.0f;
                const float sw_x = std::floor((static_cast<float>(window.width()) - sw_w) * 0.5f);
                const float sw_y = std::floor((static_cast<float>(window.height()) - sw_h) * 0.5f);
                hud.push_rect(sw_x - 2.0f, sw_y - 2.0f, sw_w + 4.0f, sw_h + 4.0f, 0xFFFFAA66u);
                hud.push_rect(sw_x, sw_y, sw_w, sw_h, 0xEE141820u);
                hud.push_text(sw_x + 14.0f, sw_y + 14.0f, 1.0f, 0xFFFFCC88u, "Server Switcher");
                const size_t vis_n = std::min<size_t>(servers.size(), 9u);
                const float mx = window.cursor_x();
                const float my = window.cursor_y();
                for (size_t i = 0; i < vis_n; ++i) {
                    const float ry = sw_y + 42.0f + static_cast<float>(i) * 28.0f;
                    const bool sel = (static_cast<int>(i) == switcher_sel);
                    const bool hov = (mx >= sw_x + 12.0f && mx <= sw_x + sw_w - 12.0f &&
                                      my >= ry && my <= ry + 24.0f);
                    const uint32_t bg = sel ? 0xEE2B4870u : (hov ? 0xDD25344Cu : 0xCC1E2430u);
                    hud.push_rect(sw_x + 12.0f, ry, sw_w - 24.0f, 24.0f, bg);
                    char row_txt[160];
                    std::snprintf(row_txt, sizeof(row_txt), "%zu. %-24.24s  %s:%u",
                                  i + 1, servers[i].name.c_str(), servers[i].host.c_str(), servers[i].port);
                    hud.push_text(sw_x + 20.0f, ry + 8.0f, 1.0f, (sel || hov) ? 0xFFFFFFFFu : 0xFFCCCCCCu, row_txt);
                }
            }
            if (!offline_bench && !window.is_pointer_locked()) {
                hud.push_cursor(window.cursor_x(), window.cursor_y());
            }
            hud.end_and_draw(window.width(), window.height(), hud_2d_state, &renderer.sky_tiles());
            if (hud.last_quad_count() > 0u) {
                renderer.invalidate_gl_state();
            }
        }
        renderer.mark_frame_complete();

        if (online_mode && session.has_incoming()) {
            session.drain_rx_only(ss::now_ns(), cfg);
        }

        const uint64_t t_before_swap = ss::now_ns();
        const uint64_t input_to_submit_ns = (t_before_swap > t_input_now) ? (t_before_swap - t_input_now) : 0ULL;
        window.swap_buffers();
        const uint64_t t_frame_end = ss::now_ns();
        if (online_mode && session.has_incoming()) {
            session.drain_rx_only(t_frame_end, cfg);
        }

        const uint64_t frame_dt_ns = t_frame_end - t_prev_frame_end;
        t_prev_frame_end = t_frame_end;
        const uint64_t swap_ns = t_frame_end - t_before_swap;

        // Dynamic FPS unfocused throttling, optional --fps-limit, and Reflex-style JIT VSync pacer
        const bool is_unfocused_throttle = (allow_dynamic_fps && !window.is_focused());
        const int target_fps = is_unfocused_throttle ? cfg.unfocused_fps : cfg.fps_limit;
        if (target_fps > 0) {
            const uint64_t target_end = t_frame_start + (1000000000ULL / static_cast<uint64_t>(target_fps));
            for (;;) {
                const uint64_t now = ss::now_ns();
                if (now >= target_end || window.should_close() || g_stop_requested) break;
                const uint64_t rem_ns = target_end - now;
                if (is_unfocused_throttle) {
                    const int wait_ms = static_cast<int>(std::clamp<uint64_t>(rem_ns / 1000000ULL, 1ULL, 8ULL));
                    window.wait_events_timeout_ms(wait_ms);
                    if (online_mode) {
                        session.update(ss::now_ns(), cfg, ss::PlayerInput{}, &world);
                    }
                    if (window.is_focused()) break;
                } else if (rem_ns > 1500000ULL) {
                    const uint64_t sleep_ns = online_mode
                        ? std::min<uint64_t>(rem_ns - 1000000ULL, 4000000ULL)
                        : (rem_ns - 1000000ULL);
                    struct timespec ts{
                        static_cast<time_t>(sleep_ns / 1000000000ULL),
                        static_cast<long>(sleep_ns % 1000000000ULL)
                    };
                    nanosleep(&ts, nullptr);
                    if (online_mode && session.has_incoming()) {
                        session.drain_rx_only(ss::now_ns(), cfg);
                    }
                } else {
                    std::this_thread::yield();
                }
            }
        } else if (const ss::VblankPacer* pacer = window.vblank_pacer()) {
            // Sleep so the next frame samples input as late as possible and still makes its refresh
            const uint64_t work_sample = t_before_swap - t_frame_start;
            ewma_work_ns = (work_sample > ewma_work_ns) ? (ewma_work_ns + work_sample) / 2ULL
                                                        : (ewma_work_ns * 7ULL + work_sample) / 8ULL;
            constexpr int64_t kWakeSlackNs = 150'000;
            constexpr int64_t kMaxSliceNs = 1'000'000;
            const int64_t lock_deadline = static_cast<int64_t>(t_frame_end) + 40'000'000;
            for (;;) {
                const int64_t now = static_cast<int64_t>(ss::now_ns());
                const int64_t wake = pacer->locked()
                    ? pacer->next_submit(now) - static_cast<int64_t>(ewma_work_ns) - kWakeSlackNs
                    : lock_deadline;
                if (now >= wake || window.should_close() || g_stop_requested) break;
                window.wait_events_ns(static_cast<uint64_t>(std::min(wake - now, kMaxSliceNs)));
                if (online_mode && session.has_incoming()) {
                    session.drain_rx_only(ss::now_ns(), cfg);
                }
            }
        }

        if (cfg.benchmark || cfg.auto_quit_seconds > 0.0) {
            if ((t_frame_start - t_loop_start) >= warmup_ns) {
                bench.record(frame_dt_ns, rm.cpu_submit_ns, swap_ns, rm.gpu_elapsed_ns,
                             rm.visible_sections, input_to_submit_ns, rm.sky_fill);
            }
        }
        ++report_frames;
        if (t_frame_end - t_last_report >= 1000000000ULL) {
            const double sec = static_cast<double>(t_frame_end - t_last_report) * 1e-9;
            live_fps = static_cast<double>(report_frames) / sec;
            if (rm.gpu_elapsed_ns > 0) {
                live_gpu_ms = static_cast<double>(rm.gpu_elapsed_ns) * 1e-6;
            }
            if (!offline_bench) {
                const double rss_mib = static_cast<double>(ss::read_rss_kib()) / 1024.0;
                std::printf("[live] %.1f FPS | chunks=%zu quads=%llu vis=%u | gpu=%.3f ms | RSS=%.1f MiB\n",
                            live_fps, world.chunk_count(),
                            static_cast<unsigned long long>(renderer.total_quads()),
                            rm.visible_sections, live_gpu_ms, rss_mib);
            }
            t_last_report = t_frame_end;
            report_frames = 0;
        }
    }

    if (cfg.verify_sky) {
        std::fprintf(stderr, "[verify-sky] frames=%llu bad_pixels=%llu\n",
                     static_cast<unsigned long long>(renderer.verify_sky_frames()),
                     static_cast<unsigned long long>(renderer.verify_sky_bad_pixels()));
        if (renderer.verify_sky_bad_pixels() != 0u || renderer.verify_sky_frames() == 0u) exit_code = 3;
    }
    if (cfg.auto_menu_test && auto_menu_stage != 3) {
        std::fprintf(stderr, "[auto-menu] FAIL stage=%d\n", auto_menu_stage);
        exit_code = 2;
    }
    if (cfg.auto_combat_test && auto_combat_stage != 2) {
        std::fprintf(stderr, "[auto-combat] FAIL stage=%d\n", auto_combat_stage);
        exit_code = 2;
    }

    if (streaming_mode) {
        mesher.stop();
        if (online_mode) {
            const ss::NetStats ns = session.net_stats();
            std::string sb_title;
            std::vector<ss::SidebarLine> sb_lines;
            session.hud_state.build_sidebar(sb_title, sb_lines);
            int32_t self_ping = session.hud_state.lookup_self_ping(cfg.username);
            if (self_ping < 0) self_ping = ns.tcp_rtt_ms;
            std::printf(
                "[net summary] state=%d (%s) | rx=%llu tx=%llu | keepalives=%llu tx_confirms=%llu | "
                "joins=%llu respawns=%llu poslooks=%llu setbacks=%llu ticks=%llu chats=%llu | "
                "open_win=%llu set_slot=%llu win_items=%llu clicks=%llu servers_dat=%zu(%d) | "
                "entities=%zu swings=%llu attacks=%llu digs=%llu places=%llu | "
                "tab=%zu sb_lines=%zu ping=%dms (rtt=%dus min=%dus) audio=%d | "
                "chunks=%zu quads=%llu | pos=(%.2f,%.2f,%.2f)\n",
                static_cast<int>(ns.state), ns.status_text.c_str(),
                static_cast<unsigned long long>(ns.rx_packets),
                static_cast<unsigned long long>(ns.tx_packets),
                static_cast<unsigned long long>(ns.keepalives_echoed),
                static_cast<unsigned long long>(session.tx_confirm_count + ns.tx_confirms_fast_echoed),
                static_cast<unsigned long long>(session.join_count),
                static_cast<unsigned long long>(session.respawn_count),
                static_cast<unsigned long long>(session.poslook_count),
                static_cast<unsigned long long>(session.setback_count),
                static_cast<unsigned long long>(session.ticks_sent),
                static_cast<unsigned long long>(session.chat_count),
                static_cast<unsigned long long>(session.open_window_count),
                static_cast<unsigned long long>(session.set_slot_count),
                static_cast<unsigned long long>(session.window_items_count),
                static_cast<unsigned long long>(session.window_click_sent),
                servers_dat_count, servers_dat_ok ? 1 : 0,
                session.entities.entities.size(),
                static_cast<unsigned long long>(session.swings_sent),
                static_cast<unsigned long long>(session.attacks_sent),
                static_cast<unsigned long long>(session.block_digs_sent),
                static_cast<unsigned long long>(session.block_places_sent),
                session.hud_state.tab_players.size(), sb_lines.size(), self_ping,
                ns.tcp_rtt_us, ns.tcp_min_rtt_us, audio.is_ready() ? 1 : 0,
                world.chunk_count(),
                static_cast<unsigned long long>(renderer.total_quads()),
                session.physics.pos_x, session.physics.pos_y, session.physics.pos_z);
            session.stop();
        }
    }

    if (cfg.benchmark || cfg.auto_quit_seconds > 0.0) {
        const double actual_elapsed_s = static_cast<double>(
            std::max<int64_t>(1, static_cast<int64_t>(ss::now_ns() - t_loop_start - warmup_ns))) * 1e-9;
        const double rss_mib = static_cast<double>(ss::read_rss_kib()) / 1024.0;
        const uint64_t rep_quads = online_mode ? renderer.total_quads() : static_quads;
        const ss::BenchStats stats = bench.finalize(
            actual_elapsed_s, launch_ms, rss_mib, last_draw_calls, rep_quads, arena.mesh_time_ms);
        ss::BenchRecorder::print_summary(stats, cfg.json_output);
    }

    audio.destroy();
    entity_renderer.destroy();
    hud.destroy();
    renderer.destroy();
    window.destroy();
    return exit_code;
}
