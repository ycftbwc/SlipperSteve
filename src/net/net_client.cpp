#include "net/net_client.hpp"
#include "core/clock.hpp"
#include "net/byte_buf.hpp"
#include "net/chat_json.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>

namespace ss {

namespace {

struct CandidateAddr {
    struct sockaddr_storage addr{};
    socklen_t addrlen = 0;
    int family = AF_INET;
    std::string ip;
};

struct DnsCacheEntry {
    int64_t expires_at = 0;
    std::vector<std::string> ips;
};

std::mutex g_dns_mu;
std::unordered_map<std::string, DnsCacheEntry> g_dns_cache;
bool g_dns_loaded = false;

std::string dns_cache_file_path() {
    const char* xdg = std::getenv("XDG_CACHE_HOME");
    std::string base;
    if (xdg && xdg[0] != '\0') {
        base = xdg;
    } else {
        const char* home = std::getenv("HOME");
        if (!home || home[0] == '\0') return {};
        base = std::string(home) + "/.cache";
    }
    return base + "/slippersteve/dns_cache.txt";
}

void ensure_cache_parent(const std::string& file_path) {
    const size_t slash = file_path.rfind('/');
    if (slash == std::string::npos || slash == 0u) return;
    const std::string dir = file_path.substr(0, slash);
    const size_t pslash = dir.rfind('/');
    if (pslash != std::string::npos && pslash > 0u) {
        ::mkdir(dir.substr(0, pslash).c_str(), 0755);
    }
    ::mkdir(dir.c_str(), 0755);
}

void load_dns_cache_locked() {
    if (g_dns_loaded) return;
    g_dns_loaded = true;
    const std::string path = dns_cache_file_path();
    if (path.empty()) return;
    std::ifstream in(path);
    if (!in) return;
    const int64_t now_s = static_cast<int64_t>(std::time(nullptr));
    std::string line;
    while (std::getline(in, line)) {
        const size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        const size_t t2 = line.find('\t', t1 + 1u);
        if (t2 == std::string::npos) continue;
        const std::string host = line.substr(0, t1);
        const int64_t exp = std::strtoll(line.substr(t1 + 1u, t2 - (t1 + 1u)).c_str(), nullptr, 10);
        if (exp <= now_s || host.empty()) continue;
        DnsCacheEntry e;
        e.expires_at = exp;
        size_t pos = t2 + 1u;
        while (pos < line.size()) {
            const size_t comma = line.find(',', pos);
            const std::string ip = (comma == std::string::npos)
                ? line.substr(pos)
                : line.substr(pos, comma - pos);
            if (!ip.empty()) e.ips.push_back(ip);
            if (comma == std::string::npos) break;
            pos = comma + 1u;
        }
        if (!e.ips.empty()) {
            g_dns_cache[host] = std::move(e);
        }
    }
}

void save_dns_cache_locked() {
    const std::string path = dns_cache_file_path();
    if (path.empty()) return;
    ensure_cache_parent(path);
    const std::string tmp = path + ".tmp";
    std::ofstream out(tmp, std::ios::trunc);
    if (!out) return;
    const int64_t now_s = static_cast<int64_t>(std::time(nullptr));
    for (const auto& [host, e] : g_dns_cache) {
        if (e.expires_at <= now_s || e.ips.empty()) continue;
        out << host << '\t' << e.expires_at << '\t';
        for (size_t i = 0; i < e.ips.size(); ++i) {
            if (i > 0u) out << ',';
            out << e.ips[i];
        }
        out << '\n';
    }
    out.close();
    ::rename(tmp.c_str(), path.c_str());
}

bool ip_to_candidate(const std::string& ip, uint16_t port, CandidateAddr& out) {
    struct in_addr a4{};
    if (inet_pton(AF_INET, ip.c_str(), &a4) == 1) {
        struct sockaddr_in sin{};
        sin.sin_family = AF_INET;
        sin.sin_port = htons(port);
        sin.sin_addr = a4;
        std::memcpy(&out.addr, &sin, sizeof(sin));
        out.addrlen = sizeof(sin);
        out.family = AF_INET;
        out.ip = ip;
        return true;
    }
    struct in6_addr a6{};
    if (inet_pton(AF_INET6, ip.c_str(), &a6) == 1) {
        struct sockaddr_in6 sin6{};
        sin6.sin6_family = AF_INET6;
        sin6.sin6_port = htons(port);
        sin6.sin6_addr = a6;
        std::memcpy(&out.addr, &sin6, sizeof(sin6));
        out.addrlen = sizeof(sin6);
        out.family = AF_INET6;
        out.ip = ip;
        return true;
    }
    return false;
}

void configure_low_latency_socket(int fd, int family) {
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef TCP_QUICKACK
    setsockopt(fd, IPPROTO_TCP, TCP_QUICKACK, &one, sizeof(one));
#endif
    // DSCP EF (46 << 2 = 0xB8) hits sch_cake diffserv3 Voice tin
    int tos = 0xB8;
    if (family == AF_INET) {
        setsockopt(fd, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
    }
#ifdef IPV6_TCLASS
    else if (family == AF_INET6) {
        setsockopt(fd, IPPROTO_IPV6, IPV6_TCLASS, &tos, sizeof(tos));
    }
#endif
#ifdef SO_PRIORITY
    int prio = 6;
    setsockopt(fd, SOL_SOCKET, SO_PRIORITY, &prio, sizeof(prio));
#endif
#ifdef SO_BUSY_POLL
    int busy_us = 200;
    setsockopt(fd, SOL_SOCKET, SO_BUSY_POLL, &busy_us, sizeof(busy_us));
#endif
#ifdef TCP_NOTSENT_LOWAT
    int lowat = 4096;
    setsockopt(fd, IPPROTO_TCP, TCP_NOTSENT_LOWAT, &lowat, sizeof(lowat));
#endif
#ifdef TCP_THIN_LINEAR_TIMEOUTS
    setsockopt(fd, IPPROTO_TCP, TCP_THIN_LINEAR_TIMEOUTS, &one, sizeof(one));
#endif
#ifdef TCP_THIN_DUPACK
    setsockopt(fd, IPPROTO_TCP, TCP_THIN_DUPACK, &one, sizeof(one));
#endif
#ifdef TCP_CONGESTION
    setsockopt(fd, IPPROTO_TCP, TCP_CONGESTION, "bbr", 3);
#endif
#ifdef TCP_USER_TIMEOUT
    int uto = 15000;
    setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &uto, sizeof(uto));
#endif
}

#ifndef TCP_FASTOPEN_CONNECT
#define TCP_FASTOPEN_CONNECT 30
#endif

constexpr bool is_handled_play_packet(int32_t pid) {
    switch (pid) {
        case p47::kS_JoinGame:
        case p47::kS_Chat:
        case p47::kS_EntityEquipment:
        case p47::kS_UpdateHealth:
        case p47::kS_Respawn:
        case p47::kS_PlayerPosLook:
        case p47::kS_HeldItemSlot:
        case p47::kS_Animation:
        case p47::kS_SpawnPlayer:
        case p47::kS_CollectItem:
        case p47::kS_SpawnObject:
        case p47::kS_SpawnMob:
        case p47::kS_EntityVelocity:
        case p47::kS_DestroyEntities:
        case p47::kS_EntityRelMove:
        case p47::kS_EntityLook:
        case p47::kS_EntityMoveLook:
        case p47::kS_EntityTeleport:
        case p47::kS_EntityHeadLook:
        case p47::kS_EntityStatus:
        case p47::kS_EntityMetadata:
        case p47::kS_EntityEffect:
        case p47::kS_RemoveEntityEffect:
        case p47::kS_EntityProperties:
        case p47::kS_MapChunk:
        case p47::kS_MultiBlockChange:
        case p47::kS_BlockChange:
        case p47::kS_MapChunkBulk:
        case p47::kS_Explosion:
        case p47::kS_ChangeGameState:
        case p47::kS_OpenWindow:
        case p47::kS_CloseWindow:
        case p47::kS_SetSlot:
        case p47::kS_WindowItems:
        case p47::kS_ConfirmTransaction:
        case p47::kS_PlayerListItem:
        case p47::kS_PlayerAbilities:
        case p47::kS_TabComplete:
        case p47::kS_ScoreboardObjective:
        case p47::kS_UpdateScore:
        case p47::kS_DisplayScoreboard:
        case p47::kS_Teams:
        case p47::kS_Title:
        case p47::kS_PlayerListHeaderFooter:
        case p47::kS_ResourcePackSend:
            return true;
        default:
            return false;
    }
}

constexpr bool is_causal_play_packet(int32_t pid) {
    switch (pid) {
        case p47::kS_Chat:
        case p47::kS_EntityEquipment:
        case p47::kS_Animation:
        case p47::kS_EntityHeadLook:
        case p47::kS_TabComplete:
        case p47::kS_ScoreboardObjective:
        case p47::kS_UpdateScore:
        case p47::kS_DisplayScoreboard:
        case p47::kS_Teams:
        case p47::kS_Title:
        case p47::kS_PlayerListHeaderFooter:
            return false;
        default:
            return true;
    }
}

int connect_parallel_candidates(
    const std::vector<CandidateAddr>& cands,
    const std::atomic<bool>& stop_flag,
    int32_t& out_rtt_us,
    std::string& out_winning_ip) {
    if (cands.empty()) return -1;
    constexpr size_t kMaxRace = 6u;
    const size_t n = std::min(cands.size(), kMaxRace);

    int fds[kMaxRace];
    uint64_t t0s[kMaxRace]{};
    for (size_t i = 0; i < kMaxRace; ++i) fds[i] = -1;

    auto close_all = [&](int keep_idx) {
        for (size_t i = 0; i < n; ++i) {
            if (static_cast<int>(i) != keep_idx && fds[i] >= 0) {
                close(fds[i]);
                fds[i] = -1;
            }
        }
    };

    size_t pending_cnt = 0;
    for (size_t i = 0; i < n; ++i) {
        if (stop_flag.load(std::memory_order_acquire)) {
            close_all(-1);
            return -1;
        }
        const int fd = socket(cands[i].family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_TCP);
        if (fd < 0) continue;
        configure_low_latency_socket(fd, cands[i].family);
        if (n == 1u) {
            int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_FASTOPEN_CONNECT, &one, sizeof(one));
        }
        t0s[i] = now_ns();
        const int cr = connect(fd, reinterpret_cast<const struct sockaddr*>(&cands[i].addr), cands[i].addrlen);
        if (cr == 0) {
            out_rtt_us = static_cast<int32_t>((now_ns() - t0s[i]) / 1000ULL);
            out_winning_ip = cands[i].ip;
            fds[i] = fd;
            close_all(static_cast<int>(i));
            return fd;
        }
        if (errno == EINPROGRESS) {
            fds[i] = fd;
            ++pending_cnt;
        } else {
            close(fd);
        }
    }

