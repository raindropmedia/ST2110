#include "core/DnsSd.h"

#include <algorithm>
#include <cctype>

namespace st2110 {

namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

void put16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
}

void put32(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 3; i >= 0; --i) {
        out.push_back(static_cast<uint8_t>(v >> (8 * i)));
    }
}

void putName(std::vector<uint8_t>& out, const std::string& name) {
    size_t start = 0;
    while (start < name.size()) {
        size_t dot = name.find('.', start);
        if (dot == std::string::npos) {
            dot = name.size();
        }
        const size_t len = std::min<size_t>(dot - start, 63);
        out.push_back(static_cast<uint8_t>(len));
        out.insert(out.end(), name.begin() + static_cast<std::ptrdiff_t>(start),
                   name.begin() + static_cast<std::ptrdiff_t>(start + len));
        start = dot + 1;
    }
    out.push_back(0);
}

void putRecord(std::vector<uint8_t>& out, const std::string& name, uint16_t type, bool flush, uint32_t ttl,
               const std::vector<uint8_t>& rdata) {
    putName(out, name);
    put16(out, type);
    put16(out, static_cast<uint16_t>(1 | (flush ? 0x8000 : 0)));
    put32(out, ttl);
    put16(out, static_cast<uint16_t>(rdata.size()));
    out.insert(out.end(), rdata.begin(), rdata.end());
}

// Liest einen Namen ab pos (mit Kompressionszeigern); pos steht danach hinter dem Namen im Datenstrom.
bool readName(const uint8_t* d, size_t size, size_t& pos, std::string& name) {
    name.clear();
    size_t p = pos;
    bool jumped = false;
    int guard = 0;
    while (true) {
        if (p >= size || ++guard > 64) {
            return false;
        }
        const uint8_t len = d[p];
        if (len == 0) {
            if (!jumped) {
                pos = p + 1;
            }
            return true;
        }
        if ((len & 0xC0) == 0xC0) {
            if (p + 1 >= size) {
                return false;
            }
            const size_t target = static_cast<size_t>(((len & 0x3F) << 8) | d[p + 1]);
            if (!jumped) {
                pos = p + 2;
            }
            jumped = true;
            p = target;
            continue;
        }
        if ((len & 0xC0) != 0 || p + 1 + len > size) {
            return false;
        }
        if (!name.empty()) {
            name += '.';
        }
        name.append(reinterpret_cast<const char*>(d + p + 1), len);
        p += 1 + len;
    }
}

uint16_t rd16(const uint8_t* d) {
    return static_cast<uint16_t>((d[0] << 8) | d[1]);
}

std::string fqdn(const DnsSdService& s, const std::string& label) {
    return label + "." + s.type + ".local";
}

} // namespace

std::vector<uint8_t> buildDnsSdResponse(const DnsSdService& s, uint32_t ttl) {
    std::vector<uint8_t> out;
    put16(out, 0);      // ID
    put16(out, 0x8400); // Antwort, autoritativ
    put16(out, 0);
    put16(out, 5); // Antworten
    put16(out, 0);
    put16(out, 0);

    const std::string typeName = s.type + ".local";
    const std::string instanceName = fqdn(s, s.instance);
    const std::string hostName = s.host + ".local";

    std::vector<uint8_t> rd;
    putName(rd, typeName);
    putRecord(out, "_services._dns-sd._udp.local", kDnsTypePtr, false, ttl, rd);
    rd.clear();
    putName(rd, instanceName);
    putRecord(out, typeName, kDnsTypePtr, false, ttl, rd);
    rd.clear();
    put16(rd, 0);
    put16(rd, 0);
    put16(rd, s.port);
    putName(rd, hostName);
    putRecord(out, instanceName, kDnsTypeSrv, true, ttl, rd);
    rd.clear();
    for (const auto& t : s.txt) {
        rd.push_back(static_cast<uint8_t>(std::min<size_t>(t.size(), 255)));
        rd.insert(rd.end(), t.begin(),
                  t.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(t.size(), 255)));
    }
    if (rd.empty()) {
        rd.push_back(0);
    }
    putRecord(out, instanceName, kDnsTypeTxt, true, ttl, rd);
    rd.assign(s.ipv4.begin(), s.ipv4.end());
    putRecord(out, hostName, kDnsTypeA, true, ttl, rd);
    return out;
}

