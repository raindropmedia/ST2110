#include "core/RegistryDirectory.h"

#include "core/DnsSd.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace st2110 {

namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::vector<std::string> splitList(const std::string& text) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= text.size()) {
        size_t comma = text.find(',', start);
        if (comma == std::string::npos) {
            comma = text.size();
        }
        if (comma > start) {
            out.push_back(text.substr(start, comma - start));
        }
        start = comma + 1;
    }
    return out;
}

} // namespace

void RegistryDirectory::addMessage(const uint8_t* data, size_t size) {
    const std::string service = kServiceName;
    for (const auto& r : parseDnsRecords(data, size)) {
        const std::string name = lower(r.name);
        if (r.type == kDnsTypePtr && name == service) {
            const std::string target = lower(r.target);
            if (r.ttl == 0) {
                instances_.erase(target);
            } else if (endsWith(target, "." + service)) {
                instances_.try_emplace(target);
            }
        } else if (r.type == kDnsTypeSrv && endsWith(name, "." + service) && r.rdata.size() > 6) {
            auto& in = instances_[name];
            if (r.ttl == 0) {
                instances_.erase(name);
                continue;
            }
            in.hasSrv = true;
            in.port = static_cast<uint16_t>((r.rdata[4] << 8) | r.rdata[5]);
            in.target = lower(r.target);
        } else if (r.type == kDnsTypeTxt && endsWith(name, "." + service)) {
            if (r.ttl == 0) {
                instances_.erase(name);
                continue;
            }
            auto& in = instances_[name];
            in.hasTxt = true;
            in.txt = parseDnsTxt(r.rdata);
        } else if (r.type == kDnsTypeA && r.rdata.size() == 4) {
            if (r.ttl == 0) {
                hosts_.erase(name);
                continue;
            }
            char buf[16];
            std::snprintf(buf, sizeof buf, "%u.%u.%u.%u", r.rdata[0], r.rdata[1], r.rdata[2], r.rdata[3]);
            hosts_[name] = buf;
        }
    }
}

std::vector<RegistryCandidate> RegistryDirectory::candidates() const {
    std::vector<RegistryCandidate> out;
    for (const auto& [fqdn, in] : instances_) {
        if (!in.hasSrv) {
            continue;
        }
        RegistryCandidate c;
        c.instance = fqdn.substr(0, fqdn.size() - std::string(kServiceName).size() - 1);
        c.host = in.target;
        c.port = in.port;
        if (const auto h = hosts_.find(in.target); h != hosts_.end()) {
            c.ip = h->second;
        }
        if (const auto p = in.txt.find("pri"); p != in.txt.end()) {
            try {
                c.priority = std::stoi(p->second);
            } catch (const std::exception&) {
                c.priority = 100;
            }
        }
        if (const auto v = in.txt.find("api_ver"); v != in.txt.end()) {
            c.versions = splitList(v->second);
        }
        if (const auto p = in.txt.find("api_proto"); p != in.txt.end() && !p->second.empty()) {
            c.proto = lower(p->second);
        }
        out.push_back(std::move(c));
    }
    std::sort(out.begin(), out.end(), [](const RegistryCandidate& a, const RegistryCandidate& b) {
        return a.priority != b.priority ? a.priority < b.priority : a.instance < b.instance;
    });
    return out;
}

std::optional<RegistryCandidate> RegistryDirectory::best(const std::string& apiVersion) const {
    for (const auto& c : candidates()) {
        if (c.complete() && c.proto == "http" &&
            std::find(c.versions.begin(), c.versions.end(), apiVersion) != c.versions.end()) {
            return c;
        }
    }
    return std::nullopt;
}

std::vector<std::pair<std::string, uint16_t>> RegistryDirectory::followUps() const {
    std::vector<std::pair<std::string, uint16_t>> out;
    for (const auto& [fqdn, in] : instances_) {
        if (!in.hasSrv || !in.hasTxt) {
            out.emplace_back(fqdn, kDnsTypeAny);
        } else if (!hosts_.count(in.target)) {
            out.emplace_back(in.target, kDnsTypeA);
        }
    }
    return out;
}

} // namespace st2110