    const uint64_t deadline_ns = now_ns() + 5000000000ULL;
    while (pending_cnt > 0 && !stop_flag.load(std::memory_order_acquire)) {
        const uint64_t now = now_ns();
        if (now >= deadline_ns) break;
        const int slice_ms = static_cast<int>(std::min<uint64_t>(250ULL, (deadline_ns - now) / 1000000ULL + 1ULL));

        struct pollfd pfds[kMaxRace]{};
        size_t pidx_to_cand[kMaxRace]{};
        nfds_t nfds = 0;
        for (size_t i = 0; i < n; ++i) {
            if (fds[i] >= 0) {
                pfds[nfds].fd = fds[i];
                pfds[nfds].events = POLLOUT;
                pidx_to_cand[nfds] = i;
                ++nfds;
            }
        }
        if (nfds == 0) break;

        const int pr = poll(pfds, nfds, slice_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;

        for (nfds_t j = 0; j < nfds; ++j) {
            if (pfds[j].revents == 0) continue;
            const size_t ci = pidx_to_cand[j];
            int so_err = 0;
            socklen_t slen = sizeof(so_err);
            if (getsockopt(fds[ci], SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err == 0) {
                out_rtt_us = static_cast<int32_t>((now_ns() - t0s[ci]) / 1000ULL);
                out_winning_ip = cands[ci].ip;
                const int win_fd = fds[ci];
                close_all(static_cast<int>(ci));
                return win_fd;
            }
            close(fds[ci]);
            fds[ci] = -1;
            --pending_cnt;
        }
    }

    close_all(-1);
    return -1;
}

void pin_thread_to_nic_irq_cpu() {
    std::ifstream route_in("/proc/net/route");
    if (!route_in) return;
    std::string line, iface;
    std::getline(route_in, line);
    while (std::getline(route_in, line)) {
        char ifname[64]{};
        unsigned long dest = 1;
        if (std::sscanf(line.c_str(), "%63s %lx", ifname, &dest) == 2 && dest == 0UL) {
            iface = ifname;
            break;
        }
    }
    if (iface.empty()) return;

    int irq_num = -1;
    const std::string msi_dir = "/sys/class/net/" + iface + "/device/msi_irqs";
    if (DIR* d = opendir(msi_dir.c_str())) {
        struct dirent* ent = nullptr;
        while ((ent = readdir(d)) != nullptr) {
            if (ent->d_name[0] >= '0' && ent->d_name[0] <= '9') {
                irq_num = std::atoi(ent->d_name);
                break;
            }
        }
        closedir(d);
    }
    if (irq_num < 0) {
        std::ifstream irq_in("/sys/class/net/" + iface + "/device/irq");
        if (irq_in) irq_in >> irq_num;
    }
    if (irq_num < 0) return;

    std::ifstream aff_in("/proc/irq/" + std::to_string(irq_num) + "/effective_affinity_list");
    if (!aff_in) {
        aff_in.open("/proc/irq/" + std::to_string(irq_num) + "/smp_affinity_list");
    }
    int target_cpu = -1;
    if (aff_in && (aff_in >> target_cpu) && target_cpu >= 0 && target_cpu < CPU_SETSIZE) {
        cpu_set_t cpuset;
        CPU_ZERO(&cpuset);
        CPU_SET(target_cpu, &cpuset);
        pthread_setaffinity_np(pthread_self(), sizeof(cpuset), &cpuset);
    }
}

}  // namespace

NetClient::~NetClient() {
    stop();
}

void NetClient::prewarm_dns(const std::vector<std::string>& hosts, const std::atomic<bool>& stop_flag) {
    for (const std::string& h : hosts) {
        if (stop_flag.load(std::memory_order_acquire)) return;
        if (h.empty()) continue;
        CandidateAddr lit{};
        if (ip_to_candidate(h, 25565, lit)) continue;
        {
            std::lock_guard<std::mutex> lk(g_dns_mu);
            load_dns_cache_locked();
            const int64_t now_s = static_cast<int64_t>(std::time(nullptr));
            auto it = g_dns_cache.find(h);
            if (it != g_dns_cache.end() && it->second.expires_at > now_s) continue;
        }
        struct addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_flags = AI_ADDRCONFIG;
        struct addrinfo* res = nullptr;
        if (getaddrinfo(h.c_str(), "25565", &hints, &res) != 0 || !res) {
            continue;
        }
        std::vector<std::string> ips;
        for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
            char ipbuf[INET6_ADDRSTRLEN]{};
            if (p->ai_family == AF_INET && p->ai_addrlen >= sizeof(sockaddr_in)) {
                const auto* s4 = reinterpret_cast<const struct sockaddr_in*>(p->ai_addr);
                if (inet_ntop(AF_INET, &s4->sin_addr, ipbuf, sizeof(ipbuf))) {
                    if (std::find(ips.begin(), ips.end(), ipbuf) == ips.end() && ips.size() < 6u) {
                        ips.emplace_back(ipbuf);
                    }
                }
            } else if (p->ai_family == AF_INET6 && p->ai_addrlen >= sizeof(sockaddr_in6)) {
                const auto* s6 = reinterpret_cast<const struct sockaddr_in6*>(p->ai_addr);
                if (inet_ntop(AF_INET6, &s6->sin6_addr, ipbuf, sizeof(ipbuf))) {
                    if (std::find(ips.begin(), ips.end(), ipbuf) == ips.end() && ips.size() < 6u) {
                        ips.emplace_back(ipbuf);
                    }
                }
            }
        }
        freeaddrinfo(res);
        if (!ips.empty()) {
            std::lock_guard<std::mutex> lk(g_dns_mu);
            load_dns_cache_locked();
            DnsCacheEntry e;
            e.expires_at = static_cast<int64_t>(std::time(nullptr)) + 600;
            e.ips = std::move(ips);
            g_dns_cache[h] = std::move(e);
            save_dns_cache_locked();
        }
    }
}

void NetClient::start_connect(const std::string& host, uint16_t port, const std::string& username) {
    stop();
    host_ = host;
    port_ = port;
    username_ = username;
    stop_flag_.store(false, std::memory_order_release);
    state_.store(static_cast<int>(NetState::Connecting), std::memory_order_release);
    compression_threshold_.store(-1, std::memory_order_release);
    rx_packets_.store(0, std::memory_order_relaxed);
    tx_packets_.store(0, std::memory_order_relaxed);
    keepalives_echoed_.store(0, std::memory_order_relaxed);
    tx_confirms_fast_echoed_.store(0, std::memory_order_relaxed);
    tcp_rtt_ms_.store(0, std::memory_order_relaxed);
    tcp_rtt_us_.store(0, std::memory_order_relaxed);
    tcp_min_rtt_us_.store(0, std::memory_order_relaxed);
    rx_ready_.store(false, std::memory_order_release);
    rx_causal_enqueued_seq_.store(0, std::memory_order_release);
    rx_causal_handled_seq_.store(0, std::memory_order_release);
    tx_pending_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(status_mu_);
        status_text_ = "Connecting to " + host + ":" + std::to_string(port);
    }
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        tx_sock_fd_ = -1;
        tx_buf_.clear();
        if (tx_buf_.capacity() < 4096u) tx_buf_.reserve(4096u);
        tx_sent_ = 0;
        tx_batch_depth_ = 0;
        tx_batch_dirty_ = false;
    }
    {
        std::lock_guard<std::mutex> lk(rx_mu_);
        rx_queue_.clear();
        rx_queue_.end_seq = 0;
        rx_queue_.causal_end_seq = 0;
    }
    wake_fd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    io_thread_ = std::thread(&NetClient::io_loop, this);
}

