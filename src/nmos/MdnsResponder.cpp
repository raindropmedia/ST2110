#include "nmos/MdnsResponder.h"

#include <arpa/inet.h>
#include <chrono>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace st2110 {

namespace {
constexpr const char* kGroup = "224.0.0.251";
constexpr uint16_t kMdnsPort = 5353;
} // namespace

MdnsResponder::~MdnsResponder() {
    stop();
}

bool MdnsResponder::start(std::string& error) {
    fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd_ < 0) {
        error = std::string("mDNS-Socket: ") + std::strerror(errno);
        return false;
    }
    const int one = 1;
    ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#ifdef SO_REUSEPORT
    ::setsockopt(fd_, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one);
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(kMdnsPort);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (::bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
        error = std::string("mDNS: Port 5353 nicht nutzbar: ") + std::strerror(errno);
        stop();
        return false;
    }
    in_addr local{};
    std::memcpy(&local.s_addr, service_.ipv4.data(), 4);
    ip_mreq mreq{};
    inet_pton(AF_INET, kGroup, &mreq.imr_multiaddr);
    mreq.imr_interface = local;
    if (::setsockopt(fd_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof mreq) != 0) {
        error = std::string("mDNS: Multicast-Gruppe nicht beitretbar: ") + std::strerror(errno);
        stop();
        return false;
    }
    ::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_IF, &local, sizeof local);
    const unsigned char ttl = 255;
    ::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
    ::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_LOOP, &one, sizeof one);
    stopping_ = false;
    thread_ = std::thread([this] { run(); });
    return true;
}

void MdnsResponder::send(uint32_t ttl) {
    if (fd_ < 0) {
        return;
    }
    const auto msg = buildDnsSdResponse(service_, ttl);
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(kMdnsPort);
    inet_pton(AF_INET, kGroup, &dst.sin_addr);
    ::sendto(fd_, msg.data(), msg.size(), 0, reinterpret_cast<sockaddr*>(&dst), sizeof dst);
}

void MdnsResponder::run() {
    using Clock = std::chrono::steady_clock;
    auto nextAnnounce = Clock::now();
    int announces = 0;
    auto lastReply = Clock::now() - std::chrono::seconds(1);
    uint8_t buf[1500];
    while (!stopping_) {
        const auto now = Clock::now();
        if (announces < 3 && now >= nextAnnounce) {
            send(120);
            ++announces;
            nextAnnounce = now + std::chrono::seconds(1);
        }
        pollfd p{fd_, POLLIN, 0};
        if (::poll(&p, 1, 200) <= 0 || (p.revents & POLLIN) == 0) {
            continue;
        }
        sockaddr_in from{};
        socklen_t len = sizeof from;
        const ssize_t n = ::recvfrom(fd_, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &len);
        if (n <= 0) {
            continue;
        }
        bool match = false;
        bool unicast = ntohs(from.sin_port) != kMdnsPort; // einfacher Anfragesteller (z. B. unser Browser)
        for (const auto& q : parseDnsQuestions(buf, static_cast<size_t>(n))) {
            if (dnsSdQuestionMatches(service_, q)) {
                match = true;
                unicast = unicast || q.unicastResponse;
            }
        }
        if (match && unicast) {
            const auto msg = buildDnsSdResponse(service_, 120);
            ::sendto(fd_, msg.data(), msg.size(), 0, reinterpret_cast<sockaddr*>(&from), sizeof from);
            continue;
        }
        // höchstens eine Antwort je 250 ms (mehrere Fragesteller beantworten sich über die Gruppe selbst)
        if (match && Clock::now() - lastReply > std::chrono::milliseconds(250)) {
            lastReply = Clock::now();
            send(120);
        }
    }
}

void MdnsResponder::stop() {
    stopping_ = true;
    if (thread_.joinable()) {
        thread_.join();
        send(0); // Abmeldung
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

} // namespace st2110
