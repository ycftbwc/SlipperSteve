#pragma once

#include <bit>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace ss {

class ByteReader {
public:
    ByteReader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

    size_t offset() const { return pos_; }
    size_t size() const { return size_; }
    size_t remaining() const { return size_ - pos_; }
    const uint8_t* cursor() const { return data_ + pos_; }

    bool skip(size_t n) {
        if (n > remaining()) return false;
        pos_ += n;
        return true;
    }

    bool read_u8(uint8_t& out) {
        if (remaining() < 1) return false;
        out = data_[pos_++];
        return true;
    }

    bool read_i8(int8_t& out) {
        uint8_t v = 0;
        if (!read_u8(v)) return false;
        out = static_cast<int8_t>(v);
        return true;
    }

    bool read_bool(bool& out) {
        uint8_t v = 0;
        if (!read_u8(v)) return false;
        out = (v != 0);
        return true;
    }

    bool read_u16(uint16_t& out) {
        if (remaining() < 2) return false;
        out = static_cast<uint16_t>((static_cast<uint16_t>(data_[pos_]) << 8) |
                                    static_cast<uint16_t>(data_[pos_ + 1]));
        pos_ += 2;
        return true;
    }

    bool read_i16(int16_t& out) {
        uint16_t v = 0;
        if (!read_u16(v)) return false;
        out = static_cast<int16_t>(v);
        return true;
    }

    bool read_u32(uint32_t& out) {
        if (remaining() < 4) return false;
        out = (static_cast<uint32_t>(data_[pos_]) << 24) |
              (static_cast<uint32_t>(data_[pos_ + 1]) << 16) |
              (static_cast<uint32_t>(data_[pos_ + 2]) << 8) |
              static_cast<uint32_t>(data_[pos_ + 3]);
        pos_ += 4;
        return true;
    }

    bool read_i32(int32_t& out) {
        uint32_t v = 0;
        if (!read_u32(v)) return false;
        out = static_cast<int32_t>(v);
        return true;
    }

    bool read_u64(uint64_t& out) {
        if (remaining() < 8) return false;
        out = (static_cast<uint64_t>(data_[pos_]) << 56) |
              (static_cast<uint64_t>(data_[pos_ + 1]) << 48) |
              (static_cast<uint64_t>(data_[pos_ + 2]) << 40) |
              (static_cast<uint64_t>(data_[pos_ + 3]) << 32) |
              (static_cast<uint64_t>(data_[pos_ + 4]) << 24) |
              (static_cast<uint64_t>(data_[pos_ + 5]) << 16) |
              (static_cast<uint64_t>(data_[pos_ + 6]) << 8) |
              static_cast<uint64_t>(data_[pos_ + 7]);
        pos_ += 8;
        return true;
    }

    bool read_i64(int64_t& out) {
        uint64_t v = 0;
        if (!read_u64(v)) return false;
        out = static_cast<int64_t>(v);
        return true;
    }

    bool read_f32(float& out) {
        uint32_t bits = 0;
        if (!read_u32(bits)) return false;
        out = std::bit_cast<float>(bits);
        return true;
    }

    bool read_f64(double& out) {
        uint64_t bits = 0;
        if (!read_u64(bits)) return false;
        out = std::bit_cast<double>(bits);
        return true;
    }

    bool read_varint(int32_t& out) {
        uint32_t val = 0;
        for (int shift = 0; shift < 35; shift += 7) {
            uint8_t b = 0;
            if (!read_u8(b)) return false;
            val |= static_cast<uint32_t>(b & 0x7Fu) << shift;
            if ((b & 0x80u) == 0u) {
                out = static_cast<int32_t>(val);
                return true;
            }
        }
        return false;
    }

    bool read_varlong(int64_t& out) {
        uint64_t val = 0;
        for (int shift = 0; shift < 70; shift += 7) {
            uint8_t b = 0;
            if (!read_u8(b)) return false;
            val |= static_cast<uint64_t>(b & 0x7Fu) << shift;
            if ((b & 0x80u) == 0u) {
                out = static_cast<int64_t>(val);
                return true;
            }
        }
        return false;
    }

    bool read_string(std::string& out, size_t max_bytes = 262144) {
        int32_t len = 0;
        if (!read_varint(len) || len < 0 || static_cast<size_t>(len) > max_bytes ||
            static_cast<size_t>(len) > remaining()) {
            return false;
        }
        out.assign(reinterpret_cast<const char*>(data_ + pos_), static_cast<size_t>(len));
        pos_ += static_cast<size_t>(len);
        return true;
    }

    bool read_bytes(std::vector<uint8_t>& out, size_t len) {
        if (len > remaining()) return false;
        out.assign(data_ + pos_, data_ + pos_ + len);
        pos_ += len;
        return true;
    }

    bool read_position(int32_t& x, int32_t& y, int32_t& z) {
        uint64_t val = 0;
        if (!read_u64(val)) return false;
        auto sign_extend = [](uint64_t u, int bits) -> int32_t {
            const uint64_t mask = 1ULL << (bits - 1);
            return static_cast<int32_t>((u ^ mask) - mask);
        };
        x = sign_extend((val >> 38) & 0x3FFFFFFULL, 26);
        y = sign_extend((val >> 26) & 0xFFFULL, 12);
        z = sign_extend(val & 0x3FFFFFFULL, 26);
        return true;
    }