void NetClient::stop() {
    stop_flag_.store(true, std::memory_order_release);
    wake_io();
    if (io_thread_.joinable()) {
        io_thread_.join();
    }
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        tx_sock_fd_ = -1;
    }
    if (sock_fd_ >= 0) {
        close(sock_fd_);
        sock_fd_ = -1;
    }
    if (wake_fd_ >= 0) {
        close(wake_fd_);
        wake_fd_ = -1;
    }
}

void NetClient::wake_io() {
    if (wake_fd_ >= 0) {
        const uint64_t one = 1;
        [[maybe_unused]] ssize_t n = write(wake_fd_, &one, sizeof(one));
    }
}

void NetClient::fail_with(const std::string& msg) {
    {
        std::lock_guard<std::mutex> lk(status_mu_);
        status_text_ = msg;
    }
    state_.store(static_cast<int>(NetState::Failed), std::memory_order_release);
}

void NetClient::enqueue_tx_locked(int32_t id, const uint8_t* data, size_t len) {
    const int32_t thr = compression_threshold_.load(std::memory_order_acquire);
    PacketFramer::encode_packet(id, data, len, thr, tx_buf_);
    tx_packets_.fetch_add(1, std::memory_order_relaxed);
}

bool NetClient::flush_tx_locked(bool& need_epollout) {
    if (tx_sock_fd_ < 0) {
        need_epollout = false;
        tx_pending_.store(false, std::memory_order_release);
        return true;
    }
    while (tx_sent_ < tx_buf_.size()) {
        const ssize_t w = send(tx_sock_fd_, tx_buf_.data() + tx_sent_,
                               tx_buf_.size() - tx_sent_, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (w > 0) {
            tx_sent_ += static_cast<size_t>(w);
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS) {
            need_epollout = true;
            tx_pending_.store(true, std::memory_order_release);
            return true;
        } else {
            need_epollout = true;
            tx_pending_.store(true, std::memory_order_release);
            return false;
        }
    }
    tx_buf_.clear();
    tx_sent_ = 0;
    need_epollout = false;
    tx_pending_.store(false, std::memory_order_release);
    return true;
}

bool NetClient::send_small_or_enqueue_locked(int32_t id, const uint8_t* data, size_t len, bool& need_epollout) {
    const int32_t thr = compression_threshold_.load(std::memory_order_acquire);
    uint8_t wire[128];
    size_t wlen = 0;
    if (tx_sock_fd_ >= 0 && tx_buf_.empty() &&
        PacketFramer::encode_small_uncompressed(id, data, len, thr, wire, sizeof(wire), wlen)) {
        tx_packets_.fetch_add(1, std::memory_order_relaxed);
        size_t sent = 0;
        while (sent < wlen) {
            const ssize_t w = send(tx_sock_fd_, wire + sent, wlen - sent, MSG_NOSIGNAL | MSG_DONTWAIT);
            if (w > 0) {
                sent += static_cast<size_t>(w);
            } else if (errno == EINTR) {
                continue;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS) {
                tx_buf_.insert(tx_buf_.end(), wire + sent, wire + wlen);
                tx_sent_ = 0;
                need_epollout = true;
                tx_pending_.store(true, std::memory_order_release);
                return true;
            } else {
                tx_buf_.insert(tx_buf_.end(), wire + sent, wire + wlen);
                tx_sent_ = 0;
                need_epollout = true;
                tx_pending_.store(true, std::memory_order_release);
                return false;
            }
        }
        need_epollout = false;
        tx_pending_.store(false, std::memory_order_release);
        return true;
    }
    enqueue_tx_locked(id, data, len);
    return flush_tx_locked(need_epollout);
}

void NetClient::begin_tx_batch() {
    std::lock_guard<std::mutex> lk(tx_mu_);
    ++tx_batch_depth_;
}

void NetClient::end_tx_batch() {
    bool should_wake = false;
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        if (tx_batch_depth_ > 0) --tx_batch_depth_;
        if (tx_batch_depth_ == 0 && tx_batch_dirty_) {
            tx_batch_dirty_ = false;
            bool need_ep = false;
            if (!flush_tx_locked(need_ep) || need_ep) {
                should_wake = true;
            }
        }
    }
    if (should_wake) {
        wake_io();
    }
}

