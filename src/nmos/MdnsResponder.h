#pragma once

#include "core/DnsSd.h"

#include <atomic>
#include <string>
#include <thread>

namespace st2110 {

// Kündigt einen DNS-SD-Dienst per Multicast-DNS an (UDP 224.0.0.251:5353, nur Linux/IPv4): zweimal beim
// Start, beantwortet passende Anfragen und meldet sich beim Beenden mit TTL 0 ab. Läuft neben einem
// avahi-daemon (SO_REUSEPORT).
class MdnsResponder {
  public:
    explicit MdnsResponder(DnsSdService service) : service_(std::move(service)) {}
    ~MdnsResponder();
    MdnsResponder(const MdnsResponder&) = delete;
    MdnsResponder& operator=(const MdnsResponder&) = delete;

    // Öffnet den Socket an der Schnittstelle mit der Adresse service.ipv4 und startet den Thread.
    bool start(std::string& error);
    void stop();

  private:
    void run();
    void send(uint32_t ttl);

    DnsSdService service_;
    int fd_ = -1;
    std::atomic<bool> stopping_{false};
    std::thread thread_;
};

} // namespace st2110
