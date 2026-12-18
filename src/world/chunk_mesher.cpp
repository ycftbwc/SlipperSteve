#include "world/chunk_mesher.hpp"

#include <cstring>
#include <sched.h>
#include <sys/resource.h>

namespace ss {

namespace {

inline void emit_greedy_mask_world(
    uint32_t* mask,
    uint32_t slice,
    uint32_t face,
    std::vector<PackedQuad>& out) {
    for (uint32_t v = 0; v < 16u; ++v) {
        for (uint32_t u = 0; u < 16u;) {
            const uint32_t color = mask[v * 16u + u];
            if (color == 0u) {
                ++u;
                continue;
            }
            uint32_t w = 1u;
            while (u + w < 16u && mask[v * 16u + (u + w)] == color) ++w;

            uint32_t h = 1u;
            while (v + h < 16u) {
                bool match = true;
                const uint32_t* row = &mask[(v + h) * 16u + u];
                for (uint32_t k = 0; k < w; ++k) {
                    if (row[k] != color) {
                        match = false;
                        break;
                    }
                }
                if (!match) break;
                ++h;
            }

            uint32_t x = 0, y = 0, z = 0;
            switch (face) {
                case FACE_POS_X: x = slice; y = u;     z = v;     break;
                case FACE_NEG_X: x = slice; y = v;     z = u;     break;
                case FACE_POS_Y: x = v;     y = slice; z = u;     break;
                case FACE_NEG_Y: x = u;     y = slice; z = v;     break;
                case FACE_POS_Z: x = u;     y = v;     z = slice; break;
                case FACE_NEG_Z: x = v;     y = u;     z = slice; break;
                default: break;
            }
            out.push_back(pack_quad(x, y, z, w, h, face, 0u, 0u, color));
            for (uint32_t dv = 0; dv < h; ++dv) {
                std::memset(&mask[(v + dv) * 16u + u], 0, w * sizeof(uint32_t));
            }
            u += w;
        }
    }
}

}  // namespace

uint64_t compute_section_visibility(const PaddedSection& sec, const BlockPalette& pal) {
    uint8_t visited[4096]{};
    uint16_t bfs_q[4096];
    uint64_t vis_mask = 0;

    auto cell_idx = [](int x, int y, int z) -> uint16_t {
        return static_cast<uint16_t>((y << 8) | (z << 4) | x);
    };

    for (int sy = 0; sy < 16; ++sy) {
        for (int sz = 0; sz < 16; ++sz) {
            for (int sx = 0; sx < 16; ++sx) {
                if (sx != 0 && sx != 15 && sy != 0 && sy != 15 && sz != 0 && sz != 15) continue;
                const uint16_t start_id = cell_idx(sx, sy, sz);
                if (visited[start_id]) continue;
                const uint16_t st = sec.blocks[PaddedSection::index(sx + 1, sy + 1, sz + 1)];
                if (pal.kind_for_state(st) == BLK_KIND_OPAQUE) continue;

                uint8_t faces_touched = 0;
                int head = 0, tail = 0;
                visited[start_id] = 1;
                bfs_q[tail++] = start_id;

                while (head < tail) {
                    const uint16_t cur = bfs_q[head++];
                    const int x = cur & 15;
                    const int z = (cur >> 4) & 15;
                    const int y = (cur >> 8) & 15;

                    if (x == 15) faces_touched |= (1u << FACE_POS_X);
                    if (x == 0)  faces_touched |= (1u << FACE_NEG_X);
                    if (y == 15) faces_touched |= (1u << FACE_POS_Y);
                    if (y == 0)  faces_touched |= (1u << FACE_NEG_Y);
                    if (z == 15) faces_touched |= (1u << FACE_POS_Z);
                    if (z == 0)  faces_touched |= (1u << FACE_NEG_Z);

                    auto try_push = [&](int nx, int ny, int nz) {
                        if (nx < 0 || nx >= 16 || ny < 0 || ny >= 16 || nz < 0 || nz >= 16) return;
                        const uint16_t nid = cell_idx(nx, ny, nz);
                        if (visited[nid]) return;
                        const uint16_t nst = sec.blocks[PaddedSection::index(nx + 1, ny + 1, nz + 1)];
                        if (pal.kind_for_state(nst) == BLK_KIND_OPAQUE) return;
                        visited[nid] = 1;
                        bfs_q[tail++] = nid;
                    };
                    try_push(x + 1, y, z);
                    try_push(x - 1, y, z);
                    try_push(x, y + 1, z);
                    try_push(x, y - 1, z);
                    try_push(x, y, z + 1);
                    try_push(x, y, z - 1);
                }

                for (int f1 = 0; f1 < 6; ++f1) {
                    if ((faces_touched & (1u << f1)) == 0) continue;
                    for (int f2 = 0; f2 < 6; ++f2) {
                        if (faces_touched & (1u << f2)) {
                            vis_mask |= (1ULL << (f1 * 6 + f2));
                        }
                    }
                }
            }
        }
    }
    return vis_mask;
}

void greedy_mesh_section_world(
    const PaddedSection& sec,
    const BlockPalette& pal,
    std::vector<PackedQuad>& out_opaque,
    std::vector<PackedQuad>& out_translucent) {
    uint32_t mask_op[16 * 16];
    uint32_t mask_tr[16 * 16];

    auto eval_face = [&](uint16_t st, uint16_t nst, uint32_t& op_out, uint32_t& tr_out, bool& any_op, bool& any_tr) {
        const uint8_t k = pal.kind_for_state(st);
        if (k == BLK_KIND_AIR) {
            op_out = 0u;
            tr_out = 0u;
            return;
        }
        const uint8_t nk = pal.kind_for_state(nst);
        if (k == BLK_KIND_OPAQUE) {
            const uint32_t c = (nk != BLK_KIND_OPAQUE) ? pal.color_for_state(st) : 0u;
            op_out = c;
            tr_out = 0u;
            any_op |= (c != 0u);
        } else {  // BLK_KIND_TRANSLUCENT
            const bool show = (nk == BLK_KIND_AIR) || (nk == BLK_KIND_TRANSLUCENT && (st >> 4) != (nst >> 4));
            const uint32_t c = show ? pal.color_for_state(st) : 0u;
            op_out = 0u;
            tr_out = c;
            any_tr |= (c != 0u);
        }
    };

    // +X / -X
    for (uint32_t x = 0; x < 16u; ++x) {
        const int px = static_cast<int>(x) + 1;
        bool any_op = false, any_tr = false;
        for (uint32_t z = 0; z < 16u; ++z) {
            for (uint32_t y = 0; y < 16u; ++y) {
                const uint16_t st = sec.blocks[PaddedSection::index(px, static_cast<int>(y) + 1, static_cast<int>(z) + 1)];
                const uint16_t nst = sec.blocks[PaddedSection::index(px + 1, static_cast<int>(y) + 1, static_cast<int>(z) + 1)];
                eval_face(st, nst, mask_op[z * 16u + y], mask_tr[z * 16u + y], any_op, any_tr);
            }
        }
        if (any_op) emit_greedy_mask_world(mask_op, x, FACE_POS_X, out_opaque);
        if (any_tr) emit_greedy_mask_world(mask_tr, x, FACE_POS_X, out_translucent);

        any_op = false; any_tr = false;
        for (uint32_t y = 0; y < 16u; ++y) {
            for (uint32_t z = 0; z < 16u; ++z) {
                const uint16_t st = sec.blocks[PaddedSection::index(px, static_cast<int>(y) + 1, static_cast<int>(z) + 1)];
                const uint16_t nst = sec.blocks[PaddedSection::index(px - 1, static_cast<int>(y) + 1, static_cast<int>(z) + 1)];
                eval_face(st, nst, mask_op[y * 16u + z], mask_tr[y * 16u + z], any_op, any_tr);
            }
        }
        if (any_op) emit_greedy_mask_world(mask_op, x, FACE_NEG_X, out_opaque);
        if (any_tr) emit_greedy_mask_world(mask_tr, x, FACE_NEG_X, out_translucent);
    }

    // +Y / -Y
    for (uint32_t y = 0; y < 16u; ++y) {
        const int py = static_cast<int>(y) + 1;
        bool any_op = false, any_tr = false;
        for (uint32_t x = 0; x < 16u; ++x) {
            for (uint32_t z = 0; z < 16u; ++z) {
                const uint16_t st = sec.blocks[PaddedSection::index(static_cast<int>(x) + 1, py, static_cast<int>(z) + 1)];
                const uint16_t nst = sec.blocks[PaddedSection::index(static_cast<int>(x) + 1, py + 1, static_cast<int>(z) + 1)];
                eval_face(st, nst, mask_op[x * 16u + z], mask_tr[x * 16u + z], any_op, any_tr);
            }
        }
        if (any_op) emit_greedy_mask_world(mask_op, y, FACE_POS_Y, out_opaque);
        if (any_tr) emit_greedy_mask_world(mask_tr, y, FACE_POS_Y, out_translucent);

        any_op = false; any_tr = false;
        for (uint32_t z = 0; z < 16u; ++z) {
            for (uint32_t x = 0; x < 16u; ++x) {
                const uint16_t st = sec.blocks[PaddedSection::index(static_cast<int>(x) + 1, py, static_cast<int>(z) + 1)];
                const uint16_t nst = sec.blocks[PaddedSection::index(static_cast<int>(x) + 1, py - 1, static_cast<int>(z) + 1)];
                eval_face(st, nst, mask_op[z * 16u + x], mask_tr[z * 16u + x], any_op, any_tr);
            }
        }
        if (any_op) emit_greedy_mask_world(mask_op, y, FACE_NEG_Y, out_opaque);
        if (any_tr) emit_greedy_mask_world(mask_tr, y, FACE_NEG_Y, out_translucent);
    }

    // +Z / -Z
    for (uint32_t z = 0; z < 16u; ++z) {
        const int pz = static_cast<int>(z) + 1;
        bool any_op = false, any_tr = false;
        for (uint32_t y = 0; y < 16u; ++y) {
            for (uint32_t x = 0; x < 16u; ++x) {
                const uint16_t st = sec.blocks[PaddedSection::index(static_cast<int>(x) + 1, static_cast<int>(y) + 1, pz)];
                const uint16_t nst = sec.blocks[PaddedSection::index(static_cast<int>(x) + 1, static_cast<int>(y) + 1, pz + 1)];
                eval_face(st, nst, mask_op[y * 16u + x], mask_tr[y * 16u + x], any_op, any_tr);
            }
        }
        if (any_op) emit_greedy_mask_world(mask_op, z, FACE_POS_Z, out_opaque);
        if (any_tr) emit_greedy_mask_world(mask_tr, z, FACE_POS_Z, out_translucent);

        any_op = false; any_tr = false;
        for (uint32_t x = 0; x < 16u; ++x) {
            for (uint32_t y = 0; y < 16u; ++y) {
                const uint16_t st = sec.blocks[PaddedSection::index(static_cast<int>(x) + 1, static_cast<int>(y) + 1, pz)];
                const uint16_t nst = sec.blocks[PaddedSection::index(static_cast<int>(x) + 1, static_cast<int>(y) + 1, pz - 1)];
                eval_face(st, nst, mask_op[x * 16u + y], mask_tr[x * 16u + y], any_op, any_tr);
            }
        }
        if (any_op) emit_greedy_mask_world(mask_op, z, FACE_NEG_Z, out_opaque);
        if (any_tr) emit_greedy_mask_world(mask_tr, z, FACE_NEG_Z, out_translucent);
    }
}

ChunkMesherPool::~ChunkMesherPool() {
    stop();
}

void ChunkMesherPool::start(const BlockPalette* palette, size_t num_threads) {
    stop();
    palette_ = palette;
    stop_flag_.store(false, std::memory_order_release);
    workers_.reserve(num_threads);
    for (size_t i = 0; i < num_threads; ++i) {
        workers_.emplace_back(&ChunkMesherPool::worker_loop, this);
    }
}

void ChunkMesherPool::stop() {
    stop_flag_.store(true, std::memory_order_release);
    job_cv_.notify_all();
    for (auto& th : workers_) {
        if (th.joinable()) th.join();
    }
    workers_.clear();
    clear_queues();
}

void ChunkMesherPool::clear_queues() {
    {
        std::lock_guard<std::mutex> lk(job_mu_);
        job_queue_.clear();
    }
    {
        std::lock_guard<std::mutex> lk(done_mu_);
        done_queue_.clear();
    }
}

void ChunkMesherPool::enqueue(MeshJob&& job) {
    {
        std::lock_guard<std::mutex> lk(job_mu_);
        job_queue_.push_back(std::move(job));
    }
    job_cv_.notify_one();
}

void ChunkMesherPool::drain_completed(size_t max_count, std::vector<CompletedMesh>& out) {
    out.clear();
    std::lock_guard<std::mutex> lk(done_mu_);
    while (!done_queue_.empty() && out.size() < max_count) {
        out.push_back(std::move(done_queue_.front()));
        done_queue_.pop_front();
    }
}

size_t ChunkMesherPool::pending_jobs() const {
    std::lock_guard<std::mutex> lk(job_mu_);
    return job_queue_.size();
}

void ChunkMesherPool::worker_loop() {
    setpriority(PRIO_PROCESS, 0, 10);
#ifdef SCHED_BATCH
    {
        struct sched_param sp{};
        sched_setscheduler(0, SCHED_BATCH, &sp);
    }
#endif
    while (true) {
        MeshJob job;
        {
            std::unique_lock<std::mutex> lk(job_mu_);
            job_cv_.wait(lk, [&]() {
                return stop_flag_.load(std::memory_order_acquire) || !job_queue_.empty();
            });
            if (stop_flag_.load(std::memory_order_acquire)) break;
            job = std::move(job_queue_.front());
            job_queue_.pop_front();
        }

        CompletedMesh done;
        done.key = job.key;
        done.generation = job.generation;
        done.opaque_quads.reserve(256);
        done.vis_mask = compute_section_visibility(job.padded, *palette_);
        greedy_mesh_section_world(job.padded, *palette_, done.opaque_quads, done.translucent_quads);

        {
            std::lock_guard<std::mutex> lk(done_mu_);
            done_queue_.push_back(std::move(done));
        }
    }
}

}  // namespace ss