void NetClient::flush_tx_batch_now() {
    bool should_wake = false;
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        if (!tx_buf_.empty()) {
            tx_batch_dirty_ = false;
            bool need_ep = false;
            if (!flush_tx_locked(need_ep) || need_ep) {
                should_wake = true;
            }
        }
    }
    if (should_wake) {
        wake_io();
    }
}

void NetClient::send_packet(const p47::RawPacket& pkt) {
    bool should_wake = false;
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        if (tx_batch_depth_ > 0) {
            enqueue_tx_locked(pkt.id, pkt.data.data(), pkt.data.size());
            tx_batch_dirty_ = true;
        } else {
            bool need_ep = false;
            if (!send_small_or_enqueue_locked(pkt.id, pkt.data.data(), pkt.data.size(), need_ep) || need_ep) {
                should_wake = true;
            }
        }
    }
    if (should_wake) wake_io();
}

void NetClient::send_packet_pair(const p47::RawPacket& a, const p47::RawPacket& b) {
    bool should_wake = false;
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        enqueue_tx_locked(a.id, a.data.data(), a.data.size());
        enqueue_tx_locked(b.id, b.data.data(), b.data.size());
        if (tx_batch_depth_ > 0) {
            tx_batch_dirty_ = true;
        } else {
            bool need_ep = false;
            if (!flush_tx_locked(need_ep) || need_ep) {
                should_wake = true;
            }
        }
    }
    if (should_wake) wake_io();
}

void NetClient::send_packet_batch(const p47::RawPacket* pkts, size_t count) {
    if (!pkts || count == 0) return;
    bool should_wake = false;
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        for (size_t i = 0; i < count; ++i) {
            enqueue_tx_locked(pkts[i].id, pkts[i].data.data(), pkts[i].data.size());
        }
        if (tx_batch_depth_ > 0) {
            tx_batch_dirty_ = true;
        } else {
            bool need_ep = false;
            if (!flush_tx_locked(need_ep) || need_ep) {
                should_wake = true;
            }
        }
    }
    if (should_wake) wake_io();
}

