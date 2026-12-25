#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace ss {

enum class SoundCue : uint8_t {
    Hit = 0,
    Crit = 1,
    Hurt = 2,
    Block = 3,
};

/// Generates crisp 44.1 kHz 16-bit mono PCM waveforms for Hit/Crit/Hurt/Block cues.
std::vector<int16_t> generate_cue_pcm(SoundCue cue);

/// Asynchronous zero-blocking hit/block audio cue engine using dlopen(libpulse-simple.so.0).
class SoundCueEngine {
public:
    SoundCueEngine() = default;
    ~SoundCueEngine();

    SoundCueEngine(const SoundCueEngine&) = delete;
    SoundCueEngine& operator=(const SoundCueEngine&) = delete;

    bool init(bool enabled);
    void destroy();

    void play(SoundCue cue);
    bool is_ready() const { return ready_.load(std::memory_order_acquire); }

private:
    void worker_loop();

    static constexpr uint32_t kRingSize = 16;

    std::atomic<bool> ready_{false};
    std::atomic<bool> stop_{false};
    std::atomic<uint32_t> write_idx_{0};
    std::atomic<uint32_t> read_idx_{0};
    std::atomic<uint8_t> ring_[kRingSize]{};

    std::vector<int16_t> pcm_[4];
    uint64_t last_cue_ns_[4]{};
    std::mutex wake_mu_;
    std::condition_variable wake_cv_;
    std::thread worker_;
};

}  // namespace ss
