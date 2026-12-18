#include "net/packet_framer.hpp"
#include "net/byte_buf.hpp"

#include <algorithm>
#include <cstring>
#include <zlib.h>

namespace ss {

namespace {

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

inline size_t write_varint_arr(int32_t v, uint8_t* dst) {
    uint32_t uv = static_cast<uint32_t>(v);
    size_t n = 0;
    do {
        uint8_t b = static_cast<uint8_t>(uv & 0x7Fu);
        uv >>= 7;
        if (uv != 0u) b |= 0x80u;
        dst[n++] = b;
    } while (uv != 0u);
    return n;
}

inline void append_varint(std::vector<uint8_t>& out, int32_t v) {
    uint8_t tmp[5];
    const size_t n = write_varint_arr(v, tmp);
    out.insert(out.end(), tmp, tmp + n);
}

struct DeflateCtx {
    z_stream zs{};
    bool ok = false;
    std::vector<uint8_t> scratch;

    DeflateCtx() {
        if (deflateInit(&zs, Z_BEST_SPEED) == Z_OK) {
            ok = true;
            scratch.reserve(4096u);
        }
    }

    ~DeflateCtx() {
        if (ok) {
            deflateEnd(&zs);
            ok = false;
        }
    }
};

}  // namespace

struct PacketFramer::InflateCtx {
    z_stream zs{};
    bool ok = false;

    InflateCtx() {
        if (inflateInit(&zs) == Z_OK) {
            ok = true;
        }
    }

    ~InflateCtx() {
        if (ok) {
            inflateEnd(&zs);
            ok = false;
        }
    }
};

PacketFramer::PacketFramer() : inf_(std::make_unique<InflateCtx>()) {
    rx_buf_.reserve(131072u);
    inflate_scratch_.reserve(65536u);
}

PacketFramer::~PacketFramer() = default;

void PacketFramer::compact_if_needed() {
    if (read_pos_ == 0) return;
    if (read_pos_ >= rx_buf_.size()) {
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

uint8_t* PacketFramer::prepare_rx(size_t max_bytes) {
    compact_if_needed();
    rx_commit_base_ = rx_buf_.size();
    rx_buf_.resize(rx_commit_base_ + max_bytes);
    return rx_buf_.data() + rx_commit_base_;
}

void PacketFramer::commit_rx(size_t received_bytes) {
    rx_buf_.resize(rx_commit_base_ + received_bytes);
}

int PacketFramer::pop_packet_view(
    int32_t compression_threshold,
    int32_t& out_id,
    const uint8_t*& out_ptr,
    size_t& out_len,
    std::string& err) {
    compact_if_needed();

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
        out_id = pid;
        out_ptr = r.cursor();
        out_len = r.remaining();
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
            out_id = pid;
            out_ptr = r.cursor();
            out_len = r.remaining();
        } else {
            if (!inf_ || !inf_->ok) {
                err = "zlib inflateInit failed";
                return -1;
            }
            const size_t dlen = static_cast<size_t>(data_len);
            if (inflate_scratch_.size() < dlen) {
                inflate_scratch_.resize(dlen);
            }
            z_stream& zs = inf_->zs;
            if (inflateReset(&zs) != Z_OK) {
                err = "zlib inflateReset failed";
                return -1;
            }
            zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(r.cursor()));
            zs.avail_in = static_cast<uInt>(r.remaining());
            zs.next_out = reinterpret_cast<Bytef*>(inflate_scratch_.data());
            zs.avail_out = static_cast<uInt>(dlen);
            const int zres = inflate(&zs, Z_FINISH);
            if (zres != Z_STREAM_END || zs.total_out != static_cast<uLong>(dlen)) {
                err = "zlib inflate failed";
                return -1;
            }
            ByteReader ur(inflate_scratch_.data(), dlen);
            int32_t pid = -1;
            if (!ur.read_varint(pid)) {
                err = "Truncated decompressed packet ID";
                return -1;
            }
            out_id = pid;
            out_ptr = ur.cursor();
            out_len = ur.remaining();
        }
    }

    read_pos_ = body_start + body_len;
    return 1;
}

int PacketFramer::pop_packet(int32_t compression_threshold, IncomingPacket& out, std::string& err) {
    int32_t pid = -1;
    const uint8_t* ptr = nullptr;
    size_t len = 0;
    const int pr = pop_packet_view(compression_threshold, pid, ptr, len, err);
    if (pr <= 0) return pr;
    out.id = pid;
    out.payload.assign(ptr, ptr + len);
    compact_if_needed();
    return 1;
}

bool PacketFramer::encode_packet(
    int32_t packet_id,
    const uint8_t* payload,
    size_t payload_len,
    int32_t compression_threshold,
    std::vector<uint8_t>& out) {
    uint8_t pid_buf[5];
    const size_t pid_len = write_varint_arr(packet_id, pid_buf);
    const size_t inner_len = pid_len + payload_len;

    if (compression_threshold < 0) {
        out.reserve(out.size() + 5u + inner_len);
        append_varint(out, static_cast<int32_t>(inner_len));
        out.insert(out.end(), pid_buf, pid_buf + pid_len);
        if (payload && payload_len > 0u) {
            out.insert(out.end(), payload, payload + payload_len);
        }
        return true;
    }

    if (inner_len < static_cast<size_t>(compression_threshold)) {
        const int32_t pkt_len = static_cast<int32_t>(1u + inner_len);
        out.reserve(out.size() + 5u + static_cast<size_t>(pkt_len));
        append_varint(out, pkt_len);
        out.push_back(0u);
        out.insert(out.end(), pid_buf, pid_buf + pid_len);
        if (payload && payload_len > 0u) {
            out.insert(out.end(), payload, payload + payload_len);
        }
        return true;
    }

    thread_local DeflateCtx dctx;
    if (!dctx.ok || deflateReset(&dctx.zs) != Z_OK) {
        return false;
    }
    const uLong bound = deflateBound(&dctx.zs, static_cast<uLong>(inner_len));
    if (dctx.scratch.size() < bound) {
        dctx.scratch.resize(bound);
    }
    dctx.zs.next_out = reinterpret_cast<Bytef*>(dctx.scratch.data());
    dctx.zs.avail_out = static_cast<uInt>(bound);

    const bool has_payload = (payload && payload_len > 0u);
    dctx.zs.next_in = reinterpret_cast<Bytef*>(pid_buf);
    dctx.zs.avail_in = static_cast<uInt>(pid_len);
    int zres = deflate(&dctx.zs, has_payload ? Z_NO_FLUSH : Z_FINISH);
    if (has_payload) {
        if (zres != Z_OK) return false;
        dctx.zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(payload));
        dctx.zs.avail_in = static_cast<uInt>(payload_len);
        zres = deflate(&dctx.zs, Z_FINISH);
    }
    if (zres != Z_STREAM_END) {
        return false;
    }

    const size_t comp_len = static_cast<size_t>(dctx.zs.total_out);
    const int32_t data_len = static_cast<int32_t>(inner_len);
    const int32_t pkt_len = static_cast<int32_t>(varint_encoded_size(data_len) + comp_len);
    out.reserve(out.size() + 5u + static_cast<size_t>(pkt_len));
    append_varint(out, pkt_len);
    append_varint(out, data_len);
    out.insert(out.end(), dctx.scratch.data(), dctx.scratch.data() + comp_len);
    return true;
}

}  // namespace ss