void NetClient::drain_incoming(RxBatch& out) {
    out.clear();
    out.end_seq = 0;
    out.causal_end_seq = 0;
    std::lock_guard<std::mutex> lk(rx_mu_);
    out.data.swap(rx_queue_.data);
    out.spans.swap(rx_queue_.spans);
    out.end_seq = rx_queue_.end_seq;
    out.causal_end_seq = rx_queue_.causal_end_seq;
    rx_ready_.store(false, std::memory_order_release);
}

NetStats NetClient::stats() const {
    NetStats s;
    s.state = static_cast<NetState>(state_.load(std::memory_order_acquire));
    s.rx_packets = rx_packets_.load(std::memory_order_relaxed);
    s.tx_packets = tx_packets_.load(std::memory_order_relaxed);
    s.keepalives_echoed = keepalives_echoed_.load(std::memory_order_relaxed);
    s.tx_confirms_fast_echoed = tx_confirms_fast_echoed_.load(std::memory_order_relaxed);
    s.compression_threshold = compression_threshold_.load(std::memory_order_acquire);
    s.tcp_rtt_ms = tcp_rtt_ms_.load(std::memory_order_relaxed);
    s.tcp_rtt_us = tcp_rtt_us_.load(std::memory_order_relaxed);
    s.tcp_min_rtt_us = tcp_min_rtt_us_.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(status_mu_);
    s.status_text = status_text_;
    return s;
}

void NetClient::refresh_tcp_info() {
    if (sock_fd_ < 0) return;
    struct tcp_info ti{};
    socklen_t len = sizeof(ti);
    if (getsockopt(sock_fd_, IPPROTO_TCP, TCP_INFO, &ti, &len) == 0 && ti.tcpi_rtt > 0u) {
        const int32_t rtt_us = static_cast<int32_t>(ti.tcpi_rtt);
        tcp_rtt_us_.store(rtt_us, std::memory_order_relaxed);
        tcp_rtt_ms_.store((rtt_us + 500) / 1000, std::memory_order_relaxed);
        auto read_min_rtt = [](const auto& x) -> uint32_t {
            if constexpr (requires { x.tcpi_min_rtt; }) {
                return x.tcpi_min_rtt;
            } else {
                return 0u;
            }
        };
        const uint32_t kmin = read_min_rtt(ti);
        if (kmin > 0u && kmin != 0xFFFFFFFFu) {
            tcp_min_rtt_us_.store(static_cast<int32_t>(kmin), std::memory_order_relaxed);
        } else {
            const int32_t prev = tcp_min_rtt_us_.load(std::memory_order_relaxed);
            if (prev == 0 || rtt_us < prev) {
                tcp_min_rtt_us_.store(rtt_us, std::memory_order_relaxed);
            }
        }
    }
}

