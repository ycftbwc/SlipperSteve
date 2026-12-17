#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ss {

struct IncomingPacket {
    int32_t id = -1;
    std::vector<uint8_t> payload;
};

class PacketFramer {
public:
    static constexpr size_t kMaxPacketBytes = 8u * 1024u * 1024u;

    void reset() {
        rx_buf_.clear();
        read_pos_ = 0;
    }

    void append_bytes(const uint8_t* data, size_t len) {
        if (len == 0) return;
        if (read_pos_ > 0 && read_pos_ == rx_buf_.size()) {
            rx_buf_.clear();
            read_pos_ = 0;
        }
        rx_buf_.insert(rx_buf_.end(), data, data + len);
    }

    // Pops one complete packet if available. Returns:
    //  1 if a packet was decoded into `out`
    //  0 if more TCP bytes are needed
    // -1 on protocol/zlib framing error (`err` populated)
    int pop_packet(int32_t compression_threshold, IncomingPacket& out, std::string& err);

    static bool encode_packet(
        int32_t packet_id,
        const uint8_t* payload,
        size_t payload_len,
        int32_t compression_threshold,
        std::vector<uint8_t>& out);

private:
    void compact_if_needed();

    std::vector<uint8_t> rx_buf_;
    size_t read_pos_ = 0;
    std::vector<uint8_t> inflate_scratch_;
};

}  // namespace ss
