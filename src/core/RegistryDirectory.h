#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace st2110 {

// Eine per DNS-SD gefundene NMOS-Registry (Dienst _nmos-register._tcp, AMWA IS-04 Abschnitt "Discovery").
struct RegistryCandidate {
    std::string instance;
    std::string host; // Ziel des SRV-Records
    std::string ip;   // IPv4-Adresse aus dem A-Record
    uint16_t port = 0;
    int priority = 100;                // TXT pri: 0 … 99 produktiv, ab 100 Entwicklung; kleiner gewinnt
    std::vector<std::string> versions; // TXT api_ver, z. B. {"v1.2", "v1.3"}
    std::string proto = "http";        // TXT api_proto
    bool complete() const { return !ip.empty() && port != 0; }
    std::string url() const { return proto + "://" + ip + ":" + std::to_string(port); }
};

// Sammelt die Antworten auf eine Suche nach _nmos-register._tcp (mDNS-Nachrichten ohne Sockets) und wählt die
// Registry: Protokoll http, passende API-Version, kleinste Priorität, bei Gleichstand der Instanzname.
class RegistryDirectory {
  public:
    // Verarbeitet eine mDNS-Nachricht; Antworten mit TTL 0 entfernen Einträge.
    void addMessage(const uint8_t* data, size_t size);

    std::vector<RegistryCandidate> candidates() const;
    std::optional<RegistryCandidate> best(const std::string& apiVersion) const;

    // Noch fehlende Angaben als Fragen (Name, Typ): SRV/TXT einer Instanz, A-Record eines Hosts.
    std::vector<std::pair<std::string, uint16_t>> followUps() const;

    static constexpr const char* kServiceName = "_nmos-register._tcp.local";

  private:
    struct Instance {
        bool hasSrv = false;
        bool hasTxt = false;
        std::string target;
        uint16_t port = 0;
        std::map<std::string, std::string> txt;
    };
    std::map<std::string, Instance> instances_; // vollständiger Name (klein) → Angaben
    std::map<std::string, std::string> hosts_;  // Rechnername (klein) → IPv4
};

} // namespace st2110