void NetClient::io_loop() {
    // Low-jitter real-time scheduling + 1ns timer slack + NIC IRQ CPU affinity for network I/O thread
#ifdef PR_SET_TIMERSLACK
    prctl(PR_SET_TIMERSLACK, 1L, 0L, 0L, 0L);
#endif
    pin_thread_to_nic_irq_cpu();
    {
        struct sched_param sp{};
        sp.sched_priority = 10;
        if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0) {
            setpriority(PRIO_PROCESS, 0, -10);
        }
    }

    const std::string port_str = std::to_string(port_);
    int fd = -1;
    int32_t conn_rtt_us = 0;
    std::string winning_ip;
    bool used_cache = false;

    CandidateAddr literal_cand{};
    if (ip_to_candidate(host_, port_, literal_cand)) {
        std::vector<CandidateAddr> cands{literal_cand};
        fd = connect_parallel_candidates(cands, stop_flag_, conn_rtt_us, winning_ip);
    } else {
        std::vector<CandidateAddr> cached_cands;
        {
            std::lock_guard<std::mutex> lk(g_dns_mu);
            load_dns_cache_locked();
            const int64_t now_s = static_cast<int64_t>(std::time(nullptr));
            auto it = g_dns_cache.find(host_);
            if (it != g_dns_cache.end() && it->second.expires_at > now_s) {
                for (const std::string& ip : it->second.ips) {
                    CandidateAddr ca{};
                    if (ip_to_candidate(ip, port_, ca)) {
                        cached_cands.push_back(std::move(ca));
                    }
                }
            }
        }

        if (!cached_cands.empty()) {
            used_cache = true;
            fd = connect_parallel_candidates(cached_cands, stop_flag_, conn_rtt_us, winning_ip);
            if (fd < 0 && !stop_flag_.load(std::memory_order_acquire)) {
                std::lock_guard<std::mutex> lk(g_dns_mu);
                g_dns_cache.erase(host_);
                save_dns_cache_locked();
            }
        }

        if (fd < 0 && !stop_flag_.load(std::memory_order_acquire)) {
            used_cache = false;
            struct addrinfo hints{};
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = SOCK_STREAM;
            hints.ai_flags = AI_ADDRCONFIG;
            struct addrinfo* res = nullptr;
            const int gai = getaddrinfo(host_.c_str(), port_str.c_str(), &hints, &res);
            if (gai != 0 || !res) {
                fail_with(std::string("DNS error: ") + gai_strerror(gai));
                return;
            }

            std::vector<CandidateAddr> v4_cands, v6_cands;
            auto push_unique = [](std::vector<CandidateAddr>& dst, CandidateAddr ca) {
                for (const auto& ex : dst) {
                    if (ex.ip == ca.ip) return;
                }
                if (dst.size() < 6u) dst.push_back(std::move(ca));
            };
            for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
                char ipbuf[INET6_ADDRSTRLEN]{};
                if (p->ai_family == AF_INET && p->ai_addrlen >= sizeof(sockaddr_in)) {
                    const auto* s4 = reinterpret_cast<const struct sockaddr_in*>(p->ai_addr);
                    if (inet_ntop(AF_INET, &s4->sin_addr, ipbuf, sizeof(ipbuf))) {
                        CandidateAddr ca{};
                        std::memcpy(&ca.addr, p->ai_addr, p->ai_addrlen);
                        ca.addrlen = p->ai_addrlen;
                        ca.family = AF_INET;
                        ca.ip = ipbuf;
                        push_unique(v4_cands, std::move(ca));
                    }
                } else if (p->ai_family == AF_INET6 && p->ai_addrlen >= sizeof(sockaddr_in6)) {
                    const auto* s6 = reinterpret_cast<const struct sockaddr_in6*>(p->ai_addr);
                    if (inet_ntop(AF_INET6, &s6->sin6_addr, ipbuf, sizeof(ipbuf))) {
                        CandidateAddr ca{};
                        std::memcpy(&ca.addr, p->ai_addr, p->ai_addrlen);
                        ca.addrlen = p->ai_addrlen;
                        ca.family = AF_INET6;
                        ca.ip = ipbuf;
                        push_unique(v6_cands, std::move(ca));
                    }
                }
            }
            freeaddrinfo(res);

            std::vector<CandidateAddr> cands;
            cands.reserve(6u);
            for (auto& ca : v4_cands) {
                if (cands.size() < 6u) cands.push_back(std::move(ca));
            }
            for (auto& ca : v6_cands) {
                if (cands.size() < 6u) cands.push_back(std::move(ca));
            }

            fd = connect_parallel_candidates(cands, stop_flag_, conn_rtt_us, winning_ip);
            if (fd >= 0 && !cands.empty()) {
                std::lock_guard<std::mutex> lk(g_dns_mu);
                load_dns_cache_locked();
                DnsCacheEntry e;
                e.expires_at = static_cast<int64_t>(std::time(nullptr)) + 600;
                if (!winning_ip.empty()) e.ips.push_back(winning_ip);
                for (const auto& ca : cands) {
                    if (ca.ip != winning_ip) e.ips.push_back(ca.ip);
                }
                g_dns_cache[host_] = std::move(e);
                save_dns_cache_locked();
            }
        } else if (fd >= 0 && used_cache && !winning_ip.empty()) {
            // Promote winning IP to slot 0 if needed
            std::lock_guard<std::mutex> lk(g_dns_mu);
            auto it = g_dns_cache.find(host_);
            if (it != g_dns_cache.end() && !it->second.ips.empty() && it->second.ips[0] != winning_ip) {
                auto pos = std::find(it->second.ips.begin(), it->second.ips.end(), winning_ip);
                if (pos != it->second.ips.end()) {
                    std::rotate(it->second.ips.begin(), pos, pos + 1);
                    save_dns_cache_locked();
                }
            }
        }
    }

    if (fd < 0) {
        if (!stop_flag_.load(std::memory_order_acquire)) {
            fail_with("TCP connect failed to " + host_ + ":" + port_str);
        }
        return;
    }

    tcp_rtt_us_.store(conn_rtt_us, std::memory_order_relaxed);
    tcp_rtt_ms_.store((conn_rtt_us + 500) / 1000, std::memory_order_relaxed);
    sock_fd_ = fd;
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        tx_sock_fd_ = fd;
        tx_sent_ = 0;
    }

    int ep = epoll_create1(EPOLL_CLOEXEC);
    if (ep < 0) {
        std::lock_guard<std::mutex> lk(tx_mu_);
        tx_sock_fd_ = -1;
        fail_with("epoll_create1 failed");
        return;
    }

    struct IoCleanup {
        NetClient* self;
        int ep_fd;
        ~IoCleanup() {
            if (ep_fd >= 0) close(ep_fd);
            std::lock_guard<std::mutex> lk(self->tx_mu_);
            self->tx_sock_fd_ = -1;
            if (self->sock_fd_ >= 0) {
                close(self->sock_fd_);
                self->sock_fd_ = -1;
            }
        }
    } io_cleanup{this, ep};

#ifdef TCP_QUICKACK
    {
        int one = 1;
        setsockopt(sock_fd_, IPPROTO_TCP, TCP_QUICKACK, &one, sizeof(one));
    }