    bool skip_nbt(int depth = 0) {
        if (depth > 64) return false;
        uint8_t tag_type = 0;
        if (!read_u8(tag_type)) return false;
        if (tag_type == 0) return true;  // TAG_End
        uint16_t name_len = 0;
        if (!read_u16(name_len) || !skip(name_len)) return false;
        return skip_nbt_payload(tag_type, depth + 1);
    }

    bool skip_slot() {
        int16_t item_id = -1;
        if (!read_i16(item_id)) return false;
        if (item_id < 0) return true;
        if (!skip(3)) return false;  // itemCount(1) + itemDamage(2)
        return skip_nbt(0);
    }

    bool skip_metadata() {
        for (;;) {
            uint8_t item = 0;
            if (!read_u8(item)) return false;
            if (item == 0x7Fu) return true;
            const uint8_t type = item >> 5;
            switch (type) {
                case 0: if (!skip(1)) return false; break;
                case 1: if (!skip(2)) return false; break;
                case 2: if (!skip(4)) return false; break;
                case 3: if (!skip(4)) return false; break;
                case 4: {
                    std::string tmp;
                    if (!read_string(tmp)) return false;
                    break;
                }
                case 5: if (!skip_slot()) return false; break;
                case 6: if (!skip(12)) return false; break;
                default: return false;
            }
        }
    }

    bool read_nbt_string(std::string& out) {
        uint16_t len = 0;
        if (!read_u16(len) || len > remaining()) return false;
        out.assign(reinterpret_cast<const char*>(data_ + pos_), len);
        pos_ += len;
        return true;
    }

    bool skip_nbt_payload(uint8_t tag_type, int depth) {
        if (depth > 64) return false;
        switch (tag_type) {
            case 0: return true;
            case 1: return skip(1);
            case 2: return skip(2);
            case 3: return skip(4);
            case 4: return skip(8);
            case 5: return skip(4);
            case 6: return skip(8);
            case 7: {
                int32_t len = 0;
                return read_i32(len) && len >= 0 && skip(static_cast<size_t>(len));
            }
            case 8: {
                uint16_t len = 0;
                return read_u16(len) && skip(len);
            }
            case 9: {
                uint8_t elem_type = 0;
                int32_t count = 0;
                if (!read_u8(elem_type) || !read_i32(count) || count < 0 || count > 1000000) return false;
                for (int32_t i = 0; i < count; ++i) {
                    if (!skip_nbt_payload(elem_type, depth + 1)) return false;
                }
                return true;
            }
            case 10: {
                for (;;) {
                    uint8_t child_type = 0;
                    if (!read_u8(child_type)) return false;
                    if (child_type == 0) return true;
                    uint16_t name_len = 0;
                    if (!read_u16(name_len) || !skip(name_len)) return false;
                    if (!skip_nbt_payload(child_type, depth + 1)) return false;
                }
            }
            case 11: {
                int32_t count = 0;
                return read_i32(count) && count >= 0 && count <= 1000000 &&
                       skip(static_cast<size_t>(count) * 4u);
            }
            default:
                return false;
        }
    }

private:
    const uint8_t* data_;
    size_t size_;
    size_t pos_ = 0;
};

class ByteWriter {
public:
    std::vector<uint8_t> buf;

    void write_u8(uint8_t v) { buf.push_back(v); }
    void write_i8(int8_t v) { buf.push_back(static_cast<uint8_t>(v)); }
    void write_bool(bool v) { buf.push_back(v ? 1u : 0u); }

    void write_u16(uint16_t v) {
        buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    }

    void write_i16(int16_t v) { write_u16(static_cast<uint16_t>(v)); }

    void write_u32(uint32_t v) {
        buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
        buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
        buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    }

    void write_i32(int32_t v) { write_u32(static_cast<uint32_t>(v)); }

    void write_u64(uint64_t v) {
        for (int shift = 56; shift >= 0; shift -= 8) {
            buf.push_back(static_cast<uint8_t>((v >> shift) & 0xFFu));
        }
    }

    void write_i64(int64_t v) { write_u64(static_cast<uint64_t>(v)); }
    void write_f32(float v) { write_u32(std::bit_cast<uint32_t>(v)); }
    void write_f64(double v) { write_u64(std::bit_cast<uint64_t>(v)); }

    void write_varint(int32_t v) {
        uint32_t uv = static_cast<uint32_t>(v);
        do {
            uint8_t byte = static_cast<uint8_t>(uv & 0x7Fu);
            uv >>= 7;
            if (uv != 0u) byte |= 0x80u;
            buf.push_back(byte);
        } while (uv != 0u);
    }

    void write_string(std::string_view s) {
        write_varint(static_cast<int32_t>(s.size()));
        buf.insert(buf.end(), reinterpret_cast<const uint8_t*>(s.data()),
                   reinterpret_cast<const uint8_t*>(s.data()) + s.size());
    }

    void write_bytes(const uint8_t* p, size_t n) {
        buf.insert(buf.end(), p, p + n);
    }

    void write_position(int32_t x, int32_t y, int32_t z) {
        const uint64_t encoded =
            ((static_cast<uint64_t>(x) & 0x3FFFFFFULL) << 38) |
            ((static_cast<uint64_t>(y) & 0xFFFULL) << 26) |
            (static_cast<uint64_t>(z) & 0x3FFFFFFULL);
        write_u64(encoded);
    }
};

inline size_t varint_encoded_size(int32_t v) {
    uint32_t uv = static_cast<uint32_t>(v);
    size_t n = 0;
    do {
        uv >>= 7;
        ++n;
    } while (uv != 0u);
    return n;
}

}  // namespace ss