std::vector<DnsQuestion> parseDnsQuestions(const uint8_t* d, size_t size) {
    std::vector<DnsQuestion> out;
    if (size < 12 || (d[2] & 0x80) != 0) {
        return out;
    }
    const uint16_t count = rd16(d + 4);
    size_t pos = 12;
    for (uint16_t i = 0; i < count; ++i) {
        DnsQuestion q;
        if (!readName(d, size, pos, q.name) || pos + 4 > size) {
            return {};
        }
        q.name = lower(q.name);
        q.type = rd16(d + pos);
        q.unicastResponse = (d[pos + 2] & 0x80) != 0;
        pos += 4;
        out.push_back(std::move(q));
    }
    return out;
}

std::vector<DnsRecord> parseDnsRecords(const uint8_t* d, size_t size) {
    std::vector<DnsRecord> out;
    if (size < 12) {
        return out;
    }
    const uint16_t questions = rd16(d + 4);
    const uint16_t answers =
        static_cast<uint16_t>(rd16(d + 6) + rd16(d + 8) + rd16(d + 10)); // Antwort, Autorität, Zusatz
    size_t pos = 12;
    std::string name;
    for (uint16_t i = 0; i < questions; ++i) {
        if (!readName(d, size, pos, name) || pos + 4 > size) {
            return {};
        }
        pos += 4;
    }
    for (uint16_t i = 0; i < answers; ++i) {
        DnsRecord r;
        if (!readName(d, size, pos, r.name) || pos + 10 > size) {
            return {};
        }
        r.type = rd16(d + pos);
        r.ttl = (static_cast<uint32_t>(rd16(d + pos + 4)) << 16) | rd16(d + pos + 6);
        const size_t len = rd16(d + pos + 8);
        pos += 10;
        if (pos + len > size) {
            return {};
        }
        r.rdata.assign(d + pos, d + pos + len);
        size_t p = pos;
        if (r.type == kDnsTypePtr) {
            readName(d, size, p, r.target);
        } else if (r.type == kDnsTypeSrv && len > 6) {
            p = pos + 6;
            readName(d, size, p, r.target);
        }
        pos += len;
        out.push_back(std::move(r));
    }
    return out;
}

std::map<std::string, std::string> parseDnsTxt(const std::vector<uint8_t>& rdata) {
    std::map<std::string, std::string> out;
    size_t pos = 0;
    while (pos < rdata.size()) {
        const size_t len = rdata[pos++];
        if (pos + len > rdata.size()) {
            break;
        }
        const std::string item(reinterpret_cast<const char*>(rdata.data() + pos), len);
        pos += len;
        if (item.empty()) {
            continue;
        }
        const auto eq = item.find('=');
        out[lower(item.substr(0, eq))] = eq == std::string::npos ? std::string{} : item.substr(eq + 1);
    }
    return out;
}

std::vector<uint8_t> buildDnsQuery(const std::string& name, uint16_t type, bool unicast) {
    std::vector<uint8_t> out;
    put16(out, 0);
    put16(out, 0);
    put16(out, 1);
    put16(out, 0);
    put16(out, 0);
    put16(out, 0);
    putName(out, name);
    put16(out, type);
    put16(out, static_cast<uint16_t>(1 | (unicast ? 0x8000 : 0)));
    return out;
}

bool dnsSdQuestionMatches(const DnsSdService& s, const DnsQuestion& q) {
    const bool typeOk = q.type == kDnsTypeAny || q.type == kDnsTypePtr;
    const std::string typeName = lower(s.type + ".local");
    const std::string instance = lower(fqdn(s, s.instance));
    const std::string host = lower(s.host + ".local");
    if (q.name == typeName || q.name == "_services._dns-sd._udp.local") {
        return typeOk;
    }
    if (q.name == instance) {
        return q.type == kDnsTypeAny || q.type == kDnsTypeSrv || q.type == kDnsTypeTxt;
    }
    if (q.name == host) {
        return q.type == kDnsTypeAny || q.type == kDnsTypeA;
    }
    return false;
}

} // namespace st2110