#endif
    refresh_tcp_info();

    auto set_sock_events = [&](uint32_t ev) {
        struct epoll_event e{};
        e.events = ev;
        e.data.fd = sock_fd_;
        epoll_ctl(ep, EPOLL_CTL_MOD, sock_fd_, &e);
    };

    {
        struct epoll_event ev{};
        ev.events = EPOLLIN | EPOLLRDHUP | EPOLLHUP | EPOLLERR | EPOLLOUT;
        ev.data.fd = sock_fd_;
        epoll_ctl(ep, EPOLL_CTL_ADD, sock_fd_, &ev);
    }
    if (wake_fd_ >= 0) {
        struct epoll_event ev{};
        ev.events = EPOLLIN;
        ev.data.fd = wake_fd_;
        epoll_ctl(ep, EPOLL_CTL_ADD, wake_fd_, &ev);
    }

    // Send Handshake (nextState=2 Login) + LoginStart immediately
    {
        auto hs = p47::build_handshake(47, host_, port_, 2);
        auto ls = p47::build_login_start(username_);
        std::lock_guard<std::mutex> lk(tx_mu_);
        enqueue_tx_locked(hs.id, hs.data.data(), hs.data.size());
        enqueue_tx_locked(ls.id, ls.data.data(), ls.data.size());
        bool dummy_w = false;
        flush_tx_locked(dummy_w);
    }
    state_.store(static_cast<int>(NetState::Login), std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(status_mu_);
        status_text_ = "Logging in as " + username_;
    }

    PacketFramer framer;
    RxBatch batch;
    batch.data.reserve(65536u);
    batch.spans.reserve(64u);
    bool prev_want_write = tx_pending_.load(std::memory_order_acquire);
    if (!prev_want_write) {
        set_sock_events(EPOLLIN | EPOLLRDHUP | EPOLLHUP | EPOLLERR);
    }
    uint64_t last_rtt_poll_ns = now_ns();

    while (!stop_flag_.load(std::memory_order_acquire)) {
        bool want_write = false;
        if (tx_pending_.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> lk(tx_mu_);
            if (!flush_tx_locked(want_write)) {
                fail_with("TCP send error");
                return;
            }
        }
        if (want_write != prev_want_write) {
            set_sock_events(EPOLLIN | EPOLLRDHUP | EPOLLHUP | EPOLLERR | (want_write ? EPOLLOUT : 0u));
            prev_want_write = want_write;
        }

        struct epoll_event events[4];
        const int nfds = epoll_wait(ep, events, 4, 50);
        if (nfds < 0) {
            if (errno == EINTR) continue;
            fail_with("epoll_wait error");
            break;
        }

        const uint64_t now_loop = now_ns();
        if (now_loop - last_rtt_poll_ns >= 500000000ULL) {
            refresh_tcp_info();
            last_rtt_poll_ns = now_loop;
        }

        bool sock_closed = false;
        for (int i = 0; i < nfds; ++i) {
            if (events[i].data.fd == wake_fd_) {
                uint64_t val = 0;
                while (read(wake_fd_, &val, sizeof(val)) > 0) {}
                continue;
            }
            if (events[i].data.fd == sock_fd_) {
                if (events[i].events & EPOLLOUT) {
                    tx_pending_.store(true, std::memory_order_release);
                }
                if (events[i].events & EPOLLIN) {
                    bool got_any_rx = false;
                    bool sent_tx_in_burst = false;
                    bool quickack_armed_in_loop = false;
                    bool batch_has_causal = false;
                    for (;;) {
                        constexpr size_t kRecvChunk = 65536u;
                        uint8_t* wptr = framer.prepare_rx(kRecvChunk);
                        const ssize_t r = recv(sock_fd_, wptr, kRecvChunk, 0);
                        if (r > 0) {
                            got_any_rx = true;
#ifdef TCP_QUICKACK
                            if (r >= 1024) {
                                int one = 1;
                                setsockopt(sock_fd_, IPPROTO_TCP, TCP_QUICKACK, &one, sizeof(one));
                                quickack_armed_in_loop = true;
                            }
#endif
                            framer.commit_rx(static_cast<size_t>(r));
                            for (;;) {
                                int32_t pid = -1;
                                const uint8_t* pdata = nullptr;
                                size_t plen = 0;
                                std::string ferr;
                                const int thr = compression_threshold_.load(std::memory_order_acquire);
                                const int pr = framer.pop_packet_view(thr, pid, pdata, plen, ferr);
                                if (pr < 0) {
                                    fail_with("Framer error: " + ferr);
                                    return;
                                }
                                if (pr == 0) break;

                                rx_packets_.fetch_add(1, std::memory_order_relaxed);
                                const NetState cur_st = static_cast<NetState>(state_.load(std::memory_order_acquire));

                                if (cur_st == NetState::Login) {
                                    ByteReader br(pdata, plen);
                                    if (pid == p47::kS_LoginDisconnect) {
                                        std::string raw_reason;
                                        br.read_string(raw_reason);
                                        const std::string msg = "Login disconnect: " + parse_chat_component(raw_reason);
                                        std::fprintf(stderr, "[net] %s\n", msg.c_str());
                                        fail_with(msg);
                                        return;
                                    } else if (pid == p47::kS_EncryptionRequest) {
                                        const std::string msg = "Server requires online-mode authentication (offline-only)";
                                        std::fprintf(stderr, "[net] %s\n", msg.c_str());
                                        fail_with(msg);
                                        return;
                                    } else if (pid == p47::kS_SetCompression) {
                                        int32_t new_thr = -1;
                                        if (br.read_varint(new_thr)) {
                                            compression_threshold_.store(new_thr, std::memory_order_release);
                                        }
                                    } else if (pid == p47::kS_LoginSuccess) {
                                        std::string uuid_str, uname;
                                        br.read_string(uuid_str);
                                        br.read_string(uname);
                                        state_.store(static_cast<int>(NetState::Play), std::memory_order_release);
                                        {
                                            std::lock_guard<std::mutex> lk(status_mu_);
                                            status_text_ = "In Play (" + uname + ")";
                                        }
                                        refresh_tcp_info();
                                        std::printf("[net] LoginSuccess uuid=%s user=%s (rtt=%dus/%dus ip=%s)\n",
                                                    uuid_str.c_str(), uname.c_str(),
                                                    tcp_rtt_us_.load(std::memory_order_relaxed),
                                                    tcp_min_rtt_us_.load(std::memory_order_relaxed),
                                                    winning_ip.c_str());
                                    }
                                } else if (cur_st == NetState::Play) {
                                    if (pid == p47::kS_PlaySetCompression) {
                                        ByteReader br(pdata, plen);
                                        int32_t new_thr = -1;
                                        if (br.read_varint(new_thr)) {
                                            compression_threshold_.store(new_thr, std::memory_order_release);
                                        }
                                    } else if (pid == p47::kS_KeepAlive) {
                                        ByteReader br(pdata, plen);
                                        int32_t ka_id = 0;
                                        if (br.read_varint(ka_id)) {
                                            const auto reply = p47::build_keep_alive(ka_id);
                                            bool need_ep = false;
                                            std::lock_guard<std::mutex> lk(tx_mu_);
                                            if (!send_small_or_enqueue_locked(reply.id, reply.data.data(), reply.data.size(), need_ep)) {
                                                fail_with("TCP send error");
                                                return;
                                            }
                                            sent_tx_in_burst = true;
                                            keepalives_echoed_.fetch_add(1, std::memory_order_relaxed);
                                        }
                                    } else if (pid == p47::kS_ConfirmTransaction) {
                                        ByteReader br(pdata, plen);
                                        int8_t wid = 0;
                                        int16_t action = 0;
                                        bool accepted = false;
                                        if (br.read_i8(wid) && br.read_i16(action) && br.read_bool(accepted) &&
                                            wid == 0 && !accepted && !batch_has_causal &&
                                            rx_causal_handled_seq_.load(std::memory_order_acquire) == rx_causal_enqueued_seq_.load(std::memory_order_relaxed)) {
                                            const auto reply = p47::build_confirm_transaction(wid, action, true);
                                            bool need_ep = false;
                                            std::lock_guard<std::mutex> lk(tx_mu_);
                                            if (!send_small_or_enqueue_locked(reply.id, reply.data.data(), reply.data.size(), need_ep)) {
                                                fail_with("TCP send error");
                                                return;
                                            }
                                            sent_tx_in_burst = true;
                                            tx_confirms_fast_echoed_.fetch_add(1, std::memory_order_relaxed);
                                        } else {
                                            batch_has_causal = true;
                                            const uint32_t off = static_cast<uint32_t>(batch.data.size());
                                            if (plen > 0u) {
                                                batch.data.insert(batch.data.end(), pdata, pdata + plen);
                                            }
                                            batch.spans.push_back({pid, off, static_cast<uint32_t>(plen)});
                                        }
                                    } else if (pid == p47::kS_Disconnect) {
                                        ByteReader br(pdata, plen);
                                        std::string raw_reason;
                                        br.read_string(raw_reason);
                                        const std::string msg = "Disconnected: " + parse_chat_component(raw_reason);
                                        std::fprintf(stderr, "[net] %s\n", msg.c_str());
                                        fail_with(msg);
                                        return;
                                    } else if (is_handled_play_packet(pid)) {
                                        if (is_causal_play_packet(pid)) {
                                            batch_has_causal = true;
                                        }
                                        const uint32_t off = static_cast<uint32_t>(batch.data.size());
                                        if (plen > 0u) {
                                            batch.data.insert(batch.data.end(), pdata, pdata + plen);
                                        }
                                        batch.spans.push_back({pid, off, static_cast<uint32_t>(plen)});
                                    }
                                }
                            }
                            if (!batch.empty()) {
                                const uint64_t cseq = batch_has_causal
                                    ? (rx_causal_enqueued_seq_.fetch_add(1, std::memory_order_relaxed) + 1ULL)
                                    : rx_causal_enqueued_seq_.load(std::memory_order_relaxed);
                                {
                                    std::lock_guard<std::mutex> lk(rx_mu_);
                                    const uint64_t seq = rx_queue_.end_seq + 1ULL;
                                    if (rx_queue_.empty()) {
                                        rx_queue_.data.swap(batch.data);
                                        rx_queue_.spans.swap(batch.spans);
                                    } else {
                                        const uint32_t base_off = static_cast<uint32_t>(rx_queue_.data.size());
                                        rx_queue_.data.insert(rx_queue_.data.end(), batch.data.begin(), batch.data.end());
                                        rx_queue_.spans.reserve(rx_queue_.spans.size() + batch.spans.size());
                                        for (RxPacketSpan sp : batch.spans) {
                                            sp.offset += base_off;
                                            rx_queue_.spans.push_back(sp);
                                        }
                                    }
                                    rx_queue_.end_seq = seq;
                                    rx_queue_.causal_end_seq = cseq;
                                    rx_ready_.store(true, std::memory_order_release);
                                }
                                batch.clear();
                                batch_has_causal = false;
                            }
                            if (static_cast<size_t>(r) < kRecvChunk) {
                                break;
                            }
                        } else if (r == 0) {
                            framer.commit_rx(0u);
                            sock_closed = true;
                            break;
                        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                            framer.commit_rx(0u);
                            break;
                        } else if (errno == EINTR) {
                            framer.commit_rx(0u);
                            continue;
                        } else {
                            framer.commit_rx(0u);
                            fail_with("TCP recv error");
                            return;
                        }
                    }
#ifdef TCP_QUICKACK
                    if (got_any_rx && !sent_tx_in_burst && !quickack_armed_in_loop) {
                        int one = 1;
                        setsockopt(sock_fd_, IPPROTO_TCP, TCP_QUICKACK, &one, sizeof(one));
                    }
#else
                    (void)got_any_rx;
                    (void)sent_tx_in_burst;
                    (void)quickack_armed_in_loop;
#endif
                }
                if (sock_closed || (events[i].events & (EPOLLRDHUP | EPOLLHUP | EPOLLERR))) {
                    if (used_cache && static_cast<NetState>(state_.load(std::memory_order_acquire)) == NetState::Login) {
                        std::lock_guard<std::mutex> lk(g_dns_mu);
                        g_dns_cache.erase(host_);
                        save_dns_cache_locked();
                    }
                    if (!stop_flag_.load(std::memory_order_acquire)) {
                        fail_with("Connection closed by remote");
                    }
                    return;
                }
            }
        }
    }
}

