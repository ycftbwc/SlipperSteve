#include "net/packet_framer.hpp"
#include "net/byte_buf.hpp"

#include <algorithm>
#include <cstring>
#include <zlib.h>

namespace ss {

namespace {

// Reads a VarInt from buffer[pos..end) without mutating pos unless complete.
// Returns 1 if ok, 0 if truncated, -1 if >5 bytes.
int peek_varint(const uint8_t* buf, size_t pos, size_t end, int32_t& val, size_t& next_pos) {
    uint32_t acc = 0;
    size_t cur = pos;
    for (int shift = 0; shift < 35; shift += 7) {
        if (cur >= end) return 0;
        const uint8_t b = buf[cur++];
        acc |= static_cast<uint32_t>(b & 0x7Fu) << shift;
        if ((b & 0x80u) == 0u) {
            val = static_cast<int32_t>(acc);
            next_pos = cur;
            return 1;
        }
    }
    return -1;
}

}  // namespace

void PacketFramer::compact_if_needed() {
    if (read_pos_ == 0) return;
    if (read_pos_ == rx_buf_.size()) {
        rx_buf_.clear();
        read_pos_ = 0;
        return;
    }
    if (read_pos_ >= 65536u && read_pos_ * 2u >= rx_buf_.size()) {
        const size_t rem = rx_buf_.size() - read_pos_;
        std::memmove(rx_buf_.data(), rx_buf_.data() + read_pos_, rem);
        rx_buf_.resize(rem);
        read_pos_ = 0;
    }
}

int PacketFramer::pop_packet(int32_t compression_threshold, IncomingPacket& out, std::string& err) {
    const size_t end = rx_buf_.size();
    int32_t packet_len = 0;
    size_t body_start = 0;
    const int vr = peek_varint(rx_buf_.data(), read_pos_, end, packet_len, body_start);
    if (vr == 0) return 0;
    if (vr < 0 || packet_len <= 0 || static_cast<size_t>(packet_len) > kMaxPacketBytes) {
        err = "Invalid packet length VarInt";
        return -1;
    }
    if (end - body_start < static_cast<size_t>(packet_len)) {
        return 0;
    }

    const uint8_t* body = rx_buf_.data() + body_start;
    const size_t body_len = static_cast<size_t>(packet_len);

    if (compression_threshold < 0) {
        ByteReader r(body, body_len);
        int32_t pid = -1;
        if (!r.read_varint(pid)) {
            err = "Truncated packet ID";
            return -1;
        }
        out.id = pid;
        out.payload.assign(r.cursor(), r.cursor() + r.remaining());
    } else {
        ByteReader r(body, body_len);
        int32_t data_len = 0;
        if (!r.read_varint(data_len) || data_len < 0 || static_cast<size_t>(data_len) > kMaxPacketBytes) {
            err = "Invalid compressed data_len VarInt";
            return -1;
        }
        if (data_len == 0) {
            int32_t pid = -1;
            if (!r.read_varint(pid)) {
                err = "Truncated uncompressed packet ID";
                return -1;
            }
            out.id = pid;
            out.payload.assign(r.cursor(), r.cursor() + r.remaining());
        } else {
            inflate_scratch_.resize(static_cast<size_t>(data_len));
            uLongf dst_len = static_cast<uLongf>(data_len);
            const int zres = uncompress(
                inflate_scratch_.data(), &dst_len,
                r.cursor(), static_cast<uLong>(r.remaining()));
            if (zres != Z_OK || dst_len != static_cast<uLongf>(data_len)) {
                err = "zlib uncompress failed";
                return -1;
            }
            ByteReader ur(inflate_scratch_.data(), static_cast<size_t>(dst_len));
            int32_t pid = -1;
            if (!ur.read_varint(pid)) {
                err = "Truncated decompressed packet ID";
                return -1;
            }
            out.id = pid;
            out.payload.assign(ur.cursor(), ur.cursor() + ur.remaining());
        }
    }

    read_pos_ = body_start + body_len;
    compact_if_needed();
    return 1;
}

bool PacketFramer::encode_packet(
    int32_t packet_id,
    const uint8_t* payload,
    size_t payload_len,
    int32_t compression_threshold,
    std::vector<uint8_t>& out) {
    ByteWriter inner;
    inner.buf.reserve(varint_encoded_size(packet_id) + payload_len);
    inner.write_varint(packet_id);
    if (payload && payload_len > 0) {
        inner.write_bytes(payload, payload_len);
    }

    ByteWriter outer;
    if (compression_threshold < 0) {
        outer.buf.reserve(5 + inner.buf.size());
        outer.write_varint(static_cast<int32_t>(inner.buf.size()));
        outer.write_bytes(inner.buf.data(), inner.buf.size());
    } else if (inner.buf.size() < static_cast<size_t>(compression_threshold)) {
        const int32_t pkt_len = static_cast<int32_t>(1u + inner.buf.size());
        outer.buf.reserve(5 + static_cast<size_t>(pkt_len));
        outer.write_varint(pkt_len);
        outer.write_varint(0);
        outer.write_bytes(inner.buf.data(), inner.buf.size());
    } else {
        uLongf bound = compressBound(static_cast<uLong>(inner.buf.size()));
        std::vector<uint8_t> comp(bound);
        if (compress2(comp.data(), &bound, inner.buf.data(),
                      static_cast<uLong>(inner.buf.size()), Z_BEST_SPEED) != Z_OK) {
            return false;
        }
        const int32_t data_len = static_cast<int32_t>(inner.buf.size());
        const int32_t pkt_len = static_cast<int32_t>(varint_encoded_size(data_len) + bound);
        outer.buf.reserve(5 + static_cast<size_t>(pkt_len));
        outer.write_varint(pkt_len);
        outer.write_varint(data_len);
        outer.write_bytes(comp.data(), bound);
    }

    out.insert(out.end(), outer.buf.begin(), outer.buf.end());
    return true;
}

}  // namespace ss
