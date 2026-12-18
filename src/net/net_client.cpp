#include "net/net_client.hpp"
#include "core/clock.hpp"
#include "net/byte_buf.hpp"
#include "net/chat_json.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

namespace ss {

NetClient::~NetClient() {
    stop();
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
    tcp_rtt_ms_.store(0, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(status_mu_);
        status_text_ = "Connecting to " + host + ":" + std::to_string(port);
    }
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        tx_buf_.clear();
        tx_batch_depth_ = 0;
        tx_batch_dirty_ = false;
    }
    {
        std::lock_guard<std::mutex> lk(rx_mu_);
        rx_queue_.clear();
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
            should_wake = true;
        }
    }
    if (should_wake) {
        wake_io();
    }
}

void NetClient::send_packet(p47::RawPacket pkt) {
    bool batched = false;
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        enqueue_tx_locked(pkt.id, pkt.data.data(), pkt.data.size());
        if (tx_batch_depth_ > 0) {
            tx_batch_dirty_ = true;
            batched = true;
        }
    }
    if (!batched) wake_io();
}

void NetClient::send_packet_pair(p47::RawPacket a, p47::RawPacket b) {
    bool batched = false;
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        enqueue_tx_locked(a.id, a.data.data(), a.data.size());
        enqueue_tx_locked(b.id, b.data.data(), b.data.size());
        if (tx_batch_depth_ > 0) {
            tx_batch_dirty_ = true;
            batched = true;
        }
    }
    if (!batched) wake_io();
}

void NetClient::send_packet_batch(const p47::RawPacket* pkts, size_t count) {
    if (!pkts || count == 0) return;
    bool batched = false;
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        for (size_t i = 0; i < count; ++i) {
            enqueue_tx_locked(pkts[i].id, pkts[i].data.data(), pkts[i].data.size());
        }
        if (tx_batch_depth_ > 0) {
            tx_batch_dirty_ = true;
            batched = true;
        }
    }
    if (!batched) wake_io();
}

void NetClient::drain_incoming(std::vector<IncomingPacket>& out) {
    out.clear();
    std::lock_guard<std::mutex> lk(rx_mu_);
    out.swap(rx_queue_);
}

NetStats NetClient::stats() const {
    NetStats s;
    s.state = static_cast<NetState>(state_.load(std::memory_order_acquire));
    s.rx_packets = rx_packets_.load(std::memory_order_relaxed);
    s.tx_packets = tx_packets_.load(std::memory_order_relaxed);
    s.keepalives_echoed = keepalives_echoed_.load(std::memory_order_relaxed);
    s.compression_threshold = compression_threshold_.load(std::memory_order_acquire);
    s.tcp_rtt_ms = tcp_rtt_ms_.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(status_mu_);
    s.status_text = status_text_;
    return s;
}

