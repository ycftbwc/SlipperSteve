#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ss {

struct ServerEntry {
    std::string name;
    std::string host;
    uint16_t port = 25565;
};

/// Parses uncompressed Minecraft `servers.dat` NBT bytes into ServerEntry records.
bool load_servers_dat_bytes(const uint8_t* data, size_t size, std::vector<ServerEntry>& out);

/// Loads and parses an uncompressed Minecraft `servers.dat` file on disk.
bool load_servers_dat(const std::string& path, std::vector<ServerEntry>& out);

}  // namespace ss
