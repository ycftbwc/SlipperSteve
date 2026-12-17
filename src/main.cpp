#include "bench/arena_scene.hpp"
#include "core/bench.hpp"
#include "core/clock.hpp"
#include "core/config.hpp"
#include "core/types.hpp"
#include "platform/wayland_window.hpp"
#include "render/gl_loader.hpp"
#include "render/world_renderer.hpp"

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

    ss::ArenaBuildResult arena = ss::build_pvp_arena(cfg.render_distance);

    ss::WaylandWindow window;
    if (!window.create(cfg)) {
        return 1;
    }
    if (!ss::gl::load_all()) {
        return 1;
    }

    const uint32_t max_sections = std::max<uint32_t>(64u, static_cast<uint32_t>(arena.sections.size()) + 64u);
    ss::WorldRenderer renderer;
    if (!renderer.init(window.width(), window.height(), cfg.render_scale, max_sections)) {
        return 1;
    }

    const uint64_t total_quads = arena.quads.size();
    renderer.upload_static_world(arena.quads, arena.sections);
    std::vector<ss::PackedQuad>().swap(arena.quads);
    std::vector<ss::SectionMeshInfo>().swap(arena.sections);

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
        // Aim toward central PvP arena (0, 66, 0)
        const ss::Vec3 dir = ss::normalize(ss::Vec3{-eye.x, 66.0f - eye.y, -eye.z});
        yaw_deg = std::atan2(-dir.x, dir.z) / kDegToRad;
        pitch_deg = -std::asin(std::clamp(dir.y, -0.999f, 0.999f)) / kDegToRad;
    };

    // First frame to capture cold launch_to_first_frame_ms
    ss::Vec3 eye{0.0f, 70.0f, -28.0f};
    float yaw_deg = 0.0f;
    float pitch_deg = 10.0f;
    if (cfg.benchmark) {
        eval_bench_camera(0.0, eye, yaw_deg, pitch_deg);
    }

    renderer.render_frame(eye, build_view_proj(eye, yaw_deg, pitch_deg));
    window.swap_buffers();
    const double launch_ms = static_cast<double>(ss::now_ns() - t_launch_start) * 1e-6;

    if (!cfg.json_output) {
        std::printf(
            "SlipperSteve M1 | user=%s | %ux%u (scale=%.2f) | fullscreen=%d vsync=%d tearing=%d (active=%d)\n"
            "GL: %s | %s | %s\n"
            "World: chunks=%d (%u non-empty sections, %llu greedy quads, meshed in %.2f ms) | launch=%.2f ms\n",
            cfg.username.c_str(), window.width(), window.height(), cfg.render_scale,
            cfg.fullscreen ? 1 : 0, cfg.vsync ? 1 : 0, cfg.tearing ? 1 : 0,
            window.is_tearing_active() ? 1 : 0,
            gl_vendor ? gl_vendor : "?", gl_renderer ? gl_renderer : "?", gl_version ? gl_version : "?",
            cfg.render_distance, renderer.total_sections(),
            static_cast<unsigned long long>(total_quads), arena.mesh_time_ms, launch_ms);
        if (!cfg.benchmark) {
            std::printf("Interactive mode: click to lock mouse, WASD+Space/Shift move, Ctrl sprint, Esc unlock/quit\n");
        }
    }

    ss::BenchRecorder bench;
    if (cfg.benchmark) {
        bench.reserve(250000);
    }

    const uint64_t t_loop_start = ss::now_ns();
    const uint64_t warmup_ns = static_cast<uint64_t>(cfg.bench_warmup_seconds * 1e9);
    const uint64_t bench_ns = static_cast<uint64_t>(cfg.bench_seconds * 1e9);

    uint64_t t_prev = t_loop_start;
    uint64_t t_last_report = t_loop_start;
    uint64_t report_frames = 0;
    uint32_t last_draw_calls = 0;

    while (!window.should_close()) {
        const uint64_t t_frame_start = ss::now_ns();
        const double dt_s = static_cast<double>(t_frame_start - t_prev) * 1e-9;
        t_prev = t_frame_start;

        window.poll_events();
        renderer.resize(window.width(), window.height());

        if (cfg.benchmark) {
            const uint64_t since_start = t_frame_start - t_loop_start;
            if (since_start >= warmup_ns + bench_ns) {
                break;
            }
            const double cam_t = static_cast<double>(since_start) * 1e-9;
            eval_bench_camera(cam_t, eye, yaw_deg, pitch_deg);
        } else {
            double raw_dx = 0.0, raw_dy = 0.0;
            window.consume_mouse_delta(raw_dx, raw_dy);
            if (raw_dx != 0.0 || raw_dy != 0.0) {
                double dyaw = 0.0, dpitch = 0.0;
                ss::quantize_vanilla_mouse(raw_dx, raw_dy, cfg.mouse_sensitivity, dyaw, dpitch);
                yaw_deg += static_cast<float>(dyaw);
                pitch_deg = std::clamp(pitch_deg + static_cast<float>(dpitch), -89.9f, 89.9f);
            }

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
            const float len2 = ss::dot(move, move);
            if (len2 > 1e-6f) {
                move = ss::normalize(move) * (speed * static_cast<float>(dt_s));
                eye = eye + move;
            }
        }

        const ss::Mat4 vp = build_view_proj(eye, yaw_deg, pitch_deg);
        const ss::RenderFrameMetrics rm = renderer.render_frame(eye, vp);
        if (rm.draw_calls > last_draw_calls) last_draw_calls = rm.draw_calls;

        const uint64_t t_before_swap = ss::now_ns();
        window.swap_buffers();
        const uint64_t t_frame_end = ss::now_ns();

        const uint64_t frame_dt_ns = t_frame_end - t_frame_start;
        const uint64_t swap_ns = t_frame_end - t_before_swap;

        if (cfg.benchmark) {
            if ((t_frame_start - t_loop_start) >= warmup_ns) {
                bench.record(frame_dt_ns, rm.cpu_submit_ns, swap_ns, rm.gpu_elapsed_ns, rm.visible_sections);
            }
        } else {
            ++report_frames;
            if (t_frame_end - t_last_report >= 1000000000ULL) {
                const double sec = static_cast<double>(t_frame_end - t_last_report) * 1e-9;
                const double fps = static_cast<double>(report_frames) / sec;
                const double rss_mib = static_cast<double>(ss::read_rss_kib()) / 1024.0;
                std::printf("[live] %.1f FPS | vis=%u | gpu=%.3f ms | RSS=%.1f MiB | lock=%d\n",
                            fps, rm.visible_sections, static_cast<double>(rm.gpu_elapsed_ns) * 1e-6,
                            rss_mib, window.is_pointer_locked() ? 1 : 0);
                t_last_report = t_frame_end;
                report_frames = 0;
            }
        }
    }

    if (cfg.benchmark) {
        const double actual_elapsed_s = static_cast<double>(
            std::max<int64_t>(1, static_cast<int64_t>(ss::now_ns() - t_loop_start - warmup_ns))) * 1e-9;
        const double rss_mib = static_cast<double>(ss::read_rss_kib()) / 1024.0;
        const ss::BenchStats stats = bench.finalize(
            actual_elapsed_s, launch_ms, rss_mib, last_draw_calls, total_quads, arena.mesh_time_ms);
        ss::BenchRecorder::print_summary(stats, cfg.json_output);
    }

    renderer.destroy();
    window.destroy();
    return 0;
}
