#include "nmos/NmosServer.h"

#include "core/NetworkInfo.h"
#include "nmos/MdnsBrowser.h"

#include <arpa/inet.h>
#include <chrono>
#include <cstring>
#include <fstream>
#include <httplib.h>
#include <ifaddrs.h>
#include <iostream>
#include <net/if.h>
#include <netinet/in.h>
#include <unistd.h>

namespace st2110 {

namespace {

// IPv4-Adresse einer Schnittstelle (leer, wenn keine)
std::string ipv4Of(const std::string& interfaceName) {
    ifaddrs* list = nullptr;
    if (::getifaddrs(&list) != 0) {
        return {};
    }
    std::string result;
    for (ifaddrs* a = list; a != nullptr; a = a->ifa_next) {
        if (a->ifa_addr != nullptr && a->ifa_addr->sa_family == AF_INET && interfaceName == a->ifa_name) {
            char buf[INET_ADDRSTRLEN];
            const auto* in = reinterpret_cast<const sockaddr_in*>(a->ifa_addr);
            if (inet_ntop(AF_INET, &in->sin_addr, buf, sizeof buf) != nullptr) {
                result = buf;
                break;
            }
        }
    }
    ::freeifaddrs(list);
    return result;
}

std::string macOf(const std::string& interfaceName) {
    std::ifstream in("/sys/class/net/" + interfaceName + "/address");
    std::string mac;
    in >> mac;
    for (auto& c : mac) {
        if (c == ':') {
            c = '-';
        }
    }
    return mac.size() == 17 ? mac : "00-00-00-00-00-00";
}

std::string firstLine(const std::string& path) {
    std::ifstream in(path);
    std::string line;
    std::getline(in, line);
    return line;
}

} // namespace

// HTTP-Zugriff auf die Registry (nur http://).
class NmosServer::HttpClient : public RegistryHttp {
  public:
    HttpClient(const std::string& host, int port) : client_(host, port) {
        client_.set_connection_timeout(3, 0);
        client_.set_read_timeout(5, 0);
        client_.set_write_timeout(5, 0);
    }
    int send(const std::string& method, const std::string& path, const std::string& body,
             std::string& response) override {
        const httplib::Headers headers{{"Accept", "application/json"}};
        httplib::Result r(nullptr, httplib::Error::Unknown);
        if (method == "POST") {
            r = client_.Post(path, headers, body, "application/json");
        } else if (method == "DELETE") {
            r = client_.Delete(path, headers);
        } else {
            return -1;
        }
        if (!r) {
            return -1;
        }
        response = r->body;
        return r->status;
    }

  private:
    httplib::Client client_;
};

// Registry-Zugriff, dessen Ziel sich ändern lässt (Suche per mDNS findet eine andere Registry); nur vom
// Registrar-Thread benutzt.
class NmosServer::SwitchableHttp : public RegistryHttp {
  public:
    void setTarget(const std::string& host, int port) { client_ = std::make_unique<HttpClient>(host, port); }
    void clear() { client_.reset(); }
    bool hasTarget() const { return client_ != nullptr; }
    int send(const std::string& method, const std::string& path, const std::string& body,
             std::string& response) override {
        return client_ ? client_->send(method, path, body, response) : -1;
    }

