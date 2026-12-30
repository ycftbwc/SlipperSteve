#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <vector>

namespace ss {

struct BenchStats {
    uint64_t frames = 0;
    double elapsed_s = 0.0;
    double avg_fps = 0.0;
    double low_1pct_fps = 0.0;
    double low_01pct_fps = 0.0;
    double p50_ms = 0.0;
    double p95_ms = 0.0;
    double p99_ms = 0.0;
    double min_ms = 0.0;
    double max_ms = 0.0;
    double avg_cpu_ms = 0.0;
    double avg_swap_ms = 0.0;
    double avg_gpu_ms = 0.0;
    double avg_lat_ms = 0.0;
    double lat_p50_ms = 0.0;
    double launch_to_first_frame_ms = 0.0;
    double rss_mib = 0.0;
    uint32_t draw_calls = 0;
    uint32_t visible_sections_avg = 0;
    double avg_sky_fill = 0.0;
    uint64_t total_quads = 0;
    double mesh_time_ms = 0.0;
};

class BenchRecorder {
public:
    void reserve(size_t max_frames) {
        frame_ns_.reserve(max_frames);
        lat_ns_.reserve(max_frames);
    }

    void record(uint64_t dt_ns, uint64_t cpu_ns, uint64_t swap_ns, uint64_t gpu_ns_or_zero,
                uint32_t visible_sections, uint64_t input_to_submit_ns = 0, float sky_fill = 1.0f) {
        frame_ns_.push_back(static_cast<double>(dt_ns));
        sum_cpu_ns_ += static_cast<double>(cpu_ns);
        sum_swap_ns_ += static_cast<double>(swap_ns);
        if (gpu_ns_or_zero > 0) {
            sum_gpu_ns_ += static_cast<double>(gpu_ns_or_zero);
            ++gpu_samples_;
        }
        if (input_to_submit_ns > 0) {
            lat_ns_.push_back(static_cast<double>(input_to_submit_ns));
            sum_lat_ns_ += static_cast<double>(input_to_submit_ns);
        }
        sum_vis_sections_ += visible_sections;
        sum_sky_fill_ += static_cast<double>(sky_fill);
    }

    BenchStats finalize(double elapsed_s, double launch_ms, double rss_mib,
                        uint32_t draw_calls, uint64_t total_quads, double mesh_time_ms) const {
        BenchStats s{};
        s.frames = frame_ns_.size();
        s.elapsed_s = elapsed_s;
        s.launch_to_first_frame_ms = launch_ms;
        s.rss_mib = rss_mib;
        s.draw_calls = draw_calls;
        s.total_quads = total_quads;
        s.mesh_time_ms = mesh_time_ms;

        if (frame_ns_.empty() || elapsed_s <= 0.0) {
            return s;
        }

        std::vector<double> sorted = frame_ns_;
        std::sort(sorted.begin(), sorted.end());

        const size_t n = sorted.size();
        double total_ns = 0.0;
        for (double v : sorted) total_ns += v;

        s.avg_fps = static_cast<double>(n) / (total_ns * 1e-9);
        s.min_ms = sorted.front() * 1e-6;
        s.max_ms = sorted.back() * 1e-6;
        s.p50_ms = sorted[n / 2] * 1e-6;
        s.p95_ms = sorted[std::min(n - 1, static_cast<size_t>(n * 0.95))] * 1e-6;
        s.p99_ms = sorted[std::min(n - 1, static_cast<size_t>(n * 0.99))] * 1e-6;

        const size_t tail_1 = std::max<size_t>(1, n / 100);
        double sum_1 = 0.0;
        for (size_t i = n - tail_1; i < n; ++i) sum_1 += sorted[i];
        s.low_1pct_fps = 1e9 / (sum_1 / static_cast<double>(tail_1));

        const size_t tail_01 = std::max<size_t>(1, n / 1000);
        double sum_01 = 0.0;
        for (size_t i = n - tail_01; i < n; ++i) sum_01 += sorted[i];
        s.low_01pct_fps = 1e9 / (sum_01 / static_cast<double>(tail_01));

        s.avg_cpu_ms = (sum_cpu_ns_ / static_cast<double>(n)) * 1e-6;
        s.avg_swap_ms = (sum_swap_ns_ / static_cast<double>(n)) * 1e-6;
        s.avg_gpu_ms = gpu_samples_ > 0 ? (sum_gpu_ns_ / static_cast<double>(gpu_samples_)) * 1e-6 : 0.0;
        if (!lat_ns_.empty()) {
            std::vector<double> sorted_lat = lat_ns_;
            std::sort(sorted_lat.begin(), sorted_lat.end());
            s.avg_lat_ms = (sum_lat_ns_ / static_cast<double>(lat_ns_.size())) * 1e-6;
            s.lat_p50_ms = sorted_lat[sorted_lat.size() / 2] * 1e-6;
        }
        s.avg_sky_fill = sum_sky_fill_ / static_cast<double>(n);
        s.visible_sections_avg = static_cast<uint32_t>(sum_vis_sections_ / n);
        return s;
    }

