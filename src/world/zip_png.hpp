#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>
#include <zlib.h>

namespace ss {

struct ZipEntry {
    uint16_t method = 0;
    uint32_t comp_size = 0;
    uint32_t uncomp_size = 0;
    uint32_t local_header_offset = 0;
};

class ZipArchive {
public:
    bool open(const std::string& path) {
        entries_.clear();
        data_.clear();
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return false;
        std::fseek(f, 0, SEEK_END);
        const long sz = std::ftell(f);
        if (sz <= 22 || sz > 256L * 1024L * 1024L) {
            std::fclose(f);
            return false;
        }
        std::fseek(f, 0, SEEK_SET);
        data_.resize(static_cast<size_t>(sz));
        const size_t nread = std::fread(data_.data(), 1, data_.size(), f);
        std::fclose(f);
        if (nread != data_.size()) {
            data_.clear();
            return false;
        }
        return parse_central_directory();
    }

    bool has(const std::string& name) const {
        return entries_.find(name) != entries_.end();
    }

    bool read_file(const std::string& name, std::vector<uint8_t>& out) const {
        auto it = entries_.find(name);
        if (it == entries_.end()) return false;
        const ZipEntry& e = it->second;
        const size_t off = e.local_header_offset;
        if (off + 30u > data_.size()) return false;
        if (u32(off) != 0x04034B50u) return false;
        const uint16_t fname_len = u16(off + 26u);
        const uint16_t extra_len = u16(off + 28u);
        const size_t payload_off = off + 30u + fname_len + extra_len;
        if (payload_off + e.comp_size > data_.size()) return false;

        if (e.method == 0u) {
            out.assign(data_.data() + payload_off, data_.data() + payload_off + e.uncomp_size);
            return true;
        }
        if (e.method == 8u) {
            out.resize(e.uncomp_size);
            z_stream zs{};
            if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return false;
            zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(data_.data() + payload_off));
            zs.avail_in = e.comp_size;
            zs.next_out = reinterpret_cast<Bytef*>(out.data());
            zs.avail_out = e.uncomp_size;
            const int res = inflate(&zs, Z_FINISH);
            inflateEnd(&zs);
            return res == Z_STREAM_END && zs.total_out == e.uncomp_size;
        }
        return false;
    }

private:
    uint16_t u16(size_t o) const {
        return static_cast<uint16_t>(data_[o]) | (static_cast<uint16_t>(data_[o + 1]) << 8);
    }
    uint32_t u32(size_t o) const {
        return static_cast<uint32_t>(data_[o]) |
               (static_cast<uint32_t>(data_[o + 1]) << 8) |
               (static_cast<uint32_t>(data_[o + 2]) << 16) |
               (static_cast<uint32_t>(data_[o + 3]) << 24);
    }

    bool parse_central_directory() {
        const size_t min_eocd = 22u;
        const size_t max_scan = std::min<size_t>(data_.size(), 65535u + min_eocd);
        size_t eocd = SIZE_MAX;
        for (size_t back = min_eocd; back <= max_scan; ++back) {
            const size_t pos = data_.size() - back;
            if (u32(pos) == 0x06054B50u) {
                eocd = pos;
                break;
            }
        }
        if (eocd == SIZE_MAX) return false;

        const uint16_t total_entries = u16(eocd + 10u);
        const uint32_t cd_offset = u32(eocd + 16u);
        size_t pos = cd_offset;
        for (uint16_t i = 0; i < total_entries; ++i) {
            if (pos + 46u > data_.size() || u32(pos) != 0x02014B50u) return false;
            ZipEntry e;
            e.method = u16(pos + 10u);
            e.comp_size = u32(pos + 20u);
            e.uncomp_size = u32(pos + 24u);
            const uint16_t nlen = u16(pos + 28u);
            const uint16_t xlen = u16(pos + 30u);
            const uint16_t clen = u16(pos + 32u);
            e.local_header_offset = u32(pos + 42u);
            if (pos + 46u + nlen + xlen + clen > data_.size()) return false;
            std::string name(reinterpret_cast<const char*>(data_.data() + pos + 46u), nlen);
            if (e.uncomp_size <= 16u * 1024u * 1024u) {
                entries_.emplace(std::move(name), e);
            }
            pos += 46u + nlen + xlen + clen;
        }
        return true;
    }

