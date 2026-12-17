#pragma once

#include <cstdint>
#include <vector>

namespace ss {

struct QuadAlloc {
    uint32_t offset = 0;
    uint32_t capacity = 0;
    uint8_t cls = 0xFF;
    bool valid() const { return capacity > 0; }
};

// O(1) segregated-size-class quad allocator managing GPU SSBO offsets (no heap allocs per draw).
class QuadPool {
public:
    static constexpr uint32_t kNumClasses = 9;
    static constexpr uint32_t kClassCaps[kNumClasses] = {
        64u, 128u, 256u, 512u, 1024u, 2048u, 4096u, 8192u, 16384u};

    explicit QuadPool(uint32_t total_capacity = 3145728u) : total_cap_(total_capacity) {
        for (auto& fl : free_list_) fl.reserve(256);
    }

    void reset(uint32_t total_capacity = 0) {
        if (total_capacity > 0) total_cap_ = total_capacity;
        for (auto& fl : free_list_) fl.clear();
        bump_ = 0;
        used_quads_ = 0;
    }

    QuadAlloc alloc(uint32_t count) {
        if (count == 0u || count > kClassCaps[kNumClasses - 1u]) return {};

        uint8_t cls = 0;
        while (cls + 1u < kNumClasses && kClassCaps[cls] < count) ++cls;
        const uint32_t cap = kClassCaps[cls];

        if (!free_list_[cls].empty()) {
            const uint32_t off = free_list_[cls].back();
            free_list_[cls].pop_back();
            used_quads_ += cap;
            return {off, cap, cls};
        }

        if (bump_ + cap <= total_cap_) {
            const uint32_t off = bump_;
            bump_ += cap;
            used_quads_ += cap;
            return {off, cap, cls};
        }

        // Split a larger free block if bump space is exhausted
        for (uint8_t k = cls + 1u; k < kNumClasses; ++k) {
            if (free_list_[k].empty()) continue;
            const uint32_t off = free_list_[k].back();
            free_list_[k].pop_back();
            for (uint8_t s = k; s > cls; --s) {
                const uint32_t half = kClassCaps[s - 1u];
                free_list_[s - 1u].push_back(off + half);
            }
            used_quads_ += cap;
            return {off, cap, cls};
        }

        return {};
    }

    void free(QuadAlloc a) {
        if (!a.valid() || a.cls >= kNumClasses) return;
        used_quads_ -= a.capacity;
        free_list_[a.cls].push_back(a.offset);
    }

    uint32_t capacity() const { return total_cap_; }
    uint32_t used_quads() const { return used_quads_; }
    uint32_t bump_cursor() const { return bump_; }

private:
    uint32_t total_cap_ = 3145728u;
    uint32_t bump_ = 0;
    uint32_t used_quads_ = 0;
    std::vector<uint32_t> free_list_[kNumClasses];
};

}  // namespace ss
