#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace st2110 {

// Minimaler mDNS/DNS-SD-Baustein (RFC 6762/6763) für die Ankündigung des NMOS-Knotens ohne Registry (AMWA
// IS-04, Peer-to-Peer: Dienst _nmos-node._tcp). Nur IPv4, keine Namenskompression beim Erzeugen.
struct DnsSdService {
    std::string instance;                 // "st2110-monitor" (ein Label, ohne Punkte)
    std::string type = "_nmos-node._tcp"; // Diensttyp ohne ".local"
    std::string host;                     // Rechnername ohne ".local"
    std::array<uint8_t, 4> ipv4{};
    uint16_t port = 0;
    std::vector<std::string> txt; // "api_ver=v1.3"
};

constexpr uint16_t kDnsTypeA = 1;
constexpr uint16_t kDnsTypePtr = 12;
constexpr uint16_t kDnsTypeTxt = 16;
constexpr uint16_t kDnsTypeSrv = 33;
constexpr uint16_t kDnsTypeAny = 255;

// Antwort mit PTR (Diensttyp → Instanz, Dienstverzeichnis), SRV, TXT und A; ttl 0 für die Abmeldung.
std::vector<uint8_t> buildDnsSdResponse(const DnsSdService& service, uint32_t ttl);

struct DnsQuestion {
    std::string name; // klein geschrieben, ohne Endpunkt: "_nmos-node._tcp.local"
    uint16_t type = 0;
    bool unicastResponse = false; // QU-Bit
};

// Fragen einer Anfrage (QR = 0); leer bei Antworten und kaputten Paketen.
std::vector<DnsQuestion> parseDnsQuestions(const uint8_t* data, size_t size);

struct DnsRecord {
    std::string name;
    uint16_t type = 0;
    uint32_t ttl = 0;
    std::vector<uint8_t> rdata;
    std::string target; // bei PTR und SRV der dekodierte Name
};
// Alle Records einer Nachricht (Antwort-, Autoritäts- und Zusatzteil).
std::vector<DnsRecord> parseDnsRecords(const uint8_t* data, size_t size);

// TXT-Zeichenketten "schlüssel=wert" (ohne "=": Wert leer); Schlüssel klein geschrieben.
std::map<std::string, std::string> parseDnsTxt(const std::vector<uint8_t>& rdata);

// Anfrage mit einer Frage (für Tests).
std::vector<uint8_t> buildDnsQuery(const std::string& name, uint16_t type, bool unicastResponse = false);

// Fragt der Teilnehmer nach etwas, das der Dienst beantwortet (Typ, Instanz, Host, Dienstverzeichnis)?
bool dnsSdQuestionMatches(const DnsSdService& service, const DnsQuestion& question);

} // namespace st2110