    std::vector<uint8_t> data_;
    std::unordered_map<std::string, ZipEntry> entries_;
};

// Minimal spec-compliant PNG decoder (color types 0, 2, 3, 4, 6; bit depths 1, 2, 4, 8).
inline bool decode_png_rgba(const uint8_t* data, size_t size, uint32_t& out_w, uint32_t& out_h, std::vector<uint8_t>& out_rgba) {
    static constexpr uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (size < 33u || std::memcmp(data, kSig, 8) != 0) return false;

    auto be32 = [&](size_t o) -> uint32_t {
        return (static_cast<uint32_t>(data[o]) << 24) |
               (static_cast<uint32_t>(data[o + 1]) << 16) |
               (static_cast<uint32_t>(data[o + 2]) << 8) |
               static_cast<uint32_t>(data[o + 3]);
    };

    uint32_t w = 0, h = 0;
    uint8_t bit_depth = 0, color_type = 0, interlace = 0;
    std::vector<uint8_t> idat;
    uint8_t palette[256][4];
    for (int i = 0; i < 256; ++i) {
        palette[i][0] = palette[i][1] = palette[i][2] = 0;
        palette[i][3] = 255;
    }
    size_t plte_count = 0;

    size_t pos = 8;
    while (pos + 12u <= size) {
        const uint32_t clen = be32(pos);
        const uint32_t ctype = be32(pos + 4u);
        pos += 8u;
        if (pos + clen + 4u > size) return false;

        if (ctype == 0x49484452u && clen >= 13u) {  // IHDR
            w = be32(pos);
            h = be32(pos + 4u);
            bit_depth = data[pos + 8u];
            color_type = data[pos + 9u];
            interlace = data[pos + 12u];
            if (w == 0 || h == 0 || w > 2048 || h > 2048 || interlace != 0) return false;
        } else if (ctype == 0x504C5445u) {  // PLTE
            plte_count = std::min<size_t>(256u, clen / 3u);
            for (size_t i = 0; i < plte_count; ++i) {
                palette[i][0] = data[pos + i * 3u + 0u];
                palette[i][1] = data[pos + i * 3u + 1u];
                palette[i][2] = data[pos + i * 3u + 2u];
            }
        } else if (ctype == 0x74524E53u && color_type == 3u) {  // tRNS
            const size_t n = std::min<size_t>(256u, clen);
            for (size_t i = 0; i < n; ++i) palette[i][3] = data[pos + i];
        } else if (ctype == 0x49444154u) {  // IDAT
            idat.insert(idat.end(), data + pos, data + pos + clen);
        } else if (ctype == 0x49454E44u) {  // IEND
            break;
        }
        pos += clen + 4u;
    }

    if (w == 0 || h == 0 || idat.empty()) return false;
    uint32_t samples = 0;
    if (color_type == 0) samples = 1;
    else if (color_type == 2) samples = 3;
    else if (color_type == 3) samples = 1;
    else if (color_type == 4) samples = 2;
    else if (color_type == 6) samples = 4;
    else return false;

    if (bit_depth != 1 && bit_depth != 2 && bit_depth != 4 && bit_depth != 8) return false;

    const size_t row_bits = static_cast<size_t>(w) * samples * bit_depth;
    const size_t stride = (row_bits + 7u) / 8u;
    const size_t raw_size = static_cast<size_t>(h) * (stride + 1u);
    std::vector<uint8_t> raw(raw_size);

    uLongf dst_len = static_cast<uLongf>(raw_size);
    if (uncompress(raw.data(), &dst_len, idat.data(), static_cast<uLong>(idat.size())) != Z_OK ||
        dst_len != static_cast<uLongf>(raw_size)) {
        return false;
    }

    const size_t bpp = std::max<size_t>(1u, (samples * bit_depth + 7u) / 8u);
    std::vector<uint8_t> prev_row(stride, 0u);
    std::vector<uint8_t> cur_row(stride, 0u);

    auto paeth = [](int a, int b, int c) -> uint8_t {
        const int p = a + b - c;
        const int pa = std::abs(p - a);
        const int pb = std::abs(p - b);
        const int pc = std::abs(p - c);
        if (pa <= pb && pa <= pc) return static_cast<uint8_t>(a);
        if (pb <= pc) return static_cast<uint8_t>(b);
        return static_cast<uint8_t>(c);
    };

    out_w = w;
    out_h = h;
    out_rgba.resize(static_cast<size_t>(w) * h * 4u);

    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* src = &raw[static_cast<size_t>(y) * (stride + 1u)];
        const uint8_t ftype = src[0];
        const uint8_t* fdata = src + 1;
        for (size_t i = 0; i < stride; ++i) {
            const uint8_t x = fdata[i];
            const uint8_t a = (i >= bpp) ? cur_row[i - bpp] : 0u;
            const uint8_t b = prev_row[i];
            const uint8_t c = (i >= bpp) ? prev_row[i - bpp] : 0u;
            switch (ftype) {
                case 0: cur_row[i] = x; break;
                case 1: cur_row[i] = static_cast<uint8_t>(x + a); break;
                case 2: cur_row[i] = static_cast<uint8_t>(x + b); break;
                case 3: cur_row[i] = static_cast<uint8_t>(x + ((static_cast<int>(a) + static_cast<int>(b)) >> 1)); break;
                case 4: cur_row[i] = static_cast<uint8_t>(x + paeth(a, b, c)); break;
                default: return false;
            }
        }

        uint8_t* dst = &out_rgba[static_cast<size_t>(y) * w * 4u];
        for (uint32_t x = 0; x < w; ++x) {
            if (color_type == 6) {
                std::memcpy(dst + x * 4u, &cur_row[x * 4u], 4u);
            } else if (color_type == 2) {
                dst[x * 4u + 0u] = cur_row[x * 3u + 0u];
                dst[x * 4u + 1u] = cur_row[x * 3u + 1u];
                dst[x * 4u + 2u] = cur_row[x * 3u + 2u];
                dst[x * 4u + 3u] = 255u;
            } else if (color_type == 4) {
                const uint8_t g = cur_row[x * 2u + 0u];
                dst[x * 4u + 0u] = g;
                dst[x * 4u + 1u] = g;
                dst[x * 4u + 2u] = g;
                dst[x * 4u + 3u] = cur_row[x * 2u + 1u];
            } else if (color_type == 0) {
                const uint8_t shift = static_cast<uint8_t>((8 - bit_depth) - ((x % (8 / bit_depth)) * bit_depth));
                const uint8_t mask = static_cast<uint8_t>((1u << bit_depth) - 1u);
                const uint8_t val = (cur_row[(x * bit_depth) / 8u] >> shift) & mask;
                const uint8_t g = static_cast<uint8_t>((val * 255u) / mask);
                dst[x * 4u + 0u] = g;
                dst[x * 4u + 1u] = g;
                dst[x * 4u + 2u] = g;
                dst[x * 4u + 3u] = 255u;
            } else {  // color_type == 3 (indexed)
                const uint8_t shift = static_cast<uint8_t>((8 - bit_depth) - ((x % (8 / bit_depth)) * bit_depth));
                const uint8_t mask = static_cast<uint8_t>((1u << bit_depth) - 1u);
                const uint8_t idx = (cur_row[(x * bit_depth) / 8u] >> shift) & mask;
                std::memcpy(dst + x * 4u, palette[idx], 4u);
            }
        }
        std::swap(prev_row, cur_row);
    }
    return true;
}

inline uint32_t average_png_rgba(const uint8_t* rgba, uint32_t w, uint32_t h, bool force_opaque_alpha) {
    uint64_t sr = 0, sg = 0, sb = 0, sa = 0, cnt = 0;
    const size_t n = static_cast<size_t>(w) * h;
    for (size_t i = 0; i < n; ++i) {
        const uint8_t a = rgba[i * 4u + 3u];
        if (a >= 16u) {
            sr += rgba[i * 4u + 0u];
            sg += rgba[i * 4u + 1u];
            sb += rgba[i * 4u + 2u];
            sa += a;
            ++cnt;
        }
    }
    if (cnt == 0) return 0u;
    const uint8_t r = static_cast<uint8_t>(sr / cnt);
    const uint8_t g = static_cast<uint8_t>(sg / cnt);
    const uint8_t b = static_cast<uint8_t>(sb / cnt);
    const uint8_t a = force_opaque_alpha ? 255u : static_cast<uint8_t>(sa / cnt);
    return static_cast<uint32_t>(r) |
           (static_cast<uint32_t>(g) << 8) |
           (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(a) << 24);
}

}  // namespace ss