void pin_thread_to_nic_irq_cpu() {
    std::ifstream route_in("/proc/net/route");
    if (!route_in) return;
    std::string line, iface;
    std::getline(route_in, line);
    while (std::getline(route_in, line)) {
        char ifname[64]{};
        unsigned long dest = 1;
        if (std::sscanf(line.c_str(), "%63s %lx", ifname, &dest) == 2 && dest == 0UL) {
            iface = ifname;
            break;
        }
    }
    if (iface.empty()) return;

    int irq_num = -1;
    const std::string msi_dir = "/sys/class/net/" + iface + "/device/msi_irqs";
    if (DIR* d = opendir(msi_dir.c_str())) {
        struct dirent* ent = nullptr;
        while ((ent = readdir(d)) != nullptr) {
            if (ent->d_name[0] >= '0' && ent->d_name[0] <= '9') {
                irq_num = std::atoi(ent->d_name);
                break;
            }
        }
        closedir(d);
    }
    if (irq_num < 0) {
        std::ifstream irq_in("/sys/class/net/" + iface + "/device/irq");
        if (irq_in) irq_in >> irq_num;
    }
    if (irq_num < 0) return;

    std::ifstream aff_in("/proc/irq/" + std::to_string(irq_num) + "/effective_affinity_list");
    if (!aff_in) {
        aff_in.open("/proc/irq/" + std::to_string(irq_num) + "/smp_affinity_list");
    }
    int target_cpu = -1;
    if (aff_in && (aff_in >> target_cpu) && target_cpu >= 0 && target_cpu < CPU_SETSIZE) {
        cpu_set_t cpuset;
        CPU_ZERO(&cpuset);
        CPU_SET(target_cpu, &cpuset);
        pthread_setaffinity_np(pthread_self(), sizeof(cpuset), &cpuset);
    }
}

}  // namespace ss