void NetClient::io_loop() {
    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    const std::string port_str = std::to_string(port_);
    struct addrinfo* res = nullptr;
    const int gai = getaddrinfo(host_.c_str(), port_str.c_str(), &hints, &res);
    if (gai != 0 || !res) {
        fail_with(std::string("DNS error: ") + gai_strerror(gai));
        return;
    }

    int fd = -1;
    for (struct addrinfo* p = res; p != nullptr && !stop_flag_.load(std::memory_order_acquire); p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, p->ai_protocol);
        if (fd < 0) continue;

        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        int tos = IPTOS_LOWDELAY;
        if (p->ai_family == AF_INET) {
            setsockopt(fd, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
        }
#ifdef IPV6_TCLASS
        else if (p->ai_family == AF_INET6) {
            setsockopt(fd, IPPROTO_IPV6, IPV6_TCLASS, &tos, sizeof(tos));
        }
#endif
#ifdef TCP_QUICKACK
        setsockopt(fd, IPPROTO_TCP, TCP_QUICKACK, &one, sizeof(one));
#endif
#ifdef SO_PRIORITY
        int prio = 6;
        setsockopt(fd, SOL_SOCKET, SO_PRIORITY, &prio, sizeof(prio));
#endif

        const uint64_t t_conn_start = now_ns();
        int cr = connect(fd, p->ai_addr, p->ai_addrlen);
        if (cr == 0) {
            tcp_rtt_ms_.store(static_cast<int32_t>((now_ns() - t_conn_start) / 1000000ULL), std::memory_order_relaxed);
            break;
        }
        if (errno == EINPROGRESS) {
            struct pollfd pfd{fd, POLLOUT, 0};
            const int pr = poll(&pfd, 1, 5000);
            int so_err = 0;
            socklen_t slen = sizeof(so_err);
            if (pr > 0 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err == 0) {
                tcp_rtt_ms_.store(static_cast<int32_t>((now_ns() - t_conn_start) / 1000000ULL), std::memory_order_relaxed);
                break;
            }
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);

    if (fd < 0) {
        fail_with("TCP connect failed to " + host_ + ":" + port_str);
        return;
    }
    sock_fd_ = fd;
#ifdef TCP_QUICKACK
    {
        int one = 1;
        setsockopt(sock_fd_, IPPROTO_TCP, TCP_QUICKACK, &one, sizeof(one));
    }
#endif

    int ep = epoll_create1(EPOLL_CLOEXEC);
    if (ep < 0) {
        fail_with("epoll_create1 failed");
        return;
    }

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
    }
    state_.store(static_cast<int>(NetState::Login), std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(status_mu_);
        status_text_ = "Logging in as " + username_;
    }

    PacketFramer framer;
    uint8_t recv_buf[65536];
    std::vector<IncomingPacket> batch;
    batch.reserve(64);
    size_t tx_sent = 0;
    bool prev_want_write = true;

    while (!stop_flag_.load(std::memory_order_acquire)) {
        // Flush queued outgoing bytes
        bool want_write = false;
        {
            std::lock_guard<std::mutex> lk(tx_mu_);
            while (tx_sent < tx_buf_.size()) {
                const ssize_t w = send(sock_fd_, tx_buf_.data() + tx_sent,
                                       tx_buf_.size() - tx_sent, MSG_NOSIGNAL);
                if (w > 0) {
                    tx_sent += static_cast<size_t>(w);
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    want_write = true;
                    break;
                } else {
                    fail_with("TCP send error");
                    close(ep);
                    return;
                }
            }
            if (tx_sent == tx_buf_.size()) {
                tx_buf_.clear();
                tx_sent = 0;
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

        bool sock_closed = false;
        for (int i = 0; i < nfds; ++i) {
            if (events[i].data.fd == wake_fd_) {
                uint64_t val = 0;
                while (read(wake_fd_, &val, sizeof(val)) > 0) {}
                continue;
            }
            if (events[i].data.fd == sock_fd_) {
                if (events[i].events & EPOLLIN) {
                    bool got_any_rx = false;
                    for (;;) {
                        const ssize_t r = recv(sock_fd_, recv_buf, sizeof(recv_buf), 0);
                        if (r > 0) {
                            got_any_rx = true;
                            framer.append_bytes(recv_buf, static_cast<size_t>(r));
                            for (;;) {
                                IncomingPacket pkt;
                                std::string ferr;
                                const int thr = compression_threshold_.load(std::memory_order_acquire);
                                const int pr = framer.pop_packet(thr, pkt, ferr);
                                if (pr < 0) {
                                    fail_with("Framer error: " + ferr);
                                    close(ep);
                                    return;
                                }
                                if (pr == 0) break;

                                rx_packets_.fetch_add(1, std::memory_order_relaxed);
                                const NetState cur_st = static_cast<NetState>(state_.load(std::memory_order_acquire));

                                if (cur_st == NetState::Login) {
                                    ByteReader br(pkt.payload.data(), pkt.payload.size());
                                    if (pkt.id == p47::kS_LoginDisconnect) {
                                        std::string raw_reason;
                                        br.read_string(raw_reason);
                                        const std::string msg = "Login disconnect: " + parse_chat_component(raw_reason);
                                        std::fprintf(stderr, "[net] %s\n", msg.c_str());
                                        fail_with(msg);
                                        close(ep);
                                        return;
                                    } else if (pkt.id == p47::kS_EncryptionRequest) {
                                        const std::string msg = "Server requires online-mode authentication (offline-only)";
                                        std::fprintf(stderr, "[net] %s\n", msg.c_str());
                                        fail_with(msg);
                                        close(ep);
                                        return;
                                    } else if (pkt.id == p47::kS_SetCompression) {
                                        int32_t new_thr = -1;
                                        if (br.read_varint(new_thr)) {
                                            compression_threshold_.store(new_thr, std::memory_order_release);
                                        }
                                    } else if (pkt.id == p47::kS_LoginSuccess) {
                                        std::string uuid_str, uname;
                                        br.read_string(uuid_str);
                                        br.read_string(uname);
                                        state_.store(static_cast<int>(NetState::Play), std::memory_order_release);
                                        std::lock_guard<std::mutex> lk(status_mu_);
                                        status_text_ = "In Play (" + uname + ")";
                                        std::printf("[net] LoginSuccess uuid=%s user=%s\n", uuid_str.c_str(), uname.c_str());
                                    }
                                } else if (cur_st == NetState::Play) {
                                    if (pkt.id == p47::kS_PlaySetCompression) {
                                        ByteReader br(pkt.payload.data(), pkt.payload.size());
                                        int32_t new_thr = -1;
                                        if (br.read_varint(new_thr)) {
                                            compression_threshold_.store(new_thr, std::memory_order_release);
                                        }
                                    } else if (pkt.id == p47::kS_KeepAlive) {
                                        ByteReader br(pkt.payload.data(), pkt.payload.size());
                                        int32_t ka_id = 0;
                                        if (br.read_varint(ka_id)) {
                                            auto reply = p47::build_keep_alive(ka_id);
                                            std::lock_guard<std::mutex> lk(tx_mu_);
                                            enqueue_tx_locked(reply.id, reply.data.data(), reply.data.size());
                                            keepalives_echoed_.fetch_add(1, std::memory_order_relaxed);
                                        }
                                    } else if (pkt.id == p47::kS_Disconnect) {
                                        ByteReader br(pkt.payload.data(), pkt.payload.size());
                                        std::string raw_reason;
                                        br.read_string(raw_reason);
                                        const std::string msg = "Disconnected: " + parse_chat_component(raw_reason);
                                        std::fprintf(stderr, "[net] %s\n", msg.c_str());
                                        fail_with(msg);
                                        close(ep);
                                        return;
                                    } else {
                                        batch.push_back(std::move(pkt));
                                    }
                                }
                            }
                            if (!batch.empty()) {
                                {
                                    std::lock_guard<std::mutex> lk(rx_mu_);
                                    if (rx_queue_.empty()) {
                                        rx_queue_.swap(batch);
                                    } else {
                                        rx_queue_.reserve(rx_queue_.size() + batch.size());
                                        for (auto& p : batch) {
                                            rx_queue_.push_back(std::move(p));
                                        }
                                    }
                                }
                                batch.clear();
                            }
                        } else if (r == 0) {
                            sock_closed = true;
                            break;
                        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
#ifdef TCP_QUICKACK
                            if (got_any_rx) {
                                int one = 1;
                                setsockopt(sock_fd_, IPPROTO_TCP, TCP_QUICKACK, &one, sizeof(one));
                            }
#else
                            (void)got_any_rx;
#endif
                            break;
                        } else {
                            fail_with("TCP recv error");
                            close(ep);
                            return;
                        }
                    }
                }
                if (sock_closed || (events[i].events & (EPOLLRDHUP | EPOLLHUP | EPOLLERR))) {
                    if (!stop_flag_.load(std::memory_order_acquire)) {
                        fail_with("Connection closed by remote");
                    }
                    close(ep);
                    return;
                }
            }
        }
    }
    close(ep);
}

}  // namespace ss
