#include "game/server_list.hpp"

#include "net/byte_buf.hpp"
#include "net/chat_json.hpp"

#include <cstdio>
#include <cstdlib>

namespace ss {

namespace {

void split_host_port(const std::string& raw, std::string& out_host, uint16_t& out_port) {
    out_port = 25565;
    const size_t colon = raw.rfind(':');
    if (colon != std::string::npos && raw.find(']') == std::string::npos) {
        out_host = raw.substr(0, colon);
        const unsigned long p = std::strtoul(raw.substr(colon + 1).c_str(), nullptr, 10);
        if (p > 0 && p <= 65535) out_port = static_cast<uint16_t>(p);
    } else {
        out_host = raw;
    }
}

bool read_server_compound(ByteReader& r, ServerEntry& entry) {
    std::string raw_ip;
    std::string raw_name;
    for (;;) {
        uint8_t ct = 0;
        if (!r.read_u8(ct)) return false;
        if (ct == 0) break;
        std::string key;
        if (!r.read_nbt_string(key)) return false;
        if (ct == 8 && key == "ip") {
            if (!r.read_nbt_string(raw_ip)) return false;
        } else if (ct == 8 && key == "name") {
            if (!r.read_nbt_string(raw_name)) return false;
        } else {
            if (!r.skip_nbt_payload(ct, 2)) return false;
        }
    }
    if (raw_ip.empty()) return true;
    split_host_port(raw_ip, entry.host, entry.port);
    entry.name = strip_mc_formatting(raw_name);
    if (entry.name.empty()) entry.name = entry.host;
    return true;
}

}  // namespace

bool load_servers_dat_bytes(const uint8_t* data, size_t size, std::vector<ServerEntry>& out) {
    out.clear();
    if (!data || size < 4u) return false;
    ByteReader r(data, size);

    uint8_t root_type = 0;
    std::string root_name;
    if (!r.read_u8(root_type) || root_type != 10u || !r.read_nbt_string(root_name)) {
        return false;
    }

    for (;;) {
        uint8_t ct = 0;
        if (!r.read_u8(ct) || ct == 0) break;
        std::string key;
        if (!r.read_nbt_string(key)) return false;
        if (ct == 9u && key == "servers") {
            uint8_t elem_type = 0;
            int32_t cnt = 0;
            if (!r.read_u8(elem_type) || !r.read_i32(cnt) || cnt < 0 || cnt > 4096) return false;
            for (int32_t i = 0; i < cnt; ++i) {
                if (elem_type == 10u) {
                    ServerEntry e;
                    if (!read_server_compound(r, e)) return false;
                    if (!e.host.empty()) out.push_back(std::move(e));
                } else {
                    if (!r.skip_nbt_payload(elem_type, 2)) return false;
                }
            }
        } else {
            if (!r.skip_nbt_payload(ct, 1)) return false;
        }
    }
    return true;
}

bool load_servers_dat(const std::string& path, std::vector<ServerEntry>& out) {
    out.clear();
    if (path.empty()) return false;
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    std::fseek(fp, 0, SEEK_END);
    const long sz = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 16 * 1024 * 1024) {
        std::fclose(fp);
        return false;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    const size_t nread = std::fread(buf.data(), 1, buf.size(), fp);
    std::fclose(fp);
    if (nread != buf.size()) return false;
    return load_servers_dat_bytes(buf.data(), buf.size(), out);
}

}  // namespace ss