    static void print_summary(const BenchStats& s, bool json_mode) {
        if (json_mode) {
            std::printf(
                "{\"frames\":%llu,\"elapsed_s\":%.3f,\"avg_fps\":%.1f,\"low_1pct_fps\":%.1f,"
                "\"low_01pct_fps\":%.1f,\"p50_ms\":%.3f,\"p95_ms\":%.3f,\"p99_ms\":%.3f,"
                "\"min_ms\":%.3f,\"max_ms\":%.3f,\"avg_cpu_ms\":%.3f,\"avg_swap_ms\":%.3f,"
                "\"avg_gpu_ms\":%.3f,\"launch_ms\":%.2f,\"rss_mib\":%.2f,\"draw_calls\":%u,"
                "\"vis_sections\":%u,\"total_quads\":%llu,\"mesh_ms\":%.2f,"
                "\"avg_lat_ms\":%.3f,\"lat_p50_ms\":%.3f,\"sky_fill\":%.3f}\n",
                static_cast<unsigned long long>(s.frames), s.elapsed_s, s.avg_fps, s.low_1pct_fps,
                s.low_01pct_fps, s.p50_ms, s.p95_ms, s.p99_ms,
                s.min_ms, s.max_ms, s.avg_cpu_ms, s.avg_swap_ms,
                s.avg_gpu_ms, s.launch_to_first_frame_ms, s.rss_mib, s.draw_calls,
                s.visible_sections_avg, static_cast<unsigned long long>(s.total_quads), s.mesh_time_ms,
                s.avg_lat_ms, s.lat_p50_ms, s.avg_sky_fill);
            return;
        }
        std::printf(
            "\n=== SlipperSteve Benchmark ===\n"
            "Frames       : %llu over %.2f s\n"
            "FPS          : %.1f avg | %.1f (1%% low) | %.1f (0.1%% low)\n"
            "Frame time   : p50=%.3f ms | p95=%.3f ms | p99=%.3f ms | min=%.3f ms | max=%.3f ms\n"
            "Breakdown    : cpu=%.3f ms | swap=%.3f ms | gpu=%.3f ms | lat_p50=%.3f ms\n"
            "World        : %llu quads | %u vis sections/frame | %u draw calls | mesh=%.2f ms\n"
            "Startup/Mem  : launch=%.2f ms | RSS=%.2f MiB\n",
            static_cast<unsigned long long>(s.frames), s.elapsed_s,
            s.avg_fps, s.low_1pct_fps, s.low_01pct_fps,
            s.p50_ms, s.p95_ms, s.p99_ms, s.min_ms, s.max_ms,
            s.avg_cpu_ms, s.avg_swap_ms, s.avg_gpu_ms, s.lat_p50_ms,
            static_cast<unsigned long long>(s.total_quads), s.visible_sections_avg, s.draw_calls, s.mesh_time_ms,
            s.launch_to_first_frame_ms, s.rss_mib);
    }

private:
    std::vector<double> frame_ns_;
    std::vector<double> lat_ns_;
    double sum_cpu_ns_ = 0.0;
    double sum_swap_ns_ = 0.0;
    double sum_gpu_ns_ = 0.0;
    double sum_lat_ns_ = 0.0;
    uint64_t gpu_samples_ = 0;
    uint64_t sum_vis_sections_ = 0;
    double sum_sky_fill_ = 0.0;
};

}  // namespace ss
