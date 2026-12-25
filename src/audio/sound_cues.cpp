#include "audio/sound_cues.hpp"
#include "core/clock.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <dlfcn.h>

namespace ss {

namespace {

constexpr uint32_t kSampleRate = 44100;
constexpr double kTwoPi = 6.28318530717958647692;

struct PaSampleSpec {
    int32_t format;    // PA_SAMPLE_S16LE == 3
    uint32_t rate;
    uint8_t channels;
};

struct PaBufferAttr {
    uint32_t maxlength;
    uint32_t tlength;
    uint32_t prebuf;
    uint32_t minreq;
    uint32_t fragsize;
};

using PaSimpleNewFn = void* (*)(
    const char* server, const char* name, int32_t dir, const char* dev,
    const char* stream_name, const PaSampleSpec* ss,
    const void* map, const PaBufferAttr* attr, int* error);
using PaSimpleWriteFn = int (*)(void* s, const void* data, size_t bytes, int* error);
using PaSimpleFreeFn = void (*)(void* s);

}  // namespace

std::vector<int16_t> generate_cue_pcm(SoundCue cue) {
    double duration_s = 0.045;
    switch (cue) {
        case SoundCue::Hit:   duration_s = 0.045; break;
        case SoundCue::Crit:  duration_s = 0.055; break;
        case SoundCue::Hurt:  duration_s = 0.050; break;
        case SoundCue::Block: duration_s = 0.030; break;
    }

    const size_t active_n = static_cast<size_t>(duration_s * static_cast<double>(kSampleRate));
    constexpr size_t kPadZero = 256;
    std::vector<int16_t> out(active_n + kPadZero, 0);

    for (size_t i = 0; i < active_n; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(kSampleRate);
        const double u = static_cast<double>(i) / static_cast<double>(active_n);
        const double env = std::pow(1.0 - u, 1.8) * std::min(1.0, t / 0.002);
        double sig = 0.0;
        switch (cue) {
            case SoundCue::Hit: {
                const double f = 680.0 - 320.0 * u;
                sig = (0.65 * std::sin(kTwoPi * f * t) + 0.35 * std::sin(kTwoPi * 1120.0 * t)) * env * 0.45;
                break;
            }
            case SoundCue::Crit: {
                const double f1 = 920.0 + 380.0 * (1.0 - u);
                const double f2 = 1480.0;
                sig = (0.55 * std::sin(kTwoPi * f1 * t) + 0.45 * std::sin(kTwoPi * f2 * t)) * env * 0.50;
                break;
            }
            case SoundCue::Hurt: {
                const double f = 210.0 - 110.0 * u;
                sig = (0.75 * std::sin(kTwoPi * f * t) + 0.25 * std::sin(kTwoPi * 95.0 * t)) * env * 0.50;
                break;
            }
            case SoundCue::Block: {
                const double f = 440.0 + 180.0 * (1.0 - u);
                sig = std::sin(kTwoPi * f * t) * env * 0.38;
                break;
            }
        }
        const int s = static_cast<int>(std::clamp(sig * 32767.0, -32767.0, 32767.0));
        out[i] = static_cast<int16_t>(s);
    }
    return out;
}

SoundCueEngine::~SoundCueEngine() {
    destroy();
}

bool SoundCueEngine::init(bool enabled) {
    destroy();
    if (!enabled) return false;

    for (uint64_t& t : last_cue_ns_) t = 0u;
    stop_.store(false, std::memory_order_release);
    write_idx_.store(0, std::memory_order_release);
    read_idx_.store(0, std::memory_order_release);
    ready_.store(false, std::memory_order_release);
    worker_ = std::thread(&SoundCueEngine::worker_loop, this);
    return true;
}

void SoundCueEngine::destroy() {
    stop_.store(true, std::memory_order_release);
    ready_.store(false, std::memory_order_release);
    wake_cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void SoundCueEngine::play(SoundCue cue) {
    if (!ready_.load(std::memory_order_acquire)) return;
    const uint8_t ci = std::min<uint8_t>(static_cast<uint8_t>(cue), 3u);
    const uint64_t now = now_ns();
    constexpr uint64_t kCooldownNs = 25000000ULL;
    if (last_cue_ns_[ci] != 0u && now >= last_cue_ns_[ci] && (now - last_cue_ns_[ci]) < kCooldownNs) {
        return;
    }
    const uint32_t w = write_idx_.load(std::memory_order_relaxed);
    const uint32_t r = read_idx_.load(std::memory_order_acquire);
    if (w - r >= kRingSize) return;
    last_cue_ns_[ci] = now;
    ring_[w % kRingSize].store(ci, std::memory_order_relaxed);
    write_idx_.store(w + 1u, std::memory_order_release);
    if (wake_mu_.try_lock()) {
        wake_cv_.notify_one();
        wake_mu_.unlock();
    }
}

void SoundCueEngine::worker_loop() {
    pcm_[0] = generate_cue_pcm(SoundCue::Hit);
    pcm_[1] = generate_cue_pcm(SoundCue::Crit);
    pcm_[2] = generate_cue_pcm(SoundCue::Hurt);
    pcm_[3] = generate_cue_pcm(SoundCue::Block);

    if (stop_.load(std::memory_order_acquire)) return;

    void* lib = dlopen("libpulse-simple.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (!lib) {
        ready_.store(false, std::memory_order_release);
        return;
    }
    auto fn_new = reinterpret_cast<PaSimpleNewFn>(dlsym(lib, "pa_simple_new"));
    auto fn_write = reinterpret_cast<PaSimpleWriteFn>(dlsym(lib, "pa_simple_write"));
    auto fn_free = reinterpret_cast<PaSimpleFreeFn>(dlsym(lib, "pa_simple_free"));
    if (!fn_new || !fn_write || !fn_free) {
        dlclose(lib);
        ready_.store(false, std::memory_order_release);
        return;
    }

    const PaSampleSpec spec{3, kSampleRate, 1};
    const PaBufferAttr attr{4096u, 1764u, ~0u, 441u, ~0u};
    int err = 0;
    void* pa = fn_new(nullptr, "SlipperSteve", 1, nullptr, "PvP Cues", &spec, nullptr, &attr, &err);
    if (!pa) {
        dlclose(lib);
        ready_.store(false, std::memory_order_release);
        return;
    }
    ready_.store(true, std::memory_order_release);

    while (!stop_.load(std::memory_order_acquire)) {
        const uint32_t r = read_idx_.load(std::memory_order_relaxed);
        const uint32_t w = write_idx_.load(std::memory_order_acquire);
        if (r != w) {
            const uint8_t idx = std::min<uint8_t>(ring_[r % kRingSize].load(std::memory_order_relaxed), 3u);
            read_idx_.store(r + 1u, std::memory_order_release);
            const auto& buf = pcm_[idx];
            if (!buf.empty()) {
                fn_write(pa, buf.data(), buf.size() * sizeof(int16_t), &err);
            }
            continue;
        }
        std::unique_lock<std::mutex> lk(wake_mu_);
        wake_cv_.wait_for(lk, std::chrono::milliseconds(15));
    }

    fn_free(pa);
    dlclose(lib);
}

}  // namespace ss
