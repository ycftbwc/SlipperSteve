#pragma once

#include "core/types.hpp"
#include "world/block_palette.hpp"
#include "world/chunk_world.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace ss {

// Computes a 6x6 face-connectivity visibility mask (bits f1*6 + f2).
// Bit is 1 iff a path of non-opaque blocks connects face f1 to face f2 inside the 16x16x16 section.
uint64_t compute_section_visibility(const PaddedSection& sec, const BlockPalette& pal);

// Greedy-meshes a 16x16x16 section into separate opaque and translucent PackedQuad lists.
// `out_far` receives the same opaque surface with softened colors and fewer quads, for distant sections.
void greedy_mesh_section_world(
    const PaddedSection& sec,
    const BlockPalette& pal,
    std::vector<PackedQuad>& out_opaque,
    std::vector<PackedQuad>& out_translucent,
    std::vector<PackedQuad>* out_far = nullptr);

struct MeshJob {
    SectionKey key;
    uint32_t generation = 0;
    PaddedSection padded;
};

struct CompletedMesh {
    SectionKey key;
    uint32_t generation = 0;
    uint64_t vis_mask = 0;
    std::vector<PackedQuad> opaque_quads;
    std::vector<PackedQuad> translucent_quads;
    std::vector<PackedQuad> far_quads;  // empty when simplifying would not pay off
};

class ChunkMesherPool {
public:
    ChunkMesherPool() = default;
    ~ChunkMesherPool();

    ChunkMesherPool(const ChunkMesherPool&) = delete;
    ChunkMesherPool& operator=(const ChunkMesherPool&) = delete;

    void start(const BlockPalette* palette, size_t num_threads = 2);
    void stop();

    void enqueue(MeshJob&& job);
    void clear_queues();
    void drain_completed(size_t max_count, std::vector<CompletedMesh>& out);
    size_t pending_jobs() const;

private:
    void worker_loop();

    const BlockPalette* palette_ = nullptr;
    std::atomic<bool> stop_flag_{false};
    std::vector<std::thread> workers_;

    mutable std::mutex job_mu_;
    std::condition_variable job_cv_;
    std::deque<MeshJob> job_queue_;

    std::mutex done_mu_;
    std::deque<CompletedMesh> done_queue_;
};

}  // namespace ss
