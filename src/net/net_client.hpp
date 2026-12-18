#pragma once

#include "net/packet_framer.hpp"
#include "net/protocol47.hpp"

#include <atomic>
#include <cstdint>
#include <deque>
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
    int32_t compression_threshold = -1;
    int32_t tcp_rtt_ms = 0;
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

    void send_packet(p47::RawPacket pkt);
    void send_packet_pair(p47::RawPacket a, p47::RawPacket b);
    void send_packet_batch(const p47::RawPacket* pkts, size_t count);
    void begin_tx_batch();
    void end_tx_batch();

    struct ScopedTxBatch {
        NetClient& net;
        explicit ScopedTxBatch(NetClient& n) : net(n) { net.begin_tx_batch(); }
        ~ScopedTxBatch() { net.end_tx_batch(); }
        ScopedTxBatch(const ScopedTxBatch&) = delete;
        ScopedTxBatch& operator=(const ScopedTxBatch&) = delete;
    };

    void drain_incoming(std::vector<IncomingPacket>& out);

    NetStats stats() const;
    bool is_connected() const {
        const NetState st = static_cast<NetState>(state_.load(std::memory_order_acquire));
        return st == NetState::Login || st == NetState::Play;
    }

private:
    void io_loop();
    void enqueue_tx_locked(int32_t id, const uint8_t* data, size_t len);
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
    std::atomic<int32_t> tcp_rtt_ms_{0};

    std::thread io_thread_;

    mutable std::mutex status_mu_;
    std::string status_text_ = "Idle";

    std::mutex tx_mu_;
    std::vector<uint8_t> tx_buf_;
    int tx_batch_depth_ = 0;
    bool tx_batch_dirty_ = false;

    std::mutex rx_mu_;
    std::deque<IncomingPacket> rx_queue_;
};

}  // namespace ss