  private:
    std::unique_ptr<HttpClient> client_;
};

NmosServer::NmosServer(NmosConfig config, MonitorHub& hub, FlowController* controller, TestSender* testSender)
    : config_(std::move(config)), hub_(hub), controller_(controller), testSender_(testSender) {}

NmosServer::~NmosServer() {
    stop();
}

bool NmosServer::start(const std::string& bindHost, std::string& error, std::string& warning) {
    const std::string iface = defaultRouteInterface();
    if (config_.host.empty() && !iface.empty()) {
        config_.host = ipv4Of(iface);
    }
    if (config_.host.empty()) {
        error = "Die Adresse für NMOS ist unbekannt (keine Standardroute): --nmos-address angeben.";
        return false;
    }
    if (config_.interfaces.empty()) {
        config_.interfaces.push_back(
            {iface.empty() ? "eth0" : iface, iface.empty() ? "00-00-00-00-00-00" : macOf(iface)});
    }
    if (config_.seed.empty()) {
        config_.seed = firstLine("/etc/machine-id");
        if (config_.seed.empty()) {
            char host[256] = {};
            ::gethostname(host, sizeof host - 1);
            config_.seed = host;
        }
    }
    api_ = std::make_unique<NmosApi>(config_, hub_, controller_, testSender_);

    server_ = std::make_unique<httplib::Server>();
    server_->set_tcp_nodelay(true);
    server_->set_default_headers({{"Access-Control-Allow-Origin", "*"},
                                  {"Access-Control-Allow-Methods", "GET, PUT, POST, PATCH, DELETE, OPTIONS"},
                                  {"Access-Control-Allow-Headers", "Content-Type, Accept"},
                                  {"Access-Control-Max-Age", "86400"}});
    auto handle = [this](const httplib::Request& req, httplib::Response& res) {
        const auto r = api_->handle(req.method, req.path, req.body);
        res.status = r.status;
        res.set_content(r.body, r.contentType);
    };
    server_->Get(R"(/.*)", handle);
    server_->Patch(R"(/.*)", handle);
    server_->Post(R"(/.*)", handle);
    server_->Put(R"(/.*)", handle);
    server_->Delete(R"(/.*)", handle);
    server_->Options(R"(/.*)", handle);
    if (!server_->bind_to_port(bindHost, config_.port)) {
        error = "NMOS: Port " + std::to_string(config_.port) + " an " + bindHost + " nicht nutzbar.";
        return false;
    }
    thread_ = std::thread([this] { server_->listen_after_bind(); });

    char host[256] = {};
    ::gethostname(host, sizeof host - 1);
    std::string hostname = host;
    hostname = hostname.substr(0, hostname.find('.'));
    service_.host = hostname.empty() ? "st2110-monitor" : hostname;
    service_.instance = config_.label;
    for (auto& c : service_.instance) {
        if (c == '.') {
            c = '-';
        }
    }
    service_.port = config_.port;
    service_.txt = {"api_proto=http", "api_ver=v1.3", "api_auth=false"};
    in_addr addr{};
    const bool haveAddress = inet_pton(AF_INET, config_.host.c_str(), &addr) == 1;
    if (haveAddress) {
        std::memcpy(service_.ipv4.data(), &addr.s_addr, 4);
    }

    if (!config_.registryUrl.empty()) {
        const bool automatic = config_.registryUrl == "auto";
        registryHttp_ = std::make_unique<SwitchableHttp>();
        if (!automatic) {
            // "http://host:port[/…]"
            const std::string prefix = "http://";
            if (config_.registryUrl.rfind(prefix, 0) != 0) {
                error = "NMOS-Registry: nur http:// wird unterstützt (" + config_.registryUrl + ").";
                return false;
            }
            std::string rest = config_.registryUrl.substr(prefix.size());
            rest = rest.substr(0, rest.find('/'));
            std::string regHost = rest;
            int regPort = 80;
            if (const auto colon = rest.rfind(':'); colon != std::string::npos) {
                regHost = rest.substr(0, colon);
                try {
                    regPort = std::stoi(rest.substr(colon + 1));
                } catch (const std::exception&) {
                    regPort = 0;
                }
            }
            if (regHost.empty() || regPort < 1 || regPort > 65535) {
                error = "NMOS-Registry: ungültige Adresse " + config_.registryUrl +
                        " (erwartet http://host:port oder auto).";
                return false;
            }
            registryHttp_->setTarget(regHost, regPort);
        }
        registrar_ = std::make_unique<NmosRegistrar>(*api_, *registryHttp_);
        // Registriert: mDNS-Ankündigung pausieren; ohne Registry gilt der Peer-to-Peer-Betrieb weiter.
        registrar_->onStateChange([this](bool registered) {
            registered_ = registered;
            std::lock_guard lock(mdnsMutex_);
            if (registered) {
                mdns_.reset();
            } else if (!stopping_) {
                startMdns();
            }
        });
        registrarThread_ = std::thread([this, automatic] {
            std::string lastReported;
            const auto start = std::chrono::steady_clock::now();
            unsigned failures = 0;
            while (!stopping_) {
                // Suche per mDNS: ohne Ziel, und nach mehreren Fehlschlägen (Registry weg) erneut.
                if (automatic && !registrar_->registered() &&
                    (!registryHttp_->hasTarget() || failures >= 5)) {
                    std::string browseError;
                    const auto found = browseNmosRegistry(config_.host, "v1.3", 4.0, stopping_, browseError);
                    failures = 0;
                    if (found) {
                        std::cerr << "NMOS-Registry gefunden: " << found->instance << " (" << found->url()
                                  << ", Priorität " << found->priority << ")\n";
                        registryHttp_->setTarget(found->ip, found->port);
                    } else {
                        registryHttp_->clear();
                        if (browseError != lastReported) {
                            lastReported = browseError;
                            std::cerr << "NMOS-Registry: " << browseError << " (Suche wird wiederholt)\n";
                        }
                        for (int i = 0; i < 50 && !stopping_; ++i) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(100));
                        }
                        continue;
                    }
                }
                const double now =
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                registrar_->step(now);
                failures = registrar_->registered() || registrar_->lastError().empty() ? 0 : failures + 1;
                if (registrar_->lastError() != lastReported) {
                    lastReported = registrar_->lastError();
                    if (!lastReported.empty()) {
                        std::cerr << "NMOS-Registry: " << lastReported << " (neuer Versuch folgt)\n";
                    }
                }
                for (int i = 0; i < 10 && !stopping_; ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            }
        });
    }
    if (haveAddress) {
        std::lock_guard lock(mdnsMutex_);
        if (!registered_) {
            startMdns();
            if (!mdns_) {
                warning = "NMOS-Ankündigung per mDNS nicht möglich; Controller müssen den Knoten von Hand "
                          "eintragen.";
            }
        }
    }
    return true;
}

void NmosServer::startMdns() {
    // mdnsMutex_ ist gehalten
    auto responder = std::make_unique<MdnsResponder>(service_);
    std::string error;
    if (responder->start(error)) {
        mdns_ = std::move(responder);
    } else {
        std::cerr << "Hinweis: mDNS: " << error << '\n';
    }
}

std::string NmosServer::registrationState() const {
    if (!registrar_) {
        return "aus";
    }
    return registered_ ? "registriert" : "nicht registriert";
}

void NmosServer::stop() {
    stopping_ = true;
    if (registrarThread_.joinable()) {
        registrarThread_.join();
    }
    if (registrar_) {
        registrar_->unregister();
    }
    {
        std::lock_guard lock(mdnsMutex_);
        mdns_.reset();
    }
    if (server_) {
        server_->stop();
    }
    if (thread_.joinable()) {
        thread_.join();
    }
}

} // namespace st2110
