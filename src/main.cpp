#include "bench/arena_scene.hpp"
#include "core/bench.hpp"
#include "core/clock.hpp"
#include "core/config.hpp"
#include "core/types.hpp"
#include "game/session.hpp"
#include "platform/wayland_window.hpp"
#include "render/gl_loader.hpp"
#include "render/hud_renderer.hpp"
#include "render/world_renderer.hpp"
#include "world/block_palette.hpp"
#include "world/chunk_mesher.hpp"
#include "world/chunk_world.hpp"

#include <linux/input-event-codes.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {

constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;

}  // namespace

int main(int argc, char** argv) {
    const uint64_t t_launch_start = ss::now_ns();

    ss::Config cfg;
    if (!ss::parse_cli(argc, argv, cfg)) {
        return 0;
    }

    const bool online_mode = !cfg.connect_host.empty();
    ss::ArenaBuildResult arena;
    ss::BlockPalette palette;
    if (online_mode) {
        palette.load_from_local_packs(cfg.pack_dir, cfg.jar_path, cfg.remove_ground_foliage);
    } else {
        arena = ss::build_pvp_arena(cfg.render_distance);
    }

    ss::WaylandWindow window;
    if (!window.create(cfg)) {
        return 1;
    }
    if (!ss::gl::load_all()) {
        return 1;
    }

    const uint32_t max_sections = online_mode
        ? 16384u
        : std::max<uint32_t>(64u, static_cast<uint32_t>(arena.sections.size()) + 64u);
    ss::WorldRenderer renderer;
    if (!renderer.init(window.width(), window.height(), cfg.render_scale, max_sections, online_mode)) {
        return 1;
    }

    ss::HudRenderer hud;
    if (!hud.init()) {
        return 1;
    }

    uint64_t static_quads = arena.quads.size();
    if (!online_mode) {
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
    ss::GameSession session;
    std::vector<ss::ChunkWorld::DirtySnapshot> dirty_snaps;
    std::vector<ss::CompletedMesh> done_meshes;

    if (online_mode) {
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
        session.start(cfg);
    }

    ss::Vec3 eye{0.0f, 70.0f, -28.0f};
    float yaw_deg = 0.0f;
    float pitch_deg = 10.0f;
    if (cfg.benchmark && !online_mode) {
        eval_bench_camera(0.0, eye, yaw_deg, pitch_deg);
    }

    renderer.render_frame(eye, build_view_proj(eye, yaw_deg, pitch_deg), cfg.occlusion_culling);
    window.swap_buffers();
    const double launch_ms = static_cast<double>(ss::now_ns() - t_launch_start) * 1e-6;

    if (!cfg.json_output) {
        std::printf(
            "SlipperSteve M3 | user=%s | %ux%u (scale=%.2f) | fullscreen=%d vsync=%d tearing=%d (active=%d) occ=%d\n"
            "GL: %s | %s | %s\n",
            cfg.username.c_str(), window.width(), window.height(), cfg.render_scale,
            cfg.fullscreen ? 1 : 0, cfg.vsync ? 1 : 0, cfg.tearing ? 1 : 0,
            window.is_tearing_active() ? 1 : 0, cfg.occlusion_culling ? 1 : 0,
            gl_vendor ? gl_vendor : "?", gl_renderer ? gl_renderer : "?", gl_version ? gl_version : "?");
        if (online_mode) {
            std::printf("Connecting to %s:%u | pack_textures=%u | launch=%.2f ms\n",
                        cfg.connect_host.c_str(), cfg.connect_port,
                        palette.loaded_pack_textures, launch_ms);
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
    double live_gpu_ms = 0.0;
    uint32_t last_draw_calls = 0;
    std::vector<ss::KeyEvent> key_events;
    int exit_code = 0;

    bool toggle_sprint = false;
    ss::PlayerInput live_input{};
    uint64_t auto_walk_start_ns = 0;
    const uint64_t auto_walk_ns = static_cast<uint64_t>(cfg.auto_walk_seconds * 1e9);

    while (!window.should_close()) {
        const uint64_t t_frame_start = ss::now_ns();
        const double dt_s = static_cast<double>(t_frame_start - t_prev) * 1e-9;
        t_prev = t_frame_start;

        window.poll_events();
        renderer.resize(window.width(), window.height());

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
            session.update(t_frame_start, cfg, live_input, &world);
            const ss::NetStats nst = session.net_stats();
            if (nst.state == ss::NetState::Failed) {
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

            const size_t snap_budget = (renderer.total_quads() == 0u) ? 64u : 24u;
            world.pop_dirty_snapshots(snap_budget, dirty_snaps);
            const uint32_t gen = world.generation();
            for (auto& snap : dirty_snaps) {
                ss::MeshJob job;
                job.key = snap.key;
                job.generation = gen;
                job.padded = snap.padded;
                mesher.enqueue(std::move(job));
            }

            mesher.drain_completed(64u, done_meshes);
            for (const auto& dm : done_meshes) {
                if (dm.generation == gen) {
                    renderer.upsert_section(dm.key, dm.opaque_quads, dm.translucent_quads, dm.vis_mask);
                }
            }

            if (session.has_spawned) {
                const double alpha = session.tick_alpha();
                const auto lerp_d = [&](double a, double b) {
                    return static_cast<float>(a + (b - a) * alpha);
                };
                eye = {
                    lerp_d(session.physics.prev_pos_x, session.physics.pos_x),
                    lerp_d(session.physics.prev_pos_y, session.physics.pos_y) + session.physics.eye_height(),
                    lerp_d(session.physics.prev_pos_z, session.physics.pos_z),
                };
                yaw_deg = session.physics.yaw;
                pitch_deg = session.physics.pitch;
            }
        }

        if (cfg.auto_quit_seconds > 0.0 && (t_frame_start - t_loop_start) >= auto_quit_ns) {
            break;
        }

        if (cfg.benchmark && !online_mode) {
            const uint64_t since_start = t_frame_start - t_loop_start;
            if (since_start >= warmup_ns + bench_ns) {
                break;
            }
            eval_bench_camera(static_cast<double>(since_start) * 1e-9, eye, yaw_deg, pitch_deg);
        } else {
            window.consume_key_events(key_events);
            for (const ss::KeyEvent& ev : key_events) {
                if (!ev.pressed) continue;
                if (online_mode && !session.is_chat_open()) {
                    if (ev.evdev_code == KEY_T) {
                        session.open_chat("");
                        window.set_chat_open(true);
                        window.unlock_pointer();
                        continue;
                    } else if (ev.evdev_code == KEY_SLASH) {
                        session.open_chat("/");
                        window.set_chat_open(true);
                        window.unlock_pointer();
                        continue;
                    } else if (ev.evdev_code == KEY_F) {
                        toggle_sprint = !toggle_sprint;
                        continue;
                    }
                } else if (online_mode && session.is_chat_open()) {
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
                }
            }

            if (!session.is_chat_open()) {
                double raw_dx = 0.0, raw_dy = 0.0;
                window.consume_mouse_delta(raw_dx, raw_dy);
                if (raw_dx != 0.0 || raw_dy != 0.0) {
                    double dyaw = 0.0, dpitch = 0.0;
                    ss::quantize_vanilla_mouse(raw_dx, raw_dy, cfg.mouse_sensitivity, dyaw, dpitch);
                    if (online_mode) {
                        session.physics.yaw += static_cast<float>(dyaw);
                        session.physics.pitch = std::clamp(
                            session.physics.pitch + static_cast<float>(dpitch), -89.9f, 89.9f);
                        yaw_deg = session.physics.yaw;
                        pitch_deg = session.physics.pitch;
                    } else {
                        yaw_deg += static_cast<float>(dyaw);
                        pitch_deg = std::clamp(pitch_deg + static_cast<float>(dpitch), -89.9f, 89.9f);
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

        const ss::Mat4 vp = build_view_proj(eye, yaw_deg, pitch_deg);
        const ss::RenderFrameMetrics rm = renderer.render_frame(eye, vp, cfg.occlusion_culling);
        if (rm.draw_calls > last_draw_calls) last_draw_calls = rm.draw_calls;

        const bool draw_hud = (!cfg.benchmark || cfg.show_hud_in_bench || online_mode);
        if (draw_hud) {
            hud.begin_frame();
            hud.push_crosshair(window.width(), window.height());

            char line[224];
            if (online_mode) {
                const ss::NetStats ns = session.net_stats();
                std::snprintf(line, sizeof(line),
                              "FPS %.0f | %s | C:%zu Q:%llu V:%u | XYZ %.1f %.1f %.1f",
                              live_fps, ns.status_text.c_str(),
                              world.chunk_count(),
                              static_cast<unsigned long long>(renderer.total_quads()),
                              rm.visible_sections,
                              eye.x, eye.y - 1.62f, eye.z);
            } else {
                std::snprintf(line, sizeof(line), "FPS %.0f | gpu %.2f ms | vis %u | XYZ %.1f %.1f %.1f",
                              live_fps, live_gpu_ms, rm.visible_sections, eye.x, eye.y, eye.z);
            }
            hud.push_rect(8.0f, 8.0f, static_cast<float>(std::strlen(line)) * 8.0f + 12.0f, 16.0f, 0x88000000u);
            hud.push_text(14.0f, 12.0f, 1.0f, 0xFFFFFFFFu, line);

            if (online_mode) {
                const auto& clog = session.chat_log();
                const size_t show_n = std::min<size_t>(clog.size(), 10u);
                const float chat_bottom = static_cast<float>(window.height()) - 38.0f;
                if (show_n > 0) {
                    const float box_h = static_cast<float>(show_n) * 12.0f + 6.0f;
                    hud.push_rect(8.0f, chat_bottom - box_h, 560.0f, box_h, 0x66000000u);
                    size_t idx = clog.size() - show_n;
                    for (size_t row = 0; row < show_n; ++row, ++idx) {
                        std::string_view txt = clog[idx];
                        if (txt.size() > 68u) txt = txt.substr(0, 68u);
                        hud.push_text(12.0f, chat_bottom - box_h + 4.0f + static_cast<float>(row) * 12.0f,
                                      1.0f, 0xFFEEEEEEu, txt);
                    }
                }
                if (session.is_chat_open()) {
                    const float iy = static_cast<float>(window.height()) - 28.0f;
                    hud.push_rect(8.0f, iy, 560.0f, 20.0f, 0xAA000000u);
                    std::string prompt = "> " + session.chat_input() + "_";
                    if (prompt.size() > 68u) prompt = prompt.substr(prompt.size() - 68u);
                    hud.push_text(12.0f, iy + 6.0f, 1.0f, 0xFF88FF88u, prompt);
                }
            }
            hud.end_and_draw(window.width(), window.height());
        }

        const uint64_t t_before_swap = ss::now_ns();
        window.swap_buffers();
        const uint64_t t_frame_end = ss::now_ns();

        const uint64_t frame_dt_ns = t_frame_end - t_frame_start;
        const uint64_t swap_ns = t_frame_end - t_before_swap;

        if (cfg.benchmark || cfg.auto_quit_seconds > 0.0) {
            if ((t_frame_start - t_loop_start) >= warmup_ns) {
                bench.record(frame_dt_ns, rm.cpu_submit_ns, swap_ns, rm.gpu_elapsed_ns, rm.visible_sections);
            }
        }
        ++report_frames;
        if (t_frame_end - t_last_report >= 1000000000ULL) {
            const double sec = static_cast<double>(t_frame_end - t_last_report) * 1e-9;
            live_fps = static_cast<double>(report_frames) / sec;
            live_gpu_ms = static_cast<double>(rm.gpu_elapsed_ns) * 1e-6;
            if (!cfg.benchmark) {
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

    if (online_mode) {
        mesher.stop();
        const ss::NetStats ns = session.net_stats();
        std::printf(
            "[net summary] state=%d (%s) | rx=%llu tx=%llu | keepalives=%llu tx_confirms=%llu | "
            "joins=%llu respawns=%llu poslooks=%llu setbacks=%llu ticks=%llu chats=%llu | chunks=%zu quads=%llu | pos=(%.2f,%.2f,%.2f)\n",
            static_cast<int>(ns.state), ns.status_text.c_str(),
            static_cast<unsigned long long>(ns.rx_packets),
            static_cast<unsigned long long>(ns.tx_packets),
            static_cast<unsigned long long>(ns.keepalives_echoed),
            static_cast<unsigned long long>(session.tx_confirm_count),
            static_cast<unsigned long long>(session.join_count),
            static_cast<unsigned long long>(session.respawn_count),
            static_cast<unsigned long long>(session.poslook_count),
            static_cast<unsigned long long>(session.setback_count),
            static_cast<unsigned long long>(session.ticks_sent),
            static_cast<unsigned long long>(session.chat_count),
            world.chunk_count(),
            static_cast<unsigned long long>(renderer.total_quads()),
            session.physics.pos_x, session.physics.pos_y, session.physics.pos_z);
        session.stop();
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

    hud.destroy();
    renderer.destroy();
    window.destroy();
    return exit_code;
}
