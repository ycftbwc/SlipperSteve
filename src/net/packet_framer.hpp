#pragma once

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace ss {

struct IncomingPacket {
    int32_t id = -1;
    std::vector<uint8_t> payload;
};

struct RxPacketSpan {
    int32_t id = -1;
    uint32_t offset = 0;
    uint32_t size = 0;
};

struct RxBatch {
    std::vector<uint8_t> data;
    std::vector<RxPacketSpan> spans;
    uint64_t end_seq = 0;
    uint64_t causal_end_seq = 0;

    void clear() {
        data.clear();
        spans.clear();
    }

    bool empty() const {
        return spans.empty();
    }
};

class PacketFramer {
public:
    static constexpr size_t kMaxPacketBytes = 8u * 1024u * 1024u;

    PacketFramer();
    ~PacketFramer();
    PacketFramer(const PacketFramer&) = delete;
    PacketFramer& operator=(const PacketFramer&) = delete;

    void reset() {
        rx_size_ = 0;
        read_pos_ = 0;
        rx_commit_base_ = 0;
    }

    void append_bytes(const uint8_t* data, size_t len) {
        if (len == 0) return;
        compact_if_needed();
        ensure_rx_space(len);
        std::memcpy(rx_buf_.get() + rx_size_, data, len);
        rx_size_ += len;
    }

    uint8_t* prepare_rx(size_t max_bytes);
    void commit_rx(size_t received_bytes);

    // Zero-copy view into rx_buf_ / inflate_buf_; valid until next pop_packet* or prepare_rx/append_bytes.
    int pop_packet_view(
        int32_t compression_threshold,
        int32_t& out_id,
        const uint8_t*& out_ptr,
        size_t& out_len,
        std::string& err);

    // Legacy owning pop (used by unit tests).
    int pop_packet(int32_t compression_threshold, IncomingPacket& out, std::string& err);

    static bool encode_small_uncompressed(
        int32_t packet_id,
        const uint8_t* payload,
        size_t payload_len,
        int32_t compression_threshold,
        uint8_t* dst,
        size_t dst_cap,
        size_t& out_len);

    static bool encode_packet(
        int32_t packet_id,
        const uint8_t* payload,
        size_t payload_len,
        int32_t compression_threshold,
        std::vector<uint8_t>& out);

private:
    struct InflateCtx;
    void compact_if_needed();
    void ensure_rx_space(size_t need_bytes);

    std::unique_ptr<uint8_t[]> rx_buf_;
    size_t rx_size_ = 0;
    size_t rx_cap_ = 0;
    size_t read_pos_ = 0;
    size_t rx_commit_base_ = 0;
    std::unique_ptr<uint8_t[]> inflate_buf_;
    size_t inflate_cap_ = 0;
    std::unique_ptr<InflateCtx> inf_;
};

}  // namespace ss
