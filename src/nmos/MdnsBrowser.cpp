#include "nmos/MdnsBrowser.h"

#include "core/DnsSd.h"

#include <arpa/inet.h>
#include <chrono>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace st2110 {

std::optional<RegistryCandidate> browseNmosRegistry(const std::string& localIp, const std::string& apiVersion,
                                                    double timeoutSec, const std::atomic<bool>& stop,
                                                    std::string& error) {
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        error = std::string("mDNS-Socket: ") + std::strerror(errno);
        return std::nullopt;
    }
    if (!localIp.empty()) {
        in_addr local{};
        if (inet_pton(AF_INET, localIp.c_str(), &local) == 1) {
            ::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &local, sizeof local);
        }
    }
    const unsigned char ttl = 255;
    ::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
    sockaddr_in group{};
    group.sin_family = AF_INET;
    group.sin_port = htons(5353);
    inet_pton(AF_INET, "224.0.0.251", &group.sin_addr);

    auto ask = [&](const std::string& name, uint16_t type) {
        const auto q = buildDnsQuery(name, type);
        ::sendto(fd, q.data(), q.size(), 0, reinterpret_cast<sockaddr*>(&group), sizeof group);
    };

    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    auto elapsed = [&] { return std::chrono::duration<double>(Clock::now() - start).count(); };
    RegistryDirectory directory;
    double nextQuery = 0;
    uint8_t buf[2048];
    std::optional<RegistryCandidate> found;
    while (!stop && elapsed() < timeoutSec) {
        if (elapsed() >= nextQuery) {
            ask(RegistryDirectory::kServiceName, kDnsTypePtr);
            for (const auto& [name, type] : directory.followUps()) {
                ask(name, type);
            }
            nextQuery = elapsed() + 0.7;
        }
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, 100) > 0 && (p.revents & POLLIN) != 0) {
            const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
            if (n > 0) {
                directory.addMessage(buf, static_cast<size_t>(n));
            }
        }
        // Früher Abschluss: Registry gefunden und eine Sekunde lang Zeit für bessere Prioritäten gelassen.
        if (elapsed() >= 1.0 && (found = directory.best(apiVersion))) {
            break;
        }
    }
    ::close(fd);
    if (!found) {
        found = directory.best(apiVersion);
    }
    if (!found) {
        error = "Keine NMOS-Registry (_nmos-register._tcp, api_ver=" + apiVersion + ", http) gefunden";
    }
    return found;
}

} // namespace st2110
