#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace ss {

inline std::string cache_dir_path() {
    std::string base;
    if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg && xdg[0] != '\0') {
        base = xdg;
    } else if (const char* home = std::getenv("HOME"); home && home[0] != '\0') {
        base = std::string(home) + "/.cache";
        mkdir(base.c_str(), 0755);
    } else {
        base = "/tmp";
    }
    std::string dir = base + "/slippersteve";
    mkdir(dir.c_str(), 0755);
    return dir;
}

inline uint64_t fnv1a_64(const void* data, size_t len, uint64_t seed = 14695981039346656037ULL) {
    const auto* p = static_cast<const uint8_t*>(data);
    uint64_t h = seed;
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

inline uint64_t fnv1a_str(const char* s, uint64_t seed) {
    if (!s) return seed;
    return fnv1a_64(s, std::strlen(s) + 1u, seed);
}

inline uint64_t fingerprint_files(uint64_t seed, const std::vector<std::string>& paths) {
    uint64_t h = seed;
    for (const std::string& p : paths) {
        h = fnv1a_64(p.data(), p.size() + 1u, h);
        struct stat st{};
        const uint8_t exists = (stat(p.c_str(), &st) == 0) ? 1u : 0u;
        h = fnv1a_64(&exists, sizeof(exists), h);
        if (exists) {
            const int64_t sz = static_cast<int64_t>(st.st_size);
            const int64_t mt_s = static_cast<int64_t>(st.st_mtim.tv_sec);
            const int64_t mt_ns = static_cast<int64_t>(st.st_mtim.tv_nsec);
            h = fnv1a_64(&sz, sizeof(sz), h);
            h = fnv1a_64(&mt_s, sizeof(mt_s), h);
            h = fnv1a_64(&mt_ns, sizeof(mt_ns), h);
        }
    }
    return h;
}

inline bool read_cache_file(const std::string& path, std::vector<uint8_t>& out, size_t max_bytes = 32u * 1024u * 1024u) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st{};
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || static_cast<size_t>(st.st_size) > max_bytes) {
        close(fd);
        return false;
    }
    const size_t sz = static_cast<size_t>(st.st_size);
    out.resize(sz);
    size_t got = 0;
    while (got < sz) {
        const ssize_t r = read(fd, out.data() + got, sz - got);
        if (r <= 0) {
            close(fd);
            out.clear();
            return false;
        }
        got += static_cast<size_t>(r);
    }
    close(fd);
    return true;
}

inline bool atomic_write_file(const std::string& path, const void* data, size_t len) {
    const std::string tmp = path + ".tmp." + std::to_string(static_cast<long>(getpid()));
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    const auto* ptr = static_cast<const uint8_t*>(data);
    size_t off = 0;
    while (off < len) {
        const ssize_t w = write(fd, ptr + off, len - off);
        if (w <= 0) {
            close(fd);
            unlink(tmp.c_str());
            return false;
        }
        off += static_cast<size_t>(w);
    }
    close(fd);
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

}  // namespace ss
