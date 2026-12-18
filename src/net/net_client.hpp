#pragma once

#include "net/packet_framer.hpp"
#include "net/protocol47.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ss {

enum class NetState : int {
    Disconnected = 0,
    Connecting = 1,
    Login = 2,
    Play = 3,
    Failed = 4,
};

struct NetStats {
    NetState state = NetState::Disconnected;
    uint64_t rx_packets = 0;
    uint64_t tx_packets = 0;
    uint64_t keepalives_echoed = 0;
    uint64_t tx_confirms_fast_echoed = 0;
    int32_t compression_threshold = -1;
    int32_t tcp_rtt_ms = 0;
    int32_t tcp_rtt_us = 0;
    int32_t tcp_min_rtt_us = 0;
    std::string status_text;
};

class NetClient {
public:
    NetClient() = default;
    ~NetClient();

    NetClient(const NetClient&) = delete;
    NetClient& operator=(const NetClient&) = delete;

    void start_connect(const std::string& host, uint16_t port, const std::string& username);
    void stop();
    static void prewarm_dns(const std::vector<std::string>& hosts, const std::atomic<bool>& stop_flag);

    void send_packet(const p47::RawPacket& pkt);
    void send_packet_pair(const p47::RawPacket& a, const p47::RawPacket& b);
    void send_packet_batch(const p47::RawPacket* pkts, size_t count);
    void begin_tx_batch();
    void end_tx_batch();
    void flush_tx_batch_now();

    struct ScopedTxBatch {
        NetClient& net;
        explicit ScopedTxBatch(NetClient& n) : net(n) { net.begin_tx_batch(); }
        ~ScopedTxBatch() { net.end_tx_batch(); }
        ScopedTxBatch(const ScopedTxBatch&) = delete;
        ScopedTxBatch& operator=(const ScopedTxBatch&) = delete;
    };

    bool has_incoming() const {
        return rx_ready_.load(std::memory_order_acquire);
    }
    void drain_incoming(RxBatch& out);
    void mark_rx_handled(uint64_t causal_seq) {
        if (causal_seq > 0u) {
            rx_causal_handled_seq_.store(causal_seq, std::memory_order_release);
        }
    }

    uint64_t fast_tx_confirms() const {
        return tx_confirms_fast_echoed_.load(std::memory_order_relaxed);
    }

    NetState state() const {
        return static_cast<NetState>(state_.load(std::memory_order_acquire));
    }
    int32_t tcp_rtt_ms() const {
        return tcp_rtt_ms_.load(std::memory_order_relaxed);
    }
    NetStats stats() const;
    bool is_play() const {
        return static_cast<NetState>(state_.load(std::memory_order_acquire)) == NetState::Play;
    }
    bool is_connected() const {
        const NetState st = static_cast<NetState>(state_.load(std::memory_order_acquire));
        return st == NetState::Login || st == NetState::Play;
    }

private:
    void io_loop();
    void enqueue_tx_locked(int32_t id, const uint8_t* data, size_t len);
    bool send_small_or_enqueue_locked(int32_t id, const uint8_t* data, size_t len, bool& need_epollout);
    bool flush_tx_locked(bool& need_epollout);
    void refresh_tcp_info();
    void wake_io();
    void fail_with(const std::string& msg);

    std::string host_;
    uint16_t port_ = 25565;
    std::string username_;

    int sock_fd_ = -1;
    int wake_fd_ = -1;
    std::atomic<bool> stop_flag_{false};
    std::atomic<int> state_{static_cast<int>(NetState::Disconnected)};
    std::atomic<int32_t> compression_threshold_{-1};
    std::atomic<uint64_t> rx_packets_{0};
    std::atomic<uint64_t> tx_packets_{0};
    std::atomic<uint64_t> keepalives_echoed_{0};
    std::atomic<uint64_t> tx_confirms_fast_echoed_{0};
    std::atomic<int32_t> tcp_rtt_ms_{0};
    std::atomic<int32_t> tcp_rtt_us_{0};
    std::atomic<int32_t> tcp_min_rtt_us_{0};

    std::thread io_thread_;

    mutable std::mutex status_mu_;
    std::string status_text_ = "Idle";

    std::mutex tx_mu_;
    int tx_sock_fd_ = -1;
    std::vector<uint8_t> tx_buf_;
    size_t tx_sent_ = 0;
    int tx_batch_depth_ = 0;
    bool tx_batch_dirty_ = false;
    std::atomic<bool> tx_pending_{false};

    std::mutex rx_mu_;
    RxBatch rx_queue_;
    std::atomic<bool> rx_ready_{false};
    std::atomic<uint64_t> rx_causal_enqueued_seq_{0};
    std::atomic<uint64_t> rx_causal_handled_seq_{0};
};

}  // namespace ss
